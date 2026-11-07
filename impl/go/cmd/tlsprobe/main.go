package main

import (
	"context"
	"fmt"
	"net"
	"os"
	"time"

	"github.com/lambda-run/Sting/internal/vmwire"
)

func main() {
	dir := "/Users/secemp9/Sting/vmvz/image/tls/"
	rd := func(p string) []byte { b, _ := os.ReadFile(dir + p); return b }
	cliID := vmwire.TLSIdentity{CertificatePEM: rd("client.crt"), PrivateKeyPEM: rd("client.key"), PeerCertificatePEM: rd("broker.crt"), PeerName: "broker.sting.invalid"}
	srvID := vmwire.TLSIdentity{CertificatePEM: rd("broker.crt"), PrivateKeyPEM: rd("broker.key"), PeerCertificatePEM: rd("client.crt"), PeerName: "frontend.sting.invalid"}

	var binding vmwire.Binding
	for i := range binding.Session {
		binding.Session[i] = 0x11
		binding.Incarnation[i] = 0x22
	}
	contract := vmwire.Contract{Capabilities: vmwire.RequiredIsolation, MemoryBytes: 1 << 30, Pids: 64}
	budget := vmwire.ChannelBudget{AggregateBytes: vmwire.MaxWindowAggregate, PerChannelBytes: vmwire.MaxChannelWindow, Channels: vmwire.MaxWindowChannels}
	cliContract := vmwire.Contract2{Contract: contract, ChannelBudget: vmwire.ChannelBudget{AggregateBytes: 131072, PerChannelBytes: 65536, Channels: 3}}
	srvContract := vmwire.Contract2{Contract: contract, ChannelBudget: budget}

	os.Remove("/tmp/tlsprobe.sock")
	ln, err := net.Listen("unix", "/tmp/tlsprobe.sock")
	if err != nil {
		panic(err)
	}
	go func() {
		c, _ := ln.Accept()
		stream, err := vmwire.Establish2(context.Background(), c, true, srvID, binding, srvContract)
		fmt.Fprintln(os.Stderr, "server establish:", err)
		if stream != nil {
			fmt.Fprintln(os.Stderr, "server agreement:", stream.Agreement)
		}
	}()
	time.Sleep(100 * time.Millisecond)
	c, err := net.Dial("unix", "/tmp/tlsprobe.sock")
	if err != nil {
		panic(err)
	}
	stream, err := vmwire.Establish2(context.Background(), c, false, cliID, binding, cliContract)
	fmt.Fprintln(os.Stderr, "client establish:", err)
	if stream != nil {
		fmt.Fprintln(os.Stderr, "client agreement:", stream.Agreement)
	}
	time.Sleep(300 * time.Millisecond)
}
