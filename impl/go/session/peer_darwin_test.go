package session

import (
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"testing"
)

func TestDarwinDisconnectedPeerRejected(t *testing.T) {
	// A short owned directory avoids Darwin's 104-byte Unix socket limit.
	dir, err := os.MkdirTemp("", "sting-peer-")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { os.RemoveAll(dir) })
	path := filepath.Join(dir, "p.sock")
	listener, err := net.ListenUnix("unix", &net.UnixAddr{Name: path, Net: "unix"})
	if err != nil {
		t.Fatal(err)
	}
	defer listener.Close()
	child := exec.Command(os.Args[0])
	child.Env = append(os.Environ(), peerProbeEnv+"="+path)
	out, err := child.CombinedOutput()
	if err != nil {
		t.Fatalf("peer child: %v: %s", err, out)
	}
	// The process is reaped before credentials are queried. Darwin refuses
	// peer credentials after disconnect: fail closed, never fall back to
	// looking up a now-reusable PID.
	conn, err := listener.AcceptUnix()
	if err != nil {
		t.Fatal(err)
	}
	defer conn.Close()
	_, err = PeerCred(conn)
	if err == nil {
		t.Fatal("disconnected socket supplied credentials")
	}
	conn.Close()
	_, err = PeerCred(conn)
	if err == nil {
		t.Fatal("closed socket supplied credentials")
	}
}

func TestDarwinInvalidAuditIdentityRejected(t *testing.T) {
	for _, peer := range []Peer{{}, {UID: uint32(os.Getuid()), PID: int32(os.Getpid())}} {
		err := (peerPolicy{}).check(peer)
		if err == nil {
			t.Fatalf("invalid identity accepted: %+v", peer)
		}
	}
}
