//go:build linux

package sandbox

import (
	"bytes"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"
	"testing"
	"time"
)

var buildTestEnv = []string{"PATH=/usr/sbin:/usr/bin:/sbin:/bin", "APK_SCRIPT=post-install", "APK_PACKAGE=test"}

// buildTestFarm makes a root with sh, id, cat and sleep under bin/: the
// host's static busybox when there is one, else the host's programs with
// the shared libraries ldd lists.
func buildTestFarm(t *testing.T) string {
	t.Helper()
	farm := filepath.Join(t.TempDir(), "farm")
	for _, d := range []string{"bin", "etc"} {
		err := os.MkdirAll(filepath.Join(farm, d), 0o755)
		if err != nil {
			t.Fatal(err)
		}
	}
	tools := []string{"sh", "id", "cat", "sleep", "rm", "mkdir"}
	_, err := os.Stat("/bin/busybox")
	if err == nil {
		err = buildTestCopyProg(farm, "/bin/busybox", "/bin/busybox")
		if err == nil {
			for _, n := range tools {
				err = os.Symlink("busybox", filepath.Join(farm, "bin", n))
				if err != nil {
					t.Fatal(err)
				}
			}
			return farm
		}
		t.Logf("busybox: %v", err)
	}
	for _, n := range tools {
		src, err := exec.LookPath(n)
		if err != nil {
			t.Skipf("no %s on the host to build a test root: %v", n, err)
		}
		err = buildTestCopyProg(farm, src, "/bin/"+n)
		if err != nil {
			t.Skipf("cannot copy %s into a test root: %v", src, err)
		}
	}
	return farm
}

// buildTestCopyProg copies the program src to farm/dst and every library
// `ldd src` lists to the same path under farm.
func buildTestCopyProg(farm, src, dst string) error {
	err := buildTestCopy(src, filepath.Join(farm, dst))
	if err != nil {
		return err
	}
	out, err := exec.Command("ldd", src).CombinedOutput()
	if err != nil {
		if bytes.Contains(out, []byte("not a dynamic executable")) {
			return nil
		}
		return err
	}
	for line := range strings.Lines(string(out)) {
		for _, f := range strings.Fields(line) {
			if !strings.HasPrefix(f, "/") {
				continue
			}
			err = buildTestCopy(f, filepath.Join(farm, f))
			if err != nil {
				return err
			}
			break
		}
	}
	return nil
}

func buildTestCopy(src, dst string) error {
	err := os.MkdirAll(filepath.Dir(dst), 0o755)
	if err != nil {
		return err
	}
	b, err := os.ReadFile(src)
	if err != nil {
		return err
	}
	return os.WriteFile(dst, b, 0o755)
}

// newTestBuild starts a build sandbox over fresh upper and work
// directories; it returns the upper.
func newTestBuild(t *testing.T) (*Build, string) {
	t.Helper()
	requireSandbox(t)
	dir := t.TempDir()
	upper := filepath.Join(dir, "upper")
	work := filepath.Join(dir, "work")
	for _, d := range []string{upper, work} {
		err := os.Mkdir(d, 0o755)
		if err != nil {
			t.Fatal(err)
		}
	}
	// overlayfs leaves work/work with mode 0; let TempDir remove it.
	t.Cleanup(func() { os.Chmod(filepath.Join(work, "work"), 0o755) })
	b, err := NewBuild(upper, work)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() {
		err := b.Close()
		if err != nil {
			t.Error(err)
		}
	})
	return b, upper
}

func buildRun(t *testing.T, b *Build, script string, timeout time.Duration, argv ...string) (BuildResult, string, time.Duration) {
	t.Helper()
	var log bytes.Buffer
	start := time.Now()
	res, err := b.Run([]byte(script), append([]string{"lib/apk/exec/test-1.post-install"}, argv...), buildTestEnv, &log, timeout)
	took := time.Since(start)
	if err != nil {
		t.Fatal(err)
	}
	return res, log.String(), took
}

func TestBuildScript(t *testing.T) {
	farm := buildTestFarm(t)
	err := os.MkdirAll(filepath.Join(farm, "etc/dir"), 0o755)
	if err == nil {
		err = os.WriteFile(filepath.Join(farm, "etc/dir/f"), nil, 0o644)
	}
	if err == nil {
		err = os.WriteFile(filepath.Join(farm, "etc/del"), nil, 0o644)
	}
	if err != nil {
		t.Fatal(err)
	}
	b, upper := newTestBuild(t)
	err = b.SetLowers([]string{farm})
	if err != nil {
		t.Fatal(err)
	}
	script := `#!/bin/sh
echo out "$1"
echo err >&2
[ "$1" = arg1 ] || exit 10
[ "$APK_SCRIPT" = post-install ] || exit 11
[ "$(umask)" = 0022 ] || exit 12
[ "$(pwd)" = / ] || exit 13
[ "$(id -u)" = 0 ] || exit 14
if read line; then exit 15; fi
[ -z "$(cat /dev/null)" ] || exit 16
echo x > /etc/x || exit 17
rm /etc/del && rm -r /etc/dir && mkdir /etc/dir || exit 18
echo done
`
	res, log, _ := buildRun(t, b, script, 10*time.Second, "arg1")
	if res != (BuildResult{}) || log != "out arg1\nerr\ndone\n" {
		t.Fatalf("result %+v, log %q", res, log)
	}
	err = b.Unmount()
	if err != nil {
		t.Fatal(err)
	}
	got, err := os.ReadFile(filepath.Join(upper, "etc/x"))
	if err != nil || string(got) != "x\n" {
		t.Fatalf("upper etc/x: %q, %v", got, err)
	}
	// userxattr upper: a whiteout is a 0/0 character device, an opaque
	// directory carries user.overlay.opaque=y.
	var st syscall.Stat_t
	err = syscall.Lstat(filepath.Join(upper, "etc/del"), &st)
	if err != nil || st.Mode&syscall.S_IFMT != syscall.S_IFCHR || st.Rdev != 0 {
		t.Fatalf("upper etc/del is not a whiteout: %+v, %v", st, err)
	}
	xattr := make([]byte, 16)
	n, err := syscall.Getxattr(filepath.Join(upper, "etc/dir"), "user.overlay.opaque", xattr)
	if err != nil || string(xattr[:n]) != "y" {
		t.Fatalf("upper etc/dir is not opaque: %q, %v", xattr[:max(n, 0)], err)
	}
	// Idempotent; Run needs the overlay.
	err = b.Unmount()
	if err != nil {
		t.Fatal(err)
	}
	_, err = b.Run([]byte("#!/bin/sh\n"), []string{"x"}, buildTestEnv, nil, time.Second)
	if err == nil || !strings.HasPrefix(err.Error(), "sandbox: ") {
		t.Fatalf("Run while unmounted: %v", err)
	}

	// The caller edits the upper while unmounted; a second farm on top
	// shadows the first.
	err = os.WriteFile(filepath.Join(upper, "etc/x"), []byte("edited\n"), 0o644)
	if err != nil {
		t.Fatal(err)
	}
	top := filepath.Join(t.TempDir(), "top")
	err = os.MkdirAll(filepath.Join(top, "etc"), 0o755)
	if err == nil {
		err = os.WriteFile(filepath.Join(top, "etc/y"), []byte("top\n"), 0o644)
	}
	if err == nil {
		err = os.MkdirAll(filepath.Join(farm, "etc"), 0o755)
	}
	if err == nil {
		err = os.WriteFile(filepath.Join(farm, "etc/y"), []byte("bottom\n"), 0o644)
	}
	if err != nil {
		t.Fatal(err)
	}
	err = b.SetLowers([]string{top, farm})
	if err != nil {
		t.Fatal(err)
	}
	res, log, _ = buildRun(t, b, "#!/bin/sh\ncat /etc/x /etc/y\n", 10*time.Second)
	if res != (BuildResult{}) || log != "edited\ntop\n" {
		t.Fatalf("result %+v, log %q", res, log)
	}
}

func TestBuildResults(t *testing.T) {
	farm := buildTestFarm(t)
	b, _ := newTestBuild(t)
	err := b.SetLowers([]string{farm})
	if err != nil {
		t.Fatal(err)
	}

	res, _, _ := buildRun(t, b, "#!/bin/sh\nexit 3\n", 10*time.Second)
	if res != (BuildResult{Exit: 3}) {
		t.Errorf("exit 3: %+v", res)
	}

	res, _, _ = buildRun(t, b, "#!/bin/sh\nkill -TERM $$\nsleep 5\n", 10*time.Second)
	if res != (BuildResult{Signal: 15}) {
		t.Errorf("SIGTERM: %+v", res)
	}

	res, _, took := buildRun(t, b, "#!/bin/sh\nsleep 5\n", 200*time.Millisecond)
	if !res.TimedOut || took > 3*time.Second {
		t.Errorf("timeout: %+v after %v", res, took)
	}

	// A background child keeps the log pipe open; it is killed.
	res, log, took := buildRun(t, b, "#!/bin/sh\nsleep 30 &\necho started\n", 10*time.Second)
	if res != (BuildResult{}) || log != "started\n" || took > 5*time.Second {
		t.Errorf("background child: %+v, log %q after %v", res, log, took)
	}
	// Nothing is left: the pid namespace has the helper and this script.
	res, log, _ = buildRun(t, b, "#!/bin/sh\nfor p in /proc/[0-9]*; do echo $p; done\necho self /proc/$$\n", 10*time.Second)
	lines := strings.Split(strings.TrimSuffix(log, "\n"), "\n")
	if res != (BuildResult{}) || len(lines) != 3 || lines[0] != "/proc/1" || "self "+lines[1] != lines[2] {
		t.Errorf("processes left: %+v, log %q", res, log)
	}

	// No network: only lo in the script's network namespace.
	res, log, _ = buildRun(t, b, "#!/bin/sh\ncat /proc/net/dev\n", 10*time.Second)
	ifaces := 0
	for line := range strings.Lines(log) {
		name, _, ok := strings.Cut(line, ":")
		if ok && !strings.Contains(name, "|") {
			ifaces++
			if strings.TrimSpace(name) != "lo" {
				t.Errorf("interface %q in the build sandbox", strings.TrimSpace(name))
			}
		}
	}
	if res != (BuildResult{}) || ifaces != 1 {
		t.Errorf("/proc/net/dev: %+v, log %q", res, log)
	}

	// No #! line: exec fails as apk reports it.
	res, log, _ = buildRun(t, b, "echo hi\n", 10*time.Second)
	if res != (BuildResult{Exit: 127}) || !strings.HasPrefix(log, "execve: ") {
		t.Errorf("no interpreter: %+v, log %q", res, log)
	}
}

func TestBuildManyLowers(t *testing.T) {
	farm := buildTestFarm(t)
	b, _ := newTestBuild(t)
	// More than 4000 bytes of lowerdir: mounted through descriptors.
	dir := t.TempDir()
	var farms []string
	for i := range 30 {
		f := filepath.Join(dir, strings.Repeat("a", 140)+string(rune('A'+i)))
		err := os.Mkdir(f, 0o755)
		if err != nil {
			t.Fatal(err)
		}
		farms = append(farms, f)
	}
	farms = append(farms, farm)
	err := b.SetLowers(farms)
	if err != nil {
		t.Fatal(err)
	}
	res, log, _ := buildRun(t, b, "#!/bin/sh\necho ok\n", 10*time.Second)
	if res != (BuildResult{}) || log != "ok\n" {
		t.Fatalf("result %+v, log %q", res, log)
	}
}

func TestBuildClose(t *testing.T) {
	requireSandbox(t)
	dir := t.TempDir()
	upper := filepath.Join(dir, "upper")
	err := os.Mkdir(upper, 0o755)
	if err != nil {
		t.Fatal(err)
	}
	b, err := NewBuild(upper, dir)
	if err != nil {
		t.Fatal(err)
	}
	_, err = os.Stat(upper + "-root")
	if err != nil {
		t.Fatal(err)
	}
	err = b.Close()
	if err != nil {
		t.Fatal(err)
	}
	err = b.Close()
	if err != nil {
		t.Fatal(err)
	}
	_, err = os.Stat(upper + "-root")
	if !os.IsNotExist(err) {
		t.Fatalf("root mount point left: %v", err)
	}
	_, err = b.Run([]byte("#!/bin/sh\n"), []string{"x"}, nil, io.Discard, time.Second)
	if err == nil {
		t.Fatal("Run after Close succeeded")
	}
	_, err = NewBuild(filepath.Join(dir, "missing"), dir)
	if err == nil || !strings.HasPrefix(err.Error(), "sandbox: ") {
		t.Fatalf("NewBuild on a missing upper: %v", err)
	}
	var st syscall.Stat_t
	if syscall.Stat(filepath.Join(dir, "missing-root"), &st) == nil {
		t.Fatal("root mount point created for a missing upper")
	}
}

// Scripts enter the root like an agent sandbox (spec/env.md 3.6, "Build
// sandbox"): pivot_root with the old root detached, a private /proc and
// /dev with devpts and the /dev symlinks, 1777 scratch directories, no
// capabilities, no_new_privs; the mount points land in the upper.
func TestBuildEnteredRoot(t *testing.T) {
	farm := buildTestFarm(t)
	b, upper := newTestBuild(t)
	err := b.SetLowers([]string{farm})
	if err != nil {
		t.Fatal(err)
	}
	host := t.TempDir()
	script := "#!/bin/sh\n" +
		"test -e " + farm + " && echo FARM-VISIBLE\n" +
		"test -e " + host + " && echo HOST-VISIBLE\n" +
		"test -e " + upper + " && echo UPPER-VISIBLE\n" +
		"echo mounts=$(cut -d' ' -f2 /proc/self/mounts | tr '\\n' ' ')\n" +
		"for d in /tmp /var/tmp /dev/shm; do echo $d=$(stat -c %a $d); done\n" +
		"echo ptmx=$(readlink /dev/ptmx) fd=$(readlink /dev/fd) stderr=$(readlink /dev/stderr)\n" +
		"for n in null zero full random urandom tty; do test -c /dev/$n || echo MISSING $n; done\n" +
		"grep -E '^(Cap(Inh|Prm|Eff|Bnd|Amb)|NoNewPrivs):' /proc/self/status | tr '\\t\\n' '  '; echo\n"
	res, log, _ := buildRun(t, b, script, 10*time.Second)
	t.Logf("%s", log)
	want := []string{
		"mounts=/ /proc /dev/null /dev/zero /dev/full /dev/random /dev/urandom /dev/tty /dev/pts\n",
		"/tmp=1777\n/var/tmp=1777\n/dev/shm=1777\n",
		"ptmx=pts/ptmx fd=/proc/self/fd stderr=/proc/self/fd/2\n",
		"CapInh: 0000000000000000 CapPrm: 0000000000000000 CapEff: 0000000000000000 CapBnd: 0000000000000000 CapAmb: 0000000000000000 NoNewPrivs: 1 \n",
	}
	if res != (BuildResult{}) {
		t.Fatalf("result %+v", res)
	}
	for _, w := range want {
		if !strings.Contains(log, w) {
			t.Errorf("log lacks %q", w)
		}
	}
	for _, bad := range []string{"VISIBLE", "MISSING"} {
		if strings.Contains(log, bad) {
			t.Errorf("log has %s", bad)
		}
	}
	err = b.Unmount()
	if err != nil {
		t.Fatal(err)
	}
	for p, mode := range map[string]os.FileMode{"proc": os.ModeDir | 0o755, "dev": os.ModeDir | 0o755, "dev/null": 0o644, "tmp": os.ModeDir | os.ModeSticky | 0o777} {
		fi, err := os.Lstat(filepath.Join(upper, p))
		if err != nil || fi.Mode() != mode&^os.FileMode(umask()&0o022) && fi.Mode() != mode {
			t.Errorf("upper %s: %v %v", p, fi, err)
		}
	}
}
