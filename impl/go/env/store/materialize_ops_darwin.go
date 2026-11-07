package store

import "syscall"

func pathBytes(name []byte) string        { return string(name[:len(name)-1]) }
func farmMkdir(fd int, name []byte) error { return mkdirat(fd, pathBytes(name), 0700) }
func farmOpenDir(fd int, name []byte) (int, error) {
	return openat(fd, pathBytes(name), syscall.O_RDONLY|syscall.O_DIRECTORY|syscall.O_NOFOLLOW|syscall.O_CLOEXEC, 0)
}
func farmLink(from int, source []byte, to int, name []byte) error {
	return linkat(from, pathBytes(source), to, pathBytes(name))
}
func farmSymlink(target []byte, fd int, name []byte) error {
	return symlinkat(pathBytes(target), fd, pathBytes(name))
}
func farmChmod(fd int, mode uint32) error { return syscall.Fchmod(fd, mode) }
func finishDirectory(fd int) error        { return fullSync(fd) }
