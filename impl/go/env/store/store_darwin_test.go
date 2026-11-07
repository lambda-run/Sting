package store

import (
	"bytes"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"testing"
)

func TestDarwinDiskModesAndUnicodePaths(t *testing.T) {
	s := newTestStore(t, false)
	tree := NewTree()
	for _, mode := range []uint32{0, 0600, 0644, 04111, 04755, 02711, 01777} {
		data := fmt.Sprintf("mode %o: 界 café", mode)
		object := put(t, s, Disk, data, mode)
		file, err := openRead(s.objfd[Disk], objRel(object.Sum, mode))
		if err != nil {
			t.Fatal(err)
		}
		got, err := io.ReadAll(file)
		file.Close()
		if err != nil || string(got) != data {
			t.Fatalf("object %o: %q %v", mode, got, err)
		}
		var st syscall.Stat_t
		err = fstatat(s.objfd[Disk], objRel(object.Sum, mode), &st)
		if err != nil || uint32(st.Mode)&07777 != mode {
			t.Fatalf("mode not preserved: %o %v", st.Mode, err)
		}
		tree.Set(Entry{Type: TypeFile, Mode: mode, Size: object.Size, Sum: object.Sum,
			Path: fmt.Sprintf("space dir/界 café-%o", mode)})
	}
	id, err := s.PutManifest(tree.Manifest())
	if err != nil {
		t.Fatal(err)
	}
	path, err := s.Materialize(id, Disk)
	if err != nil {
		t.Fatal(err)
	}
	checkTree(t, s, Disk, tree.Manifest(), path)
}

func TestDarwinDiskLoadRootsProtectGC(t *testing.T) {
	s := newTestStore(t, false)
	pkg, tree := treeOf(t, s, Disk, map[string]string{"kept": "live data"})
	env := builtEnv(t, s, tree, pkg)
	garbage := put(t, s, Disk, "unreferenced garbage", 0644)
	use, err := s.Load(env)
	if err != nil {
		t.Fatal(err)
	}
	defer use.Release()
	if use.Tier != Disk || len(s.liveRoots(Disk)) == 0 {
		t.Fatal("disk load did not establish a live scratch root")
	}
	var report bytes.Buffer
	err = s.GC(&report)
	if err != nil {
		t.Fatal(err)
	}
	if !s.Resident(Disk, tree) || s.hasObject(Disk, objRel(garbage.Sum, garbage.Mode)) {
		t.Fatalf("GC did not distinguish live roots and garbage: %s", report.String())
	}
	data, err := os.ReadFile(filepath.Join(use.Path, "kept"))
	if err != nil || string(data) != "live data" {
		t.Fatalf("live tree damaged: %q %v", data, err)
	}
	use.Release()
	report.Reset()
	err = s.GC(&report)
	if err != nil {
		t.Fatal(err)
	}
	if s.Resident(Disk, tree) || len(s.liveRoots(Disk)) != 0 {
		t.Fatalf("released tree/root survived unreferenced GC: %s", report.String())
	}
}

func TestDarwinMemoryAndScratchIdentity(t *testing.T) {
	memory, err := MemTotal()
	if err != nil || memory <= 0 {
		t.Fatalf("physical memory: %d %v", memory, err)
	}
	dir := t.TempDir()
	t.Setenv("XDG_RUNTIME_DIR", dir)
	if isTmpfs(dir) {
		t.Fatal("ordinary temporary directory claimed to be RAM-only")
	}
	ram, _, _ := RAMDir(dir)
	if ram != "" {
		t.Fatalf("unsupported native RAM tier accepted: %s", ram)
	}
	start, ok := procStart(os.Getpid())
	if !ok || start == "" || !alive(tmpName("test")) {
		t.Fatal("own process incarnation is unavailable")
	}
	if alive(strconv.Itoa(os.Getpid()) + "-wrong-start-time") {
		t.Fatal("a reused/mismatched process incarnation was accepted")
	}
	// Keep the child alive with an owned pipe, not a scheduling-sensitive
	// short sleep that may finish before the identity query on a busy host.
	child := exec.Command("/bin/cat")
	input, err := child.StdinPipe()
	if err != nil {
		t.Fatal(err)
	}
	err = child.Start()
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() {
		input.Close()
		if child.ProcessState == nil {
			child.Process.Kill()
			child.Wait()
		}
	})
	pid := child.Process.Pid
	childStart, ok := procStart(pid)
	name := strconv.Itoa(pid) + "-" + childStart + "-probe"
	if !ok || !alive(name) {
		t.Fatal("live child incarnation not recognized")
	}
	input.Close()
	err = child.Wait()
	if err != nil {
		t.Fatal(err)
	}
	if alive(name) {
		t.Fatal("reaped child incarnation still considered alive")
	}
}

func TestDarwinDurabilityFailuresAreNotIgnored(t *testing.T) {
	err := fullSync(-1)
	if err == nil {
		t.Fatal("invalid file descriptor reported durable")
	}
	err = finishDirectory(-1)
	if err == nil {
		t.Fatal("invalid directory descriptor reported durable")
	}
}

func TestDarwinConcurrentDiskMaterialization(t *testing.T) {
	s := newTestStore(t, false)
	manifest, id := sampleTree(t, s, Disk)
	var wg sync.WaitGroup
	errors := make([]error, 8)
	for i := range errors {
		wg.Add(1)
		go func() {
			defer wg.Done()
			_, errors[i] = s.Materialize(id, Disk)
		}()
	}
	wg.Wait()
	for _, err := range errors {
		if err != nil {
			t.Fatal(err)
		}
	}
	checkTree(t, s, Disk, manifest, s.TreePath(Disk, id))
	entries, err := os.ReadDir(filepath.Join(s.Root(Disk), "tmp"))
	if err != nil || len(entries) != 0 {
		t.Fatalf("temporary trees leaked: %d %v", len(entries), err)
	}
}

func TestDarwinCaseCollisionsNeverOverwrite(t *testing.T) {
	s := newTestStore(t, false)
	tree := NewTree()
	tree.Set(fileEntry(t, s, Disk, "Case", "upper", 0644))
	tree.Set(fileEntry(t, s, Disk, "case", "lower", 0644))
	id, err := s.PutManifest(tree.Manifest())
	if err != nil {
		t.Fatal(err)
	}
	path, err := s.Materialize(id, Disk)
	if err != nil {
		// A case-insensitive volume cannot represent this Linux tree.
		// Reject it and remove the scratch tree, never publish a merged one.
		if s.Resident(Disk, id) {
			t.Fatal("unrepresentable tree was published")
		}
		entries, readErr := os.ReadDir(filepath.Join(s.Root(Disk), "tmp"))
		if readErr != nil || len(entries) != 0 {
			t.Fatalf("failed tree cleanup: %d %v", len(entries), readErr)
		}
		if !strings.Contains(err.Error(), "file exists") {
			t.Fatalf("unexpected materialization failure: %v", err)
		}
		return
	}
	for name, want := range map[string]string{"Case": "upper", "case": "lower"} {
		data, err := os.ReadFile(filepath.Join(path, name))
		if err != nil || string(data) != want {
			t.Fatalf("case-distinct files merged: %s %q %v", name, data, err)
		}
	}
}
