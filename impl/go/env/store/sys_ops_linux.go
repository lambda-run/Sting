package store

import (
	"syscall"
	"unsafe"
)

const (
	renameNoreplace  = 1
	atSymlinkNofollw = 0x100
)

// Keep Linux's existing direct syscall paths; Darwin uses native wrappers.
func renameNoReplace(olddirfd int, oldpath string, newdirfd int, newpath string) error {
	o, err := cstr(oldpath)
	if err != nil {
		return err
	}
	n, err := cstr(newpath)
	if err != nil {
		return err
	}
	_, _, e := syscall.Syscall6(sysRenameat2, uintptr(olddirfd), uintptr(unsafe.Pointer(o)), uintptr(newdirfd), uintptr(unsafe.Pointer(n)), renameNoreplace, 0)
	if e != 0 {
		return e
	}
	return nil
}

func linkat(olddirfd int, oldpath string, newdirfd int, newpath string) error {
	o, err := cstr(oldpath)
	if err != nil {
		return err
	}
	n, err := cstr(newpath)
	if err != nil {
		return err
	}
	_, _, e := syscall.Syscall6(syscall.SYS_LINKAT, uintptr(olddirfd), uintptr(unsafe.Pointer(o)), uintptr(newdirfd), uintptr(unsafe.Pointer(n)), 0, 0)
	if e != 0 {
		return e
	}
	return nil
}

func symlinkat(target string, dirfd int, path string) error {
	t, err := cstr(target)
	if err != nil {
		return err
	}
	p, err := cstr(path)
	if err != nil {
		return err
	}
	_, _, e := syscall.Syscall(syscall.SYS_SYMLINKAT, uintptr(unsafe.Pointer(t)), uintptr(dirfd), uintptr(unsafe.Pointer(p)))
	if e != 0 {
		return e
	}
	return nil
}

func fstatat(dirfd int, path string, st *syscall.Stat_t) error {
	p, err := cstr(path)
	if err != nil {
		return err
	}
	_, _, e := syscall.Syscall6(sysFstatat, uintptr(dirfd), uintptr(unsafe.Pointer(p)), uintptr(unsafe.Pointer(st)), atSymlinkNofollw, 0, 0)
	if e != 0 {
		return e
	}
	return nil
}

func openat(fd int, path string, flags int, mode uint32) (int, error) {
	return syscall.Openat(fd, path, flags, mode)
}

func mkdirat(fd int, path string, mode uint32) error { return syscall.Mkdirat(fd, path, mode) }
func unlinkat(fd int, path string) error             { return syscall.Unlinkat(fd, path) }
func chmodat(fd int, path string, mode uint32) error { return syscall.Fchmodat(fd, path, mode, 0) }
