//go:build linux

package sandbox

import (
	"debug/elf"
	"errors"
	"fmt"
	"os"
	"os/signal"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"
	"unsafe"

	"github.com/lambda-run/Sting/cgroup"
	"github.com/lambda-run/Sting/proc"
)

// open_tree(2) and move_mount(2), identical on every Linux architecture
// (reference/go-plan/repos/go.googlesource.com__sys/unix/zsysnum_linux_amd64.go:350-351,
// zsysnum_linux_arm64.go:293-294; flags from zerrors_linux.go).
const (
	sysOpenTree          = 428
	sysMoveMount         = 429
	openTreeClone        = 0x1
	openTreeCloexec      = syscall.O_CLOEXEC
	moveMountFEmptyPath  = 0x4
	templateRootSize     = "16m"
	probeXattr           = "user.sting.probe"
	insideNull           = "/.sting/dev/null"
	identityDirs         = "/.sting/id"
	sandboxTmpfsMountDir = "/.sting/a"
)

// devNodes are the device nodes every env sandbox gets (spec/env.md 8.1, 8.2).
var devNodes = []string{"null", "zero", "full", "random", "urandom", "tty"}

// tmplState is the template process.
type tmplState struct {
	c   *conn
	wmu sync.Mutex

	env, self              bool
	uid, gid               int
	name, group            string
	home, insideHome       string
	homeFiles, hostPaths   []string
	ramTier, diskTier      string
	rootDir, runtimeDirArg string

	exe   string // path the inits are executed from
	null  string
	files []homeFile // env.home_files read before pivot_root
	hosts []byte     // nil when unreadable
	resol []byte

	bound map[string]bool // project directories bound into R
	ids   map[string]bool // identity layers made, by env id
	binds chan bindReq    // served by the main thread (host mount namespace)
	kids  sync.Map        // pid -> true for live inits
}

type homeFile struct {
	rel  string
	data []byte
	mode uint32
}

type bindReq struct {
	path  string
	reply chan bindRes
}

type bindRes struct {
	fd  int
	err error
}

func (ts *tmplState) send(data []byte, fds ...int) error {
	ts.wmu.Lock()
	defer ts.wmu.Unlock()
	return ts.c.send(data, fds...)
}

func runTemplate() int {
	syscall.CloseOnExec(controlFD)
	c, err := newConn(os.NewFile(controlFD, "control"))
	if err != nil {
		return 1
	}
	ts := &tmplState{c: c, bound: map[string]bool{}, ids: map[string]bool{}, binds: make(chan bindReq)}
	m, err := c.recv()
	if err != nil || len(m.data) == 0 || m.data[0] != tSetup {
		return 1
	}
	d := dec{b: m.data[1:]}
	ts.env = d.num() == 1
	ts.self = d.num() == 1
	ts.uid = int(d.num())
	ts.gid = int(d.num())
	ts.name, ts.group, ts.home, ts.insideHome = d.str(), d.str(), d.str(), d.str()
	ts.homeFiles, ts.hostPaths = d.strs(), d.strs()
	ts.ramTier, ts.diskTier, ts.rootDir, ts.runtimeDirArg = d.str(), d.str(), d.str(), d.str()
	if d.err != nil {
		return 1
	}
	// Terminal signals for the caller's process group must not end the
	// template; caught (not ignored) so exec restores the defaults.
	signal.Notify(make(chan os.Signal, 1), syscall.SIGINT, syscall.SIGQUIT, syscall.SIGTSTP, syscall.SIGTTIN, syscall.SIGTTOU, syscall.SIGHUP)
	sigch := make(chan os.Signal, 8)
	signal.Notify(sigch, syscall.SIGCHLD)
	go ts.reap(sigch)

	if !ts.env {
		runtime.LockOSThread()
		ts.serve(ts.setupHost)
		return 0
	}
	// The template root lives in a mount namespace of its own thread: the
	// other threads keep the host's view, from which project directories
	// are cloned on demand (open_tree) and moved into R (move_mount).
	go func() {
		runtime.LockOSThread() // never unlocked: the thread dies with it
		ts.serve(ts.setupEnv)
		os.Exit(0)
	}()
	for r := range ts.binds {
		r.reply <- openTree(r.path)
	}
	return 0
}

// serve runs setup, reports it, then handles spawn requests until the
// connection ends; then every sandbox is killed.
func (ts *tmplState) serve(setup func() (string, error)) {
	reason, err := setup()
	if err != nil {
		ts.send(enc{tFail}.str(err.Error()))
		ts.killAll()
		return
	}
	err = ts.send(enc{tReady}.str(reason))
	if err != nil {
		return
	}
	for {
		m, err := ts.c.recv()
		if err != nil || len(m.data) == 0 {
			closeFDs(m.fds)
			break
		}
		if m.data[0] == tSpawn {
			ts.spawn(m)
			continue
		}
		closeFDs(m.fds)
	}
	ts.killAll()
}

// killAll kills every init (and with it its pid namespace) and waits
// until the reaper has collected them.
func (ts *tmplState) killAll() {
	for range 5000 {
		left := false
		ts.kids.Range(func(k, _ any) bool {
			syscall.Kill(k.(int), syscall.SIGKILL)
			left = true
			return true
		})
		if !left {
			return
		}
		time.Sleep(time.Millisecond)
	}
}

// reap collects exited inits and reports them.
func (ts *tmplState) reap(sigch chan os.Signal) {
	for range sigch {
		for {
			var ws syscall.WaitStatus
			pid, err := syscall.Wait4(-1, &ws, syscall.WNOHANG, nil)
			if err == syscall.EINTR {
				continue
			}
			if err != nil || pid <= 0 {
				break
			}
			ts.kids.Delete(pid)
			ts.send(enc{tExit}.num(uint64(pid)).num(uint64(proc.ExitStatus(ws))))
		}
	}
}

// cgroupStep waits for the host's tCgroup and enters the scope's
// D/template when asked; it returns why limits are unavailable.
func (ts *tmplState) cgroupStep() (string, error) {
	m, err := ts.c.recv()
	closeFDs(m.fds)
	if err != nil || len(m.data) < 2 || m.data[0] != tCgroup {
		return "", errProtocol
	}
	if m.data[1] != 1 {
		return "", nil
	}
	t, err := cgroup.Open(os.Getpid())
	if err == nil {
		err = t.EnterTemplate()
		t.Close()
	}
	if err != nil {
		return err.Error(), nil
	}
	return "", nil
}

// probe checks that tmpfs at dir stores user.* extended attributes, which
// overlayfs needs in a RAM upper layer (spec/env.md 8.1 step 4).
func probe(dir string) error {
	err := syscall.Setxattr(dir, probeXattr, []byte("y"), 0)
	if err != nil {
		return errors.New("Linux 6.6 or later is needed: tmpfs on Linux " + kernelRelease() + " cannot store the user.* extended attributes overlayfs keeps in a RAM upper layer")
	}
	syscall.Removexattr(dir, probeXattr)
	return nil
}

// setupHost is spec/env.md 8.6: every inherited mount read-only once, an
// empty tmpfs over $XDG_RUNTIME_DIR, the host root kept.
func (ts *tmplState) setupHost() (string, error) {
	err := syscall.Mount("", "/", "", syscall.MS_REC|syscall.MS_PRIVATE, "")
	if err != nil {
		return "", mountErr("make mounts private", err)
	}
	mounts, err := readMountinfo()
	if err != nil {
		return "", err
	}
	err = readOnlyHost(mounts)
	if err != nil {
		return "", err
	}
	probeDir := ts.runtimeDirArg
	if probeDir == "" {
		probeDir = "/tmp"
	}
	err = syscall.Mount("tmpfs", probeDir, "tmpfs", syscall.MS_NOSUID|syscall.MS_NODEV, "mode=0700,size=1m")
	if err != nil {
		return "", mountErr("mount tmpfs on "+probeDir, err)
	}
	err = probe(probeDir)
	if err != nil {
		return "", err
	}
	if ts.runtimeDirArg == "" {
		syscall.Unmount(probeDir, syscall.MNT_DETACH)
	}
	ts.exe = "/proc/self/exe"
	ts.null = "/dev/null"
	return ts.cgroupStep()
}

// setupEnv is the mount plan of spec/env.md 8.1.
func (ts *tmplState) setupEnv() (string, error) {
	err := syscall.Unshare(syscall.CLONE_NEWNS)
	if err != nil {
		return "", fmt.Errorf("unshare mount namespace: %w", err)
	}
	// 1.
	err = syscall.Mount("", "/", "", syscall.MS_REC|syscall.MS_PRIVATE, "")
	if err != nil {
		return "", mountErr("make mounts private", err)
	}
	ts.readHostFiles()
	exe, err := syscall.Open("/proc/self/exe", syscall.O_RDONLY|syscall.O_CLOEXEC, 0)
	if err != nil {
		return "", fmt.Errorf("open /proc/self/exe: %w", err)
	}
	// Above the descriptors an init gets (0-3), which the child sets up
	// before it executes this one.
	high, _, errno := syscall.Syscall(syscall.SYS_FCNTL, uintptr(exe), syscall.F_DUPFD_CLOEXEC, 10)
	syscall.Close(exe)
	if errno != 0 {
		return "", fmt.Errorf("dup /proc/self/exe: %w", errno)
	}
	exe = int(high)
	ts.exe = "/proc/self/fd/" + strconv.Itoa(exe)
	ts.null = insideNull
	// 2.
	R := ts.rootDir
	err = syscall.Mount("tmpfs", R, "tmpfs", 0, "mode=0755,size="+templateRootSize)
	if err != nil {
		return "", mountErr("mount tmpfs on "+R, err)
	}
	// 3.
	for _, d := range []string{"/.sting", "/.sting/id", "/.sting/dev", "/.sting/a", "/.sting/old", "/proc"} {
		err = syscall.Mkdir(R+d, 0o755)
		if err != nil {
			return "", fmt.Errorf("mkdir %s: %w", R+d, err)
		}
	}
	for _, tier := range []struct{ src, at string }{{ts.ramTier, "/.sting/ram"}, {ts.diskTier, "/.sting/disk"}} {
		if tier.src == "" {
			continue
		}
		err = syscall.Mkdir(R+tier.at, 0o755)
		if err == nil {
			err = roBind(tier.src, R+tier.at, false)
		}
		if err != nil {
			return "", err
		}
	}
	for _, n := range devNodes {
		err = bindFile("/dev/"+n, R+"/.sting/dev/"+n)
		if err != nil {
			return "", err
		}
	}
	err = syscall.Mount("/proc", R+"/proc", "", syscall.MS_BIND|syscall.MS_REC, "")
	if err != nil {
		return "", mountErr("bind /proc", err)
	}
	for _, p := range ts.hostPaths {
		st, err := os.Stat(p)
		if err != nil {
			return "", errors.New("env.host_paths: " + p + ": no such file or directory")
		}
		err = mountPoint(R+p, st.IsDir())
		if err == nil {
			err = roBind(p, R+p, true)
		}
		if err != nil {
			return "", err
		}
	}
	err = bindLoaded(R)
	if err != nil {
		return "", err
	}
	// 4.
	err = probe(R + sandboxTmpfsMountDir)
	if err != nil {
		return "", err
	}
	reason, err := ts.cgroupStep()
	if err != nil {
		return "", err
	}
	// 5.
	err = syscall.Chdir(R)
	moved := false
	if err == nil {
		err = syscall.PivotRoot(R, R+"/.sting/old")
	}
	if errors.Is(err, syscall.EINVAL) {
		// An initramfs-rooted kernel keeps the process root on rootfs,
		// which pivot_root refuses. Switch the root the way switch_root
		// does instead: move the new root over the old one and chroot via
		// the cwd, which still pins the moved mount — a chdir("/") would
		// resolve the covered rootfs dentry verbatim and never reach it.
		// The rootfs stays mounted underneath, unreachable.
		err = syscall.Mount(R, "/", "", syscall.MS_MOVE, "")
		if err == nil {
			err = syscall.Chroot(".")
			moved = err == nil
		}
	}
	if err == nil {
		err = syscall.Chdir("/")
	}
	if err == nil && !moved {
		err = syscall.Unmount("/.sting/old", syscall.MNT_DETACH)
	}
	if err != nil {
		return "", fmt.Errorf("pivot_root: %w", err)
	}
	return reason, nil
}

// bindLoaded binds into R, read-only at their paths, the shared objects
// this process has mapped (a dynamically linked sting: the ELF
// interpreter and libraries the inits need to start; none when static).
func bindLoaded(R string) error {
	maps, err := os.ReadFile("/proc/self/maps")
	if err != nil {
		return err
	}
	exe, _ := os.Readlink("/proc/self/exe")
	var paths []string
	for line := range strings.Lines(string(maps)) {
		f := strings.Fields(line)
		if len(f) == 6 && strings.HasPrefix(f[5], "/") && f[5] != exe {
			paths = append(paths, f[5])
		}
	}
	if len(paths) == 0 {
		return nil // static
	}
	// The interpreter is named by its (often symlinked) PT_INTERP path.
	ef, err := elf.Open("/proc/self/exe")
	if err == nil {
		for _, p := range ef.Progs {
			if p.Type != elf.PT_INTERP {
				continue
			}
			b := make([]byte, p.Filesz)
			_, err = p.ReadAt(b, 0)
			if err == nil {
				paths = append(paths, strings.TrimRight(string(b), "\x00"))
			}
		}
		ef.Close()
	}
	paths = append(paths, "/etc/ld.so.cache")
	seen := map[string]bool{}
	for _, p := range paths {
		if seen[p] || reserved(p) {
			continue
		}
		seen[p] = true
		st, err := os.Stat(p)
		if err != nil || !st.Mode().IsRegular() {
			continue
		}
		err = mountPoint(R+p, false)
		if err == nil {
			err = roBind(p, R+p, false)
		}
		if err != nil {
			return err
		}
	}
	return nil
}

// readHostFiles reads what the identity layer copies from the host
// (spec/env.md 8.3) while the host is still visible.
func (ts *tmplState) readHostFiles() {
	ts.hosts, _ = os.ReadFile("/etc/hosts")
	ts.resol, _ = os.ReadFile("/etc/resolv.conf")
	if ts.home == "" {
		return
	}
	for _, f := range ts.homeFiles {
		p := filepath.Join(ts.home, f)
		var st syscall.Stat_t
		err := syscall.Stat(p, &st)
		if err != nil || st.Mode&syscall.S_IFMT != syscall.S_IFREG {
			continue
		}
		b, err := os.ReadFile(p)
		if err != nil {
			continue
		}
		ts.files = append(ts.files, homeFile{rel: f, data: b, mode: st.Mode & 0o7777})
	}
}

// roBind binds src read-only on the existing target (recursively when rec).
func roBind(src, target string, rec bool) error {
	flags := uintptr(syscall.MS_BIND)
	at := uintptr(0)
	if rec {
		flags |= syscall.MS_REC
		at = atRecursive
	}
	err := syscall.Mount(src, target, "", flags, "")
	if err != nil {
		return mountErr("bind "+src, err)
	}
	err = mountSetattr(target, at, mountAttrRdonly, 0)
	if err != nil {
		return fmt.Errorf("make %s read-only: %w", target, setattrErr(err))
	}
	return nil
}

// bindFile binds the file src on target, created empty as a mount point.
func bindFile(src, target string) error {
	err := mountPoint(target, false)
	if err != nil {
		return err
	}
	err = syscall.Mount(src, target, "", syscall.MS_BIND, "")
	if err != nil {
		return mountErr("bind "+src, err)
	}
	return nil
}

// mountPoint creates p (a directory, or an empty file) and its missing
// parents (0755), keeping what exists.
func mountPoint(p string, dir bool) error {
	parent := p
	if !dir {
		parent = filepath.Dir(p)
	}
	err := os.MkdirAll(parent, 0o755)
	if err == nil && !dir {
		var fd int
		fd, err = syscall.Open(p, syscall.O_CREAT|syscall.O_WRONLY|syscall.O_CLOEXEC|syscall.O_NOFOLLOW, 0o644)
		if err == nil {
			syscall.Close(fd)
		}
	}
	if err != nil {
		return fmt.Errorf("mount point %s: %w", p, err)
	}
	return nil
}

// openTree clones the mount at path (non-recursive) as a detached mount.
func openTree(path string) bindRes {
	p, err := syscall.BytePtrFromString(path)
	if err != nil {
		return bindRes{fd: -1, err: err}
	}
	fd, _, errno := syscall.Syscall(sysOpenTree, uintptr(fdcwd), uintptr(unsafe.Pointer(p)), openTreeClone|openTreeCloexec)
	if errno != 0 {
		return bindRes{fd: -1, err: mountErr("bind "+path, errno)}
	}
	return bindRes{fd: int(fd)}
}

// bindProject binds a project directory at its real path in R (spec/env.md
// 8.1 step 3, on demand).
func (ts *tmplState) bindProject(project string) error {
	if ts.bound[project] {
		return nil
	}
	reply := make(chan bindRes, 1)
	ts.binds <- bindReq{path: project, reply: reply}
	r := <-reply
	if r.err != nil {
		return r.err
	}
	defer syscall.Close(r.fd)
	err := os.MkdirAll(project, 0o755)
	if err != nil {
		return fmt.Errorf("mount point %s: %w", project, err)
	}
	empty := []byte{0}
	t, err := syscall.BytePtrFromString(project)
	if err != nil {
		return err
	}
	_, _, errno := syscall.Syscall6(sysMoveMount, uintptr(r.fd), uintptr(unsafe.Pointer(&empty[0])), uintptr(fdcwd), uintptr(unsafe.Pointer(t)), moveMountFEmptyPath, 0)
	if errno != 0 {
		return mountErr("bind "+project, errno)
	}
	ts.bound[project] = true
	return nil
}

// identity makes the identity layer of an env (spec/env.md 8.3) and
// returns its directory.
func (ts *tmplState) identity(envID, tree string) (string, error) {
	if envID == "" || strings.ContainsAny(envID, "/.") {
		return "", fmt.Errorf("bad env id %q", envID)
	}
	dir := identityDirs + "/" + envID
	if ts.ids[envID] {
		return dir, nil
	}
	os.RemoveAll(dir)
	err := ts.writeIdentity(dir, tree)
	if err != nil {
		os.RemoveAll(dir)
		return "", fmt.Errorf("identity layer: %w", err)
	}
	ts.ids[envID] = true
	return dir, nil
}

func (ts *tmplState) writeIdentity(dir, tree string) error {
	err := os.Mkdir(dir, 0o755)
	if err != nil {
		return err
	}
	put := func(rel string, data []byte, mode uint32) error {
		err := ts.mkdirs(dir, tree, filepath.Dir(rel))
		if err != nil {
			return err
		}
		p := dir + "/" + rel
		err = os.WriteFile(p, data, 0o600)
		if err == nil {
			err = syscall.Chmod(p, mode)
		}
		return err
	}
	if ts.hosts != nil {
		err = put("etc/hosts", ts.hosts, 0o644)
		if err != nil {
			return err
		}
	}
	if ts.resol != nil {
		err = put("etc/resolv.conf", ts.resol, 0o644)
		if err != nil {
			return err
		}
	}
	if ts.self {
		passwd, _ := os.ReadFile(tree + "/etc/passwd")
		line := ts.name + ":x:" + strconv.Itoa(ts.uid) + ":" + strconv.Itoa(ts.gid) + ":" + ts.name + ":" + ts.insideHome + ":/bin/bash\n"
		err = put("etc/passwd", addEntry(passwd, ts.name, ts.uid, line), modeOf(tree+"/etc/passwd", 0o644))
		if err != nil {
			return err
		}
		group, _ := os.ReadFile(tree + "/etc/group")
		gline := ts.group + ":x:" + strconv.Itoa(ts.gid) + ":\n"
		err = put("etc/group", addEntry(group, ts.group, ts.gid, gline), modeOf(tree+"/etc/group", 0o644))
		if err != nil {
			return err
		}
	}
	if len(ts.files) > 0 {
		home := strings.TrimPrefix(ts.insideHome, "/")
		err = ts.mkdirs(dir, tree, home)
		if err != nil {
			return err
		}
		for _, f := range ts.files {
			err = put(filepath.Join(home, f.rel), f.data, f.mode)
			if err != nil {
				return err
			}
		}
	}
	return nil
}

// mkdirs creates rel's missing directories in the identity layer dir with
// the modes the tree gives them (overlayfs takes a directory's attributes
// from its topmost layer); new ones are 0755, $HOME 0700, below $HOME 0700.
func (ts *tmplState) mkdirs(dir, tree, rel string) error {
	if rel == "." || rel == "" {
		return nil
	}
	home := strings.TrimPrefix(ts.insideHome, "/")
	cur := ""
	for _, c := range strings.Split(rel, "/") {
		cur = filepath.Join(cur, c)
		p := dir + "/" + cur
		_, err := os.Lstat(p)
		if err == nil {
			continue
		}
		def := uint32(0o755)
		if under(cur, home) {
			def = 0o700
		}
		mode := modeOf(tree+"/"+cur, def)
		err = os.Mkdir(p, 0o700)
		if err == nil {
			err = syscall.Chmod(p, mode)
		}
		if err != nil {
			return err
		}
	}
	return nil
}

func modeOf(p string, def uint32) uint32 {
	var st syscall.Stat_t
	err := syscall.Stat(p, &st)
	if err != nil {
		return def
	}
	return st.Mode & 0o7777
}

// addEntry appends line to a passwd/group file unless an entry with that
// name or id exists.
func addEntry(file []byte, name string, id int, line string) []byte {
	want := strconv.Itoa(id)
	for l := range strings.Lines(string(file)) {
		f := strings.Split(strings.TrimRight(l, "\n"), ":")
		if f[0] == name || (len(f) >= 3 && f[2] == want) {
			return file
		}
	}
	out := append([]byte(nil), file...)
	if len(out) > 0 && out[len(out)-1] != '\n' {
		out = append(out, '\n')
	}
	return append(out, line...)
}

// spawn starts a sandbox init (spec/env.md 8.2): the open executable as
// `sting __sandbox-init` with new mount and pid namespaces (and network
// for no-network sandboxes), in its cgroup leaf.
func (ts *tmplState) spawn(m message) {
	fail := func(err error) {
		closeFDs(m.fds)
		ts.send(enc{tSpawnFail}.str(err.Error()))
	}
	d := dec{b: m.data[1:]}
	project, tree, envID := d.str(), d.str(), d.str()
	noNet, size, leaf := d.num() == 1, d.num(), d.num() == 1
	if d.err != nil || (leaf && len(m.fds) != 1) || (!leaf && len(m.fds) != 0) {
		fail(errProtocol)
		return
	}
	leafFD := -1
	if leaf {
		leafFD = m.fds[0]
	}
	sizeArg := strconv.FormatUint(size, 10)
	argv := []string{"sting-sandbox", initArg, "host", sizeArg, project, ts.home}
	if ts.env {
		err := ts.bindProject(project)
		if err != nil {
			fail(err)
			return
		}
		id, err := ts.identity(envID, tree)
		if err != nil {
			fail(err)
			return
		}
		argv = append([]string{"sting-sandbox", initArg, "env", sizeArg, project, tree, id, ts.insideHome}, ts.hostPaths...)
	}
	fds, err := syscall.Socketpair(syscall.AF_UNIX, syscall.SOCK_SEQPACKET|syscall.SOCK_CLOEXEC, 0)
	if err != nil {
		fail(fmt.Errorf("socketpair: %w", err))
		return
	}
	null, err := syscall.Open(ts.null, syscall.O_RDWR|syscall.O_CLOEXEC, 0)
	if err != nil {
		closeFDs(fds[:])
		fail(fmt.Errorf("open %s: %w", ts.null, err))
		return
	}
	flags := uintptr(syscall.CLONE_NEWNS | syscall.CLONE_NEWPID)
	if noNet {
		flags |= syscall.CLONE_NEWNET
	}
	pidfd := -1
	attr := &syscall.ProcAttr{
		Dir:   "/",
		Env:   []string{"GOMAXPROCS=1"},
		Files: []uintptr{uintptr(null), uintptr(null), uintptr(null), uintptr(fds[1])},
		Sys: &syscall.SysProcAttr{
			Cloneflags:  flags,
			Pdeathsig:   syscall.SIGKILL,
			PidFD:       &pidfd,
			UseCgroupFD: leafFD >= 0,
			CgroupFD:    leafFD,
		},
	}
	pid, err := syscall.ForkExec(ts.exe, argv, attr)
	syscall.Close(null)
	syscall.Close(fds[1])
	closeFDs(m.fds)
	if err != nil {
		syscall.Close(fds[0])
		ts.send(enc{tSpawnFail}.str("start the sandbox init: " + err.Error()))
		return
	}
	ts.kids.Store(pid, true)
	ts.send(enc{tSpawned}.num(uint64(pid)), fds[0], pidfd)
	syscall.Close(fds[0])
	syscall.Close(pidfd)
}
