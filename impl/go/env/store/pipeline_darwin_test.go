package store

import "syscall"

func chmodFailureFD(path string) (int, error, error) {
	// A live kqueue descriptor cannot be chmod'd. Unlike an already closed
	// descriptor, this exercises finishObject's actual failure cleanup.
	fd, err := syscall.Kqueue()
	if err == nil {
		syscall.CloseOnExec(fd)
	}
	return fd, syscall.EINVAL, err
}
