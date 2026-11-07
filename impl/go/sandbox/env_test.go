//go:build linux

package sandbox

import (
	"bytes"
	"errors"
	"io/fs"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"testing"

	"github.com/lambda-run/Sting/proc"
)

// STING_TEST_SANDBOX_ROOT=env runs the package's sandbox tests (newSandbox)
// on an env template over a test tree instead of host mode.
var envMode = os.Getenv("STING_TEST_SANDBOX_ROOT") == "env"

func TestMain(m *testing.M) {
	code := m.Run()
	if sharedEnv.t != nil {
		sharedEnv.t.Close()
	}
	if sharedEnv.base != "" {
		removeAll(sharedEnv.base)
	}
	os.Exit(code)
}

// removeAll removes a test store, whose overlay work directories have
// mode 0.
func removeAll(dir string) {
	filepath.WalkDir(dir, func(p string, d fs.DirEntry, err error) error {
		if err == nil && d.IsDir() {
			os.Chmod(p, 0o755)
		}
		return nil
	})
	os.RemoveAll(dir)
}

// hostOnly skips tests of host-mode behaviour in env mode.
func hostOnly(t testing.TB) {
	t.Helper()
	if envMode {
		t.Skip("host mode only")
	}
}

// testStore is a store-shaped directory with one tree: a static busybox
// with every applet, bash with its libraries, and a minimal /etc.
type testStore struct {
	base, ram, disk, tree, id string
}

const testEnvID = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"

func newTestStore() (*testStore, error) {
	base, err := os.MkdirTemp("", "sting-envtest-")
	if err != nil {
		return nil, err
	}
	s := &testStore{base: base, ram: base + "/ram", disk: base + "/disk", id: testEnvID}
	s.tree = s.ram + "/trees/" + s.id
	err = s.build()
	if err != nil {
		removeAll(base)
		return nil, err
	}
	return s, nil
}

func (s *testStore) build() error {
	for _, d := range []string{s.disk, s.ram + "/tmp", s.tree + "/etc"} {
		err := os.MkdirAll(d, 0o755)
		if err != nil {
			return err
		}
	}
	bb, err := exec.LookPath("busybox")
	if err != nil {
		return err
	}
	out, err := exec.Command("ldd", bb).CombinedOutput()
	if err == nil || !bytes.Contains(out, []byte("not a dynamic executable")) {
		return errors.New("busybox is not static")
	}
	err = buildTestCopyProg(s.tree, bb, "/bin/busybox")
	if err != nil {
		return err
	}
	list, err := exec.Command(bb, "--list-full").Output()
	if err != nil {
		return err
	}
	for line := range strings.Lines(string(list)) {
		p := strings.TrimSpace(line)
		if p == "" || p == "bin/busybox" {
			continue
		}
		err = os.MkdirAll(filepath.Dir(filepath.Join(s.tree, p)), 0o755)
		if err == nil {
			err = os.Symlink("/bin/busybox", filepath.Join(s.tree, p))
		}
		if err != nil && !errors.Is(err, fs.ErrExist) {
			return err
		}
	}
	bash, err := exec.LookPath("bash")
	if err != nil {
		return err
	}
	err = buildTestCopyProg(s.tree, bash, "/bin/bash")
	if err != nil {
		return err
	}
	files := map[string]string{
		"etc/passwd":     "root:x:0:0:root:/root:/bin/sh\nnobody:x:65534:65534:nobody:/:/sbin/nologin\n",
		"etc/group":      "root:x:0:\nnogroup:x:65534:\n",
		"etc/env-marker": "from the env tree\n",
	}
	for p, c := range files {
		err = os.WriteFile(filepath.Join(s.tree, p), []byte(c), 0o644)
		if err != nil {
			return err
		}
	}
	for p, m := range map[string]os.FileMode{"root": 0o700, "tmp": 0o1777, "var/tmp": 0o1777, "home": 0o755} {
		err = os.MkdirAll(filepath.Join(s.tree, p), 0o755)
		if err == nil {
			err = os.Chmod(filepath.Join(s.tree, p), m)
		}
		if err != nil {
			return err
		}
	}
	return nil
}

// config returns a template configuration over the store.
func (s *testStore) config() TemplateConfig {
	return TemplateConfig{
		Env: true, RAMTier: s.ram, DiskTier: s.disk,
		RootDir: s.ram + "/tmp/" + strconv.Itoa(os.Getpid()) + "-" + strconv.FormatInt(int64(len(s.base)), 10) + "-template",
	}
}

var sharedEnv struct {
	once sync.Once
	base string
	st   *testStore
	t    *Template
	err  error
}

// envTemplate is the test binary's shared env template.
func envTemplate(t testing.TB) (*Template, *testStore) {
	t.Helper()
	requireSandbox(t)
	sharedEnv.once.Do(func() {
		st, err := newTestStore()
		if err != nil {
			sharedEnv.err = err
			return
		}
		sharedEnv.st, sharedEnv.base = st, st.base
		sharedEnv.t, sharedEnv.err = StartTemplate(st.config())
	})
	if sharedEnv.err != nil {
		t.Skipf("no env test template: %v", sharedEnv.err)
	}
	return sharedEnv.t, sharedEnv.st
}

// newEnvSandbox clones an env sandbox over lower from the shared template.
func newEnvSandbox(t testing.TB, lower string, opts Options) *Sandbox {
	t.Helper()
	tm, st := envTemplate(t)
	opts.Tree, opts.EnvID = st.tree, st.id
	s, err := tm.New(lower, opts)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { s.Close() })
	return s
}

// runEnv runs script with sh in an env sandbox with its 8.2 environment.
func runEnv(t testing.TB, s *Sandbox, script string) (string, int) {
	t.Helper()
	r, w, err := os.Pipe()
	if err != nil {
		t.Fatal(err)
	}
	defer r.Close()
	p, err := s.Spawn(proc.Spec{Argv: []string{"sh", "-c", script}, Env: s.Environ("dumb"), Dir: s.Lower(), Files: []*os.File{nil, w, w}})
	w.Close()
	if err != nil {
		t.Fatal(err)
	}
	var buf bytes.Buffer
	buf.ReadFrom(r)
	st, err := p.Wait()
	if err != nil {
		t.Fatal(err)
	}
	return buf.String(), st
}

// The inside view of an env sandbox (spec/env.md 8.2): the root from the
// env, the project at its real path, a private /proc and /dev, the
// scratch directories, $HOME, the host paths read-only, and nothing else
// of the host.
func TestEnvInsideView(t *testing.T) {
	requireSandbox(t)
	st, err := newTestStore()
	if err != nil {
		t.Skipf("no test tree: %v", err)
	}
	t.Cleanup(func() { removeAll(st.base) })
	hostData := t.TempDir()
	os.WriteFile(filepath.Join(hostData, "data.txt"), []byte("host data\n"), 0o644)
	home := t.TempDir()
	t.Setenv("HOME", home)
	os.WriteFile(filepath.Join(home, ".gitconfig"), []byte("[user]\n\tname = t\n"), 0o640)
	cfg := st.config()
	cfg.HostPaths = []string{hostData}
	cfg.HomeFiles = []string{".gitconfig", ".missing"}
	tm, err := StartTemplate(cfg)
	if err != nil {
		t.Fatal(err)
	}
	defer tm.Close()
	lower := t.TempDir()
	os.WriteFile(filepath.Join(lower, "proj.txt"), []byte("project\n"), 0o644)
	s, err := tm.New(lower, Options{SizeBytes: 8 << 20, Tree: st.tree, EnvID: st.id})
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	rt := os.Getenv("XDG_RUNTIME_DIR")
	if rt == "" {
		rt = "/run/user/" + strconv.Itoa(os.Getuid())
	}
	hostsWant, _ := os.ReadFile("/etc/hosts")
	script := strings.Join([]string{
		"cat /etc/env-marker",
		"echo pwd=$(pwd)",
		"cat proj.txt",
		"echo id=$(id -u):$(id -g)",
		"echo pid1=$(cat /proc/1/cmdline | tr '\\0' ' ')",
		"test -e /proc/" + strconv.Itoa(os.Getpid()) + " && echo HOST-PROC-VISIBLE",
		"test -c /dev/null && echo > /dev/null && echo devnull",
		"for n in zero full random urandom tty; do test -c /dev/$n || echo MISSING $n; done",
		"echo ptmx=$(readlink /dev/ptmx) fd=$(readlink /dev/fd) stdin=$(readlink /dev/stdin)",
		"grep -q ' /dev/pts devpts ' /proc/mounts && echo devpts",
		"for d in /tmp /var/tmp /dev/shm; do echo $d=$(stat -c %a $d); echo x > $d/f && echo wrote $d; done",
		"echo home=$HOME:$(stat -c %a $HOME):$USER:$LOGNAME:$SHELL:$LANG:$TERM",
		"echo x > $HOME/f && echo wrote-home",
		"cat $HOME/.gitconfig; echo gitconfig=$(stat -c %a $HOME/.gitconfig)",
		"test -e $HOME/.missing && echo MISSING-COPIED",
		"cat " + hostData + "/data.txt",
		"echo x > " + hostData + "/w 2>/dev/null && echo HOSTPATH-WRITABLE",
		"test -e " + home + " && echo HOST-HOME-VISIBLE",
		"test -e " + rt + " && echo RUNTIME-VISIBLE",
		"test -e /.sting && echo STING-VISIBLE",
		"test -e /sys/fs/cgroup/cgroup.procs && echo SYS-VISIBLE",
		"echo env=$(env | cut -d= -f1 | sort | tr '\\n' ' ')",
		"grep -E '^Cap(Inh|Prm|Eff|Amb|Bnd):' /proc/self/status | tr '\\t\\n' '  '; echo",
		"grep NoNewPrivs /proc/self/status | tr '\\t' ' '",
		"cmp -s /etc/hosts /dev/stdin <<'EOF' && echo hosts-copied\n" + string(hostsWant) + "EOF",
		"echo new > new.txt",
	}, "\n")
	out, status := runEnv(t, s, script)
	t.Logf("inside:\n%s", out)
	want := []string{
		"from the env tree\n", "pwd=" + lower + "\n", "project\n", "id=0:0\n", "pid1=sting-sandbox " + initArg,
		"devnull\n", "ptmx=pts/ptmx fd=/proc/self/fd stdin=/proc/self/fd/0\n", "devpts\n",
		"/tmp=1777\nwrote /tmp\n", "/var/tmp=1777\nwrote /var/tmp\n", "/dev/shm=1777\nwrote /dev/shm\n",
		"home=/root:700:root:root:/bin/bash:C.UTF-8:dumb\n", "wrote-home\n", "name = t\n", "gitconfig=640\n",
		"host data\n", "env=HOME LANG LOGNAME PATH PWD SHELL SHLVL TERM USER\n",
		"CapInh: 0000000000000000 CapPrm: 0000000000000000 CapEff: 0000000000000000 CapBnd: 0000000000000000 CapAmb: 0000000000000000",
		"NoNewPrivs: 1\n",
	}
	if status != 0 {
		t.Fatalf("status %d", status)
	}
	for _, w := range want {
		if !strings.Contains(out, w) {
			t.Errorf("missing %q", w)
		}
	}
	if len(hostsWant) > 0 && !strings.Contains(out, "hosts-copied") {
		t.Error("/etc/hosts is not the host's")
	}
	for _, bad := range []string{"MISSING", "HOST-PROC-VISIBLE", "HOSTPATH-WRITABLE", "HOST-HOME-VISIBLE", "RUNTIME-VISIBLE", "STING-VISIBLE", "SYS-VISIBLE"} {
		if strings.Contains(out, bad) {
			t.Errorf("unexpected %s", bad)
		}
	}
	changes, err := s.Diff()
	if err != nil || len(changes) != 1 || changes[0].Path != "new.txt" {
		t.Fatalf("diff: %+v %v", changes, err)
	}
	_, err = os.Stat(filepath.Join(lower, "new.txt"))
	if !errors.Is(err, fs.ErrNotExist) {
		t.Fatal("write reached the project on disk")
	}
	_, err = os.Stat(filepath.Join(hostData, "w"))
	if !errors.Is(err, fs.ErrNotExist) {
		t.Fatal("write reached the host path")
	}
	n, err := s.Apply(nil, "")
	b, _ := os.ReadFile(filepath.Join(lower, "new.txt"))
	if err != nil || n != 1 || string(b) != "new\n" {
		t.Fatalf("apply: %d %v %q", n, err, b)
	}
}

// env.user = "self": the caller is itself inside, with a passwd entry and
// $HOME at the caller's path.
func TestEnvUserSelf(t *testing.T) {
	requireSandbox(t)
	st, err := newTestStore()
	if err != nil {
		t.Skipf("no test tree: %v", err)
	}
	t.Cleanup(func() { removeAll(st.base) })
	home := t.TempDir()
	t.Setenv("HOME", home)
	cfg := st.config()
	cfg.Self = true
	tm, err := StartTemplate(cfg)
	if err != nil {
		t.Fatal(err)
	}
	defer tm.Close()
	s, err := tm.New(t.TempDir(), Options{SizeBytes: 4 << 20, Tree: st.tree, EnvID: st.id})
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	out, status := runEnv(t, s, "echo id=$(id -u):$(id -g) home=$HOME:$(stat -c %a $HOME) user=$USER; grep -c . /etc/passwd; tail -n 1 /etc/passwd; tail -n 1 /etc/group; echo x > $HOME/f && echo ok")
	t.Logf("%s", out)
	name, group := hostNames(os.Getuid(), os.Getgid())
	uid, gid := strconv.Itoa(os.Getuid()), strconv.Itoa(os.Getgid())
	want := "id=" + uid + ":" + gid + " home=" + home + ":700 user=" + name + "\n3\n" +
		name + ":x:" + uid + ":" + gid + ":" + name + ":" + home + ":/bin/bash\n" + group + ":x:" + gid + ":\nok\n"
	if status != 0 || out != want {
		t.Fatalf("got %q, want %q", out, want)
	}
}

// A no-network env sandbox has its own network namespace with only lo.
func TestEnvNoNet(t *testing.T) {
	for _, noNet := range []bool{false, true} {
		s := newEnvSandbox(t, t.TempDir(), Options{SizeBytes: 1 << 20, NoNet: noNet})
		out, _ := runEnv(t, s, "tail -n +3 /proc/net/dev | cut -d: -f1 | tr -d ' ' | tr '\\n' ' '")
		self := nsInode(os.Getpid(), "net")
		inside := nsInode(s.pid, "net")
		if noNet && (out != "lo " || inside == self) {
			t.Fatalf("NoNet: interfaces %q, netns %d (host %d)", out, inside, self)
		}
		if !noNet && inside != self {
			t.Fatal("without NoNet the sandbox should share the network namespace")
		}
	}
}

// Errors of spec/env.md 8.1 and 8.2.
func TestEnvErrors(t *testing.T) {
	tm, st := envTemplate(t)
	_, err := tm.New("/proc/self", Options{Tree: st.tree, EnvID: st.id})
	if err == nil || !strings.Contains(err.Error(), "reserved inside the sandbox") {
		t.Fatalf("project under /proc: %v", err)
	}
	cfg := st.config()
	cfg.RootDir += "2"
	cfg.HostPaths = []string{"/nonexistent-sting"}
	_, err = StartTemplate(cfg)
	if err == nil || err.Error() != "sandbox: env.host_paths: /nonexistent-sting: no such file or directory" {
		t.Fatalf("missing host path: %v", err)
	}
	cfg.HostPaths = []string{"/dev/null"}
	_, err = StartTemplate(cfg)
	if err == nil || err.Error() != "sandbox: /dev/null: reserved inside the sandbox" {
		t.Fatalf("reserved host path: %v", err)
	}
}

// /commit's walk of the root's upper layer (spec/env.md 9).
func TestEnvRootChanges(t *testing.T) {
	lower := t.TempDir()
	s := newEnvSandbox(t, lower, Options{SizeBytes: 8 << 20})
	out, status := runEnv(t, s, strings.Join([]string{
		"umask 022",
		"mkdir -p /opt/tool/bin && echo hi > /opt/tool/bin/run && chmod 750 /opt/tool/bin/run",
		"ln -s /opt/tool/bin/run /usr/bin/run",
		"rm /etc/env-marker",
		"rm -rf /home && mkdir /home && echo h > /home/x",
		"echo t > /tmp/scratch; echo v > /var/tmp/v; echo h > /etc/hosts",
		"echo p > " + lower + "/p.txt",
		"echo r > /root/.ash_history",
	}, "\n"))
	if status != 0 {
		t.Fatalf("%d %s", status, out)
	}
	var got []string
	err := s.RootChanges(func(e RootEntry, open func() (*os.File, error)) error {
		line := string(e.Type) + " " + strconv.FormatUint(uint64(e.Mode), 8) + " " + e.Path
		if e.Type == 'l' {
			line += " " + e.Target
		}
		if e.Type == 'f' {
			f, err := open()
			if err != nil {
				return err
			}
			var b bytes.Buffer
			b.ReadFrom(f)
			f.Close()
			line += " " + strings.TrimSpace(b.String())
		}
		got = append(got, line)
		return nil
	})
	if err != nil {
		t.Fatal(err)
	}
	want := []string{
		"d 755 etc", "w 0 etc/env-marker", "o 755 home", "f 644 home/x h",
		"d 755 opt", "d 755 opt/tool", "d 755 opt/tool/bin", "f 750 opt/tool/bin/run hi",
		"d 700 root", "f 644 root/.ash_history r",
		"d 755 usr", "d 755 usr/bin", "l 777 usr/bin/run /opt/tool/bin/run",
	}
	if strings.Join(got, "\n") != strings.Join(want, "\n") {
		t.Fatalf("got\n%s\nwant\n%s", strings.Join(got, "\n"), strings.Join(want, "\n"))
	}
}

// A directory of the upper layer swapped for a symbolic link to the host
// while /commit reads it must not let host files into the commit.
func TestEnvRootChangesSymlinkSwap(t *testing.T) {
	lower := t.TempDir()
	host := t.TempDir()
	err := os.WriteFile(host+"/f", []byte("HOST SECRET\n"), 0o644)
	if err != nil {
		t.Fatal(err)
	}
	s := newEnvSandbox(t, lower, Options{SizeBytes: 8 << 20})
	out, status := runEnv(t, s, "mkdir /x && echo inside > /x/f")
	if status != 0 {
		t.Fatalf("%d %s", status, out)
	}
	upper := "/proc/self/fd/" + strconv.Itoa(s.rupper)
	err = s.RootChanges(func(e RootEntry, open func() (*os.File, error)) error {
		if e.Path != "x/f" {
			return nil
		}
		err := os.RemoveAll(upper + "/x")
		if err == nil {
			err = os.Symlink(host, upper+"/x")
		}
		if err != nil {
			t.Fatal(err)
		}
		f, err := open()
		if err != nil {
			return err
		}
		var b bytes.Buffer
		b.ReadFrom(f)
		f.Close()
		t.Fatalf("read %q through the swapped link", b.String())
		return nil
	})
	if err == nil {
		t.Fatal("RootChanges succeeded after the swap")
	}
}

// The template and every sandbox cloned from it are gone after Close.
func TestEnvTemplateClose(t *testing.T) {
	requireSandbox(t)
	st, err := newTestStore()
	if err != nil {
		t.Skipf("no test tree: %v", err)
	}
	t.Cleanup(func() { removeAll(st.base) })
	cfg := st.config()
	tm, err := StartTemplate(cfg)
	if err != nil {
		t.Fatal(err)
	}
	s, err := tm.New(t.TempDir(), Options{SizeBytes: 1 << 20, Tree: st.tree, EnvID: st.id})
	if err != nil {
		t.Fatal(err)
	}
	pid, tpid := s.pid, tm.Pid()
	if tm.Live() != 1 {
		t.Fatalf("live %d", tm.Live())
	}
	err = tm.Close()
	if err != nil {
		t.Fatal(err)
	}
	s.Close()
	for _, p := range []int{pid, tpid} {
		err = syscall.Kill(p, 0)
		if err == nil {
			t.Fatalf("process %d left", p)
		}
	}
	_, err = os.Stat(cfg.RootDir)
	if !errors.Is(err, fs.ErrNotExist) {
		t.Fatalf("template root dir left: %v", err)
	}
}
