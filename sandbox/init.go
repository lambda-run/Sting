package sandbox

import (
	"fmt"
	"os"
	"os/signal"
	"runtime"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"unsafe"

	"github.com/lambda-run/Sting/proc"
)

// initArg is argv[1] of the sandbox init process. Any binary linking this
// package can create sandboxes: New re-executes /proc/self/exe with this
// argument and the package's init function turns that process into the
// sandbox init before main (or a test binary's TestMain) runs.
const initArg = "__sandbox-init"

// controlFD is the init process's end of the control socket.
const controlFD = 3

// Syscall numbers are identical on every Linux architecture for these
// (reference/go-plan/repos/go.googlesource.com__sys/unix/zsysnum_linux_amd64.go:346,356
// and zsysnum_linux_arm64.go:289,299).
const (
	sysPidfdSendSignal = 424
	sysPidfdOpen       = 434
	// unix/zerrors_linux.go:2963
	prSetChildSubreaper = 0x24
	// O_PATH, absent from package syscall: unix/zerrors_linux_amd64.go:194,
	// zerrors_linux_arm64.go:196, zerrors_linux_riscv64.go:191.
	oPath = 0x200000
)

func init() {
	if len(os.Args) == 4 && os.Args[1] == initArg {
		os.Exit(runInit(os.Args[2], os.Args[3]))
	}
}

// initState is the init process: it owns the namespaces and every process
// started in them.
type initState struct {
	c   *conn
	wmu sync.Mutex // serializes writes to c

	// mu orders fork+register against reaping, so a child's opExit is
	// always sent after its opPid.
	mu   sync.Mutex
	kids map[int]bool // pids spawned on request, not yet reported
}

func runInit(lower, sizeArg string) int {
	syscall.CloseOnExec(controlFD)
	c, err := newConn(os.NewFile(controlFD, "control"))
	if err != nil {
		return 1
	}
	st := &initState{c: c, kids: map[int]bool{}}
	_, _, errno := syscall.RawSyscall(syscall.SYS_PRCTL, prSetChildSubreaper, 1, 0)
	if errno != 0 {
		st.send(enc{opFail}.str("prctl(PR_SET_CHILD_SUBREAPER): " + errno.Error()))
		return 1
	}
	// Terminal signals for the caller's process group must not kill init;
	// caught (not ignored) so exec restores defaults in children.
	signal.Notify(make(chan os.Signal, 1), syscall.SIGINT, syscall.SIGQUIT, syscall.SIGTSTP, syscall.SIGTTIN, syscall.SIGTTOU, syscall.SIGHUP)

	upper, merged, err := mountLayers(lower, sizeArg)
	if err == nil {
		// Init got CAP_SYS_ADMIN (ambient, see New) only to mount. Children
		// copy the credentials of the thread that forks them, so every
		// spawn runs on this thread with all capabilities dropped: sandbox
		// processes can never unmount the overlay to reach the disk.
		runtime.LockOSThread()
		err = dropCaps()
	}
	if err != nil {
		st.send(enc{opFail}.str(err.Error()))
		return 1
	}
	err = st.send(enc{opReady}, upper, merged)
	syscall.Close(upper)
	syscall.Close(merged)
	if err != nil {
		return 1
	}

	sigch := make(chan os.Signal, 1)
	signal.Notify(sigch, syscall.SIGCHLD)
	go func() {
		for range sigch {
			st.mu.Lock()
			st.reap(syscall.WNOHANG)
			st.mu.Unlock()
		}
	}()

	for {
		m, err := c.recv()
		if err != nil || len(m.data) == 0 || m.data[0] == opShutdown {
			closeFDs(m.fds)
			break
		}
		if m.data[0] == opSpawn {
			st.spawn(m)
			continue
		}
		closeFDs(m.fds)
	}
	signal.Stop(sigch)
	st.shutdown()
	c.close()
	return 0
}

// mountLayers builds the sandbox inside the fresh user+mount namespace:
// mounts become private, a tmpfs is mounted over lower (holding upper/ and
// work/), and the overlay is stacked on top of it at the same path, so the
// tmpfs is reachable only through the descriptors returned (upper dir,
// overlay root, both O_PATH). Overlay options and the user.overlay.* xattr
// namespace follow reference/todo/docs/git.kernel.org/
// Documentation__filesystems__overlayfs.rst:882-885 ("userxattr ... useful
// for unprivileged mounting"); tmpfs size= per
// Documentation__filesystems__tmpfs.rst:92.
func mountLayers(lower, sizeArg string) (int, int, error) {
	size, err := strconv.ParseInt(sizeArg, 10, 64)
	if err != nil || size <= 0 {
		return -1, -1, fmt.Errorf("bad tmpfs size %q", sizeArg)
	}
	err = syscall.Mount("", "/", "", syscall.MS_REC|syscall.MS_PRIVATE, "")
	if err != nil {
		return -1, -1, mountErr("make mounts private", err)
	}
	var lst syscall.Stat_t
	err = syscall.Stat(lower, &lst)
	if err != nil {
		return -1, -1, fmt.Errorf("stat %s: %w", lower, err)
	}
	lowerFD, err := openPath(lower)
	if err != nil {
		return -1, -1, fmt.Errorf("open %s: %w", lower, err)
	}
	defer syscall.Close(lowerFD)

	err = syscall.Mount("tmpfs", lower, "tmpfs", syscall.MS_NOSUID|syscall.MS_NODEV, "mode=0700,size="+sizeArg)
	if err != nil {
		return -1, -1, mountErr("mount tmpfs", err)
	}
	tmpFD, err := openPath(lower)
	if err != nil {
		return -1, -1, fmt.Errorf("open tmpfs: %w", err)
	}
	defer syscall.Close(tmpFD)
	tmp := "/proc/self/fd/" + strconv.Itoa(tmpFD)
	for _, d := range []string{"/upper", "/work"} {
		err = syscall.Mkdir(tmp+d, 0o700)
		if err != nil {
			return -1, -1, fmt.Errorf("mkdir tmpfs%s: %w", d, err)
		}
	}
	// The overlay root takes its attributes from upper/.
	err = syscall.Chmod(tmp+"/upper", lst.Mode&0o7777)
	if err != nil {
		return -1, -1, fmt.Errorf("chmod upper: %w", err)
	}
	opts := "lowerdir=/proc/self/fd/" + strconv.Itoa(lowerFD) +
		",upperdir=" + tmp + "/upper,workdir=" + tmp + "/work,userxattr"
	err = syscall.Mount("overlay", lower, "overlay", 0, opts)
	if err != nil {
		return -1, -1, mountErr("mount overlay", err)
	}
	upper, err := openPath(tmp + "/upper")
	if err != nil {
		return -1, -1, fmt.Errorf("open upper: %w", err)
	}
	merged, err := openPath(lower)
	if err != nil {
		syscall.Close(upper)
		return -1, -1, fmt.Errorf("open overlay: %w", err)
	}
	err = syscall.Chdir("/")
	if err != nil {
		syscall.Close(upper)
		syscall.Close(merged)
		return -1, -1, err
	}
	return upper, merged, nil
}

func openPath(p string) (int, error) {
	return syscall.Open(p, oPath|syscall.O_DIRECTORY|syscall.O_CLOEXEC, 0)
}

// mountErr explains the usual reasons a rootless mount fails.
func mountErr(what string, err error) error {
	msg := what + ": " + err.Error()
	switch err {
	case syscall.EPERM, syscall.EACCES:
		if readSysctl("kernel/apparmor_restrict_unprivileged_userns") == "1" {
			msg += " (AppArmor restricts unprivileged user namespaces: kernel.apparmor_restrict_unprivileged_userns=1)"
		} else if what == "mount overlay" {
			msg += " (kernel " + kernelRelease() + " does not allow overlayfs in a user namespace; Linux >= 5.11 is required)"
		} else {
			msg += " (no CAP_SYS_ADMIN in the new user namespace)"
		}
	case syscall.ENODEV:
		msg += " (filesystem type not available in this kernel)"
	case syscall.EINVAL:
		if what == "mount overlay" {
			msg += " (overlayfs rejected the options or the lower filesystem; userxattr needs Linux >= 5.11, kernel is " + kernelRelease() + ")"
		}
	}
	return fmt.Errorf("%s", msg)
}

func readSysctl(name string) string {
	b, err := os.ReadFile("/proc/sys/" + name)
	if err != nil {
		return ""
	}
	return strings.TrimSpace(string(b))
}

func kernelRelease() string {
	r := readSysctl("kernel/osrelease")
	if r == "" {
		return "unknown"
	}
	return r
}

func (st *initState) send(data []byte, fds ...int) error {
	st.wmu.Lock()
	defer st.wmu.Unlock()
	return st.c.send(data, fds...)
}

func (st *initState) spawn(m message) {
	defer closeFDs(m.fds)
	d := dec{b: m.data[1:]}
	flags := d.num()
	dir := d.str()
	argv := d.strs()
	env := d.strs()
	nfiles := d.num()
	if d.err == nil && nfiles > uint64(len(d.b)) {
		d.err = errProtocol
	}
	files := make([]uintptr, 0, min(nfiles, maxFDs))
	next := 0
	for i := uint64(0); d.err == nil && i < nfiles; i++ {
		present := d.b[i] == 1
		if !present {
			files = append(files, ^uintptr(0)) // closed in the child
			continue
		}
		if next >= len(m.fds) {
			d.err = errProtocol
			break
		}
		files = append(files, uintptr(m.fds[next]))
		next++
	}
	if d.err != nil || len(argv) == 0 {
		st.send(enc{opSpawnErr}.str("sandbox: bad spawn request"))
		return
	}
	path := argv[0]
	if !strings.Contains(path, "/") {
		found, err := proc.LookPath(path, env)
		if err != nil {
			st.send(enc{opSpawnErr}.str(err.Error()))
			return
		}
		path = found
	}
	attr := &syscall.ProcAttr{
		Dir:   dir,
		Env:   env,
		Files: files,
		Sys: &syscall.SysProcAttr{
			Setsid:    flags&flagSetsid != 0,
			Setctty:   flags&flagSetctty != 0,
			Ctty:      0,
			Pdeathsig: syscall.SIGKILL,
		},
	}
	st.mu.Lock()
	defer st.mu.Unlock()
	pid, err := syscall.ForkExec(path, argv, attr)
	if err != nil {
		st.send(enc{opSpawnErr}.str(argv[0] + ": " + err.Error()))
		return
	}
	// The child cannot have been reaped yet (mu is held), so the pidfd
	// refers to it even if it already exited.
	pidfd, _, errno := syscall.Syscall(sysPidfdOpen, uintptr(pid), 0, 0)
	if errno != 0 {
		syscall.Kill(pid, syscall.SIGKILL)
		st.kids[pid] = false
		st.send(enc{opSpawnErr}.str("sandbox: pidfd_open: " + errno.Error()))
		return
	}
	st.kids[pid] = true
	st.send(enc{opPid}.num(uint64(pid)), int(pidfd))
	syscall.Close(int(pidfd))
}

// reap collects exited children (as a child subreaper that includes
// orphaned descendants) and reports the ones spawned on request. Caller
// holds st.mu.
// It returns false once init has no children left at all (ECHILD).
func (st *initState) reap(flags int) bool {
	for {
		var ws syscall.WaitStatus
		pid, err := syscall.Wait4(-1, &ws, flags, nil)
		if err == syscall.EINTR {
			continue
		}
		if err != nil {
			return false
		}
		if pid == 0 {
			return true
		}
		report, known := st.kids[pid]
		if known {
			delete(st.kids, pid)
		}
		if report {
			st.send(enc{opExit}.num(uint64(pid)).num(uint64(proc.ExitStatus(ws))))
		}
		flags = syscall.WNOHANG
	}
}

// shutdown kills every descendant. Init is a child subreaper, so orphans
// re-parent to it; killing its children until wait4 reports ECHILD covers
// the whole tree, including processes that double-forked or called setsid.
func (st *initState) shutdown() {
	st.mu.Lock()
	defer st.mu.Unlock()
	self := os.Getpid()
	for {
		kids := children(self)
		if len(kids) == 0 {
			if !st.reap(syscall.WNOHANG) {
				return
			}
			// The children files can miss entries while the list
			// changes; the full scan is authoritative.
			kids = scanChildren(self)
		}
		for _, k := range kids {
			syscall.Kill(k, syscall.SIGKILL)
		}
		st.reap(0)
	}
}

// children lists init's children from /proc/self/task/*/children (one file
// per thread; needs CONFIG_PROC_CHILDREN), falling back to scanChildren.
func children(self int) []int {
	tasks, err := os.ReadDir("/proc/self/task")
	if err != nil {
		return scanChildren(self)
	}
	var out []int
	for _, t := range tasks {
		b, err := os.ReadFile("/proc/self/task/" + t.Name() + "/children")
		if err != nil {
			return scanChildren(self)
		}
		for _, f := range strings.Fields(string(b)) {
			p, err := strconv.Atoi(f)
			if err == nil {
				out = append(out, p)
			}
		}
	}
	return out
}

// scanChildren lists processes whose parent is self by reading every
// /proc/<pid>/stat.
func scanChildren(self int) []int {
	d, err := os.Open("/proc")
	if err != nil {
		return nil
	}
	names, _ := d.Readdirnames(-1)
	d.Close()
	var out []int
	for _, n := range names {
		p, err := strconv.Atoi(n)
		if err != nil {
			continue
		}
		if parentOf(p) == self {
			out = append(out, p)
		}
	}
	return out
}

func parentOf(pid int) int {
	b, err := os.ReadFile("/proc/" + strconv.Itoa(pid) + "/stat")
	if err != nil {
		return -1
	}
	// Fields after the parenthesized comm: state ppid ...
	i := strings.LastIndexByte(string(b), ')')
	if i < 0 {
		return -1
	}
	f := strings.Fields(string(b[i+1:]))
	if len(f) < 2 {
		return -1
	}
	ppid, err := strconv.Atoi(f[1])
	if err != nil {
		return -1
	}
	return ppid
}

// dropCaps clears the permitted, effective and inheritable capability sets
// of the calling OS thread; the ambient set is cleared with them. capset
// ABI as used by the Go runtime ($GOROOT/src/syscall/exec_linux.go:172-187,
// 512-528): header {version, pid}, two {effective, permitted, inheritable}.
func dropCaps() error {
	const linuxCapabilityVersion3 = 0x20080522
	hdr := [2]uint32{linuxCapabilityVersion3, 0}
	var data [6]uint32
	_, _, errno := syscall.RawSyscall(syscall.SYS_CAPSET, uintptr(unsafe.Pointer(&hdr[0])), uintptr(unsafe.Pointer(&data[0])), 0)
	if errno != 0 {
		return fmt.Errorf("drop capabilities: %w", errno)
	}
	return nil
}
