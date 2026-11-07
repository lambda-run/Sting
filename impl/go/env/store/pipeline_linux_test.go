package store

import "syscall"

func chmodFailureFD(path string) (int, error, error) {
	const oPath = 0x200000
	fd, err := syscall.Open(path, oPath|syscall.O_CLOEXEC, 0)
	return fd, syscall.EBADF, err
}
