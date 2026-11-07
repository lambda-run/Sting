package store

import (
	"crypto/rand"
	"encoding/hex"
	"errors"
	"os"
	"strconv"
	"strings"
	"sync"
	"syscall"
)

func cstr(s string) (*byte, error) { return syscall.BytePtrFromString(s) }

func retryEINTR(f func() error) error {
	for {
		err := f()
		if err != syscall.EINTR {
			return err
		}
	}
}

// openRead opens (dirfd, path) for reading. Objects keep their packaged
// modes, some without the owner's read bit (e.g. 4111): such a file is
// made owner-readable for the open and its mode restored at once.
func openRead(dirfd int, path string) (*os.File, error) {
	fd, err := openat(dirfd, path, syscall.O_RDONLY|syscall.O_CLOEXEC|syscall.O_NOFOLLOW, 0)
	if err == syscall.EACCES {
		var st syscall.Stat_t
		err = fstatat(dirfd, path, &st)
		if err == nil && st.Mode&syscall.S_IFMT == syscall.S_IFREG && st.Mode&0400 == 0 {
			mode := uint32(st.Mode) & 07777
			err = chmodat(dirfd, path, mode|0400)
			if err == nil {
				fd, err = openat(dirfd, path, syscall.O_RDONLY|syscall.O_CLOEXEC|syscall.O_NOFOLLOW, 0)
				cerr := chmodat(dirfd, path, mode)
				if err == nil && cerr != nil {
					syscall.Close(fd)
					err = cerr
				}
			}
		} else if err == nil {
			err = syscall.EACCES
		}
	}
	if err != nil {
		return nil, &os.PathError{Op: "open", Path: path, Err: err}
	}
	return os.NewFile(uintptr(fd), path), nil
}

var self = sync.OnceValue(func() string {
	pid := os.Getpid()
	st, _ := procStart(pid)
	return strconv.Itoa(pid) + "-" + st
})

// alive reports whether the "<pid>-<starttime>" prefix of a temp root or
// tmp/ name belongs to a running process.
func alive(name string) bool {
	pid, rest, ok := strings.Cut(name, "-")
	if !ok {
		return false
	}
	start, _, _ := strings.Cut(rest, "-")
	n, err := strconv.Atoi(pid)
	if err != nil || n <= 0 {
		return false
	}
	st, ok := procStart(n)
	return ok && st == start
}

// tmpName is "<pid>-<starttime>-<16 random hex>[-<purpose>]".
func tmpName(purpose string) string {
	var r [8]byte
	_, _ = rand.Read(r[:])
	n := self() + "-" + hex.EncodeToString(r[:])
	if purpose != "" {
		n += "-" + purpose
	}
	return n
}

// errnoIs reports whether err wraps errno e.
func errnoIs(err error, e syscall.Errno) bool { return errors.Is(err, e) }
