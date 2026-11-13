//go:build darwin

// Package sandbox implements the Darwin backend: Darwin has no user/mount
// namespaces, overlayfs or cgroup v2, so sandboxed tool execution runs in a
// managed Linux VM over the private no-NIC vsock transport (sting-vzlaunch
// + sting-vmbroker). The host project directory is uploaded into the guest
// workspace at create; writes stay inside the guest until Diff/Apply.
package sandbox

import (
	"archive/tar"
	"bytes"
	"context"
	"crypto/rand"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"net"
	"os"
	"path/filepath"
	"slices"
	"sort"
	"strings"
	"sync"
	"syscall"
	"time"

	"github.com/lambda-run/Sting/cgroup"
	"github.com/lambda-run/Sting/internal/fsat"
	"github.com/lambda-run/Sting/internal/vmclient"
	"github.com/lambda-run/Sting/internal/vmupload"
	"github.com/lambda-run/Sting/internal/vmwire"
	"github.com/lambda-run/Sting/proc"
	"github.com/lambda-run/Sting/types"
	"golang.org/x/sys/unix"
)

var ErrClosed = errors.New("sandbox: closed")

var errUnavailable = errors.New("sandbox: the VZ guest backend is not running (sting-vzlaunch serves the broker over the host socket)")

// Options selects the sandbox's resource and network profile; they map to
// the guest contract's memory/pid caps and network policy.
type Options struct {
	SizeBytes   int64
	SizePercent int
	NoNet       bool
	Tree        string
	EnvID       string
	// ExecUnconfined runs this sandbox's exec'd children in the broker's
	// context rather than the confined namespace sandbox — reserved for
	// the guest build helper, which needs mounts and chroots. Regular
	// sandbox workloads never set it.
	ExecUnconfined bool
}

// NewEnv reports the boundary: env-mode templates need Linux mount
// namespaces, which only the guest broker has.
func NewEnv(lower string, cfg TemplateConfig, opts Options) (*Sandbox, error) {
	return nil, errors.New("sandbox: env-mode templates need Linux mount namespaces")
}

// BackendConfig locates the guest broker and pins the deployment's request
// policy: the daemon's --target/--project/--environment/--baseline are the
// lease's bound digests, which the admission's policy must match.
type BackendConfig struct {
	Sock        string
	Identity    vmwire.TLSIdentity
	Binding     vmwire.Binding
	Target      [16]byte
	Project     [32]byte
	Environment [32]byte
	Baseline    [32]byte
}

var backend = struct {
	sync.Mutex
	cfg *BackendConfig
}{}

// Configure installs the guest broker connection used by every subsequent
// New/StartTemplate. It is trusted bootstrap data; call once at startup.
func Configure(cfg BackendConfig) {
	backend.Lock()
	defer backend.Unlock()
	backend.cfg = &cfg
}

func backendConfig() BackendConfig {
	backend.Lock()
	defer backend.Unlock()
	if backend.cfg == nil {
		if cfg, err := loadDeployment(); err == nil {
			backend.cfg = cfg
		} else {
			return BackendConfig{Sock: defaultSock()}
		}
	}
	return *backend.cfg
}

// deploymentFile is the bootstrap document vzlaunch publishes after
// provisioning the guest: the broker socket plus the binding and the
// create/diff digests the admission policy must match.
const deploymentFile = "deployment.json"

// defaultSock is where the bridge listens when no deployment.json says
// otherwise — under the 0700 deployment root so other local users cannot
// squat on or flood the guest's only transport.
func defaultSock() string {
	return filepath.Join(os.Getenv("HOME"), ".local", "share", "sting", "vmvz", "vz.sock")
}

// loadDeployment reads the deployment written beside the TLS directory
// (~/.local/share/sting/vmvz/deployment.json). Hex fields decode to their
// fixed digests; absent files are not an error — the caller falls back to
// the bare socket default.
func loadDeployment() (*BackendConfig, error) {
	root := filepath.Join(os.Getenv("HOME"), ".local", "share", "sting", "vmvz")
	p := filepath.Join(root, deploymentFile)
	data, err := os.ReadFile(p)
	if err != nil {
		return nil, err
	}
	var d struct {
		Sock    string `json:"sock"`
		Binding struct {
			Session     string `json:"session"`
			Incarnation string `json:"incarnation"`
		} `json:"binding"`
		Target      string `json:"target"`
		Project     string `json:"project"`
		Environment string `json:"environment"`
		Baseline    string `json:"baseline"`
	}
	if err := json.Unmarshal(data, &d); err != nil {
		return nil, fmt.Errorf("sandbox: deployment: %w", err)
	}
	cfg := &BackendConfig{Sock: defaultSock()}
	if d.Sock != "" {
		cfg.Sock = d.Sock
	}
	dec := func(dst []byte, s string) error {
		b, err := hex.DecodeString(s)
		if err != nil || len(b) != len(dst) {
			return fmt.Errorf("sandbox: deployment: bad digest %q", s)
		}
		copy(dst, b)
		return nil
	}
	if err := dec(cfg.Binding.Session[:], d.Binding.Session); err != nil {
		return nil, err
	}
	if err := dec(cfg.Binding.Incarnation[:], d.Binding.Incarnation); err != nil {
		return nil, err
	}
	if err := dec(cfg.Target[:], d.Target); err != nil {
		return nil, err
	}
	if err := dec(cfg.Project[:], d.Project); err != nil {
		return nil, err
	}
	if err := dec(cfg.Environment[:], d.Environment); err != nil {
		return nil, err
	}
	if err := dec(cfg.Baseline[:], d.Baseline); err != nil {
		return nil, err
	}
	return cfg, nil
}

// defaultIdentity loads the deployment's pinned client identity.
func defaultIdentity() (vmwire.TLSIdentity, error) {
	root := filepath.Join(os.Getenv("HOME"), ".local", "share", "sting", "vmvz", "tls")
	rd := func(name string) ([]byte, error) { return os.ReadFile(filepath.Join(root, name)) }
	cert, err := rd("client.crt")
	if err != nil {
		return vmwire.TLSIdentity{}, err
	}
	key, err := rd("client.key")
	if err != nil {
		return vmwire.TLSIdentity{}, err
	}
	peer, err := rd("broker.crt")
	if err != nil {
		return vmwire.TLSIdentity{}, err
	}
	return vmwire.TLSIdentity{CertificatePEM: cert, PrivateKeyPEM: key,
		PeerCertificatePEM: peer, PeerName: "broker.sting.invalid"}, nil
}

// Supported reports whether the VZ guest backend is reachable: the host
// socket exists and a connection can be made. It does not launch the VM.
func Supported() error {
	cfg := backendConfig()
	conn, err := net.DialTimeout("unix", cfg.Sock, 2*time.Second)
	if err != nil {
		return fmt.Errorf("%w: %v", errUnavailable, err)
	}
	conn.Close()
	return nil
}

// Sandbox is one created guest sandbox bound to a host project directory.
// It holds no connection: every operation checks a serialized session out
// of the warm pool against the persistent target — the wire model admits
// non-channel ops freely but an exec relinquishes its session for the data
// phase.
type Sandbox struct {
	mu       sync.Mutex
	cfg      vmclient.Config
	target   [16]byte
	lower    string // host project dir; the guest workspace mirrors it
	opts     Options
	manifest *vmupload.Manifest // upload-time snapshot; Apply's baseline
	closed   bool
	atClose  []func()
}

// connPool is the process's warm-session pool: a checked-out conn serves
// one serialized op (or one exec's whole data phase), then goes back while
// its admission session is still live — the dial/TLS/hello/admission chain
// runs once per conn instead of once per op.
var connPool = vmclient.NewPool()

// conn checks out one serialized session for an operation — a warm pooled
// conn for this deployment when the pool has one, else a fresh Connect;
// callers release it with releaseConn.
func (s *Sandbox) conn(ctx context.Context) (*vmclient.Conn, error) {
	return connPool.Get(ctx, s.cfg)
}

// releaseConn returns a checked-out conn to the warm pool while it is
// still reusable; a spent or fenced conn is closed instead.
func releaseConn(c *vmclient.Conn) { connPool.Put(c) }

// guestWSRoot is the broker's workspace root inside the guest; workspaces
// materialize as ws-<target> beneath it and named envs live in envs/.
const guestWSRoot = "/var/sting/ws"

// wsPath is the sandbox's workspace mount inside the guest — the daemon
// materializes it as /var/sting/ws/ws-<target>.
func (s *Sandbox) wsPath() string {
	return guestWSRoot + "/ws-" + hex.EncodeToString(s.target[:])
}

var seq uint32

// New uploads the host project into a fresh guest workspace and admits a
// sandbox over it. The target is a random 16-byte id scoped to this process.
func New(lower string, opts Options) (*Sandbox, error) {
	abs, err := filepath.Abs(lower)
	if err != nil {
		return nil, err
	}
	cfg := backendConfig()
	identity := cfg.Identity
	if len(identity.CertificatePEM) == 0 {
		identity, err = defaultIdentity()
		if err != nil {
			return nil, fmt.Errorf("sandbox: %w", err)
		}
	}
	// A pinned deployment (cfg.Target nonzero) gives every sandbox the
	// deployment's single target; a wildcard one gives each sandbox a fresh
	// target so concurrent agent and judge workspaces never share a ws.
	// cfg.Target is the deployment's namespace: its high half is the
	// deployment ID, the low half is this instance's ID. Every sandbox gets
	// a distinct instance so concurrent agent/judge workspaces never share
	// a guest ws, while staying inside the deployment's namespace.
	var target [16]byte
	copy(target[:8], cfg.Target[:8])
	if _, err := rand.Read(target[8:]); err != nil {
		return nil, fmt.Errorf("sandbox: target: %w", err)
	}
	project, env, base := cfg.Project, cfg.Environment, cfg.Baseline
	contract := vmwire.Contract{Capabilities: vmwire.RequiredIsolation,
		MemoryBytes: uint64(max(1<<30, opts.SizeBytes)), Pids: 64}
	vcfg := vmclient.Config{
		Sock: cfg.Sock, Identity: identity, Binding: cfg.Binding,
		Required: vmwire.Contract2{Contract: contract,
			ChannelBudget: vmwire.ChannelBudget{AggregateBytes: 3 * vmwire.MaxChannelWindow,
				PerChannelBytes: vmwire.MaxChannelWindow, Channels: 3}},
		Policy: vmwire.RequestPolicy{Binding: cfg.Binding, Target: target,
			Project: project, Environment: env, Baseline: base,
			Contract: contract, Allowed: vmwire.AllOperations},
		LeaseTTL: time.Hour,
	}
	ctx := context.Background()
	sb := &Sandbox{cfg: vcfg, target: target, lower: abs, opts: opts}
	conn, err := sb.conn(ctx)
	if err != nil {
		return nil, fmt.Errorf("sandbox: %w", err)
	}
	// Env sandboxes are seeded from a named guest env instead of an upload.
	// The lease registry admits one live lease per binding, so a second
	// concurrent conn can never Issue while this one is open: Load and
	// Create serialize on the same session like any control ops.
	if opts.EnvID != "" {
		if _, lerr := conn.Load(ctx, target, opts.EnvID); lerr != nil {
			releaseConn(conn)
			// The failed reply carries no message; the broker parks the
			// reason in the target's env sidecar — read it through a
			// throwaway sandbox like EnvManage's failure path.
			if msg := envOpError(target); msg != "" {
				return nil, fmt.Errorf("sandbox: env %q: %s", opts.EnvID, msg)
			}
			return nil, fmt.Errorf("sandbox: env %q: %w", opts.EnvID, lerr)
		}
	}
	// A net-enabled sandbox shares the broker's netns so its loopback
	// connects reach the guest CONNECT proxy (--vsock-forward), which
	// bridges to the host over vsock — the no-NIC guest has no other
	// outbound path. NoNet sandboxes keep the private netns.
	var createFlags vmwire.CreateFlag
	if !opts.NoNet {
		createFlags = vmwire.ShareNetns
	}
	if opts.ExecUnconfined {
		createFlags |= vmwire.ExecUnconfined
	}
	_, cerr := conn.CreateFlags(ctx, target, project, env, createFlags)
	releaseConn(conn)
	if cerr != nil {
		return nil, fmt.Errorf("sandbox: %w", cerr)
	}
	if opts.EnvID == "" {
		// Upload the host project's captured manifest into the workspace.
		// A failed upload still owes the guest a Destroy — without it the
		// created sandbox survives until the broker's lease TTL reaps it.
		if err := sb.upload(ctx); err != nil {
			_ = sb.Close()
			return nil, fmt.Errorf("sandbox: upload: %w", err)
		}
	}
	return sb, nil
}

// upload captures the host project and writes it into the guest workspace:
// directories and links through a provisioning exec, regular files by
// streaming their bytes over the exec stdin lane into `cat > path`.
func (s *Sandbox) upload(ctx context.Context) error {
	m, err := vmupload.Capture(s.lower)
	if err != nil {
		return err
	}
	s.manifest = m
	if len(m.Entries) == 0 {
		return nil // empty project: nothing to seed
	}
	// One exec carries the whole tree as a tar stream on the stdin lane:
	// per-file execs cost a full admission roundtrip each and a large
	// manifest's provisioning script does not fit an exec argv.
	return s.uploadTree(ctx)
}

// uploadTree streams the project as one ustar archive into `busybox tar -x`
// in the guest workspace.
func (s *Sandbox) uploadTree(ctx context.Context) error {
	return s.streamTar(ctx, []string{"/bin/sh", "-c",
		"cd " + shellQ(s.wsPath()) + " && exec busybox tar -xf -"}, s.lower)
}

// streamTar runs argv on the target feeding it the ustar archive of root
// on the stdin lane. The lane's credit refill keeps the stream bounded:
// sendStream only writes inside committed peer credit while the broker
// re-grants drained bytes.
func (s *Sandbox) streamTar(ctx context.Context, argv []string, root string) error {
	conn, err := s.conn(ctx)
	if err != nil {
		return err
	}
	defer releaseConn(conn)
	ed, err := conn.Exec(ctx, vmwire.BrokerRequest{Binding: s.cfg.Binding,
		Target: s.target, Operation: vmwire.ExecSandbox,
		Exec: &vmwire.ExecRequest{Stdin: 1, Stdout: 2, Stderr: 3, Cwd: "",
			Argv: argv,
			Env:  []vmwire.EnvEntry{{Name: "PATH", Value: "/bin:/sbin"}}}},
		[]vmwire.WindowChannel{
			{ID: 1, Capacity: vmwire.MaxChannelWindow, Direction: vmwire.WindowSend},
			{ID: 2, Capacity: 8192, Direction: vmwire.WindowReceive},
			{ID: 3, Capacity: 16384, Direction: vmwire.WindowReceive},
		})
	if err != nil {
		return err
	}
	_ = ed.GrantCredit(ctx, 2, 8192)
	_ = ed.GrantCredit(ctx, 3, 16384)
	tw := tar.NewWriter(&laneWriter{ctx: ctx, ed: ed, ch: 1})
	err = tarDir(tw, root)
	cerr := tw.Close()
	_ = ed.SendEnd(ctx, 1)
	if err != nil {
		return err
	}
	if cerr != nil {
		return cerr
	}
	if err := drain(ed); err != nil {
		return fmt.Errorf("sandbox: drain: %w", err)
	}
	reply, err := ed.WaitReply(ctx, time.Now().Add(2*time.Minute))
	if err != nil {
		return err
	}
	if reply.Outcome != vmwire.ReplySuccess || reply.ExitCode != 0 {
		return fmt.Errorf("sandbox: upload: %v/%d", reply.Outcome, reply.ExitCode)
	}
	return nil
}

// installEnv publishes the host-built tree into the guest env store as
// <workspaceRoot>/envs/<name>: like Commit the swap is atomic — the tree
// lands in <name>.tmp, the .sting-rootfs marker flags it a rootfs env for
// the broker's Load, a replaced env moves to gens/<name> for rollback and
// the tmp dir renames into place.
func (s *Sandbox) installEnv(ctx context.Context, tree, name string) error {
	envs := guestWSRoot + "/envs"
	env := shellQ(envs + "/" + name)
	tmp := shellQ(envs + "/" + name + ".tmp")
	gen := shellQ(guestWSRoot + "/gens/" + name)
	// chown -R flattens the host uids tar preserved: a rootfs wants root
	// ownership anyway and env sandboxes run in a user namespace where
	// inodes on the broker's store are only writable when owner-matched —
	// foreign-owned lowers cannot copy up.
	script := "umask 022; mkdir -p " + shellQ(envs) + " " + shellQ(guestWSRoot+"/gens") +
		" && rm -rf " + tmp + " && mkdir " + tmp +
		" && cd " + tmp + " && busybox tar -xf - && touch .sting-rootfs" +
		" && chown -R 0:0 ." +
		" && cd / && rm -rf " + gen +
		" && if test -e " + env + "; then mv " + env + " " + gen + "; fi" +
		" && mv " + tmp + " " + env
	return s.streamTar(ctx, []string{"/bin/sh", "-c", script}, tree)
}

// tarDir writes the tree at root as ustar into w, matching the manifest
// walk: lexical order, symlinks preserved as links, regular files only.
func tarDir(tw *tar.Writer, root string) error {
	return filepath.WalkDir(root, func(path string, d fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		rel, err := filepath.Rel(root, path)
		if err != nil || rel == "." {
			return err
		}
		info, err := d.Info()
		if err != nil {
			return err
		}
		var link string
		if info.Mode()&os.ModeSymlink != 0 {
			link, err = os.Readlink(path)
			if err != nil {
				return err
			}
		}
		if !d.IsDir() && !info.Mode().IsRegular() && info.Mode()&os.ModeSymlink == 0 {
			return fmt.Errorf("sandbox: upload: unsupported entry %s", rel)
		}
		hdr, err := tar.FileInfoHeader(info, link)
		if err != nil {
			return err
		}
		hdr.Name = filepath.ToSlash(rel)
		if err := tw.WriteHeader(hdr); err != nil {
			return err
		}
		if !info.Mode().IsRegular() {
			return nil
		}
		f, restore, err := gbReadFile(path, info.Mode())
		if err != nil {
			return err
		}
		_, err = io.Copy(tw, f)
		f.Close()
		restore()
		return err
	})
}

// laneWriter adapts one channel lane to io.Writer for the tar streamer,
// credit-bounded through sendStream on every chunk.
type laneWriter struct {
	ctx context.Context
	ed  *vmclient.ExecData
	ch  uint32
}

func (w *laneWriter) Write(p []byte) (int, error) {
	if err := sendStream(w.ctx, w.ed, w.ch, p); err != nil {
		return 0, err
	}
	return len(p), nil
}

func shellQ(s string) string { return "'" + strings.ReplaceAll(s, "'", "'\\''") + "'" }

// materializeFiles delivers spec.Files beyond stdio (fds 3+) to the guest:
// the wire only carries the three channel lanes, so each extra descriptor's
// content is streamed into the workspace and its fd-path references in argv
// and env are rewritten to the guest-visible path. This is what lets a host
// fd like the shell's memfd rcfile reach a remote child.
func (s *Sandbox) materializeFiles(ctx context.Context, spec proc.Spec, argv []string, env []vmwire.EnvEntry) error {
	if err := s.execShell(ctx, "mkdir -p "+shellQ(s.wsPath()+"/.sting-files")); err != nil {
		return err
	}
	for i := 3; i < len(spec.Files); i++ {
		f := spec.Files[i]
		if f == nil {
			continue
		}
		fi, serr := f.Stat()
		if serr != nil || !fi.Mode().IsRegular() {
			// Only regular files materialize: pipes are live shell
			// channels that ride the wire through sting-sh, not bytes
			// uploaded to a path.
			continue
		}
		name := fmt.Sprintf("fd-%d", i)
		gp := s.wsPath() + "/.sting-files/" + name
		data, err := io.ReadAll(f)
		if err != nil {
			return fmt.Errorf("sandbox: materialize fd %d: %w", i, err)
		}
		conn, err := s.conn(ctx)
		if err != nil {
			return err
		}
		ed, err := conn.Exec(ctx, vmwire.BrokerRequest{Binding: s.cfg.Binding,
			Target: s.target, Operation: vmwire.ExecSandbox,
			Exec: &vmwire.ExecRequest{Stdin: 1, Stdout: 2, Stderr: 3, Cwd: "",
				Argv: []string{"/bin/sh", "-c", "cat > " + shellQ(gp)},
				Env:  []vmwire.EnvEntry{{Name: "PATH", Value: "/bin:/sbin"}}}},
			[]vmwire.WindowChannel{
				{ID: 1, Capacity: 65536, Direction: vmwire.WindowSend},
				{ID: 2, Capacity: 8192, Direction: vmwire.WindowReceive},
				{ID: 3, Capacity: 16384, Direction: vmwire.WindowReceive},
			})
		if err != nil {
			releaseConn(conn)
			return err
		}
		_ = ed.GrantCredit(ctx, 2, 8192)
		_ = ed.GrantCredit(ctx, 3, 16384)
		rc := 0
		if len(data) > 0 {
			if err := sendStream(ctx, ed, 1, data); err != nil {
				rc = 1
			}
		}
		if rc == 0 {
			_ = ed.SendEnd(ctx, 1)
			if err := drain(ed); err != nil {
				rc = 1
			}
		}
		reply, rerr := ed.WaitReply(ctx, time.Now().Add(time.Minute))
		releaseConn(conn)
		if rc != 0 || rerr != nil || reply.Outcome != vmwire.ReplySuccess || reply.ExitCode != 0 {
			return fmt.Errorf("sandbox: materialize fd %d failed", i)
		}
		// Rewrite fd-path references ("/dev/fd/<i>", "/proc/self/fd/<i>")
		// in argv and env to the guest-visible path.
		for j, a := range argv {
			for _, pre := range []string{"/dev/fd/", "/proc/self/fd/"} {
				fdref := pre + fmt.Sprint(i)
				if a == fdref {
					argv[j] = gp
				} else if strings.Contains(a, fdref) {
					argv[j] = strings.ReplaceAll(a, fdref, gp)
				}
			}
		}
		for j := range env {
			for _, pre := range []string{"/dev/fd/", "/proc/self/fd/"} {
				fdref := pre + fmt.Sprint(i)
				if strings.Contains(env[j].Value, fdref) {
					env[j].Value = strings.ReplaceAll(env[j].Value, fdref, gp)
				}
			}
		}
	}
	return nil
}

// execShell runs a busybox shell command inside the sandbox for
// provisioning; it is not the contract's Spawn.
func (s *Sandbox) execShell(ctx context.Context, cmd string) error {
	conn, err := s.conn(ctx)
	if err != nil {
		return err
	}
	defer releaseConn(conn)
	// The script rides the stdin lane, not argv: exec requests cap at
	// MaxExecBytes, which a large manifest's mkdir/ln provisioning exceeds.
	ed, err := conn.Exec(ctx, vmwire.BrokerRequest{Binding: s.cfg.Binding,
		Target: s.target, Operation: vmwire.ExecSandbox,
		Exec: &vmwire.ExecRequest{Stdin: 1, Stdout: 2, Stderr: 3, Cwd: "",
			Argv: []string{"/bin/sh"},
			Env:  []vmwire.EnvEntry{{Name: "PATH", Value: "/bin:/sbin"}}}},
		[]vmwire.WindowChannel{
			{ID: 1, Capacity: 4096, Direction: vmwire.WindowSend},
			{ID: 2, Capacity: 8192, Direction: vmwire.WindowReceive},
			{ID: 3, Capacity: 16384, Direction: vmwire.WindowReceive},
		})
	if err != nil {
		return err
	}
	_ = ed.GrantCredit(ctx, 2, 8192)
	_ = ed.GrantCredit(ctx, 3, 16384)
	if err := sendStream(ctx, ed, 1, []byte(cmd)); err != nil {
		return err
	}
	_ = ed.SendEnd(ctx, 1)
	if err := drain(ed); err != nil {
		return fmt.Errorf("sandbox: drain: %w", err)
	}
	reply, err := ed.WaitReply(ctx, time.Now().Add(time.Minute))
	if err != nil {
		return err
	}
	if reply.Outcome != vmwire.ReplySuccess || reply.ExitCode != 0 {
		return fmt.Errorf("sandbox: provisioning exec failed %v/%d", reply.Outcome, reply.ExitCode)
	}
	return nil
}

// sendStream writes data onto one channel lane within the peer's committed
// credit, waiting for further Credit2 grants as the peer drains — the wire
// forbids a Data frame beyond the granted send window.
func sendStream(ctx context.Context, ed *vmclient.ExecData, ch uint32, data []byte) error {
	for off := 0; off < len(data); {
		for {
			if avail, ok := ed.SendCredit(ch); ok && avail > 0 {
				m := len(data) - off
				if uint32(m) > avail {
					m = int(avail)
				}
				if m > vmwire.MaxData {
					m = vmwire.MaxData
				}
				if err := sendRetry(ctx, ed, func(c context.Context) error { return ed.SendData(c, ch, data[off:off+m]) }, nil); err != nil {
					return err
				}
				off += m
				break
			}
			if err := waitCredit(ed, ch); err != nil {
				return err
			}
		}
		/* The session is half-duplex at the kernel level: while this loop
		 * writes nonstop, the peer's Credit/Data/control frames pile up in the
		 * socket receive buffer until the bridge's down-write stalls and it
		 * tears the conn down on POLLOUT timeout. Drain pending inbound frames
		 * after every send so the buffer never fills and the ledger stays
		 * current. */
		if err := drainInbound(ctx, ed, nil); err != nil {
			return err
		}
	}
	return nil
}

// drainInbound consumes every inbound frame already buffered on the session
// without blocking — Poll on a tiny deadline reports ErrIdle once the queue is
// empty. It also re-grants receive credit and acks drained lanes so the peer
// is never starved while the caller is busy writing.
func drainInbound(ctx context.Context, ed *vmclient.ExecData, deliver func(vmwire.ChannelEvent2) error) error {
	if deliver == nil {
		deliver = func(vmwire.ChannelEvent2) error { return nil }
	}
	for {
		/* The poll deadline must exceed the reader's pollEpsilon (1ms) or the
		 * effective read window collapses to ~0 and Poll reports ErrIdle with
		 * frames still buffered — the drain must actually read to relieve the
		 * socket buffer. */
		pollCtx, cancel := context.WithTimeout(ctx, 2*time.Millisecond)
		rerr := ed.Poll(pollCtx, deliver)
		cancel()
		if rerr != nil {
			if errors.Is(rerr, vmwire.ErrIdle) {
				break
			}
			return rerr
		}
	}
	if err := refillReceive(ctx, ed); err != nil {
		return err
	}
	return drainAck(ctx, ed)
}

// sendRetry retries a bounded send while the peer's outbox is full:
// ErrQueueFull is congestion, not a fence — the caller waits a beat and
// resends. Inbound frames meanwhile accumulate in the session reader for
// the caller's next Poll, so nothing is lost across phases.
func sendRetry(ctx context.Context, ed *vmclient.ExecData, op func(context.Context) error, deliver func(vmwire.ChannelEvent2) error) error {
	for {
		err := op(ctx)
		if !errors.Is(err, vmwire.ErrQueueFull) {
			return err
		}
		/* While the outbox backs up, inbound frames keep arriving — leaving
		 * them unread fills the kernel socket buffer and the bridge's
		 * down-write stalls until it tears the conn down (unix write EAGAIN
		 * after its POLLOUT budget). Drain them while waiting so backpressure
		 * alone never kills the connection. */
		if derr := drainInbound(ctx, ed, deliver); derr != nil {
			return derr
		}
		select {
		case <-time.After(2 * time.Millisecond):
		case <-ctx.Done():
			return ctx.Err()
		}
	}
}

// waitCredit polls until the peer grants send credit on channel — the
// wire forbids a Data frame before the peer's Credit2 grants window.
func waitCredit(ed *vmclient.ExecData, ch uint32) error {
	// The child may pause consuming stdin for a long stretch while it
	// writes a large extracted file; the bound only fences a dead peer.
	deadline := time.Now().Add(5 * time.Minute)
	for time.Now().Before(deadline) {
		if ed.ReplyPending() {
			return errors.New("sandbox: exec ended before credit")
		}
		got := false
		ctx, cancel := context.WithTimeout(context.Background(), 100*time.Millisecond)
		rerr := ed.Poll(ctx, func(ev vmwire.ChannelEvent2) error {
			if ev.Kind == vmwire.Credit2 && ev.Channel == ch {
				got = true
			}
			return nil
		})
		cancel()
		if got {
			return nil
		}
		if rerr != nil && !errors.Is(rerr, vmwire.ErrIdle) {
			return rerr
		}
	}
	return errors.New("sandbox: peer credit not granted")
}

// refillReceive grants every free byte of receive-window capacity on each
// lane, so the peer's send window never starves while its queued output
// outlives the consumer's delivered-data replenishment. Granting anything
// past limit−credit−buffered would fence the owner, and granting on an
// ended lane is a protocol fault, so ended lanes are skipped by ledger
// flag — an earlier Poll may already have consumed the lane's End frame,
// so callback-observed flags are not authoritative.
func refillReceive(ctx context.Context, ed *vmclient.ExecData) error {
	for _, ch := range ed.ReceiveChannels() {
		ended, _, _, ok := ed.RecvFlags(ch)
		if !ok || ended {
			continue
		}
		credit, buffered, limit, ok := ed.RecvWindow(ch)
		if !ok {
			continue
		}
		if free := limit - credit - buffered; free > 0 {
			if err := ed.GrantCredit(ctx, ch, free); err != nil && !errors.Is(err, vmwire.ErrQueueFull) {
				return err
			}
		}
	}
	return nil
}

// drainAck sends the Drained acknowledge on every receive lane that has
// settled but not yet committed its drained write — ledger flags drive it
// because any earlier serialized Poll may have consumed the End frame.
func drainAck(ctx context.Context, ed *vmclient.ExecData) error {
	for _, ch := range ed.ReceiveChannels() {
		_, settled, drained, ok := ed.RecvFlags(ch)
		if ok && settled && !drained {
			if err := ed.SendDrained(ctx, ch); err != nil && !errors.Is(err, vmwire.ErrQueueFull) {
				return err
			}
		}
	}
	return nil
}

// drain consumes the channel data phase until lanes settle; a transport or
// protocol error is returned rather than swallowed so callers never read a
// reply from an unsettled data owner. It polls idle-tolerantly: a quiet gap
// while the peer finishes work is ErrIdle, not a fence.
func drain(ed *vmclient.ExecData) error {
	ctx := context.Background()
	// A terminal reply ends the data phase pre-settlement — the reply
	// exchange reads it back from the session stash, not the lane drain.
	// The stash check is the loop bound so a reply already consumed by an
	// ancillary Poll (sendRetry's inbound drain) still ends the loop.
	for !ed.ChannelsSettled() && !ed.ReplyPending() {
		pollCtx, cancel := context.WithTimeout(ctx, 50*time.Millisecond)
		rerr := ed.Poll(pollCtx, func(vmwire.ChannelEvent2) error {
			return nil
		})
		cancel()
		if rerr != nil && !errors.Is(rerr, vmwire.ErrIdle) {
			return rerr
		}
		if ed.ReplyPending() {
			return nil
		}
		// Maintenance sends wait for an idle beat: a just-delivered frame
		// means more inbound may be queued, and a send racing the peer's
		// post-reply close would fence the owner.
		if !errors.Is(rerr, vmwire.ErrIdle) {
			continue
		}
		if err := refillReceive(ctx, ed); err != nil {
			return err
		}
		if err := drainAck(ctx, ed); err != nil {
			return err
		}
	}
	return nil
}

func (s *Sandbox) AtClose(fn func()) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.atClose = append(s.atClose, fn)
}
func (s *Sandbox) OOM() <-chan struct{} { return nil }
func (s *Sandbox) OOMKilled() bool      { return false }
func (s *Sandbox) SizeBytes() int64     { return s.opts.SizeBytes }
func (s *Sandbox) EnvID() string        { return s.opts.EnvID }
func (s *Sandbox) Tree() string         { return s.opts.Tree }
func (s *Sandbox) IsEnv() bool          { return s.opts.EnvID != "" }
func (s *Sandbox) Template() *Template  { return nil }

func (s *Sandbox) Environ(term string) []string {
	return []string{"TERM=" + term, "PATH=/bin:/usr/bin:/sbin"}
}

// Spawn runs a process inside the guest sandbox: argv, env and cwd map to
// the exec request; stdin/stdout/stderr ride the admitted channel lanes.
func (s *Sandbox) Spawn(spec proc.Spec) (proc.Process, error) {
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return nil, ErrClosed
	}
	s.mu.Unlock()
	env := make([]vmwire.EnvEntry, 0, len(spec.Env)+1)
	for _, e := range spec.Env {
		k, v, _ := strings.Cut(e, "=")
		env = append(env, vmwire.EnvEntry{Name: k, Value: v})
	}
	// Networking on the no-NIC Darwin guest is an HTTP CONNECT proxy the
	// broker runs on its own loopback (--vsock-forward); the sandbox shares
	// that netns, so proxy env vars are the reachability contract — the
	// guest kernel has no netfilter for transparent interception. vzlaunch
	// bridges each CONNECT to host 127.0.0.1:<port> over vsock :1026.
	if !s.opts.NoNet {
		env = append(env,
			vmwire.EnvEntry{Name: "STING_NET", Value: "1"},
			vmwire.EnvEntry{Name: "http_proxy", Value: "http://127.0.0.1:40002"},
			vmwire.EnvEntry{Name: "https_proxy", Value: "http://127.0.0.1:40002"},
			vmwire.EnvEntry{Name: "all_proxy", Value: "http://127.0.0.1:40002"},
		)
		if h := os.Getenv("STING_NET_HOST"); h != "" {
			env = append(env, vmwire.EnvEntry{Name: "STING_NET_HOST", Value: h})
		}
	}
	// The wire requires env names strictly ascending and unique (canonical
	// order): dedupe with the later occurrence winning, then sort — the
	// shell deliberately appends ENV/PATH/HISTFILE over the inherited set.
	sort.SliceStable(env, func(i, j int) bool { return env[i].Name < env[j].Name })
	ded := env[:0]
	for i, e := range env {
		if i+1 < len(env) && env[i+1].Name == e.Name {
			continue // an equal name follows: the later occurrence wins
		}
		ded = append(ded, e)
	}
	env = ded
	// Cwd is workspace-relative on the wire: spec.Dir is a host path inside
	// the project, so translate it ("" selects the workspace root).
	cwd := ""
	if spec.Dir != "" && spec.Dir != s.lower {
		rel, rerr := filepath.Rel(s.lower, spec.Dir)
		if rerr != nil || rel == ".." || strings.HasPrefix(rel, ".."+string(filepath.Separator)) || filepath.IsAbs(rel) {
			return nil, errors.New("sandbox: spawn dir outside the project")
		}
		cwd = filepath.ToSlash(rel)
	}
	ctx := context.Background()
	argv := spec.Argv
	// Extra descriptors (fd3+) are a live shell channel pair (fd3 = command
	// input, fd4 = state output, the agent-shell contract) plus regular
	// files such as the rcfile: regular files are materialized into the
	// workspace, pipe fds ride the wire through sting-sh's lane bridge.
	shellMode := len(spec.Files) > 3
	if shellMode {
		if err := s.materializeFiles(ctx, spec, argv, env); err != nil {
			return nil, err
		}
		argv = append([]string{"/sbin/sting-sh"}, argv...)
	}
	var stdinF, outF, errF *os.File
	if len(spec.Files) > 0 {
		stdinF = spec.Files[0]
	}
	if len(spec.Files) > 1 {
		outF = spec.Files[1]
	}
	if len(spec.Files) > 2 {
		errF = spec.Files[2]
	}
	if shellMode {
		stdinF = spec.Files[3] // child's command source (fd3)
		if len(spec.Files) > 4 && spec.Files[4] != nil {
			errF = spec.Files[4] // child's state output sink (fd4)
		}
	}
	// The caller closes its spec.Files copies once Spawn returns (the local
	// contract); a remote child only exists through the channel bridge, so
	// the pump needs its own duplicates that outlive that teardown.
	dup := func(f *os.File) (*os.File, error) {
		if f == nil {
			return nil, nil
		}
		nfd, derr := syscall.Dup(int(f.Fd()))
		if derr != nil {
			return nil, derr
		}
		return os.NewFile(uintptr(nfd), f.Name()), nil
	}
	var derr error
	if stdinF, derr = dup(stdinF); derr != nil {
		return nil, fmt.Errorf("sandbox: dup stdin: %w", derr)
	}
	if outF, derr = dup(outF); derr != nil {
		return nil, fmt.Errorf("sandbox: dup stdout: %w", derr)
	}
	if errF, derr = dup(errF); derr != nil {
		return nil, fmt.Errorf("sandbox: dup stderr: %w", derr)
	}
	conn, err := s.conn(ctx)
	if err != nil {
		return nil, err
	}
	ed, err := conn.Exec(ctx, vmwire.BrokerRequest{
		Binding: s.cfg.Binding, Target: s.target, Operation: vmwire.ExecSandbox,
		Exec: &vmwire.ExecRequest{Stdin: 1, Stdout: 2, Stderr: 3, Cwd: cwd,
			Argv: argv, Env: env}},
		[]vmwire.WindowChannel{
			{ID: 1, Capacity: 4096, Direction: vmwire.WindowSend},
			{ID: 2, Capacity: vmwire.MaxChannelWindow, Direction: vmwire.WindowReceive},
			{ID: 3, Capacity: 16384, Direction: vmwire.WindowReceive},
		})
	if err != nil {
		releaseConn(conn)
		return nil, err
	}
	return newRemoteProcess(ed, spec, conn, stdinF, outF, errF)
}

func (s *Sandbox) Lower() string { return s.lower }

func (s *Sandbox) Path(rel string) (string, error) {
	p := filepath.Join(s.lower, rel)
	if !strings.HasPrefix(p, s.lower+string(filepath.Separator)) && p != s.lower {
		return "", errors.New("sandbox: path escapes the project")
	}
	return p, nil
}

// guestExec runs argv inside the guest workspace, feeds stdin over the
// channel-1 lane, and returns the child's stdout bytes. A nonzero exit is
// an error carrying stderr.
func (s *Sandbox) guestExec(argv []string, stdin []byte) ([]byte, error) {
	ctx := context.Background()
	conn, err := s.conn(ctx)
	if err != nil {
		return nil, err
	}
	defer releaseConn(conn)
	ed, err := conn.Exec(ctx, vmwire.BrokerRequest{Binding: s.cfg.Binding,
		Target: s.target, Operation: vmwire.ExecSandbox,
		Exec: &vmwire.ExecRequest{Stdin: 1, Stdout: 2, Stderr: 3, Cwd: "",
			Argv: argv, Env: []vmwire.EnvEntry{{Name: "PATH", Value: "/bin:/sbin:/usr/bin:/usr/sbin"}}}},
		[]vmwire.WindowChannel{
			{ID: 1, Capacity: 4096, Direction: vmwire.WindowSend},
			{ID: 2, Capacity: vmwire.MaxChannelWindow, Direction: vmwire.WindowReceive},
			{ID: 3, Capacity: 16384, Direction: vmwire.WindowReceive},
		})
	if err != nil {
		return nil, err
	}
	_ = ed.GrantCredit(ctx, 2, vmwire.MaxChannelWindow)
	_ = ed.GrantCredit(ctx, 3, 16384)
	var outBuf, errBuf bytes.Buffer
	if len(stdin) > 0 {
		if err := sendStream(ctx, ed, 1, stdin); err != nil {
			return nil, err
		}
	}
	_ = ed.SendEnd(ctx, 1)
	for !ed.ChannelsSettled() && !ed.ReplyPending() {
		pollCtx, cancel := context.WithTimeout(ctx, 50*time.Millisecond)
		rerr := ed.Poll(pollCtx, func(ev vmwire.ChannelEvent2) error {
			if ev.Kind == vmwire.Data {
				if ev.Channel == 2 {
					outBuf.Write(ev.Data)
				} else if ev.Channel == 3 {
					errBuf.Write(ev.Data)
				}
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
		if !errors.Is(rerr, vmwire.ErrIdle) {
			continue
		}
		if err := refillReceive(ctx, ed); err != nil {
			return nil, err
		}
		if err := drainAck(ctx, ed); err != nil {
			return nil, err
		}
	}
	reply, err := ed.WaitReply(ctx, time.Now().Add(time.Minute))
	if err != nil {
		return nil, err
	}
	if reply.Outcome != vmwire.ReplySuccess || reply.ExitCode != 0 {
		return nil, fmt.Errorf("guest exec %s: %v/%d: %s", argv[0], reply.Outcome, reply.ExitCode, strings.TrimSpace(errBuf.String()))
	}
	return outBuf.Bytes(), nil
}

// Diff asks the guest for the sandbox's upper-vs-lower change list.
func (s *Sandbox) Diff() ([]types.Change, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	changes, err := s.diff()
	if err != nil {
		return nil, err
	}
	return s.foldUploadBaseline(changes), nil
}

// diff runs the guest-side change diff; s.mu must be held across it. The
// list is the broker's raw upper walk — uploaded files report add since
// the overlay has no upload baseline. Callers fold it for destinations
// that carry the upload baseline themselves (the host report and Apply
// onto the lower) and use it raw for destinations that do not
// (RootChanges materializing a fresh tree, apply-to another sandbox).
func (s *Sandbox) diff() ([]types.Change, error) {
	if s.closed {
		return nil, ErrClosed
	}
	conn, err := s.conn(context.Background())
	if err != nil {
		return nil, err
	}
	defer releaseConn(conn)
	return conn.DiffEntries(context.Background(), s.target, s.cfg.Policy.Baseline)
}

// foldUploadBaseline folds the upload baseline out of the raw diff, as the
// C fold does: the guest overlay's lower is the empty ws dir, so every
// uploaded entry reports add next to real guest writes. A manifest path
// with identical content is the baseline, not a change; diverged content
// is a modify, not an add. The manifest itself is the semantic baseline —
// matching the Linux overlay's host-dir lower.
func (s *Sandbox) foldUploadBaseline(changes []types.Change) []types.Change {
	if s.manifest == nil {
		return changes
	}
	byPath := make(map[string]vmupload.Entry, len(s.manifest.Entries))
	for _, e := range s.manifest.Entries {
		byPath[e.Path] = e
	}
	out := changes[:0]
	for _, c := range changes {
		m, ok := byPath[c.Path]
		if !ok || c.Op != types.ChangeAdd {
			out = append(out, c)
			continue
		}
		if m.Kind != vmupload.EntryFile {
			continue // dir/link baseline entry: unchanged
		}
		if c.Size == m.Size {
			b, _, link, isDir, err := s.fetchEntry(context.Background(), c.Path)
			if err == nil && !isDir && link == "" && int64(len(b)) == m.Size &&
				sha256.Sum256(b) == m.Digest {
				continue // identical to the upload: baseline
			}
		}
		c.Op = types.ChangeModify
		out = append(out, c)
	}
	return out
}

// Commit snapshots the sandbox's guest workspace into the guest's named
// env store; a later New with opts.EnvID loads it. See spec/env.md 8.6.
func (s *Sandbox) Commit(ctx context.Context, name string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return ErrClosed
	}
	conn, err := s.conn(ctx)
	if err != nil {
		return err
	}
	defer releaseConn(conn)
	reply, err := conn.Commit(ctx, s.target, name)
	if err != nil {
		return err
	}
	if reply.Outcome != vmwire.ReplySuccess {
		// Like a failed load: the reason parks in this target's sidecar.
		if msg := s.sidecarError(s.target); msg != "" {
			return fmt.Errorf("sandbox: commit %q: %s", name, msg)
		}
		return fmt.Errorf("sandbox: commit %q: outcome %d", name, reply.Outcome)
	}
	return nil
}

// Apply publishes the guest's changes onto the host project after baseline
// verification; file bytes are fetched from the guest workspace by exec.
func (s *Sandbox) Apply(paths []string, dest string) (int, error) {
	if dest == "" {
		dest = s.lower
	}
	sel := make([]string, 0, len(paths))
	for _, p := range paths {
		c := filepath.ToSlash(filepath.Clean(p))
		if !filepath.IsLocal(c) {
			return 0, fmt.Errorf("sandbox: apply: path %q is not inside the sandbox", p)
		}
		sel = append(sel, c)
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	all, err := s.diff()
	if err != nil {
		return 0, err
	}
	// The destination carries the upload baseline (the lower by default):
	// unchanged uploads are not changes, like the C apply over the folded
	// diff — and an upload the host edited meanwhile stays untouched
	// instead of tripping the manifest conflict check.
	all = s.foldUploadBaseline(all)
	var changes []types.Change
	for _, c := range all {
		if selected(c.Path, sel) && (len(sel) > 0 || !c.Ignored) {
			changes = append(changes, c)
		}
	}
	for _, q := range sel {
		if !slices.ContainsFunc(changes, func(c types.Change) bool { return selected(c.Path, []string{q}) }) {
			return 0, fmt.Errorf("sandbox: apply: %s: no such change", q)
		}
	}
	ctx := context.Background()
	// FetchChanges pulls each add/modify entry's content over the wire so
	// Apply stages real bytes, not just delete/opaque markers. Each fetch
	// is one serialized session: an exec consumes its session's data
	// phase, so a single Conn admits at most one channel exec.
	full, err := vmupload.FetchChanges(changes, func(p string) ([]byte, uint32, string, bool, error) {
		b, mode, link, isDir, ferr := s.fetchEntry(ctx, p)
		return b, mode, link, isDir, ferr
	})
	if err != nil {
		return 0, err
	}
	// vmupload.Apply publishes changes descriptor-relatively onto dest;
	// the upload-time snapshot refuses host paths that diverged since.
	res, err := vmupload.Apply(dest, full, &hostBaseline{root: dest, manifest: s.manifest})
	if err != nil {
		return 0, err
	}
	return len(res.Applied), nil
}

// hostBaseline verifies a host destination against the upload-time manifest:
// a path diverged when its kind, mode, size, digest or link target no longer
// matches the snapshot the sandbox was seeded from.
type hostBaseline struct {
	root     string
	manifest *vmupload.Manifest
	byPath   map[string]vmupload.Entry
}

func (b *hostBaseline) entry(path string) (vmupload.Entry, bool) {
	if b.manifest == nil {
		return vmupload.Entry{}, false
	}
	if b.byPath == nil {
		b.byPath = make(map[string]vmupload.Entry, len(b.manifest.Entries))
		for _, e := range b.manifest.Entries {
			b.byPath[e.Path] = e
		}
	}
	e, ok := b.byPath[path]
	return e, ok
}

func (b *hostBaseline) digest(path string) ([32]byte, bool) {
	fd, err := fsat.Open(unix.AT_FDCWD, b.root, unix.O_RDONLY|unix.O_DIRECTORY, 0)
	if err != nil {
		return [32]byte{}, false
	}
	defer unix.Close(fd)
	f, err := fsat.OpenBeneath(fd, path, unix.O_RDONLY, 0)
	if err != nil {
		return [32]byte{}, false
	}
	defer unix.Close(f)
	h := sha256.New()
	buf := make([]byte, 1<<16)
	for {
		n, rerr := unix.Read(f, buf)
		if n > 0 {
			h.Write(buf[:n])
		}
		if rerr != nil || n <= 0 {
			break
		}
	}
	var sum [32]byte
	copy(sum[:], h.Sum(nil))
	return sum, true
}

func (b *hostBaseline) Conflict(path string, st fsat.Stat) bool {
	if b.manifest == nil {
		return false // nothing captured → nothing to conflict with
	}
	e, ok := b.entry(path)
	if !ok {
		return true // not in the upload snapshot → host-side foreign path
	}
	switch e.Kind {
	case vmupload.EntryFile:
		if st.Mode&unix.S_IFMT != unix.S_IFREG || st.Size != e.Size ||
			uint32(st.Mode)&0o777 != e.Mode {
			return true
		}
		d, ok := b.digest(path)
		return !ok || d != e.Digest
	case vmupload.EntrySymlink:
		if st.Mode&unix.S_IFMT != unix.S_IFLNK {
			return true
		}
		fd, err := fsat.Open(unix.AT_FDCWD, b.root, unix.O_RDONLY|unix.O_DIRECTORY, 0)
		if err != nil {
			return true
		}
		buf := make([]byte, unix.PathMax)
		n, rerr := unix.Readlinkat(fd, path, buf)
		unix.Close(fd)
		return rerr != nil || n < 0 || string(buf[:n]) != e.Target
	case vmupload.EntryDir:
		return st.Mode&unix.S_IFMT != unix.S_IFDIR
	}
	return true
}

// fetchEntry fetches one workspace-relative path through a fresh serialized
// session — each exec's channel data phase consumes its session.
func (s *Sandbox) fetchEntry(ctx context.Context, rel string) ([]byte, uint32, string, bool, error) {
	conn, err := s.conn(ctx)
	if err != nil {
		return nil, 0, "", false, err
	}
	defer releaseConn(conn)
	return conn.Fetch(ctx, s.target, s.wsPath()+"/"+rel)
}

// RootEntry describes one changed path of the guest's upper layer.
type RootEntry struct {
	Type   byte
	Mode   uint32
	Size   int64
	Path   string
	Target string
}

func (s *Sandbox) RootChanges(fn func(e RootEntry, open func() (*os.File, error)) error) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	changes, err := s.diff()
	if err != nil {
		return err
	}
	ctx := context.Background()
	for _, c := range changes {
		if c.Ignored {
			continue
		}
		e := RootEntry{Path: c.Path, Size: c.Size}
		var content []byte
		switch c.Op {
		case types.ChangeDelete:
			e.Type = 'w'
		case types.ChangeOpaque:
			e.Type = 'o'
		case types.ChangeAdd, types.ChangeModify:
			b, mode, link, isDir, ferr := s.fetchEntry(ctx, c.Path)
			if ferr != nil {
				return ferr
			}
			switch {
			case isDir:
				e.Type, e.Mode = 'd', mode
			case link != "":
				e.Type, e.Mode, e.Target = 'l', 0o777, link
			default:
				e.Type, e.Mode, e.Size = 'f', mode, int64(len(b))
				content = b
			}
		}
		open := func() (*os.File, error) {
			if content == nil {
				return nil, errors.New("sandbox: entry has no content")
			}
			tmp, err := os.CreateTemp("", "sting-guest-")
			if err != nil {
				return nil, err
			}
			if _, err := tmp.Write(content); err != nil {
				tmp.Close()
				os.Remove(tmp.Name())
				return nil, err
			}
			if _, err := tmp.Seek(0, io.SeekStart); err != nil {
				tmp.Close()
				os.Remove(tmp.Name())
				return nil, err
			}
			return tmp, nil
		}
		if err := fn(e, open); err != nil {
			return err
		}
	}
	return nil
}

func (s *Sandbox) Close() error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return nil
	}
	s.closed = true
	for _, fn := range s.atClose {
		fn()
	}
	conn, err := s.conn(context.Background())
	if err != nil {
		return err
	}
	defer releaseConn(conn)
	_, err = conn.Destroy(context.Background(), s.target)
	return err
}

// remoteProcess is a proc.Process over exec channel lanes.
type remoteProcess struct {
	ed       *vmclient.ExecData
	conn     *vmclient.Conn
	done     chan struct{}
	once     sync.Once
	mu       sync.Mutex // serializes single-owner channel ops
	exitCode int
	termErr  error
}

// edCall runs one channel-owner op under the process mutex; the wire owner
// permits exactly one in-flight frame op at a time.
// edReplyPending reads the session stash under the same serialization as
// other owner ops — receive mutates pendv, so the check must not race it.
func (p *remoteProcess) edReplyPending() bool {
	b := false
	_ = p.edCall(func() error { b = p.ed.ReplyPending(); return nil })
	return b
}

func (p *remoteProcess) edCall(f func() error) error {
	p.mu.Lock()
	defer p.mu.Unlock()
	return f()
}

func newRemoteProcess(ed *vmclient.ExecData, spec proc.Spec, conn *vmclient.Conn, stdinF, outF, errF *os.File) (*remoteProcess, error) {
	p := &remoteProcess{ed: ed, conn: conn, done: make(chan struct{})}
	ctx := context.Background()
	_ = ed.GrantCredit(ctx, 2, vmwire.MaxChannelWindow)
	_ = ed.GrantCredit(ctx, 3, 16384)
	go p.pump(stdinF, outF, errF)
	return p, nil
}

// pump bridges the child's stdio — stdinF feeds the stdin lane (the command
// channel for a shell spawn), outF/errF receive the output/state lanes — and
// waits for settlement plus the completion reply.
func (p *remoteProcess) pump(stdinF, outF, errF *os.File) {
	defer close(p.done)
	defer releaseConn(p.conn)
	defer func() {
		for _, f := range []*os.File{stdinF, outF, errF} {
			if f != nil {
				f.Close()
			}
		}
	}()
	ctx := context.Background()
	go func() {
		/* The child's output must not be dropped while this goroutine waits
		 * on a credit grant or outbox congestion — forward delivered
		 * output-lane events to the same sinks the settle loop uses. */
		deliver := func(ev vmwire.ChannelEvent2) error {
			if ev.Kind == vmwire.Data {
				var w io.Writer
				if ev.Channel == 2 {
					w = outF
				} else if ev.Channel == 3 {
					w = errF
				}
				if w != nil {
					w.Write(ev.Data)
				}
			}
			return nil
		}
		if stdinF != nil {
			buf := make([]byte, 4096)
			for {
				n, err := stdinF.Read(buf)
				if n > 0 {
					b := append([]byte(nil), buf[:n]...)
					for len(b) > 0 {
						if p.edReplyPending() {
							break
						}
						stop := false
						_ = p.edCall(func() error {
							/* Data beyond the peer's granted window fences the
							 * owner, so a large stream waits out a
							 * drained-credit beat rather than racing the
							 * broker's re-grants. */
							avail, ok := p.ed.SendCredit(1)
							if ok && avail > 0 {
								m := len(b)
								if uint32(m) > avail {
									m = int(avail)
								}
								if m > vmwire.MaxData {
									m = vmwire.MaxData
								}
								if serr := sendRetry(ctx, p.ed, func(c context.Context) error { return p.ed.SendData(c, 1, b[:m]) }, deliver); serr != nil {
									stop = true
									return serr
								}
								b = b[m:]
								return nil
							}
							pollCtx, pcancel := context.WithTimeout(ctx, 50*time.Millisecond)
							rerr := p.ed.Poll(pollCtx, deliver)
							pcancel()
							if rerr != nil && !errors.Is(rerr, vmwire.ErrIdle) {
								stop = true
								return rerr
							}
							return nil
						})
						if stop {
							break
						}
					}
				}
				if err != nil {
					break
				}
			}
		}
		_ = p.edCall(func() error {
			return sendRetry(ctx, p.ed, func(c context.Context) error { return p.ed.SendEnd(c, 1) }, deliver)
		})
	}()
	// A terminal reply ends the data phase pre-settlement — WaitReply
	// drains it from the session stash. The stash check is the loop bound
	// so a reply consumed by an ancillary Poll (the stdin pump's inbound
	// drain) still ends the loop.
	edSettled := func() bool {
		b := false
		_ = p.edCall(func() error { b = p.ed.ChannelsSettled(); return nil })
		return b
	}
	for !edSettled() && !p.edReplyPending() {
		pollCtx, cancel := context.WithTimeout(ctx, 50*time.Millisecond)
		rerr := p.edCall(func() error {
			return p.ed.Poll(pollCtx, func(ev vmwire.ChannelEvent2) error {
				if ev.Kind == vmwire.Data {
					var w io.Writer
					if ev.Channel == 2 {
						w = outF
					} else if ev.Channel == 3 {
						w = errF
					}
					if w != nil {
						w.Write(ev.Data)
					}
				}
				return nil
			})
		})
		cancel()
		if p.edReplyPending() {
			break
		}
		if rerr != nil && !errors.Is(rerr, vmwire.ErrIdle) {
			// A stashed terminal reply outranks a lane error: fencing may
			// still have captured the peer's outcome — WaitReply drains it.
			if p.edReplyPending() {
				break
			}
			p.termErr = fmt.Errorf("poll: %w", rerr)
			return
		}
		// Lane maintenance sends run only on an idle poll: a just-delivered
		// frame means more may be queued (the terminal reply among them),
		// and a send racing the peer's post-reply close fences the owner —
		// the stash survives it, but only if we never wrote at all. Keep
		// polling while inbound frames flow; maintain on the quiet beat.
		if errors.Is(rerr, vmwire.ErrIdle) {
			if err := p.edCall(func() error { return refillReceive(ctx, p.ed) }); err != nil {
				if p.edReplyPending() {
					break
				}
				p.termErr = fmt.Errorf("refill: %w", err)
				return
			}
			if err := p.edCall(func() error { return drainAck(ctx, p.ed) }); err != nil {
				if p.edReplyPending() {
					break
				}
				p.termErr = fmt.Errorf("drainack: %w", err)
				return
			}
		}
	}
	var reply vmwire.BrokerReply
	err := p.edCall(func() error {
		var werr error
		reply, werr = p.ed.WaitReply(ctx, time.Now().Add(time.Hour))
		return werr
	})
	if err != nil {
		p.termErr = err
		return
	}
	if reply.Outcome != vmwire.ReplySuccess {
		// The exec never ran (dispatch/spawn failure): the C spawn proxy
		// reports it as 127 — the can't-execute convention, like a shell.
		p.exitCode = 127
		return
	}
	p.exitCode = int(reply.ExitCode)
	if reply.Termination != vmwire.Exited {
		p.exitCode = 128 + int(reply.Signal)
	}
}

// Pid is the guest-side pid, which the wire reply does not carry; the
// process is addressed through its data session, not a host pid.
func (p *remoteProcess) Pid() int { return 0 }

// Signal forwards sig to the guest process over the exec's channel-0
// control lane — the only path that reaches an in-flight exec, since the
// broker serializes dispatch and a second conn would queue behind it. The
// wire carries Linux guest numbers: darwin syscall.Signal values diverge
// from Linux for the BSD-extended set, so translate what callers pass.
// A dead send means the exec already ended — fall back to session close,
// which still cancels any in-flight dispatch on the broker.
func (p *remoteProcess) Signal(sig syscall.Signal) error {
	select {
	case <-p.done:
		return os.ErrProcessDone
	default:
	}
	guest, ok := guestSignal(sig)
	if !ok {
		return fmt.Errorf("sandbox: unsupported signal %d", sig)
	}
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	err := p.edCall(func() error { return p.ed.SendSignal(ctx, guest) })
	cancel()
	if err != nil && p.conn != nil {
		releaseConn(p.conn)
	}
	return nil
}

// guestSignal maps Darwin host signal numbers onto Linux guest ones — the
// wire protocol speaks guest numbers. The POSIX set matches; the
// BSD-extended set diverges (SIGUSR1 is 30 here, 10 there; SIGBUS is 10
// here, 7 there), so the whole range is spelled out rather than ranged.
func guestSignal(sig syscall.Signal) (uint8, bool) {
	switch sig {
	case syscall.SIGHUP, syscall.SIGINT, syscall.SIGQUIT, syscall.SIGILL,
		syscall.SIGTRAP, syscall.SIGABRT, syscall.SIGFPE, syscall.SIGKILL,
		syscall.SIGSEGV, syscall.SIGPIPE, syscall.SIGALRM, syscall.SIGTERM:
		return uint8(sig), true // identical POSIX numbering
	case syscall.SIGBUS:
		return 7, true
	case syscall.SIGSYS:
		return 31, true
	case syscall.SIGURG:
		return 23, true
	case syscall.SIGSTOP:
		return 19, true
	case syscall.SIGTSTP:
		return 20, true
	case syscall.SIGCONT:
		return 18, true
	case syscall.SIGCHLD:
		return 17, true
	case syscall.SIGTTIN:
		return 21, true
	case syscall.SIGTTOU:
		return 22, true
	case syscall.SIGIO:
		return 29, true
	case syscall.SIGXCPU:
		return 24, true
	case syscall.SIGXFSZ:
		return 25, true
	case syscall.SIGVTALRM:
		return 26, true
	case syscall.SIGPROF:
		return 27, true
	case syscall.SIGWINCH:
		return 28, true
	case syscall.SIGUSR1:
		return 10, true
	case syscall.SIGUSR2:
		return 12, true
	}
	// SIGEMT, SIGINFO and the rest of the BSD-only set have no guest
	// equivalent — report it rather than deliver the wrong signal.
	return 0, false
}

func (p *remoteProcess) Wait() (int, error) {
	<-p.done
	return p.exitCode, p.termErr
}

func max(a, b int64) int64 {
	if a > b {
		return a
	}
	return b
}

// selected reports whether change path p is covered by the apply path
// selection sel; an empty selection covers everything.
func selected(p string, sel []string) bool {
	if len(sel) == 0 {
		return true
	}
	for _, q := range sel {
		if q == "." || p == q || strings.HasPrefix(p, q+"/") {
			return true
		}
	}
	return false
}

// Template carries the frontend's resource and env policy into the guest
// contract; its sandboxes check out serialized sessions from the warm
// connPool like everything else.
type TemplateConfig struct {
	Env       bool
	Self      bool
	HostPaths []string
	HomeFiles []string
	RAMTier   string
	DiskTier  string
	RootDir   string
	Budget    int64
}

type Template struct {
	cfg    BackendConfig
	budget int64
	env    bool
}

func StartTemplate(cfg TemplateConfig) (*Template, error) {
	if err := Supported(); err != nil {
		return nil, err
	}
	return &Template{cfg: backendConfig(), budget: cfg.Budget, env: cfg.Env}, nil
}

func (t *Template) Size(opts Options) (int64, error) {
	if t.budget == 0 {
		return opts.SizeBytes, nil
	}
	if opts.SizeBytes == 0 || opts.SizeBytes > t.budget {
		return t.budget, nil
	}
	return opts.SizeBytes, nil
}
func (t *Template) New(lower string, opts Options) (*Sandbox, error) {
	return New(lower, opts)
}
func (t *Template) CgroupReason() string { return "VZ guest" }
func (t *Template) Cgroup() *cgroup.Tree { return nil }
func (t *Template) Env() bool            { return t.env }
func (t *Template) Home() string         { return "" }
func (t *Template) User() string         { return "" }
func (t *Template) Pid() int             { return 0 }
func (t *Template) Live() int            { return 0 }
func (t *Template) Close() error         { return nil }

// Build, BuildResult and NewBuild live in build_darwin.go: env builds run
// their scripts inside the VZ guest through the __sandbox-guestbuild
// helper exec, with uppers and lowers crossing the wire as tars.
