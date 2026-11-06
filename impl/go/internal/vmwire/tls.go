package vmwire

import (
	"bytes"
	"context"
	"crypto/sha256"
	"crypto/subtle"
	"crypto/tls"
	"crypto/x509"
	"encoding/pem"
	"errors"
	"net"
	"strings"
	"time"
)

const BrokerALPN = "sting-vmwire/1"
const BrokerALPN2 = "sting-vmwire/2"
const MaxIdentityPEM = 1 << 16
const TLSHandshakeTimeout = 5 * time.Second

var (
	ErrTLSConfig = errors.New("vmwire: invalid TLS identity or peer configuration")
	ErrTLSAuth   = errors.New("vmwire: TLS peer authentication failed")
)

// TLSIdentity is supplied by the trusted VM bootstrap, not by the peer or a
// project upload. PeerCertificatePEM is one pinned certificate, not a CA bundle.
// PrivateKeyPEM must never be put in tool argv, environments or project files.
type TLSIdentity struct {
	CertificatePEM     []byte
	PrivateKeyPEM      []byte
	PeerCertificatePEM []byte
	PeerName           string
}

func (TLSIdentity) String() string   { return "vmwire.TLSIdentity{redacted}" }
func (TLSIdentity) GoString() string { return "vmwire.TLSIdentity{redacted}" }
func (TLSIdentity) MarshalJSON() ([]byte, error) {
	return []byte(`{"redacted":true}`), nil
}

func validPeerName(name string) bool {
	if len(name) == 0 || len(name) > 253 || net.ParseIP(name) != nil {
		return false
	}
	for _, label := range strings.Split(name, ".") {
		if len(label) == 0 || len(label) > 63 || label[0] == '-' || label[len(label)-1] == '-' {
			return false
		}
		for _, c := range label {
			if !(c >= 'a' && c <= 'z' || c >= '0' && c <= '9' || c == '-') {
				return false
			}
		}
	}
	return true
}

func singlePEM(data []byte) *pem.Block {
	input := bytes.Trim(data, " \t\r\n\v\f")
	if bytes.Count(input, []byte("-----BEGIN ")) != 1 || bytes.Count(input, []byte("-----END ")) != 1 {
		return nil
	}
	block, rest := pem.Decode(input)
	if block == nil || len(block.Headers) != 0 || len(bytes.Trim(rest, " \t\r\n\v\f")) != 0 ||
		!bytes.HasPrefix(input, []byte("-----BEGIN "+block.Type+"-----")) {
		return nil
	}
	return block
}

func pinnedTLSConfig(identity TLSIdentity) (*tls.Config, error) {
	return pinnedTLSConfigVersion(identity, BrokerALPN)
}

func pinnedTLSConfigVersion(identity TLSIdentity, alpn string) (*tls.Config, error) {
	if alpn != BrokerALPN && alpn != BrokerALPN2 {
		return nil, ErrTLSConfig
	}
	for _, data := range [][]byte{identity.CertificatePEM, identity.PrivateKeyPEM, identity.PeerCertificatePEM} {
		if len(data) == 0 || len(data) > MaxIdentityPEM {
			return nil, ErrTLSConfig
		}
	}
	if !validPeerName(identity.PeerName) {
		return nil, ErrTLSConfig
	}
	local, key, block := singlePEM(identity.CertificatePEM), singlePEM(identity.PrivateKeyPEM), singlePEM(identity.PeerCertificatePEM)
	if local == nil || local.Type != "CERTIFICATE" || block == nil || block.Type != "CERTIFICATE" || key == nil ||
		(key.Type != "PRIVATE KEY" && key.Type != "RSA PRIVATE KEY" && key.Type != "EC PRIVATE KEY") {
		return nil, ErrTLSConfig
	}
	certificate, err := tls.X509KeyPair(identity.CertificatePEM, identity.PrivateKeyPEM)
	if err != nil || len(certificate.Certificate) != 1 {
		return nil, ErrTLSConfig
	}
	peer, err := x509.ParseCertificate(block.Bytes)
	if err != nil || peer.VerifyHostname(identity.PeerName) != nil {
		return nil, ErrTLSConfig
	}
	// A private trust pool plus an exact leaf pin: a certificate signed by the
	// same key/CA is not interchangeable with the bootstrapped peer identity.
	roots := x509.NewCertPool()
	roots.AddCert(peer)
	pin := sha256.Sum256(peer.Raw)
	name := identity.PeerName
	return &tls.Config{
		MinVersion: tls.VersionTLS13, MaxVersion: tls.VersionTLS13,
		Certificates: []tls.Certificate{certificate}, RootCAs: roots, ClientCAs: roots,
		ClientAuth: tls.RequireAndVerifyClientCert, ServerName: name,
		NextProtos: []string{alpn}, SessionTicketsDisabled: true,
		Renegotiation: tls.RenegotiateNever,
		VerifyConnection: func(state tls.ConnectionState) error {
			if state.Version != tls.VersionTLS13 || state.NegotiatedProtocol != alpn || state.DidResume ||
				len(state.PeerCertificates) == 0 || len(state.VerifiedChains) == 0 {
				return ErrTLSAuth
			}
			leaf := state.PeerCertificates[0]
			actual := sha256.Sum256(leaf.Raw)
			if subtle.ConstantTimeCompare(pin[:], actual[:]) != 1 || leaf.VerifyHostname(name) != nil {
				return ErrTLSAuth
			}
			return nil
		},
	}, nil
}

// AuthenticatedTLS takes ownership of raw. It closes raw on any failure; on
// success the caller owns the returned connection and must close it. No codec
// or application operation is exposed until the standard TLS handshake passes.
// Cancellation and the earlier of the caller's deadline or a five-second cap
// are enforced by crypto/tls.HandshakeContext. This is
// transport peer authentication, not VM attestation or operation authorization.
func AuthenticatedTLS(ctx context.Context, raw net.Conn, server bool, identity TLSIdentity) (*tls.Conn, error) {
	return authenticatedTLS(ctx, raw, server, identity, BrokerALPN)
}

// AuthenticatedTLS2 explicitly pins only the v2 ALPN, with the same identity,
// ownership and deadline rules as v1. No fallback, v2 hello readiness, channel
// transport, dispatch or exec is enabled by transport authentication alone.
func AuthenticatedTLS2(ctx context.Context, raw net.Conn, server bool, identity TLSIdentity) (*tls.Conn, error) {
	return authenticatedTLS(ctx, raw, server, identity, BrokerALPN2)
}

func authenticatedTLS(ctx context.Context, raw net.Conn, server bool, identity TLSIdentity, alpn string) (*tls.Conn, error) {
	success := false
	defer func() {
		if !success {
			raw.Close()
		}
	}()
	err := ctx.Err()
	if err != nil {
		return nil, err
	}
	ctx, cancel := context.WithTimeout(ctx, TLSHandshakeTimeout)
	defer cancel()
	cfg, err := pinnedTLSConfigVersion(identity, alpn)
	if err != nil {
		return nil, err
	}
	var conn *tls.Conn
	if server {
		conn = tls.Server(raw, cfg)
	} else {
		conn = tls.Client(raw, cfg)
	}
	err = conn.HandshakeContext(ctx)
	if err != nil {
		if ctx.Err() != nil {
			return nil, ctx.Err()
		}
		// Do not echo peer-supplied certificate names or local key material.
		return nil, ErrTLSAuth
	}
	success = true
	return conn, nil
}
