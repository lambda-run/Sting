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
	"net"
	"os"
	"time"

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
	workspace  = flag.String("workspace", "/var/sting/workspaces", "workspace root")
	sessionHex = flag.String("session", "", "16-byte session id hex")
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
	policy := vmwire.RequestPolicy{Binding: binding, Project: project,
		Environment: env, Baseline: base, Contract: contract,
		Allowed: uint8(*allowed)}

	fd, err := unix.Socket(unix.AF_VSOCK, unix.SOCK_STREAM, 0)
	if err != nil {
		fmt.Fprintln(os.Stderr, "vsock socket:", err)
		os.Exit(1)
	}
	sa := &unix.SockaddrVM{CID: unix.VMADDR_CID_ANY, Port: uint32(*port)}
	if err := unix.Bind(fd, sa); err != nil {
		fmt.Fprintln(os.Stderr, "vsock bind:", err)
		os.Exit(1)
	}
	if err := unix.Listen(fd, 8); err != nil {
		fmt.Fprintln(os.Stderr, "vsock listen:", err)
		os.Exit(1)
	}
	fmt.Fprintf(os.Stderr, "sting-vmbroker: listening on vsock :%d\n", *port)

	registry := vmwire.NewLeaseRegistry2()
	for {
		connFD, _, err := unix.Accept(fd)
		if err != nil {
			continue
		}
		go serve(connFD, identity, binding, policy, registry)
	}
}

func serve(connFD int, identity vmwire.TLSIdentity, binding vmwire.Binding,
	policy vmwire.RequestPolicy, registry *vmwire.LeaseRegistry2) {
	f := os.NewFile(uintptr(connFD), "vsock")
	conn, err := net.FileConn(f)
	f.Close()
	if err != nil {
		unix.Close(connFD)
		return
	}
	defer conn.Close()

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
		return
	}
	as, err := vmwire.NewAdmissionServer2(session)
	if err != nil {
		return
	}
	lease, err := registry.Issue(policy, time.Duration(*leaseTTL)*time.Second)
	if err != nil {
		return
	}
	brk := vmbroker.New(as, registry, lease, binding, *workspace)
	if brk == nil {
		return
	}
	_ = brk.Serve(context.Background())
}
