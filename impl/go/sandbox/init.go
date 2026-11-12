//go:build linux

package sandbox

import (
	"fmt"
	"os"
	"os/signal"
	"runtime"
	"runtime/debug"
	"strings"
	"sync"
	"syscall"
	"unsafe"

	"github.com/lambda-run/Sting/proc"
)

// initArg is argv[1] of the sandbox init process and templateArg (see
// template.go) that of the template. Any binary linking this package can
// create sandboxes: StartTemplate re-executes /proc/self/exe as the
// template, the template executes its own executable as each sandbox's
// init, and the package's init function turns those processes into the
// template or the init before main (or a test binary's TestMain) runs.
const initArg = "__sandbox-init"

// controlFD is the init process's end of the control socket.
const controlFD = 3

// Syscall numbers are identical on every Linux architecture for these
// (reference/go-plan/repos/go.googlesource.com__sys/unix/zsysnum_linux_amd64.go:346,356
// and zsysnum_linux_arm64.go:289,299).
const (
	sysPidfdSendSignal = 424
	sysPidfdOpen       = 434
	// unix/zerrors_linux.go:2990
	prSetNoNewPrivs = 0x26
	// O_PATH, absent from package syscall: unix/zerrors_linux_amd64.go:194,
	// zerrors_linux_arm64.go:196, zerrors_linux_riscv64.go:191.
	oPath = 0x200000
)

func init() {
	if len(os.Args) < 2 {
		return
	}
	switch os.Args[1] {
	case initArg:
		os.Exit(runInit(os.Args[2:]))
	case templateArg:
		os.Exit(runTemplate())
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

// runInit is the sandbox init, started by the template (spec/env.md 8.2,
// 8.6). Arguments: "env" SIZE PROJECT TREE IDENTITY HOME [HOSTPATH...] or
// "host" SIZE PROJECT HOME.
func runInit(args []string) int {
	syscall.CloseOnExec(controlFD)
	c, err := newConn(os.NewFile(controlFD, "control"))
	if err != nil {
		return 1
	}
	st := &initState{c: c, kids: map[int]bool{}}
	if os.Getpid() != 1 {
		st.send(enc{opFail}.str("init is not pid 1 of a new pid namespace"))
		return 1
	}
	// Terminal signals for the caller's process group must not kill init;
	// caught (not ignored) so exec restores defaults in children.
	signal.Notify(make(chan os.Signal, 1), syscall.SIGINT, syscall.SIGQUIT, syscall.SIGTSTP, syscall.SIGTTIN, syscall.SIGTTOU, syscall.SIGHUP)

	var fds []int
	switch {
	case len(args) >= 6 && args[0] == "env":
		fds, err = mountEnvLayers(args[1], args[2], args[3], args[4], args[5], args[6:])
	case len(args) == 4 && args[0] == "host":
		fds, err = mountLayers(args[2], args[3], args[1])
	default:
		err = errProtocol
	}
	if err == nil {
		// Init holds the namespace's capabilities only to mount. Children
		// copy the credentials of the thread that forks them, so every
		// spawn runs on this thread with all capabilities dropped and
		// no_new_privs set: sandbox processes can never unmount the
		// overlay to reach the disk, nor gain privileges through exec.
		runtime.LockOSThread()
		err = dropCaps()
	}
	if err == nil {
		_, _, errno := syscall.RawSyscall6(syscall.SYS_PRCTL, prSetNoNewPrivs, 1, 0, 0, 0, 0)
		if errno != 0 {
			err = fmt.Errorf("prctl(PR_SET_NO_NEW_PRIVS): %w", errno)
		}
	}
	if err == nil {
		// Workloads never legitimately need raw AF_VSOCK: the host
		// control transport is broker-only, and net-enabled sandboxes
		// reach egress through the broker's TCP loopback proxy. Without
		// this a no_net child could open vsock itself — CLONE_NEWNET
		// does not namespace AF_VSOCK — and reach the host forwarder
		// directly, defeating NoNet.
		err = denyVsock()
	}
	if err != nil {
		st.send(enc{opFail}.str(err.Error()))
		return 1
	}
	// Setup garbage (mountinfo, directory listings) is not needed again.
	debug.FreeOSMemory()
	err = st.send(enc{opReady}, fds...)
	closeFDs(fds)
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
		} else if strings.HasPrefix(what, "mount overlay") {
			msg += " (kernel " + kernelRelease() + " does not allow overlayfs in a user namespace; Linux >= 5.11 is required)"
		} else {
			msg += " (no CAP_SYS_ADMIN in the new user namespace)"
		}
	case syscall.ENODEV:
		msg += " (filesystem type not available in this kernel)"
	case syscall.EINVAL:
		if strings.HasPrefix(what, "mount overlay") {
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
			Setpgid:   flags&flagSetpgid != 0,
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
	err = st.send(enc{opPid}.num(uint64(pid)), int(pidfd))
	syscall.Close(int(pidfd))
	if err != nil {
		return
	}
	// Hold off reaping (mu stays held) until the host has resolved the
	// child's pid through the pidfd: a reaped child no longer has one.
	// The host sends nothing else in between (its Spawn holds the write
	// side), so any other message here means the connection is gone.
	ack, err := st.c.recv()
	closeFDs(ack.fds)
	if err != nil || len(ack.data) != 1 || ack.data[0] != opAck {
		st.c.close()
	}
}

// reap collects exited children (as pid 1 of the namespace that includes
// every orphaned process in it) and reports the ones spawned on request.
// Caller holds st.mu. It returns false once init has no children left at
// all (ECHILD).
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
			// The raw wait status word, not the shell-collapsed code:
			// proc.Wait() cannot distinguish exit 137 from kill -9.
			st.send(enc{opExit}.num(uint64(pid)).num(uint64(ws)))
		}
		flags = syscall.WNOHANG
	}
}

// shutdown kills every other process of the pid namespace (kill(-1) from
// its pid 1 reaches all of them, whatever their session or parent) and
// reaps until none is left; everything orphaned re-parents to init, so
// ECHILD means the namespace is empty.
func (st *initState) shutdown() {
	st.mu.Lock()
	defer st.mu.Unlock()
	for {
		syscall.Kill(-1, syscall.SIGKILL)
		if !st.reap(0) {
			return
		}
	}
}

// dropCaps clears the permitted, effective and inheritable capability sets
// of the calling OS thread; the ambient set is cleared with them. capset
// ABI as used by the Go runtime ($GOROOT/src/syscall/exec_linux.go:172-187,
// 512-528): header {version, pid}, two {effective, permitted, inheritable}.
func dropCaps() error {
	// The bounding set first (it needs CAP_SETPCAP): a uid-0 exec would
	// otherwise regain every capability it allows.
	const prCapbsetDrop, prCapAmbient, prCapAmbientClearAll = 24, 47, 4
	for c := uintptr(0); c < 64; c++ {
		_, _, errno := syscall.RawSyscall(syscall.SYS_PRCTL, prCapbsetDrop, c, 0)
		if errno == syscall.EINVAL {
			break // past the last capability
		}
		if errno != 0 {
			return fmt.Errorf("drop bounding capability %d: %w", c, errno)
		}
	}
	syscall.RawSyscall6(syscall.SYS_PRCTL, prCapAmbient, prCapAmbientClearAll, 0, 0, 0, 0)
	const linuxCapabilityVersion3 = 0x20080522
	hdr := [2]uint32{linuxCapabilityVersion3, 0}
	var data [6]uint32
	_, _, errno := syscall.RawSyscall(syscall.SYS_CAPSET, uintptr(unsafe.Pointer(&hdr[0])), uintptr(unsafe.Pointer(&data[0])), 0)
	if errno != 0 {
		return fmt.Errorf("drop capabilities: %w", errno)
	}
	return nil
}
