package store

import (
	"os"
	"path/filepath"
	"syscall"

	"golang.org/x/sys/unix"
)

func fullSync(fd int) error {
	return retryEINTR(func() error {
		_, err := unix.FcntlInt(uintptr(fd), unix.F_FULLFSYNC, 0)
		return err
	})
}

// Darwin has no syncfs batch primitive. Flush each staged object's content
// before closing it; materialization flushes each directory before closing.
// Do not substitute a directory-only flush for staged file durability.
func finishObjectData(f *os.File) error { return fullSync(int(f.Fd())) }
func finishTextData(f *os.File) error   { return fullSync(int(f.Fd())) }

func syncParent(fd int, path string) error {
	parent, err := openat(fd, filepath.Dir(path), syscall.O_RDONLY|syscall.O_DIRECTORY|syscall.O_NOFOLLOW|syscall.O_CLOEXEC, 0)
	if err != nil {
		return err
	}
	defer syscall.Close(parent)
	return fullSync(parent)
}

func replaceText(from, to string) error {
	err := os.Rename(from, to)
	if err != nil {
		return err
	}
	err = syncParent(atCwd, from)
	if err != nil {
		return err
	}
	return syncParent(atCwd, to)
}

func (s *Store) syncDisk() error {
	err := fullSync(s.objfd[Disk])
	if err != nil {
		return &os.PathError{Op: "F_FULLFSYNC", Path: s.root[Disk], Err: err}
	}
	return nil
}
