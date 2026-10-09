package sandbox

import (
	"bytes"
	"errors"
	"fmt"
	"io/fs"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"reflect"
	"strconv"
	"strings"
	"syscall"
	"testing"
	"time"
	"unsafe"

	"github.com/lambda-run/Sting/proc"
	"github.com/lambda-run/Sting/types"
)

func requireSandbox(t testing.TB) {
	t.Helper()
	err := Supported()
	if err != nil {
		t.Skipf("sandboxes unsupported here: %v", err)
	}
}

func newSandbox(t testing.TB, lower string, opts Options) *Sandbox {
	t.Helper()
	requireSandbox(t)
	if envMode {
		return newEnvSandbox(t, lower, opts)
	}
	s, err := New(lower, opts)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { s.Close() })
	return s
}

// run executes a shell script inside the sandbox with cwd = lower and
// returns its combined output.
func run(t testing.TB, s *Sandbox, script string) string {
	t.Helper()
	r, w, err := os.Pipe()
	if err != nil {
		t.Fatal(err)
	}
	defer r.Close()
	p, err := s.Spawn(proc.Spec{
		Argv:  []string{"bash", "-c", "set -e; " + script},
		Env:   []string{"PATH=" + os.Getenv("PATH"), "LC_ALL=C"},
		Dir:   s.Lower(),
		Files: []*os.File{nil, w, w},
	})
	w.Close()
	if err != nil {
		t.Fatal(err)
	}
	var out bytes.Buffer
	_, err = out.ReadFrom(r)
	if err != nil {
		t.Fatal(err)
	}
	status, err := p.Wait()
	if err != nil || status != 0 {
		t.Fatalf("script %q: status %d err %v output:\n%s", script, status, err, out.String())
	}
	return out.String()
}

type entry struct {
	Kind string
	Mode fs.FileMode
	Data string
}

// snapshot records a tree: types, permission bits, contents, link targets.
func snapshot(t testing.TB, root string) map[string]entry {
	t.Helper()
	out := map[string]entry{}
	err := filepath.WalkDir(root, func(p string, d fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		rel, _ := filepath.Rel(root, p)
		if rel == "." {
			return nil
		}
		fi, err := os.Lstat(p)
		if err != nil {
			return err
		}
		e := entry{Mode: fi.Mode()}
		switch {
		case fi.IsDir():
			e.Kind = "dir"
		case fi.Mode()&fs.ModeSymlink != 0:
			e.Kind = "link"
			e.Data, err = os.Readlink(p)
		case !fi.Mode().IsRegular():
			e.Kind = "other" // fifo: never opened
		default:
			e.Kind = "file"
			var b []byte
			b, err = os.ReadFile(p)
			e.Data = string(b)
		}
		out[rel] = e
		return err
	})
	if err != nil {
		t.Fatal(err)
	}
	return out
}

func writeTree(t testing.TB, root string) {
	t.Helper()
	files := map[string]string{
		"keep.txt":    "keep\n",
		"mod.txt":     "old\n",
		"del.txt":     "bye\n",
		"d/a":         "a\n",
		"d/b":         "b\n",
		"sub/x":       "x\n",
		"gone/deep/f": "f\n",
		"README.md":   "readme\n",
	}
	for p, data := range files {
		full := filepath.Join(root, p)
		err := os.MkdirAll(filepath.Dir(full), 0o755)
		if err != nil {
			t.Fatal(err)
		}
		err = os.WriteFile(full, []byte(data), 0o644)
		if err != nil {
			t.Fatal(err)
		}
	}
	err := os.Symlink("keep.txt", filepath.Join(root, "link"))
	if err != nil {
		t.Fatal(err)
	}
}

const mutate = `
echo new > new.txt
echo changed >> mod.txt
rm del.txt
rm -rf d && mkdir d && echo c > d/c
chmod 0600 keep.txt
ln -sfn mod.txt link
mkdir -p nd/e && echo z > nd/e/z && ln -s ../../keep.txt nd/e/l
chmod 0711 sub
rm -rf gone
printf '#!/bin/sh\necho hi\n' > run.sh && chmod 0750 run.sh
mkfifo pipe
`

func TestDiffApplyRoundTrip(t *testing.T) {
	lower := t.TempDir()
	writeTree(t, lower)
	before := snapshot(t, lower)
	s := newSandbox(t, lower, Options{SizeBytes: 64 << 20})

	run(t, s, mutate)

	if !reflect.DeepEqual(snapshot(t, lower), before) {
		t.Fatal("host directory changed by sandbox writes")
	}
	merged := snapshot(t, mustPath(t, s, "."))
	if merged["d/c"].Data != "c\n" || merged["mod.txt"].Data != "old\nchanged\n" {
		t.Fatalf("sandbox view wrong: %+v", merged)
	}

	got, err := s.Diff()
	if err != nil {
		t.Fatal(err)
	}
	want := []types.Change{
		{Path: "d", Op: types.ChangeOpaque},
		{Path: "d/c", Op: types.ChangeAdd, Size: 2},
		{Path: "del.txt", Op: types.ChangeDelete},
		{Path: "gone", Op: types.ChangeDelete},
		{Path: "keep.txt", Op: types.ChangeModify, Size: 5},
		{Path: "link", Op: types.ChangeModify, Size: 7},
		{Path: "mod.txt", Op: types.ChangeModify, Size: 12},
		{Path: "nd", Op: types.ChangeAdd},
		{Path: "nd/e", Op: types.ChangeAdd},
		{Path: "nd/e/l", Op: types.ChangeAdd, Size: 14},
		{Path: "nd/e/z", Op: types.ChangeAdd, Size: 2},
		{Path: "new.txt", Op: types.ChangeAdd, Size: 4},
		{Path: "run.sh", Op: types.ChangeAdd, Size: 18},
		{Path: "sub", Op: types.ChangeModify},
	}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("diff:\n got %+v\nwant %+v", got, want)
	}

	// Apply to a copy first, then to the lower directory itself.
	dest := t.TempDir()
	copyTree(t, lower, dest)
	n, err := s.Apply(nil, dest)
	if err != nil || n != len(want) {
		t.Fatalf("apply to copy: n=%d err=%v", n, err)
	}
	n, err = s.Apply(nil, "")
	if err != nil || n != len(want) {
		t.Fatalf("apply to lower: n=%d err=%v", n, err)
	}
	delete(merged, "pipe") // fifos are not reported or applied
	for _, dir := range []string{dest, lower} {
		got := snapshot(t, dir)
		if !reflect.DeepEqual(got, merged) {
			t.Fatalf("%s after apply differs from sandbox view:\n got %v\nwant %v", dir, got, merged)
		}
	}
}

func copyTree(t testing.TB, src, dst string) {
	t.Helper()
	out, err := exec.Command("cp", "-a", src+"/.", dst).CombinedOutput()
	if err != nil {
		t.Fatalf("cp: %v %s", err, out)
	}
}

func mustPath(t testing.TB, s *Sandbox, rel string) string {
	t.Helper()
	p, err := s.Path(rel)
	if err != nil {
		t.Fatal(err)
	}
	return p
}

func TestApplySelectedPaths(t *testing.T) {
	lower := t.TempDir()
	writeTree(t, lower)
	s := newSandbox(t, lower, Options{SizeBytes: 16 << 20})
	run(t, s, mutate)

	_, err := s.Apply([]string{"nope"}, "")
	if err == nil || !strings.Contains(err.Error(), "nope: no such change") {
		t.Fatalf("unknown path: %v", err)
	}
	_, err = s.Apply([]string{"../etc"}, "")
	if err == nil {
		t.Fatal("escaping path accepted")
	}
	n, err := s.Apply([]string{"nd/e/z", "del.txt"}, "")
	if err != nil || n != 2 {
		t.Fatalf("n=%d err=%v", n, err)
	}
	b, err := os.ReadFile(filepath.Join(lower, "nd/e/z"))
	if err != nil || string(b) != "z\n" {
		t.Fatalf("nd/e/z: %q %v", b, err)
	}
	fi, err := os.Stat(filepath.Join(lower, "nd/e"))
	if err != nil || fi.Mode().Perm() != 0o777&^umask() {
		t.Fatalf("created parent mode: %v %v", fi, err)
	}
	_, err = os.Lstat(filepath.Join(lower, "del.txt"))
	if !errors.Is(err, fs.ErrNotExist) {
		t.Fatalf("del.txt still present: %v", err)
	}
	for _, p := range []string{"new.txt", "nd/e/l", "d/c"} {
		_, err = os.Lstat(filepath.Join(lower, p))
		if !errors.Is(err, fs.ErrNotExist) {
			t.Fatalf("unselected %s applied: %v", p, err)
		}
	}
}

// gitRepo makes dir a git work tree with the given .gitignore files and
// tracked files, committed.
func gitRepo(t *testing.T, dir string, files map[string]string, tracked ...string) {
	t.Helper()
	for p, body := range files {
		os.MkdirAll(filepath.Dir(filepath.Join(dir, p)), 0o755)
		err := os.WriteFile(filepath.Join(dir, p), []byte(body), 0o644)
		if err != nil {
			t.Fatal(err)
		}
	}
	for _, args := range [][]string{{"init", "-q"}, append([]string{"add", "-f"}, tracked...), {"-c", "user.email=t@t", "-c", "user.name=t", "commit", "-qm", "init"}} {
		out, err := exec.Command("git", append([]string{"-C", dir}, args...)...).CombinedOutput()
		if err != nil {
			t.Fatalf("git %v: %v\n%s", args, err, out)
		}
	}
}

func ignoredPaths(changes []types.Change) map[string]bool {
	m := map[string]bool{}
	for _, c := range changes {
		m[c.Path] = c.Ignored
	}
	return m
}

// Diff marks what the project's ignore rules and the tool-cache list
// exclude; Apply without paths skips those, with paths applies them.
func TestIgnoredChanges(t *testing.T) {
	_, err := exec.LookPath("git")
	if err != nil {
		t.Skip("git not installed")
	}
	lower := t.TempDir()
	gitRepo(t, lower, map[string]string{
		".gitignore":     "*.log\nbuild/\n",
		"sub/.gitignore": "gen/\n",
		"keep.log":       "tracked\n",
		"src.py":         "x = 1\n",
	}, ".gitignore", "sub/.gitignore", "keep.log", "src.py")
	s := newSandbox(t, lower, Options{SizeBytes: 16 << 20})
	run(t, s, `echo y >> src.py; echo more >> keep.log; echo l > new.log; mkdir -p build/o sub/gen __pycache__ pkg/.pytest_cache/v node_modules/.cache/x
echo o > build/o/a.o; echo g > sub/gen/f; echo c > __pycache__/src.cpython-311.pyc; echo p > pkg/.pytest_cache/v/n; echo m > node_modules/.cache/x/m
echo n > notes.txt; echo c > .coverage; echo q > pkg/mod.pyc`)
	changes, err := s.Diff()
	if err != nil {
		t.Fatal(err)
	}
	want := map[string]bool{
		"src.py": false, "keep.log": false, "notes.txt": false, "pkg": false, "node_modules": false, "sub/gen": true, "sub/gen/f": true,
		"new.log": true, "build": true, "build/o": true, "build/o/a.o": true, "__pycache__": true, "__pycache__/src.cpython-311.pyc": true,
		"pkg/.pytest_cache": true, "pkg/.pytest_cache/v": true, "pkg/.pytest_cache/v/n": true, ".coverage": true, "pkg/mod.pyc": true,
		"node_modules/.cache": true, "node_modules/.cache/x": true, "node_modules/.cache/x/m": true,
	}
	got := ignoredPaths(changes)
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("ignored marks\n got %v\nwant %v", got, want)
	}
	n, err := s.Apply(nil, "")
	if err != nil || n != 5 {
		t.Fatalf("apply all: n=%d err=%v", n, err)
	}
	for _, p := range []string{"new.log", "build", "__pycache__", ".coverage", "sub/gen"} {
		_, err = os.Lstat(filepath.Join(lower, p))
		if !errors.Is(err, fs.ErrNotExist) {
			t.Fatalf("ignored %s applied: %v", p, err)
		}
	}
	n, err = s.Apply([]string{"new.log", "build"}, "")
	if err != nil || n != 4 {
		t.Fatalf("explicit ignored paths: n=%d err=%v", n, err)
	}
	b, err := os.ReadFile(filepath.Join(lower, "build/o/a.o"))
	if err != nil || string(b) != "o\n" {
		t.Fatalf("build/o/a.o: %q %v", b, err)
	}
}

// Outside a git work tree, or without git, only the cache list applies.
func TestIgnoredWithoutGit(t *testing.T) {
	lower := t.TempDir()
	s := newSandbox(t, lower, Options{SizeBytes: 16 << 20})
	run(t, s, `echo l > a.log; mkdir __pycache__; echo c > __pycache__/a.pyc`)
	want := map[string]bool{"a.log": false, "__pycache__": true, "__pycache__/a.pyc": true}
	changes, err := s.Diff()
	if err != nil || !reflect.DeepEqual(ignoredPaths(changes), want) {
		t.Fatalf("no repo: %v %v", ignoredPaths(changes), err)
	}
	gitRepo(t, lower, map[string]string{".gitignore": "*.log\n"}, ".gitignore")
	t.Setenv("PATH", t.TempDir()) // git cannot be found
	changes, err = s.Diff()
	if err != nil || !reflect.DeepEqual(ignoredPaths(changes), want) {
		t.Fatalf("no git: %v %v", ignoredPaths(changes), err)
	}
}

// umask reads the umask the sandboxed bash used when creating directories.
func umask() fs.FileMode {
	m := syscall.Umask(0)
	syscall.Umask(m)
	return fs.FileMode(m)
}

func TestApplyReadOnlyDirAndTypeChanges(t *testing.T) {
	lower := t.TempDir()
	writeTree(t, lower)
	s := newSandbox(t, lower, Options{SizeBytes: 16 << 20})
	// file -> dir, dir -> file, new read-only dir with contents.
	run(t, s, `rm keep.txt && mkdir keep.txt && echo in > keep.txt/f
rm -rf sub && echo now-a-file > sub
mkdir ro && echo r > ro/f && chmod 0555 ro`)
	n, err := s.Apply(nil, "")
	if err != nil {
		t.Fatalf("apply: %d %v", n, err)
	}
	t.Cleanup(func() { os.Chmod(filepath.Join(lower, "ro"), 0o755) })
	merged := snapshot(t, mustPath(t, s, "."))
	got := snapshot(t, lower)
	if !reflect.DeepEqual(got, merged) {
		t.Fatalf("after apply:\n got %v\nwant %v", got, merged)
	}
	if got["ro"].Mode.Perm() != 0o555 || got["sub"].Kind != "file" || got["keep.txt"].Kind != "dir" {
		t.Fatalf("unexpected result %v", got)
	}
}

func TestWritesLandInSizeCappedTmpfs(t *testing.T) {
	lower := t.TempDir()
	s := newSandbox(t, lower, Options{SizeBytes: 1 << 20})
	run(t, s, "head -c 300000 /dev/zero > small")
	var fsst syscall.Statfs_t
	err := syscall.Statfs(s.upperPath("small"), &fsst)
	if err != nil {
		t.Fatal(err)
	}
	const tmpfsMagic = 0x01021994 // linux/magic.h TMPFS_MAGIC
	if fsst.Type != tmpfsMagic {
		t.Fatalf("upper layer is fs type %#x, not tmpfs", fsst.Type)
	}
	if fsst.Blocks*uint64(fsst.Bsize) != 1<<20 {
		t.Fatalf("tmpfs size %d, want %d", fsst.Blocks*uint64(fsst.Bsize), 1<<20)
	}
	_, err = os.Stat(filepath.Join(lower, "small"))
	if !errors.Is(err, fs.ErrNotExist) {
		t.Fatalf("file reached the disk: %v", err)
	}
	// Exceeding the cap fails inside the sandbox instead of spilling to disk.
	p, err := s.Spawn(proc.Spec{Argv: []string{"sh", "-c", "head -c 2000000 /dev/zero > big 2>/dev/null"}, Dir: lower, Env: os.Environ()})
	if err != nil {
		t.Fatal(err)
	}
	status, err := p.Wait()
	if err != nil || status == 0 {
		t.Fatalf("writing past the tmpfs cap: status %d err %v", status, err)
	}
}

func TestTwoSandboxesIsolated(t *testing.T) {
	lower := t.TempDir()
	writeTree(t, lower)
	a := newSandbox(t, lower, Options{SizeBytes: 8 << 20})
	b := newSandbox(t, lower, Options{SizeBytes: 8 << 20})
	run(t, a, "echo A > mod.txt; echo only-a > a.txt")
	run(t, b, "echo B > mod.txt; rm README.md")
	got := run(t, a, "cat mod.txt; ls")
	if !strings.Contains(got, "A\n") || !strings.Contains(got, "README.md") || !strings.Contains(got, "a.txt") {
		t.Fatalf("sandbox a sees %q", got)
	}
	got = run(t, b, "cat mod.txt; ls")
	if !strings.Contains(got, "B\n") || strings.Contains(got, "README.md") || strings.Contains(got, "a.txt") {
		t.Fatalf("sandbox b sees %q", got)
	}
	da, _ := a.Diff()
	db, _ := b.Diff()
	if len(da) != 2 || len(db) != 2 || da[0].Path != "a.txt" || db[0].Path != "README.md" || db[0].Op != types.ChangeDelete {
		t.Fatalf("diffs a=%v b=%v", da, db)
	}
}

func TestSpawnStatusSignalsAndErrors(t *testing.T) {
	lower := t.TempDir()
	s := newSandbox(t, lower, Options{SizeBytes: 1 << 20})
	env := []string{"PATH=" + os.Getenv("PATH")}

	// Many instantly-exiting children: the exit must never be lost.
	for i := range 50 {
		p, err := s.Spawn(proc.Spec{Argv: []string{"sh", "-c", "exit " + strconv.Itoa(i%7)}, Env: env})
		if err != nil {
			t.Fatal(err)
		}
		st, err := p.Wait()
		if err != nil || st != i%7 {
			t.Fatalf("exit %d: got %d %v", i%7, st, err)
		}
		if p.Signal(syscall.SIGTERM) != os.ErrProcessDone {
			t.Fatal("signal after exit did not report ErrProcessDone")
		}
	}

	p, err := s.Spawn(proc.Spec{Argv: []string{"sleep", "100"}, Env: env})
	if err != nil {
		t.Fatal(err)
	}
	// Pid is in the caller's pid namespace (the sandbox's numbering is
	// private), so host tools and process-group signals work with it.
	sandboxNS := nsInode(s.pid, "pid")
	if sandboxNS == 0 || sandboxNS == nsInode(os.Getpid(), "pid") || nsInode(p.Pid(), "pid") != sandboxNS {
		t.Fatalf("pid %d is not a host pid of a process in the sandbox's pid namespace", p.Pid())
	}
	err = p.Signal(syscall.SIGTERM)
	if err != nil {
		t.Fatal(err)
	}
	st, err := p.Wait()
	if err != nil || st != 128+int(syscall.SIGTERM) {
		t.Fatalf("killed: %d %v", st, err)
	}

	_, err = s.Spawn(proc.Spec{Argv: []string{"no-such-command-sting"}, Env: env})
	if err == nil || !strings.Contains(err.Error(), "not found") {
		t.Fatalf("missing command: %v", err)
	}
	_, err = s.Spawn(proc.Spec{Argv: []string{"/bin/true"}, Dir: "/nonexistent-dir-sting"})
	if err == nil {
		t.Fatal("bad dir accepted")
	}
	_, err = s.Spawn(proc.Spec{})
	if err == nil {
		t.Fatal("empty argv accepted")
	}

	// A request larger than one packet (big environment) is reassembled.
	// (Six 100 KiB variables: one string may not exceed MAX_ARG_STRLEN.)
	bigEnv := env
	for i := range 6 {
		bigEnv = append(bigEnv, "BIG"+strconv.Itoa(i)+"="+strings.Repeat("x", 100<<10))
	}
	r, w, _ := os.Pipe()
	p, err = s.Spawn(proc.Spec{Argv: []string{"sh", "-c", `printf %s "${#BIG0}${#BIG5}"`}, Env: bigEnv, Files: []*os.File{nil, w}})
	w.Close()
	if err != nil {
		t.Fatal(err)
	}
	var out bytes.Buffer
	out.ReadFrom(r)
	r.Close()
	p.Wait()
	if out.String() != strconv.Itoa(100<<10)+strconv.Itoa(100<<10) {
		t.Fatalf("big env length %q", out.String())
	}
}

func TestNewErrors(t *testing.T) {
	requireSandbox(t)
	f := filepath.Join(t.TempDir(), "file")
	os.WriteFile(f, nil, 0o644)
	for _, lower := range []string{f, "/", "/nonexistent-sting-dir"} {
		_, err := New(lower, Options{SizeBytes: 1 << 20})
		if err == nil {
			t.Fatalf("New(%q) succeeded", lower)
		}
	}
}

func openPTY(t testing.TB) (master, slave *os.File) {
	t.Helper()
	m, err := os.OpenFile("/dev/ptmx", os.O_RDWR|syscall.O_NOCTTY, 0)
	if err != nil {
		t.Skipf("no pty: %v", err)
	}
	var unlock int32
	var n uint32
	// TIOCSPTLCK / TIOCGPTN: unix/zerrors_linux_amd64.go:492,452
	_, _, e := syscall.Syscall(syscall.SYS_IOCTL, m.Fd(), 0x40045431, uintptr(unsafe.Pointer(&unlock)))
	if e == 0 {
		_, _, e = syscall.Syscall(syscall.SYS_IOCTL, m.Fd(), 0x80045430, uintptr(unsafe.Pointer(&n)))
	}
	if e != 0 {
		t.Fatal(e)
	}
	sl, err := os.OpenFile("/dev/pts/"+strconv.Itoa(int(n)), os.O_RDWR|syscall.O_NOCTTY, 0)
	if err != nil {
		t.Fatal(err)
	}
	return m, sl
}

func TestInteractiveBashOnPTY(t *testing.T) {
	lower := t.TempDir()
	s := newSandbox(t, lower, Options{SizeBytes: 1 << 20})
	master, slave := openPTY(t)
	defer master.Close()
	p, err := s.Spawn(proc.Spec{
		Argv:    []string{"bash", "--norc", "--noprofile", "-i"},
		Env:     []string{"PATH=" + os.Getenv("PATH"), "TERM=dumb", "PS1=$ "},
		Dir:     lower,
		Files:   []*os.File{slave, slave, slave},
		Setsid:  true,
		Setctty: true,
	})
	slave.Close()
	if err != nil {
		t.Fatal(err)
	}
	// tty_nr (field 7 of /proc/<pid>/stat) is non-zero with a controlling
	// terminal; portable to busybox (env mode's test tree).
	master.WriteString("echo ctty=$([ $(sed 's/.*) //' /proc/$$/stat | cut -d' ' -f5) != 0 ] && echo pts/) job=$(sleep 0 & wait; echo ok) sum=$((6*7)) > out.txt; cat out.txt; exit 3\n")
	done := make(chan []byte)
	go func() {
		var buf bytes.Buffer
		buf.ReadFrom(master) // ends with EIO once bash exits
		done <- buf.Bytes()
	}()
	st, err := p.Wait()
	if err != nil || st != 3 {
		t.Fatalf("bash exit: %d %v", st, err)
	}
	var out []byte
	select {
	case out = <-done:
	case <-time.After(5 * time.Second):
		t.Fatal("pty output did not end")
	}
	if !bytes.Contains(out, []byte("ctty=pts/")) || !bytes.Contains(out, []byte("job=ok sum=42")) {
		t.Fatalf("pty output %q", out)
	}
	_, err = os.Stat(filepath.Join(lower, "out.txt"))
	if !errors.Is(err, fs.ErrNotExist) {
		t.Fatal("pty session wrote to the host")
	}
}

// nsInode returns the inode of /proc/pid/ns/<kind>, or 0.
func nsInode(pid int, kind string) uint64 {
	var st syscall.Stat_t
	err := syscall.Stat("/proc/"+strconv.Itoa(pid)+"/ns/"+kind, &st)
	if err != nil {
		return 0
	}
	return st.Ino
}

// inNamespace lists processes whose user or mount namespace is ns.
func inNamespace(userNS, mntNS uint64) []int {
	ents, _ := os.ReadDir("/proc")
	var out []int
	for _, e := range ents {
		pid, err := strconv.Atoi(e.Name())
		if err != nil {
			continue
		}
		if nsInode(pid, "user") == userNS || nsInode(pid, "mnt") == mntNS {
			out = append(out, pid)
		}
	}
	return out
}

// procStart returns field 22 (starttime) of /proc/pid/stat, or "" when the
// process is gone; with the pid it identifies one process.
func procStart(pid int) string {
	b, err := os.ReadFile("/proc/" + strconv.Itoa(pid) + "/stat")
	if err != nil {
		return ""
	}
	i := bytes.LastIndexByte(b, ')')
	if i < 0 {
		return ""
	}
	f := strings.Fields(string(b[i+1:]))
	if len(f) < 20 {
		return ""
	}
	return f[19]
}

func procCmdline(pid int) string {
	b, _ := os.ReadFile("/proc/" + strconv.Itoa(pid) + "/cmdline")
	return string(bytes.ReplaceAll(b, []byte{0}, []byte{' '}))
}

func TestCloseLeavesNothing(t *testing.T) {
	requireSandbox(t)
	lower := t.TempDir()
	s, err := New(lower, Options{SizeBytes: 1 << 20})
	if err != nil {
		t.Fatal(err)
	}
	initPid := s.pid
	userNS, mntNS := nsInode(initPid, "user"), nsInode(initPid, "mnt")
	if userNS == 0 || userNS == nsInode(os.Getpid(), "user") || mntNS == nsInode(os.Getpid(), "mnt") {
		t.Fatalf("init not in its own namespaces (user %d mnt %d)", userNS, mntNS)
	}
	// Background jobs, a new session, and a double-forked daemon whose
	// parent already exited.
	script := `sleep 1000 & setsid sleep 1000 & (sh -c 'sleep 1000 &' &) ; trap '' TERM; sleep 1000`
	p, err := s.Spawn(proc.Spec{Argv: []string{"sh", "-c", script}, Env: os.Environ(), Dir: lower})
	if err != nil {
		t.Fatal(err)
	}
	deadline := time.Now().Add(5 * time.Second)
	for len(inNamespace(userNS, mntNS)) < 6 && time.Now().Before(deadline) {
		time.Sleep(10 * time.Millisecond)
	}
	// While the namespaces live, their inode numbers are unique; snapshot
	// the processes in them by identity (pid + start time). After Close
	// the kernel reuses those inode numbers at once for the next namespace
	// anyone creates (other test binaries running in parallel), so the
	// leak check must not compare namespace inodes.
	before := map[int]string{}
	for _, pid := range inNamespace(userNS, mntNS) {
		before[pid] = procStart(pid)
	}
	if len(before) < 6 {
		t.Fatalf("expected init + 5 sandbox processes, found %d", len(before))
	}
	upper := s.upper
	err = s.Close()
	if err != nil {
		t.Fatal(err)
	}
	st, err := p.Wait()
	if err != nil || st != 128+int(syscall.SIGKILL) {
		t.Fatalf("spawned shell: %d %v", st, err)
	}
	for pid, start := range before {
		if start != "" && procStart(pid) == start {
			t.Fatalf("process %d (%s) left after Close", pid, procCmdline(pid))
		}
	}
	err = syscall.Fstat(upper, &syscall.Stat_t{})
	if err != syscall.EBADF {
		t.Fatalf("upper fd still open after Close: %v", err)
	}
	mi, err := os.ReadFile("/proc/self/mountinfo")
	if err != nil {
		t.Fatal(err)
	}
	if bytes.Contains(mi, []byte(lower)) {
		t.Fatal("sandbox mount visible on the host")
	}
	_, err = s.Spawn(proc.Spec{Argv: []string{"true"}})
	if !errors.Is(err, ErrClosed) {
		t.Fatalf("spawn after close: %v", err)
	}
	_, err = s.Diff()
	if !errors.Is(err, ErrClosed) {
		t.Fatalf("diff after close: %v", err)
	}
	if s.Close() != nil {
		t.Fatal("second Close failed")
	}
}

func TestPathAndRoot(t *testing.T) {
	lower := t.TempDir()
	writeTree(t, lower)
	s := newSandbox(t, lower, Options{SizeBytes: 1 << 20})
	_, err := s.Path("../x")
	if err == nil {
		t.Fatal("escaping Path accepted")
	}
	p := mustPath(t, s, "host-written.txt")
	err = os.WriteFile(p, []byte("from host\n"), 0o644)
	if err != nil {
		t.Fatal(err)
	}
	got := run(t, s, "cat host-written.txt")
	if got != "from host\n" {
		t.Fatalf("sandbox sees %q", got)
	}
	r, err := s.Root()
	if err != nil {
		t.Fatal(err)
	}
	b, err := r.ReadFile("mod.txt")
	if err != nil || string(b) != "old\n" {
		t.Fatalf("root read %q %v", b, err)
	}
	_, err = os.Stat(filepath.Join(lower, "host-written.txt"))
	if !errors.Is(err, fs.ErrNotExist) {
		t.Fatal("Path write reached the disk")
	}
	changes, _ := s.Diff()
	if len(changes) != 1 || changes[0] != (types.Change{Path: "host-written.txt", Op: types.ChangeAdd, Size: 10}) {
		t.Fatalf("diff %v", changes)
	}
}

// BenchmarkNew measures sandbox creation (New until init reports ready)
// and reports the init process's resident memory.
func BenchmarkNew(b *testing.B) {
	requireSandbox(b)
	lower := b.TempDir()
	var rss, hwm float64
	for b.Loop() {
		s, err := New(lower, Options{SizeBytes: 1 << 20})
		if err != nil {
			b.Fatal(err)
		}
		b.StopTimer()
		r, h := statusKB(s.pid)
		rss, hwm = max(rss, r), max(hwm, h)
		s.Close()
		b.StartTimer()
	}
	b.ReportMetric(rss, "init-VmRSS-kB")
	b.ReportMetric(hwm, "init-VmHWM-kB")
}

func statusKB(pid int) (rss, hwm float64) {
	b, _ := os.ReadFile(fmt.Sprintf("/proc/%d/status", pid))
	for line := range strings.Lines(string(b)) {
		f := strings.Fields(line)
		if len(f) < 2 {
			continue
		}
		v, _ := strconv.ParseFloat(f[1], 64)
		switch f[0] {
		case "VmRSS:":
			rss = v
		case "VmHWM:":
			hwm = v
		}
	}
	return rss, hwm
}

// Sandbox processes hold no capabilities, so they cannot unmount the
// overlay (or the tmpfs under it) to reach the real directory.
func TestChildrenHaveNoCapabilities(t *testing.T) {
	lower := t.TempDir()
	s := newSandbox(t, lower, Options{SizeBytes: 1 << 20})
	out := run(t, s, `grep -E '^Cap(Inh|Prm|Eff|Amb):' /proc/self/status
if umount -l "$PWD" 2>/dev/null; then echo UNMOUNTED; fi
if unshare -m umount -l "$PWD" 2>/dev/null; then echo UNMOUNTED-NESTED; fi
echo w > probe`)
	for _, set := range []string{"CapInh", "CapPrm", "CapEff", "CapAmb"} {
		if !strings.Contains(out, set+":\t0000000000000000") {
			t.Fatalf("%s not empty:\n%s", set, out)
		}
	}
	if strings.Contains(out, "UNMOUNTED") {
		t.Fatalf("sandbox process unmounted the overlay:\n%s", out)
	}
	_, err := os.Stat(filepath.Join(lower, "probe"))
	if !errors.Is(err, fs.ErrNotExist) {
		t.Fatal("write reached the disk")
	}
}

// If init dies, the layers survive while the Sandbox holds them: the work
// can still be listed and dumped, and Spawn fails instead of running
// anything outside the sandbox.
func TestDiffAndApplyAfterInitDied(t *testing.T) {
	lower := t.TempDir()
	s := newSandbox(t, lower, Options{SizeBytes: 1 << 20})
	run(t, s, "echo kept > out.txt")
	err := syscall.Kill(s.pid, syscall.SIGKILL)
	if err != nil {
		t.Fatal(err)
	}
	<-s.dead
	_, err = s.Spawn(proc.Spec{Argv: []string{"true"}})
	if !errors.Is(err, ErrClosed) {
		t.Fatalf("spawn after init death: %v", err)
	}
	changes, err := s.Diff()
	if err != nil || len(changes) != 1 || changes[0].Path != "out.txt" {
		t.Fatalf("diff after init death: %v %v", changes, err)
	}
	n, err := s.Apply(nil, "")
	if err != nil || n != 1 {
		t.Fatalf("apply after init death: %d %v", n, err)
	}
	b, err := os.ReadFile(filepath.Join(lower, "out.txt"))
	if err != nil || string(b) != "kept\n" {
		t.Fatalf("applied file: %q %v", b, err)
	}
	if s.Close() == nil {
		t.Fatal("Close did not report the killed init")
	}
	_, err = s.Diff()
	if !errors.Is(err, ErrClosed) {
		t.Fatalf("diff after close: %v", err)
	}
}

// runStatus runs a script in the sandbox and returns its output and exit
// status without judging them.
func runStatus(t testing.TB, s *Sandbox, script string) (string, int) {
	t.Helper()
	r, w, err := os.Pipe()
	if err != nil {
		t.Fatal(err)
	}
	defer r.Close()
	p, err := s.Spawn(proc.Spec{
		Argv:  []string{"bash", "-c", script},
		Env:   []string{"PATH=" + os.Getenv("PATH"), "LC_ALL=C"},
		Dir:   s.Lower(),
		Files: []*os.File{nil, w, w},
	})
	w.Close()
	if err != nil {
		t.Fatal(err)
	}
	var out bytes.Buffer
	out.ReadFrom(r)
	status, err := p.Wait()
	if err != nil {
		t.Fatal(err)
	}
	return out.String(), status
}

// mustNotExist fails if any path exists on the host.
func mustNotExist(t testing.TB, paths ...string) {
	t.Helper()
	for _, p := range paths {
		_, err := os.Lstat(p)
		if !errors.Is(err, fs.ErrNotExist) {
			t.Fatalf("%s reached the host (%v)", p, err)
		}
	}
}

// With a $HOME free of submounts, every write lands in RAM: the project
// (diffable), $HOME, /tmp, /var/tmp and /dev/shm (discarded); every other
// path is read-only.
func TestAllWritesInRAMElseReadOnly(t *testing.T) {
	hostOnly(t)
	requireSandbox(t)
	home := t.TempDir()
	t.Setenv("HOME", home)
	os.WriteFile(filepath.Join(home, "existing.txt"), []byte("host home\n"), 0o644)
	lower := filepath.Join(home, "proj")
	os.Mkdir(lower, 0o755)
	writeTree(t, lower)
	wd, _ := os.Getwd()
	other, err := os.MkdirTemp(wd, ".sting-rofs-")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { os.RemoveAll(other) })
	tag := strconv.Itoa(os.Getpid())
	scratch := []string{home + "/x" + tag, "/tmp/x" + tag, "/var/tmp/x" + tag, "/dev/shm/x" + tag}

	s := newSandbox(t, lower, Options{SizeBytes: 8 << 20})
	script := "set -e\n"
	for _, p := range scratch {
		script += "echo ram > " + p + "; cat " + p + "\n"
	}
	script += "cat " + home + "/existing.txt; echo changed >> " + home + "/existing.txt\n" +
		"echo new > new.txt\n" +
		"echo > /dev/null; echo ok-devnull\n" +
		"if echo x > " + other + "/x; then echo WROTE-OTHER; fi\n" +
		"if echo x > /x" + tag + "; then echo WROTE-ROOT; fi\n"
	out, status := runStatus(t, s, script)
	if status != 0 || strings.Count(out, "ram\n") != len(scratch) || !strings.Contains(out, "host home") || !strings.Contains(out, "ok-devnull") {
		t.Fatalf("status %d output:\n%s", status, out)
	}
	if strings.Contains(out, "WROTE") || strings.Count(out, "Read-only file system") != 2 {
		t.Fatalf("writes outside RAM were not refused read-only:\n%s", out)
	}
	mustNotExist(t, append(scratch, other+"/x", "/x"+tag, filepath.Join(lower, "new.txt"))...)
	b, _ := os.ReadFile(filepath.Join(home, "existing.txt"))
	if string(b) != "host home\n" {
		t.Fatalf("host home file changed: %q", b)
	}
	changes, err := s.Diff()
	if err != nil || len(changes) != 1 || changes[0].Path != "new.txt" {
		t.Fatalf("project diff: %v %v", changes, err)
	}
	n, err := s.Apply(nil, "")
	if err != nil || n != 1 {
		t.Fatalf("apply: %d %v", n, err)
	}
	s.Close()

	// Discarded at Close: a fresh sandbox sees none of it.
	s2 := newSandbox(t, lower, Options{SizeBytes: 1 << 20})
	out, _ = runStatus(t, s2, "for p in "+strings.Join(scratch, " ")+"; do test -e $p && echo LEFT $p; done; cat "+home+"/existing.txt; cat new.txt")
	if strings.Contains(out, "LEFT") || out != "host home\nnew\n" {
		t.Fatalf("second sandbox sees:\n%s", out)
	}
}

// Escaped mount names and per-mount (not superblock) flags determine which
// paths must stay read-only and which directories can receive overlays.
func TestMountinfoBoundaries(t *testing.T) {
	data := strings.Join([]string{
		`1 0 8:1 / /home/owner rw,relatime - ext4 /dev/root rw`,
		`2 1 8:2 / /home/owner/space\040dir rw,nosuid shared:1 - ext4 /dev/other ro`,
		`3 1 8:3 / /home/owner/back\134slash\011tab\012line ro,nosuid - ext4 /dev/other rw`,
		`4 1 8:4 / /home/owner-old rww,nosuid - ext4 /dev/other rw`,
		`5 1 8:5 / /home/owner/space\040dir ro - ext4 /dev/other rw`,
		`6 1 8:6 / /missing-options`,
	}, "\n")
	mounts := parseMountinfo(data)
	want := []mountEntry{
		{point: "/home/owner", rw: true},
		{point: "/home/owner/space dir", rw: true},
		{point: "/home/owner/back\\slash\ttab\nline"},
		{point: "/home/owner-old"},
		{point: "/home/owner/space dir"},
	}
	if !reflect.DeepEqual(mounts, want) {
		t.Fatalf("mounts: %v, want %v", mounts, want)
	}
	below := pointsBelow(mounts, "/home/owner")
	wantBelow := []string{"/home/owner/back\\slash\ttab\nline", "/home/owner/space dir"}
	if !reflect.DeepEqual(below, wantBelow) {
		t.Fatalf("mount boundaries: %q, want %q", below, wantBelow)
	}
}

// Submount exclusion must use path boundaries, leave symlinks alone and
// tolerate a host directory disappearing between planning and mounting.
func TestHomePlanBoundariesAndRemoval(t *testing.T) {
	home := t.TempDir()
	for _, rel := range []string{"a/mount", "a/plain", "a-/mount", "a-/plain", "ab", "empty", "gone", "mounted", "project"} {
		err := os.MkdirAll(filepath.Join(home, rel), 0o755)
		if err != nil {
			t.Fatal(err)
		}
	}
	err := os.WriteFile(filepath.Join(home, "a/file"), []byte("read-only"), 0o644)
	if err != nil {
		t.Fatal(err)
	}
	err = os.Symlink("a", filepath.Join(home, "link"))
	if err != nil {
		t.Fatal(err)
	}
	err = os.Symlink("mount", filepath.Join(home, "a/link"))
	if err != nil {
		t.Fatal(err)
	}
	fd, err := openDirFD(home)
	if err != nil {
		t.Fatal(err)
	}
	defer syscall.Close(fd)
	sub := pointsBelow([]mountEntry{
		{point: home + "/mounted"},
		{point: home + "/a/mount"},
		{point: home + "/a-/mount"},
	}, home)
	plan, err := homePlan(fd, home, home+"/project", sub)
	if err != nil {
		t.Fatal(err)
	}
	want := []string{"/a/plain", "/a-/plain", "/ab", "/empty", "/gone"}
	if !reflect.DeepEqual(plan, want) {
		t.Fatalf("HOME overlays: %q, want %q", plan, want)
	}
	err = os.Remove(home + "/gone")
	if err != nil {
		t.Fatal(err)
	}
	layer := filepath.Join(t.TempDir(), "layer")
	err = homeOverlay(layer, home+"/gone", "/proc/self/fd/"+strconv.Itoa(fd)+"/gone")
	if err != nil {
		t.Fatalf("removed HOME directory: %v", err)
	}
	_, err = os.Stat(layer)
	if !errors.Is(err, fs.ErrNotExist) {
		t.Fatalf("removed directory allocated a layer: %v", err)
	}
}

func TestOpenDirDiagnostics(t *testing.T) {
	dir := t.TempDir()
	file := filepath.Join(dir, "file")
	err := os.WriteFile(file, nil, 0o644)
	if err != nil {
		t.Fatal(err)
	}
	for _, tc := range []struct {
		path   string
		prefix string
		err    error
	}{
		{filepath.Join(dir, "missing"), "stat ", syscall.ENOENT},
		{file, "open ", syscall.ENOTDIR},
	} {
		fd, _, err := openDir(tc.path)
		if fd >= 0 {
			syscall.Close(fd)
			t.Fatalf("opened %s as a directory", tc.path)
		}
		if !errors.Is(err, tc.err) || !strings.HasPrefix(err.Error(), tc.prefix+tc.path+": ") {
			t.Fatalf("%s diagnostic: %v", tc.path, err)
		}
	}
}

// The real $HOME of this host has submounts below it (on a desktop: FUSE,
// portals, ...): its directories get per-entry RAM overlays, its plain
// files stay read-only, and the submounts stay reachable read-only.
func TestHomeWithSubmounts(t *testing.T) {
	hostOnly(t)
	requireSandbox(t)
	home := homeDir()
	if home == "" {
		t.Skip("no usable $HOME")
	}
	mounts, err := readMountinfo()
	if err != nil {
		t.Fatal(err)
	}
	var sub string
	for _, p := range pointsBelow(mounts, home) {
		if isDir(p) {
			sub = p
			break
		}
	}
	if sub == "" {
		t.Skip("$HOME has no reachable submounts on this host")
	}
	dir, err := os.MkdirTemp(home, ".sting-home-test-")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { os.RemoveAll(dir) })
	lower := t.TempDir()
	s := newSandbox(t, lower, Options{SizeBytes: 8 << 20})
	tag := strconv.Itoa(os.Getpid())
	out, status := runStatus(t, s, strings.Join([]string{
		"echo ram > " + dir + "/f && cat " + dir + "/f",
		"if touch " + home + "/.sting-plain-" + tag + "; then echo WROTE-HOME-FILE; fi",
		"ls " + sub + " >/dev/null && echo listed-submount",
		"if touch " + sub + "/.sting-" + tag + "; then echo WROTE-SUBMOUNT; fi",
	}, "\n"))
	if status != 0 || !strings.Contains(out, "ram\n") || !strings.Contains(out, "listed-submount") ||
		strings.Contains(out, "WROTE") || strings.Count(out, "Read-only file system") != 2 {
		t.Fatalf("submount %s, status %d, output:\n%s", sub, status, out)
	}
	mustNotExist(t, dir+"/f", home+"/.sting-plain-"+tag, sub+"/.sting-"+tag)
}

// overlayfs cannot use a lower directory with mounts below it; New says so.
func TestProjectContainingMountsRejected(t *testing.T) {
	requireSandbox(t)
	mounts, err := readMountinfo()
	if err != nil {
		t.Fatal(err)
	}
	inside := pointsBelow(mounts, "/sys/fs")
	if len(inside) == 0 {
		t.Skip("no mounts below /sys/fs on this host")
	}
	_, err = New("/sys/fs", Options{SizeBytes: 1 << 20})
	want := "sandbox: /sys/fs contains mount points (" + inside[0] + ")"
	if err == nil || err.Error() != want {
		t.Fatalf("got %v, want %q", err, want)
	}
}

// Containment (spec/protocol.md section 9): host processes are invisible
// and cannot be signalled, the runtime directory (session socket) is an
// empty directory, and sandbox processes run with no_new_privs and no
// capabilities.
func TestContainment(t *testing.T) {
	hostOnly(t)
	requireSandbox(t)
	// On disk, outside /tmp (which the sandbox replaces anyway).
	wd, _ := os.Getwd()
	rt, err := os.MkdirTemp(wd, ".sting-rt-")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { os.RemoveAll(rt) })
	t.Setenv("XDG_RUNTIME_DIR", rt)
	os.Mkdir(filepath.Join(rt, "sting"), 0o700)
	sock := filepath.Join(rt, "sting", "default.sock")
	ln, err := net.Listen("unix", sock)
	if err != nil {
		t.Fatal(err)
	}
	defer ln.Close()
	accepted := make(chan struct{}, 1)
	go func() {
		c, err := ln.Accept()
		if err == nil {
			c.Close()
			accepted <- struct{}{}
		}
	}()
	victim := exec.Command("sleep", "100")
	err = victim.Start()
	if err != nil {
		t.Fatal(err)
	}
	defer victim.Process.Kill()
	host := strconv.Itoa(victim.Process.Pid)
	self := strconv.Itoa(os.Getpid())

	s := newSandbox(t, t.TempDir(), Options{SizeBytes: 1 << 20})
	out, status := runStatus(t, s, strings.Join([]string{
		"for p in " + host + " " + self + "; do test -e /proc/$p && echo VISIBLE $p; kill -0 $p 2>/dev/null && echo SIGNALLED $p; done",
		"echo procs: $(ls /proc | grep -c '^[0-9]')",
		"ls -A " + rt + " | grep -q . && echo RUNTIME-NOT-EMPTY",
		"stat -c 'runtime %a' " + rt,
		"python3 -c 'import socket,sys; s=socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); print(\"CONNECTED\")' " + sock + " 2>/dev/null",
		"grep -E '^(NoNewPrivs|CapInh|CapPrm|CapEff|CapBnd|CapAmb):' /proc/self/status",
		"echo pid1: $(cat /proc/1/comm)",
	}, "\n"))
	t.Logf("sandbox view:\n%s", out)
	if status != 0 {
		t.Fatalf("status %d", status)
	}
	for _, bad := range []string{"VISIBLE", "SIGNALLED", "RUNTIME-NOT-EMPTY", "CONNECTED"} {
		if strings.Contains(out, bad) {
			t.Fatalf("containment broken (%s)", bad)
		}
	}
	// init, bash, ls/grep pipeline: a handful, never the host's hundreds.
	if !strings.Contains(out, "runtime 700\n") || !strings.Contains(out, "NoNewPrivs:\t1\n") || !strings.Contains(out, "pid1: exe\n") {
		t.Fatal("missing runtime dir cover, no_new_privs or pid namespace")
	}
	for _, set := range []string{"CapInh", "CapPrm", "CapEff", "CapAmb"} {
		if !strings.Contains(out, set+":\t0000000000000000") {
			t.Fatalf("%s not empty", set)
		}
	}
	select {
	case <-accepted:
		t.Fatal("session socket accepted a connection from the sandbox")
	default:
	}
	// The victim is still alive on the host.
	if victim.Process.Signal(syscall.Signal(0)) != nil {
		t.Fatal("host process died")
	}
}

// With NoNet the sandbox has no network and no access to the host's
// abstract Unix sockets.
func TestNoNet(t *testing.T) {
	hostOnly(t)
	requireSandbox(t)
	abstract := "@sting-test-" + strconv.Itoa(os.Getpid())
	ln, err := net.Listen("unix", abstract)
	if err != nil {
		t.Fatal(err)
	}
	defer ln.Close()
	go func() {
		for {
			c, err := ln.Accept()
			if err != nil {
				return
			}
			c.Close()
		}
	}()
	probe := `import socket, sys
def try_(name, fam, addr):
    s = socket.socket(fam, socket.SOCK_STREAM)
    s.settimeout(2)
    try:
        s.connect(addr); print(name, "CONNECTED")
    except OSError as e:
        print(name, "failed", e.errno)
try_("abstract", socket.AF_UNIX, "\0" + sys.argv[1][1:])
try_("inet", socket.AF_INET, ("1.1.1.1", 53))
`
	script := "python3 -c '" + strings.ReplaceAll(probe, "'", `'\''`) + "' " + abstract + "; cat /proc/net/dev | tail -n +3 | cut -d: -f1"
	for _, noNet := range []bool{false, true} {
		s := newSandbox(t, t.TempDir(), Options{SizeBytes: 1 << 20, NoNet: noNet})
		out, _ := runStatus(t, s, script)
		t.Logf("NoNet=%v:\n%s", noNet, out)
		abstractOK := strings.Contains(out, "abstract CONNECTED")
		if noNet && (abstractOK || strings.Contains(out, "inet CONNECTED")) {
			t.Fatal("NoNet sandbox reached the host network or abstract socket")
		}
		if !noNet && !abstractOK {
			t.Fatal("control: without NoNet the abstract socket should be reachable")
		}
		if noNet && !strings.HasSuffix(out, "inet failed 101\n    lo\n") {
			t.Fatal("NoNet: want ENETUNREACH and only the (down) loopback interface")
		}
		s.Close()
	}
}
