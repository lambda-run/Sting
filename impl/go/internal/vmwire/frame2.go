package vmwire

import (
	"encoding/binary"
	"io"
)

// These kinds exist ONLY in explicitly selected framing v2. No v2 TLS/hello
// owner, endpoint or channel dispatcher is enabled by these local codecs.
const (
	Credit2    Kind = 8
	Drained2   Kind = 9
	MaxCredit2      = 1 << 20
)

func (h Header) valid2() bool {
	if h.Kind == Credit2 || h.Kind == Drained2 {
		return h.Sequence != 0 && h.Request != 0 && h.Channel != 0 &&
			(h.Kind == Credit2 && h.Length == 8 || h.Kind == Drained2 && h.Length == 0)
	}
	if h.Kind == Signal {
		return h.Sequence != 0 && h.Request != 0 && h.Channel == 0 && h.Length == 1
	}
	return h.valid()
}

func EncodeHeader2(h Header) ([HeaderSize]byte, error) {
	var b [HeaderSize]byte
	if !h.valid2() {
		return b, ErrHeader
	}
	copy(b[:4], "STVM")
	b[4], b[5] = 2, byte(h.Kind)
	binary.BigEndian.PutUint32(b[8:12], h.Length)
	binary.BigEndian.PutUint32(b[12:16], h.Channel)
	binary.BigEndian.PutUint64(b[16:24], h.Request)
	binary.BigEndian.PutUint64(b[24:32], h.Sequence)
	return b, nil
}

func DecodeHeader2(b []byte) (Header, error) {
	if len(b) != HeaderSize || string(b[:4]) != "STVM" || b[4] != 2 || b[6] != 0 || b[7] != 0 {
		return Header{}, ErrHeader
	}
	h := Header{Kind: Kind(b[5]), Length: binary.BigEndian.Uint32(b[8:12]), Channel: binary.BigEndian.Uint32(b[12:16]),
		Request: binary.BigEndian.Uint64(b[16:24]), Sequence: binary.BigEndian.Uint64(b[24:32])}
	if !h.valid2() {
		return Header{}, ErrHeader
	}
	return h, nil
}

// Decoder2 is explicitly selected, never auto-detected. It shares the bounded
// framing engine, continuous sequence and terminal-failure rules with v1, but
// rejects every v1 header. It adds no queues, authority, deadlines or flow control.
type Decoder2 struct{ decoder Decoder }

func NewDecoder2(r io.Reader) *Decoder2 { return &Decoder2{decoder: Decoder{r: r}} }

func (d *Decoder2) ReadFrame() (Frame, error) {
	return d.decoder.readFrameVersion(DecodeHeader2, nil)
}

func EncodeCredit2(n uint64) ([8]byte, error) {
	var b [8]byte
	if n == 0 || n > MaxCredit2 {
		return b, ErrHeader
	}
	binary.BigEndian.PutUint64(b[:], n)
	return b, nil
}

func DecodeCredit2(b []byte) (uint64, error) {
	if len(b) != 8 {
		return 0, ErrHeader
	}
	n := binary.BigEndian.Uint64(b)
	if n == 0 || n > MaxCredit2 {
		return 0, ErrHeader
	}
	return n, nil
}

// DecodeCreditFrame2 is pure exact outstanding-channel association/range checking.
// Expected fields/limit are trusted local state, not adopted from the frame.
// It does not maintain accumulated credit or prove current identity/authority.
func DecodeCreditFrame2(h Header, b []byte, request uint64, channel uint32, limit uint64) (uint64, error) {
	if !h.valid2() || h.Kind != Credit2 || request == 0 || channel == 0 || h.Request != request || h.Channel != channel ||
		limit == 0 || limit > MaxCredit2 {
		return 0, ErrHeader
	}
	n, err := DecodeCredit2(b)
	if err != nil || n > limit {
		return 0, ErrHeader
	}
	return n, nil
}
