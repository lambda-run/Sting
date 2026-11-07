package shell

import (
	"bytes"
	"errors"
	"os"
	"syscall"
	"unsafe"
)

// openPTY grants and unlocks a Darwin PTY without linking a C runtime.
func openPTY() (master, slave *os.File, err error) {
	master, err = os.OpenFile("/dev/ptmx", os.O_RDWR|syscall.O_NOCTTY|syscall.O_CLOEXEC, 0)
	if err != nil {
		return nil, nil, err
	}
	defer func() {
		if err != nil {
			master.Close()
		}
	}()
	for _, request := range []uint{syscall.TIOCPTYGRANT, syscall.TIOCPTYUNLK} {
		err = ioctl(master, request, nil)
		if err != nil {
			return master, nil, err
		}
	}
	var name [128]byte
	err = ioctl(master, syscall.TIOCPTYGNAME, unsafe.Pointer(&name[0]))
	if err != nil {
		return master, nil, err
	}
	end := bytes.IndexByte(name[:], 0)
	if end <= 0 {
		err = errors.New("shell: invalid PTY slave name")
		return master, nil, err
	}
	slave, err = os.OpenFile(string(name[:end]), os.O_RDWR|syscall.O_NOCTTY|syscall.O_CLOEXEC, 0)
	return master, slave, err
}
