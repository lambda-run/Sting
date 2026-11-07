package store

import (
	"bytes"
	"crypto/sha256"
	"errors"
	"io/fs"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"testing"
	"time"
)

// privateShm points shmDir at a fresh directory under /dev/shm (a tmpfs)
// for the test and returns it; tests never touch the real stores.
func privateShm(t testing.TB) string {
	if !isTmpfs("/dev/shm") {
		t.Skip("/dev/shm is not a tmpfs")
	}
	d, err := os.MkdirTemp("/dev/shm", "sting-store-test-")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { forceRemove(d) })
	old := shmDir
	shmDir = d
	t.Cleanup(func() { shmDir = old })
	return d
}

// newTestStore opens a store in temporary directories ($HOME,
// $XDG_CACHE_HOME, $XDG_RUNTIME_DIR and /dev/shm all private); with ram,
// the RAM tier lives in a fresh tmpfs directory.
func newTestStore(t testing.TB, ram bool) *Store {
	t.Helper()
	t.Setenv("HOME", t.TempDir())
	cache := t.TempDir()
	t.Setenv("XDG_CACHE_HOME", cache)
	t.Cleanup(func() { forceRemove(cache) })
	var shm string
	if ram {
		shm = privateShm(t)
	}
	t.Setenv("XDG_RUNTIME_DIR", t.TempDir())
	o := Options{Store: "disk", Keep: 5, IndexTTL: 3600, RAMStoreMaxBytes: 1 << 40}
	if ram {
		d := filepath.Join(shm, "run")
		err := os.Mkdir(d, 0700)
		if err != nil {
			t.Fatal(err)
		}
		t.Setenv("XDG_RUNTIME_DIR", d)
		o.Store = "ram"
	}
	s, err := Open(o, os.Stderr)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { s.Close() })
	return s
}

func put(t testing.TB, s *Store, tier Tier, content string, mode uint32) Object {
	t.Helper()
	o, err := s.PutObject(tier, strings.NewReader(content), mode)
	if err != nil {
		t.Fatal(err)
	}
	return o
}

func fileEntry(t testing.TB, s *Store, tier Tier, path, content string, mode uint32) Entry {
	o := put(t, s, tier, content, mode)
	return Entry{Type: TypeFile, Mode: mode, Size: o.Size, Sum: o.Sum, Path: path}
}

func TestEscRoundTripAndCanonical(t *testing.T) {
	for _, bad := range []string{"%41", "%2a", "%2", "a b", "x\x7f", "%%"} {
		_, ok := unesc(bad)
		if ok {
			t.Errorf("unesc(%q) accepted", bad)
		}
	}
}

func TestManifestRules(t *testing.T) {
	sum := sha256.Sum256(nil)
	f := func(p string) Entry { return Entry{Type: TypeFile, Mode: 0644, Sum: sum, Path: p} }
	bad := []*Manifest{
		{Kind: KindPkg, Entries: []Entry{f("a"), f("a")}},
		{Kind: KindPkg, Entries: []Entry{f("/a")}},
		{Kind: KindPkg, Entries: []Entry{f("a/")}},
		{Kind: KindPkg, Entries: []Entry{f("a//b")}},
		{Kind: KindPkg, Entries: []Entry{f("a/./b")}},
		{Kind: KindPkg, Entries: []Entry{f("..")}},
		{Kind: KindPkg, Entries: []Entry{f("")}},
		{Kind: KindPkg, Entries: []Entry{{Type: TypeWhiteout, Path: "a"}}},
		{Kind: KindPkg, Entries: []Entry{{Type: TypeSymlink, Mode: 0755, Path: "a", Target: "b"}}},
		{Kind: KindPkg, Entries: []Entry{{Type: TypeSymlink, Mode: 0777, Path: "a"}}},
		{Kind: KindPkg, Entries: []Entry{{Type: 'x', Path: "a"}}},
		{Kind: KindTree, Entries: []Entry{f("a/b")}},
		{Kind: KindTree, Meta: []Meta{{Key: "x"}}},
		{Kind: KindLayer, Meta: []Meta{{Key: "kind", Fields: []string{"commit"}}}},
		{Kind: KindLayer, Meta: []Meta{{Key: "kind", Fields: []string{"other"}}, {Key: "base", Fields: []string{ID(nil)}}}},
		{Kind: KindLayer, Meta: []Meta{{Key: "kind", Fields: []string{"commit"}}, {Key: "base", Fields: []string{ID(nil)}}}, Entries: []Entry{{Type: TypeWhiteout, Mode: 0644, Path: "a"}}},
		{Kind: "env"},
		{Kind: KindPkg, Meta: []Meta{{Key: "a b"}}},
	}
	for i, m := range bad {
		_, err := m.Encode()
		if err == nil {
			t.Errorf("case %d encoded", i)
		}
	}
	m := &Manifest{Kind: KindPkg, Entries: []Entry{f("b"), f("a/c"), f("a")}}
	text, err := m.Encode()
	if err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(string(text), " a\n") || strings.Index(string(text), " a\n") > strings.Index(string(text), " a/c\n") {
		t.Errorf("not sorted:\n%s", text)
	}
	for _, noncanon := range []string{
		"sting-pkg-v1\n\nf 0644 0 " + ID(nil) + " a%41\n",
		"sting-pkg-v1\n\nf 0644 00 " + ID(nil) + " a\n",
		"sting-pkg-v1\n\nf 0644 0 " + strings.ToUpper(ID(nil)) + " a\n",
		"sting-pkg-v1\n\nf 644 0 " + ID(nil) + " a\n",
		"sting-pkg-v1\n\nf 0644 0 " + ID(nil) + " b\nf 0644 0 " + ID(nil) + " a\n",
		"sting-pkg-v1\nf 0644 0 " + ID(nil) + " a\n",
		"sting-pkg-v1\n\nd 0755 - - a",
		"sting-pkg-v1\n\nd 0755 - - a extra\n",
		"sting-tree-v1\n\nd 0755 - - a/b\n",
	} {
		_, err := ParseManifest([]byte(noncanon))
		if err == nil {
			t.Errorf("parsed %q", noncanon)
		}
	}
}

func TestEnvText(t *testing.T) {
	e := &Env{Arch: "x86_64", Alpine: "v3.24", Mirror: "m", World: []string{"bash"}, Layer: ID([]byte("l")), Tree: ID([]byte("t"))}
	text, err := e.Encode()
	if err != nil {
		t.Fatal(err)
	}
	want := "sting-env-v1\narch x86_64\nalpine v3.24\nmirror m\nworld bash\nscripts false\nlayer " + e.Layer + "\ntree " + e.Tree + "\n"
	if string(text) != want {
		t.Fatalf("got %q", text)
	}
	if e.BuildKey() != ID([]byte("sting-env-v1\narch x86_64\nalpine v3.24\nmirror m\nworld bash\nscripts false\n")) {
		t.Error("build key")
	}
	back, err := ParseEnv(text)
	if err != nil || back.Tree != e.Tree || back.World[0] != "bash" {
		t.Fatalf("parse: %v %+v", err, back)
	}
	for _, bad := range []string{
		strings.Replace(want, "arch x86_64\nalpine v3.24\n", "alpine v3.24\narch x86_64\n", 1),
		"sting-env-v1\nparent " + e.Layer + "\narch x\nlayer " + e.Layer + "\ntree " + e.Tree + "\n",
		strings.TrimSuffix(want, "\n"),
		"sting-env-v1\nlayer " + e.Layer + "\n",
	} {
		_, err := ParseEnv([]byte(bad))
		if err == nil {
			t.Errorf("parsed %q", bad)
		}
	}
}

func TestTreeOps(t *testing.T) {
	tr := NewTree()
	tr.Set(Entry{Type: TypeFile, Mode: 0644, Path: "a/b/c"})
	if tr.Len() != 3 {
		t.Fatalf("len %d", tr.Len())
	}
	e, ok := tr.Get("a/b")
	if !ok || e.Type != TypeDir || e.Mode != 0755 {
		t.Fatalf("ancestor %+v", e)
	}
	tr.Set(Entry{Type: TypeFile, Mode: 0600, Path: "a/b"})
	_, ok = tr.Get("a/b/c")
	if ok || tr.Len() != 2 {
		t.Fatal("subtree survived a type change")
	}
	tr.Remove("a")
	if tr.Len() != 0 {
		t.Fatal("remove")
	}
	x := &Manifest{Kind: KindTree, Entries: []Entry{{Type: TypeDir, Mode: 0755, Path: "d"}, {Type: TypeFile, Mode: 0644, Size: 1, Path: "d/f"}, {Type: TypeFile, Mode: 0644, Path: "g"}}}
	y := &Manifest{Kind: KindTree, Entries: []Entry{{Type: TypeDir, Mode: 0755, Path: "d"}, {Type: TypeFile, Mode: 0644, Size: 2, Path: "d/f"}, {Type: TypeSymlink, Mode: 0777, Path: "h", Target: "g"}}}
	got := DiffTrees(x, y)
	want := []Change{{'M', "d/f"}, {'D', "g"}, {'A', "h"}}
	if len(got) != len(want) {
		t.Fatalf("%v", got)
	}
	for i := range want {
		if got[i] != want[i] {
			t.Fatalf("%v", got)
		}
	}
}

func TestTierLocations(t *testing.T) {
	t.Setenv("HOME", "/home/u")
	t.Setenv("XDG_CACHE_HOME", "rel")
	d, err := DiskDir()
	if err != nil || d != "/home/u/.cache/sting/store" {
		t.Errorf("%q %v", d, err)
	}
	t.Setenv("XDG_CACHE_HOME", "/c")
	d, _ = DiskDir()
	if d != "/c/sting/store" {
		t.Errorf("%q", d)
	}
	t.Setenv("XDG_CACHE_HOME", "")
	t.Setenv("HOME", "")
	_, err = DiskDir()
	if err == nil || err.Error() != "$HOME is not set" {
		t.Errorf("%v", err)
	}
	file := filepath.Join(t.TempDir(), "f")
	os.WriteFile(file, nil, 0600)
	disk := "/c/sting/store"
	for env, why := range map[string]string{"": "is not set", "rel/x": "is not absolute", file: "is not a directory", "/nonexistent-x": "is not a directory"} {
		t.Setenv("XDG_RUNTIME_DIR", env)
		_, whyRun, _ := RAMDir(disk)
		if whyRun != why {
			t.Errorf("%q: %q", env, whyRun)
		}
	}
	run := privateShm(t)
	t.Setenv("XDG_RUNTIME_DIR", run)
	got, _, _ := RAMDir(disk)
	if got != filepath.Join(run, "sting", "d4252403a6618324") {
		t.Errorf("%q", got)
	}
	other, _, _ := RAMDir("/other/sting/store")
	if other == got {
		t.Error("two disk tiers share a RAM tier")
	}
	dir := t.TempDir()
	if !isTmpfs(dir) {
		t.Setenv("XDG_RUNTIME_DIR", dir)
		_, whyRun, _ := RAMDir(disk)
		if whyRun != "is not a tmpfs" {
			t.Errorf("%q", whyRun)
		}
		// The /dev/shm fallback, on private directories.
		shm := privateShm(t)
		got, whyRun, whyShm := RAMDir(disk)
		want := filepath.Join(shm, "sting-"+strconv.Itoa(os.Geteuid()), "d4252403a6618324")
		if got != want || whyRun != "is not a tmpfs" || whyShm != "" {
			t.Errorf("%q %q %q", got, whyRun, whyShm)
		}
		os.Chmod(filepath.Dir(want), 0755)
		got, _, whyShm = RAMDir(disk)
		if got != "" || whyShm != "is not usable" {
			t.Errorf("%q %q", got, whyShm)
		}
		shmDir = dir
		got, _, whyShm = RAMDir(disk)
		if got != "" || whyShm != "is not a tmpfs" {
			t.Errorf("%q %q", got, whyShm)
		}
		t.Setenv("XDG_CACHE_HOME", t.TempDir())
		t.Setenv("XDG_RUNTIME_DIR", "")
		var warn bytes.Buffer
		// The diagnostic is once per process; repeated test rounds share it.
		noticeOnce = sync.Once{}
		s, err := Open(Options{Store: "ram", RAMStoreMaxPercent: 25}, &warn)
		if err != nil || s.HasRAM() {
			t.Fatalf("%v", err)
		}
		s.Close()
		if warn.String() != "sting: env: no tmpfs for the RAM store ($XDG_RUNTIME_DIR is not set, /dev/shm is not a tmpfs); using the disk store\n" {
			t.Errorf("%q", warn.String())
		}
	}
}

func TestPutObject(t *testing.T) {
	s := newTestStore(t, true)
	big := strings.Repeat("0123456789abcdef", 20000)
	for _, c := range []struct {
		content string
		mode    uint32
	}{{"hello", 0644}, {"", 0600}, {big, 04755}, {big, 0644}, {"x", 02711}, {"y", 01777}, {"unreadable", 04111}, {"none", 0}} {
		o := put(t, s, RAM, c.content, c.mode)
		if !o.New || o.Size != int64(len(c.content)) || o.Sum != sha256.Sum256([]byte(c.content)) {
			t.Fatalf("%+v", o)
		}
		again := put(t, s, RAM, c.content, c.mode)
		if again.New || again.Sum != o.Sum {
			t.Fatalf("second put %+v", again)
		}
		var st syscall.Stat_t
		p := s.ObjectPath(RAM, o.Sum, c.mode)
		err := syscall.Lstat(p, &st)
		if err != nil || uint32(st.Mode)&07777 != c.mode {
			t.Fatalf("%s: mode %o %v", p, st.Mode&07777, err)
		}
		if !strings.HasSuffix(p, "-"+string(appendMode(nil, c.mode))) || filepath.Base(filepath.Dir(p)) != ObjectName(o.Sum, c.mode)[:2] {
			t.Fatalf("name %s", p)
		}
	}
	n, _, err := s.Flush()
	if err != nil || n != 8 {
		t.Fatalf("write-behind %d %v", n, err)
	}
	for _, c := range []string{"hello", big} {
		_, ok := s.HasObject(sha256.Sum256([]byte(c)), 0644)
		if !ok || !s.hasObject(Disk, objRel(sha256.Sum256([]byte(c)), 0644)) {
			t.Fatal("not persisted")
		}
	}
	_, err = s.PutObject(RAM, strings.NewReader("x"), 010000)
	if err == nil {
		t.Fatal("mode accepted")
	}
}

func TestPutObjectConcurrent(t *testing.T) {
	s := newTestStore(t, false)
	for _, content := range []string{"small", strings.Repeat("z", 300000)} {
		var wg sync.WaitGroup
		var mu sync.Mutex
		created := 0
		for range 16 {
			wg.Add(1)
			go func() {
				defer wg.Done()
				o := put(t, s, Disk, content, 0644)
				mu.Lock()
				if o.New {
					created++
				}
				mu.Unlock()
			}()
		}
		wg.Wait()
		if created != 1 {
			t.Fatalf("%d writers created the object", created)
		}
	}
	ents, _ := os.ReadDir(filepath.Join(s.Root(Disk), "tmp"))
	if len(ents) != 0 {
		t.Fatalf("tmp/ not empty: %d", len(ents))
	}
}

func TestRenameNoReplace(t *testing.T) {
	d := t.TempDir()
	a, b := filepath.Join(d, "a"), filepath.Join(d, "b")
	os.WriteFile(a, []byte("A"), 0644)
	os.WriteFile(b, []byte("B"), 0644)
	err := renameNoReplace(atCwd, a, atCwd, b)
	if !errors.Is(err, syscall.EEXIST) {
		t.Fatalf("%v", err)
	}
	got, _ := os.ReadFile(b)
	if string(got) != "B" {
		t.Fatal("replaced")
	}
	err = renameNoReplace(atCwd, a, atCwd, filepath.Join(d, "c"))
	if err != nil {
		t.Fatal(err)
	}
}

// sampleTree publishes a tree with every kind of entry and mode.
func sampleTree(t testing.TB, s *Store, tier Tier) (*Manifest, string) {
	tr := NewTree()
	tr.Set(Entry{Type: TypeDir, Mode: 0555, Path: "ro"})
	tr.Set(fileEntry(t, s, tier, "ro/file", "read only dir", 0444))
	tr.Set(Entry{Type: TypeDir, Mode: 0700, Path: "root"})
	tr.Set(Entry{Type: TypeDir, Mode: 02755, Path: "sg"})
	tr.Set(Entry{Type: TypeDir, Mode: 01777, Path: "tmp"})
	tr.Set(fileEntry(t, s, tier, "usr/bin/su", "setuid", 04755))
	tr.Set(fileEntry(t, s, tier, "usr/bin/same", "setuid", 04755))
	tr.Set(fileEntry(t, s, tier, "usr/bin/sudo", "execute only", 04111))
	tr.Set(fileEntry(t, s, tier, "noread/x/hidden", "in an unlistable dir", 0644))
	tr.Set(fileEntry(t, s, tier, "usr/share/a b%", "", 0644))
	tr.Set(Entry{Type: TypeSymlink, Mode: 0777, Path: "bin", Target: "usr/bin"})
	tr.Set(Entry{Type: TypeDir, Mode: 0311, Path: "noread/x"})
	tr.Set(Entry{Type: TypeDir, Mode: 0, Path: "zero"})
	for i := range 50 {
		tr.Set(fileEntry(t, s, tier, "many/d"+string(rune('a'+i%5))+"/f"+string(rune('A'+i)), strings.Repeat("q", i), 0644))
	}
	m := tr.Manifest()
	id, err := s.PutManifest(m)
	if err != nil {
		t.Fatal(err)
	}
	return m, id
}

func checkTree(t *testing.T, s *Store, tier Tier, m *Manifest, path string) {
	t.Helper()
	var st syscall.Stat_t
	syscall.Lstat(path, &st)
	if st.Mode&07777 != 0755 {
		t.Errorf("root mode %o", st.Mode&07777)
	}
	n, err := filepath.Glob(filepath.Join(path, "*"))
	if err != nil || len(n) == 0 {
		t.Fatal("empty tree")
	}
	for i := range m.Entries {
		e := &m.Entries[i]
		if !s.entryMatches(tier, path, e, statOf(path, e.Path)) {
			t.Errorf("%s differs", e.Path)
		}
		if e.Type == TypeFile {
			var ost syscall.Stat_t
			syscall.Lstat(s.ObjectPath(tier, e.Sum, e.Mode), &ost)
			if ost.Ino != statOf(path, e.Path).Ino {
				t.Errorf("%s is not a hardlink of its object", e.Path)
			}
		}
	}
	if len(s.verifyTree(tier, filepath.Base(path))) != 0 {
		t.Errorf("verifyTree: %v", s.verifyTree(tier, filepath.Base(path)))
	}
}

func statOf(root, p string) *syscall.Stat_t {
	var st syscall.Stat_t
	syscall.Lstat(filepath.Join(root, p), &st)
	return &st
}

func TestMaterialize(t *testing.T) {
	for _, tier := range []Tier{RAM, Disk} {
		t.Run(tier.String(), func(t *testing.T) {
			s := newTestStore(t, tier == RAM)
			m, id := sampleTree(t, s, tier)
			path, err := s.Materialize(id, tier)
			if err != nil {
				t.Fatal(err)
			}
			if path != s.TreePath(tier, id) {
				t.Fatal(path)
			}
			checkTree(t, s, tier, m, path)
			again, err := s.Materialize(id, tier)
			if err != nil || again != path {
				t.Fatal(err)
			}
		})
	}
}

func TestMaterializeConcurrent(t *testing.T) {
	s := newTestStore(t, true)
	m, id := sampleTree(t, s, RAM)
	var wg sync.WaitGroup
	errs := make([]error, 8)
	for i := range errs {
		wg.Add(1)
		go func() {
			defer wg.Done()
			tmp := s.TempPath(RAM, "tree")
			os.Mkdir(tmp, 0700)
			err := Farm(m, s.objfd[RAM], tmp)
			if err == nil {
				err = renameNoReplace(atCwd, tmp, atCwd, s.TreePath(RAM, id))
				if errors.Is(err, syscall.EEXIST) {
					_, err = forceRemove(tmp)
				}
			}
			errs[i] = err
		}()
	}
	wg.Wait()
	for _, err := range errs {
		if err != nil {
			t.Fatal(err)
		}
	}
	checkTree(t, s, RAM, m, s.TreePath(RAM, id))
	ents, _ := os.ReadDir(filepath.Join(s.Root(RAM), "tmp"))
	if len(ents) != 0 {
		t.Fatalf("tmp/ not empty: %d", len(ents))
	}
	// Materialize itself from several goroutines on a fresh tree.
	forceRemove(s.TreePath(RAM, id))
	for i := range errs {
		wg.Add(1)
		go func() {
			defer wg.Done()
			_, errs[i] = s.Materialize(id, RAM)
		}()
	}
	wg.Wait()
	for _, err := range errs {
		if err != nil {
			t.Fatal(err)
		}
	}
	checkTree(t, s, RAM, m, s.TreePath(RAM, id))
}

func TestMaterializeMissingObject(t *testing.T) {
	s := newTestStore(t, false)
	tr := NewTree()
	tr.Set(Entry{Type: TypeFile, Mode: 0644, Sum: sha256.Sum256([]byte("absent")), Size: 6, Path: "a/x"})
	id, err := s.PutManifest(tr.Manifest())
	if err != nil {
		t.Fatal(err)
	}
	_, err = s.Materialize(id, Disk)
	want := "object " + ObjectName(sha256.Sum256([]byte("absent")), 0644) + " is missing"
	if err == nil || err.Error() != want {
		t.Fatalf("%v", err)
	}
	if s.Resident(Disk, id) {
		t.Fatal("partial tree published")
	}
}

func TestCopyAt(t *testing.T) {
	s := newTestStore(t, false)
	o := put(t, s, Disk, "copied", 04750)
	d := t.TempDir()
	dfd, _ := syscall.Open(d, syscall.O_RDONLY|syscall.O_DIRECTORY, 0)
	defer syscall.Close(dfd)
	err := copyAt(s.objfd[Disk], objRel(o.Sum, o.Mode), dfd, "c", o.Mode)
	if err != nil {
		t.Fatal(err)
	}
	b, _ := os.ReadFile(filepath.Join(d, "c"))
	st := statOf(d, "c")
	if string(b) != "copied" || st.Mode&07777 != 04750 || st.Nlink != 1 {
		t.Fatalf("%q %o", b, st.Mode&07777)
	}
}

// builtEnv publishes an env with the given tree and package manifests.
func builtEnv(t testing.TB, s *Store, tree string, pkgs ...string) string {
	e := &Env{Arch: "x86_64", Alpine: "v3.24", Mirror: "m", World: []string{"bash"}, Layer: emptyLayer(t, s, tree), Tree: tree}
	for _, p := range pkgs {
		e.Pkgs = append(e.Pkgs, PkgRef{ID: p, Label: "p-" + p[:4]})
	}
	id, err := s.PutEnv(e)
	if err != nil {
		t.Fatal(err)
	}
	return id
}

func emptyLayer(t testing.TB, s *Store, base string) string {
	id, err := s.PutManifest(&Manifest{Kind: KindLayer, Meta: []Meta{{Key: "kind", Fields: []string{"scripts"}}, {Key: "base", Fields: []string{base}}}})
	if err != nil {
		t.Fatal(err)
	}
	return id
}

// treeOf publishes a package manifest and the tree of its files.
func treeOf(t testing.TB, s *Store, tier Tier, files map[string]string) (pkg, tree string) {
	p := &Manifest{Kind: KindPkg, Meta: []Meta{{Key: "source", Fields: []string{"test"}}}}
	for path, c := range files {
		p.Entries = append(p.Entries, fileEntry(t, s, tier, path, c, 0644))
	}
	pkg, err := s.PutManifest(p)
	if err != nil {
		t.Fatal(err)
	}
	tr := NewTree()
	tr.Apply(p)
	tree, err = s.PutManifest(tr.Manifest())
	if err != nil {
		t.Fatal(err)
	}
	return pkg, tree
}

func TestMakeRoom(t *testing.T) {
	s := newTestStore(t, true)
	big := func(c byte) string { return strings.Repeat(string(c), 256<<10) }
	p1, t1 := treeOf(t, s, RAM, map[string]string{"one/x": big('1')})
	p2, t2 := treeOf(t, s, RAM, map[string]string{"two/x": big('2')})
	e1, e2 := builtEnv(t, s, t1, p1), builtEnv(t, s, t2, p2)
	_, _, err := s.Flush()
	if err != nil {
		t.Fatal(err)
	}
	for _, id := range []string{t1, t2} {
		_, err := s.Materialize(id, RAM)
		if err != nil {
			t.Fatal(err)
		}
	}
	old := time.Now().Add(-time.Hour)
	os.Chtimes(s.TreePath(RAM, t1), old, old)
	u := s.usage()
	s.ramMax = u + 100<<10 // room for less than one more 256 KiB object
	fits, err := s.MakeRoom(200 << 10)
	if err != nil || !fits {
		t.Fatalf("fits %v %v", fits, err)
	}
	if s.Resident(RAM, t1) || !s.Resident(RAM, t2) {
		t.Fatal("did not evict the least recently used tree")
	}
	sum1 := sha256.Sum256([]byte(big('1')))
	if s.hasObject(RAM, objRel(sum1, 0644)) || !s.hasObject(Disk, objRel(sum1, 0644)) {
		t.Fatal("single-link RAM object with a disk copy kept")
	}
	// A live root protects its tree.
	u2, err := s.Load(e2)
	if err != nil || u2.Tier != RAM {
		t.Fatalf("%v %+v", err, u2)
	}
	fits, err = s.MakeRoom(1 << 30)
	if err != nil || fits {
		t.Fatalf("fits %v %v", fits, err)
	}
	if !s.Resident(RAM, t2) {
		t.Fatal("evicted a tree held by a live root")
	}
	u2.Release()
	// Load of e1 now copies its object back from the disk tier.
	s.ramMax = 1 << 40
	u1, err := s.Load(e1)
	if err != nil || u1.Tier != RAM || !s.hasObject(RAM, objRel(sum1, 0644)) {
		t.Fatalf("%v %+v", err, u1)
	}
	u1.Release()
	// Without room the tree is materialized in the disk tier.
	forceRemove(s.TreePath(RAM, t1))
	s.ramMax = 0
	u1, err = s.Load(e1)
	if err != nil || u1.Tier != Disk || u1.Path != s.TreePath(Disk, t1) {
		t.Fatalf("%v %+v", err, u1)
	}
	u1.Release()
}

func TestLoadRootsAndRefetch(t *testing.T) {
	s := newTestStore(t, true)
	pkg, tree := treeOf(t, s, RAM, map[string]string{"etc/a": "A", "etc/b": "B"})
	env := builtEnv(t, s, tree, pkg)
	s.Flush()
	u, err := s.Load(env)
	if err != nil {
		t.Fatal(err)
	}
	root := s.rootPath(RAM, env)
	_, err = os.Stat(root)
	if err != nil || len(s.liveRoots(RAM)) != 1 {
		t.Fatalf("root %v", err)
	}
	u2, _ := s.Load(env)
	u.Release()
	u.Release()
	_, err = os.Stat(root)
	if err != nil {
		t.Fatal("root removed while still used")
	}
	u2.Release()
	_, err = os.Stat(root)
	if !errors.Is(err, fs.ErrNotExist) {
		t.Fatal("root kept")
	}
	// Objects gone from both tiers come back through the source.
	forceRemove(s.TreePath(RAM, tree))
	sumA := sha256.Sum256([]byte("A"))
	for _, tier := range []Tier{RAM, Disk} {
		os.Remove(s.ObjectPath(tier, sumA, 0644))
	}
	called := 0
	var gotEnv *Env
	RegisterSource("test", func(st *Store, tier Tier, e *Env, m *Manifest) error {
		called++
		gotEnv = e
		_, err := st.PutObject(tier, strings.NewReader("A"), 0644)
		return err
	})
	defer RegisterSource("test", nil)
	u, err = s.Load(env)
	if err != nil || called != 1 || gotEnv == nil || gotEnv.Tree != tree {
		t.Fatalf("%v called %d env %+v", err, called, gotEnv)
	}
	u.Release()
	// An object only a layer references cannot be re-fetched.
	layer := &Manifest{Kind: KindLayer, Meta: []Meta{{Key: "kind", Fields: []string{"commit"}}, {Key: "base", Fields: []string{tree}}},
		Entries: []Entry{{Type: TypeFile, Mode: 0600, Size: 2, Sum: sha256.Sum256([]byte("LL")), Path: "etc/c"}}}
	tm, _ := s.TreeManifest(tree)
	tr, _ := TreeFromManifest(tm)
	tr.Apply(layer)
	tree2, _ := s.PutManifest(tr.Manifest())
	layerID, _ := s.PutManifest(layer)
	env2, _ := s.PutEnv(&Env{Parent: env, Layer: layerID, Tree: tree2})
	_, err = s.Load(env2)
	want := "object " + ObjectName(sha256.Sum256([]byte("LL")), 0600) + " is missing (needed by env " + env2 + ")"
	if err == nil || err.Error() != want {
		t.Fatalf("%v", err)
	}
	if len(s.liveRoots(RAM))+len(s.liveRoots(Disk)) != 0 {
		t.Fatal("failed load kept a root")
	}
}

func TestRefsAndRollback(t *testing.T) {
	s := newTestStore(t, false)
	var ids []string
	for _, c := range []string{"a", "b", "c"} {
		pkg, tree := treeOf(t, s, Disk, map[string]string{c: c})
		ids = append(ids, builtEnv(t, s, tree, pkg))
	}
	a, b, c := ids[0], ids[1], ids[2]
	step := func(id string, wantGen int, wantChanged bool) {
		t.Helper()
		g, ch, err := s.UpdateRef("default", id, "build")
		if err != nil || g != wantGen || ch != wantChanged {
			t.Fatalf("%d %v %v", g, ch, err)
		}
	}
	step(a, 1, true)
	step(a, 1, false)
	step(b, 2, true)
	step(c, 3, true)
	n, id, err := s.Rollback("default")
	if err != nil || n != 2 || id != b {
		t.Fatalf("%d %s %v", n, id, err)
	}
	cur, _, _ := s.Ref("default")
	if cur != b {
		t.Fatal("ref not moved")
	}
	n, id, _ = s.Rollback("default")
	if n != 1 || id != a {
		t.Fatalf("%d %s", n, id)
	}
	_, _, err = s.Rollback("default")
	if err == nil || err.Error() != "default has no generation before 1" {
		t.Fatalf("%v", err)
	}
	step(c, 4, true)
	gs, _ := s.Generations("default")
	reasons := []string{"build", "build", "build", "rollback", "rollback", "build"}
	ns := []int{1, 2, 3, 2, 1, 4}
	want := []string{a, b, c, b, a, c}
	if len(gs) != 6 {
		t.Fatalf("%+v", gs)
	}
	for i, g := range gs {
		if g.N != ns[i] || g.EnvID != want[i] || g.Reason != reasons[i] || g.Time < time.Now().Unix()-60 {
			t.Fatalf("line %d: %+v", i, g)
		}
	}
	_, _, err = s.Rollback("nothere")
	if err == nil || err.Error() != `no environment named "nothere"` {
		t.Fatalf("%v", err)
	}
	_, _, err = s.UpdateRef("bad name", a, "build")
	if err == nil || err.Error() != `"bad name" is not a valid environment name` {
		t.Fatalf("%v", err)
	}
	refs, _ := s.Refs()
	if len(refs) != 1 || refs[0] != "default" {
		t.Fatalf("%v", refs)
	}
	// The target (generation 3, env c) was swept: no change, no log line.
	step(b, 5, true)
	os.Remove(filepath.Join(s.Root(Disk), "envs", c))
	_, _, err = s.Rollback("default")
	if err == nil || err.Error() != "env "+c+" is missing" {
		t.Fatalf("%v", err)
	}
	cur, _, _ = s.Ref("default")
	gs, _ = s.Generations("default")
	if cur != b || len(gs) != 7 {
		t.Fatalf("ref %s, %d log lines", cur, len(gs))
	}
}

func TestLoadTreeAndRoots(t *testing.T) {
	s := newTestStore(t, true)
	_, tree := treeOf(t, s, RAM, map[string]string{"r/x": "result"})
	u, err := s.LoadTree(tree)
	if err != nil || u.Tier != RAM || u.Env != nil || u.Path != s.TreePath(RAM, tree) {
		t.Fatalf("%v %+v", err, u)
	}
	root := filepath.Join(s.Root(RAM), "roots", self()+"-tree-"+tree)
	if !fileExists(root) {
		t.Fatal("no tree root")
	}
	roots := s.liveRoots(RAM)
	if len(roots) != 1 || roots[0].Tree != tree || !s.heldTrees(RAM)[tree] {
		t.Fatalf("%+v", roots)
	}
	// gc keeps a tree held only by a live tree root, with its objects.
	var out bytes.Buffer
	err = s.GC(&out)
	if err != nil || !s.Resident(RAM, tree) || !s.hasObject(RAM, objRel(sha256.Sum256([]byte("result")), 0644)) {
		t.Fatalf("%v\n%s", err, out.String())
	}
	u.Release()
	if fileExists(root) {
		t.Fatal("tree root kept")
	}
	out.Reset()
	s.GC(&out)
	if s.Resident(RAM, tree) || fileExists(filepath.Join(s.Root(Disk), "trees", tree+".manifest")) {
		t.Fatalf("unheld tree kept:\n%s", out.String())
	}
	_, err = s.LoadTree("nope")
	if err == nil {
		t.Fatal("invalid tree id")
	}
}

func TestGCDiskStoreHonoursRAMRoots(t *testing.T) {
	s := newTestStore(t, true)
	pkg, tree := treeOf(t, s, RAM, map[string]string{"k": "kept"})
	env := builtEnv(t, s, tree, pkg)
	s.Flush()
	u, err := s.Load(env)
	if err != nil || u.Tier != RAM {
		t.Fatalf("%v %+v", err, u)
	}
	defer u.Release()
	// Another process with env.store = "disk" on the same disk tier.
	d, err := Open(Options{Store: "disk", Keep: 5, IndexTTL: 3600}, os.Stderr)
	if err != nil || d.HasRAM() {
		t.Fatalf("%v", err)
	}
	defer d.Close()
	var out bytes.Buffer
	err = d.GC(&out)
	if err != nil {
		t.Fatal(err)
	}
	if out.String() != "disk: removed 0 envs, 0 manifests, 0 trees, 0 objects, 0 B freed\n" {
		t.Fatalf("%q", out.String())
	}
	_, err = d.Env(env)
	if err != nil {
		t.Fatal("env held by a RAM-tier root swept")
	}
}

func TestDiskUsageCountsInodesOnce(t *testing.T) {
	s := newTestStore(t, false)
	big := strings.Repeat("x", 1<<20)
	_, tree := treeOf(t, s, Disk, map[string]string{"a": big, "b": big})
	before := s.DiskUsage()
	_, err := s.Materialize(tree, Disk)
	if err != nil {
		t.Fatal(err)
	}
	after := s.DiskUsage()
	// The farm adds directories, not another copy of the 1 MiB object.
	if before < 1<<20 || after-before >= 1<<20 {
		t.Fatalf("%d -> %d", before, after)
	}
}

func TestResolve(t *testing.T) {
	s := newTestStore(t, false)
	_, tree := treeOf(t, s, Disk, map[string]string{"x": "x"})
	var ids []string
	for i := range 40 {
		e := &Env{Arch: "x86_64", Alpine: "v3.24", Mirror: "m", World: []string{string(rune('a' + i))}, Layer: tree, Tree: tree}
		id, _ := s.PutEnv(e)
		ids = append(ids, id)
	}
	s.UpdateRef("default", ids[0], "build")
	got, err := s.Resolve("")
	if err != nil || got != ids[0] {
		t.Fatal(err)
	}
	got, err = s.Resolve(ids[3][:8])
	if err != nil && strings.Contains(err.Error(), "several") {
		got, err = s.Resolve(ids[3][:12])
	}
	if err != nil || got != ids[3] {
		t.Fatalf("%v", err)
	}
	_, err = s.Resolve(ids[3][:7])
	if err == nil || err.Error() != `no environment named "`+ids[3][:7]+`"` {
		t.Fatalf("%v", err)
	}
	_, err = s.Resolve("nothere")
	if err == nil || err.Error() != `no environment named "nothere"` {
		t.Fatalf("%v", err)
	}
	// Find two ids sharing their first 8 hex digits is unlikely; check the
	// ambiguity rule with a shared shorter prefix extended to 8 by a ref
	// that does not exist: make ids collide by prefix search over 1 digit.
	byFirst := map[byte][]string{}
	for _, id := range ids {
		byFirst[id[0]] = append(byFirst[id[0]], id)
	}
	for _, group := range byFirst {
		if len(group) > 1 {
			p := commonPrefix(group[0], group[1])
			if len(p) >= 8 {
				_, err = s.Resolve(p)
				if err == nil || err.Error() != `"`+p+`" matches several environments` {
					t.Fatalf("%v", err)
				}
			}
		}
	}
}

func commonPrefix(a, b string) string {
	i := 0
	for i < len(a) && i < len(b) && a[i] == b[i] {
		i++
	}
	return a[:i]
}

func TestResolveAmbiguous(t *testing.T) {
	s := newTestStore(t, false)
	// Two env files whose names share 10 hex digits (the names need not be
	// real ids of their texts for the prefix rule).
	p := "0123456789"
	for _, rest := range []string{strings.Repeat("a", 54), strings.Repeat("b", 54)} {
		os.WriteFile(filepath.Join(s.Root(Disk), "envs", p+rest), nil, 0644)
	}
	_, err := s.Resolve(p)
	if err == nil || err.Error() != `"0123456789" matches several environments` {
		t.Fatalf("%v", err)
	}
	got, err := s.Resolve(p + "a")
	if err != nil || got != p+strings.Repeat("a", 54) {
		t.Fatalf("%v", err)
	}
}

func TestGC(t *testing.T) {
	s := newTestStore(t, true)
	s.opts.Keep = 1
	p1, t1 := treeOf(t, s, RAM, map[string]string{"one": "1"})
	p2, t2 := treeOf(t, s, RAM, map[string]string{"two": "2"})
	p3, t3 := treeOf(t, s, RAM, map[string]string{"three": "3"})
	p4, t4 := treeOf(t, s, RAM, map[string]string{"four": "4", "shared": "1"})
	e1, e3, e4 := builtEnv(t, s, t1, p1), builtEnv(t, s, t3, p3), builtEnv(t, s, t4, p4)
	layer := &Manifest{Kind: KindLayer, Meta: []Meta{{Key: "kind", Fields: []string{"commit"}}, {Key: "base", Fields: []string{t1}}}}
	lid, _ := s.PutManifest(layer)
	e2, _ := s.PutEnv(&Env{Parent: e1, Layer: lid, Tree: t2})
	_ = p2
	s.SetKey("build-"+ID([]byte("k4")), e4)
	s.SetKey("apk-"+ID([]byte("k1"))[:40], p1)
	s.UpdateRef("default", e4, "build") // gen 1: dropped with keep = 1
	s.UpdateRef("default", e3, "build") // gen 2: current
	s.UpdateRef("other", e2, "commit a")
	s.Flush()
	for _, id := range []string{t1, t2, t3, t4} {
		s.Materialize(id, RAM)
	}
	// PID 1 can really have starttime 1 in a freshly booted VM. Use our
	// own PID with a guaranteed mismatched incarnation instead.
	dead := self() + "0-"
	os.WriteFile(filepath.Join(s.Root(Disk), "tmp", dead+"0000000000000000-dead"), []byte("x"), 0644)
	os.WriteFile(filepath.Join(s.Root(RAM), "roots", dead+e4), nil, 0644)
	logPath := s.TempPath(Disk, "log")
	os.WriteFile(logPath, []byte("log"), 0644)
	s.PublishLog(e4, logPath)
	var out bytes.Buffer
	err := s.GC(&out)
	if err != nil {
		t.Fatal(err)
	}
	re := regexp.MustCompile(`^disk: removed 1 envs, 4 manifests, 0 trees, 1 objects, [0-9.]+ (B|KiB|MiB) freed\nram: removed 0 envs, 0 manifests, 1 trees, 1 objects, [0-9.]+ (B|KiB|MiB) freed\n$`)
	if !re.MatchString(out.String()) {
		t.Fatalf("output:\n%s", out.String())
	}
	_, err = s.Env(e4)
	if err == nil {
		t.Fatal("e4 kept")
	}
	for _, id := range []string{e1, e2, e3} {
		_, err := s.Env(id)
		if err != nil {
			t.Fatalf("%s swept: %v", id, err)
		}
	}
	_, ok, _ := s.Key("build-" + ID([]byte("k4")))
	if ok || fileExists(filepath.Join(s.Root(Disk), "keys", "build-"+ID([]byte("k4")))) {
		t.Fatal("build key of a swept env kept")
	}
	_, ok, _ = s.Key("apk-" + ID([]byte("k1"))[:40])
	if !ok {
		t.Fatal("apk key of a kept manifest swept")
	}
	if fileExists(s.LogPath(e4)) || fileExists(filepath.Join(s.Root(Disk), "tmp", dead+"0000000000000000-dead")) || fileExists(filepath.Join(s.Root(RAM), "roots", dead+e4)) {
		t.Fatal("log, tmp entry or dead root kept")
	}
	if !s.hasObject(RAM, objRel(sha256.Sum256([]byte("1")), 0644)) || s.hasObject(Disk, objRel(sha256.Sum256([]byte("4")), 0644)) {
		t.Fatal("wrong objects swept")
	}
	if s.Resident(RAM, t4) || !s.Resident(RAM, t2) {
		t.Fatal("wrong trees swept")
	}
	var v bytes.Buffer
	p, err := s.Verify(&v)
	if err != nil || p != 0 {
		t.Fatalf("verify after gc:\n%s", v.String())
	}
}

func fileExists(p string) bool {
	_, err := os.Lstat(p)
	return err == nil
}

func TestVerify(t *testing.T) {
	s := newTestStore(t, false)
	pkg, tree := treeOf(t, s, Disk, map[string]string{"a": "A", "b": "B", "c": "C"})
	env := builtEnv(t, s, tree, pkg)
	_, err := s.Materialize(tree, Disk)
	if err != nil {
		t.Fatal(err)
	}
	var out bytes.Buffer
	p, _ := s.Verify(&out)
	if p != 0 || out.String() != "checked 3 objects, 4 manifests, 1 trees: 0 problems\n" {
		t.Fatalf("%d %q", p, out.String())
	}
	sa, sb, sc := sha256.Sum256([]byte("A")), sha256.Sum256([]byte("B")), sha256.Sum256([]byte("C"))
	pa := s.ObjectPath(Disk, sa, 0644)
	os.Chmod(pa, 0600)
	os.WriteFile(pa, []byte("X"), 0600)
	os.Chmod(pa, 0644)
	os.Chmod(s.ObjectPath(Disk, sb, 0644), 0600)
	os.Remove(s.ObjectPath(Disk, sc, 0644))
	os.WriteFile(filepath.Join(s.Root(Disk), "envs", env), []byte("changed"), 0644)
	out.Reset()
	p, _ = s.Verify(&out)
	want := "disk: envs/" + env + ": text does not match its id\n" +
		"disk: objects/" + objRel(sa, 0644) + ": content does not match its id\n" +
		"disk: objects/" + objRel(sb, 0644) + ": mode does not match its name\n" +
		"disk: pkgs/" + pkg + ": missing object " + ObjectName(sc, 0644) + "\n" +
		"disk: trees/" + tree + ": differs from its manifest at b\n" +
		"disk: trees/" + tree + ".manifest: missing object " + ObjectName(sc, 0644) + "\n" +
		"checked 2 objects, 4 manifests, 1 trees: 6 problems\n"
	if p != 6 || out.String() != want {
		t.Fatalf("%d\n%s\nwant\n%s", p, out.String(), want)
	}
	// A materialized tree whose manifest is gone: one problem, no compare.
	os.Remove(filepath.Join(s.Root(Disk), "trees", tree+".manifest"))
	out.Reset()
	p, _ = s.Verify(&out)
	if !strings.Contains(out.String(), "disk: trees/"+tree+": no manifest\n") || strings.Contains(out.String(), "differs from its manifest") || p != 5 {
		t.Fatalf("%d\n%s", p, out.String())
	}
}

func TestKeysAndCache(t *testing.T) {
	s := newTestStore(t, false)
	pkg, _ := treeOf(t, s, Disk, map[string]string{"x": "x"})
	name := "apk-" + strings.Repeat("ab", 20)
	_, ok, _ := s.Key(name)
	if ok {
		t.Fatal("key before set")
	}
	err := s.SetKey(name, pkg)
	if err != nil {
		t.Fatal(err)
	}
	got, ok, _ := s.Key(name)
	if !ok || got != pkg {
		t.Fatal("key")
	}
	other := ID([]byte("other"))
	s.SetKey(name, other)
	got, _, _ = s.Key(name)
	if got != pkg {
		t.Fatal("existing key replaced")
	}
	b, _ := os.ReadFile(filepath.Join(s.Root(Disk), "keys", name))
	if string(b) != pkg+"\n" {
		t.Fatalf("%q", b)
	}
	_, _, err = s.Key("bad/name")
	if err == nil {
		t.Fatal("bad key name")
	}
	for _, data := range []string{"v1", "v2"} {
		err := s.WriteCache("hydra/x.json", []byte(data))
		if err != nil {
			t.Fatal(err)
		}
	}
	b, _ = os.ReadFile(filepath.Join(s.CacheDir(), "hydra", "x.json"))
	if string(b) != "v2" {
		t.Fatalf("%q", b)
	}
	err = s.WriteCache("../escape", nil)
	if err == nil {
		t.Fatal("escaping cache path")
	}
}

func TestBatch(t *testing.T) {
	s := newTestStore(t, true)
	big := strings.Repeat("b", 200000)
	b := s.Batch(Disk)
	var sums [][32]byte
	for _, c := range []string{"one", "two", "one", big, ""} {
		o, err := b.PutObject(strings.NewReader(c), 0644)
		if err != nil || o.Sum != sha256.Sum256([]byte(c)) || o.Size != int64(len(c)) {
			t.Fatalf("%v %+v", err, o)
		}
		sums = append(sums, o.Sum)
	}
	// Invisible until Commit.
	if s.hasObject(Disk, objRel(sums[0], 0644)) {
		t.Fatal("object visible before Commit")
	}
	n, written, err := b.Commit()
	if err != nil || n != 4 || written != int64(3+3+len(big)) {
		t.Fatalf("%d %d %v", n, written, err)
	}
	for _, sum := range sums {
		if !s.hasObject(Disk, objRel(sum, 0644)) {
			t.Fatal("object missing after Commit")
		}
	}
	_, err = b.PutObject(strings.NewReader("late"), 0644)
	if err == nil {
		t.Fatal("put after Commit")
	}
	// A second batch of the same objects creates nothing.
	b2 := s.Batch(Disk)
	b2.PutObject(strings.NewReader(big), 0644)
	b2.PutObject(strings.NewReader("one"), 0644)
	n, _, err = b2.Commit()
	if err != nil || n != 0 {
		t.Fatalf("%d %v", n, err)
	}
	// Abort leaves nothing behind.
	b3 := s.Batch(Disk)
	o, _ := b3.PutObject(strings.NewReader(big+"x"), 0600)
	b3.Abort()
	ents, _ := os.ReadDir(filepath.Join(s.Root(Disk), "tmp"))
	if s.hasObject(Disk, objRel(o.Sum, 0600)) || len(ents) != 0 {
		t.Fatalf("abort left %d tmp entries", len(ents))
	}
	// RAM batches publish at once and still count.
	b4 := s.Batch(RAM)
	b4.PutObject(strings.NewReader("ram"), 04111)
	n, _, err = b4.Commit()
	if err != nil || n != 1 || !s.hasObject(RAM, objRel(sha256.Sum256([]byte("ram")), 04111)) {
		t.Fatalf("%d %v", n, err)
	}
	// The store lock is released: gc can take it exclusively.
	var out bytes.Buffer
	err = s.GC(&out)
	if err != nil {
		t.Fatal(err)
	}
}

func TestBatchConcurrentGroupCommit(t *testing.T) {
	s := newTestStore(t, false)
	var wg sync.WaitGroup
	counts := make([]int, 16)
	for i := range counts {
		wg.Add(1)
		go func() {
			defer wg.Done()
			b := s.Batch(Disk)
			for j := range 20 {
				// Batches share half their objects.
				c := "shared" + strconv.Itoa(j)
				if j%2 == 1 {
					c = "own" + strconv.Itoa(i) + "-" + strconv.Itoa(j)
				}
				_, err := b.PutObject(strings.NewReader(c), 0644)
				if err != nil {
					t.Error(err)
				}
			}
			n, _, err := b.Commit()
			if err != nil {
				t.Error(err)
			}
			counts[i] = n
		}()
	}
	wg.Wait()
	total := 0
	for _, n := range counts {
		total += n
	}
	// 10 shared objects created once, 10 own objects per batch.
	if total != 10+16*10 {
		t.Fatalf("created %d", total)
	}
	var out bytes.Buffer
	p, _ := s.Verify(&out)
	if p != 0 {
		t.Fatal(out.String())
	}
}

// fakeRAMTier creates a sibling RAM tier with the given `disk` content
// ("" = no disk file) holding one object and a read-only directory.
func fakeRAMTier(t *testing.T, parent, name, disk string) string {
	t.Helper()
	d := filepath.Join(parent, name)
	for _, sub := range []string{"objects/ab", "trees/x/ro", "roots", "tmp"} {
		err := os.MkdirAll(filepath.Join(d, sub), 0700)
		if err != nil {
			t.Fatal(err)
		}
	}
	os.WriteFile(filepath.Join(d, "objects/ab", strings.Repeat("c", 62)+"-0444"), []byte("x"), 0444)
	os.Chmod(filepath.Join(d, "trees/x/ro"), 0555)
	os.Chmod(filepath.Join(d, "trees/x"), 0555)
	os.WriteFile(filepath.Join(d, "lock"), nil, 0600)
	if disk != "" {
		os.WriteFile(filepath.Join(d, "disk"), []byte(disk), 0644)
	}
	return d
}

func TestRAMTierDiskFileAndSweep(t *testing.T) {
	s := newTestStore(t, true)
	b, err := os.ReadFile(filepath.Join(s.Root(RAM), "disk"))
	if err != nil || string(b) != s.Root(Disk)+"\n" {
		t.Fatalf("%q %v", b, err)
	}
	parent := filepath.Dir(s.Root(RAM))
	gone := filepath.Join(t.TempDir(), "removed", "sting", "store")
	kept := t.TempDir()
	orphan := fakeRAMTier(t, parent, "0000000000000001", gone+"\n")
	noDisk := fakeRAMTier(t, parent, "0000000000000002", "")
	badDisk := fakeRAMTier(t, parent, "0000000000000003", kept) // no newline
	relDisk := fakeRAMTier(t, parent, "0000000000000004", "relative\n")
	alive := fakeRAMTier(t, parent, "0000000000000005", gone+"\n")
	os.WriteFile(filepath.Join(alive, "roots", self()+"-"+strings.Repeat("e", 64)), nil, 0644)
	deadRoot := fakeRAMTier(t, parent, "0000000000000006", gone+"\n")
	os.WriteFile(filepath.Join(deadRoot, "roots", self()+"0-"+strings.Repeat("e", 64)), nil, 0644)
	locked := fakeRAMTier(t, parent, "0000000000000007", gone+"\n")
	lf, err := os.OpenFile(filepath.Join(locked, "lock"), os.O_RDWR, 0)
	if err != nil {
		t.Fatal(err)
	}
	defer lf.Close()
	err = syscall.Flock(int(lf.Fd()), syscall.LOCK_SH)
	if err != nil {
		t.Fatal(err)
	}
	hasDisk := fakeRAMTier(t, parent, "0000000000000008", kept+"\n")
	noLock := fakeRAMTier(t, parent, "0000000000000009", gone+"\n")
	os.Remove(filepath.Join(noLock, "lock"))
	notHex := fakeRAMTier(t, parent, "000000000000000G", gone+"\n")
	short := fakeRAMTier(t, parent, "00000000000000a", gone+"\n")
	link := filepath.Join(parent, "000000000000000a")
	os.Symlink(orphan, link)

	// Another process opens a store on the same disk tier.
	s2, err := Open(s.Options(), os.Stderr)
	if err != nil {
		t.Fatal(err)
	}
	defer s2.Close()
	for _, c := range []struct {
		dir  string
		want bool
	}{
		{orphan, false}, {noDisk, false}, {badDisk, false}, {relDisk, false}, {alive, true},
		{deadRoot, false}, {locked, true}, {hasDisk, true}, {noLock, false},
		{notHex, true}, {short, true}, {s.Root(RAM), true},
	} {
		if fileExists(c.dir) != c.want {
			t.Errorf("%s exists = %v, want %v", filepath.Base(c.dir), !c.want, c.want)
		}
	}
	_, err = os.Lstat(link)
	if err != nil {
		t.Error("symlinked sibling removed")
	}
	// The own tier's disk file is never rewritten.
	os.WriteFile(filepath.Join(s.Root(RAM), "disk"), []byte("/elsewhere\n"), 0644)
	s3, err := Open(s.Options(), os.Stderr)
	if err != nil {
		t.Fatal(err)
	}
	s3.Close()
	b, _ = os.ReadFile(filepath.Join(s.Root(RAM), "disk"))
	if string(b) != "/elsewhere\n" {
		t.Fatalf("%q", b)
	}
}

func TestDiskStoreDoesNotSweep(t *testing.T) {
	s := newTestStore(t, true)
	parent := filepath.Dir(s.Root(RAM))
	orphan := fakeRAMTier(t, parent, "00000000000000ff", "/nonexistent/sting/store\n")
	o := s.Options()
	o.Store = "disk"
	d, err := Open(o, os.Stderr)
	if err != nil {
		t.Fatal(err)
	}
	d.Close()
	if !fileExists(orphan) {
		t.Fatal("a disk-only store swept a RAM tier")
	}
}

// storeFiles lists every path under the store's tiers.
func storeFiles(t *testing.T, s *Store) []string {
	var out []string
	for _, r := range []string{s.Root(Disk), s.Root(RAM)} {
		filepath.WalkDir(r, func(p string, d fs.DirEntry, err error) error {
			out = append(out, p)
			return nil
		})
	}
	return out
}

func TestGCFailSafe(t *testing.T) {
	s := newTestStore(t, true)
	pKept, tKept := treeOf(t, s, RAM, map[string]string{"kept": "K"})
	pOld, tOld := treeOf(t, s, RAM, map[string]string{"old": "O"})
	kept := builtEnv(t, s, tKept, pKept)
	old := builtEnv(t, s, tOld, pOld) // unreferenced: gc would sweep it
	s.UpdateRef("default", kept, "build")
	s.Flush()
	_, err := s.Materialize(tKept, RAM)
	if err != nil {
		t.Fatal(err)
	}
	_ = old
	d := s.Root(Disk)
	cases := []struct {
		name   string
		path   string
		break_ func() func()
		msg    string
	}{
		{"corrupt manifest", filepath.Join(d, "pkgs", pKept), func() func() {
			p := filepath.Join(d, "pkgs", pKept)
			b, _ := os.ReadFile(p)
			os.WriteFile(p, []byte("garbage\n"), 0644)
			return func() { os.WriteFile(p, b, 0644) }
		}, "corrupt manifest"},
		{"corrupt tree manifest", filepath.Join(d, "trees", tKept+".manifest"), func() func() {
			p := filepath.Join(d, "trees", tKept+".manifest")
			b, _ := os.ReadFile(p)
			os.WriteFile(p, b[:len(b)-1], 0644)
			return func() { os.WriteFile(p, b, 0644) }
		}, "corrupt manifest"},
		{"corrupt env", filepath.Join(d, "envs", kept), func() func() {
			p := filepath.Join(d, "envs", kept)
			b, _ := os.ReadFile(p)
			os.WriteFile(p, []byte("sting-env-v1\nbogus\n"), 0644)
			return func() { os.WriteFile(p, b, 0644) }
		}, "corrupt env object"},
		{"corrupt ref", filepath.Join(d, "refs", "default"), func() func() {
			p := filepath.Join(d, "refs", "default")
			b, _ := os.ReadFile(p)
			os.WriteFile(p, []byte("not an id\n"), 0644)
			return func() { os.WriteFile(p, b, 0644) }
		}, "corrupt ref"},
	}
	if os.Geteuid() != 0 {
		cases = append(cases, struct {
			name   string
			path   string
			break_ func() func()
			msg    string
		}{"unreadable env", filepath.Join(d, "envs", kept), func() func() {
			p := filepath.Join(d, "envs", kept)
			os.Chmod(p, 0)
			return func() { os.Chmod(p, 0644) }
		}, "permission denied"}, struct {
			name   string
			path   string
			break_ func() func()
			msg    string
		}{"unreadable roots", filepath.Join(s.Root(RAM), "roots"), func() func() {
			p := filepath.Join(s.Root(RAM), "roots")
			os.Chmod(p, 0)
			return func() { os.Chmod(p, 0700) }
		}, "permission denied"})
	}
	for _, c := range cases {
		before := storeFiles(t, s)
		restore := c.break_()
		var out bytes.Buffer
		err := s.GC(&out)
		restore()
		want := "gc: " + c.path + ": " + c.msg
		if err == nil || err.Error() != want || out.Len() != 0 {
			t.Fatalf("%s: %v (want %q), output %q", c.name, err, want, out.String())
		}
		after := storeFiles(t, s)
		if strings.Join(before, "\n") != strings.Join(after, "\n") {
			t.Fatalf("%s: gc deleted something", c.name)
		}
	}
	// A missing (not unreadable) env marks nothing and is no error.
	os.Remove(filepath.Join(d, "envs", old))
	var out bytes.Buffer
	err = s.GC(&out)
	if err != nil {
		t.Fatal(err)
	}
	// With everything readable again, gc sweeps the unreferenced package.
	_, err = os.Lstat(filepath.Join(d, "pkgs", pOld))
	if err == nil {
		t.Fatalf("unreferenced manifest kept:\n%s", out.String())
	}
	_, err = s.Env(kept)
	if err != nil {
		t.Fatal(err)
	}
}

// Usage remains a fresh physical-inode count: tree aliases do not consume
// another allocation, copies do, and outside writers change the next fit.
func TestUsageHardlinksAndExternalMutation(t *testing.T) {
	s := newTestStore(t, true)
	reference := func(root string) int64 {
		seen := make(map[[2]uint64]bool)
		var total int64
		err := filepath.WalkDir(root, func(path string, _ fs.DirEntry, err error) error {
			if err != nil {
				return err
			}
			var st syscall.Stat_t
			err = syscall.Lstat(path, &st)
			if err != nil {
				return err
			}
			key := [2]uint64{uint64(st.Dev), st.Ino}
			if !seen[key] {
				seen[key] = true
				total += st.Blocks * 512
			}
			return nil
		})
		if err != nil {
			t.Fatal(err)
		}
		return total
	}
	for _, tier := range []Tier{Disk, RAM} {
		root := s.Root(tier)
		for i := 0; i < 8; i++ {
			err := os.MkdirAll(filepath.Join(root, "trees", "scan-"+strconv.Itoa(i)), 0700)
			if err != nil {
				t.Fatal(err)
			}
		}
		for i := 0; i < 512; i++ {
			dir := filepath.Join(root, "objects", strconv.Itoa(i%32))
			err := os.MkdirAll(dir, 0700)
			if err != nil {
				t.Fatal(err)
			}
			path := filepath.Join(dir, strconv.Itoa(i))
			err = os.WriteFile(path, bytes.Repeat([]byte{'x'}, 4096), 0600)
			if err != nil {
				t.Fatal(err)
			}
			for j := 0; j < 2; j++ {
				alias := filepath.Join(root, "trees", "scan-"+strconv.Itoa((i+j)%8), strconv.Itoa(i))
				err = os.Link(path, alias)
				if err != nil {
					t.Fatal(err)
				}
			}
		}
		copyPath := filepath.Join(root, "trees", "scan-0", "copy")
		err := os.WriteFile(copyPath, bytes.Repeat([]byte{'x'}, 4096), 0600)
		if err != nil {
			t.Fatal(err)
		}
		for i := 1; i < 8; i++ {
			err = os.Link(copyPath, filepath.Join(root, "trees", "scan-"+strconv.Itoa(i), "tree-only-alias"))
			if err != nil {
				t.Fatal(err)
			}
		}
		sparse := filepath.Join(root, "tmp", "sparse")
		err = os.WriteFile(sparse, nil, 0600)
		if err == nil {
			err = os.Truncate(sparse, 64<<20)
		}
		if err != nil {
			t.Fatal(err)
		}
		err = os.Symlink(strings.Repeat("x", 512), filepath.Join(root, "roots", "unfollowed"))
		if err != nil {
			t.Fatal(err)
		}
		var used int64
		if tier == RAM {
			used, _ = s.RAMUsage()
		} else {
			used = s.DiskUsage()
		}
		want := reference(root)
		if used != want {
			t.Fatalf("%s usage %d, independent inode sum %d", tier, used, want)
		}
	}
	base, _ := s.RAMUsage()
	s.ramMax = base + 4096
	fits, err := s.MakeRoom(4096)
	if err != nil || !fits {
		t.Fatalf("exact boundary: fits %v, error %v", fits, err)
	}
	external := filepath.Join(s.Root(RAM), "tmp", "outside")
	cmd := exec.Command("/bin/sh", "-c", "dd if=/dev/zero of=\"$1\" bs=4096 count=2 2>/dev/null", "writer", external)
	err = cmd.Run()
	if err != nil {
		t.Fatal(err)
	}
	fits, err = s.MakeRoom(4096)
	if err != nil || fits {
		t.Fatalf("external growth ignored: fits %v, error %v", fits, err)
	}
	cmd = exec.Command("/bin/sh", "-c", "rm \"$1\"", "writer", external)
	err = cmd.Run()
	if err != nil {
		t.Fatal(err)
	}
	fits, err = s.MakeRoom(4096)
	if err != nil || !fits {
		t.Fatalf("external removal ignored: fits %v, error %v", fits, err)
	}
	used, _ := s.RAMUsage()
	if used != reference(s.Root(RAM)) {
		t.Fatalf("post-mutation usage %d differs from fresh inode sum", used)
	}
}
