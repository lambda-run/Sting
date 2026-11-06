package vmwire

import (
	"context"
	"crypto/tls"
	"strings"
	"testing"
	"time"
)

func TestTLSInteropV2ProtocolRejection(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, cServer := range []bool{true, false} {
		name, cID, gID := "C-client", client.identity(server), server.identity(client)
		if cServer {
			name, cID, gID = "C-server", server.identity(client), client.identity(server)
		}
		for _, mode := range []string{"missing-alpn", "foreign-alpn", "tls12", "missing-peer-certificate"} {
			t.Run(name+"-"+mode, func(t *testing.T) {
				p := startCTLS(t, cServer, cID, "v2-echo")
				cfg, err := pinnedTLSConfigVersion(gID, BrokerALPN2)
				if err != nil {
					t.Fatal(err)
				}
				// The deliberately permissive fixture peer must not reject empty
				// ALPN on C's behalf. Require C's own post-handshake gate to fail.
				cfg.VerifyConnection = nil
				switch mode {
				case "missing-alpn":
					cfg.NextProtos = nil
				case "foreign-alpn":
					cfg.NextProtos = []string{"http/1.1"}
				case "tls12":
					cfg.MinVersion, cfg.MaxVersion = tls.VersionTLS12, tls.VersionTLS12
				case "missing-peer-certificate":
					cfg.Certificates = nil
				}
				peer := tls.Server(p.raw, cfg)
				if cServer {
					peer = tls.Client(p.raw, cfg)
				}
				ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
				defer cancel()
				err = peer.HandshakeContext(ctx)
				if err == nil {
					peer.SetReadDeadline(time.Now().Add(time.Second))
					n, _ := peer.Read(make([]byte, 1))
					if n != 0 {
						t.Fatal("v2 C exposed unauthenticated application bytes")
					}
				}
				p.raw.Close()
				p.wait(t, 1)
				if p.out.Len() != 0 {
					t.Fatal("v2 C authenticated missing/foreign ALPN, old TLS or missing peer certificate")
				}
			})
		}
	}
}

func TestTLSInteropExplicitV2(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, cServer := range []bool{true, false} {
		name, cID, gID := "C-client", client.identity(server), server.identity(client)
		if cServer {
			name, cID, gID = "C-server", server.identity(client), client.identity(server)
		}
		for _, mode := range []string{"v2-echo", "loop-v2-echo"} {
			t.Run(name+"-"+mode, func(t *testing.T) { runInteropEchoMode(t, cServer, cID, gID, mode) })
		}
		for _, cVersion2 := range []bool{false, true} {
			label, mode := "v2-Go-v1-C", "echo"
			authenticate := AuthenticatedTLS2
			if cVersion2 {
				label, mode, authenticate = "v1-Go-v2-C", "v2-echo", AuthenticatedTLS
			}
			t.Run(name+"-"+label, func(t *testing.T) {
				p := startCTLS(t, cServer, cID, mode)
				ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
				defer cancel()
				conn, err := authenticate(ctx, p.raw, !cServer, gID)
				if conn != nil || err != ErrTLSAuth {
					t.Fatal("cross-version ALPN authenticated/fell back", err)
				}
				p.raw.Close()
				p.wait(t, 1)
				if p.out.Len() != 0 {
					t.Fatal("cross-version authentication exposed application state")
				}
			})
		}
		t.Run(name+"-v1-ready-refused", func(t *testing.T) {
			p := startCTLS(t, cServer, cID, "v2-reject-ready")
			ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
			defer cancel()
			conn, err := AuthenticatedTLS2(ctx, p.raw, !cServer, gID)
			if err != nil {
				t.Fatal(err)
			}
			conn.SetReadDeadline(time.Now().Add(time.Second))
			n, err := conn.Read(make([]byte, 1))
			if n != 0 || err == nil {
				t.Fatal("v1 hello owner exposed application bytes over v2 TLS")
			}
			p.wait(t, 0)
			if p.out.String() != "authenticated\n" {
				t.Fatal("v2 transport confused authentication and readiness")
			}
		})
		for _, badPeer := range []string{"wrong-pin", "expired", "wrong-name"} {
			t.Run(name+"-"+badPeer, func(t *testing.T) {
				bad := cID
				goID := gID
				if badPeer == "wrong-pin" {
					bad.PeerCertificatePEM = newTLSFixture(t, bad.PeerName, false).cert
				} else if badPeer == "expired" {
					expired := newTLSFixture(t, bad.PeerName, true)
					// A genuinely expired Go certificate is the expected exact C pin.
					bad.PeerCertificatePEM = expired.cert
					goID = expired.identity(tlsFixture{cert: cID.CertificatePEM, key: cID.PrivateKeyPEM, name: gID.PeerName})
				} else {
					bad.PeerName = "wrong.sting.invalid"
				}
				p := startCTLS(t, cServer, bad, "v2-echo")
				ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
				defer cancel()
				conn, err := AuthenticatedTLS2(ctx, p.raw, !cServer, goID)
				if conn != nil {
					// TLS 1.3 client authentication alone is not server acceptance.
					conn.SetReadDeadline(time.Now().Add(time.Second))
					n, readErr := conn.Read(make([]byte, 1))
					if n != 0 || readErr == nil {
						t.Fatal("v2 C accepted wrong peer identity")
					}
				} else if err == nil {
					t.Fatal("missing v2 authentication error")
				}
				p.raw.Close()
				p.wait(t, 1)
				if p.out.Len() != 0 {
					t.Fatal("v2 C published authenticated with wrong peer")
				}
			})
		}
	}
}

func TestTLSInteropV2LoopLifecycle(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	t.Run("retained-deadline-cleanup", func(t *testing.T) {
		runInteropEchoMode(t, true, server.identity(client), client.identity(server), "loop-v2-echo-cleanup")
	})
	t.Run("loop-rejected-identity", func(t *testing.T) {
		id := server.identity(client)
		id.PeerCertificatePEM = newTLSFixture(t, client.name, false).cert
		p := startCTLS(t, true, id, "loop-v2-reject")
		ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
		defer cancel()
		conn, err := AuthenticatedTLS2(ctx, p.raw, false, client.identity(server))
		if conn != nil {
			conn.SetReadDeadline(time.Now().Add(time.Second))
			n, readErr := conn.Read(make([]byte, 1))
			if n != 0 || readErr == nil {
				t.Fatal("v2 loop accepted wrong certificate pin")
			}
		} else if err == nil {
			t.Fatal("missing v2 handshake failure")
		}
		p.raw.Close()
		p.wait(t, 0)
		if p.out.Len() != 0 {
			t.Fatal("rejected v2 loop published application state")
		}
	})
	t.Run("closed-peer-sigpipe-ownership", func(t *testing.T) {
		p := startCTLS(t, true, server.identity(client), "v2-closed-peer")
		ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
		defer cancel()
		_, err := AuthenticatedTLS2(ctx, p.raw, false, client.identity(server))
		if err != nil {
			t.Fatal(err)
		}
		p.raw.Close()
		p.wait(t, 0)
	})
	for _, mode := range []string{"loop-v2-cancel", "loop-v2-cancel-pending", "loop-v2-deadline", "v2-deadline"} {
		t.Run(mode, func(t *testing.T) {
			p := startCTLS(t, true, server.identity(client), mode)
			// Deliberately never start a peer handshake. Real C loop ownership
			// must cancel/expire, detach callbacks and close, without readiness.
			start := time.Now()
			p.wait(t, 0)
			if p.out.Len() != 0 || time.Since(start) < 4900*time.Millisecond || time.Since(start) > 8*time.Second {
				t.Fatal("v2 handshake lifetime/cap changed", time.Since(start))
			}
			p.raw.SetReadDeadline(time.Now().Add(time.Second))
			n, err := p.raw.Read(make([]byte, 1))
			if n != 0 || err == nil {
				t.Fatal("v2 cancelled/expired C transport stayed open")
			}
		})
	}
	for _, mode := range []string{"v2-preauth-read", "v2-preauth-write", "v2-preauth-ready", "v2-concurrent-init"} {
		t.Run(mode, func(t *testing.T) {
			p := startCTLS(t, true, server.identity(client), mode)
			p.wait(t, 0)
			if p.out.Len() != 0 {
				t.Fatal("v2 preauth/setup exposed application state")
			}
		})
	}
}

func TestTLSInteropV2Configuration(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, name := range []string{"certificate", "private-key", "peer-pin", "peer-name", "oversize", "wrong-key"} {
		t.Run(name, func(t *testing.T) {
			id := server.identity(client)
			switch name {
			case "certificate":
				id.CertificatePEM = nil
			case "private-key":
				id.PrivateKeyPEM = nil
			case "peer-pin":
				id.PeerCertificatePEM = nil
			case "peer-name":
				id.PeerName = ""
			case "oversize":
				id.CertificatePEM = []byte(strings.Repeat("x", MaxIdentityPEM+1))
			case "wrong-key":
				id.PrivateKeyPEM = client.key
			}
			p := startCTLS(t, true, id, "v2-echo")
			p.wait(t, 1)
			if p.out.Len() != 0 {
				t.Fatal("invalid v2 config authenticated")
			}
			p.raw.SetReadDeadline(time.Now().Add(time.Second))
			n, err := p.raw.Read(make([]byte, 1))
			if n != 0 || err == nil {
				t.Fatal("invalid v2 C config left owned fd open")
			}
		})
	}
}
