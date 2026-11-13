// Package vmclient is the host frontend's client to a sandbox broker over
// the private transport sting-vzlaunch bridges to the guest vsock. It owns
// the serialized wire lifecycle: one authenticated v2 session admits
// create/diff/destroy directly and exec through the channel data phase —
// the same chain rt's sandbox calls use against the Linux backend.
package vmclient

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"net"
	"os"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"

	"github.com/lambda-run/Sting/internal/vmwire"
	"github.com/lambda-run/Sting/types"
)

// Config binds one serialized session: the host unix socket bridged to the
// guest, the authenticated identity, binding and required contract, and the
// request policy every admitted operation is charged against.
type Config struct {
	Sock     string
	Identity vmwire.TLSIdentity
	Binding  vmwire.Binding
	Required vmwire.Contract2
	Policy   vmwire.RequestPolicy
	LeaseTTL time.Duration
}

// Conn is one authenticated session. Admitted operations serialize on it;
// an exec admission relinquishes the session for the data phase and a
// fresh Connect is needed for further operations while it runs.
type Conn struct {
	conn    net.Conn
	ac      *vmwire.AdmissionClient2
	grant   vmwire.RequestGrant
	binding vmwire.Binding
	key     string // deployment identity from poolKey(cfg); set at Connect
}

// transientDial reports whether a unix-socket dial error is a transient
// connect failure worth one bounded retry — a refused/reset/aborted connect
// from a listener whose accept queue is momentarily full or a bridge whose
// backend conn is still draining. A refused dial carries no deterministic
// payload the way a bad cert does, so retrying it is honest.
func transientDial(err error) bool {
	var opErr *net.OpError
	if !errors.As(err, &opErr) {
		return false
	}
	return errors.Is(err, syscall.ECONNREFUSED) ||
		errors.Is(err, syscall.ECONNRESET) ||
		errors.Is(err, syscall.ECONNABORTED) ||
		errors.Is(err, os.ErrDeadlineExceeded) || opErr.Timeout()
}

// Connect dials the host socket and runs the pinned mutual-TLS v2 hello
// plus channel session negotiation. The returned Conn is not yet admitted;
// every op is charged against cfg.Policy through the admission exchange.
func Connect(ctx context.Context, cfg Config) (*Conn, error) {
	// A vsock-bridge accept can reset a fresh conn while the guest is busy —
	// a handshake aborted by conn death surfaces as ErrTLSAuth like a real
	// auth failure, so retry a couple of times before reporting it.
	var stream *vmwire.ReadyStream2
	var conn net.Conn
	var err error
	for i := 0; i < 4; i++ {
		if i > 0 {
			// A previous conn's guest-side close can still be draining —
			// the vsock listener resets new conns during teardown, so a
			// retry needs real spacing, not an immediate redial.
			time.Sleep(time.Duration(i*250) * time.Millisecond)
		}
		conn, err = net.Dial("unix", cfg.Sock)
		if err != nil {
			// A backlog-burst refused dial is as transient as a reset
			// handshake: retry it under the same bound rather than
			// hard-fail the op.
			if !transientDial(err) {
				return nil, fmt.Errorf("vmclient: dial %s: %w", cfg.Sock, err)
			}
			continue
		}
		stream, err = vmwire.Establish2(ctx, conn, false, cfg.Identity,
			cfg.Binding, cfg.Required)
		if err == nil {
			break
		}
		conn.Close()
		conn = nil
		if !errors.Is(err, vmwire.ErrTLSAuth) {
			return nil, fmt.Errorf("vmclient: establish: %w", err)
		}
	}
	if err != nil {
		if errors.Is(err, vmwire.ErrTLSAuth) {
			return nil, fmt.Errorf("vmclient: establish: %w", err)
		}
		return nil, fmt.Errorf("vmclient: dial %s: %w", cfg.Sock, err)
	}
	session, err := vmwire.NewChannelSession2(stream, cfg.Binding, false)
	if err != nil {
		conn.Close()
		return nil, fmt.Errorf("vmclient: session: %w", err)
	}
	ac, err := vmwire.NewAdmissionClient2(session)
	if err != nil {
		conn.Close()
		return nil, fmt.Errorf("vmclient: admission: %w", err)
	}
	expires := time.Now().Add(cfg.LeaseTTL)
	if cfg.LeaseTTL == 0 {
		expires = time.Now().Add(time.Hour)
	}
	return &Conn{conn: conn, ac: ac, binding: cfg.Binding, key: poolKey(cfg),
		grant: vmwire.RequestGrant{Policy: cfg.Policy, Expires: expires}}, nil
}

// Admit issues one non-channel operation — CreateSandbox, DiffSandbox or
// DestroySandbox — and waits for its completion reply. A refused admission
// or a Failed outcome is an error carrying the server's detail.
func (c *Conn) Admit(ctx context.Context, req vmwire.BrokerRequest) (vmwire.BrokerReply, error) {
	d, err := c.ac.Admit(ctx, c.grant, req, nil)
	if err != nil {
		return vmwire.BrokerReply{}, fmt.Errorf("vmclient: admit %d: %w", req.Operation, err)
	}
	if d != vmwire.AdmissionAccept2 {
		return vmwire.BrokerReply{}, fmt.Errorf("vmclient: admit %d refused: %d", req.Operation, d)
	}
	reply, err := c.ac.ReceiveReply(ctx)
	if err != nil {
		return vmwire.BrokerReply{}, fmt.Errorf("vmclient: reply %d: %w", req.Operation, err)
	}
	if reply.Outcome != vmwire.ReplySuccess {
		return reply, fmt.Errorf("vmclient: %d failed outcome=%d", req.Operation, reply.Outcome)
	}
	return reply, nil
}

// Create admits a fresh sandbox over target for project/environment.
func (c *Conn) Create(ctx context.Context, target [16]byte, project, env [32]byte) (vmwire.BrokerReply, error) {
	return c.CreateFlags(ctx, target, project, env, 0)
}

func (c *Conn) CreateFlags(ctx context.Context, target [16]byte, project, env [32]byte, flags vmwire.CreateFlag) (vmwire.BrokerReply, error) {
	return c.Admit(ctx, vmwire.BrokerRequest{Binding: c.binding, Target: target,
		Operation: vmwire.CreateSandbox,
		Create: &vmwire.CreateRequest{Contract: c.grant.Policy.Contract,
			Project: project, Environment: env, Flags: flags}})
}

// Commit admits a snapshot of target's workspace into the guest's named env.
func (c *Conn) Commit(ctx context.Context, target [16]byte, name string) (vmwire.BrokerReply, error) {
	return c.Admit(ctx, vmwire.BrokerRequest{Binding: c.binding, Target: target,
		Operation: vmwire.CommitSandbox, Env: &vmwire.EnvRequest{Name: name}})
}

// Load admits seeding target's workspace from the guest's named env.
func (c *Conn) Load(ctx context.Context, target [16]byte, name string) (vmwire.BrokerReply, error) {
	return c.Admit(ctx, vmwire.BrokerRequest{Binding: c.binding, Target: target,
		Operation: vmwire.LoadSandbox, Env: &vmwire.EnvRequest{Name: name}})
}

// Binding returns the session's authenticated binding.
func (c *Conn) Binding() vmwire.Binding { return c.binding }

// Diff admits a diff of target's sandbox bound to the baseline digest.
func (c *Conn) Diff(ctx context.Context, target [16]byte, baseline [32]byte) (vmwire.BrokerReply, error) {
	return c.Admit(ctx, vmwire.BrokerRequest{Binding: c.binding, Target: target,
		Operation: vmwire.DiffSandbox, Baseline: baseline})
}

// envDoc reads an env-management result back through a provisioning exec:
// ListEnvs and ManageEnv persist their JSON to a per-target sidecar in the
// guest's /var/sting/pub, like the diff entries — a dedicated dir so it can
// be host-mounted into env-mode sandboxes without covering their workspace.
func (c *Conn) envDoc(ctx context.Context, target [16]byte, out any) error {
	path := "/var/sting/pub/env-" + hex.EncodeToString(target[:]) + ".json"
	data, err := c.execCapture(ctx, target, []string{"/bin/cat", path})
	if err != nil {
		return err
	}
	if err := json.Unmarshal(data, out); err != nil {
		return fmt.Errorf("vmclient: env result: %w", err)
	}
	return nil
}

// Envs admits a list of the guest broker's named env snapshots and reads
// back the result document — names, sizes, mtimes and integrity problems.
func (c *Conn) Envs(ctx context.Context, target [16]byte) (*types.EnvList, error) {
	reply, err := c.Admit(ctx, vmwire.BrokerRequest{Binding: c.binding, Target: target,
		Operation: vmwire.ListEnvs})
	if err != nil {
		return nil, err
	}
	list := &types.EnvList{}
	if reply.Files == 0 {
		return list, nil
	}
	if err := c.envDoc(ctx, target, list); err != nil {
		return nil, err
	}
	return list, nil
}

// EnvManage admits one env maintenance action — stat, diff, gc or
// rollback — and reads back its result document.
func (c *Conn) EnvManage(ctx context.Context, target [16]byte, action vmwire.EnvAction, name, name2 string) (*types.EnvManageResult, error) {
	if _, err := c.Admit(ctx, vmwire.BrokerRequest{Binding: c.binding, Target: target,
		Operation: vmwire.ManageEnv, Manage: &vmwire.ManageEnvRequest{Action: action, Name: name, Name2: name2}}); err != nil {
		// A failed outcome leaves its reason in the sidecar; surface it
		// over the bare outcome the reply carries.
		res := &types.EnvManageResult{}
		if c.envDoc(ctx, target, res) == nil && res.Error != "" {
			return nil, fmt.Errorf("vmclient: %s", res.Error)
		}
		return nil, err
	}
	res := &types.EnvManageResult{}
	if err := c.envDoc(ctx, target, res); err != nil {
		return nil, err
	}
	return res, nil
}

// DiffEntries returns the sandbox's guest-side change list: the daemon
// persists each computed diff to a sidecar in the guest's /var/sting/pub,
// which this reads back through a provisioning exec.
func (c *Conn) DiffEntries(ctx context.Context, target [16]byte, baseline [32]byte) ([]types.Change, error) {
	if _, err := c.Diff(ctx, target, baseline); err != nil {
		return nil, err
	}
	path := "/var/sting/pub/diff-" + hex.EncodeToString(target[:]) + ".json"
	out, err := c.execCapture(ctx, target,
		[]string{"/bin/cat", path})
	if err != nil {
		return nil, err
	}
	var changes []types.Change
	if err := json.Unmarshal(out, &changes); err != nil {
		return nil, fmt.Errorf("vmclient: diff entries: %w", err)
	}
	return changes, nil
}

// execCapture runs a command in the sandbox and returns its stdout — the
// provisioning read path used for diff entries and file fetch.
func (c *Conn) execCapture(ctx context.Context, target [16]byte, argv []string) ([]byte, error) {
	ed, err := c.Exec(ctx, vmwire.BrokerRequest{Binding: c.binding, Target: target,
		Operation: vmwire.ExecSandbox,
		Exec: &vmwire.ExecRequest{Stdin: 1, Stdout: 2, Stderr: 3, Cwd: "",
			Argv: argv, Env: []vmwire.EnvEntry{{Name: "PATH", Value: "/bin:/sbin"}}}},
		[]vmwire.WindowChannel{
			{ID: 1, Capacity: 4096, Direction: vmwire.WindowSend},
			{ID: 2, Capacity: vmwire.MaxChannelWindow, Direction: vmwire.WindowReceive},
			{ID: 3, Capacity: 16384, Direction: vmwire.WindowReceive},
		})
	if err != nil {
		return nil, err
	}
	var stdout strings.Builder
	if err := ed.GrantCredit(ctx, 2, vmwire.MaxChannelWindow); err != nil {
		return nil, err
	}
	if err := ed.GrantCredit(ctx, 3, 16384); err != nil {
		return nil, err
	}
	if err := ed.SendEnd(ctx, 1); err != nil {
		return nil, err
	}
	// A terminal reply ends the data phase pre-settlement — WaitReply
	// drains it from the session stash.
	for !ed.ChannelsSettled() && !ed.ReplyPending() {
		pollCtx, cancel := context.WithTimeout(ctx, 50*time.Millisecond)
		rerr := ed.Poll(pollCtx, func(ev vmwire.ChannelEvent2) error {
			if ev.Kind == vmwire.Data && ev.Channel == 2 {
				stdout.Write(ev.Data)
			}
			return nil
		})
		cancel()
		if rerr != nil && !errors.Is(rerr, vmwire.ErrIdle) {
			return nil, rerr
		}
		if ed.ReplyPending() {
			break
		}
		// Maintenance sends wait for an idle beat: a just-delivered frame
		// means more inbound may be queued, and a send racing the peer's
		// post-reply close would fence the owner.
		if !errors.Is(rerr, vmwire.ErrIdle) {
			continue
		}
		// The peer's send window must stay open on every free byte of
		// receive capacity, not only on bytes data just released — queued
		// peer output can outlive a drained window and never publish End.
		// An ended lane is skipped by ledger flag, not by observed frames:
		// any earlier Poll may already have consumed its End.
		for _, ch := range ed.ReceiveChannels() {
			ended, settled, drained, ok := ed.RecvFlags(ch)
			if !ok {
				continue
			}
			if !ended {
				credit, buffered, limit, ok := ed.RecvWindow(ch)
				if !ok {
					continue
				}
				if free := limit - credit - buffered; free > 0 {
					if err := ed.GrantCredit(ctx, ch, free); err != nil && !errors.Is(err, vmwire.ErrQueueFull) {
						return nil, err
					}
				}
			}
			if settled && !drained {
				if err := ed.SendDrained(ctx, ch); err != nil && !errors.Is(err, vmwire.ErrQueueFull) {
					return nil, err
				}
			}
		}
	}
	reply, err := ed.WaitReply(ctx, time.Now().Add(time.Minute))
	if err != nil {
		return nil, err
	}
	if reply.Outcome != vmwire.ReplySuccess {
		return nil, fmt.Errorf("vmclient: exec failed: outcome %d", reply.Outcome)
	}
	return []byte(stdout.String()), nil
}

// Fetch streams one workspace entry back through an exec: a one-line header
// carries the kind and metadata ("L <target>" for a symlink, "D <octal mode>"
// for a directory, "F <octal mode>" for a regular file); a regular file's
// bytes follow verbatim. It returns the content, permission bits and symlink
// target — for a symlink the content is nil and the target is set instead.
func (c *Conn) Fetch(ctx context.Context, target [16]byte, path string) (content []byte, mode uint32, link string, isDir bool, err error) {
	q := "'" + strings.ReplaceAll(path, "'", "'\\''") + "'"
	// stat/readlink are coreutils on full guests but only busybox applets
	// (no /bin links) on the seeded no-NIC image: try the bare name first,
	// then dispatch through busybox.
	out, err := c.execCapture(ctx, target, []string{"/bin/sh", "-c",
		"p=" + q + "; if [ -L \"$p\" ]; then printf 'L %s\\n' \"$(readlink -- \"$p\" 2>/dev/null || busybox readlink -- \"$p\")\"; " +
			"elif [ -d \"$p\" ]; then printf 'D %s\\n' \"$(stat -c %a -- \"$p\" 2>/dev/null || busybox stat -c %a -- \"$p\")\"; " +
			"else printf 'F %s\\n' \"$(stat -c %a -- \"$p\" 2>/dev/null || busybox stat -c %a -- \"$p\")\"; cat -- \"$p\"; fi"})
	if err != nil {
		return nil, 0, "", false, err
	}
	i := bytes.IndexByte(out, '\n')
	if i < 0 {
		return nil, 0, "", false, errors.New("vmclient: fetch: short response")
	}
	head, rest := string(out[:i]), out[i+1:]
	if strings.HasPrefix(head, "L ") {
		return nil, 0, head[2:], false, nil
	}
	if strings.HasPrefix(head, "D ") || strings.HasPrefix(head, "F ") {
		m, merr := strconv.ParseUint(head[2:], 8, 32)
		if merr != nil {
			return nil, 0, "", false, fmt.Errorf("vmclient: fetch mode: %w", merr)
		}
		if head[0] == 'D' {
			return nil, uint32(m), "", true, nil
		}
		return rest, uint32(m), "", false, nil
	}
	return nil, 0, "", false, errors.New("vmclient: fetch: bad response header")
}

// Destroy admits a destroy of target's sandbox.
func (c *Conn) Destroy(ctx context.Context, target [16]byte) (vmwire.BrokerReply, error) {
	return c.Admit(ctx, vmwire.BrokerRequest{Binding: c.binding, Target: target,
		Operation: vmwire.DestroySandbox})
}

// ExecData owns the channel data phase for one admitted exec. Stdin,
// stdout and stderr ride the admitted lanes; settlement ends the phase and
// the completion reply follows through WaitReply.
type ExecData struct {
	d         *vmwire.ChannelData2
	agreement *vmwire.AdmissionAgreement2
}

// Exec issues an exec admission with channel lanes and relinquishes the
// session for the data phase. key binds the channel plan to the admitted
// request (Request must equal the request's own sequence position).
func (c *Conn) Exec(ctx context.Context, req vmwire.BrokerRequest,
	lanes []vmwire.WindowChannel) (*ExecData, error) {
	d, err := c.ac.Admit(ctx, c.grant, req, lanes)
	if err != nil {
		return nil, fmt.Errorf("vmclient: exec admit: %w", err)
	}
	if d != vmwire.AdmissionAccept2 {
		return nil, fmt.Errorf("vmclient: exec refused: %d", d)
	}
	ds, err := c.ac.TakeSession()
	if err != nil {
		return nil, fmt.Errorf("vmclient: take session: %w", err)
	}
	agreement := c.ac.Agreement()
	cd, err := vmwire.NewChannelData2(ds, agreement.Key())
	if err != nil {
		return nil, fmt.Errorf("vmclient: channel data: %w", err)
	}
	return &ExecData{d: cd, agreement: agreement}, nil
}

func (e *ExecData) GrantCredit(ctx context.Context, ch uint32, n uint32) error {
	return e.d.GrantCredit(ctx, ch, n)
}
func (e *ExecData) SendEnd(ctx context.Context, ch uint32) error {
	return e.d.SendEnd(ctx, ch)
}
func (e *ExecData) SendDrained(ctx context.Context, ch uint32) error {
	return e.d.SendDrained(ctx, ch)
}

// SendSignal asks the broker to signal the exec's guest process group —
// the only way to reach an in-flight exec, since dispatch serializes all
// requests and a second control connection would queue behind this one.
func (e *ExecData) SendSignal(ctx context.Context, sig uint8) error {
	return e.d.SendSignal(ctx, sig)
}

// SendCredit returns the committed peer credit for a data send on ch.
func (e *ExecData) SendCredit(ch uint32) (uint32, bool) { return e.d.SendCredit(ch) }
func (e *ExecData) RecvWindow(ch uint32) (credit, buffered, limit uint32, ok bool) {
	return e.d.RecvWindow(ch)
}
func (e *ExecData) ReceiveChannels() []uint32 { return e.d.ReceiveChannels() }

// RecvFlags returns one receive lane's committed end/settle/drain flags —
// the ledger's authoritative state, regardless of which earlier Poll
// callback consumed the lane's End frame.
func (e *ExecData) RecvFlags(ch uint32) (ended, settled, drained, ok bool) {
	return e.d.RecvFlags(ch)
}
func (e *ExecData) SendData(ctx context.Context, ch uint32, b []byte) error {
	return e.d.SendData(ctx, ch, b)
}
func (e *ExecData) Receive(ctx context.Context, deliver func(vmwire.ChannelEvent2) error) error {
	return e.d.Receive(ctx, deliver)
}

// Poll performs one idle-tolerant receive bounded by ctx's deadline: an
// empty wait returns ErrIdle without fencing, so a caller can interleave
// outbound work while lanes settle.
func (e *ExecData) Poll(ctx context.Context, deliver func(vmwire.ChannelEvent2) error) error {
	return e.d.Poll(ctx, deliver)
}
func (e *ExecData) ChannelsSettled() bool { return e.d.ChannelsSettled() }

// ReplyPending reports a terminal reply already stashed on the session —
// a dispatch failure owes ReplyFailed before lanes settle. Data loops must
// stop on it: waiting for settlement would hang, and an ancillary Poll
// (sendRetry's drain, waitCredit) may already have consumed the event.
func (e *ExecData) ReplyPending() bool { return e.d.ReplyStashed() == true }

// WaitReply reads the exec completion reply once lanes settle. expires
// bounds the wait; the reply carries termination, exit code and signal.
func (e *ExecData) WaitReply(ctx context.Context, expires time.Time) (vmwire.BrokerReply, error) {
	rc, err := vmwire.NewReplyClient2(e.d, e.agreement, expires)
	if err != nil {
		return vmwire.BrokerReply{}, fmt.Errorf("vmclient: reply client: %w", err)
	}
	reply, err := rc.Receive(ctx)
	if err != nil {
		return vmwire.BrokerReply{}, fmt.Errorf("vmclient: exec reply: %w", err)
	}
	return reply, nil
}

// Close drops the session; the daemon revokes the target/content lease on
// transport EOF so the next serialized Connect can issue a fresh one.
func (c *Conn) Close() error {
	if c.conn == nil {
		return errors.New("vmclient: closed")
	}
	err := c.conn.Close()
	c.conn = nil
	return err
}

/* ---- warm session pool ----
 * Connect's dial + mutual-TLS + hello + session-negotiation chain is the
 * expensive part of a sandbox op and produces a conn whose admission
 * exchange stays live across serialized non-exec operations. Pool keeps a
 * bounded set of those authenticated conns warm, keyed by the deployment
 * identity they were dialled for, so a redeployed broker never receives a
 * stale session. Checkout is exclusive — one conn serves one serialized op
 * (or one exec's whole data phase) at a time. */

// poolKey is the deployment identity a warm session may serve: the dial
// socket, the pinned TLS material, the session binding and every
// deployment-level field a request is charged against. The per-sandbox
// target instance (policy Target's low half) is deliberately absent — the
// wire binds the namespace's high half only, and rebind installs the
// checkout's own instance policy.
func poolKey(cfg Config) string {
	h := sha256.New()
	h.Write([]byte(cfg.Sock))
	h.Write([]byte{0})
	h.Write(cfg.Identity.CertificatePEM)
	h.Write([]byte{0})
	h.Write(cfg.Identity.PrivateKeyPEM)
	h.Write([]byte{0})
	h.Write(cfg.Identity.PeerCertificatePEM)
	h.Write([]byte{0})
	h.Write([]byte(cfg.Identity.PeerName))
	var b [8]byte
	u64 := func(v uint64) { binary.BigEndian.PutUint64(b[:], v); h.Write(b[:]) }
	u64(uint64(cfg.Required.Contract.Capabilities))
	u64(cfg.Required.Contract.MemoryBytes)
	u64(uint64(cfg.Required.Contract.Pids))
	u64(cfg.Required.ChannelBudget.AggregateBytes)
	u64(uint64(cfg.Required.ChannelBudget.PerChannelBytes))
	u64(uint64(cfg.Required.ChannelBudget.Channels))
	for _, p := range []struct{ vmwire.Binding }{
		{cfg.Binding}, {cfg.Policy.Binding},
	} {
		h.Write(p.Session[:])
		h.Write(p.Incarnation[:])
	}
	h.Write(cfg.Policy.Target[:8])
	h.Write(cfg.Policy.Project[:])
	h.Write(cfg.Policy.Environment[:])
	h.Write(cfg.Policy.Baseline[:])
	u64(uint64(cfg.Policy.Contract.Capabilities))
	u64(cfg.Policy.Contract.MemoryBytes)
	u64(uint64(cfg.Policy.Contract.Pids))
	u64(uint64(cfg.Policy.Allowed))
	return hex.EncodeToString(h.Sum(nil))
}

// reusable reports whether the conn still owns a live, idle serialized
// control session — the only state the pool may hand to another op: an
// exec's data phase, a protocol fence or a dead transport all end it.
func (c *Conn) reusable() bool {
	return c != nil && c.conn != nil && c.ac != nil && c.ac.Live()
}

// rebind re-points the conn's retained grant at the checkout's policy. The
// pool key guarantees every deployment-level field already matches; what
// differs is the per-sandbox target instance and the lease deadline.
func (c *Conn) rebind(cfg Config) {
	c.grant.Policy = cfg.Policy
	ttl := cfg.LeaseTTL
	if ttl <= 0 {
		ttl = time.Hour
	}
	c.grant.Expires = time.Now().Add(ttl)
}

const (
	// warmPoolCap bounds idle conns — each pins a broker-side lease until
	// closed, so the pool must not grow with op count.
	warmPoolCap = 4
	// warmPoolIdleTTL stays below the broker's three-second lease handover:
	// an idle pooled conn still pins its binding's one live lease, and a
	// foreign process's Issue must not wait past the handover for it.
	warmPoolIdleTTL = 1500 * time.Millisecond
	// warmPoolTakeWait bounds a take's wait for a checked-out conn to come
	// back — under one-lease-per-binding a concurrent fresh dial deadlocks
	// on the live lease, so same-process checkout serializes through the
	// pool instead.
	warmPoolTakeWait = 500 * time.Millisecond
)

type warmConn struct {
	conn  *Conn
	timer *time.Timer
}

// Pool is a bounded set of warm serialized sessions to one broker
// deployment. It is safe for concurrent use; each checked-out conn is
// exclusively owned until Put.
type Pool struct {
	mu   sync.Mutex
	wake chan struct{} // closed and remade on each Put to broadcast
	idle []*warmConn
	// dial and live are test seams; production leaves them nil.
	dial func(context.Context, Config) (*Conn, error)
	live func(*Conn) bool
}

func NewPool() *Pool { return &Pool{wake: make(chan struct{})} }

func (p *Pool) liveConn(c *Conn) bool {
	if p.live != nil {
		return p.live(c)
	}
	return c.reusable()
}

// Get checks out one serialized session for cfg's deployment: a warm
// pooled conn when the pool holds a live, key-matched one, else a fresh
// Connect. A conn held by another op briefly blocks the take — under the
// broker's one-lease-per-binding a concurrent fresh dial would deadlock on
// the live lease — so same-process checkout serializes through the pool.
func (p *Pool) Get(ctx context.Context, cfg Config) (*Conn, error) {
	key := poolKey(cfg)
	deadline := time.Now().Add(warmPoolTakeWait)
	for {
		p.mu.Lock()
		if p.wake == nil {
			p.wake = make(chan struct{})
		}
		var found *warmConn
		var dead []*warmConn
		kept := p.idle[:0]
		for _, w := range p.idle {
			switch {
			case !p.liveConn(w.conn):
				dead = append(dead, w)
			case found == nil && w.conn.key == key:
				found = w
			default:
				kept = append(kept, w)
			}
		}
		p.idle = kept
		wake := p.wake
		p.mu.Unlock()
		for _, w := range dead {
			w.timer.Stop()
			w.conn.Close()
		}
		if found != nil {
			found.timer.Stop()
			found.conn.rebind(cfg)
			return found.conn, nil
		}
		if !time.Now().Before(deadline) {
			break
		}
		select {
		case <-wake:
		case <-ctx.Done():
			return nil, ctx.Err()
		case <-time.After(time.Until(deadline)):
		}
	}
	dial := p.dial
	if dial == nil {
		dial = Connect
	}
	return dial(ctx, cfg)
}

// Put returns a checked-out conn to the pool when it still owns a live,
// idle control session; a spent or fenced conn is closed instead.
func (p *Pool) Put(c *Conn) {
	if c == nil {
		return
	}
	p.mu.Lock()
	if p.wake == nil {
		p.wake = make(chan struct{})
	}
	if len(p.idle) < warmPoolCap && c.key != "" && p.liveConn(c) {
		w := &warmConn{conn: c}
		w.timer = time.AfterFunc(warmPoolIdleTTL, func() { p.expire(w) })
		p.idle = append(p.idle, w)
		close(p.wake)
		p.wake = make(chan struct{})
		p.mu.Unlock()
		return
	}
	p.mu.Unlock()
	c.Close()
}

// expire evicts an idle conn once its broker-lease hazard window ends. A
// take that claimed the entry first wins — the timer then no-ops rather
// than closing a checked-out conn.
func (p *Pool) expire(w *warmConn) {
	p.mu.Lock()
	removed := false
	for i, e := range p.idle {
		if e == w {
			p.idle = append(p.idle[:i], p.idle[i+1:]...)
			removed = true
			break
		}
	}
	p.mu.Unlock()
	if removed {
		w.conn.Close()
	}
}
