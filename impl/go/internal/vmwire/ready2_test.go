package vmwire

import (
	"bytes"
	"context"
	"errors"
	"net"
	"testing"
	"time"
)

type readyResult2 struct {
	stream *ReadyStream2
	err    error
}

func TestEstablish2TransferAndProvenance(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	binding, required, available, _, _ := hello2Seed()
	a, b := tlsSockets(t)
	craw, sraw := observe(a), observe(b)
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	done := make(chan readyResult2, 1)
	go func() {
		s, err := Establish2(ctx, sraw, true, server.identity(client), binding, available)
		done <- readyResult2{s, err}
	}()
	c, err := Establish2(ctx, craw, false, client.identity(server), binding, required)
	s := <-done
	if err != nil || s.err != nil {
		t.Fatalf("establish2: client=%v server=%v", err, s.err)
	}
	if c.Agreement != required || s.stream.Agreement != required || c.NextSequence != 3 || s.stream.NextSequence != 2 {
		t.Fatal("agreement/sequence changed")
	}
	cancel()
	for _, raw := range []*observedConn{craw, sraw} {
		raw.mu.Lock()
		valid := len(raw.deadlines) == 2 && !raw.deadlines[0].IsZero() && raw.deadlines[1].IsZero()
		raw.mu.Unlock()
		if !valid {
			t.Fatal("hello deadlines not removed")
		}
		select {
		case <-raw.closed:
			t.Fatal("handoff retained cancellation callback")
		default:
		}
	}
	// Wrong metadata/role/binding and fabricated public fields cannot claim it.
	for _, mode := range []string{"default", "fabricated", "binding", "role", "agreement", "decoder", "sequence", "conn"} {
		copy := *c
		b, role := binding, false
		switch mode {
		case "default":
			copy = ReadyStream2{}
		case "fabricated":
			copy.owner = nil
		case "binding":
			b.Incarnation[0] ^= 1
		case "role":
			role = true
		case "agreement":
			copy.Agreement.Channels--
		case "decoder":
			copy.Decoder = NewDecoder2(copy.Conn)
		case "sequence":
			copy.NextSequence++
		case "conn":
			copy.Conn = s.stream.Conn
		}
		o, err := copy.take(b, role)
		if o != nil || err != ErrHello {
			t.Fatal("invalid provenance accepted", mode)
		}
	}
	copy := *c
	o, err := c.take(binding, false)
	if err != nil || o.raw != craw || o.decoder != c.Decoder || o.agreement != required {
		t.Fatal("valid transfer refused", err)
	}
	o, err = copy.take(binding, false)
	if o != nil || err != ErrHello {
		t.Fatal("copy duplicated transfer")
	}
	for _, step := range []struct {
		from, to *ReadyStream2
		kind     Kind
	}{{c, s.stream, Request}, {s.stream, c, Reply}} {
		step.from.Conn.SetDeadline(time.Now().Add(time.Second))
		step.to.Conn.SetDeadline(time.Now().Add(time.Second))
		h, err := EncodeHeader2(Header{Kind: step.kind, Length: 1, Request: 1, Sequence: step.from.NextSequence})
		if err != nil {
			t.Fatal(err)
		}
		n, err := step.from.Conn.Write(append(h[:], 'x'))
		if err != nil || n != HeaderSize+1 {
			t.Fatal("post-handoff write", err)
		}
		f, err := step.to.Decoder.ReadFrame()
		if err != nil || f.Sequence != step.from.NextSequence || !bytes.Equal(f.Payload, []byte{'x'}) {
			t.Fatal("decoder reset/lost bytes", err)
		}
	}
	// An advanced or reset decoder is not the pristine readiness transfer.
	o, err = s.stream.take(binding, true)
	if o != nil || err != ErrHello {
		t.Fatal("advanced decoder accepted")
	}
	*s.stream.Decoder = *NewDecoder2(s.stream.Conn)
	o, err = s.stream.take(binding, true)
	if o != nil || err != ErrHello {
		t.Fatal("reset decoder accepted")
	}
}

func TestEstablish2ConfigurationAndVersion(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, role := range []bool{false, true} {
		for _, mode := range []string{"binding", "contract", "windows", "identity", "cancelled", "v1"} {
			binding, required, _, _, _ := hello2Seed()
			a, b := tlsSockets(t)
			raw := observe(a)
			ctx, cancel := context.WithTimeout(context.Background(), time.Second)
			id := client.identity(server)
			if mode == "binding" {
				binding = Binding{}
			}
			if mode == "contract" {
				required.MemoryBytes = 0
			}
			if mode == "windows" {
				required.ChannelBudget = ChannelBudget{}
			}
			if mode == "identity" {
				id = TLSIdentity{}
			}
			if mode == "cancelled" {
				cancel()
			}
			peerDone := make(chan error, 1)
			if mode == "v1" {
				go func() { _, err := AuthenticatedTLS(ctx, b, !role, server.identity(client)); peerDone <- err }()
			}
			s, err := Establish2(ctx, raw, role, id, binding, required)
			if mode == "v1" {
				if <-peerDone == nil {
					t.Fatal("v1 peer authenticated")
				}
			}
			cancel()
			b.Close()
			if s != nil || err == nil {
				t.Fatal("invalid configuration/version admitted", mode)
			}
			if mode == "cancelled" && err != context.Canceled {
				t.Fatal("cancellation lost", err)
			}
			select {
			case <-raw.closed:
			default:
				t.Fatal("failure leaked transport", mode)
			}
		}
	}
}

func TestEstablish2FreshNonces(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, role := range []bool{false, true} {
		var previous [32]byte
		for round := 0; round < 2; round++ {
			binding, required, available, _, _ := hello2Seed()
			c, s := helloPair2(t)
			profile, peer := required, s
			if role {
				profile, peer = available, c
			}
			a, b := tlsSockets(t)
			ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
			done := make(chan readyResult2, 1)
			go func() {
				stream, err := Establish2(ctx, a, role, client.identity(server), binding, profile)
				done <- readyResult2{stream, err}
			}()
			conn, err := AuthenticatedTLS2(ctx, b, !role, server.identity(client))
			if err != nil {
				cancel()
				t.Fatal(err)
			}
			_, err = negotiateHello2(ctx, conn, b, peer)
			result := <-done
			cancel()
			if err != nil || result.err != nil {
				t.Fatal("nonce exchange", err, result.err)
			}
			nonce := peer.base.msg.client
			if role {
				nonce = peer.base.msg.server
			}
			if !nonzero(nonce[:]) || nonce == previous {
				t.Fatal("zero/reused nonce")
			}
			previous = nonce
		}
	}
}

func TestHello2IOFaults(t *testing.T) {
	for _, mode := range []string{"partial", "zero", "write-error", "read-error", "deadline-error", "clear-error", "cancel-after-confirm", "truncated", "oversized", "request", "v1"} {
		c, s := helloPair2(t)
		helloOffer2(t, c, s)
		ack := helloNext2(t, s)
		h, err := EncodeHeader2(ack.Header)
		if err != nil {
			t.Fatal(err)
		}
		input := append(h[:], ack.Payload...)
		if mode == "truncated" {
			input = input[:len(input)-1]
		}
		if mode == "v1" {
			input[4] = 1
		}
		if mode == "oversized" || mode == "request" {
			header := Header{Kind: Hello, Length: 65536, Sequence: 1}
			if mode == "request" {
				header = Header{Kind: Request, Length: MaxPayload, Request: 1, Sequence: 1}
			}
			h, err = EncodeHeader2(header)
			if err != nil {
				t.Fatal(err)
			}
			input = h[:]
		}
		c, _ = helloPair2(t)
		a, b := net.Pipe()
		raw := observe(a)
		conn := &scriptedHelloConn{Conn: raw, input: bytes.NewReader(input), maxWrite: 1}
		if mode == "zero" {
			conn.maxWrite = 0
		}
		if mode == "write-error" {
			conn.writeError = errors.New("secret")
		}
		if mode == "read-error" {
			conn.readError = errors.New("secret")
		}
		if mode == "deadline-error" {
			conn.failDeadlineCall = 1
		}
		if mode == "clear-error" {
			conn.failDeadlineCall = 2
		}
		ctx, cancel := context.WithCancel(context.Background())
		if mode == "cancel-after-confirm" {
			conn.onClear = cancel
		}
		decoder, err := negotiateHello2(ctx, conn, raw, c)
		cancel()
		b.Close()
		raw.Close()
		if mode == "partial" {
			if err != nil || decoder == nil || !c.Ready() || conn.output.Len() != 2*(HeaderSize+HelloSize2) {
				t.Fatal("short write failed", err)
			}
			continue
		}
		want := ErrHello
		if mode == "cancel-after-confirm" {
			want = context.Canceled
		}
		if decoder != nil || err != want || c.Ready() || c.Sent() != ErrHello {
			t.Fatal("fault revived hello2", mode, err)
		}
		if (mode == "oversized" || mode == "request") && conn.reads != 1 {
			t.Fatal("header policy read payload")
		}
	}
}

func TestHello2CancellationAndJoin(t *testing.T) {
	for _, mode := range []string{"read", "confirm", "join"} {
		c, s := helloPair2(t)
		a, b := net.Pipe()
		t.Cleanup(func() { a.Close(); b.Close() })
		raw := observe(a)
		ctx, cancel := context.WithCancel(context.Background())
		t.Cleanup(cancel)
		done := make(chan error, 1)
		if mode == "read" {
			go func() { _, err := negotiateHello2(ctx, raw, raw, s); done <- err }()
			cancel()
			if <-done != context.Canceled || s.Ready() {
				t.Fatal("blocked read cancellation")
			}
			continue
		}
		helloAck2(t, c, s)
		if mode == "confirm" {
			conn := &writeSignalConn{Conn: raw, entered: make(chan struct{})}
			go func() { _, err := negotiateHello2(ctx, conn, raw, c); done <- err }()
			<-conn.entered
			cancel()
		} else {
			c, s = helloPair2(t)
			helloOffer2(t, c, s)
			ack := helloNext2(t, s)
			h, err := EncodeHeader2(ack.Header)
			if err != nil {
				t.Fatal(err)
			}
			c, _ = helloPair2(t)
			closer := &gatedCloser{Closer: raw, entered: make(chan struct{}), release: make(chan struct{})}
			conn := &scriptedHelloConn{Conn: raw, input: bytes.NewReader(append(h[:], ack.Payload...)), maxWrite: 192}
			cleared := make(chan struct{})
			conn.onClear = func() { cancel(); <-closer.entered; close(cleared) }
			go func() { _, err := negotiateHello2(ctx, conn, closer, c); done <- err }()
			<-cleared
			select {
			case err := <-done:
				t.Fatal("callback not joined", err)
			case <-time.After(10 * time.Millisecond):
			}
			close(closer.release)
		}
		if <-done != context.Canceled || c.Ready() || c.Sent() != ErrHello {
			t.Fatal("late confirmation revived cancellation", mode)
		}
	}
}

func TestEstablish2HelloDeadline(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	binding, required, _, _, _ := hello2Seed()
	// Match v1's caller budget: a 100 ms TLS+hello budget can expire during
	// authentication on a loaded race runner, before the intended hello stall.
	for _, timeout := range []time.Duration{time.Second, 0} {
		a, b := tlsSockets(t)
		raw := observe(a)
		ctx := context.Background()
		cancel := func() {}
		if timeout != 0 {
			ctx, cancel = context.WithTimeout(ctx, timeout)
		}
		done := make(chan readyResult2, 1)
		start := time.Now()
		go func() {
			stream, err := Establish2(ctx, raw, false, client.identity(server), binding, required)
			done <- readyResult2{stream, err}
		}()
		conn, err := AuthenticatedTLS2(context.Background(), b, true, server.identity(client))
		if err != nil {
			cancel()
			t.Fatal(err)
		}
		_, err = NewDecoder2(conn).ReadFrame()
		if err != nil {
			cancel()
			t.Fatal(err)
		}
		result := <-done
		cancel()
		if result.stream != nil || result.err != context.DeadlineExceeded {
			t.Fatal("deadline lost", result.err)
		}
		elapsed := time.Since(start)
		if (timeout == 0 && elapsed < HelloTimeout-100*time.Millisecond) || elapsed > HelloTimeout+2*time.Second ||
			(timeout != 0 && elapsed > timeout+time.Second) {
			t.Fatal("hello cap not enforced", elapsed)
		}
		select {
		case <-raw.closed:
		default:
			t.Fatal("deadline leaked transport")
		}
	}
}

func TestEstablish2TLSFragmentationAndCoalescing(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, role := range []bool{false, true} {
		for _, fragmented := range []bool{false, true} {
			binding, required, available, _, _ := hello2Seed()
			c, s := helloPair2(t)
			profile, peer := required, s
			if role {
				profile, peer = available, c
			}
			a, b := tlsSockets(t)
			ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
			t.Cleanup(cancel)
			done := make(chan readyResult2, 1)
			go func() {
				stream, err := Establish2(ctx, a, role, client.identity(server), binding, profile)
				done <- readyResult2{stream, err}
			}()
			conn, err := AuthenticatedTLS2(ctx, b, !role, server.identity(client))
			if err != nil {
				t.Fatal(err)
			}
			conn.SetDeadline(time.Now().Add(2 * time.Second))
			decoder := NewDecoder2(conn)
			kind, seq := Reply, uint64(2)
			if role {
				kind, seq = Request, 3
			}
			app, err := EncodeHeader2(Header{Kind: kind, Length: 1, Request: 1, Sequence: seq})
			if err != nil {
				t.Fatal(err)
			}
			for !peer.Ready() {
				f, err := peer.Next()
				if err != nil {
					t.Fatal(err)
				}
				if f != nil {
					h, err := EncodeHeader2(f.Header)
					if err != nil {
						t.Fatal(err)
					}
					data := append(h[:], f.Payload...)
					// The peer's last hello write carries application bytes too.
					// They must survive TLS buffering without resetting/overreading
					// the decoder or being consumed as hello payload.
					if f.Payload[1] != 1 {
						data = append(data, append(app[:], 'z')...)
					}
					for len(data) != 0 {
						part := data
						if fragmented {
							part = part[:1]
						}
						n, err := conn.Write(part)
						if err != nil || n != len(part) {
							t.Fatal("TLS hello write", err)
						}
						data = data[n:]
					}
					if peer.Sent() != nil {
						t.Fatal("hello commit")
					}
					if peer.Ready() {
						break
					}
				}
				incoming, err := decoder.ReadFrame()
				if err != nil || peer.Receive(incoming) != nil {
					t.Fatal("TLS hello receive", err)
				}
			}
			result := <-done
			if result.err != nil {
				t.Fatal("establish2", result.err)
			}
			result.stream.Conn.SetDeadline(time.Now().Add(time.Second))
			f, err := result.stream.Decoder.ReadFrame()
			if err != nil || f.Kind != kind || f.Sequence != seq || !bytes.Equal(f.Payload, []byte{'z'}) {
				t.Fatal("coalesced application lost", role, fragmented, err)
			}
			cancel()
		}
	}
}

// A writer may return a prefix with an error, including the final byte. Neither
// case is a full-write commit. Also reject impossible counts, not just zero.
type failingHelloWrite2 struct {
	*scriptedHelloConn
	mode string
}

func (c *failingHelloWrite2) Write(p []byte) (int, error) {
	if c.mode == "impossible" {
		return len(p) + 1, nil
	}
	if c.mode == "prefix" {
		return len(p) / 2, errors.New("secret")
	}
	return len(p), errors.New("secret")
}

func TestHello2PartialConfirmationFailures(t *testing.T) {
	for _, mode := range []string{"prefix", "final-byte", "impossible"} {
		c, s := helloPair2(t)
		helloAck2(t, c, s)
		a, b := net.Pipe()
		raw := observe(a)
		conn := &failingHelloWrite2{scriptedHelloConn: &scriptedHelloConn{Conn: raw}, mode: mode}
		d, err := negotiateHello2(context.Background(), conn, raw, c)
		b.Close()
		if err != ErrHello || d != nil || c.Ready() || c.Sent() != ErrHello {
			t.Fatal("partial/error confirmation committed", mode, err)
		}
		select {
		case <-raw.closed:
		default:
			t.Fatal("failed confirmation leaked connection")
		}
	}
}
