// vzclient — the host frontend's client to the no-NIC VZ guest broker. It
// dials the Unix socket sting-vzlaunch bridges to the guest vsock and runs
// create → exec → diff → destroy through internal/vmclient — the same
// serialized chain the UI's st_rt sandbox calls use.
package main

import (
	"context"
	"encoding/hex"
	"flag"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"time"

	"github.com/lambda-run/Sting/internal/vmclient"
	"github.com/lambda-run/Sting/internal/vmwire"
)

var (
	sock       = flag.String("sock", defaultSockPath(), "host unix socket bridged to the guest vsock")
	certPath   = flag.String("cert", "", "client TLS certificate PEM")
	keyPath    = flag.String("key", "", "client TLS private key PEM")
	peerPath   = flag.String("peer-cert", "", "broker TLS certificate PEM")
	peerName   = flag.String("peer-name", "", "broker TLS expected name")
	sessionHex = flag.String("session", "", "16-byte session id hex")
	incHex     = flag.String("incarnation", "", "16-byte incarnation id hex")
	projectHex = flag.String("project", "", "32-byte project digest hex")
	envHex     = flag.String("environment", "", "32-byte environment digest hex")
	baseHex    = flag.String("baseline", "", "32-byte baseline digest hex")
	targetHex  = flag.String("target", "33333333333333333333333333333333", "16-byte sandbox target hex")
	argv       = flag.String("argv", "/bin/echo hello-vz", "exec argv")
	sharenet   = flag.Bool("sharenet", false, "create with ShareNetns flag")
)

func fixed16(hexs string, out *[16]byte) {
	b, _ := hex.DecodeString(hexs)
	copy(out[:], b)
}
func fixed32(hexs string, out *[32]byte) {
	b, _ := hex.DecodeString(hexs)
	copy(out[:], b)
}

func config(identity vmwire.TLSIdentity, binding vmwire.Binding,
	target [16]byte, project, env, base [32]byte) vmclient.Config {
	contract := vmwire.Contract{Capabilities: vmwire.RequiredIsolation,
		MemoryBytes: 1 << 30, Pids: 64}
	return vmclient.Config{
		Sock:     *sock,
		Identity: identity,
		Binding:  binding,
		Required: vmwire.Contract2{Contract: contract,
			ChannelBudget: vmwire.ChannelBudget{AggregateBytes: 131072,
				PerChannelBytes: 65536, Channels: 3}},
		Policy: vmwire.RequestPolicy{Binding: binding, Target: target,
			Project: project, Environment: env, Baseline: base,
			Contract: contract, Allowed: vmwire.AllOperations},
		LeaseTTL: time.Hour,
	}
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
	var target16 [16]byte
	fixed16(*targetHex, &target16)

	cert, _ := os.ReadFile(*certPath)
	key, _ := os.ReadFile(*keyPath)
	peer, _ := os.ReadFile(*peerPath)
	identity := vmwire.TLSIdentity{CertificatePEM: cert, PrivateKeyPEM: key,
		PeerCertificatePEM: peer, PeerName: *peerName}

	cfg := config(identity, binding, target16, project, env, base)
	ctx := context.Background()

	// Session 1: create + exec.
	c, err := vmclient.Connect(ctx, cfg)
	if err != nil {
		fmt.Fprintln(os.Stderr, "connect:", err)
		os.Exit(1)
	}
	var cr vmwire.BrokerReply
	if *sharenet {
		cr, err = c.CreateFlags(ctx, target16, project, env, vmwire.ShareNetns)
	} else {
		cr, err = c.Create(ctx, target16, project, env)
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, "create:", err)
		os.Exit(1)
	}
	fmt.Fprintf(os.Stderr, "create: admitted outcome=%v files=%d\n", cr.Outcome, cr.Files)

	parts := strings.Fields(*argv)
	ed, err := c.Exec(ctx, vmwire.BrokerRequest{Binding: binding, Target: target16,
		Operation: vmwire.ExecSandbox,
		Exec: &vmwire.ExecRequest{Stdin: 1, Stdout: 2, Stderr: 3, Cwd: "",
			Argv: parts,
			Env:  []vmwire.EnvEntry{{Name: "PATH", Value: "/bin:/usr/bin:/sbin"}}}},
		[]vmwire.WindowChannel{
			{ID: 1, Capacity: 4096, Direction: vmwire.WindowSend},
			{ID: 2, Capacity: 8192, Direction: vmwire.WindowReceive},
			{ID: 3, Capacity: 16384, Direction: vmwire.WindowReceive},
		})
	if err != nil {
		fmt.Fprintln(os.Stderr, "exec:", err)
		os.Exit(1)
	}
	var stdout, stderr strings.Builder
	_ = ed.GrantCredit(ctx, 2, 8192)
	_ = ed.GrantCredit(ctx, 3, 16384)
	_ = ed.SendEnd(ctx, 1)
	drained := map[uint32]bool{}
	for !ed.ChannelsSettled() {
		rerr := ed.Receive(ctx, func(ev vmwire.ChannelEvent2) error {
			if ev.Kind == vmwire.Data {
				switch ev.Channel {
				case 2:
					stdout.Write(ev.Data)
				case 3:
					stderr.Write(ev.Data)
				}
			}
			if ev.Kind == vmwire.End {
				drained[ev.Channel] = true
			}
			return nil
		})
		for ch := range drained {
			delete(drained, ch)
			if e := ed.SendDrained(ctx, ch); e != nil {
				rerr = e
			}
		}
		if rerr != nil {
			break
		}
	}
	fmt.Fprintf(os.Stderr, "exec stdout=%q stderr=%q settled=%v\n",
		stdout.String(), stderr.String(), ed.ChannelsSettled())
	reply, err := ed.WaitReply(ctx, time.Now().Add(time.Minute))
	if err != nil {
		fmt.Fprintln(os.Stderr, "exec reply:", err)
		os.Exit(1)
	}
	fmt.Fprintf(os.Stderr, "exec outcome=%v term=%v code=%d\n",
		reply.Outcome, reply.Termination, reply.ExitCode)
	c.Close()

	// Session 2: create + diff + destroy — the lease is free after the
	// first connection's EOF revoked it.
	c2, err := vmclient.Connect(ctx, cfg)
	if err != nil {
		fmt.Fprintln(os.Stderr, "connect2:", err)
		os.Exit(1)
	}
	defer c2.Close()
	if _, err := c2.Create(ctx, target16, project, env); err != nil {
		fmt.Fprintln(os.Stderr, "create2:", err)
		os.Exit(1)
	}
	dr, err := c2.Diff(ctx, target16, base)
	if err != nil {
		fmt.Fprintln(os.Stderr, "diff:", err)
		os.Exit(1)
	}
	fmt.Fprintf(os.Stderr, "diff: outcome=%v files=%d bytes=%d\n",
		dr.Outcome, dr.Files, dr.Bytes)
	if _, err := c2.Destroy(ctx, target16); err != nil {
		fmt.Fprintln(os.Stderr, "destroy:", err)
		os.Exit(1)
	}
	fmt.Fprintln(os.Stderr, "destroy: outcome=1")
}

func defaultSockPath() string {
	return filepath.Join(os.Getenv("HOME"), ".local", "share", "sting", "vmvz", "vz.sock")
}
