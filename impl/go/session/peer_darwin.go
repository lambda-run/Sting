package session

import (
	"errors"
	"fmt"
	"net"
	"syscall"
	"unsafe"
)

// LOCAL_PEERTOKEN (sys/un.h) returns the connection's immutable audit_token_t.
const localPeerToken = 0x006

// xucred is the versioned external representation in sys/ucred.h.
// Unlike the opaque audit token, its layout is a public kernel ABI.
type xucred struct {
	Version uint32
	UID     uint32
	NGroups int16
	Groups  [16]uint32
}

// Peer is the kernel-reported connecting identity. The audit token includes
// the process incarnation; authentication never looks up a potentially reused
// PID. Darwin has no Linux user-namespace identity to compare.
type Peer struct {
	UID   uint32
	PID   int32
	token [8]uint32
}

func PeerCred(conn *net.UnixConn) (Peer, error) {
	raw, err := conn.SyscallConn()
	if err != nil {
		return Peer{}, err
	}
	var token [8]uint32
	size := uint32(unsafe.Sizeof(token))
	var cred xucred
	credSize := uint32(unsafe.Sizeof(cred))
	var pid int
	var socketErr syscall.Errno
	var pidErr error
	err = raw.Control(func(fd uintptr) {
		_, _, socketErr = syscall.Syscall6(syscall.SYS_GETSOCKOPT, fd, 0, localPeerToken,
			uintptr(unsafe.Pointer(&token)), uintptr(unsafe.Pointer(&size)), 0)
		if socketErr == 0 {
			_, _, socketErr = syscall.Syscall6(syscall.SYS_GETSOCKOPT, fd, 0, 1, // LOCAL_PEERCRED
				uintptr(unsafe.Pointer(&cred)), uintptr(unsafe.Pointer(&credSize)), 0)
		}
		if socketErr == 0 {
			pid, pidErr = syscall.GetsockoptInt(int(fd), 0, 2) // LOCAL_PEERPID
		}
	})
	if err != nil {
		return Peer{}, err
	}
	if socketErr != 0 {
		return Peer{}, fmt.Errorf("session: Darwin peer credentials: %w", socketErr)
	}
	if pidErr != nil {
		return Peer{}, fmt.Errorf("session: LOCAL_PEERPID: %w", pidErr)
	}
	if size != uint32(unsafe.Sizeof(token)) || credSize != uint32(unsafe.Sizeof(cred)) || cred.Version != 0 || cred.NGroups < 0 || cred.NGroups > int16(len(cred.Groups)) {
		return Peer{}, errors.New("session: malformed Darwin peer credentials")
	}
	peer := Peer{UID: cred.UID, PID: int32(pid), token: token}
	err = (peerPolicy{}).check(peer)
	if err != nil {
		return Peer{}, err
	}
	return peer, nil
}

// Close is symmetric with Linux's pidfd-owning Peer; an audit token owns no fd.
func (p Peer) Close() {}

type peerPolicy struct{}

func newPeerPolicy() (peerPolicy, error) { return peerPolicy{}, nil }

// UID authorization is applied by the shared server. This only validates
// the kernel token; it does not invent a Darwin user-namespace boundary.
// Sandboxed execution must separately deny the host session transport.
func (p peerPolicy) check(peer Peer) error {
	if peer.PID <= 0 || peer.token == ([8]uint32{}) {
		return errors.New("session: invalid peer audit identity")
	}
	return nil
}
