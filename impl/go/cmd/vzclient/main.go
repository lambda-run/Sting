// vzclient — the host frontend's client to the no-NIC VZ guest broker. It
// dials the Unix socket sting-vzlaunch bridges to the guest vsock, performs
// the authenticated v2 hello, uploads a workspace manifest, and drives
// create → exec → diff → destroy — the same serialized chain the UI's
// st_rt sandbox calls use.
package main

import (
	"context"
		"encoding/hex"
	"flag"
	"fmt"
		"net"
	"os"
	"strings"
	"time"

	"github.com/lambda-run/Sting/internal/vmwire"
)

var (
	sock       = flag.String("sock", "/tmp/sting-vz.sock", "host unix socket bridged to the guest vsock")
	certPath   = flag.String("cert", "", "client TLS certificate PEM")
	keyPath    = flag.String("key", "", "client TLS private key PEM")
	peerPath   = flag.String("peer-cert", "", "broker TLS certificate PEM")
	peerName   = flag.String("peer-name", "", "broker TLS expected name")
	sessionHex = flag.String("session", "", "16-byte session id hex")
	incHex     = flag.String("incarnation", "", "16-byte incarnation id hex")
	projectHex = flag.String("project", "", "32-byte project digest hex")
	envHex     = flag.String("environment", "", "32-byte environment digest hex")
	baseHex    = flag.String("baseline", "", "32-byte baseline digest hex")
	upload     = flag.String("upload", "", "host file to upload as /bin/busybox")
	argv       = flag.String("argv", "/bin/busybox sh -c 'echo hello-from-guest && echo done > out.txt'", "exec argv (sh -c string)")
)

func fixed16(hexs string, out *[16]byte) {
	b, _ := hex.DecodeString(hexs)
	copy(out[:], b)
}
func fixed32(hexs string, out *[32]byte) {
	b, _ := hex.DecodeString(hexs)
	copy(out[:], b)
}

func main() {
	flag.Parse()
	var binding vmwire.Binding
	fixed16(*sessionHex, &binding.Session)
	fixed16(*incHex, &binding.Incarnation)
	var project, env, base [32]byte
	fixed32(*projectHex, &project)
	fixed32(*envHex, &env)
	fixed32(*baseHex, &base)

	cert, _ := os.ReadFile(*certPath)
	key, _ := os.ReadFile(*keyPath)
	peer, _ := os.ReadFile(*peerPath)
	identity := vmwire.TLSIdentity{CertificatePEM: cert, PrivateKeyPEM: key,
		PeerCertificatePEM: peer, PeerName: *peerName}

	target := [16]byte{}
	for i := range target {
		target[i] = 0x33
	}
	contract := vmwire.Contract{Capabilities: vmwire.RequiredIsolation,
		MemoryBytes: 1 << 30, Pids: 64}
	required := vmwire.Contract2{Contract: contract,
		ChannelBudget: vmwire.ChannelBudget{AggregateBytes: 131072,
			PerChannelBytes: 65536, Channels: 3}}
	policy := vmwire.RequestPolicy{Binding: binding, Target: target, Project: project,
		Environment: env, Baseline: base, Contract: contract,
		Allowed: vmwire.AllOperations}

	conn, err := net.Dial("unix", *sock)
	if err != nil {
		fmt.Fprintln(os.Stderr, "dial:", err)
		os.Exit(1)
	}
	defer conn.Close()

	ctx := context.Background()
	stream, err := vmwire.Establish2(ctx, conn, false, identity, binding, required)
	if err != nil {
		fmt.Fprintln(os.Stderr, "establish:", err)
		os.Exit(1)
	}
	session, err := vmwire.NewChannelSession2(stream, binding, false)
	if err != nil {
		fmt.Fprintln(os.Stderr, "session:", err)
		os.Exit(1)
	}
	ac, err := vmwire.NewAdmissionClient2(session)
	if err != nil {
		fmt.Fprintln(os.Stderr, "admission:", err)
		os.Exit(1)
	}
	grant := vmwire.RequestGrant{Policy: policy, Expires: time.Now().Add(time.Hour)}


	// create
	create := vmwire.BrokerRequest{Binding: binding, Target: target,
		Operation: vmwire.CreateSandbox,
		Create: &vmwire.CreateRequest{Contract: contract, Project: project,
			Environment: env}}
	d, err := ac.Admit(ctx, grant, create, nil)
	if err != nil || d != vmwire.AdmissionAccept2 {
		fmt.Fprintln(os.Stderr, "create admit:", d, err)
		os.Exit(1)
	}
	createReply, err := ac.ReceiveReply(ctx)
	if err != nil {
		fmt.Fprintln(os.Stderr, "create reply:", err)
		os.Exit(1)
	}
	fmt.Fprintf(os.Stderr, "create: admitted outcome=%v files=%d\n", createReply.Outcome, createReply.Files)

	// exec
	parts := strings.Fields(*argv)
	exec := vmwire.BrokerRequest{Binding: binding, Target: target,
		Operation: vmwire.ExecSandbox,
		Exec: &vmwire.ExecRequest{Stdin: 1, Stdout: 2, Stderr: 3, Cwd: "",
			Argv: parts,
			Env:  []vmwire.EnvEntry{{Name: "PATH", Value: "/bin:/usr/bin:/sbin"}}}}
	lanes := []vmwire.WindowChannel{
		{ID: 1, Capacity: 4096, Direction: vmwire.WindowSend},
		{ID: 2, Capacity: 8192, Direction: vmwire.WindowReceive},
		{ID: 3, Capacity: 16384, Direction: vmwire.WindowReceive},
	}
	d, err = ac.Admit(ctx, grant, exec, lanes)
	if err != nil || d != vmwire.AdmissionAccept2 {
		fmt.Fprintln(os.Stderr, "exec admit:", d, err)
		os.Exit(1)
	}
	ds, err := ac.TakeSession()
	if err != nil {
		fmt.Fprintln(os.Stderr, "take:", err)
		os.Exit(1)
	}
	chanKey := vmwire.ChannelKey{Binding: binding, Target: target, Request: 2}
	cd, err := vmwire.NewChannelData2(ds, chanKey)
	if err != nil {
		fmt.Fprintln(os.Stderr, "data:", err)
		os.Exit(1)
	}
	var stdout, stderr strings.Builder
	_ = cd.GrantCredit(ctx, 2, 8192)
	_ = cd.GrantCredit(ctx, 3, 16384)
	for {
		rerr := cd.Receive(ctx, func(ev vmwire.ChannelEvent2) error {
			switch ev.Channel {
			case 2:
				stdout.Write(ev.Data)
			case 3:
				stderr.Write(ev.Data)
			}
			return nil
		})
		if rerr != nil || cd.ChannelsSettled() {
			break
		}
	}
	fmt.Fprintf(os.Stderr, "exec stdout=%q stderr=%q\n", stdout.String(), stderr.String())
}
