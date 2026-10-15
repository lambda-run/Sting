package shell

import (
	"os"
	"strconv"
	"syscall"
	"unsafe"
)

// ioctl runs one ioctl on f without f.Fd(), which would switch the file
// to blocking mode and stop Close from interrupting a pending Read.
func ioctl(f *os.File, req uint, arg unsafe.Pointer) error {
	rc, err := f.SyscallConn()
	if err != nil {
		return err
	}
	var errno syscall.Errno
	err = rc.Control(func(fd uintptr) {
		_, _, errno = syscall.Syscall(syscall.SYS_IOCTL, fd, uintptr(req), uintptr(arg))
	})
	if err != nil {
		return err
	}
	if errno != 0 {
		return errno
	}
	return nil
}

// openPTY allocates a pseudo-terminal pair the way posix_openpt/grantpt/
// unlockpt/ptsname do on Linux (same ioctls as
// reference/go-plan/repos/creack__pty/pty_linux.go:13-55): open /dev/ptmx,
// clear the lock with TIOCSPTLCK, read the index with TIOCGPTN, open
// /dev/pts/N. Both ends are close-on-exec; the slave is dup2'ed onto the
// child's fds 0-2 by the spawner.
func openPTY() (master, slave *os.File, err error) {
	master, err = os.OpenFile("/dev/ptmx", os.O_RDWR|syscall.O_NOCTTY|syscall.O_CLOEXEC, 0)
	if err != nil {
		return nil, nil, err
	}
	var unlock int32
	err = ioctl(master, syscall.TIOCSPTLCK, unsafe.Pointer(&unlock))
	if err != nil {
		master.Close()
		return nil, nil, err
	}
	var n uint32
	err = ioctl(master, syscall.TIOCGPTN, unsafe.Pointer(&n))
	if err != nil {
		master.Close()
		return nil, nil, err
	}
	slave, err = os.OpenFile("/dev/pts/"+strconv.FormatUint(uint64(n), 10), os.O_RDWR|syscall.O_NOCTTY|syscall.O_CLOEXEC, 0)
	if err != nil {
		master.Close()
		return nil, nil, err
	}
	return master, slave, nil
}

// foregroundPgrp returns the PTY's foreground process group (TIOCGPGRP on
// the master reports the slave's).
func foregroundPgrp(master *os.File) (int, error) {
	var pgrp int32
	err := ioctl(master, syscall.TIOCGPGRP, unsafe.Pointer(&pgrp))
	return int(pgrp), err
}

type winsize struct{ Row, Col, X, Y uint16 }

// setWinsize sets a PTY's window size (TIOCSWINSZ).
func setWinsize(f *os.File, rows, cols uint16) error {
	ws := winsize{Row: rows, Col: cols}
	return ioctl(f, syscall.TIOCSWINSZ, unsafe.Pointer(&ws))
}

// TakeTypeahead removes and returns input that is queued on the PTY but
// was never read: keys typed during passthrough after the command stopped
// reading. Without this they would sit in the tty and surface in the next
// program that reads stdin. Call it only between commands (bash is then
// reading fd 3, not the tty). The bytes have been through the PTY's input
// processing (Enter arrives as "\n" with ICRNL).
func (s *Shell) TakeTypeahead() ([]byte, error) {
	inc := s.current()
	if inc.pts == "" {
		return nil, nil
	}
	f, err := os.OpenFile(inc.pts, os.O_RDWR|syscall.O_NOCTTY|syscall.O_NONBLOCK|syscall.O_CLOEXEC, 0)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	var t syscall.Termios
	err = ioctl(f, syscall.TCGETS, unsafe.Pointer(&t))
	if err != nil {
		return nil, err
	}
	// In canonical mode a partial line is not readable; switch to
	// non-canonical, non-blocking reads for the drain, then restore.
	raw := t
	raw.Lflag &^= syscall.ICANON
	raw.Cc[syscall.VMIN], raw.Cc[syscall.VTIME] = 0, 0
	err = ioctl(f, syscall.TCSETS, unsafe.Pointer(&raw))
	if err != nil {
		return nil, err
	}
	var out []byte
	buf := make([]byte, 4096)
	for len(out) < 1<<20 {
		n, rerr := syscall.Read(rawFd(f), buf)
		if n <= 0 || rerr != nil {
			break
		}
		out = append(out, buf[:n]...)
	}
	err = ioctl(f, syscall.TCSETS, unsafe.Pointer(&t))
	return out, err
}

// rawFd returns f's descriptor without f.Fd()'s switch to blocking mode
// (f is opened O_NONBLOCK and only used for this drain).
func rawFd(f *os.File) int {
	fd := -1
	rc, err := f.SyscallConn()
	if err == nil {
		rc.Control(func(p uintptr) { fd = int(p) })
	}
	return fd
}
