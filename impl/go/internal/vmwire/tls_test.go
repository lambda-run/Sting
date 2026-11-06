package vmwire

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/json"
	"encoding/pem"
	"errors"
	"fmt"
	"io"
	"math/big"
	"net"
	"strings"
	"testing"
	"time"
)

type tlsFixture struct {
	cert, key []byte
	name      string
}

func newTLSFixture(t *testing.T, name string, expired bool) tlsFixture {
	t.Helper()
	public, private, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	serial, err := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 128))
	if err != nil {
		t.Fatal(err)
	}
	now := time.Now()
	template := &x509.Certificate{
		SerialNumber: serial, Subject: pkix.Name{CommonName: "fixture, never an authorization source"},
		DNSNames: []string{name}, NotBefore: now.Add(-time.Hour), NotAfter: now.Add(time.Hour),
		KeyUsage:    x509.KeyUsageDigitalSignature,
		ExtKeyUsage: []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth, x509.ExtKeyUsageServerAuth},
	}
	if expired {
		template.NotAfter = now.Add(-time.Minute)
	}
	der, err := x509.CreateCertificate(rand.Reader, template, template, public, private)
	if err != nil {
		t.Fatal(err)
	}
	key, err := x509.MarshalPKCS8PrivateKey(private)
	if err != nil {
		t.Fatal(err)
	}
	return tlsFixture{
		cert: pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: der}),
		key:  pem.EncodeToMemory(&pem.Block{Type: "PRIVATE KEY", Bytes: key}), name: name,
	}
}

func (f tlsFixture) identity(peer tlsFixture) TLSIdentity {
	return TLSIdentity{CertificatePEM: f.cert, PrivateKeyPEM: f.key, PeerCertificatePEM: peer.cert, PeerName: peer.name}
}

type tlsResult struct {
	conn *tls.Conn
	err  error
}

func tlsSockets(t *testing.T) (net.Conn, net.Conn) {
	t.Helper()
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer listener.Close()
	listener.(*net.TCPListener).SetDeadline(time.Now().Add(2 * time.Second))
	a, err := net.DialTimeout("tcp", listener.Addr().String(), time.Second)
	if err != nil {
		t.Fatal(err)
	}
	b, err := listener.Accept()
	if err != nil {
		a.Close()
		t.Fatal(err)
	}
	t.Cleanup(func() { a.Close(); b.Close() })
	return a, b
}

func tlsPair(t *testing.T, client, server TLSIdentity) (tlsResult, tlsResult) {
	t.Helper()
	a, b := tlsSockets(t)
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	done := make(chan tlsResult, 1)
	go func() {
		conn, err := AuthenticatedTLS(ctx, b, true, server)
		done <- tlsResult{conn, err}
	}()
	conn, err := AuthenticatedTLS(ctx, a, false, client)
	return tlsResult{conn, err}, <-done
}

func TestMutualPinnedTLSAndFraming(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	c, s := tlsPair(t, client.identity(server), server.identity(client))
	if c.err != nil || s.err != nil {
		t.Fatalf("mutual authentication: client=%v server=%v", c.err, s.err)
	}
	for _, conn := range []*tls.Conn{c.conn, s.conn} {
		state := conn.ConnectionState()
		if state.Version != tls.VersionTLS13 || state.NegotiatedProtocol != BrokerALPN || state.DidResume {
			t.Fatal("transport policy not negotiated", state.Version, state.NegotiatedProtocol)
		}
		conn.SetDeadline(time.Now().Add(time.Second))
	}
	data := wire(t, 1, "authenticated, not authorized")
	written := make(chan error, 1)
	go func() { _, err := c.conn.Write(data); written <- err }()
	frame, err := NewDecoder(s.conn).ReadFrame()
	if err != nil || string(frame.Payload) != "authenticated, not authorized" {
		t.Fatalf("framed TLS payload: %q (%v)", frame.Payload, err)
	}
	err = <-written
	if err != nil {
		t.Fatal(err)
	}
}

func TestMutualTLSRejectsUnpinnedAndExpiredPeers(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	impostor := newTLSFixture(t, server.name, false)
	expired := newTLSFixture(t, server.name, true)
	for _, tc := range []struct {
		name         string
		client       TLSIdentity
		server       TLSIdentity
		rejectClient bool
	}{
		{"wrong-server-pin", client.identity(server), impostor.identity(client), true},
		{"wrong-client-pin", impostor.identity(server), server.identity(client), false},
		{"expired-server", client.identity(expired), expired.identity(client), true},
		{"expired-client", expired.identity(server), server.identity(expired), false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			c, s := tlsPair(t, tc.client, tc.server)
			reject := s
			if tc.rejectClient {
				reject = c
			}
			if reject.err != ErrTLSAuth || reject.conn != nil {
				t.Fatalf("verifying peer accepted invalid identity: %v", reject.err)
			}
			for _, r := range []tlsResult{c, s} {
				if r.err != nil && r.err != ErrTLSAuth {
					t.Fatalf("unexpected identity error: %v", r.err)
				}
			}
		})
	}
}

func TestTLSRejectsDowngradeWrongALPNAndMissingCertificate(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, mode := range []string{"TLS12", "wrong-ALPN", "missing-ALPN", "missing-client-cert"} {
		t.Run(mode, func(t *testing.T) {
			a, b := tlsSockets(t)
			ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
			defer cancel()
			done := make(chan error, 1)
			if mode == "missing-client-cert" {
				cfg, err := pinnedTLSConfig(client.identity(server))
				if err != nil {
					t.Fatal(err)
				}
				cfg.Certificates = nil
				go func() {
					_, err := AuthenticatedTLS(ctx, b, true, server.identity(client))
					done <- err
				}()
				tls.Client(a, cfg).HandshakeContext(ctx)
				err = <-done
				if err != ErrTLSAuth {
					t.Fatal("missing certificate accepted:", err)
				}
				return
			}
			cfg, err := pinnedTLSConfig(server.identity(client))
			if err != nil {
				t.Fatal(err)
			}
			switch mode {
			case "TLS12":
				cfg.MinVersion, cfg.MaxVersion = tls.VersionTLS12, tls.VersionTLS12
			case "wrong-ALPN":
				cfg.NextProtos = []string{"unrelated/1"}
			case "missing-ALPN":
				cfg.NextProtos = nil
			}
			go func() { done <- tls.Server(b, cfg).HandshakeContext(ctx) }()
			conn, err := AuthenticatedTLS(ctx, a, false, client.identity(server))
			if err != ErrTLSAuth || conn != nil {
				t.Fatalf("%s accepted: %v", mode, err)
			}
			<-done
		})
	}
}

func TestTLSConfigurationIsStrictAndPrivate(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	good := client.identity(server)
	for _, change := range []func(*TLSIdentity){
		func(i *TLSIdentity) { i.PeerName = "" },
		func(i *TLSIdentity) { i.PeerName = "wrong.sting.invalid" },
		func(i *TLSIdentity) { i.PeerName = "*.sting.invalid" },
		func(i *TLSIdentity) { i.PeerName = "Broker.sting.invalid" },
		func(i *TLSIdentity) { i.PeerName = "broker..sting.invalid" },
		func(i *TLSIdentity) { i.PrivateKeyPEM = bytes.Repeat([]byte{'x'}, MaxIdentityPEM+1) },
		func(i *TLSIdentity) { i.PrivateKeyPEM = []byte("fixture-secret-invalid-key") },
		func(i *TLSIdentity) { i.PrivateKeyPEM = server.key },
		func(i *TLSIdentity) { i.PrivateKeyPEM = append([]byte("garbage"), client.key...) },
		func(i *TLSIdentity) { i.CertificatePEM = append([]byte("garbage"), client.cert...) },
		func(i *TLSIdentity) {
			i.PrivateKeyPEM = pem.EncodeToMemory(&pem.Block{Type: "RSA PRIVATE KEY", Headers: map[string]string{"Proc-Type": "4,ENCRYPTED"}, Bytes: []byte("fixture-secret")})
		},
		func(i *TLSIdentity) { i.PeerCertificatePEM = append(append([]byte{}, server.cert...), client.cert...) },
		func(i *TLSIdentity) { i.PeerCertificatePEM = append([]byte("garbage"), server.cert...) },
		func(i *TLSIdentity) { i.PeerCertificatePEM = append(append([]byte{}, server.cert...), 'x') },
		func(i *TLSIdentity) { i.CertificatePEM = append(append([]byte{}, client.cert...), server.cert...) },
	} {
		identity := good
		change(&identity)
		_, err := pinnedTLSConfig(identity)
		if err != ErrTLSConfig || bytes.Contains([]byte(err.Error()), []byte("fixture-secret")) {
			t.Fatalf("configuration not rejected privately: %v", err)
		}
		a, b := net.Pipe()
		conn, err := AuthenticatedTLS(context.Background(), a, false, identity)
		if err != ErrTLSConfig || conn != nil {
			t.Fatal("configuration failure exposed a connection:", err)
		}
		b.SetReadDeadline(time.Now().Add(time.Second))
		var one [1]byte
		_, err = b.Read(one[:])
		b.Close()
		if err != io.EOF {
			t.Fatal("configuration failure did not close owned connection:", err)
		}
	}
	if fmt.Sprintf("%v %+v %#v", good, good, good) != "vmwire.TLSIdentity{redacted} vmwire.TLSIdentity{redacted} vmwire.TLSIdentity{redacted}" {
		t.Fatal("identity logging is not redacted")
	}
	logged, err := json.Marshal(good)
	if err != nil || string(logged) != `{"redacted":true}` {
		t.Fatal("JSON identity logging is not redacted")
	}
	cfg, err := pinnedTLSConfig(good)
	if err != nil || cfg.InsecureSkipVerify || cfg.ClientAuth != tls.RequireAndVerifyClientCert ||
		!cfg.SessionTicketsDisabled || cfg.ClientSessionCache != nil || cfg.MinVersion != tls.VersionTLS13 || cfg.MaxVersion != tls.VersionTLS13 {
		t.Fatalf("unsafe transport config: %v", err)
	}
	// Directly exercise the pin after standard chain validation. A certificate
	// being chain-valid is not permission to replace the pinned leaf.
	block, _ := pem.Decode(server.cert)
	leaf, _ := x509.ParseCertificate(block.Bytes)
	state := tls.ConnectionState{Version: tls.VersionTLS13, NegotiatedProtocol: BrokerALPN,
		PeerCertificates: []*x509.Certificate{leaf}, VerifiedChains: [][]*x509.Certificate{{leaf}}}
	if cfg.VerifyConnection(state) != nil {
		t.Fatal("pinned verified leaf rejected")
	}
	for _, change := range []func(*tls.ConnectionState){
		func(s *tls.ConnectionState) { s.Version = tls.VersionTLS12 },
		func(s *tls.ConnectionState) { s.NegotiatedProtocol = "" },
		func(s *tls.ConnectionState) { s.DidResume = true },
		func(s *tls.ConnectionState) { s.PeerCertificates = nil },
		func(s *tls.ConnectionState) { s.VerifiedChains = nil },
	} {
		bad := state
		change(&bad)
		if cfg.VerifyConnection(bad) != ErrTLSAuth {
			t.Fatal("invalid negotiated state accepted")
		}
	}
	other := newTLSFixture(t, server.name, false)
	block, _ = pem.Decode(other.cert)
	leaf, _ = x509.ParseCertificate(block.Bytes)
	state.PeerCertificates = []*x509.Certificate{leaf}
	if cfg.VerifyConnection(state) != ErrTLSAuth {
		t.Fatal("a different valid leaf bypassed the exact pin")
	}
}

func TestCanonicalBrokerPeerNames(t *testing.T) {
	for _, name := range []string{"", "*.sting.invalid", "Broker.sting.invalid", "broker..sting.invalid", "-broker.sting.invalid",
		"broker-.sting.invalid", "broker.sting.invalid.", "127.0.0.1", "::1", "bröker.sting.invalid", "broker\x00.sting.invalid",
		strings.Repeat("a", 64), strings.Repeat("a.", 127)} {
		if validPeerName(name) {
			t.Fatalf("noncanonical peer name accepted: %q", name)
		}
	}
	for _, name := range []string{"broker.sting.invalid", "broker-1.sting.invalid", strings.Repeat("a", 63) + ".invalid"} {
		if !validPeerName(name) {
			t.Fatalf("canonical peer name rejected: %q", name)
		}
	}
}

func TestTLSCancellationClosesOwnedConnection(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	a, b := net.Pipe()
	defer b.Close()
	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan error, 1)
	go func() { _, err := AuthenticatedTLS(ctx, a, false, client.identity(server)); done <- err }()
	// Consume one TLS byte, so cancellation exercises a started handshake.
	b.SetReadDeadline(time.Now().Add(time.Second))
	var first [1]byte
	_, err := io.ReadFull(b, first[:])
	if err != nil {
		cancel()
		t.Fatal(err)
	}
	cancel()
	select {
	case err := <-done:
		if !errors.Is(err, context.Canceled) {
			t.Fatal("cancellation lost:", err)
		}
	case <-time.After(time.Second):
		t.Fatal("handshake cancellation blocked")
	}
	_, err = b.Read(first[:])
	if err != io.EOF {
		t.Fatal("owned connection not closed:", err)
	}
}

func TestTLSHandshakeDeadline(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	a, b := net.Pipe()
	defer b.Close()
	ctx, cancel := context.WithTimeout(context.Background(), 25*time.Millisecond)
	defer cancel()
	conn, err := AuthenticatedTLS(ctx, a, false, client.identity(server))
	if err != context.DeadlineExceeded || conn != nil {
		t.Fatal("stalled peer did not enforce handshake deadline:", err)
	}
	b.SetReadDeadline(time.Now().Add(time.Second))
	var one [1]byte
	_, err = b.Read(one[:])
	if err != io.EOF {
		t.Fatal("deadline did not close owned connection:", err)
	}
}
