//go:build linux

package sandbox

import (
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"

	"github.com/lambda-run/Sting/cgroup"
)

// templateArg is argv[1] of the template process (spec/env.md 8.1).
const templateArg = "__env-template"

// TemplateConfig describes the session's template process: the root mode
// (sandbox.root), and for env mode the identity of the sandbox user, the
// host paths and the store tiers (spec/env.md sections 5, 8.1 and 8.3).
type TemplateConfig struct {
	Env       bool     // sandbox.root = "env"; false = "host" (spec/env.md 8.6)
	Self      bool     // env.user = "self" (the caller mapped to itself); false = "root"
	HostPaths []string // env.host_paths
	HomeFiles []string // env.home_files
	RAMTier   string   // root of the RAM tier ("" = none)
	DiskTier  string   // root of the disk tier
	RootDir   string   // env mode: directory the template root R is mounted on (created here, removed by Close)
	Budget    int64    // sandbox.ram_budget in bytes; 0 = no cgroup scope; sizes are capped at it
}

// Template is the session's template process: a user namespace and a
// minimal mount namespace from which every sandbox is cloned.
type Template struct {
	cfg  TemplateConfig
	cmd  *exec.Cmd
	c    *conn
	home string // inside $HOME
	user string // inside $USER

	wmu     sync.Mutex // one request at a time
	replies chan message
	dead    chan struct{} // the control connection ended

	mu     sync.Mutex
	exits  map[int]*Sandbox // live sandboxes by init pid (this pid namespace)
	early  map[int]int      // exit statuses that arrived before registration
	leafN  int
	closed bool

	cg       *cgroup.Tree // nil without cgroup limits
	cgReason string       // why cg is nil ("" when no scope was asked for)

	exited    chan struct{}
	waitErr   error
	closeOnce sync.Once
	closeErr  error
}

// Template control protocol (SOCK_SEQPACKET, fd 3 of the template, the
// framing of wire.go):
//
//	host -> template
//	  tSetup     env, self, uid, gid, name, group, home, insideHome, homeFiles, hostPaths, ramTier, diskTier, rootDir, runtimeDir
//	  tCgroup    use (1 = enter the scope's D/template)
//	  tSpawn     project, tree, envID, noNet, size, leaf  (fds: the leaf directory when leaf = 1)
//	template -> host
//	  tReady     cgroup failure reason ("" = none)
//	  tFail      message
//	  tSpawned   pid  (fds: host end of the init's control socket, pidfd)
//	  tSpawnFail message
//	  tExit      pid, status
const (
	tSetup     = 's'
	tCgroup    = 'c'
	tSpawn     = 'n'
	tReady     = 'r'
	tFail      = 'f'
	tSpawned   = 'p'
	tSpawnFail = 'e'
	tExit      = 'x'
)

// StartTemplate starts the template process (spec/env.md 8.1, 8.6) and
// asks the systemd user manager for the session's scope when cfg.Budget
// is set (8.5). CgroupReason tells why limits are unavailable.
func StartTemplate(cfg TemplateConfig) (*Template, error) {
	uid, gid := os.Getuid(), os.Getgid()
	name, group := hostNames(uid, gid)
	home := homeDir()
	t := &Template{
		cfg: cfg, replies: make(chan message, 1), dead: make(chan struct{}),
		exits: map[int]*Sandbox{}, early: map[int]int{}, exited: make(chan struct{}),
		home: home, user: name,
	}
	if cfg.Env {
		t.home, t.user = "/root", "root"
		if cfg.Self {
			t.home = os.Getenv("HOME")
			if t.home == "" || !filepath.IsAbs(t.home) {
				return nil, errors.New("sandbox: $HOME is not set")
			}
			t.home = filepath.Clean(t.home)
			t.user = name
		}
		for _, p := range cfg.HostPaths {
			if reserved(p) {
				return nil, errors.New("sandbox: " + p + ": reserved inside the sandbox")
			}
			_, err := os.Stat(p)
			if err != nil {
				return nil, errors.New("sandbox: env.host_paths: " + p + ": no such file or directory")
			}
		}
		err := os.MkdirAll(cfg.RootDir, 0o700)
		if err != nil {
			return nil, fmt.Errorf("sandbox: %w", err)
		}
	}
	fds, err := syscall.Socketpair(syscall.AF_UNIX, syscall.SOCK_SEQPACKET|syscall.SOCK_CLOEXEC, 0)
	if err != nil {
		return nil, fmt.Errorf("sandbox: socketpair: %w", err)
	}
	hostEnd := os.NewFile(uintptr(fds[0]), "template-control")
	tmplEnd := os.NewFile(uintptr(fds[1]), "template-control-child")

	cmd := exec.Command("/proc/self/exe", templateArg)
	cmd.Args[0] = "sting-template"
	cmd.Dir = "/"
	cmd.Env = []string{"GOMAXPROCS=2"}
	cmd.ExtraFiles = []*os.File{tmplEnd}
	inside := uid
	insideG := gid
	if cfg.Env && !cfg.Self {
		inside, insideG = 0, 0
	}
	cmd.SysProcAttr = &syscall.SysProcAttr{
		Cloneflags:                 syscall.CLONE_NEWUSER | syscall.CLONE_NEWNS,
		UidMappings:                []syscall.SysProcIDMap{{ContainerID: inside, HostID: uid, Size: 1}},
		GidMappings:                []syscall.SysProcIDMap{{ContainerID: insideG, HostID: gid, Size: 1}},
		GidMappingsEnableSetgroups: false,
		Pdeathsig:                  syscall.SIGKILL,
	}
	if inside != 0 {
		// A non-zero uid loses the namespace's capabilities at exec: keep
		// what the mounts need as ambient capabilities, CAP_SYS_ADMIN
		// (0x15) and CAP_DAC_OVERRIDE (0x1; overlayfs creates its
		// work/work directory with mode 0), plus CAP_SETPCAP (0x8) with
		// which sandbox inits empty their bounding set before dropping
		// everything.
		cmd.SysProcAttr.AmbientCaps = []uintptr{0x15, 0x1, 0x8}
	}
	t.cmd = cmd
	err = cmd.Start()
	tmplEnd.Close()
	if err != nil {
		hostEnd.Close()
		t.removeRoot()
		return nil, cloneErr(err)
	}
	go func() {
		t.waitErr = cmd.Wait()
		close(t.exited)
	}()
	t.c, err = newConn(hostEnd)
	if err != nil {
		cmd.Process.Kill()
		<-t.exited
		t.removeRoot()
		return nil, fmt.Errorf("sandbox: %w", err)
	}
	runtimeD := ""
	if !cfg.Env {
		runtimeD = runtimeDir()
	}
	setup := enc{tSetup}.num(b2u(cfg.Env)).num(b2u(cfg.Self)).num(uint64(uid)).num(uint64(gid)).
		str(name).str(group).str(home).str(t.home).strs(cfg.HomeFiles).strs(cfg.HostPaths).
		str(cfg.RAMTier).str(cfg.DiskTier).str(cfg.RootDir).str(runtimeD)
	err = t.c.send(setup)
	if err == nil {
		// The scope must hold the template before it clones anything; the
		// template mounts meanwhile and enters the scope before it pivots.
		use := false
		if cfg.Budget > 0 {
			use = t.startScope(cmd.Process.Pid)
		}
		err = t.c.send(enc{tCgroup}.num(b2u(use)))
	}
	var m message
	if err == nil {
		m, err = t.c.recv()
	}
	switch {
	case err != nil:
		err = fmt.Errorf("sandbox: template exited during setup: %v", err)
	case len(m.data) > 0 && m.data[0] == tFail:
		d := dec{b: m.data[1:]}
		err = errors.New("sandbox: " + d.str())
	case len(m.data) == 0 || m.data[0] != tReady:
		err = errProtocol
	}
	closeFDs(m.fds)
	if err != nil {
		t.c.close()
		cmd.Process.Kill()
		<-t.exited
		if t.cg != nil {
			t.cg.Close()
		}
		t.removeRoot()
		return nil, err
	}
	d := dec{b: m.data[1:]}
	reason := d.str()
	if reason != "" && t.cg != nil {
		t.cg.Close()
		t.cg = nil
		t.cgReason = reason
	}
	go t.read()
	return t, nil
}

// startScope asks systemd for the session scope and opens its cgroup
// directory D (before the template moves into D/template).
func (t *Template) startScope(pid int) bool {
	err := cgroup.StartScope(pid, uint64(t.cfg.Budget))
	if err == nil {
		t.cg, err = cgroup.Open(pid)
	}
	if err != nil {
		t.cg = nil
		t.cgReason = err.Error()
		return false
	}
	return true
}

func b2u(b bool) uint64 {
	if b {
		return 1
	}
	return 0
}

// CgroupReason is why per-sandbox memory limits are unavailable ("" when
// they are in place or were not asked for).
func (t *Template) CgroupReason() string { return t.cgReason }

// Cgroup is the session scope's cgroup (nil without limits).
func (t *Template) Cgroup() *cgroup.Tree { return t.cg }

// Env reports whether the template serves env-mode sandboxes.
func (t *Template) Env() bool { return t.cfg.Env }

// Home and User are $HOME and $USER inside sandboxes (spec/env.md 8.2).
func (t *Template) Home() string { return t.home }
func (t *Template) User() string { return t.user }

// Pid is the template process's pid.
func (t *Template) Pid() int { return t.cmd.Process.Pid }

// Live counts the sandboxes cloned from the template that still run.
func (t *Template) Live() int {
	t.mu.Lock()
	defer t.mu.Unlock()
	return len(t.exits)
}

// read dispatches the template's messages until the connection ends.
func (t *Template) read() {
	for {
		m, err := t.c.recv()
		if err != nil {
			break
		}
		if len(m.data) == 0 {
			closeFDs(m.fds)
			continue
		}
		if m.data[0] != tExit {
			t.replies <- m
			continue
		}
		d := dec{b: m.data[1:]}
		pid := int(d.num())
		status := int(d.num())
		t.mu.Lock()
		s := t.exits[pid]
		if s == nil {
			t.early[pid] = status
		}
		delete(t.exits, pid)
		t.mu.Unlock()
		if s != nil {
			s.initExited(status)
		}
	}
	t.mu.Lock()
	live := t.exits
	t.exits = map[int]*Sandbox{}
	t.mu.Unlock()
	for _, s := range live {
		s.initExited(-1)
	}
	close(t.dead)
}

// reserved reports whether p lies where the sandbox root keeps its own
// mounts (spec/env.md 8.1).
func reserved(p string) bool {
	return under(p, "/.sting") || under(p, "/proc") || under(p, "/dev")
}

// insideTree maps a tree directory of a store tier to its path inside the
// template (/.sting/ram/... or /.sting/disk/...).
func (t *Template) insideTree(tree string) (string, error) {
	for _, tier := range []struct{ root, at string }{{t.cfg.RAMTier, "/.sting/ram"}, {t.cfg.DiskTier, "/.sting/disk"}} {
		if tier.root == "" {
			continue
		}
		rel, err := filepath.Rel(tier.root, tree)
		if err == nil && filepath.IsLocal(rel) {
			return tier.at + "/" + rel, nil
		}
	}
	return "", fmt.Errorf("sandbox: tree %s is not in a store tier", tree)
}

// spawn asks the template for a new sandbox init. It returns the host end
// of the init's control socket and the init's pidfd and pid.
func (t *Template) spawn(req []byte, fds ...int) (*os.File, int, int, error) {
	t.wmu.Lock()
	defer t.wmu.Unlock()
	start := time.Now()
	defer func() { spawnTimer(time.Since(start)) }()
	err := t.c.send(req, fds...)
	if err != nil {
		return nil, -1, 0, ErrClosed
	}
	var m message
	select {
	case m = <-t.replies:
	case <-t.dead:
		return nil, -1, 0, ErrClosed
	}
	d := dec{b: m.data[1:]}
	switch {
	case m.data[0] == tSpawnFail:
		closeFDs(m.fds)
		return nil, -1, 0, errors.New("sandbox: " + d.str())
	case m.data[0] != tSpawned || len(m.fds) != 2:
		closeFDs(m.fds)
		return nil, -1, 0, errProtocol
	}
	pid := int(d.num())
	return os.NewFile(uintptr(m.fds[0]), "sandbox-control"), m.fds[1], pid, nil
}

// spawnTimer receives the duration of each spawn request (a benchmark
// hook).
var spawnTimer = func(time.Duration) {}

// register links an init pid to its sandbox for exit reports; an exit that
// already arrived is delivered at once.
func (t *Template) register(pid int, s *Sandbox) {
	t.mu.Lock()
	status, gone := t.early[pid]
	if gone {
		delete(t.early, pid)
	} else {
		t.exits[pid] = s
	}
	t.mu.Unlock()
	if gone {
		s.initExited(status)
	}
}

func (t *Template) nextLeaf() int {
	t.mu.Lock()
	defer t.mu.Unlock()
	t.leafN++
	return t.leafN
}

// Close ends the template: it kills every sandbox still cloned from it
// and exits; the template root disappears with its mount namespace.
func (t *Template) Close() error {
	t.closeOnce.Do(func() {
		t.c.close()
		<-t.exited
		<-t.dead
		if t.cg != nil {
			t.cg.Close()
		}
		t.removeRoot()
		var ee *exec.ExitError
		if t.waitErr != nil && !errors.As(t.waitErr, &ee) {
			t.closeErr = fmt.Errorf("sandbox: template: %w", t.waitErr)
		}
	})
	return t.closeErr
}

func (t *Template) removeRoot() {
	if t.cfg.Env && t.cfg.RootDir != "" {
		os.Remove(t.cfg.RootDir)
	}
}

// hostNames returns the caller's user and group names from the host's
// passwd and group files, else $USER, else "user" (spec/env.md 8.3).
func hostNames(uid, gid int) (string, string) {
	name := dbName("/etc/passwd", uid)
	group := dbName("/etc/group", gid)
	fallback := os.Getenv("USER")
	if fallback == "" {
		fallback = "user"
	}
	if name == "" {
		name = fallback
	}
	if group == "" {
		group = fallback
	}
	return name, group
}

// dbName finds the name with id in a passwd(5)/group(5) file.
func dbName(file string, id int) string {
	b, err := os.ReadFile(file)
	if err != nil {
		return ""
	}
	want := strconv.Itoa(id)
	for line := range strings.Lines(string(b)) {
		f := strings.Split(strings.TrimRight(line, "\n"), ":")
		if len(f) >= 3 && f[2] == want && f[0] != "" {
			return f[0]
		}
	}
	return ""
}
