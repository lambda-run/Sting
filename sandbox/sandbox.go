// Package sandbox runs processes whose writes all land in RAM
// (spec/protocol.md section 9).
//
// New re-executes the current binary as the sandbox init inside a fresh
// user + mount namespace (the caller's uid/gid mapped to themselves). Init
// makes every existing mount read-only (except /proc, /sys and /dev),
// mounts one size-capped tmpfs that backs /tmp, /var/tmp and /dev/shm,
// overlays $HOME with a RAM layer that is discarded at Close, and overlays
// the project at its real path (lower = the project, upper on the tmpfs,
// userxattr). It then starts processes on request. Diff lists the
// project's upper layer; Apply replays it onto a real directory; Close
// kills every process in the sandbox, after which the namespace and its
// tmpfs disappear.
//
// Containment (spec/protocol.md section 9): the sandbox has its own pid
// namespace and /proc, so host processes are invisible and unreachable;
// the user's runtime directory (session socket, ssh/gpg agents, D-Bus) is
// covered by an empty directory; sandbox processes hold no capabilities
// and run with no_new_privs. Options.NoNet adds a network namespace.
package sandbox

import (
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"sync"
	"syscall"

	"github.com/lambda-run/Sting/proc"
)

// ErrClosed is returned for operations on a closed (or dead) sandbox.
var ErrClosed = errors.New("sandbox: closed")

type Options struct {
	// SizeBytes caps the tmpfs holding the writes; when 0, SizePercent
	// percent of MemAvailable (0 = 50%) is the cap.
	SizeBytes   int64
	SizePercent int
	// NoNet gives the sandbox its own network namespace with no usable
	// interface (loopback stays down): no network and no abstract Unix
	// sockets of the host.
	NoNet bool
}

// Sandbox is a running RAM overlay over one directory.
type Sandbox struct {
	lower  string
	init   *os.Process
	c      *conn
	upper  int // O_PATH fds received from init, guarded by fdmu
	merged int

	fdmu      sync.RWMutex
	fdsClosed bool

	wmu      sync.Mutex // serializes requests, so one reply is pending at most
	spawned  chan *process
	spawnErr chan error
	dead     chan struct{} // closed when the control connection ends

	mu    sync.Mutex
	procs map[int]*process
	root  *os.Root

	closeOnce sync.Once
	closeErr  error
	exited    chan struct{} // closed after init has been waited for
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

// New starts a sandbox over the directory lower (made absolute with
// symlinks resolved; see Lower).
func New(lower string, opts Options) (*Sandbox, error) {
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
	size := opts.SizeBytes
	if size == 0 {
		pct := opts.SizePercent
		if pct == 0 {
			pct = 50
		}
		size, err = memShare(pct)
		if err != nil {
			return nil, err
		}
	}
	if size < 0 {
		return nil, fmt.Errorf("sandbox: negative size %d", size)
	}

	fds, err := syscall.Socketpair(syscall.AF_UNIX, syscall.SOCK_SEQPACKET|syscall.SOCK_CLOEXEC, 0)
	if err != nil {
		return nil, fmt.Errorf("sandbox: socketpair: %w", err)
	}
	hostEnd := os.NewFile(uintptr(fds[0]), "sandbox-control")
	initEnd := os.NewFile(uintptr(fds[1]), "sandbox-init-control")

	uid, gid := os.Getuid(), os.Getgid()
	cmd := exec.Command("/proc/self/exe", initArg, abs, homeDir(), runtimeDir(), strconv.FormatInt(size, 10))
	cmd.Args[0] = "sting-sandbox"
	cmd.Dir = "/"
	// Init needs only PATH (proc.LookPath's fallback, as for proc.Host);
	// one P keeps its runtime small (about 1 MB less RSS than default).
	cmd.Env = []string{"GOMAXPROCS=1", "PATH=" + os.Getenv("PATH")}
	cmd.ExtraFiles = []*os.File{initEnd} // fd 3 == controlFD
	// A pid namespace hides and shields host processes (init is its pid 1;
	// spec/protocol.md section 9, Containment); NoNet adds an empty
	// network namespace.
	flags := uintptr(syscall.CLONE_NEWUSER | syscall.CLONE_NEWNS | syscall.CLONE_NEWPID)
	if opts.NoNet {
		flags |= syscall.CLONE_NEWNET
	}
	cmd.SysProcAttr = &syscall.SysProcAttr{
		Cloneflags:                 flags,
		UidMappings:                []syscall.SysProcIDMap{{ContainerID: uid, HostID: uid, Size: 1}},
		GidMappings:                []syscall.SysProcIDMap{{ContainerID: gid, HostID: gid, Size: 1}},
		GidMappingsEnableSetgroups: false,
		// The caller's uid is not 0 inside the namespace, so exec would
		// drop the namespace's capabilities. Keep, as ambient capabilities,
		// what the mounts need: CAP_SYS_ADMIN (0x15) and CAP_DAC_OVERRIDE
		// (0x1; overlayfs creates its work/work directory with mode 0)
		// (reference/go-plan/repos/go.googlesource.com__sys/unix/zerrors_linux.go:719,696).
		// Init drops both before starting any sandbox process.
		AmbientCaps: []uintptr{0x15, 0x1},
	}
	err = cmd.Start()
	initEnd.Close()
	if err != nil {
		hostEnd.Close()
		return nil, cloneErr(err)
	}
	c, err := newConn(hostEnd)
	if err != nil {
		cmd.Process.Kill()
		cmd.Wait()
		return nil, fmt.Errorf("sandbox: %w", err)
	}
	s := &Sandbox{
		lower:    abs,
		init:     cmd.Process,
		c:        c,
		upper:    -1,
		merged:   -1,
		spawned:  make(chan *process, 1),
		spawnErr: make(chan error, 1),
		dead:     make(chan struct{}),
		procs:    map[int]*process{},
		exited:   make(chan struct{}),
	}
	go func() {
		s.initErr = cmd.Wait()
		close(s.exited)
	}()

	m, err := c.recv()
	switch {
	case err != nil:
		err = fmt.Errorf("sandbox: init exited during setup: %v", err)
	case len(m.data) > 0 && m.data[0] == opFail:
		d := dec{b: m.data[1:]}
		err = errors.New("sandbox: " + d.str())
	case len(m.data) != 1 || m.data[0] != opReady || len(m.fds) != 2:
		err = errProtocol
	}
	if err != nil {
		closeFDs(m.fds)
		c.close()
		<-s.exited
		return nil, err
	}
	s.upper, s.merged = m.fds[0], m.fds[1]
	go s.read()
	return s, nil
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
		return kb * 1024 / 100 * int64(pct), nil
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
	}
	var flags uint64
	if spec.Setsid || spec.Setctty {
		flags |= flagSetsid
	}
	if spec.Setctty {
		flags |= flagSetctty
	}
	env := spec.Env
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
		s.c.send(enc{opShutdown})
		s.wmu.Unlock()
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
		s.fdmu.Unlock()
		if s.initErr != nil {
			s.closeErr = fmt.Errorf("sandbox: init: %w", s.initErr)
		}
	})
	return s.closeErr
}

// process is a child of the sandbox init.
type process struct {
	pid  int
	done chan struct{}

	mu     sync.Mutex
	pidfd  int // -1 once exited
	status int
	err    error
}

func (p *process) Pid() int { return p.pid }

// Signal sends sig through a pidfd, so it can never hit a recycled pid.
func (p *process) Signal(sig syscall.Signal) error {
	p.mu.Lock()
	defer p.mu.Unlock()
	if p.pidfd < 0 {
		return os.ErrProcessDone
	}
	_, _, errno := syscall.Syscall6(sysPidfdSendSignal, uintptr(p.pidfd), uintptr(sig), 0, 0, 0, 0)
	if errno != 0 {
		return errno
	}
	return nil
}

func (p *process) Wait() (int, error) {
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
