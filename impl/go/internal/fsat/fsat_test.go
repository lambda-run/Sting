package fsat

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"sync"
	"syscall"
	"testing"
)

func root(t *testing.T) (string, int) {
	t.Helper()
	dir := t.TempDir()
	f, err := os.Open(dir)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { f.Close() })
	return dir, int(f.Fd())
}

func put(t *testing.T, path, content string) {
	t.Helper()
	err := os.WriteFile(path, []byte(content), 0600)
	if err != nil {
		t.Fatal(err)
	}
}

func content(t *testing.T, path string) string {
	t.Helper()
	data, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	return string(data)
}

func TestAtomicNoReplace(t *testing.T) {
	dir, fd := root(t)
	put(t, filepath.Join(dir, "source"), "candidate")
	put(t, filepath.Join(dir, "target"), "original")
	err := RenameNoReplace(fd, "source", fd, "target")
	if !errors.Is(err, syscall.EEXIST) {
		t.Fatalf("existing target: %v", err)
	}
	if content(t, filepath.Join(dir, "target")) != "original" || content(t, filepath.Join(dir, "source")) != "candidate" {
		t.Fatal("failed publication changed source or target")
	}
	err = RenameNoReplace(Cwd, filepath.Join(dir, "source"), fd, "published")
	if err != nil {
		t.Fatal(err)
	}
	if content(t, filepath.Join(dir, "published")) != "candidate" {
		t.Fatal("wrong published contents")
	}
	_, err = os.Stat(filepath.Join(dir, "source"))
	if !os.IsNotExist(err) {
		t.Fatalf("source still exists: %v", err)
	}
}

func TestExistingSymlinkAndDirectoryAreNotReplaced(t *testing.T) {
	dir, fd := root(t)
	put(t, filepath.Join(dir, "outside"), "do not overwrite")
	err := Symlink("outside", fd, "target")
	if err != nil {
		t.Fatal(err)
	}
	put(t, filepath.Join(dir, "source"), "candidate")
	err = RenameNoReplace(fd, "source", fd, "target")
	if !errors.Is(err, syscall.EEXIST) {
		t.Fatalf("existing symlink: %v", err)
	}
	target, err := os.Readlink(filepath.Join(dir, "target"))
	if err != nil || target != "outside" || content(t, filepath.Join(dir, "outside")) != "do not overwrite" {
		t.Fatalf("symlink/target changed: %q %v", target, err)
	}
	for _, name := range []string{"from", "to"} {
		err = Mkdir(fd, name, 0700)
		if err != nil {
			t.Fatal(err)
		}
	}
	err = RenameNoReplace(fd, "from", fd, "to")
	if !errors.Is(err, syscall.EEXIST) {
		t.Fatalf("existing directory: %v", err)
	}
	err = Unlink(fd, "to", RemoveDir)
	if err != nil {
		t.Fatal(err)
	}
	err = RenameNoReplace(fd, "from", fd, "to")
	if err != nil {
		t.Fatal(err)
	}
}

func TestConcurrentPublishHasOneWinner(t *testing.T) {
	dir, fd := root(t)
	const count = 16
	for i := range count {
		put(t, filepath.Join(dir, fmt.Sprint(i)), fmt.Sprint(i))
	}
	var wg sync.WaitGroup
	results := make([]error, count)
	start := make(chan struct{})
	for i := range count {
		wg.Add(1)
		go func() {
			defer wg.Done()
			<-start
			results[i] = RenameNoReplace(fd, fmt.Sprint(i), fd, "winner")
		}()
	}
	close(start)
	wg.Wait()
	winners := 0
	for i, err := range results {
		if err == nil {
			winners++
			if content(t, filepath.Join(dir, "winner")) != fmt.Sprint(i) {
				t.Fatal("winner overwritten")
			}
		} else if !errors.Is(err, syscall.EEXIST) {
			t.Fatalf("candidate %d: %v", i, err)
		} else if content(t, filepath.Join(dir, fmt.Sprint(i))) != fmt.Sprint(i) {
			t.Fatal("losing candidate changed")
		}
	}
	if winners != 1 {
		t.Fatalf("got %d winners", winners)
	}
}

func TestOperationsStayAnchoredAndDoNotFollowLeafSymlinks(t *testing.T) {
	dir, fd := root(t)
	// Rename the opened directory and put a different directory at its old
	// pathname. Operations must still use the original directory inode.
	moved := dir + "-moved"
	err := os.Rename(dir, moved)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { os.RemoveAll(moved) })
	err = os.Mkdir(dir, 0700)
	if err != nil {
		t.Fatal(err)
	}
	file, err := Open(fd, "file", syscall.O_WRONLY|syscall.O_CREAT|syscall.O_EXCL|syscall.O_NOFOLLOW, 0600)
	if err != nil {
		t.Fatal(err)
	}
	flags, _, errno := syscall.Syscall(syscall.SYS_FCNTL, uintptr(file), syscall.F_GETFD, 0)
	if errno != 0 || flags&syscall.FD_CLOEXEC == 0 {
		t.Fatalf("descriptor not close-on-exec: %v", errno)
	}
	syscall.Close(file)
	_, err = os.Stat(filepath.Join(dir, "file"))
	if !os.IsNotExist(err) {
		t.Fatal("operation used a cached pathname instead of its descriptor")
	}
	err = Link(fd, "file", fd, "hardlink")
	if err != nil {
		t.Fatal(err)
	}
	err = Symlink("file", fd, "symlink")
	if err != nil {
		t.Fatal(err)
	}
	var original, hardlink, symlink Stat
	for name, st := range map[string]*Stat{"file": &original, "hardlink": &hardlink, "symlink": &symlink} {
		err = StatNoFollow(fd, name, st)
		if err != nil {
			t.Fatal(err)
		}
	}
	if original.Ino != hardlink.Ino || original.Nlink != 2 || symlink.Mode&syscall.S_IFMT != syscall.S_IFLNK {
		t.Fatal("incorrect inode/link metadata")
	}
	file, err = Open(fd, "symlink", syscall.O_RDONLY|syscall.O_NOFOLLOW, 0)
	if err == nil {
		syscall.Close(file)
		t.Fatal("opened a forbidden leaf symlink")
	}
	if !errors.Is(err, syscall.ELOOP) {
		t.Fatalf("symlink error: %v", err)
	}
	err = Chmod(fd, "file", 0400)
	if err != nil {
		t.Fatal(err)
	}
	err = StatNoFollow(fd, "file", &original)
	if err != nil || original.Mode&0777 != 0400 {
		t.Fatalf("mode: %o %v", original.Mode, err)
	}
	err = Unlink(fd, "hardlink", 0)
	if err != nil {
		t.Fatal(err)
	}
}

func TestInvalidDescriptorsAndNULFail(t *testing.T) {
	_, fd := root(t)
	var st Stat
	if !errors.Is(StatNoFollow(-1, "file", &st), syscall.EBADF) {
		t.Fatal("invalid descriptor accepted")
	}
	if !errors.Is(StatNoFollow(fd, "bad\x00name", &st), syscall.EINVAL) {
		t.Fatal("NUL path accepted")
	}
	if !errors.Is(RenameNoReplace(fd, "bad\x00name", fd, "target"), syscall.EINVAL) {
		t.Fatal("NUL publication path accepted")
	}
}
