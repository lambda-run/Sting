package store

import (
	"errors"
	"io"
	"os"
	"path/filepath"
	"syscall"
	"testing"
)

// These adapter checks also run as part of the full native disk-store suite.
func TestDarwinStatAdapterPreservesNativeMetadata(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "file")
	err := os.WriteFile(path, []byte("metadata"), 0640)
	if err != nil {
		t.Fatal(err)
	}
	root, err := os.Open(dir)
	if err != nil {
		t.Fatal(err)
	}
	defer root.Close()
	var want, got syscall.Stat_t
	err = syscall.Lstat(path, &want)
	if err != nil {
		t.Fatal(err)
	}
	err = fstatat(int(root.Fd()), "file", &got)
	if err != nil || got != want {
		t.Fatalf("metadata mismatch: err=%v\ngot=%+v\nwant=%+v", err, got, want)
	}
}

func TestDarwinObjectReadRestoresPermissionsAndRejectsSymlinks(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "object")
	err := os.WriteFile(path, []byte("private object"), 0600)
	if err != nil {
		t.Fatal(err)
	}
	err = os.Chmod(path, 0)
	if err != nil {
		t.Fatal(err)
	}
	root, err := os.Open(dir)
	if err != nil {
		t.Fatal(err)
	}
	defer root.Close()
	file, err := openRead(int(root.Fd()), "object")
	if err != nil {
		t.Fatal(err)
	}
	data, err := io.ReadAll(file)
	file.Close()
	if err != nil || string(data) != "private object" {
		t.Fatalf("object read: %q %v", data, err)
	}
	info, err := os.Stat(path)
	if err != nil || info.Mode().Perm() != 0 {
		t.Fatalf("original mode was not restored: %v %v", info, err)
	}
	err = symlinkat("object", int(root.Fd()), "link")
	if err != nil {
		t.Fatal(err)
	}
	file, err = openRead(int(root.Fd()), "link")
	if err == nil {
		file.Close()
		t.Fatal("opened a symlink as an object")
	}
	if !errors.Is(err, syscall.ELOOP) {
		t.Fatalf("symlink error: %v", err)
	}
}
