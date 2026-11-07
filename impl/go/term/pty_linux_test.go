package term

import (
	"os"
	"strconv"
	"syscall"
	"testing"
	"unsafe"
)

func testPTY(t *testing.T) (master, slave *os.File) {
	t.Helper()
	m, err := os.OpenFile("/dev/ptmx", os.O_RDWR|syscall.O_NOCTTY, 0)
	if err != nil {
		t.Skip("no /dev/ptmx: ", err)
	}
	t.Cleanup(func() { m.Close() })
	var unlock int32
	err = ioctl(int(m.Fd()), syscall.TIOCSPTLCK, unsafe.Pointer(&unlock))
	if err != nil {
		t.Fatal(err)
	}
	var n uint32
	err = ioctl(int(m.Fd()), syscall.TIOCGPTN, unsafe.Pointer(&n))
	if err != nil {
		t.Fatal(err)
	}
	s, err := os.OpenFile("/dev/pts/"+strconv.Itoa(int(n)), os.O_RDWR|syscall.O_NOCTTY, 0)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { s.Close() })
	return m, s
}
