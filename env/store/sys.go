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
	"unsafe"
)

const (
	renameNoreplace  = 1     // RENAME_NOREPLACE
	atRemovedir      = 0x200 // AT_REMOVEDIR
	atSymlinkNofollw = 0x100 // AT_SYMLINK_NOFOLLOW
	oPath            = 0x200000
	tmpfsMagic       = 0x01021994
)

func cstr(s string) (*byte, error) { return syscall.BytePtrFromString(s) }

// renameat2 renames with RENAME_NOREPLACE: EEXIST when newpath exists.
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
	_, _, e := syscall.Syscall6(syscall.SYS_NEWFSTATAT, uintptr(dirfd), uintptr(unsafe.Pointer(p)), uintptr(unsafe.Pointer(st)), atSymlinkNofollw, 0, 0)
	if e != 0 {
		return e
	}
	return nil
}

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
	fd, err := syscall.Openat(dirfd, path, syscall.O_RDONLY|syscall.O_CLOEXEC|syscall.O_NOFOLLOW, 0)
	if err == syscall.EACCES {
		var st syscall.Stat_t
		err = fstatat(dirfd, path, &st)
		if err == nil && st.Mode&syscall.S_IFMT == syscall.S_IFREG && st.Mode&0400 == 0 {
			mode := st.Mode & 07777
			err = syscall.Fchmodat(dirfd, path, mode|0400, 0)
			if err == nil {
				fd, err = syscall.Openat(dirfd, path, syscall.O_RDONLY|syscall.O_CLOEXEC|syscall.O_NOFOLLOW, 0)
				cerr := syscall.Fchmodat(dirfd, path, mode, 0)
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

// procStart returns field 22 of /proc/<pid>/stat (the start time in
// clock ticks since boot).
func procStart(pid int) (string, bool) {
	b, err := os.ReadFile("/proc/" + strconv.Itoa(pid) + "/stat")
	if err != nil {
		return "", false
	}
	s := string(b)
	i := strings.LastIndexByte(s, ')')
	if i < 0 {
		return "", false
	}
	// Fields after ")" start at field 3.
	f := strings.Fields(s[i+1:])
	if len(f) < 20 {
		return "", false
	}
	return f[19], true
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
