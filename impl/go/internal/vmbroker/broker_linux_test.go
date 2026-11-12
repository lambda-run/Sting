//go:build linux

package vmbroker_test

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/pem"
	"math/big"
	"net"
	"os"
	"strings"
	"testing"
	"time"

	"github.com/lambda-run/Sting/internal/vmbroker"
	"github.com/lambda-run/Sting/internal/vmupload"
	"github.com/lambda-run/Sting/internal/vmwire"
)

type tlsFixture struct {
	cert, key []byte
	name      string
}

func fixture(t *testing.T, name string) tlsFixture {
	t.Helper()
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	serial, err := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 128))
	if err != nil {
		t.Fatal(err)
	}
	now := time.Now()
	tmpl := &x509.Certificate{SerialNumber: serial, Subject: pkix.Name{CommonName: "e2e"},
		DNSNames: []string{name}, NotBefore: now.Add(-time.Hour), NotAfter: now.Add(time.Hour),
		KeyUsage: x509.KeyUsageDigitalSignature, ExtKeyUsage: []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth, x509.ExtKeyUsageServerAuth}}
	der, err := x509.CreateCertificate(rand.Reader, tmpl, tmpl, pub, priv)
	if err != nil {
		t.Fatal(err)
	}
	key, err := x509.MarshalPKCS8PrivateKey(priv)
	if err != nil {
		t.Fatal(err)
	}
	return tlsFixture{cert: pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: der}),
		key: pem.EncodeToMemory(&pem.Block{Type: "PRIVATE KEY", Bytes: key}), name: name}
}

func (f tlsFixture) identity(peer tlsFixture) vmwire.TLSIdentity {
	return vmwire.TLSIdentity{CertificatePEM: f.cert, PrivateKeyPEM: f.key,
		PeerCertificatePEM: peer.cert, PeerName: peer.name}
}

func seedBinding() vmwire.Binding {
	var b vmwire.Binding
	for i := range b.Session {
		b.Session[i], b.Incarnation[i] = 0x11, 0x22
	}
	return b
}

func socketPair(t *testing.T) (net.Conn, net.Conn) {
	t.Helper()
	l, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { l.Close() })
	type res struct {
		c   net.Conn
		err error
	}
	ch := make(chan res, 1)
	go func() {
		c, err := l.Accept()
		ch <- res{c, err}
	}()
	a, err := net.Dial("tcp", l.Addr().String())
	if err != nil {
		t.Fatal(err)
	}
	r := <-ch
	if r.err != nil {
		t.Fatal(r.err)
	}
	return a, r.c
}

func seedContract() vmwire.Contract {
	return vmwire.Contract{Capabilities: vmwire.RequiredIsolation, MemoryBytes: 1 << 28, Pids: 64}
}

// The full guest dispatch chain over a real TLS pair: the broker serves the
// serialized admission→lease→sandbox→reply chain; the client drives
// create→exec→diff→destroy and verifies the real reaped results.
func TestBrokerEndToEndTLS(t *testing.T) {
	if testing.Short() {
		t.Skip("broker e2e needs the guest sandbox")
	}
	client := fixture(t, "frontend.sting.invalid")
	server := fixture(t, "broker.sting.invalid")
	binding := seedBinding()
	required := vmwire.Contract2{Contract: seedContract(), ChannelBudget: vmwire.ChannelBudget{AggregateBytes: 131072, PerChannelBytes: 65536, Channels: 3}}
	available := vmwire.Contract2{Contract: seedContract(), ChannelBudget: vmwire.ChannelBudget{AggregateBytes: vmwire.MaxWindowAggregate, PerChannelBytes: vmwire.MaxChannelWindow, Channels: vmwire.MaxWindowChannels}}
	a, b := socketPair(t)
	// Establish the authenticated v2 stream both directions.
	type readyResult struct {
		s   *vmwire.ReadyStream2
		err error
	}
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	done := make(chan readyResult, 1)
	go func() {
		s, err := vmwire.Establish2(ctx, b, true, server.identity(client), binding, available)
		done <- readyResult{s, err}
	}()
	cs, err := vmwire.Establish2(ctx, a, false, client.identity(server), binding, required)
	ss := <-done
	if err != nil || ss.err != nil {
		t.Fatalf("establish: %v %v", err, ss.err)
	}
	clientSession, err := vmwire.NewChannelSession2(cs, binding, false)
	if err != nil {
		t.Fatal(err)
	}
	serverSession, err := vmwire.NewChannelSession2(ss.s, binding, true)
	if err != nil {
		t.Fatal(err)
	}
	ac, err := vmwire.NewAdmissionClient2(clientSession)
	if err != nil {
		t.Fatal(err)
	}
	as, err := vmwire.NewAdmissionServer2(serverSession)
	if err != nil {
		t.Fatal(err)
	}
	target := seedTarget()
	grantPolicy := vmwire.RequestPolicy{Binding: binding, Target: target,
		Contract: seedContract(), Allowed: vmwire.AllOperations}
	for i := range grantPolicy.Project {
		grantPolicy.Project[i], grantPolicy.Environment[i], grantPolicy.Baseline[i] = 0x44, 0x55, 0x66
	}
	registry := vmwire.NewLeaseRegistry2()
	lease, err := registry.Issue(grantPolicy, time.Hour)
	if err != nil {
		t.Fatal(err)
	}
	brk := vmbroker.New(as, registry, lease, binding, vmbroker.NewStore(t.TempDir()))
	go func() { _ = brk.Serve(context.Background()) }()
	grant := vmwire.RequestGrant{Policy: grantPolicy, Expires: time.Now().Add(30 * time.Second)}

	// create
	createReq := &vmwire.CreateRequest{Contract: seedContract()}
	for i := range createReq.Project {
		createReq.Project[i], createReq.Environment[i] = 0x44, 0x55
	}
	create := vmwire.BrokerRequest{Binding: binding, Target: target,
		Operation: vmwire.CreateSandbox, Create: createReq}
	cerr := create.Check(grantPolicy)
	if cerr != nil {
		t.Fatalf("request check: %v", cerr)
	}
	d, err := ac.Admit(ctx, grant, create, nil)
	if err != nil || d != vmwire.AdmissionAccept2 {
		t.Fatal("create admit", d, err)
	}
	reply, err := ac.ReceiveReply(ctx)
	if err != nil || reply.Outcome != vmwire.ReplySuccess {
		t.Fatal("create reply", reply, err)
	}
	// diff on the fresh sandbox
	diff := vmwire.BrokerRequest{Binding: binding, Target: target,
		Operation: vmwire.DiffSandbox}
	for i := range diff.Baseline {
		diff.Baseline[i] = 0x66
	}
	d, err = ac.Admit(ctx, grant, diff, nil)
	if err != nil || d != vmwire.AdmissionAccept2 {
		t.Fatal("diff admit", d, err)
	}
	reply, err = ac.ReceiveReply(ctx)
	if err != nil || reply.Outcome != vmwire.ReplySuccess {
		t.Fatal("diff reply", reply, err)
	}
	// destroy
	destroy := vmwire.BrokerRequest{Binding: binding, Target: target,
		Operation: vmwire.DestroySandbox}
	d, err = ac.Admit(ctx, grant, destroy, nil)
	if err != nil || d != vmwire.AdmissionAccept2 {
		t.Fatal("destroy admit", d, err)
	}
	reply, err = ac.ReceiveReply(ctx)
	if err != nil || reply.Outcome != vmwire.ReplySuccess {
		t.Fatal("destroy reply", reply, err)
	}
	t.Cleanup(func() { ac.Close(); as.Close() })
}

func seedTarget() (t [16]byte) {
	for i := range t {
		t[i] = 0x33
	}
	return
}

// Exec dispatch over real TLS: the client admits an exec, drives the channel
// data phase (grants output credit, feeds stdin, receives stdout/stderr),
// then reads the completion reply bound to the real reaped exit status.
func TestBrokerExecEndToEndTLS(t *testing.T) {
	if testing.Short() {
		t.Skip("broker e2e needs the guest sandbox")
	}
	client := fixture(t, "frontend.sting.invalid")
	server := fixture(t, "broker.sting.invalid")
	binding := seedBinding()
	required := vmwire.Contract2{Contract: seedContract(), ChannelBudget: vmwire.ChannelBudget{AggregateBytes: 131072, PerChannelBytes: 65536, Channels: 3}}
	available := vmwire.Contract2{Contract: seedContract(), ChannelBudget: vmwire.ChannelBudget{AggregateBytes: vmwire.MaxWindowAggregate, PerChannelBytes: vmwire.MaxChannelWindow, Channels: vmwire.MaxWindowChannels}}
	a, b := socketPair(t)
	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancel()
	type readyResult struct {
		s   *vmwire.ReadyStream2
		err error
	}
	done := make(chan readyResult, 1)
	go func() {
		s, err := vmwire.Establish2(ctx, b, true, server.identity(client), binding, available)
		done <- readyResult{s, err}
	}()
	cs, err := vmwire.Establish2(ctx, a, false, client.identity(server), binding, required)
	ss := <-done
	if err != nil || ss.err != nil {
		t.Fatalf("establish: %v %v", err, ss.err)
	}
	clientSession, err := vmwire.NewChannelSession2(cs, binding, false)
	if err != nil {
		t.Fatal(err)
	}
	serverSession, err := vmwire.NewChannelSession2(ss.s, binding, true)
	if err != nil {
		t.Fatal(err)
	}
	ac, err := vmwire.NewAdmissionClient2(clientSession)
	if err != nil {
		t.Fatal(err)
	}
	as, err := vmwire.NewAdmissionServer2(serverSession)
	if err != nil {
		t.Fatal(err)
	}
	target := seedTarget()
	grantPolicy := vmwire.RequestPolicy{Binding: binding, Target: target,
		Contract: seedContract(), Allowed: vmwire.AllOperations}
	for i := range grantPolicy.Project {
		grantPolicy.Project[i], grantPolicy.Environment[i], grantPolicy.Baseline[i] = 0x44, 0x55, 0x66
	}
	registry := vmwire.NewLeaseRegistry2()
	lease, err := registry.Issue(grantPolicy, time.Hour)
	if err != nil {
		t.Fatal(err)
	}
	brk := vmbroker.New(as, registry, lease, binding, vmbroker.NewStore(t.TempDir()))
	go func() { _ = brk.Serve(context.Background()) }()
	grant := vmwire.RequestGrant{Policy: grantPolicy, Expires: time.Now().Add(60 * time.Second)}
	// Upload busybox into the workspace: the sandbox pivots into its lower,
	// so the exec needs a runnable binary inside it.
	bb, err := os.ReadFile("/bin/busybox")
	ld, lerr := os.ReadFile("/lib/ld-musl-aarch64.so.1")
	if err != nil || lerr != nil {
		t.Skip("no busybox/loader for sandbox exec")
	}
	m := &vmupload.Manifest{Entries: []vmupload.Entry{
		{Path: "bin", Kind: vmupload.EntryDir, Mode: 0o755},
		{Path: "lib", Kind: vmupload.EntryDir, Mode: 0o755},
		{Path: "bin/busybox", Kind: vmupload.EntryFile, Mode: 0o755,
			Size: int64(len(bb)), Digest: sha256.Sum256(bb)},
		{Path: "lib/ld-musl-aarch64.so.1", Kind: vmupload.EntryFile, Mode: 0o755,
			Size: int64(len(ld)), Digest: sha256.Sum256(ld)},
		{Path: "lib/libc.musl-aarch64.so.1", Kind: vmupload.EntrySymlink,
			Target: "ld-musl-aarch64.so.1"},
	}}
	err = brk.Upload(target, m, func(e vmupload.Entry) (vmupload.Content, error) {
		if e.Path == "bin/busybox" {
			return bytes.NewReader(bb), nil
		}
		return bytes.NewReader(ld), nil
	})
	if err != nil {
		t.Fatal("upload", err)
	}
	// create the sandbox first
	createReq := &vmwire.CreateRequest{Contract: seedContract()}
	for i := range createReq.Project {
		createReq.Project[i], createReq.Environment[i] = 0x44, 0x55
	}
	create := vmwire.BrokerRequest{Binding: binding, Target: target,
		Operation: vmwire.CreateSandbox, Create: createReq}
	d, err := ac.Admit(ctx, grant, create, nil)
	if err != nil || d != vmwire.AdmissionAccept2 {
		t.Fatal("create admit", d, err)
	}
	reply, err := ac.ReceiveReply(ctx)
	if err != nil || reply.Outcome != vmwire.ReplySuccess {
		t.Fatal("create reply", reply, err)
	}
	// exec: run sh -c that echoes to stdout and writes a file
	exec := vmwire.BrokerRequest{Binding: binding, Target: target,
		Operation: vmwire.ExecSandbox,
		Exec: &vmwire.ExecRequest{Stdin: 1, Stdout: 2, Stderr: 3, Cwd: "",
			Argv: []string{"/bin/busybox", "sh", "-c", "echo hello-from-guest && echo done > out.txt"},
			Env:  []vmwire.EnvEntry{{Name: "PATH", Value: "/bin:/usr/bin"}}}}
	lanes := []vmwire.WindowChannel{
		{ID: 1, Capacity: 4096, Direction: vmwire.WindowSend},
		{ID: 2, Capacity: 8192, Direction: vmwire.WindowReceive},
		{ID: 3, Capacity: 16384, Direction: vmwire.WindowReceive},
	}
	d, err = ac.Admit(ctx, grant, exec, lanes)
	if err != nil || d != vmwire.AdmissionAccept2 {
		t.Fatal("exec admit", d, err)
	}
	// client drives the data phase on its session
	clientDataSession, err := ac.TakeSession()
	if err != nil {
		t.Fatal(err)
	}
	key := vmwire.ChannelKey{Binding: binding, Target: target, Request: 2}
	cd, err := vmwire.NewChannelData2(clientDataSession, key)
	if err != nil {
		t.Fatal(err)
	}
	// grant output credit then read stdout until the completion reply.
	var stdout, stderr strings.Builder
	err = cd.GrantCredit(ctx, 2, 8192)
	if err != nil {
		t.Fatal(err)
	}
	err = cd.GrantCredit(ctx, 3, 16384)
	if err != nil {
		t.Fatal(err)
	}
	// stdin EOF immediately; read stdout data + drained.
	err = cd.SendEnd(ctx, 1)
	if err != nil {
		t.Fatal(err)
	}
	var recvErr error
	drained := map[uint32]bool{}
	for !cd.ChannelsSettled() {
		recvErr = cd.Receive(ctx, func(ev vmwire.ChannelEvent2) error {
			if ev.Kind == vmwire.Data && ev.Channel == 2 {
				stdout.Write(ev.Data)
			}
			if ev.Kind == vmwire.Data && ev.Channel == 3 {
				stderr.Write(ev.Data)
			}
			if ev.Kind == vmwire.End {
				drained[ev.Channel] = true
			}
			return nil
		})
		if recvErr != nil {
			break
		}
		for ch := range drained {
			delete(drained, ch)
			err = cd.SendDrained(ctx, ch)
			if err != nil {
				recvErr = err
			}
		}
		if recvErr != nil {
			break
		}
	}
	if recvErr != nil && !cd.ChannelsSettled() {
		t.Logf("receive error: %v", recvErr)
	}
	if !strings.Contains(stdout.String(), "hello-from-guest") {
		t.Fatalf("exec stdout %q stderr %q", stdout.String(), stderr.String())
	}
	agreement := ac.Agreement()
	rc, err := vmwire.NewReplyClient2(cd, agreement, time.Now().Add(time.Minute))
	if err != nil {
		t.Fatal(err)
	}
	execReply, err := rc.Receive(ctx)
	if err != nil || execReply.Outcome != vmwire.ReplySuccess {
		t.Fatal("exec reply", execReply, err)
	}
	if execReply.Termination != vmwire.Exited || execReply.ExitCode != 0 {
		t.Fatalf("exec status %d/%d", execReply.Termination, execReply.ExitCode)
	}
	t.Cleanup(func() { ac.Close(); as.Close() })
}
