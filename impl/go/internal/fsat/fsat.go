// Package fsat supplies native descriptor-relative filesystem primitives.
// Names must already be validated by the caller: these POSIX operations are
// not a sandbox, and O_NOFOLLOW protects only an opened path's final element.
package fsat

import "golang.org/x/sys/unix"

const Cwd = unix.AT_FDCWD
const RemoveDir = unix.AT_REMOVEDIR

type Stat = unix.Stat_t

func Open(dirfd int, path string, flags int, mode uint32) (int, error) {
	return unix.Openat(dirfd, path, flags|unix.O_CLOEXEC, mode)
}

func Mkdir(dirfd int, path string, mode uint32) error {
	return unix.Mkdirat(dirfd, path, mode)
}

func Link(fromfd int, from string, tofd int, to string) error {
	return unix.Linkat(fromfd, from, tofd, to, 0)
}

func Symlink(target string, dirfd int, path string) error {
	return unix.Symlinkat(target, dirfd, path)
}

func Unlink(dirfd int, path string, flags int) error {
	return unix.Unlinkat(dirfd, path, flags)
}

func Chmod(dirfd int, path string, mode uint32) error {
	return unix.Fchmodat(dirfd, path, mode, 0)
}

func StatNoFollow(dirfd int, path string, stat *Stat) error {
	return unix.Fstatat(dirfd, path, stat, unix.AT_SYMLINK_NOFOLLOW)
}
