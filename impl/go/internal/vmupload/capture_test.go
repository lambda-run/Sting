package vmupload

import (
	"bytes"
	"os"
	"path/filepath"
	"testing"

	"golang.org/x/sys/unix"
)

func writeTree(t *testing.T, root string, files map[string]string, links map[string]string) {
	t.Helper()
	for p, c := range files {
		full := filepath.Join(root, p)
		if err := os.MkdirAll(filepath.Dir(full), 0755); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(full, []byte(c), 0644); err != nil {
			t.Fatal(err)
		}
	}
	for p, target := range links {
		if err := os.Symlink(target, filepath.Join(root, p)); err != nil {
			t.Fatal(err)
		}
	}
}

func TestCaptureManifestAndDigests(t *testing.T) {
	root := t.TempDir()
	writeTree(t, root, map[string]string{
		"a.go":       "package a\n",
		"dir/b.go":   "package b\n",
		"dir/x/y.go": "package y\n",
	}, map[string]string{"link.go": "a.go"})
	m, err := Capture(root)
	if err != nil {
		t.Fatal(err)
	}
	var files, dirs, links int
	for _, e := range m.Entries {
		if err := canonical(e.Path); err != nil {
			t.Fatal("noncanonical", e.Path)
		}
		switch e.Kind {
		case EntryFile:
			files++
			if e.Size <= 0 {
				t.Fatal("zero size", e.Path)
			}
		case EntryDir:
			dirs++
		case EntrySymlink:
			links++
			if e.Target != "a.go" {
				t.Fatal("link target", e.Target)
			}
		}
	}
	if files != 3 || dirs != 2 || links != 1 {
		t.Fatalf("kinds %d/%d/%d", files, dirs, links)
	}
}

func TestCaptureRejectsBadEntries(t *testing.T) {
	root := t.TempDir()
	writeTree(t, root, map[string]string{"ok.go": "x"}, nil)
	// A fifo must refuse before any byte is read.
	if err := os.MkdirAll(filepath.Join(root, "sub"), 0755); err != nil {
		t.Fatal(err)
	}
	if err := unix.Mkfifo(filepath.Join(root, "sub", "fifo"), 0644); err != nil {
		t.Skip("mkfifo", err)
	}
	if _, err := Capture(root); err == nil {
		t.Fatal("fifo accepted")
	}
}

func TestApplyPublishesAtomically(t *testing.T) {
	dest := t.TempDir()
	writeTree(t, dest, map[string]string{"keep.go": "keep\n", "old.go": "old\n"}, nil)
	res, err := Apply(dest, []Change{
		{Path: "new.go", Op: OpAdd, Mode: 0644, Content: []byte("new\n")},
		{Path: "old.go", Op: OpModify, Mode: 0644, Content: []byte("modified\n")},
		{Path: "dir/nested.go", Op: OpAdd, Mode: 0755, Content: []byte("nested\n")},
	}, nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(res.Applied) != 3 || len(res.Failed) != 0 {
		t.Fatalf("applied=%v failed=%v", res.Applied, res.Failed)
	}
	got, err := os.ReadFile(filepath.Join(dest, "new.go"))
	if err != nil || string(got) != "new\n" {
		t.Fatal("new.go", err, string(got))
	}
	got, err = os.ReadFile(filepath.Join(dest, "old.go"))
	if err != nil || string(got) != "modified\n" {
		t.Fatal("old.go", err, string(got))
	}
	got, err = os.ReadFile(filepath.Join(dest, "dir", "nested.go"))
	if err != nil || string(got) != "nested\n" {
		t.Fatal("nested.go", err, string(got))
	}
}

func TestApplyRejectsTraversalAndReportsPartial(t *testing.T) {
	dest := t.TempDir()
	writeTree(t, dest, map[string]string{"a.go": "a\n"}, nil)
	res, err := Apply(dest, []Change{
		{Path: "../escape.go", Op: OpAdd, Mode: 0644, Content: []byte("x")},
		{Path: "good.go", Op: OpAdd, Mode: 0644, Content: []byte("good\n")},
		{Path: "/abs.go", Op: OpAdd, Mode: 0644, Content: []byte("x")},
	}, nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(res.Applied) != 1 || res.Applied[0] != "good.go" {
		t.Fatalf("applied=%v", res.Applied)
	}
	if _, ok := res.Failed["../escape.go"]; !ok {
		t.Fatal("traversal applied")
	}
	if _, ok := res.Failed["/abs.go"]; !ok {
		t.Fatal("absolute applied")
	}
	if _, err := os.Stat(filepath.Join(filepath.Dir(dest), "escape.go")); err == nil {
		t.Fatal("escape wrote outside root")
	}
}

// The host capture → guest apply round trip reproduces the project tree
// descriptor-relatively, byte for byte, with link text preserved.
func TestCaptureApplyManifestRoundTrip(t *testing.T) {
	src := t.TempDir()
	writeTree(t, src, map[string]string{
		"a.go":         "package a\n",
		"dir/b.go":     "package b\n",
		"dir/x/deep.c": "deep\n",
	}, map[string]string{"link.go": "a.go"})
	m, err := Capture(src)
	if err != nil {
		t.Fatal(err)
	}
	// File bytes travel as a bounded reader keyed by manifest digest.
	content := map[[32]byte][]byte{}
	for _, e := range m.Entries {
		if e.Kind == EntryFile {
			b, err := os.ReadFile(filepath.Join(src, e.Path))
			if err != nil {
				t.Fatal(err)
			}
			content[e.Digest] = b
		}
	}
	dest := t.TempDir()
	read := func(e Entry) (Content, error) {
		b, ok := content[e.Digest]
		if !ok {
			return nil, ErrApply
		}
		return bytes.NewReader(b), nil
	}
	if err := ApplyManifest(dest, m, read); err != nil {
		t.Fatal(err)
	}
	for p, want := range map[string]string{
		"a.go": "package a\n", "dir/b.go": "package b\n", "dir/x/deep.c": "deep\n",
	} {
		got, err := os.ReadFile(filepath.Join(dest, p))
		if err != nil || string(got) != want {
			t.Fatalf("%s: %q %v", p, got, err)
		}
	}
	link, err := os.Readlink(filepath.Join(dest, "link.go"))
	if err != nil || link != "a.go" {
		t.Fatal("link", link, err)
	}
}

// A digest or size mismatch refuses the file before it publishes.
func TestApplyManifestRejectsBadContent(t *testing.T) {
	src := t.TempDir()
	writeTree(t, src, map[string]string{"a.go": "package a\n"}, nil)
	m, err := Capture(src)
	if err != nil {
		t.Fatal(err)
	}
	dest := t.TempDir()
	err = ApplyManifest(dest, m, func(e Entry) (Content, error) {
		return bytes.NewReader([]byte("tampered\n")), nil
	})
	if err == nil {
		t.Fatal("tampered content applied")
	}
	if _, err := os.Stat(filepath.Join(dest, "a.go")); err == nil {
		t.Fatal("tampered file published")
	}
}
