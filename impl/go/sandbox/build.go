//go:build linux

package sandbox

import (
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"os/exec"
	"os/signal"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"
	"unsafe"
)

// Build sandbox for Alpine package scripts (spec/env.md section 3.6,
// "Build sandbox"): a helper process, pid 1 of new user (caller mapped to
// uid and gid 0), mount, PID and network namespaces, keeps an overlay
// root mounted on <upper>-root (lower layers: hardlink farms, upper: a
// directory the caller edits only while unmounted). Each script runs in a
// child with its own mount namespace (buildEnterArg, the helper's
// executable re-executed) that enters the root as an agent sandbox's init
// enters its root (spec/env.md 8.2): a fresh /proc, /dev with the six
// nodes bound from the host, devpts and the /dev symlinks, tmp, var/tmp
// and dev/shm at 1777, then pivot_root into the root with the old root
// detached (no host path stays visible), every capability dropped and
// no_new_privs set, and only then the script is executed.
//
// The helper is /proc/self/exe re-executed with buildArg; it speaks the
// framing of wire.go over a SOCK_SEQPACKET socketpair (its fd 3):
//
//	host -> helper
//	  buildOpLowers   farmc, farm...                 (re)mount the root overlay
//	  buildOpUnmount
//	  buildOpRun      argc, argv..., envc, env..., timeout ns  (fds: script memfd, log pipe)
//	  buildOpQuit
//	helper -> host
//	  buildOpOK       startup done, or the request succeeded; after buildOpRun: exit, signal, timed out (0/1)
//	  buildOpErr      message

// buildArg is argv[1] of the build helper process.
const buildArg = "__sandbox-build"

const (
	buildOpLowers  = 'L'
	buildOpUnmount = 'U'
	buildOpRun     = 'X'
	buildOpQuit    = 'Q'
	buildOpOK      = 'K'
	buildOpErr     = 'E'

	// Longest overlay option string built from plain paths; beyond it
	// (or with paths overlayfs cannot parse) the paths become
	// /proc/self/fd/N. The legacy mount(2) data is one page.
	buildMaxOpts  = 4000
	buildPageOpts = 4095

	// umount2(2) flag, absent from package syscall
	// (reference/go-plan/repos/go.googlesource.com__sys/unix/zerrors_linux.go).
	buildUmountNoFollow = 0x8

	// memfd_create(2) flags and fcntl(2) sealing (unix/zerrors_linux.go).
	buildMfdCloexec      = 0x1
	buildMfdAllowSealing = 0x2
	buildMfdExec         = 0x10 // Linux >= 6.3; exec allowed even with vm.memfd_noexec=1
	buildFAddSeals       = 1033
	buildSeals           = 0x1 | 0x2 | 0x4 | 0x8 // F_SEAL_SEAL|F_SEAL_SHRINK|F_SEAL_GROW|F_SEAL_WRITE

	// Status of a script whose exec failed, as apk's script_panic
	// (AT/src/database.c:2452-2458).
	buildExecFailed = 127
)

// buildDevices are bind-mounted from the host's /dev into the root's dev/.
var buildDevices = []string{"null", "zero", "full", "random", "urandom", "tty"}

// buildEnterArg is argv[1] of a script's child: argv[2] is the root,
// argv[3:] the script's argv; the environment is the script's.
const buildEnterArg = "__sandbox-build-enter"

func init() {
	if len(os.Args) < 2 {
		return
	}
	switch os.Args[1] {
	case buildArg:
		os.Exit(runBuild())
	case buildEnterArg:
		if len(os.Args) >= 4 {
			os.Exit(runBuildEnter(os.Args[2], os.Args[3:]))
		}
	case guestBuildArg:
		os.Exit(runGuestBuild())
	}
}

// runBuildEnter enters the root and executes the script at fd 3 as
// /proc/self/fd/3 (spec/env.md 3.6, "Build sandbox"). It returns only on
// failure: 127 after "execve: <error>" on stderr when the script cannot be
// executed, as apk does; 126 after "build sandbox: <error>" when the root
// cannot be entered.
func runBuildEnter(root string, argv []string) int {
	runtime.LockOSThread()
	err := buildEnter(root)
	if err == nil {
		err = dropCaps()
	}
	if err == nil {
		_, _, errno := syscall.RawSyscall6(syscall.SYS_PRCTL, prSetNoNewPrivs, 1, 0, 0, 0, 0)
		if errno != 0 {
			err = fmt.Errorf("prctl(PR_SET_NO_NEW_PRIVS): %w", errno)
		}
	}
	if err != nil {
		os.Stderr.WriteString("build sandbox: " + err.Error() + "\n")
		return 126
	}
	err = syscall.Exec("/proc/self/fd/3", argv, os.Environ())
	os.Stderr.WriteString("execve: " + err.Error() + "\n")
	return 127
}

// buildEnter mounts /proc, /dev and the scratch directories in root (a
// private copy of the helper's mounts) and pivots into it. Mount points
// are opened under the root without following symlinks and mounted on
// through their descriptors, so nothing a script left in the upper can
// redirect a mount outside the root.
func buildEnter(root string) error {
	err := syscall.Mount("", "/", "", syscall.MS_REC|syscall.MS_PRIVATE, "")
	if err != nil {
		return mountErr("make mounts private", err)
	}
	rootfd, err := openPath(root)
	if err != nil {
		return fmt.Errorf("open %s: %w", root, err)
	}
	defer syscall.Close(rootfd)
	procfd, err := buildOpenDir(rootfd, root, "proc")
	if err != nil {
		return err
	}
	err = syscall.Mount("proc", buildFDPath(procfd), "proc", syscall.MS_NOSUID|syscall.MS_NODEV|syscall.MS_NOEXEC, "")
	syscall.Close(procfd)
	if err != nil {
		return mountErr("mount proc", err)
	}
	devfd, err := buildOpenDir(rootfd, root, "dev")
	if err != nil {
		return err
	}
	defer syscall.Close(devfd)
	for _, n := range buildDevices {
		fd, err := buildOpenFile(devfd, root+"/dev/"+n, n)
		if err != nil {
			return err
		}
		err = syscall.Mount("/dev/"+n, buildFDPath(fd), "", syscall.MS_BIND, "")
		syscall.Close(fd)
		if err != nil {
			return mountErr("bind /dev/"+n, err)
		}
	}
	ptsfd, err := buildOpenDir(devfd, root+"/dev", "pts")
	if err != nil {
		return err
	}
	err = syscall.Mount("devpts", buildFDPath(ptsfd), "devpts", syscall.MS_NOSUID|syscall.MS_NOEXEC, "newinstance,ptmxmode=0666,mode=0620")
	syscall.Close(ptsfd)
	if err != nil {
		return mountErr("mount devpts", err)
	}
	// From here on the root is the only filesystem view: pivot first, so
	// the symlinks and scratch directories are made by path inside it.
	err = syscall.Fchdir(rootfd)
	if err == nil {
		err = syscall.PivotRoot(".", ".")
	}
	if err == nil {
		err = syscall.Unmount(".", syscall.MNT_DETACH)
	}
	if err == nil {
		err = syscall.Chdir("/")
	}
	if err != nil {
		return fmt.Errorf("pivot_root: %w", err)
	}
	for _, l := range [][2]string{{"ptmx", "pts/ptmx"}, {"fd", "/proc/self/fd"}, {"stdin", "/proc/self/fd/0"}, {"stdout", "/proc/self/fd/1"}, {"stderr", "/proc/self/fd/2"}} {
		err = syscall.Symlink(l[1], "/dev/"+l[0])
		if err != nil && err != syscall.EEXIST {
			return fmt.Errorf("dev/%s: %w", l[0], err)
		}
	}
	for _, d := range []string{"/tmp", "/var/tmp", "/dev/shm"} {
		err = ensureDir(d, 0o1777, true)
		if err != nil {
			return err
		}
	}
	return nil
}

// Build is a build sandbox. Its methods are safe for concurrent use; they
// run one at a time.
type Build struct {
	mu      sync.Mutex
	root    string
	c       *conn // nil once closed
	exited  chan struct{}
	waitErr error // the helper's exit, valid once exited is closed
}

// BuildResult is how a script ended. Exit is valid when Signal == 0 and
// !TimedOut; a script killed at its timeout has TimedOut set (and Signal
// 9).
type BuildResult struct {
	Exit, Signal int
	TimedOut     bool
}

// NewBuild starts a build sandbox whose root overlay will have upperDir as
// upper and workDir as work directory (both existing directories on one
// filesystem). The root mount point upperDir+"-root" is created and
// removed by Close. The overlay is mounted by SetLowers.
func NewBuild(upperDir, workDir string) (*Build, error) {
	upper, err := buildDir(upperDir)
	if err != nil {
		return nil, err
	}
	work, err := buildDir(workDir)
	if err != nil {
		return nil, err
	}
	root := upper + "-root"
	err = os.Mkdir(root, 0o755)
	if errors.Is(err, fs.ErrExist) {
		// Left by a killed build: reusable when it is an empty directory.
		os.Remove(root)
		err = os.Mkdir(root, 0o755)
	}
	if err != nil {
		return nil, fmt.Errorf("sandbox: %w", err)
	}

	fds, err := syscall.Socketpair(syscall.AF_UNIX, syscall.SOCK_SEQPACKET|syscall.SOCK_CLOEXEC, 0)
	if err != nil {
		os.Remove(root)
		return nil, fmt.Errorf("sandbox: socketpair: %w", err)
	}
	hostEnd := os.NewFile(uintptr(fds[0]), "build-control")
	helperEnd := os.NewFile(uintptr(fds[1]), "build-helper-control")

	cmd := exec.Command("/proc/self/exe", buildArg, upper, work, root)
	cmd.Dir = "/"
	cmd.Env = []string{"GOMAXPROCS=1"}
	cmd.ExtraFiles = []*os.File{helperEnd} // fd 3 == controlFD
	cmd.SysProcAttr = &syscall.SysProcAttr{
		Cloneflags:                 syscall.CLONE_NEWUSER | syscall.CLONE_NEWNS | syscall.CLONE_NEWPID | syscall.CLONE_NEWNET,
		UidMappings:                []syscall.SysProcIDMap{{ContainerID: 0, HostID: os.Getuid(), Size: 1}},
		GidMappings:                []syscall.SysProcIDMap{{ContainerID: 0, HostID: os.Getgid(), Size: 1}},
		GidMappingsEnableSetgroups: false,
		Pdeathsig:                  syscall.SIGKILL,
	}
	err = cmd.Start()
	helperEnd.Close()
	if err != nil {
		hostEnd.Close()
		os.Remove(root)
		return nil, cloneErr(err)
	}
	c, err := newConn(hostEnd)
	if err != nil {
		cmd.Process.Kill()
		cmd.Wait()
		os.Remove(root)
		return nil, fmt.Errorf("sandbox: %w", err)
	}
	b := &Build{root: root, c: c, exited: make(chan struct{})}
	go func() {
		b.waitErr = cmd.Wait()
		close(b.exited)
	}()
	_, err = b.reply()
	if err != nil {
		c.close()
		<-b.exited
		os.Remove(root)
		return nil, err
	}
	return b, nil
}

func buildDir(p string) (string, error) {
	abs, err := filepath.Abs(p)
	if err != nil {
		return "", fmt.Errorf("sandbox: %w", err)
	}
	st, err := os.Stat(abs)
	if err != nil {
		return "", fmt.Errorf("sandbox: %w", err)
	}
	if !st.IsDir() {
		return "", fmt.Errorf("sandbox: %s is not a directory", abs)
	}
	return abs, nil
}

// SetLowers (re)mounts the root overlay with farms as lower layers,
// topmost first. A mounted
// overlay is unmounted first (as by Unmount).
func (b *Build) SetLowers(farms []string) error {
	if len(farms) == 0 {
		return errors.New("sandbox: no lower layers")
	}
	abs := make([]string, len(farms))
	for i, f := range farms {
		a, err := filepath.Abs(f)
		if err != nil {
			return fmt.Errorf("sandbox: %w", err)
		}
		abs[i] = a
	}
	b.mu.Lock()
	defer b.mu.Unlock()
	_, err := b.call(enc{buildOpLowers}.strs(abs))
	return err
}

// Unmount kills every process left in the sandbox and unmounts the root
// overlay and its /proc and /dev mounts, so the caller may edit the upper
// directory. It does nothing when nothing is mounted.
func (b *Build) Unmount() error {
	b.mu.Lock()
	defer b.mu.Unlock()
	_, err := b.call(enc{buildOpUnmount})
	return err
}

// Run executes script, from a sealed memfd as /proc/self/fd/3 (so it needs
// a #! line naming an interpreter of the root), in a child that entered
// the mounted root (see the package comment of this file): argv as given, environment exactly env, cwd /, umask 022, stdin
// /dev/null, stdout and stderr copied to log (nil discards). After
// timeout (none when <= 0) the script's process group is killed with
// SIGKILL. Every process the script left behind is killed before Run
// returns. A script that cannot be executed is reported as exit status
// 127 with an "execve: <error>" line on log, as apk does.
func (b *Build) Run(script []byte, argv, env []string, log io.Writer, timeout time.Duration) (BuildResult, error) {
	if len(argv) == 0 {
		return BuildResult{}, errors.New("sandbox: empty argv")
	}
	if log == nil {
		log = io.Discard
	}
	b.mu.Lock()
	defer b.mu.Unlock()
	if b.c == nil {
		return BuildResult{}, errors.New("sandbox: build sandbox is closed")
	}
	memfd, err := buildMemfd(script)
	if err != nil {
		return BuildResult{}, err
	}
	defer syscall.Close(memfd)
	r, w, err := os.Pipe()
	if err != nil {
		return BuildResult{}, fmt.Errorf("sandbox: %w", err)
	}
	copied := make(chan error, 1)
	go func() {
		copied <- buildCopyLog(log, r)
		r.Close()
	}()
	ns := uint64(0)
	if timeout > 0 {
		ns = uint64(timeout)
	}
	err = b.c.send(enc{buildOpRun}.strs(argv).strs(env).num(ns), memfd, int(w.Fd()))
	// The helper has its own copy now; the log ends when the script and
	// everything it started are gone.
	w.Close()
	var d dec
	if err != nil {
		err = b.deadErr(err)
	} else {
		d, err = b.reply()
	}
	cerr := <-copied
	if err != nil {
		return BuildResult{}, err
	}
	res := BuildResult{Exit: int(d.num()), Signal: int(d.num()), TimedOut: d.num() == 1}
	if d.err != nil {
		return BuildResult{}, d.err
	}
	if cerr != nil {
		return res, fmt.Errorf("sandbox: build log: %w", cerr)
	}
	return res, nil
}

// buildCopyLog copies the script output to log; when log fails it keeps
// draining the pipe so the script never blocks on it.
func buildCopyLog(log io.Writer, r io.Reader) error {
	_, err := io.Copy(log, r)
	if err != nil {
		io.Copy(io.Discard, r)
	}
	return err
}

// Close stops the helper (which kills every process in the sandbox; its
// mounts end with its mount namespace) and removes the root mount point.
func (b *Build) Close() error {
	b.mu.Lock()
	defer b.mu.Unlock()
	if b.c == nil {
		return nil
	}
	err := b.c.send(enc{buildOpQuit})
	if err == nil {
		m, rerr := b.c.recv()
		if rerr == nil {
			closeFDs(m.fds)
		}
	}
	b.c.close()
	b.c = nil
	<-b.exited
	err = nil
	if b.waitErr != nil {
		err = fmt.Errorf("sandbox: build helper: %w", b.waitErr)
	}
	rerr := os.Remove(b.root)
	if rerr != nil && !errors.Is(rerr, fs.ErrNotExist) && err == nil {
		err = fmt.Errorf("sandbox: %w", rerr)
	}
	return err
}

// call sends one request and returns the helper's reply.
func (b *Build) call(data []byte) (dec, error) {
	if b.c == nil {
		return dec{}, errors.New("sandbox: build sandbox is closed")
	}
	err := b.c.send(data)
	if err != nil {
		return dec{}, b.deadErr(err)
	}
	return b.reply()
}

func (b *Build) reply() (dec, error) {
	m, err := b.c.recv()
	if err != nil {
		return dec{}, b.deadErr(err)
	}
	closeFDs(m.fds)
	if len(m.data) == 0 {
		return dec{}, errProtocol
	}
	d := dec{b: m.data[1:]}
	switch m.data[0] {
	case buildOpOK:
		return d, nil
	case buildOpErr:
		msg := d.str()
		if d.err != nil {
			return dec{}, d.err
		}
		return dec{}, errors.New("sandbox: " + msg)
	}
	return dec{}, errProtocol
}

func (b *Build) deadErr(err error) error {
	return fmt.Errorf("sandbox: build helper exited: %v", err)
}

// buildMemfd returns a sealed close-on-exec memfd holding script.
func buildMemfd(script []byte) (int, error) {
	if sysBuildMemfdCreate == 0 {
		return -1, errors.New("sandbox: memfd_create is not supported on " + runtime.GOARCH)
	}
	name, err := syscall.BytePtrFromString("build-script")
	if err != nil {
		return -1, err
	}
	fd, _, errno := syscall.Syscall(sysBuildMemfdCreate, uintptr(unsafe.Pointer(name)), buildMfdCloexec|buildMfdAllowSealing|buildMfdExec, 0)
	if errno == syscall.EINVAL {
		// Linux < 6.3 has no MFD_EXEC; memfds are executable there.
		fd, _, errno = syscall.Syscall(sysBuildMemfdCreate, uintptr(unsafe.Pointer(name)), buildMfdCloexec|buildMfdAllowSealing, 0)
	}
	if errno != 0 {
		return -1, fmt.Errorf("sandbox: memfd_create: %w", errno)
	}
	for rest := script; len(rest) > 0; {
		n, err := syscall.Write(int(fd), rest)
		if err == syscall.EINTR {
			continue
		}
		if err != nil {
			syscall.Close(int(fd))
			return -1, fmt.Errorf("sandbox: write script memfd: %w", err)
		}
		rest = rest[n:]
	}
	_, _, errno = syscall.Syscall(syscall.SYS_FCNTL, fd, buildFAddSeals, buildSeals)
	if errno != 0 {
		syscall.Close(int(fd))
		return -1, fmt.Errorf("sandbox: seal script memfd: %w", errno)
	}
	return int(fd), nil
}

// buildHelper is the helper process's state.
type buildHelper struct {
	c                 *conn
	upper, work, root string
	mounted           bool     // the root overlay is mounted
	mounts            []string // mounted paths in mount order, to unmount in reverse
}

func runBuild() int {
	// One thread forks the scripts: Pdeathsig follows the forking thread.
	runtime.LockOSThread()
	syscall.CloseOnExec(controlFD)
	c, err := newConn(os.NewFile(controlFD, "control"))
	if err != nil {
		return 1
	}
	h := &buildHelper{c: c}
	err = h.setup()
	if err != nil {
		h.send(enc{buildOpErr}.str(err.Error()))
		return 1
	}
	err = h.send(enc{buildOpOK})
	if err != nil {
		return 1
	}
	for {
		m, err := c.recv()
		if err != nil || len(m.data) == 0 {
			closeFDs(m.fds)
			break
		}
		op := m.data[0]
		if op == buildOpRun {
			h.run(m)
			continue
		}
		closeFDs(m.fds)
		switch op {
		case buildOpLowers:
			d := dec{b: m.data[1:]}
			farms := d.strs()
			if d.err != nil {
				h.reply(d.err)
				continue
			}
			h.reply(h.setLowers(farms))
		case buildOpUnmount:
			h.reply(h.unmount())
		case buildOpQuit:
			h.reply(h.unmount())
			c.close()
			return 0
		default:
			h.reply(errProtocol)
		}
	}
	h.unmount()
	c.close()
	return 0
}

func (h *buildHelper) setup() error {
	if len(os.Args) != 5 {
		return errors.New("bad build helper arguments")
	}
	h.upper, h.work, h.root = os.Args[2], os.Args[3], os.Args[4]
	if os.Getpid() != 1 {
		return errors.New("build helper is not pid 1 of a new pid namespace")
	}
	// Terminal signals for the caller's process group must not kill the
	// helper; caught (not ignored) so exec restores defaults in scripts.
	signal.Notify(make(chan os.Signal, 1), syscall.SIGINT, syscall.SIGQUIT, syscall.SIGTSTP, syscall.SIGTTIN, syscall.SIGTTOU, syscall.SIGHUP)
	err := syscall.Mount("", "/", "", syscall.MS_REC|syscall.MS_PRIVATE, "")
	if err != nil {
		return mountErr("make / private", err)
	}
	_, _, errno := syscall.RawSyscall6(syscall.SYS_PRCTL, prSetNoNewPrivs, 1, 0, 0, 0, 0)
	if errno != 0 {
		return fmt.Errorf("prctl(PR_SET_NO_NEW_PRIVS): %w", errno)
	}
	syscall.Umask(0o022)
	return nil
}

func (h *buildHelper) send(data []byte, fds ...int) error {
	return h.c.send(data, fds...)
}

func (h *buildHelper) reply(err error) {
	if err != nil {
		h.send(enc{buildOpErr}.str(err.Error()))
		return
	}
	h.send(enc{buildOpOK})
}

func (h *buildHelper) setLowers(farms []string) error {
	err := h.unmount()
	if err != nil {
		return err
	}
	if len(farms) == 0 {
		return errors.New("no lower layers")
	}
	opts, fds, err := buildOverlayOpts(farms, h.upper, h.work)
	if err == nil {
		err = syscall.Mount("overlay", h.root, "overlay", 0, opts)
		if err != nil {
			err = mountErr("mount overlay on "+h.root, err)
		}
	}
	closeFDs(fds)
	if err != nil {
		return err
	}
	h.mounts = append(h.mounts, h.root)
	h.mounted = true
	return nil
}

// buildOverlayOpts returns the overlay mount data and the descriptors it
// refers to (closed by the caller after the mount).
func buildOverlayOpts(farms []string, upper, work string) (string, []int, error) {
	opts := "lowerdir=" + strings.Join(farms, ":") + ",upperdir=" + upper + ",workdir=" + work + ",userxattr"
	plain := len(opts) <= buildMaxOpts && !strings.ContainsAny(upper+work, ",:\\")
	for _, f := range farms {
		if strings.ContainsAny(f, ",:\\") {
			plain = false
		}
	}
	if plain {
		return opts, nil, nil
	}
	// Paths the kernel resolves through descriptors: short, and free of
	// the separators overlayfs and the mount option parser split on.
	var fds []int
	paths := make([]string, 0, len(farms)+2)
	for _, p := range append(append([]string(nil), farms...), upper, work) {
		fd, err := openPath(p)
		if err != nil {
			closeFDs(fds)
			return "", nil, fmt.Errorf("open %s: %w", p, err)
		}
		fds = append(fds, fd)
		paths = append(paths, buildFDPath(fd))
	}
	n := len(farms)
	opts = "lowerdir=" + strings.Join(paths[:n], ":") + ",upperdir=" + paths[n] + ",workdir=" + paths[n+1] + ",userxattr"
	if len(opts) > buildPageOpts {
		closeFDs(fds)
		return "", nil, fmt.Errorf("too many lower layers (%d) for one overlay mount", n)
	}
	return opts, fds, nil
}

func buildFDPath(fd int) string { return "/proc/self/fd/" + strconv.Itoa(fd) }

// buildOpenDir creates dir/name (mode 0755) if missing and opens it as an
// O_PATH directory, refusing symlinks.
func buildOpenDir(dirfd int, dir, name string) (int, error) {
	err := syscall.Mkdirat(dirfd, name, 0o755)
	if err != nil && err != syscall.EEXIST {
		return -1, fmt.Errorf("mkdir %s/%s: %w", dir, name, err)
	}
	fd, err := syscall.Openat(dirfd, name, oPath|syscall.O_DIRECTORY|syscall.O_NOFOLLOW|syscall.O_CLOEXEC, 0)
	if err != nil {
		return -1, fmt.Errorf("open %s/%s: %w", dir, name, err)
	}
	return fd, nil
}

// buildOpenFile creates an empty regular file name under dirfd if missing
// and opens it O_PATH; it must not be a directory or a symlink.
func buildOpenFile(dirfd int, path, name string) (int, error) {
	fd, err := syscall.Openat(dirfd, name, syscall.O_WRONLY|syscall.O_CREAT|syscall.O_EXCL|syscall.O_NOFOLLOW|syscall.O_CLOEXEC, 0o644)
	if err == nil {
		syscall.Close(fd)
	} else if err != syscall.EEXIST {
		return -1, fmt.Errorf("create %s: %w", path, err)
	}
	fd, err = syscall.Openat(dirfd, name, oPath|syscall.O_NOFOLLOW|syscall.O_CLOEXEC, 0)
	if err != nil {
		return -1, fmt.Errorf("open %s: %w", path, err)
	}
	var st syscall.Stat_t
	err = syscall.Fstat(fd, &st)
	if err == nil && (st.Mode&syscall.S_IFMT == syscall.S_IFDIR || st.Mode&syscall.S_IFMT == syscall.S_IFLNK) {
		err = errors.New("not a file")
	}
	if err != nil {
		syscall.Close(fd)
		return -1, fmt.Errorf("%s: %w", path, err)
	}
	return fd, nil
}

// unmount kills every other process and unmounts in reverse mount order.
// A mount a script already removed is skipped; one that stays busy is
// detached (nothing holds it once every process is gone).
func (h *buildHelper) unmount() error {
	h.mounted = false
	buildKillAll()
	var first error
	var left []string
	for i := len(h.mounts) - 1; i >= 0; i-- {
		p := h.mounts[i]
		err := syscall.Unmount(p, buildUmountNoFollow)
		if err == syscall.EBUSY {
			err = syscall.Unmount(p, buildUmountNoFollow|syscall.MNT_DETACH)
		}
		if err == syscall.EINVAL || err == syscall.ENOENT {
			err = nil
		}
		if err != nil {
			left = append(left, p)
			if first == nil {
				first = fmt.Errorf("umount %s: %w", p, err)
			}
		}
	}
	h.mounts = h.mounts[:0]
	for i := len(left) - 1; i >= 0; i-- {
		h.mounts = append(h.mounts, left[i])
	}
	return first
}

// buildKillAll kills every other process of the pid namespace (kill(-1)
// from its pid 1 reaches all of them) and reaps until none is left:
// orphans re-parent to pid 1, so ECHILD means the namespace is empty.
func buildKillAll() {
	for {
		syscall.Kill(-1, syscall.SIGKILL)
		_, err := syscall.Wait4(-1, nil, 0, nil)
		if err != nil && err != syscall.EINTR {
			return
		}
	}
}

// run executes one script and replies with how it ended.
func (h *buildHelper) run(m message) {
	defer closeFDs(m.fds)
	d := dec{b: m.data[1:]}
	argv := d.strs()
	env := d.strs()
	timeout := d.num()
	if d.err != nil || len(argv) == 0 || len(m.fds) != 2 {
		h.reply(errProtocol)
		return
	}
	if !h.mounted {
		h.reply(errors.New("the root overlay is not mounted (SetLowers first)"))
		return
	}
	memfd, logW := m.fds[0], m.fds[1]
	// Stdin is the host's /dev/null opened read-only: the same node the
	// root's dev/null is bound from.
	null, err := syscall.Open("/dev/null", syscall.O_RDONLY|syscall.O_CLOEXEC, 0)
	if err != nil {
		h.reply(fmt.Errorf("open /dev/null: %w", err))
		return
	}
	// The memfd is fd 3 without close-on-exec: a #! interpreter reopens
	// /proc/self/fd/3. The child enters the root in its own mount
	// namespace, then executes the script (runBuildEnter).
	attr := &syscall.ProcAttr{
		Dir:   "/",
		Env:   env,
		Files: []uintptr{uintptr(null), uintptr(logW), uintptr(logW), uintptr(memfd)},
		Sys: &syscall.SysProcAttr{
			Cloneflags: syscall.CLONE_NEWNS,
			Setsid:     true,
			Pdeathsig:  syscall.SIGKILL,
		},
	}
	pid, err := syscall.ForkExec("/proc/self/exe", append([]string{"sting-build-script", buildEnterArg, h.root}, argv...), attr)
	syscall.Close(null)
	if err != nil {
		syscall.Write(logW, []byte("execve: "+err.Error()+"\n"))
		h.send(enc{buildOpOK}.num(buildExecFailed).num(0).num(0))
		return
	}
	// Only the script and its descendants hold the log pipe now.
	closeFDs(m.fds)
	m.fds = nil

	done := make(chan syscall.WaitStatus, 1)
	go func() {
		var ws syscall.WaitStatus
		for {
			_, err := syscall.Wait4(pid, &ws, 0, nil)
			if err != syscall.EINTR {
				break
			}
		}
		done <- ws
	}()
	var expired <-chan time.Time
	if timeout > 0 {
		t := time.NewTimer(time.Duration(min(timeout, uint64(1<<63-1))))
		defer t.Stop()
		expired = t.C
	}
	var ws syscall.WaitStatus
	timedOut := uint64(0)
	select {
	case ws = <-done:
	case <-expired:
		timedOut = 1
		syscall.Kill(-pid, syscall.SIGKILL)
		syscall.Kill(-1, syscall.SIGKILL)
		ws = <-done
	}
	// Leftovers would keep the log pipe open (and the root busy).
	buildKillAll()
	var exit, sig uint64
	switch {
	case ws.Exited():
		exit = uint64(ws.ExitStatus())
	case ws.Signaled():
		sig = uint64(ws.Signal())
	}
	h.send(enc{buildOpOK}.num(exit).num(sig).num(timedOut))
}
