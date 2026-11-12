// Package vmwire implements bounded framing, pinned TLS and session-readiness
// negotiation. These helpers authenticate peers and agree on metadata, not VM
// enforcement or authorized broker operations.
package vmwire

import (
	"encoding/binary"
	"errors"
	"io"
	"math"
	"os"
)

const (
	HeaderSize = 32
	MaxPayload = 1 << 20
	MaxData    = 1 << 16
)

type Kind uint8

const (
	Hello Kind = iota + 1
	Request
	Reply
	Data
	End
	Cancel
	Error
	_ // 8-9 are Credit2/Drained2 in frame2.go
	_
	// Signal is a channel-0 control frame carrying one payload byte: a
	// guest signal number the broker delivers to the exec's process group.
	// It rides the exec's own session because dispatch is serialized — an
	// in-flight exec can only be reached on its own connection.
	Signal Kind = 10
)

var (
	ErrHeader   = errors.New("vmwire: invalid header")
	ErrSequence = errors.New("vmwire: invalid sequence")
	ErrFailed   = errors.New("vmwire: decoder is closed or failed")
)

type Header struct {
	Kind     Kind
	Length   uint32
	Channel  uint32
	Request  uint64
	Sequence uint64
}

func (h Header) valid() bool {
	if h.Sequence == 0 || h.Length > MaxPayload {
		return false
	}
	switch h.Kind {
	case Hello:
		return h.Request == 0 && h.Channel == 0 && h.Length > 0 && h.Length <= MaxData
	case Request, Reply, Error:
		return h.Request != 0 && h.Channel == 0 && h.Length > 0
	case Data:
		return h.Request != 0 && h.Channel != 0 && h.Length > 0 && h.Length <= MaxData
	case End:
		return h.Request != 0 && h.Channel != 0 && h.Length == 0
	case Cancel:
		return h.Request != 0 && h.Channel == 0 && h.Length == 0
	}
	return false
}

func EncodeHeader(h Header) ([HeaderSize]byte, error) {
	var b [HeaderSize]byte
	if !h.valid() {
		return b, ErrHeader
	}
	copy(b[:4], "STVM")
	b[4], b[5] = 1, byte(h.Kind)
	binary.BigEndian.PutUint32(b[8:12], h.Length)
	binary.BigEndian.PutUint32(b[12:16], h.Channel)
	binary.BigEndian.PutUint64(b[16:24], h.Request)
	binary.BigEndian.PutUint64(b[24:32], h.Sequence)
	return b, nil
}

func DecodeHeader(b []byte) (Header, error) {
	if len(b) != HeaderSize || string(b[:4]) != "STVM" || b[4] != 1 || b[6] != 0 || b[7] != 0 {
		return Header{}, ErrHeader
	}
	h := Header{
		Kind: Kind(b[5]), Length: binary.BigEndian.Uint32(b[8:12]),
		Channel: binary.BigEndian.Uint32(b[12:16]), Request: binary.BigEndian.Uint64(b[16:24]),
		Sequence: binary.BigEndian.Uint64(b[24:32]),
	}
	if !h.valid() {
		return Header{}, ErrHeader
	}
	return h, nil
}

// Sequence is zero-initialized, direction-local and not safe for concurrent use.
// Failure is terminal; callers must not reset it within the same connection.
type Sequence struct {
	last   uint64
	failed bool
}

func (s *Sequence) Accept(n uint64) error {
	if s.failed || s.last == math.MaxUint64 || n == 0 || n != s.last+1 {
		s.failed = true
		return ErrSequence
	}
	s.last = n
	return nil
}

type Frame struct {
	Header
	Payload []byte
}

// Decoder reads one bounded frame at a time, without buffering ahead. The
// caller owns/serializes the reader and must close it to interrupt blocked IO.
// This layer provides no goroutine, queue, socket deadline or flow control.
type Decoder struct {
	r      io.Reader
	seq    Sequence
	failed bool
}

func NewDecoder(r io.Reader) *Decoder { return &Decoder{r: r} }

func (d *Decoder) ReadFrame() (Frame, error) {
	return d.readFrame(nil)
}

// A phase-specific policy can reject a valid framing header before payload
// allocation/read, while retaining this decoder's continuous sequence state.
func (d *Decoder) readFrame(policy func(Header) error) (Frame, error) {
	return d.readFrameVersion(DecodeHeader, policy)
}

func (d *Decoder) readFrameVersion(decode func([]byte) (Header, error), policy func(Header) error) (Frame, error) {
	if d.failed {
		return Frame{}, ErrFailed
	}
	d.failed = true // only a complete, validated frame can reopen the decoder
	var b [HeaderSize]byte
	n, err := io.ReadFull(d.r, b[:])
	if err != nil {
		// A read-deadline expiry before the first byte is a clean idle
		// boundary, not a decoder failure: reopen the decoder and let the
		// caller poll again. A partial header still fences it.
		if n == 0 && errors.Is(err, os.ErrDeadlineExceeded) {
			d.failed = false
			return Frame{}, ErrIdle
		}
		return Frame{}, err
	}
	h, err := decode(b[:])
	if err != nil {
		return Frame{}, err
	}
	err = d.seq.Accept(h.Sequence)
	if err != nil {
		return Frame{}, err
	}
	if policy != nil {
		err = policy(h)
		if err != nil {
			return Frame{}, err
		}
	}
	p := make([]byte, int(h.Length))
	_, err = io.ReadFull(d.r, p)
	if err != nil {
		if err == io.EOF {
			err = io.ErrUnexpectedEOF
		}
		return Frame{}, err
	}
	d.failed = false
	return Frame{Header: h, Payload: p}, nil
}
