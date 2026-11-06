package vmwire

import (
	"context"
	"testing"
	"time"
)

func establishedChannels2(t *testing.T, server bool) (*tlsReady2Fixture, *ReadyStream2, context.CancelFunc) {
	t.Helper()
	ctx, cancel := context.WithCancel(context.Background())
	t.Cleanup(cancel)
	f := startGoReady2TLS(t, ctx, server, nil)
	c, s := helloPair2(t)
	peer := s
	if server {
		peer = c
	}
	peerCtx, peerCancel := context.WithTimeout(context.Background(), 2*time.Second)
	_, err := negotiateHello2(peerCtx, f.peer, f.peer.NetConn(), peer)
	peerCancel()
	if err != nil {
		t.Fatal("channel-session peer hello", err)
	}
	result := f.wait()
	if result.err != nil {
		t.Fatal("channel-session readiness", result.err)
	}
	return f, result.stream, cancel
}

func TestChannelSession2ProvenanceAndSharedBudget(t *testing.T) {
	for _, server := range []bool{false, true} {
		f, stream, cancel := establishedChannels2(t, server)
		binding, required, _, _, _ := hello2Seed()
		original := *stream
		previousSequence := stream.Decoder.decoder.seq.last
		for _, invalid := range []string{"default", "fabricated", "binding", "role", "budget", "contract", "sequence", "decoder", "connection"} {
			copy := *stream
			b, role := binding, server
			switch invalid {
			case "default":
				copy = ReadyStream2{}
			case "fabricated":
				copy.owner = nil
			case "binding":
				b.Incarnation[0] ^= 1
			case "role":
				role = !role
			case "budget":
				copy.Agreement.AggregateBytes++
			case "contract":
				copy.Agreement.MemoryBytes++
			case "sequence":
				copy.NextSequence++
			case "decoder":
				copy.Decoder = NewDecoder2(copy.Conn)
			case "connection":
				copy.Conn = nil
			}
			s, err := NewChannelSession2(&copy, b, role)
			if s != nil || err != ErrWindow || *stream != original {
				t.Fatal("invalid transfer consumed/mutated readiness", invalid, err)
			}
			select {
			case <-f.raw.closed:
				t.Fatal("invalid transfer closed caller transport")
			default:
			}
		}
		session, err := NewChannelSession2(stream, binding, server)
		if err != nil || *stream != (ReadyStream2{}) || session.owner != original.owner || session.owner.decoder != original.Decoder || session.owner.agreement != required || session.owner.decoder.decoder.seq.last != previousSequence || session.owner.decoder.decoder.r != original.owner.reader {
			t.Fatal("ready stream not transferred intact", err)
		}
		t.Cleanup(func() { session.Close() })
		alias := original
		duplicate, err := NewChannelSession2(&alias, binding, server)
		if duplicate != nil || err != ErrWindow {
			t.Fatal("ready alias duplicated session")
		}
		cancel()
		select {
		case <-f.raw.closed:
			t.Fatal("old context retained transferred stream")
		default:
		}
		copied := *session
		if copied.Close() != ErrWindow || copied.Reserve(admissionKey(1, 0x33), []WindowChannel{{1, 1, WindowReceive}}) != ErrWindow || copied.Step(ChannelKey{}, 1, 1, 1) != ErrWindow {
			t.Fatal("copied channel session usable")
		}
		for i := uint64(1); i <= 2; i++ {
			if session.Reserve(admissionKey(i, 0x33), []WindowChannel{{uint32(i), required.PerChannelBytes, WindowReceive}}) != nil {
				t.Fatal("negotiated reservation refused")
			}
			for _, action := range []WindowAction{WindowReceiveEnd, WindowPrepareDrained, WindowCommitDrained} {
				if session.Step(admissionKey(i, 0x33), uint32(i), action, 0) != nil {
					t.Fatal("bound settlement failed")
				}
			}
			if !session.ChannelsSettled(admissionKey(i, 0x33)) {
				t.Fatal("bound settlement missing")
			}
		}
		key := admissionKey(3, 0x44)
		if session.Reserve(key, []WindowChannel{{3, 1, WindowReceive}}) != ErrWindow {
			t.Fatal("negotiated aggregate duplicated")
		}
		usage, err := session.Usage()
		if err != nil || usage.CapacityBytes != required.AggregateBytes || usage.Channels != 2 || usage.Failed {
			t.Fatal("session budget/refusal changed", usage, err)
		}
		select {
		case <-f.raw.closed:
			t.Fatal("ordinary refusal closed active transport")
		default:
		}
		if session.Step(admissionKey(1, 0x33), 1, WindowPrepareData, 1) != ErrWindow {
			t.Fatal("wrong-direction step accepted")
		}
		usage, err = session.Usage()
		if err != nil || !usage.Failed || usage.CapacityBytes != required.AggregateBytes {
			t.Fatal("terminal failure reclaimed reservations", err)
		}
		select {
		case <-f.raw.closed:
		default:
			t.Fatal("step failure did not close transport")
		}
		f.peer.SetReadDeadline(time.Now().Add(time.Second))
		n, err := f.peer.Read(make([]byte, 1))
		if n != 0 || err == nil {
			t.Fatal("peer did not observe fenced stream", err)
		}
		if session.Close() != nil || session.Close() != nil || session.Reserve(key, []WindowChannel{{3, 1, WindowReceive}}) != ErrWindow || session.ChannelsSettled(admissionKey(1, 0x33)) {
			t.Fatal("closed channel session revived")
		}
	}
}

func TestChannelSession2ContinuousDecoderAndClose(t *testing.T) {
	for _, server := range []bool{false, true} {
		f, stream, _ := establishedChannels2(t, server)
		binding, _, _, _, _ := hello2Seed()
		s, err := NewChannelSession2(stream, binding, server)
		if err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { s.Close() })
		sequence, kind := uint64(3), Request
		if !server {
			sequence, kind = 2, Reply
		}
		h, err := EncodeHeader2(Header{Kind: kind, Length: 1, Request: 1, Sequence: sequence})
		if err != nil {
			t.Fatal(err)
		}
		n, err := f.peer.Write(append(h[:], 'x'))
		if err != nil || n != HeaderSize+1 {
			t.Fatal(err)
		}
		// Test-only private access checks framing continuity, not request/exec
		// dispatch. There is deliberately no public raw stream/decoder getter.
		frame, err := s.owner.decoder.ReadFrame()
		if err != nil || frame.Sequence != sequence || string(frame.Payload) != "x" {
			t.Fatal("bound decoder reset/lost bytes", err)
		}
		if s.Close() != nil {
			t.Fatal("close failed")
		}
		usage, err := s.Usage()
		if err != nil || !usage.Failed {
			t.Fatal("closed owner has no failed snapshot")
		}
	}
	for _, s := range []*ChannelSession2{nil, {}} {
		if s.Close() != ErrWindow || s.Reserve(ChannelKey{}, nil) != ErrWindow || s.Step(ChannelKey{}, 1, 1, 1) != ErrWindow || s.LocallyEnded(ChannelKey{}) {
			t.Fatal("default session usable")
		}
	}
	s, err := NewChannelSession2(nil, Binding{}, false)
	if s != nil || err != ErrWindow {
		t.Fatal("nil readiness accepted")
	}
}

func TestChannelSession2NegotiatedCountAndPerChannel(t *testing.T) {
	for _, server := range []bool{false, true} {
		f, stream, _ := establishedChannels2(t, server)
		binding, required, _, _, _ := hello2Seed()
		s, err := NewChannelSession2(stream, binding, server)
		if err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { s.Close() })
		if s.Reserve(admissionKey(1, 0x33), []WindowChannel{{1, required.PerChannelBytes + 1, WindowReceive}}) != ErrWindow {
			t.Fatal("negotiated per-channel cap bypassed")
		}
		if s.Reserve(admissionKey(1, 0x33), []WindowChannel{{1, 1, WindowReceive}, {2, 1, WindowSend}, {3, 1, WindowReceive}}) != nil {
			t.Fatal("valid count plan not admitted after refusal")
		}
		if s.Reserve(admissionKey(2, 0x44), []WindowChannel{{4, 1, WindowReceive}}) != ErrWindow {
			t.Fatal("negotiated count bypassed with spare bytes")
		}
		u, err := s.Usage()
		if err != nil || u.Channels != required.Channels || u.CapacityBytes != 3 || u.Failed {
			t.Fatal("negotiated count usage changed", u, err)
		}
		select {
		case <-f.raw.closed:
			t.Fatal("ordinary count refusal closed transport")
		default:
		}
	}
}
