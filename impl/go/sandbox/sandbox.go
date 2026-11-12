//go:build linux

// Package sandbox runs processes whose writes all land in RAM
// (spec/protocol.md section 9, spec/env.md section 8).
//
// A Template (StartTemplate) is the session's template process: the sting
// binary re-executed as `sting __env-template` in its own user and mount
// namespace. In env mode (sandbox.root = "env") its root is a small tmpfs
// holding the store tiers, the identity layers, device nodes, a full
// /proc, the projects and env.host_paths; in host mode it keeps the host
// root with every mount read-only and the user's runtime directory
// covered. Template.New clones a sandbox from it: the template starts its
// own executable as `sting __sandbox-init` with new mount and pid
// namespaces (plus network for NoNet) in the sandbox's cgroup leaf, and
// that init mounts one size-capped tmpfs holding every upper layer: env
// mode overlays the env tree as the root and the project at its real
// path, then pivots into it; host mode overlays $HOME (discarded at
// Close) and the project. The init then starts processes on request.
// Diff lists the project's upper layer; Apply replays it onto a real
// directory; Close kills every process in the sandbox, after which the
// namespace and its tmpfs disappear.
//
// Containment (spec/protocol.md section 9): the sandbox has its own pid
// namespace and /proc, so host processes are invisible and unreachable;
// the user's runtime directory (session socket, ssh/gpg agents, D-Bus) is
// covered (host mode) or absent (env mode); sandbox processes hold no
// capabilities and run with no_new_privs. Options.NoNet adds a network
// namespace.
package sandbox

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"sync"
	"syscall"

	"github.com/lambda-run/Sting/cgroup"
	"github.com/lambda-run/Sting/proc"
)

// ErrClosed is returned for operations on a closed (or dead) sandbox.
var ErrClosed = errors.New("sandbox: closed")

type Options struct {
	// SizeBytes caps the tmpfs holding the writes; when 0, SizePercent
	// percent of MemAvailable (0 = 50%) is the cap. The template's budget
	// caps both.
	SizeBytes   int64
	SizePercent int
	// NoNet gives the sandbox its own network namespace with no usable
	// interface (loopback stays down): no network and no abstract Unix
	// sockets of the host.
	NoNet bool
	// Env mode: the materialized tree (a directory of a store tier) and
	// the id of its env (which names its identity layer).
	Tree  string
	EnvID string
}

// Sandbox is a running RAM overlay over one directory.
type Sandbox struct {
	lower  string
	env    bool
	tmpl   *Template
	own    bool // tmpl was started for this sandbox alone (New)
	pid    int  // the init's pid in the caller's pid namespace
	pidfd  int
	c      *conn
	upper  int // O_PATH fds received from init, guarded by fdmu
	merged int
	rupper int // env mode: the root's upper layer (-1 in host mode)
	size   int64
	leaf   *cgroup.Leaf
	envID  string
	tree   string

	fdmu      sync.RWMutex
	fdsClosed bool

	wmu      sync.Mutex // serializes requests, so one reply is pending at most
	spawned  chan *process
	spawnErr chan error
	dead     chan struct{} // closed when the control connection ends

	mu      sync.Mutex
	procs   map[int]*process
	root    *os.Root
	atClose []func()

	oomOnce sync.Once
	oom     chan struct{} // closed when the cgroup killed the sandbox

	exitOnce  sync.Once
	closeOnce sync.Once
	closeErr  error
	exited    chan struct{} // closed after init has exited
	initErr   error
}

var supported = sync.OnceValue(func() error {
	dir, err := os.MkdirTemp("", "sting-probe-")
	if err != nil {
		return fmt.Errorf("sandbox: %w", err)
	}
	defer os.RemoveAll(dir)
	s, err := New(dir, Options{SizeBytes: 1 << 20})
	if err != nil {
		return err
	}
	return s.Close()
})

// Supported reports whether this host can create sandboxes, by building
// (and destroying) one over an empty temporary directory. The result is
// computed once per process.
func Supported() error { return supported() }

// New starts a host-mode sandbox over the directory lower (made absolute
// with symlinks resolved; see Lower) from a template of its own, which
// Close ends too.
func New(lower string, opts Options) (*Sandbox, error) {
	t, err := StartTemplate(TemplateConfig{})
	if err != nil {
		return nil, err
	}
	s, err := t.New(lower, opts)
	if err != nil {
		t.Close()
		return nil, err
	}
	s.own = true
	return s, nil
}

// NewEnv starts an env-mode sandbox over the directory lower from a
// template of its own configured by cfg, which Close ends too — like New
// but with caller policy: cfg.Env is forced on and opts.Tree must resolve
// through a cfg tier (insideTree). Guest brokers use it where no shared
// store template exists.
func NewEnv(lower string, cfg TemplateConfig, opts Options) (*Sandbox, error) {
	cfg.Env = true
	t, err := StartTemplate(cfg)
	if err != nil {
		return nil, err
	}
	s, err := t.New(lower, opts)
	if err != nil {
		t.Close()
		return nil, err
	}
	s.own = true
	return s, nil
}

// Size resolves the sandbox size S: opts.SizeBytes, or SizePercent (0 =
// 50) percent of MemAvailable now, capped at the template's budget
// (spec/env.md 8.5).
func (t *Template) Size(opts Options) (int64, error) {
	size := opts.SizeBytes
	if size == 0 {
		pct := opts.SizePercent
		if pct == 0 {
			pct = 50
		}
		var err error
		size, err = memShare(pct)
		if err != nil {
			return 0, err
		}
	}
	if size <= 0 {
		return 0, fmt.Errorf("sandbox: bad size %d", size)
	}
	if t.cfg.Budget > 0 && size > t.cfg.Budget {
		size = t.cfg.Budget
	}
	return size, nil
}

// New clones a sandbox over the directory lower (made absolute with
// symlinks resolved; see Lower) from the template.
func (t *Template) New(lower string, opts Options) (*Sandbox, error) {
	abs, err := filepath.Abs(lower)
	if err == nil {
		abs, err = filepath.EvalSymlinks(abs)
	}
	if err != nil {
		return nil, fmt.Errorf("sandbox: %w", err)
	}
	st, err := os.Stat(abs)
	if err != nil {
		return nil, fmt.Errorf("sandbox: %w", err)
	}
	if !st.IsDir() {
		return nil, fmt.Errorf("sandbox: %s is not a directory", abs)
	}
	if abs == "/" {
		return nil, errors.New("sandbox: cannot overlay the root directory")
	}
	tree := ""
	if t.cfg.Env {
		if reserved(abs) {
			return nil, errors.New("sandbox: " + abs + ": reserved inside the sandbox")
		}
		if opts.Tree == "" || opts.EnvID == "" {
			return nil, errors.New("sandbox: no environment tree")
		}
		tree, err = t.insideTree(opts.Tree)
		if err != nil {
			return nil, err
		}
		mounts, err := readMountinfo()
		if err != nil {
			return nil, fmt.Errorf("sandbox: %w", err)
		}
		inside := pointsBelow(mounts, abs)
		if len(inside) > 0 {
			return nil, fmt.Errorf("sandbox: %s contains mount points (%s)", abs, inside[0])
		}
	}
	size, err := t.Size(opts)
	if err != nil {
		return nil, err
	}
	var leaf *cgroup.Leaf
	var fds []int
	if t.cg != nil {
		leaf, err = t.cg.NewLeaf(t.nextLeaf(), uint64(size))
		if err != nil {
			return nil, errors.New("sandbox: " + err.Error())
		}
		fds = append(fds, leaf.FD())
	}
	req := enc{tSpawn}.str(abs).str(tree).str(opts.EnvID).num(b2u(opts.NoNet)).num(uint64(size)).num(b2u(leaf != nil))
	ctl, pidfd, pid, err := t.spawn(req, fds...)
	if err != nil {
		if leaf != nil {
			leaf.Destroy()
		}
		return nil, err
	}
	c, err := newConn(ctl)
	if err != nil {
		syscall.Close(pidfd)
		if leaf != nil {
			leaf.Destroy()
		}
		return nil, fmt.Errorf("sandbox: %w", err)
	}
	s := &Sandbox{
		lower: abs, env: t.cfg.Env, tmpl: t, pid: pid, pidfd: pidfd, c: c,
		upper: -1, merged: -1, rupper: -1, size: size, leaf: leaf, envID: opts.EnvID, tree: opts.Tree,
		spawned:  make(chan *process, 1),
		spawnErr: make(chan error, 1),
		dead:     make(chan struct{}),
		procs:    map[int]*process{},
		oom:      make(chan struct{}),
		exited:   make(chan struct{}),
	}
	t.register(pid, s)
	if leaf != nil {
		leaf.WatchOOM(func() { s.oomOnce.Do(func() { close(s.oom) }) })
	}

	m, err := c.recv()
	want := 2
	if s.env {
		want = 3
	}
	switch {
	case err != nil:
		err = fmt.Errorf("sandbox: init exited during setup: %v", err)
	case len(m.data) > 0 && m.data[0] == opFail:
		d := dec{b: m.data[1:]}
		err = errors.New("sandbox: " + d.str())
	case len(m.data) != 1 || m.data[0] != opReady || len(m.fds) != want:
		err = errProtocol
	}
	if err != nil {
		closeFDs(m.fds)
		c.close()
		syscall.Kill(pid, syscall.SIGKILL)
		<-s.exited
		s.release()
		return nil, err
	}
	s.upper, s.merged = m.fds[0], m.fds[1]
	if s.env {
		s.rupper = m.fds[2]
	}
	go s.read()
	return s, nil
}

// initExited records the init's exit (status -1: the template is gone).
func (s *Sandbox) initExited(status int) {
	s.exitOnce.Do(func() {
		if status != 0 {
			s.initErr = fmt.Errorf("exit status %d", status)
		}
		close(s.exited)
	})
}

// release frees what outlives the init: its pidfd, its cgroup leaf and a
// template of its own.
func (s *Sandbox) release() {
	syscall.Close(s.pidfd)
	if s.leaf != nil {
		s.leaf.Destroy()
	}
	if s.own {
		s.tmpl.Close()
	}
	s.mu.Lock()
	fns := s.atClose
	s.atClose = nil
	s.mu.Unlock()
	for _, fn := range fns {
		fn()
	}
}

// AtClose runs fn once the sandbox is gone (after Close, or a failed
// start): for what must outlive its processes, such as the temp root of
// the tree it runs on.
func (s *Sandbox) AtClose(fn func()) {
	s.mu.Lock()
	s.atClose = append(s.atClose, fn)
	s.mu.Unlock()
}

// OOM is closed when the kernel killed the sandbox for exceeding its
// memory limit (spec/env.md 8.5); never closed without cgroups.
func (s *Sandbox) OOM() <-chan struct{} { return s.oom }

// OOMKilled reports whether the kernel killed the sandbox for exceeding
// its memory limit (spec/env.md 8.5); false without cgroups.
func (s *Sandbox) OOMKilled() bool {
	select {
	case <-s.oom:
		return true
	default:
	}
	if s.leaf == nil {
		return false
	}
	killed, err := s.leaf.OOMKilled()
	return err == nil && killed
}

// SizeBytes is the sandbox size S: its tmpfs size and memory limit.
func (s *Sandbox) SizeBytes() int64 { return s.size }

// EnvID and Tree are the env and the materialized tree an env-mode
// sandbox runs on ("" in host mode).
func (s *Sandbox) EnvID() string { return s.envID }
func (s *Sandbox) Tree() string  { return s.tree }

// IsEnv reports whether the sandbox runs on an env (sandbox.root = "env").
func (s *Sandbox) IsEnv() bool { return s.env }

// Template is the template the sandbox was cloned from.
func (s *Sandbox) Template() *Template { return s.tmpl }

// envPath is PATH inside every env sandbox (spec/env.md 4.3).
const envPath = "/nix/profile/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"

// Environ is the environment of processes started in an env sandbox
// (spec/env.md 8.2), with TERM when term is not empty; nil in host mode,
// where callers pass their own.
func (s *Sandbox) Environ(term string) []string {
	if !s.env {
		return nil
	}
	env := []string{"PATH=" + envPath, "HOME=" + s.tmpl.home, "USER=" + s.tmpl.user, "LOGNAME=" + s.tmpl.user, "SHELL=/bin/bash", "LANG=C.UTF-8"}
	if term != "" {
		env = append(env, "TERM="+term)
	}
	return env
}

// runtimeDir is the caller's $XDG_RUNTIME_DIR, else /run/user/<uid>, when
// it is a directory other than "/", else "": the sandbox covers it with an
// empty directory, hiding the session socket and the user's agents.
func runtimeDir() string {
	d := os.Getenv("XDG_RUNTIME_DIR")
	if d == "" {
		d = "/run/user/" + strconv.Itoa(os.Getuid())
	}
	d, err := filepath.Abs(d)
	if err == nil {
		d, err = filepath.EvalSymlinks(d)
	}
	if err != nil || d == "/" || !isDir(d) {
		return ""
	}
	return d
}

// pidfdPid reads the pid a pidfd refers to, in this process's pid
// namespace, from the "Pid:" line of its /proc/self/fdinfo entry (-1 once
// the process is reaped).
func pidfdPid(pidfd int) (int, error) {
	b, err := os.ReadFile("/proc/self/fdinfo/" + strconv.Itoa(pidfd))
	if err != nil {
		return 0, err
	}
	for line := range strings.Lines(string(b)) {
		v, ok := strings.CutPrefix(line, "Pid:")
		if !ok {
			continue
		}
		pid, err := strconv.Atoi(strings.TrimSpace(v))
		if err != nil || pid <= 0 {
			break
		}
		return pid, nil
	}
	return 0, errors.New("pidfd fdinfo has no live Pid (Linux >= 5.4 required)")
}

// homeDir is the caller's $HOME (absolute, symlinks resolved) when it is
// a directory other than "/", else "": the sandbox overlays it with a
// discarded RAM layer; without one, writes there fail read-only.
func homeDir() string {
	h := os.Getenv("HOME")
	if h == "" {
		return ""
	}
	h, err := filepath.Abs(h)
	if err == nil {
		h, err = filepath.EvalSymlinks(h)
	}
	if err != nil || h == "/" || !isDir(h) {
		return ""
	}
	return h
}

// memShare is pct percent of MemAvailable (spec/protocol.md section 9;
// sandbox.size in spec/config.md).
func memShare(pct int) (int64, error) {
	b, err := os.ReadFile("/proc/meminfo")
	if err != nil {
		return 0, fmt.Errorf("sandbox: %w", err)
	}
	for line := range strings.Lines(string(b)) {
		rest, ok := strings.CutPrefix(line, "MemAvailable:")
		if !ok {
			continue
		}
		f := strings.Fields(rest)
		kb, err := strconv.ParseInt(f[0], 10, 64)
		if err != nil || len(f) < 2 || f[1] != "kB" {
			break
		}
		return kb * 1024 * int64(pct) / 100, nil
	}
	return 0, errors.New("sandbox: MemAvailable missing from /proc/meminfo")
}

// cloneErr explains why the user namespace could not be created.
func cloneErr(err error) error {
	msg := "sandbox: cannot create user namespace: " + err.Error()
	switch {
	case readSysctl("kernel/unprivileged_userns_clone") == "0":
		msg += " (unprivileged user namespaces are disabled: kernel.unprivileged_userns_clone=0)"
	case readSysctl("user/max_user_namespaces") == "0":
		msg += " (user namespaces are disabled: user.max_user_namespaces=0)"
	case errors.Is(err, syscall.ENOSPC):
		msg += " (user.max_user_namespaces limit reached)"
	case readSysctl("kernel/apparmor_restrict_unprivileged_userns") == "1":
		msg += " (AppArmor restricts unprivileged user namespaces: kernel.apparmor_restrict_unprivileged_userns=1)"
	case errors.Is(err, syscall.EINVAL):
		msg += " (kernel built without CONFIG_USER_NS)"
	}
	return errors.New(msg)
}

// read dispatches init's messages until the connection ends.
func (s *Sandbox) read() {
	for {
		m, err := s.c.recv()
		if err != nil {
			break
		}
		if len(m.data) == 0 {
			closeFDs(m.fds)
			continue
		}
		d := dec{b: m.data[1:]}
		switch m.data[0] {
		case opPid:
			pid := int(d.num())
			if d.err != nil || len(m.fds) != 1 {
				closeFDs(m.fds)
				s.spawnErr <- errProtocol
				continue
			}
			// Registered before Spawn sees it, so an opExit that follows
			// immediately still finds it.
			p := &process{pidfd: m.fds[0], done: make(chan struct{})}
			s.mu.Lock()
			s.procs[pid] = p
			s.mu.Unlock()
			s.spawned <- p
		case opSpawnErr:
			msg := d.str()
			if msg == "" {
				msg = "spawn failed"
			}
			s.spawnErr <- errors.New("sandbox: " + strings.TrimPrefix(msg, "sandbox: "))
		case opExit:
			pid := int(d.num())
			status := int(d.num())
			s.mu.Lock()
			p := s.procs[pid]
			delete(s.procs, pid)
			s.mu.Unlock()
			if p != nil {
				p.finish(status, nil)
			}
		default:
			closeFDs(m.fds)
		}
	}
	s.mu.Lock()
	procs := s.procs
	s.procs = map[int]*process{}
	s.mu.Unlock()
	for _, p := range procs {
		p.finish(-1, ErrClosed)
	}
	close(s.dead)
}

// Spawn starts a process inside the sandbox. It follows proc.Host: Files[i]
// becomes fd i (nil = closed), Argv[0] without a slash is looked up in the
// PATH from Env (inside the sandbox), Setsid/Setctty as documented on
// proc.Spec. An empty Dir means the caller's current directory, resolved
// inside the sandbox. Pid reports the process's pid in the caller's pid
// namespace (the sandbox numbers it differently).
func (s *Sandbox) Spawn(spec proc.Spec) (proc.Process, error) {
	if len(spec.Argv) == 0 {
		return nil, errors.New("proc: empty argv")
	}
	if spec.Path != "" {
		return nil, errors.New("sandbox: Spec.Path is not supported")
	}
	if len(spec.Files) > maxFDs {
		return nil, fmt.Errorf("sandbox: at most %d files", maxFDs)
	}
	dir := spec.Dir
	if dir == "" {
		wd, err := os.Getwd()
		if err != nil {
			return nil, fmt.Errorf("sandbox: %w", err)
		}
		dir = wd
		if s.env && !under(wd, s.lower) {
			dir = s.lower // only the project comes from the host
		}
	}
	var flags uint64
	if spec.Setsid || spec.Setctty {
		flags |= flagSetsid
	}
	if spec.Setctty {
		flags |= flagSetctty
	}
	if spec.Setpgid {
		flags |= flagSetpgid
	}
	env := spec.Env
	if env == nil && s.env {
		env = s.Environ(os.Getenv("TERM")) // no host variable passes through
	}
	if env == nil {
		env = os.Environ() // like os.StartProcess in proc.Host
	}
	req := enc{opSpawn}.num(flags).str(dir).strs(spec.Argv).strs(env).num(uint64(len(spec.Files)))
	fds := make([]int, 0, len(spec.Files))
	for _, f := range spec.Files {
		if f == nil {
			req = append(req, 0)
			continue
		}
		req = append(req, 1)
		fds = append(fds, int(f.Fd()))
	}

	s.wmu.Lock()
	defer s.wmu.Unlock()
	err := s.c.send(req, fds...)
	runtime.KeepAlive(spec.Files) // their descriptors are in flight
	if err != nil {
		select {
		case <-s.dead:
			return nil, ErrClosed
		default:
		}
		return nil, fmt.Errorf("sandbox: spawn: %w", err)
	}
	select {
	case p := <-s.spawned:
		// Init reaps nothing until the ack, so the child (alive or a
		// zombie) still has its pid and the pidfd resolves it.
		hostPid, perr := pidfdPid(p.pidfd)
		err = s.c.send(enc{opAck})
		if perr != nil {
			p.Signal(syscall.SIGKILL)
			return nil, fmt.Errorf("sandbox: spawn: %w", perr)
		}
		if err != nil {
			return nil, fmt.Errorf("sandbox: spawn: %w", err)
		}
		p.pid = hostPid
		p.group = spec.Setpgid
		return p, nil
	case err := <-s.spawnErr:
		return nil, err
	case <-s.dead:
		return nil, ErrClosed
	}
}

// Lower is the absolute, symlink-free directory the sandbox overlays.
func (s *Sandbox) Lower() string { return s.lower }

// Path returns a path, usable from this process, to rel (relative to
// Lower) as seen inside the sandbox; it stays valid until Close. Absolute
// symlinks met while resolving it are interpreted in the caller's mount
// namespace, i.e. on the real disk; use Root to stay inside.
func (s *Sandbox) Path(rel string) (string, error) {
	rel = filepath.Clean(rel)
	if rel != "." && !filepath.IsLocal(rel) {
		return "", fmt.Errorf("sandbox: path %q escapes the sandbox", rel)
	}
	err := s.lockFDs()
	if err != nil {
		return "", err
	}
	defer s.fdmu.RUnlock()
	if rel == "." {
		// The trailing slash makes Lstat-based walkers follow the link.
		return s.mergedPath(""), nil
	}
	return s.mergedPath(rel), nil
}

// Root returns the sandbox's view of Lower as an os.Root (symlinks cannot
// escape it). It is owned by the sandbox and closed by Close.
func (s *Sandbox) Root() (*os.Root, error) {
	err := s.lockFDs()
	if err != nil {
		return nil, err
	}
	defer s.fdmu.RUnlock()
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.root != nil {
		return s.root, nil
	}
	r, err := os.OpenRoot(s.mergedPath(""))
	if err != nil {
		return nil, fmt.Errorf("sandbox: %w", err)
	}
	s.root = r
	return r, nil
}

// lockFDs read-locks the upper and merged descriptors, which stay usable
// (and keep the layers alive) until Close even if init died. Callers
// RUnlock fdmu.
func (s *Sandbox) lockFDs() error {
	s.fdmu.RLock()
	if s.fdsClosed {
		s.fdmu.RUnlock()
		return ErrClosed
	}
	return nil
}

// Close kills every process in the sandbox and waits for init to exit; the
// tmpfs and overlay go away with the namespace and the descriptors this
// Sandbox holds. Further calls return the first result.
func (s *Sandbox) Close() error {
	s.closeOnce.Do(func() {
		s.wmu.Lock()
		err := s.c.send(enc{opShutdown})
		s.wmu.Unlock()
		if err != nil {
			// Init is gone or wedged: its pid namespace ends with it.
			pidfdSignal(s.pidfd, syscall.SIGKILL)
		}
		<-s.exited
		s.c.close()
		<-s.dead
		s.fdmu.Lock()
		s.fdsClosed = true
		s.mu.Lock()
		if s.root != nil {
			s.root.Close()
			s.root = nil
		}
		s.mu.Unlock()
		syscall.Close(s.upper)
		syscall.Close(s.merged)
		if s.rupper >= 0 {
			syscall.Close(s.rupper)
		}
		s.fdmu.Unlock()
		s.release()
		if s.initErr != nil {
			s.closeErr = fmt.Errorf("sandbox: init: %w", s.initErr)
		}
	})
	return s.closeErr
}

func pidfdSignal(pidfd int, sig syscall.Signal) error {
	_, _, errno := syscall.Syscall6(sysPidfdSendSignal, uintptr(pidfd), uintptr(sig), 0, 0, 0, 0)
	if errno != 0 {
		return errno
	}
	return nil
}

// process is a child of the sandbox init.
type process struct {
	pid  int
	done chan struct{}

	mu     sync.Mutex
	pidfd  int // -1 once exited
	status int
	err    error
	group  bool // spawned a process-group leader (proc.Spec.Setpgid)
}

func (p *process) Pid() int { return p.pid }

// Signal sends sig through a pidfd, so it can never hit a recycled pid.
// A group-leader child (Spec.Setpgid) additionally gets kill(-pgid): the
// pidfd only names the leader, while a forwarded terminal signal must
// reach children the process forked — the shape ^C has on a host pgroup.
func (p *process) Signal(sig syscall.Signal) error {
	p.mu.Lock()
	defer p.mu.Unlock()
	if p.pidfd < 0 {
		return os.ErrProcessDone
	}
	if p.group && p.pid != 0 {
		_ = syscall.Kill(-p.pid, sig)
	}
	_, _, errno := syscall.Syscall6(sysPidfdSendSignal, uintptr(p.pidfd), uintptr(sig), 0, 0, 0, 0)
	if errno != 0 {
		return errno
	}
	return nil
}

func (p *process) Wait() (int, error) {
	<-p.done
	if p.err != nil {
		return -1, p.err
	}
	// opExit carries the raw wait status word; the Process contract is
	// the shell convention (128+signal when killed).
	return proc.ExitStatus(syscall.WaitStatus(p.status)), nil
}

// WaitStatus reports the raw wait status word — the exec reply encoder
// needs signaled-vs-exited exactly, which Wait's shell code collapses.
func (p *process) WaitStatus() (int, error) {
	<-p.done
	return p.status, p.err
}

func (p *process) finish(status int, err error) {
	p.mu.Lock()
	syscall.Close(p.pidfd)
	p.pidfd = -1
	p.status = status
	p.err = err
	p.mu.Unlock()
	close(p.done)
}
