package types

import (
	"bytes"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"sync/atomic"
	"time"
)

// MaxLine bounds one encoded envelope on any transport. Decoders reject
// longer lines before parsing them.
const MaxLine = 4 << 20

var lastNano atomic.Int64

// NewID returns a fresh ID: 16 hex digits of a strictly increasing Unix
// nanosecond clock, then 8 hex digits of randomness.
func NewID() ID {
	now := time.Now().UnixNano()
	for {
		prev := lastNano.Load()
		if now <= prev {
			now = prev + 1
		}
		if lastNano.CompareAndSwap(prev, now) {
			break
		}
	}
	var rnd [4]byte
	_, err := rand.Read(rnd[:])
	if err != nil {
		panic("types: crypto/rand failed: " + err.Error())
	}
	var buf [24]byte
	const digits = "0123456789abcdef"
	u := uint64(now)
	for i := 15; i >= 0; i-- {
		buf[i] = digits[u&0xf]
		u >>= 4
	}
	hex.Encode(buf[16:], rnd[:])
	return ID(buf[:])
}

// New builds an envelope with a fresh ID and the current time.
func New(from, to Address, op ID, body Body) Envelope {
	return Envelope{
		ID:   NewID(),
		Op:   op,
		From: from,
		To:   to,
		Time: time.Now().UnixNano(),
		Kind: body.Kind(),
		Body: body,
	}
}

// Encode renders env as one JSON line (with trailing '\n') using the wire
// rules in spec/protocol.md: declaration-order fields, no HTML escaping.
func Encode(env Envelope) ([]byte, error) {
	if env.Body == nil {
		return nil, errors.New("types: envelope has no body")
	}
	if env.Body.Kind() != env.Kind {
		return nil, fmt.Errorf("types: kind %q does not match body %q", env.Kind, env.Body.Kind())
	}
	var buf bytes.Buffer
	enc := json.NewEncoder(&buf)
	enc.SetEscapeHTML(false)
	err := enc.Encode(env)
	if err != nil {
		return nil, err
	}
	if buf.Len() > MaxLine {
		return nil, fmt.Errorf("types: encoded envelope is %d bytes, limit %d", buf.Len(), MaxLine)
	}
	return buf.Bytes(), nil
}

// envelopeWire is Envelope with the body left raw for two-phase decoding.
type envelopeWire struct {
	ID        ID              `json:"id"`
	Op        ID              `json:"op,omitempty"`
	Cause     ID              `json:"cause,omitempty"`
	From      Address         `json:"from"`
	To        Address         `json:"to"`
	Principal string          `json:"principal,omitempty"`
	Time      int64           `json:"time"`
	Kind      Kind            `json:"kind"`
	Body      json.RawMessage `json:"body"`
}

// ErrUnknownKind reports a Kind this build does not understand.
var ErrUnknownKind = errors.New("types: unknown kind")

// Decode parses one JSON line produced by Encode (a trailing newline is
// allowed). Unknown fields are rejected so that a peer cannot smuggle data
// this build would silently drop.
func Decode(line []byte) (Envelope, error) {
	if len(line) > MaxLine {
		return Envelope{}, fmt.Errorf("types: line is %d bytes, limit %d", len(line), MaxLine)
	}
	var w envelopeWire
	dec := json.NewDecoder(bytes.NewReader(line))
	dec.DisallowUnknownFields()
	err := dec.Decode(&w)
	if err != nil {
		return Envelope{}, fmt.Errorf("types: envelope: %w", err)
	}
	mk, ok := bodyOf[w.Kind]
	if !ok {
		return Envelope{}, fmt.Errorf("%w %q", ErrUnknownKind, w.Kind)
	}
	body := mk()
	bdec := json.NewDecoder(bytes.NewReader(w.Body))
	bdec.DisallowUnknownFields()
	err = bdec.Decode(body)
	if err != nil {
		return Envelope{}, fmt.Errorf("types: %s body: %w", w.Kind, err)
	}
	return Envelope{
		ID:        w.ID,
		Op:        w.Op,
		Cause:     w.Cause,
		From:      w.From,
		To:        w.To,
		Principal: w.Principal,
		Time:      w.Time,
		Kind:      w.Kind,
		Body:      deref(body),
	}, nil
}

// Kinds lists every known Kind (for tests and the C parity checker).
func Kinds() []Kind {
	out := make([]Kind, 0, len(bodyOf))
	for k := range bodyOf {
		out = append(out, k)
	}
	return out
}

// deref turns the *T produced by bodyOf back into the T value that
// producers put in Envelope.Body, so == and type switches behave the same
// for decoded and locally built envelopes.
func deref(b Body) Body {
	switch v := b.(type) {
	case *Hello:
		return *v
	case *Welcome:
		return *v
	case *MemberEvent:
		return *v
	case *SessionState:
		return *v
	case *Input:
		return *v
	case *Routed:
		return *v
	case *ShellRun:
		return *v
	case *ShellStart:
		return *v
	case *PTYInput:
		return *v
	case *PTYOutput:
		return *v
	case *Resize:
		return *v
	case *ShellDone:
		return *v
	case *Ask:
		return *v
	case *Spawn:
		return *v
	case *AgentState:
		return *v
	case *Delta:
		return *v
	case *ToolCall:
		return *v
	case *ToolResult:
		return *v
	case *Done:
		return *v
	case *OpUpdate:
		return *v
	case *TokenRate:
		return *v
	case *JudgeRequest:
		return *v
	case *Verdict:
		return *v
	case *DiffRequest:
		return *v
	case *Changes:
		return *v
	case *Apply:
		return *v
	case *Applied:
		return *v
	case *HookFire:
		return *v
	case *HookStack:
		return *v
	case *Control:
		return *v
	case *Error:
		return *v
	case *Notice:
		return *v
	}
	panic(fmt.Sprintf("types: deref missing case for %T", b))
}
