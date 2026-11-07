// sting-vmbroker — the production no-NIC guest's broker daemon. It opens one
// AF_VSOCK listener (the only host↔guest transport — no virtual NIC exists),
// performs the authenticated v2 hello on each accepted connection, and serves
// the serialized admission→lease→sandbox→reply dispatch per request.
//
// Args: --cert <pem> --key <pem> --peer-cert <pem> --peer-name <name>
//
//	--port <vsock-port> --workspace <dir> --session <16hex>
//	--incarnation <16hex> --project <32hex> --environment <32hex>
//	--baseline <32hex> --allowed <mask> --memory <bytes> --pids <n>
//	--lease-ttl <seconds>
package main

import (
	"context"
	"encoding/hex"
	"flag"
	"fmt"
	"io"
	"net"
	"os"
	"os/exec"
	"time"
	"unsafe"

	"github.com/lambda-run/Sting/internal/vmbroker"
	"github.com/lambda-run/Sting/internal/vmwire"
	"golang.org/x/sys/unix"
)

var (
	certPath   = flag.String("cert", "", "server TLS certificate PEM")
	keyPath    = flag.String("key", "", "server TLS private key PEM")
	peerPath   = flag.String("peer-cert", "", "client TLS certificate PEM")
	peerName   = flag.String("peer-name", "", "client TLS expected name")
	port       = flag.Uint("port", 1024, "AF_VSOCK listen port")
	sockPath   = flag.String("sock", "", "AF_UNIX listen path (overrides --port; for non-VZ hosts)")
	workspace  = flag.String("workspace", "/var/sting/workspaces", "workspace root")
	seedDir    = flag.String("seed", "", "toolchain dir copied into fresh workspaces")
	sessionHex = flag.String("session", "", "16-byte session id hex")
	targetHex  = flag.String("target", "", "16-byte policy target id hex")
	incHex     = flag.String("incarnation", "", "16-byte incarnation id hex")
	projectHex = flag.String("project", "", "32-byte project digest hex")
	envHex     = flag.String("environment", "", "32-byte environment digest hex")
	baseHex    = flag.String("baseline", "", "32-byte baseline digest hex")
	allowed    = flag.Uint("allowed", 0x1f, "allowed operation mask")
	memory     = flag.Uint64("memory", 1<<30, "memory bytes")
	pids       = flag.Uint("pids", 64, "pid limit")
	leaseTTL   = flag.Uint("lease-ttl", 3600, "lease TTL seconds")
)

func fixed16(hexs string, out *[16]byte) error {
	b, err := hex.DecodeString(hexs)
	if err != nil || len(b) != 16 {
		return fmt.Errorf("want 16-byte hex")
	}
	copy(out[:], b)
	return nil
}

func fixed32(hexs string, out *[32]byte) error {
	b, err := hex.DecodeString(hexs)
	if err != nil || len(b) != 32 {
		return fmt.Errorf("want 32-byte hex")
	}
	copy(out[:], b)
	return nil
}

func main() {
	flag.Parse()
	if *certPath == "" || *keyPath == "" || *peerPath == "" || *peerName == "" {
		fmt.Fprintln(os.Stderr, "cert/key/peer-cert/peer-name required")
		os.Exit(2)
	}
	var binding vmwire.Binding
	if err := fixed16(*sessionHex, &binding.Session); err != nil {
		fmt.Fprintln(os.Stderr, "session:", err)
		os.Exit(2)
	}
	if err := fixed16(*incHex, &binding.Incarnation); err != nil {
		fmt.Fprintln(os.Stderr, "incarnation:", err)
		os.Exit(2)
	}
	var target [16]byte
	if err := fixed16(*targetHex, &target); err != nil {
		fmt.Fprintln(os.Stderr, "target:", err)
		os.Exit(2)
	}

	cert, err := os.ReadFile(*certPath)
	if err != nil {
		fmt.Fprintln(os.Stderr, "cert:", err)
		os.Exit(2)
	}
	key, err := os.ReadFile(*keyPath)
	if err != nil {
		fmt.Fprintln(os.Stderr, "key:", err)
		os.Exit(2)
	}
	peer, err := os.ReadFile(*peerPath)
	if err != nil {
		fmt.Fprintln(os.Stderr, "peer-cert:", err)
		os.Exit(2)
	}
	identity := vmwire.TLSIdentity{CertificatePEM: cert, PrivateKeyPEM: key,
		PeerCertificatePEM: peer, PeerName: *peerName}

	var project, env, base [32]byte
	_ = fixed32(*projectHex, &project)
	_ = fixed32(*envHex, &env)
	_ = fixed32(*baseHex, &base)
	contract := vmwire.Contract{Capabilities: vmwire.RequiredIsolation,
		MemoryBytes: *memory, Pids: uint32(*pids)}
	policy := vmwire.RequestPolicy{Binding: binding, Target: target, Project: project,
		Environment: env, Baseline: base, Contract: contract,
		Allowed: uint8(*allowed)}

	if err := os.MkdirAll(*workspace, 0o755); err != nil {
		fmt.Fprintln(os.Stderr, "workspace:", err)
		os.Exit(1)
	}
	var fd int
	if *sockPath != "" {
		_ = os.Remove(*sockPath)
		var serr error
		fd, serr = unix.Socket(unix.AF_UNIX, unix.SOCK_STREAM, 0)
		if serr == nil {
			serr = unix.Bind(fd, &unix.SockaddrUnix{Name: *sockPath})
		}
		if serr == nil {
			serr = unix.Listen(fd, 8)
		}
		if serr != nil {
			fmt.Fprintln(os.Stderr, "unix listen:", serr)
			os.Exit(1)
		}
		fmt.Fprintf(os.Stderr, "sting-vmbroker: listening on unix %s\n", *sockPath)
	} else {
		var serr error
		fd, serr = unix.Socket(unix.AF_VSOCK, unix.SOCK_STREAM, 0)
		if serr == nil {
			serr = unix.Bind(fd, &unix.SockaddrVM{CID: unix.VMADDR_CID_ANY, Port: uint32(*port)})
		}
		if serr == nil {
			serr = unix.Listen(fd, 8)
		}
		if serr != nil {
			fmt.Fprintln(os.Stderr, "vsock listen:", serr)
			os.Exit(1)
		}
		fmt.Fprintf(os.Stderr, "sting-vmbroker: listening on vsock :%d\n", *port)
	}

	registry := vmwire.NewLeaseRegistry2()
	store := vmbroker.NewStore(*workspace)
	store.SeedDir = *seedDir
	go startLoopbackForward()
	for {
		connFD, _, err := unix.Accept(fd)
		if err != nil {
			continue
		}
		go serve(connFD, identity, binding, policy, registry, store)
	}
}

// loopbackForwardPort is where the broker-netns REDIRECT rule sends sandbox
// loopback traffic — one listener recovers the real destination with
// SO_ORIGINAL_DST and dials the host transport gateway.
const loopbackForwardPort = 40001
const loopbackHighPortFirst, loopbackHighPortLast = 32768, 65535

// startLoopbackForward bridges a network-enabled sandbox's loopback connects
// to the host. Guest loopback dest ports in the ephemeral range are REDIRECTed
// here; SO_ORIGINAL_DST recovers the real port, and the relay dials the Lima
// usernet gateway (which forwards to host 127.0.0.1) on that port.
func startLoopbackForward() {
	cmd := exec.Command("iptables", "-t", "nat", "-A", "OUTPUT", "-p", "tcp",
		"-d", "127.0.0.0/8", "--dport", fmt.Sprintf("%d:%d", loopbackHighPortFirst, loopbackHighPortLast),
		"-j", "REDIRECT", "--to-port", fmt.Sprint(loopbackForwardPort))
	if out, err := cmd.CombinedOutput(); err != nil {
		fmt.Fprintf(os.Stderr, "loopback redirect: %v: %s", err, out)
	}
	ln, err := net.Listen("tcp", fmt.Sprintf("127.0.0.1:%d", loopbackForwardPort))
	if err != nil {
		fmt.Fprintln(os.Stderr, "loopback forward listen:", err)
		return
	}
	for {
		c, err := ln.Accept()
		if err != nil {
			continue
		}
		go relayLoopback(c)
	}
}

// relayLoopback reads the REDIRECTed destination via SO_ORIGINAL_DST, dials
// the host through the usernet gateway, then shuttles bytes both ways.
func relayLoopback(c net.Conn) {
	defer c.Close()
	port, err := origDstPort(c)
	if err != nil || port == 0 {
		return
	}
	up, err := net.DialTimeout("tcp", fmt.Sprintf("192.168.5.2:%d", port), 10*time.Second)
	if err != nil {
		return
	}
	defer up.Close()
	go io.Copy(up, c)
	io.Copy(c, up)
}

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

// vsockAddr is a placeholder net.Addr — the wire layer never inspects
// addresses, it only needs Read/Write and deadlines.
type vsockAddr struct{}

func (vsockAddr) Network() string { return "vsock" }
func (vsockAddr) String() string  { return "vsock" }

// fileConn adapts *os.File — which already supports Read, Write and
// Set(Read|Write)Deadline on pollable sockets — to net.Conn. net.FileConn
// cannot be used: it resolves the family via getsockname and rejects
// AF_VSOCK.
type fileConn struct{ *os.File }

func (c *fileConn) Read(b []byte) (int, error)  { return c.File.Read(b) }
func (c *fileConn) Write(b []byte) (int, error) { return c.File.Write(b) }

func (c *fileConn) LocalAddr() net.Addr  { return vsockAddr{} }
func (c *fileConn) RemoteAddr() net.Addr { return vsockAddr{} }

func serve(connFD int, identity vmwire.TLSIdentity, binding vmwire.Binding,
	policy vmwire.RequestPolicy, registry *vmwire.LeaseRegistry2, store *vmbroker.Store) {
	// os.NewFile marks the poll.FD deadline-capable only when the fd is
	// already nonblocking; without it SetDeadline fails and every hello
	// times out as ErrHello.
	if err := unix.SetNonblock(connFD, true); err != nil {
		fmt.Fprintln(os.Stderr, "nonblock:", err)
		unix.Close(connFD)
		return
	}
	conn := &fileConn{os.NewFile(uintptr(connFD), "vsock")}
	defer conn.Close()
	fmt.Fprintln(os.Stderr, "sting-vmbroker: accepted vsock connection")

	contract := vmwire.Contract2{Contract: policy.Contract,
		ChannelBudget: vmwire.ChannelBudget{AggregateBytes: vmwire.MaxWindowAggregate,
			PerChannelBytes: vmwire.MaxChannelWindow, Channels: vmwire.MaxWindowChannels}}
	stream, err := vmwire.Establish2(context.Background(), conn, true, identity, binding, contract)
	if err != nil {
		fmt.Fprintln(os.Stderr, "establish:", err)
		return
	}
	session, err := vmwire.NewChannelSession2(stream, binding, true)
	if err != nil {
		fmt.Fprintln(os.Stderr, "session:", err)
		return
	}
	as, err := vmwire.NewAdmissionServer2(session)
	if err != nil {
		fmt.Fprintln(os.Stderr, "admission:", err)
		return
	}
	lease, err := registry.Issue(policy, time.Duration(*leaseTTL)*time.Second)
	if err != nil {
		fmt.Fprintln(os.Stderr, "lease:", err)
		return
	}
	// A dead connection must free the target/content lease: the registry
	// admits only one live lease per binding, and the next serialized
	// session cannot Issue while this one is held.
	defer lease.Revoke()
	brk := vmbroker.New(as, registry, lease, binding, store)
	if brk == nil {
		fmt.Fprintln(os.Stderr, "broker: nil")
		return
	}
	if err := brk.Serve(context.Background()); err != nil {
		fmt.Fprintln(os.Stderr, "serve:", err)
	}
}
