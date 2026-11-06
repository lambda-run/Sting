package vmwire

import (
	"context"
	"errors"
	"math"
	"testing"
	"time"
)

func receive2Grant() RequestGrant {
	b, contract, _, _, _ := hello2Seed()
	return RequestGrant{Policy: RequestPolicy{Binding: b, Target: admissionKey(1, 0x33).Target, Contract: contract.Contract, Allowed: AllOperations}, Expires: time.Now().Add(10 * time.Second)}
}

func requestPacket2(t *testing.T, id, seq uint64) ([]byte, RequestReference2) {
	t.Helper()
	r := typedRequest2(t, seedRequest(ExecSandbox))
	r.Request = id
	r.Plan.key.Request = id
	p, err := r.Encode()
	if err != nil {
		t.Fatal(err)
	}
	ref, err := ReferenceRequest2(p)
	if err != nil {
		t.Fatal(err)
	}
	h, err := EncodeHeader2(Header{Kind: Request, Length: uint32(len(p)), Request: id, Sequence: seq})
	if err != nil {
		t.Fatal(err)
	}
	return append(h[:], p...), ref
}

func receiverFixture2(t *testing.T) (*tlsReady2Fixture, *RequestReceiver2, *ChannelSession2) {
	t.Helper()
	f, stream, _ := establishedChannels2(t, true)
	binding, _, _, _, _ := hello2Seed()
	s, err := NewChannelSession2(stream, binding, true)
	if err != nil {
		t.Fatal(err)
	}
	r, err := NewRequestReceiver2(s)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { r.Close() })
	return f, r, s
}

func TestRequestReceiver2ReplayRefusalAndOwnership(t *testing.T) {
	f, r, consumed := receiverFixture2(t)
	if consumed.Close() != ErrWindow {
		t.Fatal("transferred session still usable")
	}
	copy := *r
	if copy.Close() != ErrFailed {
		t.Fatal("shallow receiver copy closed original")
	}
	out, err := copy.Next(context.Background(), receive2Grant())
	if out != nil || err != ErrFailed {
		t.Fatal("copied receiver usable")
	}
	first, ref1 := requestPacket2(t, 7, 3)
	second, ref2 := requestPacket2(t, 9, 4)
	_, err = f.peer.Write(append(first, second...))
	if err != nil {
		t.Fatal(err)
	}
	g := receive2Grant()
	g.Policy.Allowed = 0
	receipt1, err := r.Next(context.Background(), g)
	if err != nil || receipt1.Permitted() || receipt1.Reference() != ref1 || r.last != 7 {
		t.Fatal("refusal failed", err)
	}
	_, err = receipt1.Request()
	if err != ErrRequest {
		t.Fatal("refusal exposed operation")
	}
	receipt2, err := r.Next(context.Background(), receive2Grant())
	if err != nil || !receipt2.Permitted() || receipt2.Reference() != ref2 || r.last != 9 {
		t.Fatal("permitted receipt failed", err)
	}
	u, err := r.session.Usage()
	if err != nil || u != (AdmissionUsage{}) {
		t.Fatal("receive implicitly reserved/admitted", u, err)
	}
	op, err := receipt2.Request()
	if err != nil {
		t.Fatal(err)
	}
	op.Operation.Exec.Argv[0] = "mutated"
	op.Operation.Exec.Env[0].Value = "changed"
	again, err := receipt2.Request()
	if err != nil || again.Operation.Exec.Argv[0] != "/bin/echo" || again.Operation.Exec.Env[0].Value != "one" {
		t.Fatal("operation getter shared mutable state")
	}
	// A policy-refused wire ID is not retryable, even though the ledger is empty.
	replay, _ := requestPacket2(t, 7, 5)
	_, err = f.peer.Write(replay[:HeaderSize])
	if err != nil {
		t.Fatal(err)
	}
	out, err = r.Next(context.Background(), receive2Grant())
	if err == nil || out != nil || r.session != nil {
		t.Fatal("refused request ID replay accepted")
	}
	if receipt1.Reference() != ref1 || receipt2.Reference() != ref2 || receipt2.Header().Request != 9 {
		t.Fatal("receipt lost after next/close")
	}
	select {
	case <-f.raw.closed:
	default:
		t.Fatal("replay did not fence transport")
	}
	if r.Close() != nil {
		t.Fatal("repeat close")
	}
}

func TestRequestReceiver2PreflightAndLimits(t *testing.T) {
	for _, kind := range []string{"short", "large", "data", "v1", "binding", "malformed", "sequence", "max-replay"} {
		t.Run(kind, func(t *testing.T) {
			f, r, _ := receiverFixture2(t)
			packet, _ := requestPacket2(t, 1, 3)
			h := Header{Kind: Request, Length: uint32(len(packet) - HeaderSize), Request: 1, Sequence: 3}
			headerOnly := true
			switch kind {
			case "short":
				h.Length = 79
			case "large":
				h.Length = MaxRequestSize2 + 1
			case "data":
				h.Kind = Data
				h.Channel = 1
				h.Length = 1
			case "sequence":
				h.Sequence = 2
			case "max-replay":
				r.last = math.MaxUint64
			case "v1":
				packet[4] = 1
			case "binding":
				foreign, err := DecodeRequest2(packet[HeaderSize:])
				if err != nil {
					t.Fatal(err)
				}
				foreign.Operation.Session[0] ^= 1
				foreign.Plan.key.Binding.Session[0] ^= 1
				payload, err := foreign.Encode()
				if err != nil {
					t.Fatal(err)
				}
				copy(packet[HeaderSize:], payload)
				headerOnly = false
			case "malformed":
				packet[HeaderSize+68] = 1
				headerOnly = false
			}
			if kind != "v1" {
				raw, err := EncodeHeader2(h)
				if err != nil {
					t.Fatal(err)
				}
				copy(packet, raw[:])
			}
			if headerOnly {
				packet = packet[:HeaderSize]
			}
			_, err := f.peer.Write(packet)
			if err != nil {
				t.Fatal(err)
			}
			ctx, cancel := context.WithTimeout(context.Background(), time.Second)
			defer cancel()
			out, err := r.Next(ctx, receive2Grant())
			if out != nil || err == nil || errors.Is(err, context.DeadlineExceeded) {
				t.Fatal("preflight waited for payload or accepted", err)
			}
		})
	}
}

func TestRequestReceiver2ExpiryCancelAndGrant(t *testing.T) {
	for _, mode := range []string{"expiry", "context", "cancel", "bad-grant", "bad-contract", "zero-expiry", "nil-context"} {
		t.Run(mode, func(t *testing.T) {
			f, r, _ := receiverFixture2(t)
			g := receive2Grant()
			ctx, cancel := context.WithCancel(context.Background())
			defer cancel()
			var parent context.Context = ctx
			switch mode {
			case "expiry":
				g.Expires = time.Now().Add(20 * time.Millisecond)
			case "context":
				parent, cancel = context.WithTimeout(ctx, 20*time.Millisecond)
				defer cancel()
			case "cancel":
				cancel()
			case "bad-grant":
				g.Policy.Binding.Session[0] ^= 1
			case "bad-contract":
				g.Policy.Contract.MemoryBytes++
			case "zero-expiry":
				g.Expires = time.Time{}
			case "nil-context":
				parent = nil
			}
			start := time.Now()
			out, err := r.Next(parent, g)
			if out != nil || err == nil || time.Since(start) > time.Second {
				t.Fatal("expiry/config did not fence boundedly", err)
			}
			select {
			case <-f.raw.closed:
			default:
				t.Fatal("failure left transport open")
			}
		})
	}
	// Successful callback detachment: cancellation of an old receive context
	// cannot close the surviving session or its subsequent receive.
	f, r, _ := receiverFixture2(t)
	packet, _ := requestPacket2(t, 1, 3)
	_, err := f.peer.Write(packet)
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithCancel(context.Background())
	receipt, err := r.Next(ctx, receive2Grant())
	if err != nil {
		t.Fatal(err)
	}
	cancel()
	packet, _ = requestPacket2(t, 2, 4)
	_, err = f.peer.Write(packet)
	if err != nil {
		t.Fatal(err)
	}
	_, err = r.Next(context.Background(), receive2Grant())
	if err != nil || !receipt.Permitted() {
		t.Fatal("old cancellation retained transport", err)
	}
}

func TestRequestReceiver2ConstructorAtomicity(t *testing.T) {
	for _, server := range []bool{false, true} {
		f, stream, _ := establishedChannels2(t, server)
		binding, _, _, _, _ := hello2Seed()
		s, err := NewChannelSession2(stream, binding, server)
		if err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { s.Close() })
		if server {
			err = s.Reserve(admissionKey(1, 0x33), []WindowChannel{{1, 1, WindowReceive}})
			if err != nil {
				t.Fatal(err)
			}
		}
		r, err := NewRequestReceiver2(s)
		if r != nil || err != ErrRequest || !s.live() {
			t.Fatal("invalid construction consumed session", err)
		}
		select {
		case <-f.raw.closed:
			t.Fatal("construction rejection closed caller")
		default:
		}
	}
	for _, s := range []*ChannelSession2{nil, {}} {
		r, err := NewRequestReceiver2(s)
		if r != nil || err != ErrRequest {
			t.Fatal("default session accepted")
		}
	}
	var receipt *ReceivedRequest2
	if receipt.Permitted() || receipt.Header() != (Header{}) || receipt.Reference() != (RequestReference2{}) {
		t.Fatal("nil receipt fabricated metadata")
	}
}

func TestRequestReceiver2DeadlinesAndFragmentation(t *testing.T) {
	// The emulated session deadline can no longer fail at the transport;
	// an already-expired bound must still fence without publishing.
	f, r, _ := receiverFixture2(t)
	grant := receive2Grant()
	grant.Expires = time.Now().Add(-time.Millisecond)
	out, err := r.Next(context.Background(), grant)
	if err == nil || out != nil || r.session != nil {
		t.Fatal("expired deadline published request", err)
	}
	f, r, _ = receiverFixture2(t)
	packet, ref := requestPacket2(t, 1, 3)
	wrote := make(chan error, 1)
	go func() {
		for _, b := range packet {
			_, err := f.peer.Write([]byte{b})
			if err != nil {
				wrote <- err
				return
			}
		}
		wrote <- nil
	}()
	out, err = r.Next(context.Background(), receive2Grant())
	if err != nil || out.Reference() != ref {
		t.Fatal("fragmented request", err)
	}
	err = <-wrote
	if err != nil {
		t.Fatal(err)
	}
	if dl := r.session.owner.reader.deadline.Load(); dl != 0 {
		t.Fatal("successful receive retained deadline", dl)
	}
}

func TestRequestReceiver2Cap(t *testing.T) {
	f, r, _ := receiverFixture2(t)
	start := time.Now()
	out, err := r.Next(context.Background(), receive2Grant())
	if out != nil || !errors.Is(err, context.DeadlineExceeded) || time.Since(start) < 4900*time.Millisecond || time.Since(start) > 7*time.Second {
		t.Fatal("independent five-second cap", time.Since(start), err)
	}
	select {
	case <-f.raw.closed:
	default:
		t.Fatal("cap left transport open")
	}
}
