package store

import (
	"syscall"
	"unsafe"
)

// Retain Linux's allocation-free, scheduler-free local filesystem calls.
func atCall(trap uintptr, a0 uintptr, p1 []byte, a2 uintptr, p3 []byte, a4 uintptr) error {
	var u3 uintptr
	if p3 != nil {
		u3 = uintptr(unsafe.Pointer(&p3[0]))
	}
	_, _, e := syscall.RawSyscall6(trap, a0, uintptr(unsafe.Pointer(&p1[0])), a2, u3, a4, 0)
	if e != 0 {
		return e
	}
	return nil
}

func farmMkdir(fd int, name []byte) error {
	return atCall(syscall.SYS_MKDIRAT, uintptr(fd), name, 0700, nil, 0)
}
func farmOpenDir(fd int, name []byte) (int, error) {
	r, _, e := syscall.RawSyscall6(syscall.SYS_OPENAT, uintptr(fd), uintptr(unsafe.Pointer(&name[0])), syscall.O_RDONLY|syscall.O_DIRECTORY|syscall.O_NOFOLLOW|syscall.O_CLOEXEC, 0, 0, 0)
	if e != 0 {
		return -1, e
	}
	return int(r), nil
}
func farmLink(from int, source []byte, to int, name []byte) error {
	return atCall(syscall.SYS_LINKAT, uintptr(from), source, uintptr(to), name, 0)
}
func farmSymlink(target []byte, fd int, name []byte) error {
	_, _, e := syscall.RawSyscall(syscall.SYS_SYMLINKAT, uintptr(unsafe.Pointer(&target[0])), uintptr(fd), uintptr(unsafe.Pointer(&name[0])))
	if e != 0 {
		return e
	}
	return nil
}
func farmChmod(fd int, mode uint32) error {
	_, _, e := syscall.RawSyscall(syscall.SYS_FCHMOD, uintptr(fd), uintptr(mode), 0)
	if e != 0 {
		return e
	}
	return nil
}

// Linux batches durability in syncDisk's syncfs, not per directory/object.
func finishDirectory(fd int) error { return nil }
