package store

import (
	"os"
	"syscall"
)

// Linux retains one syncfs for the staged files/directories of each batch.
func finishObjectData(f *os.File) error { return nil }
func finishTextData(f *os.File) error   { return f.Sync() }
func replaceText(from, to string) error { return os.Rename(from, to) }

func (s *Store) syncDisk() error {
	_, _, e := syscall.Syscall(sysSyncfs, uintptr(s.objfd[Disk]), 0, 0)
	if e != 0 {
		return &os.PathError{Op: "syncfs", Path: s.root[Disk], Err: e}
	}
	return nil
}
