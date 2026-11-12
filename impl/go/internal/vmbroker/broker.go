// Package vmbroker composes the v2 connection owners into real dispatch
// against the guest sandbox primitives: it admits operations through
// AdmissionServer2, binds them to a target/content lease through
// LeaseRegistry2, executes them against real Sandbox/Spawn/Diff/Close, and
// completes them through ReplyServer2. It runs inside the Linux guest;
// every admitted op is independently authorized before any sandbox effect.
//
// A reply is always a claim — sandbox dispatch and its postconditions are
// established here before the completion reply is emitted. Exec dispatch
// additionally requires whole-plan channel settlement before completion.
package vmbroker

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"github.com/lambda-run/Sting/internal/vmupload"
	"github.com/lambda-run/Sting/internal/vmwire"
	"github.com/lambda-run/Sting/proc"
	"github.com/lambda-run/Sting/sandbox"
	"github.com/lambda-run/Sting/types"
	"math"
	"os"
	"path/filepath"
	"sync"
	"syscall"
	"time"
)

var ErrDispatch = errors.New("vmbroker: dispatch failed")

// Store is the guest sandbox table shared across serialized connections.
// A sandbox lives for its target's lease, not one connection: an exec
// consumes its session's data phase, so a frontend drives a persistent
// sandbox over several serialized sessions — create on one, execs and
// Diff on others. DestroySandbox and the lease bound guest state.
type Store struct {
	mu            sync.Mutex
	workspaces    map[[16]byte]string
	sandboxes     map[[16]byte]*sandbox.Sandbox
	privileged    map[[16]byte]bool
	workspaceRoot string
	// pending records a rootfs env a Load marked for the target's next
	// CreateSandbox: the env becomes the sandbox root instead of a
	// workspace snapshot.
	pending map[[16]byte]string
	// SeedDir, when set, is copied into each fresh workspace at create —
	// the guest image carries the toolchain (busybox, loader, libc) the
	// host upload would otherwise supply.
	SeedDir string
}

// rootfsMarker marks an env dir as a rootfs env: Load records it pending
// and CreateSandbox pivots the sandbox root into the env tree rather than
// snapshotting it into the workspace. env build writes it at install;
// env commit leaves plain workspace snapshots unmarked.
const rootfsMarker = ".sting-rootfs"

// sidecarRoot publishes per-target result documents (diff and env op
// JSON) the client reads back over a provisioning exec. It is a dedicated
// directory — not /var/sting itself — so it can be host-mounted into
// env-mode sandboxes without covering their workspace mount, which lives
// under /var/sting/ws.
const sidecarRoot = "/var/sting/pub"

// envsRoot holds the named env snapshots CommitSandbox publishes and
// LoadSandbox seeds: <workspaceRoot>/envs/<ref-name>/. Names are the wire's
// envName grammar ([A-Za-z_][A-Za-z0-9_]{0,254}), so they map to plain dirs.
func (st *Store) envDir(name string) string {
	return filepath.Join(st.workspaceRoot, "envs", name)
}

// isRootfsEnv reports whether envs/<name> carries rootfsMarker.
func (st *Store) isRootfsEnv(name string) bool {
	fi, err := os.Stat(filepath.Join(st.envDir(name), rootfsMarker))
	return err == nil && !fi.IsDir()
}

// Commit snapshots a target's effective workspace into envs/<name>
// atomically. Exec writes land in the sandbox's tmpfs upper, not the ws
// lower, so a live sandbox's merged view is the source of truth; the ws
// dir is the fallback for a target without a live sandbox.
func (st *Store) Commit(target [16]byte, name string) error {
	st.mu.Lock()
	defer st.mu.Unlock()
	var src string
	if sb, live := st.sandboxes[target]; live {
		p, err := sb.Path(".")
		if err != nil {
			return err
		}
		src = p
	} else if ws, ok := st.workspaces[target]; ok {
		src = ws
	} else {
		return fmt.Errorf("commit: no live sandbox or workspace for target")
	}
	dst := st.envDir(name)
	tmp := dst + ".tmp"
	os.RemoveAll(tmp)
	if err := os.MkdirAll(filepath.Dir(dst), 0o700); err != nil {
		return err
	}
	if err := copyTree(src, tmp); err != nil {
		os.RemoveAll(tmp)
		return err
	}
	// A replaced env becomes the previous generation rollback restores;
	// only a directory is worth keeping.
	if fi, err := os.Stat(dst); err == nil && fi.IsDir() {
		gen := st.genDir(name)
		if err := os.MkdirAll(filepath.Dir(gen), 0o700); err != nil {
			os.RemoveAll(tmp)
			return err
		}
		os.RemoveAll(gen)
		if err := os.Rename(dst, gen); err != nil {
			os.RemoveAll(tmp)
			return err
		}
	} else {
		os.RemoveAll(dst)
	}
	return os.Rename(tmp, dst)
}

// Load seeds the target from envs/<name>. A rootfs env (marked
// .sting-rootfs) is not copied: it is recorded pending so CreateSandbox
// runs it env-mode — the env tree as the sandbox root with the target's
// fresh workspace bound at its real path. Any other env keeps the
// snapshot-copy semantics. The target's sandbox must not be live.
func (st *Store) Load(target [16]byte, name string) error {
	st.mu.Lock()
	defer st.mu.Unlock()
	if _, live := st.sandboxes[target]; live {
		return ErrDispatch
	}
	src := st.envDir(name)
	if fi, err := os.Stat(src); err != nil || !fi.IsDir() {
		return fmt.Errorf("no env named %s", name)
	}
	if st.isRootfsEnv(name) {
		delete(st.workspaces, target)
		st.pending[target] = name
		return nil
	}
	delete(st.pending, target)
	dst := st.workspaceDir(target)
	os.RemoveAll(dst)
	if err := copyTree(src, dst); err != nil {
		return err
	}
	st.workspaces[target] = dst
	return nil
}

// createLocked starts the target's sandbox; st.mu is held. A pending
// rootfs env becomes an env-mode sandbox over a fresh workspace; anything
// else is a host-mode sandbox over the target's workspace. Create is
// idempotent on a live target: the sandbox persists across sessions and a
// re-create after a failed run must not wedge the target.
func (st *Store) createLocked(target [16]byte, noNet, unconfined bool) error {
	if _, live := st.sandboxes[target]; live {
		return nil
	}
	env, rootfs := st.pending[target]
	if rootfs {
		delete(st.workspaces, target)
	}
	lower, ok := st.workspaces[target]
	if !ok {
		dir := st.workspaceDir(target)
		if rootfs {
			// A rootfs env never seeded this workspace; it starts empty.
			os.RemoveAll(dir)
		}
		if _, err := os.Stat(dir); os.IsNotExist(err) {
			// Fresh workspace: create and seed the toolchain.
			if err := st.seedLocked(dir); err != nil {
				return err
			}
		}
		// An existing ws-<target> is reused: workspaces persist across
		// sessions, and a re-create must not re-seed or wipe state.
		lower = dir
		st.workspaces[target] = dir
	}
	var sb *sandbox.Sandbox
	var err error
	if rootfs {
		sb, err = st.newEnv(target, lower, env, noNet)
	} else {
		sb, err = sandbox.New(lower, sandbox.Options{NoNet: noNet})
	}
	if err != nil {
		return err
	}
	// The pending env survives a failed create so a retried CreateSandbox
	// still runs env-mode; Load/Destroy are its only clears.
	delete(st.pending, target)
	st.sandboxes[target] = sb
	st.privileged[target] = unconfined
	return nil
}

// seedLocked makes dir a fresh seeded workspace; st.mu is held.
func (st *Store) seedLocked(dir string) error {
	if err := os.MkdirAll(dir, 0o700); err != nil {
		return err
	}
	if st.SeedDir != "" {
		if err := copyTree(st.SeedDir, dir); err != nil {
			os.RemoveAll(dir)
			return err
		}
	}
	return nil
}

// newEnv starts the pending rootfs env env-mode (spec/env.md 8.6): the env
// tree under envs/ is the sandbox root and the fresh workspace lower is
// bound at its real path inside, so exec cwd stays the ws path. The envs
// root is the template's disk tier, which resolves the tree through
// insideTree; the sidecar dir and the shell bridge are host-mounted so
// diff/env docs and sting-sh stay reachable after the pivot. The broker
// budgets nothing, so the template gets no cgroup leaf.
func (st *Store) newEnv(target [16]byte, lower, env string, noNet bool) (*sandbox.Sandbox, error) {
	// The sidecar dir is a host path: it must exist before the template
	// mounts it, which no sidecar write guarantees on a fresh boot.
	if err := os.MkdirAll(sidecarRoot, 0o755); err != nil {
		return nil, err
	}
	cfg := sandbox.TemplateConfig{
		HostPaths: []string{sidecarRoot, "/sbin/sting-sh", "/sbin/sting-vmbroker"},
		DiskTier:  filepath.Join(st.workspaceRoot, "envs"),
		RootDir:   filepath.Join(filepath.Dir(sidecarRoot), "envroot-"+hex.EncodeToString(target[:])),
	}
	return sandbox.NewEnv(lower, cfg, sandbox.Options{
		Tree: st.envDir(env), EnvID: env, NoNet: noNet})
}

// NewStore creates the shared table under workspaceRoot.
func NewStore(workspaceRoot string) *Store {
	if workspaceRoot == "" {
		return nil
	}
	return &Store{workspaceRoot: workspaceRoot,
		workspaces: map[[16]byte]string{},
		privileged: map[[16]byte]bool{},
		sandboxes:  map[[16]byte]*sandbox.Sandbox{},
		pending:    map[[16]byte]string{}}
}

// workspaceDir names a target's workspace deterministically so the frontend
// can address it inside the sandbox: <root>/ws-<target-hex>.
func (st *Store) workspaceDir(target [16]byte) string {
	return filepath.Join(st.workspaceRoot, "ws-"+hex.EncodeToString(target[:]))
}

// Broker owns one serialized v2 connection and binds the shared sandbox
// table to the connection's live lease. Every grant the server consumes is
// produced by the registry — a request admitted outside this lease cannot
// produce a sandbox effect.
type Broker struct {
	server       *vmwire.AdmissionServer2
	registry     *vmwire.LeaseRegistry2
	lease        *vmwire.Lease2
	binding      vmwire.Binding
	store        *Store
	pendingReply *vmwire.ReplyServer2
	// execOutcome retains the live channel owner of a failed exec so
	// execReply can still emit ReplyFailed on the connection instead of
	// dropping it: the admission exchange's session is already consumed.
	execData    *vmwire.ChannelData2
	execSession *vmwire.ChannelSession2
}

// New takes the admitted-request server, the lease registry, the
// connection's live lease and the shared sandbox store.
func New(server *vmwire.AdmissionServer2, registry *vmwire.LeaseRegistry2,
	lease *vmwire.Lease2, binding vmwire.Binding, store *Store) *Broker {
	if server == nil || registry == nil || lease == nil || store == nil {
		return nil
	}
	return &Broker{server: server, registry: registry, lease: lease,
		binding: binding, store: store}
}

// Upload applies a captured host manifest into the target's private
// workspace beneath the broker's workspace root. The sandbox for that
// target then overlays this directory as its lower. Applying over an
// existing workspace is refused: workspaces are single-use content, like
// the lease content digest they bind.
func (b *Broker) Upload(target [16]byte, m *vmupload.Manifest,
	read func(vmupload.Entry) (vmupload.Content, error)) error {
	if b == nil || b.store == nil {
		return ErrDispatch
	}
	st := b.store
	st.mu.Lock()
	defer st.mu.Unlock()
	_, exists := st.workspaces[target]
	if exists {
		return ErrDispatch
	}
	dir := st.workspaceDir(target)
	if err := os.MkdirAll(dir, 0o700); err != nil {
		return err
	}
	err := vmupload.ApplyManifest(dir, m, read)
	if err != nil {
		os.RemoveAll(dir)
		return err
	}
	st.workspaces[target] = dir
	return nil
}

// Serve admits and dispatches serialized requests until the caller context
// ends or the transport/lease state fences. Each admitted op is authorized,
// dispatched, and completed in order; any dispatch failure completes the op
// Failed and closes the transport.
func (b *Broker) Serve(ctx context.Context) error {
	if b == nil {
		return ErrDispatch
	}
	// Sandboxes persist across connections: an exec consumes its session's
	// data phase, so a frontend drives a persistent sandbox over several
	// serialized sessions — create on one, execs and Diff on others — and
	// the target must still exist when the next session arrives. The conn
	// ctx kills any in-flight dispatch on EOF; DestroySandbox and the
	// lease TTL bound guest state.
	for {
		if ctx.Err() != nil {
			return ctx.Err()
		}
		grant, err := b.registry.Grant(b.binding)
		if err != nil {
			return err
		}
		receipt, err := b.server.Next(ctx, grant)
		if err != nil {
			return err
		}
		if err = b.serveOne(ctx, receipt, grant.Expires); err != nil {
			return err
		}
	}
}

func (b *Broker) serveOne(ctx context.Context, receipt *vmwire.ReceivedRequest2,
	expires time.Time) error {
	req2, err := receipt.Request()
	if err != nil {
		return err
	}
	req := req2.Operation
	op := req.Operation
	if op != vmwire.CreateSandbox && op != vmwire.DestroySandbox &&
		op != vmwire.ExecSandbox && op != vmwire.DiffSandbox &&
		op != vmwire.CommitSandbox && op != vmwire.LoadSandbox &&
		op != vmwire.ListEnvs && op != vmwire.ManageEnv {
		_, err := b.server.Respond(ctx, false)
		return err
	}
	// Record the outstanding op against the live lease before exposing the
	// operation's channels; a dead/expired lease cannot admit new ops even
	// though the admission exchange accepted the wire request.
	err = b.lease.Admitted(req2.Request, op)
	if err != nil {
		return err
	}
	_, err = b.server.Respond(ctx, true)
	if err != nil {
		return err
	}
	agreement := b.server.Agreement()
	if agreement == nil {
		return ErrDispatch
	}
	// Dispatch the operation against the real sandbox boundary.
	var code uint8
	var term vmwire.Termination
	var manifest []byte
	var files, bytes uint64
	var derr error
	var reply vmwire.BrokerReply
	if op == vmwire.ExecSandbox {
		var ok bool
		var signal uint8
		code, signal, term, ok, derr = b.execDispatch(ctx, req2, agreement, expires)
		if !ok && derr == nil {
			derr = ErrDispatch
		}
		reply = vmwire.BrokerReply{Binding: req.Binding, Target: req.Target,
			Operation: op, Phase: vmwire.ReplyCompleted}
		if derr != nil {
			reply.Outcome = vmwire.ReplyFailed
		} else {
			reply.Outcome = vmwire.ReplySuccess
			reply.Termination, reply.ExitCode, reply.Signal = term, code, uint16(signal)
		}
		// exec completion goes through the settled channel-data owner
		return b.execReply(ctx, req2, agreement, expires, reply, derr)
	}
	// A private netns (loopback down) is the default; ShareNetns keeps the
	// sandbox in the broker's netns where the loopback forwarder runs — the
	// per-sandbox network toggle the NoGuestNIC contract bit cannot express
	// (RequiredIsolation mandates it).
	noNet := req.Create == nil || req.Create.Flags&vmwire.ShareNetns == 0
	unconfined := req.Create != nil && req.Create.Flags&vmwire.ExecUnconfined != 0
	_, _, manifest, files, bytes, _, derr = b.controlDispatch(ctx, req2.Request, req, agreement, expires, noNet, unconfined)
	reply = vmwire.BrokerReply{Binding: req.Binding, Target: req.Target,
		Operation: op, Phase: vmwire.ReplyCompleted}
	if derr != nil {
		reply.Outcome = vmwire.ReplyFailed
	} else {
		reply.Outcome = vmwire.ReplySuccess
		reply.Termination, reply.ExitCode = term, code
		copy(reply.Manifest[:], manifest)
		reply.Files, reply.Bytes = files, bytes
	}
	// non-exec completion goes through the retained exchange session so the
	// next serialized request proceeds on the same connection.
	err = b.server.Reply(ctx, reply)
	if err != nil {
		return err
	}
	err = b.lease.Settled(req2.Request)
	if err != nil {
	}
	return err
}

// controlDispatch performs a non-exec sandbox or env-store effect and
// builds its reply owner on the bound session.
func (b *Broker) controlDispatch(ctx context.Context, request uint64,
	req vmwire.BrokerRequest, agreement *vmwire.AdmissionAgreement2,
	expires time.Time, noNet, unconfined bool) (
	uint8, vmwire.Termination, []byte, uint64, uint64, bool, error) {
	var manifest []byte
	var files, bytes uint64
	var derr error
	op, target := req.Operation, req.Target
	switch op {
	case vmwire.CreateSandbox:
		b.store.mu.Lock()
		derr = b.store.createLocked(target, noNet, unconfined)
		b.store.mu.Unlock()
	case vmwire.DestroySandbox:
		if !b.closeTarget(target) {
			derr = ErrDispatch
		}
	case vmwire.CommitSandbox:
		derr = b.store.Commit(target, req.Env.Name)
		if derr != nil {
			envSidecar(target, &types.EnvManageResult{
				Action: "error", Name: req.Env.Name, Error: derr.Error()})
		}
	case vmwire.LoadSandbox:
		derr = b.store.Load(target, req.Env.Name)
		if derr != nil {
			// Like a failed ManageEnv: the reply carries no message,
			// so the reason parks in the sidecar for the client.
			envSidecar(target, &types.EnvManageResult{
				Action: "error", Name: req.Env.Name, Error: derr.Error()})
		}
	case vmwire.ListEnvs:
		var doc *types.EnvList
		doc, derr = b.store.ListEnvs()
		if derr != nil {
			break
		}
		manifest, _, derr = envSidecar(target, doc)
		files = uint64(len(doc.Envs))
	case vmwire.ManageEnv:
		var doc *types.EnvManageResult
		var n uint64
		m := req.Manage
		switch m.Action {
		case vmwire.EnvStat:
			doc, derr = b.store.StatEnv(m.Name)
			if derr == nil {
				n = uint64(doc.Files)
			}
		case vmwire.EnvDiff:
			doc, derr = b.store.DiffEnvs(m.Name, m.Name2)
			if derr == nil {
				n = uint64(len(doc.Changes))
			}
		case vmwire.EnvGC:
			doc, derr = b.store.GCEnvs()
			if derr == nil {
				n = uint64(len(doc.Removed))
			}
		case vmwire.EnvRollback:
			doc, derr = b.store.RollbackEnv(m.Name)
		default:
			derr = ErrDispatch
		}
		if derr != nil {
			// The failed reply carries no message; park the reason in the
			// sidecar so the client's fetch explains the outcome.
			name := ""
			if m != nil {
				name = m.Name
			}
			envSidecar(target, &types.EnvManageResult{
				Action: "error", Name: name, Error: derr.Error()})
			break
		}
		files = n
		// Like the diff, the reply's manifest digest binds the result
		// document the client fetches over a provisioning exec.
		manifest, _, derr = envSidecar(target, doc)
	case vmwire.DiffSandbox:
		b.store.mu.Lock()
		sb, ok := b.store.sandboxes[target]
		if !ok {
			b.store.mu.Unlock()
			derr = ErrDispatch
			break
		}
		b.store.mu.Unlock()
		changes, err := sb.Diff()
		if err != nil {
			derr = err
			break
		}
		// The reply's manifest digest binds the diff: file bytes are fetched
		// separately by the Apply path, never inside the reply.
		h := sha256.New()
		for _, c := range changes {
			fmt.Fprintf(h, "%s:%s:%d\n", c.Path, c.Op, c.Size)
		}
		manifest = h.Sum(nil)
		files = uint64(len(changes))
		// Persist the entry list for the client's read-back: the reply
		// carries only the digest, so a sidecar the sandbox can reach
		// transports the serialized changes.
		data, merr := json.Marshal(changes)
		if merr == nil {
			if err := os.MkdirAll(sidecarRoot, 0o755); err == nil {
				sidecar := filepath.Join(sidecarRoot,
					"diff-"+hex.EncodeToString(target[:])+".json")
				merr = os.WriteFile(sidecar, data, 0o600)
			} else {
				merr = err
			}
		}
		if merr != nil {
			/* The client reads the sidecar back over exec — a silent
			 * write failure would surface as a broken diff, not a
			 * dispatch error, so fail here. */
			derr = merr
		}
	}
	return 0, 0, manifest, files, bytes, true, derr
}

// execDispatch spawns the requested process inside its sandbox and bridges
// the exec channel lanes to its stdio until every required lane settles and
// the process exits. The reply owner consumes the settled data owner; the
// returned termination/exit code come from the real reaped process. Any
// spawn, pipe, or settlement failure kills the process group and closes the
// transport rather than guessing the remote child state.
func (b *Broker) execDispatch(ctx context.Context, req2 vmwire.BrokerRequest2,
	agreement *vmwire.AdmissionAgreement2, expires time.Time) (uint8, uint8, vmwire.Termination, bool, error) {
	req := req2.Operation
	session, err := b.server.TakeSession()
	if err != nil {
		return 0, 0, 0, false, err
	}
	// The exec owns the session now; the admission lease's role is done, so
	// park it — a later conn may Issue while this exec's channels run.
	b.lease.Park()
	// Retain the session: a dispatch failure before the data owner exists
	// is still owed a ReplyFailed over this connection.
	b.execSession = session
	b.store.mu.Lock()
	sb := b.store.sandboxes[req.Target]
	b.store.mu.Unlock()
	if sb == nil {
		// Leave execSession live: execReply owes the client a ReplyFailed
		// over it rather than an abrupt close that reads as unexpected EOF.
		return 0, 0, 0, false, ErrDispatch
	}
	key := vmwire.ChannelKey{Binding: req.Binding, Target: req.Target, Request: req2.Request}
	d, err := vmwire.NewChannelData2(session, key)
	if err != nil {
		return 0, 0, 0, false, err
	}
	b.execSession = nil
	b.execData = d
	b.store.mu.Lock()
	unconfined := b.store.privileged[req.Target]
	b.store.mu.Unlock()
	status, raw, derr := b.runExec(ctx, d, sb, req.Exec, agreement, unconfined)
	if derr != nil {
		// The ReplyFailed that follows carries no text — ship the spawn
		// diagnostic on the exec's stderr lane first, the way a real exec
		// failure reports its cause instead of a bare 127.
		if req.Exec != nil && req.Exec.Stderr != 0 {
			b.execDiagnostic(ctx, d, req.Exec.Stderr, derr)
		}
		return 0, 0, 0, false, derr
	}
	code, signal, term := execStatus(status, raw)
	rs, err := vmwire.NewReplyServer2(d, agreement, expires)
	if err != nil {
		return 0, 0, 0, false, err
	}
	b.execData = nil
	b.pendingReply = rs
	return code, signal, term, true, nil
}

// execDiagnostic writes a dispatch failure onto the exec's stderr lane so
// the client's stderr shows the cause (a missing program, an uncreatable
// cwd) — the terminal ReplyFailed has no text of its own. Best-effort:
// the peer's credit grant may not have arrived yet, so poll briefly for
// it; a lane that never credits just loses the message, not the reply.
func (b *Broker) execDiagnostic(ctx context.Context, d *vmwire.ChannelData2, ch uint32, derr error) {
	msg := []byte("sting: " + derr.Error() + "\n")
	if _, ok := d.SendCredit(ch); !ok {
		return
	}
	dctx, cancel := context.WithTimeout(ctx, time.Second)
	defer cancel()
	for {
		if credit, ok := d.SendCredit(ch); ok && credit >= uint32(len(msg)) {
			_ = d.SendData(dctx, ch, msg)
			_ = d.SendEnd(dctx, ch)
			return
		}
		if err := d.Poll(dctx, func(vmwire.ChannelEvent2) error { return nil }); err != nil {
			return
		}
	}
}

// execReply sends the exec completion through the settled data owner and
// settles the lease op.
func (b *Broker) execReply(ctx context.Context, req2 vmwire.BrokerRequest2,
	agreement *vmwire.AdmissionAgreement2, expires time.Time,
	reply vmwire.BrokerReply, derr error) error {
	rs := b.pendingReply
	b.pendingReply = nil
	if rs == nil {
		// execDispatch failed before a channel reply could be set up — the
		// client is still owed an outcome. The admission exchange's session
		// was consumed by TakeSession, so Reply must go over the exec's own
		// channel owner: emit ReplyFailed, then fence the owner — the conn
		// still dies (the session is single-use) but only after the peer got
		// a protocol-level end instead of an unexplained transport loss.
		reply.Outcome = vmwire.ReplyFailed
		if d := b.execData; d != nil {
			b.execData = nil
			serr := d.SendOutcome(ctx, reply)
			d.Close()
			if serr != nil {
				return serr
			}
			return b.lease.Settled(req2.Request)
		}
		if s := b.execSession; s != nil {
			b.execSession = nil
			serr := s.SendOutcome(ctx, req2.Request, reply)
			s.Close()
			if serr != nil {
				return serr
			}
			return b.lease.Settled(req2.Request)
		}
		if err := b.server.Reply(ctx, reply); err != nil {
			return err
		}
		return b.lease.Settled(req2.Request)
	}
	err := rs.Send(ctx, reply)
	if err != nil {
		return err
	}
	return b.lease.Settled(req2.Request)
}

// runExec spawns the child, bridges its stdio to the channel lanes and
// returns its reaped exit status after whole-plan settlement.
func (b *Broker) runExec(ctx context.Context, d *vmwire.ChannelData2, sb *sandbox.Sandbox,
	req *vmwire.ExecRequest, agreement *vmwire.AdmissionAgreement2, unconfined bool) (int, bool, error) {
	bf, err := vmwire.NewChannelBuffered2(d, agreement)
	if err != nil {
		return -1, false, err
	}
	stdinR, stdinW, err := os.Pipe()
	if err != nil {
		return -1, false, err
	}
	// The stdin write end must never block the serialized wire loop: a child
	// that stops reading stdin would otherwise stall every frame operation,
	// letting the peer's send deadlines expire and fencing the connection.
	if err := syscall.SetNonblock(int(stdinW.Fd()), true); err != nil {
		stdinR.Close()
		stdinW.Close()
		return -1, false, err
	}
	stdoutR, stdoutW, err := os.Pipe()
	if err != nil {
		stdinR.Close()
		stdinW.Close()
		return -1, false, err
	}
	stderrR, stderrW, err := os.Pipe()
	if err != nil {
		stdinR.Close()
		stdinW.Close()
		stdoutR.Close()
		stdoutW.Close()
		return -1, false, err
	}
	// req.Cwd is root-relative; inside the sandbox the writable overlay is
	// lower at its real path, so the child cwd is lower/cwd. A sandbox
	// created ExecUnconfined spawns in the broker's context instead — the
	// guest build helper needs mounts and chroots the confined path
	// forbids. Only the deployment frontend can set that create flag.
	var spawner proc.Spawner = sb
	if unconfined {
		spawner = proc.Host{}
	}
	p, err := spawner.Spawn(proc.Spec{Argv: req.Argv, Dir: filepath.Join(sb.Lower(), req.Cwd), Env: procEnv(req),
		Files: []*os.File{stdinR, stdoutW, stderrW}, Setpgid: true})
	stdinR.Close()
	stdoutW.Close()
	stderrW.Close()
	if err != nil {
		stdinW.Close()
		stdoutR.Close()
		stderrR.Close()
		return -1, false, err
	}
	// The wire owner serializes every frame operation on this goroutine;
	// the pipe pumps only touch the buffered queues.
	var wg sync.WaitGroup
	errs := make(chan error, 4)
	var stdinCap uint32
	for _, lane := range agreement.Lanes() {
		if lane.ID == req.Stdin {
			stdinCap = lane.Capacity
		}
	}
	endFlag := make(chan uint32, 2)
	type outChunk struct {
		ch   uint32
		data []byte
	}
	outChan := make(chan outChunk, 64)
	pumpOut := func(channel uint32, r *os.File) {
		defer wg.Done()
		defer r.Close()
		buf := make([]byte, 1<<15)
		for {
			n, rerr := r.Read(buf)
			if n > 0 {
				// All ChannelBuffered2 access is serialized in the wire
				// loop: Enqueue here would race Pump/Poll/End/Drained.
				outChan <- outChunk{channel, append([]byte(nil), buf[:n]...)}
			}
			if rerr != nil {
				endFlag <- channel
				return
			}
		}
	}
	wg.Add(2)
	go pumpOut(req.Stdout, stdoutR)
	go pumpOut(req.Stderr, stderrR)
	// Serialized wire loop: pump credited outbound frames, drain inbound
	// stdin into the child, then receive one inbound frame. The peer drives
	// the phase with data, credit, EOF and drained frames.
	var pendingStdin []byte
	var held *outChunk
	// drained counts bytes written into the child's stdin pipe since the
	// last re-grant; they free credit the client may refill up to the lane
	// capacity, so the broker re-grants them rather than capping stdin at
	// one initial window.
	var drained uint64
	drainStdin := func() error {
		for len(pendingStdin) == 0 {
			n := bf.Buffered(req.Stdin)
			if n == 0 {
				return nil
			}
			if n > 1<<15 {
				n = 1 << 15
			}
			data, err := bf.Read(req.Stdin, n)
			if err != nil {
				return err
			}
			if len(data) == 0 {
				return nil
			}
			pendingStdin = data
		}
		for len(pendingStdin) > 0 {
			n, err := stdinW.Write(pendingStdin)
			pendingStdin = pendingStdin[n:]
			drained += uint64(n)
			if err != nil {
				if errors.Is(err, syscall.EAGAIN) || errors.Is(err, syscall.EWOULDBLOCK) {
					// The child is not reading right now: retry the
					// remainder on the next pass instead of stalling
					// the wire loop behind a full pipe.
					return nil
				}
				// The child may have exited: a closed stdin pipe is not a
				// wire fault. Credit the dropped bytes as drained anyway —
				// starving the client's send window would leave its stream
				// wedged mid-flight and the lanes would never settle.
				drained += uint64(len(pendingStdin))
				pendingStdin = nil
				return nil
			}
		}
		return nil
	}
	wg.Add(1)
	go func() {
		defer wg.Done()
		defer stdinW.Close()
		ended := map[uint32]bool{}
		endSent := map[uint32]bool{}
		stdinEOF := false
		credited := false
		/* Each channel send gets a fresh settleTimeout budget — a per-send
		 * wedged-write bound, not a shared settle-from-spawn cap that would
		 * expire mid-write on a long exec and emit a partial record. Post-exit
		 * settlement is additionally bounded by the caller's time.After. */
		send := func(op func(context.Context) error) error {
			sctx, cancel := context.WithTimeout(ctx, settleTimeout)
			defer cancel()
			return op(sctx)
		}
		/* A wire error must kill the child, not sit queued: the child may be
		 * blocked on a pipe this loop serves, so p.Wait would otherwise
		 * deadlock and the conn would go silently dead — the peer then
		 * expires its own credit/receive bound with no clue why. */
		fail := func(err error) {
			p.Signal(syscall.SIGKILL)
			select {
			case errs <- err:
			default:
			}
		}
		for !bf.ChannelsSettled() {
			// Grant stdin credit once so the client can stream input.
			if !credited && stdinCap != 0 {
				err := send(func(c context.Context) error { return bf.Grant(c, req.Stdin, stdinCap) })
				if err != nil {
					if !errors.Is(err, vmwire.ErrQueueFull) {
						fail(err)
						return
					}
					/* Outbox congestion: leave credited=false and run the
					 * work/Poll pass anyway — reading the peer's frames is
					 * what drains its writes and frees our outbox. The grant
					 * retries on the next pass. */
				} else {
					credited = true
				}
			}
			// Surface pipe EOFs and drain-acks as lane frames, and pump any
			// credited outbound bytes — all before blocking on receive.
		work:
			for {
				done := true
				select {
				case ch := <-endFlag:
					ended[ch] = true
				default:
				}
				/* A lane's bounded backlog hitting capacity is backpressure,
				 * not a protocol fault: hold the chunk, let Pump drain
				 * credit-bounded room, and retry before taking new output.
				 * outChan stays capped, so pumpOut blocks on the child's own
				 * pipe and throttles it instead of fencing the conn. */
			drainout:
				for {
					var oc outChunk
					if held != nil {
						oc = *held
					} else {
						select {
						case oc = <-outChan:
						default:
							break drainout
						}
					}
					if err := bf.Enqueue(oc.ch, oc.data); err != nil {
						if errors.Is(err, vmwire.ErrQueueFull) {
							held = &oc
							break drainout
						}
						fail(err)
						return
					}
					held = nil
					done = false
				}
				pctx, pcancel := context.WithTimeout(ctx, settleTimeout)
				pumped, err := bf.Pump(pctx)
				pcancel()
				if err != nil {
					if errors.Is(err, vmwire.ErrQueueFull) {
						/* Outbox congestion: only Poll's inbound read lets
						 * the peer drain our writes — retrying here spins
						 * the work loop while the socket never gets read,
						 * deadlocking full-duplex traffic. Break to Poll and
						 * retry next pass; held/pending state survives. */
						done = false
						break work
					}
					fail(err)
					return
				}
				if pumped {
					done = false
				}
				// EOF publishes only after the lane's backlog fully sent —
				// End before data fences the send window.
				for _, ch := range []uint32{req.Stdout, req.Stderr} {
					if ended[ch] && !endSent[ch] && bf.Queued(ch) == 0 {
						err := send(func(c context.Context) error { return bf.End(c, ch) })
						if err != nil {
							if errors.Is(err, vmwire.ErrQueueFull) {
								done = false
								break work
							}
							fail(err)
							return
						}
						/* Mark sent only after the frame is staged: an
						 * ErrQueueFull send must retry the End or the lane
						 * never settles. */
						endSent[ch] = true
						done = false
					}
				}
				// Drain inbound stdin into the child's pipe on every pass —
				// interactive children consume it while still running; only
				// the END frame (stdinEOF) closes it.
				if err := drainStdin(); err != nil {
					fail(err)
					return
				}
				// Refill the client's send window with the bytes just drained
				// into the child: stdin streams larger than one lane window
				// must keep receiving credit as the child consumes them.
				// Once the peer's EOF arrived the lane is ended — a grant on
				// it is a protocol fault, not a refill, so the ledger's ended
				// flag gates the re-grant.
				laneEnded, _, _, laneOK := bf.RecvFlags(req.Stdin)
				if drained != 0 && !(laneOK && laneEnded) {
					n := uint32(min(drained, math.MaxUint32))
					if err := send(func(c context.Context) error { return bf.Grant(c, req.Stdin, n) }); err != nil {
						if errors.Is(err, vmwire.ErrQueueFull) {
							/* Keep the drained bytes — they stay owed to the
							 * peer and re-grant on the next cycle. Debiting
							 * them before the send would silently destroy
							 * credit and wedge the peer's sender for good. */
							done = false
							break work
						}
						fail(err)
						return
					}
					drained -= uint64(n)
					done = false
				}
				if stdinEOF {
					/* Drained claims the whole inbound lane reached the
					 * child: a still-buffered lane or retained pendingStdin
					 * would be truncated by the close below, so the claim
					 * and the EOF both wait for a fully-drained lane. Break to
					 * Poll — its inbound reads are what refill the lane. */
					if bf.Buffered(req.Stdin) != 0 || len(pendingStdin) != 0 {
						done = false
						break work
					}
					err = send(func(c context.Context) error { return bf.Drained(c, req.Stdin) })
					if err != nil {
						if errors.Is(err, vmwire.ErrQueueFull) {
							done = false
							break work
						}
						fail(err)
						return
					}
					// All inbound stdin is drained into the child's pipe:
					// close it so the child observes EOF and can exit —
					// a stdin-reading child never finishes otherwise.
					stdinW.Close()
					stdinEOF = false
					done = false
				}
				if done {
					break
				}
			}
			if bf.ChannelsSettled() {
				return
			}
			// Poll: a short-deadline receive returns ErrIdle instead of
			// fencing the owner, so outbound output/EOF/drain work produced
			// by the process pipes can interleave with inbound frames.
			pollCtx, cancel := context.WithTimeout(ctx, execPollInterval)
			err := bf.Poll(pollCtx, func(ev vmwire.ChannelEvent2) error {
				if ev.Kind == vmwire.End && ev.Channel == req.Stdin {
					stdinEOF = true
				}
				if ev.Kind == vmwire.Signal {
					// The client forwarded a host signal (e.g. ^C): deliver
					// it to the child's process group so a `sh -c` chain
					// dies together, like the host foreground pgroup.
					p.Signal(syscall.Signal(ev.Signal))
				}
				return nil
			})
			cancel()
			if err != nil && !errors.Is(err, vmwire.ErrIdle) {
				fail(err)
				return
			}
		}
	}()
	// The raw wait status word is the truth — proc.Wait's shell convention
	// (128+signal) cannot distinguish `exit 137` from `kill -9`, which
	// breaks the reply's termination encoding for exit codes ≥128.
	var status int
	var raw bool
	var werr error
	if wd, ok := p.(proc.WaitStatuser); ok {
		status, werr = wd.WaitStatus()
		raw = true
	} else {
		status, werr = p.Wait()
	}
	wgDone := make(chan struct{})
	go func() { wg.Wait(); close(wgDone) }()
	select {
	case <-wgDone:
	case <-time.After(settleTimeout + 5*time.Second):
	}
	wg.Wait()
	close(errs)
	stdoutR.Close()
	stderrR.Close()
	for err := range errs {
		if err != nil {
			p.Signal(syscall.SIGKILL)
			return -1, false, err
		}
	}
	if werr != nil {
		return -1, false, werr
	}
	if !bf.ChannelsSettled() {
		p.Signal(syscall.SIGKILL)
		return -1, false, ErrDispatch
	}
	return status, raw, nil
}

// execStatus maps a reaped wait status to the reply's termination/exit code.
// Signals use Linux guest numbers per the reply codec contract.
func execStatus(status int, raw bool) (uint8, uint8, vmwire.Termination) {
	if raw {
		// Raw wait status word: signaled exits carry the signal in the
		// low 7 bits (0x80 = core dump), exited ones carry code<<8.
		if status&0x7f != 0 {
			return 0, uint8(status & 0x7f), vmwire.Signaled
		}
		return uint8((status >> 8) & 0xff), 0, vmwire.Exited
	}
	// Shell-collapsed fallback: 128+n is ambiguous for real exit codes
	// ≥128 — unreachable for spawners that report the raw word.
	if status >= 128 {
		return 0, uint8(status - 128), vmwire.Signaled
	}
	return uint8(status), 0, vmwire.Exited
}

const execPollInterval = 20 * time.Millisecond

// settleTimeout bounds whole-plan channel settlement after the child
// exits: a lane that never completes must fence the dispatch, not hold
// the connection's lease forever.
const settleTimeout = 30 * time.Second

func procEnv(req *vmwire.ExecRequest) []string {
	env := make([]string, 0, len(req.Env))
	for _, e := range req.Env {
		env = append(env, e.Name+"="+e.Value)
	}
	return env
}

// copyTree recursively copies src into dst, preserving directories, regular
// files, permissions and symlinks.
func copyTree(src, dst string) error {
	return filepath.Walk(src, func(path string, info os.FileInfo, err error) error {
		if err != nil {
			return err
		}
		rel, err := filepath.Rel(src, path)
		if err != nil {
			return err
		}
		to := filepath.Join(dst, rel)
		if info.IsDir() {
			return os.MkdirAll(to, info.Mode().Perm())
		}
		if info.Mode()&os.ModeSymlink != 0 {
			link, err := os.Readlink(path)
			if err != nil {
				return err
			}
			return os.Symlink(link, to)
		}
		if !info.Mode().IsRegular() {
			return nil
		}
		data, err := os.ReadFile(path)
		if err != nil {
			return err
		}
		return os.WriteFile(to, data, info.Mode().Perm())
	})
}

func (b *Broker) closeTarget(target [16]byte) bool {
	b.store.mu.Lock()
	defer b.store.mu.Unlock()
	sb, ok := b.store.sandboxes[target]
	delete(b.store.sandboxes, target)
	delete(b.store.privileged, target)
	delete(b.store.pending, target)
	dir, has := b.store.workspaces[target]
	delete(b.store.workspaces, target)
	if has {
		os.RemoveAll(dir)
	}
	return ok && sb.Close() == nil
}

func (b *Broker) closeAll() {
	b.store.mu.Lock()
	targets := make([][16]byte, 0, len(b.store.sandboxes))
	for target := range b.store.sandboxes {
		targets = append(targets, target)
	}
	b.store.mu.Unlock()
	for _, target := range targets {
		b.closeTarget(target)
	}
}
