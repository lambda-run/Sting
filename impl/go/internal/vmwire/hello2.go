package vmwire

import "encoding/binary"

const HelloSize2 = 160

// ChannelBudget is an explicit capacity/admission bound, not initial credit,
// payload allocation, total process RSS or guest cgroup enforcement evidence.
type ChannelBudget struct {
	AggregateBytes  uint64
	PerChannelBytes uint32
	Channels        uint16
}

func (b ChannelBudget) valid() bool {
	return b.Channels != 0 && b.Channels <= MaxWindowChannels && b.PerChannelBytes != 0 && b.PerChannelBytes <= MaxChannelWindow &&
		b.AggregateBytes >= uint64(b.PerChannelBytes) && b.AggregateBytes >= uint64(b.Channels) && b.AggregateBytes <= MaxWindowAggregate &&
		b.AggregateBytes <= uint64(b.PerChannelBytes)*uint64(b.Channels)
}

type Contract2 struct {
	Contract
	ChannelBudget
}

func (c Contract2) valid() bool { return c.Contract.valid() && c.ChannelBudget.valid() }

type helloMessage2 struct {
	base    helloMessage
	windows ChannelBudget
}

func encodeHello2(m helloMessage2) ([HelloSize2]byte, error) {
	var p [HelloSize2]byte
	if !m.windows.valid() {
		return p, ErrHello
	}
	base, err := encodeHello(m.base)
	if err != nil {
		return p, ErrHello
	}
	copy(p[:HelloSize], base[:])
	p[0] = 2
	binary.BigEndian.PutUint64(p[128:136], m.windows.AggregateBytes)
	binary.BigEndian.PutUint32(p[136:140], m.windows.PerChannelBytes)
	binary.BigEndian.PutUint16(p[140:142], m.windows.Channels)
	return p, nil
}

func decodeHello2(p []byte) (helloMessage2, error) {
	if len(p) != HelloSize2 || p[0] != 2 || nonzero(p[142:160]) {
		return helloMessage2{}, ErrHello
	}
	// Reuse strict validation of the unchanged base fields only AFTER the
	// explicit v2 schema/size gate. This is not wire version auto-detection.
	var raw [HelloSize]byte
	copy(raw[:], p[:HelloSize])
	raw[0] = 1
	base, err := decodeHello(raw[:])
	windows := ChannelBudget{binary.BigEndian.Uint64(p[128:136]), binary.BigEndian.Uint32(p[136:140]), binary.BigEndian.Uint16(p[140:142])}
	if err != nil || !windows.valid() {
		return helloMessage2{}, ErrHello
	}
	return helloMessage2{base, windows}, nil
}

// HelloNegotiator2 is a serialized local v2 transcript model, not an I/O owner.
// Use only with explicitly pinned v2 TLS/framing. Inputs are copied; nonces must
// be fresh OS-random values supplied by the future owner. No endpoint or exec.
type HelloNegotiator2 struct {
	base    *HelloNegotiator
	windows ChannelBudget
	budget  ChannelBudget
	server  bool
}

func NewClientHello2(binding Binding, required Contract2, nonce [32]byte) (*HelloNegotiator2, error) {
	if !required.valid() {
		return nil, ErrHello
	}
	base, err := NewClientHello(binding, required.Contract, nonce)
	if err != nil {
		return nil, ErrHello
	}
	return &HelloNegotiator2{base: base, windows: required.ChannelBudget}, nil
}

func NewServerHello2(binding Binding, available Contract2, nonce [32]byte) (*HelloNegotiator2, error) {
	if !available.valid() {
		return nil, ErrHello
	}
	base, err := NewServerHello(binding, available.Contract, nonce)
	if err != nil {
		return nil, ErrHello
	}
	return &HelloNegotiator2{base: base, budget: available.ChannelBudget, server: true}, nil
}

func (h *HelloNegotiator2) reject() error { h.Abort(); return ErrHello }

// Next stages at most one frame. Sent requires a full write of its v2 header and
// entire payload. Never retry an ambiguous/partial failure or reset a live model.
func (h *HelloNegotiator2) Next() (*Frame, error) {
	if h == nil || h.base == nil {
		return nil, h.reject()
	}
	f, err := h.base.Next()
	if err != nil {
		return nil, h.reject()
	}
	if f == nil {
		return nil, nil
	}
	p, err := encodeHello2(helloMessage2{h.base.msg, h.windows})
	if err != nil {
		return nil, h.reject()
	}
	f.Length, f.Payload = HelloSize2, p[:]
	return f, nil
}

func (h *HelloNegotiator2) Sent() error {
	if h == nil || h.base == nil || h.base.Sent() != nil {
		return h.reject()
	}
	return nil
}

func (h *HelloNegotiator2) Receive(f Frame) error {
	if h == nil || h.base == nil || f.Kind != Hello || f.Request != 0 || f.Channel != 0 || f.Length != HelloSize2 {
		return h.reject()
	}
	m, err := decodeHello2(f.Payload)
	if err != nil {
		return h.reject()
	}
	if m.base.phase == 1 {
		if !h.server || m.windows.PerChannelBytes > h.budget.PerChannelBytes || m.windows.AggregateBytes > h.budget.AggregateBytes || m.windows.Channels > h.budget.Channels {
			return h.reject()
		}
	} else if m.windows != h.windows {
		return h.reject()
	}
	p, err := encodeHello(m.base)
	if err != nil {
		return h.reject()
	}
	f.Length, f.Payload = HelloSize, p[:]
	if h.base.Receive(f) != nil {
		return h.reject()
	}
	if m.base.phase == 1 {
		h.windows = m.windows
	}
	return nil
}

func (h *HelloNegotiator2) Ready() bool { return h != nil && h.base != nil && h.base.Ready() }

func (h *HelloNegotiator2) Abort() {
	if h != nil && h.base != nil {
		h.base.Abort()
	}
}

func (h *HelloNegotiator2) Agreement() (Contract2, error) {
	if !h.Ready() {
		return Contract2{}, ErrHello
	}
	return Contract2{h.base.msg.Contract, h.windows}, nil
}
