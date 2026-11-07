//go:build linux

package sandbox

import (
	"encoding/binary"
	"errors"
	"net"
	"os"
	"syscall"
)

// Control protocol between the host (*Sandbox) and the init process,
// spoken over a SOCK_SEQPACKET socketpair (fd 3 in the init process).
//
// A message is one or more packets; packet byte 0 is 1 on the last packet
// of a message and 0 otherwise, so messages larger than one packet (a big
// environment) are split instead of hitting the socket's datagram limit.
// File descriptors travel as SCM_RIGHTS on the first packet. The payload
// starts with an op byte followed by uvarint numbers and length-prefixed
// strings:
//
//	host -> init
//	  opSpawn    flags, dir, argc, argv..., envc, env..., nfiles, present[nfiles]  (fds: present files in order)
//	  opAck                                  after opPid, once the host has read the pidfd
//	  opShutdown
//	init -> host
//	  opReady    (fds: upper dir, merged root)
//	  opFail     message                     startup failed
//	  opPid      pid                         (fds: pidfd)
//	  opSpawnErr message
//	  opExit     pid, status                 a spawned child exited (128+signal when killed)
const (
	opSpawn    = 'S'
	opShutdown = 'Q'
	opAck      = 'A'
	opReady    = 'R'
	opFail     = 'F'
	opPid      = 'P'
	opSpawnErr = 'E'
	opExit     = 'X'

	flagSetsid  = 1
	flagSetctty = 2

	packetSize = 32 << 10 // payload bytes per packet, well under the default unix datagram limit
	maxMessage = 8 << 20  // bound on a reassembled message
	maxFDs     = 64       // bound on descriptors per message
)

var errProtocol = errors.New("sandbox: malformed control message")

type message struct {
	data []byte
	fds  []int
}

// conn is one end of the control socket. Reads and writes are each used by
// a single goroutine at a time (callers serialize writes).
type conn struct {
	c   *net.UnixConn
	buf []byte
	oob []byte
}

func newConn(f *os.File) (*conn, error) {
	c, err := net.FileConn(f)
	f.Close()
	if err != nil {
		return nil, err
	}
	uc, ok := c.(*net.UnixConn)
	if !ok {
		c.Close()
		return nil, errors.New("sandbox: control fd is not a unix socket")
	}
	return &conn{c: uc, buf: make([]byte, packetSize+1), oob: make([]byte, syscall.CmsgSpace(maxFDs*4))}, nil
}

func (c *conn) send(data []byte, fds ...int) error {
	if len(fds) > maxFDs {
		return errors.New("sandbox: too many file descriptors")
	}
	var oob []byte
	if len(fds) > 0 {
		oob = syscall.UnixRights(fds...)
	}
	pkt := make([]byte, 0, min(len(data), packetSize)+1)
	for {
		n := min(len(data), packetSize)
		last := n == len(data)
		pkt = pkt[:0]
		if last {
			pkt = append(pkt, 1)
		} else {
			pkt = append(pkt, 0)
		}
		pkt = append(pkt, data[:n]...)
		_, _, err := c.c.WriteMsgUnix(pkt, oob, nil)
		if err != nil {
			return err
		}
		oob = nil
		data = data[n:]
		if last {
			return nil
		}
	}
}

// recv returns the next message. Received descriptors are close-on-exec
// (Go reads with MSG_CMSG_CLOEXEC) and owned by the caller.
func (c *conn) recv() (message, error) {
	var m message
	for {
		n, oobn, flags, _, err := c.c.ReadMsgUnix(c.buf, c.oob)
		if oobn > 0 {
			fds, perr := parseRights(c.oob[:oobn])
			m.fds = append(m.fds, fds...)
			if perr != nil && err == nil {
				err = perr
			}
		}
		if err == nil && (n == 0 || flags&(syscall.MSG_TRUNC|syscall.MSG_CTRUNC) != 0 || len(m.data)+n > maxMessage) {
			err = errProtocol
		}
		if err != nil {
			closeFDs(m.fds)
			return message{}, err
		}
		m.data = append(m.data, c.buf[1:n]...)
		if c.buf[0] == 1 {
			return m, nil
		}
	}
}

func (c *conn) close() error { return c.c.Close() }

func parseRights(oob []byte) ([]int, error) {
	msgs, err := syscall.ParseSocketControlMessage(oob)
	if err != nil {
		return nil, err
	}
	var fds []int
	for i := range msgs {
		got, err := syscall.ParseUnixRights(&msgs[i])
		if err != nil {
			continue
		}
		fds = append(fds, got...)
	}
	return fds, nil
}

func closeFDs(fds []int) {
	for _, fd := range fds {
		syscall.Close(fd)
	}
}

// enc builds a payload.
type enc []byte

func (e enc) num(v uint64) enc { return binary.AppendUvarint(e, v) }

func (e enc) str(s string) enc { return append(e.num(uint64(len(s))), s...) }

func (e enc) strs(ss []string) enc {
	e = e.num(uint64(len(ss)))
	for _, s := range ss {
		e = e.str(s)
	}
	return e
}

// dec consumes a payload; the first error sticks and later reads return
// zero values.
type dec struct {
	b   []byte
	err error
}

func (d *dec) num() uint64 {
	if d.err != nil {
		return 0
	}
	v, n := binary.Uvarint(d.b)
	if n <= 0 {
		d.err = errProtocol
		return 0
	}
	d.b = d.b[n:]
	return v
}

func (d *dec) str() string {
	n := d.num()
	if d.err != nil {
		return ""
	}
	if n > uint64(len(d.b)) {
		d.err = errProtocol
		return ""
	}
	s := string(d.b[:n])
	d.b = d.b[n:]
	return s
}

func (d *dec) strs() []string {
	n := d.num()
	if d.err != nil || n > uint64(len(d.b)) {
		d.err = errProtocol
		return nil
	}
	out := make([]string, 0, n)
	for range n {
		out = append(out, d.str())
	}
	return out
}
