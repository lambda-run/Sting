package store

import (
	"syscall"

	"github.com/lambda-run/Sting/internal/fsat"
)

func renameNoReplace(fromfd int, from string, tofd int, to string) error {
	err := fsat.RenameNoReplace(fromfd, from, tofd, to)
	if err != nil {
		return err
	}
	err = syncParent(fromfd, from)
	if err != nil {
		return err
	}
	return syncParent(tofd, to)
}

func linkat(fromfd int, from string, tofd int, to string) error {
	return fsat.Link(fromfd, from, tofd, to)
}

func symlinkat(target string, fd int, path string) error { return fsat.Symlink(target, fd, path) }
func openat(fd int, path string, flags int, mode uint32) (int, error) {
	return fsat.Open(fd, path, flags, mode)
}
func mkdirat(fd int, path string, mode uint32) error {
	err := fsat.Mkdir(fd, path, mode)
	if err != nil {
		return err
	}
	return fullSync(fd)
}
func unlinkat(fd int, path string) error             { return fsat.Unlink(fd, path, 0) }
func chmodat(fd int, path string, mode uint32) error { return fsat.Chmod(fd, path, mode) }

func fstatat(fd int, path string, st *syscall.Stat_t) error {
	var native fsat.Stat
	err := fsat.StatNoFollow(fd, path, &native)
	if err == nil {
		// The standard library and x/sys expose different names/padding.
		// Copy fields explicitly, never reinterpret an assumed ABI layout.
		*st = syscall.Stat_t{
			Dev: native.Dev, Mode: native.Mode, Nlink: native.Nlink, Ino: native.Ino,
			Uid: native.Uid, Gid: native.Gid, Rdev: native.Rdev,
			Atimespec: syscall.Timespec(native.Atim), Mtimespec: syscall.Timespec(native.Mtim),
			Ctimespec: syscall.Timespec(native.Ctim), Birthtimespec: syscall.Timespec(native.Btim),
			Size: native.Size, Blocks: native.Blocks, Blksize: native.Blksize,
			Flags: native.Flags, Gen: native.Gen, Lspare: native.Lspare, Qspare: native.Qspare,
		}
	}
	return err
}
