// Package term talks to the real terminal directly: termios via ioctl, the
// window size, an input decoder, a line editor and a single-write output
// buffer. No terminal library sits between Sting and the TTY.
package term

import (
	"os"
	"os/signal"
	"sync"
	"syscall"
	"unsafe"
)

func ioctl(fd int, req uint, arg unsafe.Pointer) error {
	_, _, e := syscall.Syscall(syscall.SYS_IOCTL, uintptr(fd), uintptr(req), uintptr(arg))
	if e != 0 {
		return e
	}
	return nil
}

// GetTermios reads fd's terminal attributes (TCGETS).
func GetTermios(fd int) (*syscall.Termios, error) {
	t := new(syscall.Termios)
	err := ioctl(fd, syscall.TCGETS, unsafe.Pointer(t))
	if err != nil {
		return nil, err
	}
	return t, nil
}

// SetTermios applies t to fd immediately (TCSETS).
func SetTermios(fd int, t *syscall.Termios) error {
	return ioctl(fd, syscall.TCSETS, unsafe.Pointer(t))
}

// IsTerminal reports whether fd is a terminal.
func IsTerminal(fd int) bool {
	_, err := GetTermios(fd)
	return err == nil
}

type winsize struct{ Row, Col, X, Y uint16 }

// GetSize returns fd's window size (TIOCGWINSZ).
func GetSize(fd int) (rows, cols uint16, err error) {
	var ws winsize
	err = ioctl(fd, syscall.TIOCGWINSZ, unsafe.Pointer(&ws))
	return ws.Row, ws.Col, err
}

// SetSize sets fd's window size (TIOCSWINSZ); on a PTY master the kernel
// then sends SIGWINCH to the slave's foreground process group.
func SetSize(fd int, rows, cols uint16) error {
	ws := winsize{Row: rows, Col: cols}
	return ioctl(fd, syscall.TIOCSWINSZ, unsafe.Pointer(&ws))
}

// RawMode returns t modified like cfmakeraw(3): no echo, no canonical
// line editing, no signals from keys, no output post-processing, 8-bit
// bytes delivered one at a time.
func RawMode(t syscall.Termios) syscall.Termios {
	t.Iflag &^= syscall.IGNBRK | syscall.BRKINT | syscall.PARMRK | syscall.ISTRIP |
		syscall.INLCR | syscall.IGNCR | syscall.ICRNL | syscall.IXON
	t.Oflag &^= syscall.OPOST
	t.Lflag &^= syscall.ECHO | syscall.ECHONL | syscall.ICANON | syscall.ISIG | syscall.IEXTEN
	t.Cflag &^= syscall.CSIZE | syscall.PARENB
	t.Cflag |= syscall.CS8
	t.Cc[syscall.VMIN] = 1
	t.Cc[syscall.VTIME] = 0
	return t
}

// Raw holds a terminal in raw mode and guarantees the original modes come
// back: on Restore, on SIGTERM/SIGHUP/SIGQUIT/SIGINT (then the process exits with
// 128+signal), and on a panic in any goroutine that defers Recover.
type Raw struct {
	fd    int
	orig  syscall.Termios
	once  sync.Once
	sigs  chan os.Signal
	extra func() // runs right before the modes are restored (e.g. reset scroll region)
	mu    sync.Mutex
}

// MakeRaw switches fd to raw mode and installs the restore guards.
func MakeRaw(fd int) (*Raw, error) {
	orig, err := GetTermios(fd)
	if err != nil {
		return nil, err
	}
	raw := RawMode(*orig)
	err = SetTermios(fd, &raw)
	if err != nil {
		return nil, err
	}
	r := &Raw{fd: fd, orig: *orig, sigs: make(chan os.Signal, 1)}
	signal.Notify(r.sigs, syscall.SIGTERM, syscall.SIGHUP, syscall.SIGQUIT, syscall.SIGINT)
	go r.watch()
	return r, nil
}

// Original returns the terminal modes from before MakeRaw (used as the
// starting modes of the shell's PTY).
func (r *Raw) Original() syscall.Termios { return r.orig }

// OnRestore registers f to run once, just before the modes are restored.
func (r *Raw) OnRestore(f func()) {
	r.mu.Lock()
	r.extra = f
	r.mu.Unlock()
}

func (r *Raw) watch() {
	sig, ok := <-r.sigs
	if !ok {
		return
	}
	r.Restore()
	s, _ := sig.(syscall.Signal)
	os.Exit(128 + int(s))
}

// Restore puts the original modes back. Safe to call many times and from
// any goroutine.
func (r *Raw) Restore() {
	r.once.Do(func() {
		r.mu.Lock()
		f := r.extra
		r.mu.Unlock()
		if f != nil {
			f()
		}
		_ = SetTermios(r.fd, &r.orig)
		signal.Stop(r.sigs)
		close(r.sigs)
	})
}

// Recover restores the terminal if the calling goroutine is panicking and
// re-panics. Use as `defer raw.Recover()` at the top of every goroutine
// that runs while the terminal is raw.
func (r *Raw) Recover() {
	v := recover()
	if v == nil {
		return
	}
	r.Restore()
	panic(v)
}
