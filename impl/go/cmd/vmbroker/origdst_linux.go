//go:build linux

package main

import (
	"net"
	"unsafe"

	"golang.org/x/sys/unix"
)

// origDstPort returns the original destination port of a REDIRECTed loopback
// connection — the port the sandbox actually asked for.
func origDstPort(c net.Conn) (uint16, error) {
	tc, ok := c.(*net.TCPConn)
	if !ok {
		return 0, nil
	}
	f, err := tc.SyscallConn()
	var port uint16
	var gerr error
	err = f.Control(func(fd uintptr) {
		var sa unix.RawSockaddrInet4
		l := uint32(unsafe.Sizeof(sa))
		_, _, errno := unix.Syscall6(unix.SYS_GETSOCKOPT, fd,
			unix.SOL_IP, unix.SO_ORIGINAL_DST,
			uintptr(unsafe.Pointer(&sa)), uintptr(unsafe.Pointer(&l)), 0)
		if errno != 0 {
			gerr = errno
			return
		}
		port = (sa.Port >> 8) | (sa.Port << 8)
	})
	if err != nil {
		return 0, err
	}
	return port, gerr
}
