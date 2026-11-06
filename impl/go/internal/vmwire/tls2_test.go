package vmwire

import (
	"bytes"
	"context"
	"crypto/tls"
	"errors"
	"io"
	"net"
	"testing"
	"time"
)

func tlsPairVersions(t *testing.T, client, server TLSIdentity, client2, server2 bool) (tlsResult, tlsResult) {
	t.Helper()
	a, b := tlsSockets(t)
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	clientAuth, serverAuth := AuthenticatedTLS, AuthenticatedTLS
	if client2 {
		clientAuth = AuthenticatedTLS2
	}
	if server2 {
		serverAuth = AuthenticatedTLS2
	}
	done := make(chan tlsResult, 1)
	go func() {
		conn, err := serverAuth(ctx, b, true, server)
		done <- tlsResult{conn, err}
	}()
	conn, err := clientAuth(ctx, a, false, client)
	return tlsResult{conn, err}, <-done
}

func TestTLS2ExplicitProtocol(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	c, s := tlsPairVersions(t, client.identity(server), server.identity(client), true, true)
	if c.err != nil || s.err != nil {
		t.Fatal(c.err, s.err)
	}
	for _, conn := range []*tls.Conn{c.conn, s.conn} {
		state := conn.ConnectionState()
		if state.Version != tls.VersionTLS13 || state.NegotiatedProtocol != BrokerALPN2 || state.DidResume {
			t.Fatal("v2 TLS protocol pin changed")
		}
		conn.SetDeadline(time.Now().Add(time.Second))
	}
	// The handshake contexts were cancelled by tlsPairVersions; transferred
	// authenticated transports must still be usable with their pinned framing.
	data := wire2Frame(t, Data, 1, []byte("isolated-v2"))
	done := make(chan error, 1)
	go func() { _, err := c.conn.Write(data); done <- err }()
	frame, err := NewDecoder2(s.conn).ReadFrame()
	if err != nil || !bytes.Equal(frame.Payload, []byte("isolated-v2")) {
		t.Fatal("v2 post-handoff frame", err)
	}
	err = <-done
	if err != nil {
		t.Fatal(err)
	}
	for _, versions := range [][2]bool{{false, true}, {true, false}} {
		c, s := tlsPairVersions(t, client.identity(server), server.identity(client), versions[0], versions[1])
		if c.err != ErrTLSAuth || s.err != ErrTLSAuth || c.conn != nil || s.conn != nil {
			t.Fatal("v1/v2 auto-negotiation or fallback", c.err, s.err)
		}
	}
	bad := client.identity(server)
	bad.PeerCertificatePEM = newTLSFixture(t, server.name, false).cert
	c, s = tlsPairVersions(t, bad, server.identity(client), true, true)
	if c.err != ErrTLSAuth || s.err == nil || c.conn != nil || s.conn != nil {
		t.Fatal("v2 wrong pin authenticated", c.err, s.err)
	}
	bad = client.identity(server)
	bad.PeerName = "wrong.sting.invalid"
	c, s = tlsPairVersions(t, bad, server.identity(client), true, true)
	if c.err != ErrTLSConfig || s.err == nil || c.conn != nil || s.conn != nil {
		t.Fatal("v2 wrong expected name authenticated", c.err, s.err)
	}
	cfg, err := pinnedTLSConfigVersion(client.identity(server), "")
	if cfg != nil || err != ErrTLSConfig {
		t.Fatal("missing local ALPN defaulted")
	}
}

func TestTLS2RejectsDowngrade(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, mode := range []string{"v1-alpn", "missing-alpn", "foreign-alpn", "tls12", "expired", "missing-client-certificate"} {
		t.Run(mode, func(t *testing.T) {
			a, b := tlsSockets(t)
			clientID, serverID := client.identity(server), server.identity(client)
			if mode == "expired" {
				expired := newTLSFixture(t, server.name, true)
				clientID, serverID = client.identity(expired), expired.identity(client)
			}
			cfg, err := pinnedTLSConfigVersion(serverID, BrokerALPN2)
			if err != nil {
				t.Fatal(err)
			}
			if mode == "v1-alpn" {
				cfg.NextProtos = []string{BrokerALPN}
			}
			if mode == "missing-alpn" {
				cfg.NextProtos = nil
			}
			if mode == "foreign-alpn" {
				cfg.NextProtos = []string{"http/1.1"}
			}
			if mode == "tls12" {
				cfg.MinVersion, cfg.MaxVersion = tls.VersionTLS12, tls.VersionTLS12
			}
			ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
			defer cancel()
			done := make(chan error, 1)
			if mode == "missing-client-certificate" {
				go func() {
					conn, err := AuthenticatedTLS2(ctx, b, true, serverID)
					if conn != nil {
						b.Close()
					}
					done <- err
				}()
				cfg, err = pinnedTLSConfigVersion(clientID, BrokerALPN2)
				if err != nil {
					t.Fatal(err)
				}
				cfg.Certificates = nil
				conn := tls.Client(a, cfg)
				_ = conn.HandshakeContext(ctx)
				_, _ = conn.Read(make([]byte, 1))
				err = <-done
				if err != ErrTLSAuth {
					t.Fatal("v2 accepted missing client certificate", err)
				}
				return
			}
			go func() { done <- tls.Server(b, cfg).HandshakeContext(ctx) }()
			conn, err := AuthenticatedTLS2(ctx, a, false, clientID)
			if conn != nil || err != ErrTLSAuth {
				t.Fatal("v2 accepted downgrade/invalid identity", err)
			}
			b.Close()
			_ = <-done
		})
	}
}

func TestTLS2CancellationAndCap(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, mode := range []string{"already-cancelled", "cancel-pending", "caller-deadline", "whole-handshake-cap", "invalid-config"} {
		t.Run(mode, func(t *testing.T) {
			a, b := net.Pipe()
			defer b.Close()
			ctx, cancel := context.WithCancel(context.Background())
			defer cancel()
			id := client.identity(server)
			if mode == "already-cancelled" {
				cancel()
			}
			if mode == "caller-deadline" {
				var deadlineCancel context.CancelFunc
				ctx, deadlineCancel = context.WithTimeout(ctx, 50*time.Millisecond)
				defer deadlineCancel()
			}
			if mode == "invalid-config" {
				id = TLSIdentity{}
			}
			done := make(chan tlsResult, 1)
			start := time.Now()
			go func() { conn, err := AuthenticatedTLS2(ctx, a, false, id); done <- tlsResult{conn, err} }()
			if mode == "cancel-pending" {
				b.SetReadDeadline(time.Now().Add(time.Second))
				_, err := b.Read(make([]byte, 1))
				if err != nil {
					t.Fatal("v2 handshake did not enter real I/O", err)
				}
				cancel()
			}
			result := <-done
			if result.conn != nil || result.err == nil {
				t.Fatal("stalled/invalid v2 handshake succeeded")
			}
			if (mode == "already-cancelled" || mode == "cancel-pending") && result.err != context.Canceled ||
				mode == "caller-deadline" && result.err != context.DeadlineExceeded || mode == "invalid-config" && result.err != ErrTLSConfig {
				t.Fatal("v2 cancellation/config classification changed", result.err)
			}
			if mode == "whole-handshake-cap" {
				if !errors.Is(result.err, context.DeadlineExceeded) || time.Since(start) < 4900*time.Millisecond || time.Since(start) > 7*time.Second {
					t.Fatal("v2 whole handshake cap changed", result.err, time.Since(start))
				}
			} else if time.Since(start) > time.Second {
				t.Fatal("v2 caller cancellation/setup was not bounded")
			}
			_, err := a.Write([]byte{1})
			if err != io.ErrClosedPipe {
				t.Fatal("v2 failed handshake did not close raw", err)
			}
		})
	}
}
