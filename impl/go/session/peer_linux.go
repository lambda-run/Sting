package session

import (
	"errors"
	"fmt"
	"net"
	"os"
	"strconv"
	"syscall"
)

// Linux constants absent from package syscall, identical on every
// architecture Sting builds for:
// reference/go-plan/repos/go.googlesource.com__sys/unix/zerrors_linux_amd64.go:375
// and zerrors_linux_arm64.go:373 (SO_PEERPIDFD); pidfd_send_signal as in
// sandbox/init.go (zsysnum_linux_amd64.go:346, zsysnum_linux_arm64.go:289).
const (
	soPeerPidfd        = 0x4d
	sysPidfdSendSignal = 424
)

// Peer is the kernel-reported identity of the process that connected
// (SO_PEERCRED, translated into this process's namespaces).
type Peer struct {
	UID uint32
	PID int32 // 0 when the peer's pid is not visible from here
	// pidfd pins the connecting process (SO_PEERPIDFD, Linux >= 6.5);
	// -1 when the kernel does not provide it.
	pidfd int
}

// PeerCred returns the identity of the process on the other end of conn.
// The caller must Close the result.
func PeerCred(conn *net.UnixConn) (Peer, error) {
	raw, err := conn.SyscallConn()
	if err != nil {
		return Peer{}, err
	}
	var cred *syscall.Ucred
	var credErr, pidfdErr error
	pidfd := -1
	err = raw.Control(func(fd uintptr) {
		cred, credErr = syscall.GetsockoptUcred(int(fd), syscall.SOL_SOCKET, syscall.SO_PEERCRED)
		pidfd, pidfdErr = syscall.GetsockoptInt(int(fd), syscall.SOL_SOCKET, soPeerPidfd)
	})
	if err != nil {
		return Peer{}, err
	}
	if credErr != nil {
		return Peer{}, fmt.Errorf("session: SO_PEERCRED: %w", credErr)
	}
	switch {
	case pidfdErr == nil:
		syscall.CloseOnExec(pidfd)
	case errors.Is(pidfdErr, syscall.ENOPROTOOPT):
		pidfd = -1 // kernel older than 6.5: the pid alone identifies the peer
	default:
		return Peer{}, fmt.Errorf("session: SO_PEERPIDFD: %w", pidfdErr)
	}
	return Peer{UID: cred.Uid, PID: cred.Pid, pidfd: pidfd}, nil
}

// Close releases the peer's pidfd.
func (p Peer) Close() {
	if p.pidfd >= 0 {
		syscall.Close(p.pidfd)
	}
}

// UserNamespace returns the user namespace of process pid as the kernel
// names it (readlink /proc/<pid>/ns/user, e.g. "user:[4026531837]").
func UserNamespace(pid int) (string, error) {
	return os.Readlink("/proc/" + strconv.Itoa(pid) + "/ns/user")
}

// SameNamespace is the containment check of spec/protocol.md §9: a peer
// is accepted only when its user namespace is the session's own. A peer
// whose namespace could not be read (nsErr) is refused as well.
func SameNamespace(pid int32, peerNS string, nsErr error, ownNS string) error {
	switch {
	case pid <= 0:
		return errors.New("session: peer pid is not visible from the session's pid namespace")
	case nsErr != nil:
		return fmt.Errorf("session: peer pid %d: cannot read its user namespace: %w", pid, nsErr)
	case peerNS != ownNS:
		return fmt.Errorf("session: peer pid %d is in user namespace %s, not the session's %s", pid, peerNS, ownNS)
	}
	return nil
}

// sameNamespace reads the peer's user namespace and applies
// SameNamespace. With a pidfd it then confirms the connecting process is
// still alive, so /proc/<pid> cannot have named a different process that
// reused the pid.
type peerPolicy struct {
	userNS string
}

func newPeerPolicy() (peerPolicy, error) {
	namespace, err := UserNamespace(os.Getpid())
	return peerPolicy{userNS: namespace}, err
}

func (s peerPolicy) check(p Peer) error {
	var ns string
	var nsErr error
	if p.PID > 0 {
		ns, nsErr = UserNamespace(int(p.PID))
	}
	err := SameNamespace(p.PID, ns, nsErr, s.userNS)
	if err != nil || p.pidfd < 0 {
		return err
	}
	_, _, errno := syscall.Syscall6(sysPidfdSendSignal, uintptr(p.pidfd), 0, 0, 0, 0, 0)
	if errno != 0 {
		return fmt.Errorf("session: peer pid %d exited before its namespace was verified: %w", p.PID, errno)
	}
	return nil
}
