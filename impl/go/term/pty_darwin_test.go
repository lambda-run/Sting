package term

import (
	"bytes"
	"os"
	"syscall"
	"testing"
	"unsafe"
)

func testPTY(t *testing.T) (master, slave *os.File) {
	t.Helper()
	m, err := os.OpenFile("/dev/ptmx", os.O_RDWR|syscall.O_NOCTTY, 0)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { m.Close() })
	for _, request := range []uint{syscall.TIOCPTYGRANT, syscall.TIOCPTYUNLK} {
		err = ioctl(int(m.Fd()), request, nil)
		if err != nil {
			t.Fatal(err)
		}
	}
	var name [128]byte
	err = ioctl(int(m.Fd()), syscall.TIOCPTYGNAME, unsafe.Pointer(&name[0]))
	if err != nil {
		t.Fatal(err)
	}
	end := bytes.IndexByte(name[:], 0)
	if end < 0 {
		t.Fatal("PTY name is not NUL-terminated")
	}
	s, err := os.OpenFile(string(name[:end]), os.O_RDWR|syscall.O_NOCTTY, 0)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { s.Close() })
	return m, s
}
