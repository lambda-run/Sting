package vmwire

import (
	"encoding/binary"
	"errors"
	"math"
)

const HelloSize = 128

type Capabilities uint64

const (
	NoHostMounts Capabilities = 1 << iota
	NoGuestNIC
	PrivateRoot
	PrivateHomeTmp
	Namespaces
	MemoryLimit
	PidsLimit
	GuestNoSwap
	TmpfsWorkspace
	TreeTermination
	ExplicitApply
	HostNoSwap
)

const RequiredIsolation = HostNoSwap - 1
const KnownCapabilities = HostNoSwap | RequiredIsolation

var ErrHello = errors.New("vmwire: invalid or unsupported session hello")

type Binding struct {
	Session     [16]byte
	Incarnation [16]byte
}

// Contract is negotiated metadata, not attestation that a kernel/VM enforces
// these guarantees. A production profile must come from authoritative probes.
type Contract struct {
	Capabilities Capabilities
	MemoryBytes  uint64
	Pids         uint32
}

func nonzero(p []byte) bool {
	for _, b := range p {
		if b != 0 {
			return true
		}
	}
	return false
}

func (b Binding) valid() bool { return nonzero(b.Session[:]) && nonzero(b.Incarnation[:]) }
func (c Contract) valid() bool {
	return c.Capabilities&^KnownCapabilities == 0 && c.Capabilities&RequiredIsolation == RequiredIsolation &&
		c.MemoryBytes != 0 && c.MemoryBytes <= math.MaxInt64 && c.Pids != 0 && c.Pids <= 4096
}

type helloMessage struct {
	phase uint8
	Binding
	client, server [32]byte
	Contract
}

func (m helloMessage) valid() bool {
	return m.phase >= 1 && m.phase <= 3 && m.Binding.valid() && m.Contract.valid() && nonzero(m.client[:]) &&
		((m.phase == 1 && !nonzero(m.server[:])) || (m.phase != 1 && nonzero(m.server[:])))
}

func encodeHello(m helloMessage) ([HelloSize]byte, error) {
	var p [HelloSize]byte
	if !m.valid() {
		return p, ErrHello
	}
	p[0], p[1] = 1, m.phase
	copy(p[8:24], m.Session[:])
	copy(p[24:40], m.Incarnation[:])
	copy(p[40:72], m.client[:])
	copy(p[72:104], m.server[:])
	binary.BigEndian.PutUint64(p[104:112], uint64(m.Capabilities))
	binary.BigEndian.PutUint64(p[112:120], m.MemoryBytes)
	binary.BigEndian.PutUint32(p[120:124], m.Pids)
	return p, nil
}

func decodeHello(p []byte) (helloMessage, error) {
	if len(p) != HelloSize || p[0] != 1 || nonzero(p[2:8]) || nonzero(p[124:128]) {
		return helloMessage{}, ErrHello
	}
	var m helloMessage
	m.phase = p[1]
	copy(m.Session[:], p[8:24])
	copy(m.Incarnation[:], p[24:40])
	copy(m.client[:], p[40:72])
	copy(m.server[:], p[72:104])
	m.Capabilities = Capabilities(binary.BigEndian.Uint64(p[104:112]))
	m.MemoryBytes = binary.BigEndian.Uint64(p[112:120])
	m.Pids = binary.BigEndian.Uint32(p[120:124])
	if !m.valid() {
		return helloMessage{}, ErrHello
	}
	return m, nil
}

type helloState uint8

const (
	clientOffer helloState = iota
	sendingOffer
	waitingAck
	clientConfirm
	sendingConfirm
	serverOffer
	serverAck
	sendingAck
	waitingConfirm
	helloReady
	helloFailed
)

// HelloNegotiator is connection-local and serialized. Use it only after pinned
// mutual TLS authentication. It establishes protocol readiness, not permission
// to spawn or Apply. Nonces must be fresh OS-random values per connection.
type HelloNegotiator struct {
	state  helloState
	msg    helloMessage
	budget Contract
}

func NewClientHello(binding Binding, required Contract, nonce [32]byte) (*HelloNegotiator, error) {
	m := helloMessage{phase: 1, Binding: binding, Contract: required, client: nonce}
	if !m.valid() {
		return nil, ErrHello
	}
	return &HelloNegotiator{state: clientOffer, msg: m}, nil
}

// available must describe enforced capabilities and maximum per-sandbox limits
// from trusted bootstrap/probes, never capability claims received from a peer.
func NewServerHello(binding Binding, available Contract, nonce [32]byte) (*HelloNegotiator, error) {
	if !binding.valid() || !available.valid() || !nonzero(nonce[:]) {
		return nil, ErrHello
	}
	return &HelloNegotiator{state: serverOffer, budget: available,
		msg: helloMessage{Binding: binding, server: nonce}}, nil
}

func (h *HelloNegotiator) reject() error { h.state = helloFailed; return ErrHello }

// Next returns one hello frame or nil when waiting/ready. Sent must be called
// only after every byte of that frame has been written. A failed write closes
// the connection; do not commit, retry or reset the negotiator on a new stream.
func (h *HelloNegotiator) Next() (*Frame, error) {
	seq := uint64(1)
	switch h.state {
	case clientOffer:
		h.state = sendingOffer
	case serverAck:
		h.state = sendingAck
	case clientConfirm:
		h.state, seq = sendingConfirm, 2
	case waitingAck, waitingConfirm, serverOffer, helloReady:
		return nil, nil
	default:
		return nil, h.reject()
	}
	p, err := encodeHello(h.msg)
	if err != nil {
		return nil, h.reject()
	}
	return &Frame{Header: Header{Kind: Hello, Length: HelloSize, Sequence: seq}, Payload: p[:]}, nil
}

func (h *HelloNegotiator) Sent() error {
	switch h.state {
	case sendingOffer:
		h.state = waitingAck
	case sendingAck:
		h.state = waitingConfirm
	case sendingConfirm:
		h.state = helloReady
	default:
		return h.reject()
	}
	return nil
}

func (h *HelloNegotiator) Receive(f Frame) error {
	if f.Kind != Hello || f.Request != 0 || f.Channel != 0 || f.Length != HelloSize || len(f.Payload) != HelloSize {
		return h.reject()
	}
	m, err := decodeHello(f.Payload)
	if err != nil || m.Binding != h.msg.Binding {
		return h.reject()
	}
	switch h.state {
	case serverOffer:
		if f.Sequence != 1 || m.phase != 1 || m.Capabilities&^h.budget.Capabilities != 0 ||
			m.MemoryBytes > h.budget.MemoryBytes || m.Pids > h.budget.Pids {
			return h.reject()
		}
		m.phase, m.server = 2, h.msg.server
		h.msg, h.state = m, serverAck
	case waitingAck:
		if f.Sequence != 1 || m.phase != 2 || m.Contract != h.msg.Contract || m.client != h.msg.client {
			return h.reject()
		}
		m.phase = 3
		h.msg, h.state = m, clientConfirm
	case waitingConfirm:
		expected := h.msg
		expected.phase = 3
		if f.Sequence != 2 || m != expected {
			return h.reject()
		}
		h.state = helloReady
	default:
		return h.reject()
	}
	return nil
}

func (h *HelloNegotiator) Ready() bool { return h.state == helloReady }

// Abort fences cancellation, EOF and incomplete writes. Later Sent callbacks
// cannot revive a cancelled negotiation. The owner also closes its transport.
func (h *HelloNegotiator) Abort() { h.state = helloFailed }

func (h *HelloNegotiator) Agreement() (Contract, error) {
	if !h.Ready() {
		return Contract{}, ErrHello
	}
	return h.msg.Contract, nil
}
