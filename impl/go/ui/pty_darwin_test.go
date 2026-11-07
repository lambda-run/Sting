//go:build darwin

package ui

import (
	"bytes"
	"errors"
	"os"
	"syscall"
	"testing"
	"unsafe"
)

func testIoctl(fd uintptr, req uint, arg unsafe.Pointer) error {
	_, _, errno := syscall.Syscall(syscall.SYS_IOCTL, fd, uintptr(req), uintptr(arg))
	if errno != 0 {
		return errno
	}
	return nil
}

// openTestPTY grants and unlocks a Darwin PTY (test copy of shell.openPTY)
// without linking a C runtime.
func openTestPTY(t *testing.T, rows, cols uint16) (*os.File, *os.File) {
	m, err := os.OpenFile("/dev/ptmx", os.O_RDWR|syscall.O_NOCTTY, 0)
	if err != nil {
		t.Fatal(err)
	}
	for _, request := range []uint{syscall.TIOCPTYGRANT, syscall.TIOCPTYUNLK} {
		err = testIoctl(m.Fd(), request, nil)
		if err != nil {
			t.Fatal(err)
		}
	}
	var name [128]byte
	err = testIoctl(m.Fd(), syscall.TIOCPTYGNAME, unsafe.Pointer(&name[0]))
	if err != nil {
		t.Fatal(err)
	}
	end := bytes.IndexByte(name[:], 0)
	if end <= 0 {
		t.Fatal(errors.New("ui: invalid PTY slave name"))
	}
	s, err := os.OpenFile(string(name[:end]), os.O_RDWR|syscall.O_NOCTTY, 0)
	if err != nil {
		t.Fatal(err)
	}
	ws := [4]uint16{rows, cols, 0, 0}
	syscall.Syscall(syscall.SYS_IOCTL, s.Fd(), syscall.TIOCSWINSZ, uintptr(unsafe.Pointer(&ws)))
	return m, s
}
