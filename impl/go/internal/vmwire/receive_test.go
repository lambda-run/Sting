package vmwire

import (
	"bytes"
	"context"
	"errors"
	"io"
	"math"
	"testing"
	"time"
)

func requestReceiverPair(t *testing.T) (*ReadyStream, *RequestReceiver, *ReadyStream, *observedConn) {
	t.Helper()
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	r := seedRequest(ExecSandbox)
	contract := Contract{RequiredIsolation, 1 << 28, 64}
	a, b := tlsSockets(t)
	raw := observe(b)
	clientRaw := observe(a)
	t.Cleanup(func() { a.Close(); b.Close() })
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	done := make(chan readyResult, 1)
	go func() {
		s, err := Establish(ctx, raw, true, server.identity(client), r.Binding, contract)
		done <- readyResult{s, err}
	}()
	c, err := Establish(ctx, clientRaw, false, client.identity(server), r.Binding, contract)
	s := <-done
	if err != nil || s.err != nil {
		t.Fatal("establish receiver pair", err, s.err)
	}
	alias := *s.stream
	receiver, err := NewRequestReceiver(s.stream)
	if err != nil || s.stream.Conn != nil || s.stream.Decoder != nil {
		t.Fatal("stream not consumed", err)
	}
	t.Cleanup(func() { receiver.Close() })
	return c, receiver, &alias, raw
}

func receiveGrant() RequestGrant {
	r := seedRequest(ExecSandbox)
	return RequestGrant{Policy: RequestPolicy{Binding: r.Binding, Target: r.Target,
		Contract: Contract{RequiredIsolation, 1 << 28, 64}, Allowed: AllOperations}, Expires: time.Now().Add(time.Minute)}
}

func requestBytes(t *testing.T, id, sequence uint64, mutate func(*BrokerRequest)) []byte {
	t.Helper()
	r := seedRequest(ExecSandbox)
	if mutate != nil {
		mutate(&r)
	}
	p, err := r.MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	h, err := EncodeHeader(Header{Kind: Request, Length: uint32(len(p)), Request: id, Sequence: sequence})
	if err != nil {
		t.Fatal(err)
	}
	return append(h[:], p...)
}

func assertReceiverClosed(t *testing.T, r *RequestReceiver, raw *observedConn) {
	t.Helper()
	select {
	case <-raw.closed:
	default:
		t.Fatal("failed receive leaked raw transport")
	}
	out, err := r.Next(context.Background(), receiveGrant())
	if out != nil || err != ErrFailed || r.Close() != nil {
		t.Fatal("terminal receiver revived", err)
	}
}

func TestRequestReceiverTransferSequenceOwnership(t *testing.T) {
	c, r, alias, raw := requestReceiverPair(t)
	_, err := NewRequestReceiver(alias)
	if err != ErrRequest {
		t.Fatal("copied stream reused")
	}
	_, err = NewRequestReceiver(c)
	if err != ErrRequest || c.Conn == nil {
		t.Fatal("client stream accepted or consumed")
	}
	ctx, cancel := context.WithCancel(context.Background())
	p := append(requestBytes(t, 1, 3, nil), requestBytes(t, math.MaxUint64, 4, nil)...)
	_, err = c.Conn.Write(p) // coalesced TLS plaintext must not consume next frame
	if err != nil {
		t.Fatal(err)
	}
	first, err := r.Next(ctx, receiveGrant())
	if err != nil || first.Header.Request != 1 || r.owner.decoder.seq.last != 3 {
		t.Fatal("first receive/continuous sequence", err)
	}
	cancel() // disarmed callback must not close the transferred receive phase
	select {
	case <-raw.closed:
		t.Fatal("success retained cancellation callback")
	default:
	}
	second, err := r.Next(context.Background(), receiveGrant())
	if err != nil || second.Header.Request != math.MaxUint64 || first.Request.Exec.Argv[0] != "/bin/echo" {
		t.Fatal("second receive/owned first result", err)
	}
	raw.mu.Lock()
	deadlines := append([]time.Time(nil), raw.readDeadlines...)
	raw.mu.Unlock()
	if len(deadlines) != 4 || deadlines[0].IsZero() || !deadlines[1].IsZero() || deadlines[2].IsZero() || !deadlines[3].IsZero() {
		t.Fatal("successful receive retained read deadline")
	}
	_, err = c.Conn.Write(requestBytes(t, 1, 5, nil))
	if err != nil {
		t.Fatal(err)
	}
	out, err := r.Next(context.Background(), receiveGrant())
	if out != nil || err != ErrRequest {
		t.Fatal("wrapped request id accepted", err)
	}
	assertReceiverClosed(t, r, raw)
	if first.Request.Exec.Env[0].Value != "one" {
		t.Fatal("close invalidated returned strings")
	}
}

func TestRequestReceiverRejects(t *testing.T) {
	for _, name := range []string{"binding", "target", "operation", "sequence-replay", "sequence-skip", "request-replay", "malformed", "oversize-header", "wrong-kind", "content-grant"} {
		t.Run(name, func(t *testing.T) {
			c, r, _, raw := requestReceiverPair(t)
			grant := receiveGrant()
			p := requestBytes(t, 1, 3, nil)
			switch name {
			case "binding":
				p = requestBytes(t, 1, 3, func(r *BrokerRequest) { r.Incarnation[0] ^= 1 })
			case "target":
				grant.Policy.Target[0] ^= 1
			case "operation":
				grant.Policy.Allowed = 1
			case "sequence-replay":
				p = requestBytes(t, 1, 2, nil)
			case "sequence-skip":
				p = requestBytes(t, 1, 4, nil)
			case "request-replay":
				r.last = 1
			case "malformed":
				p[HeaderSize+2] = 1
			case "oversize-header":
				h, err := EncodeHeader(Header{Kind: Request, Length: MaxPayload, Request: 1, Sequence: 3})
				if err != nil {
					t.Fatal(err)
				}
				p = h[:]
			case "wrong-kind":
				p[5] = byte(Reply)
			case "content-grant":
				p = requestBytes(t, 1, 3, func(r *BrokerRequest) { *r = seedRequest(DiffSandbox) })
			}
			_, err := c.Conn.Write(p)
			if err != nil {
				t.Fatal(err)
			}
			out, err := r.Next(context.Background(), grant)
			if out != nil || err != ErrRequest {
				t.Fatal("invalid request accepted", err)
			}
			assertReceiverClosed(t, r, raw)
		})
	}
}

func TestRequestReceiverDeadlineCancellation(t *testing.T) {
	for _, name := range []string{"expired-grant", "short-grant", "context-deadline", "cancelled", "cancel-partial", "truncated", "no-expiry", "wrong-contract", "default-policy"} {
		t.Run(name, func(t *testing.T) {
			c, r, _, raw := requestReceiverPair(t)
			grant := receiveGrant()
			ctx, cancel := context.WithCancel(context.Background())
			defer cancel()
			want := context.DeadlineExceeded
			switch name {
			case "expired-grant":
				grant.Expires = time.Now().Add(-time.Second)
			case "short-grant":
				grant.Expires = time.Now().Add(30 * time.Millisecond)
			case "context-deadline":
				var stop context.CancelFunc
				ctx, stop = context.WithTimeout(ctx, 30*time.Millisecond)
				defer stop()
			case "cancelled":
				cancel()
				want = context.Canceled
			case "cancel-partial":
				_, err := c.Conn.Write(requestBytes(t, 1, 3, nil)[:HeaderSize+1])
				if err != nil {
					t.Fatal(err)
				}
				timer := time.AfterFunc(30*time.Millisecond, cancel)
				defer timer.Stop()
				want = context.Canceled
			case "truncated":
				// Peer hung up without a request: a clean EOF, not a
				// malformed request — the serve loop ends quietly on it.
				c.owner.raw.Close()
				want = io.EOF
			case "no-expiry":
				grant.Expires = time.Time{}
				want = ErrRequest
			case "wrong-contract":
				grant.Policy.Contract.MemoryBytes++
				want = ErrRequest
			case "default-policy":
				grant.Policy = RequestPolicy{}
				want = ErrRequest
			}
			start := time.Now()
			out, err := r.Next(ctx, grant)
			if out != nil || !errors.Is(err, want) || time.Since(start) > time.Second {
				t.Fatal("deadline/cancellation/cleanup", err, time.Since(start))
			}
			assertReceiverClosed(t, r, raw)
		})
	}
}

func TestRequestReceiverFragmented(t *testing.T) {
	c, r, _, _ := requestReceiverPair(t)
	p := requestBytes(t, 42, 3, nil)
	done := make(chan error, 1)
	go func() {
		for _, b := range p {
			_, err := c.Conn.Write([]byte{b})
			if err != nil {
				done <- err
				return
			}
		}
		done <- nil
	}()
	out, err := r.Next(context.Background(), receiveGrant())
	writeErr := <-done
	if err != nil || writeErr != nil || out.Header.Request != 42 {
		t.Fatal("fragmented TLS request", err, writeErr)
	}
	payload, err := out.Request.MarshalBinary()
	if err != nil || !bytes.Equal(payload, p[HeaderSize:]) {
		t.Fatal("owned payload changed", err)
	}
}

func TestReceiveRequestFiveSecondCap(t *testing.T) {
	_, r, _, raw := requestReceiverPair(t)
	start := time.Now()
	out, err := r.Next(context.Background(), receiveGrant())
	elapsed := time.Since(start)
	if out != nil || err != context.DeadlineExceeded || elapsed < RequestTimeout-100*time.Millisecond || elapsed > RequestTimeout+2*time.Second {
		t.Fatal("real receive cap", err, elapsed)
	}
	assertReceiverClosed(t, r, raw)
}

func TestRequestReceiverCannotManufactureReadyState(t *testing.T) {
	_, err := NewRequestReceiver(&ReadyStream{})
	if err != ErrRequest {
		t.Fatal("manufactured readiness accepted")
	}
	_, _, alias, _ := requestReceiverPair(t)
	// The copy has already been consumed and cannot become a fresh owner even
	// after rewriting its exported framing sequence or metadata.
	alias.NextSequence = 2
	alias.Decoder.seq.last = 2
	_, err = NewRequestReceiver(alias)
	if err != ErrRequest {
		t.Fatal("resetting exported state revived transfer token")
	}
}

func TestRequestReceiverDeadlineSetupAndHandoffFailure(t *testing.T) {
	for _, failAt := range []int{1, 2} {
		c, r, _, raw := requestReceiverPair(t)
		raw.mu.Lock()
		raw.failReadDeadline = failAt
		raw.mu.Unlock()
		_, err := c.Conn.Write(requestBytes(t, 1, 3, nil))
		if err != nil {
			t.Fatal(err)
		}
		out, err := r.Next(context.Background(), receiveGrant())
		if out != nil || err != ErrRequest {
			t.Fatal("deadline setup/handoff failure published request", err)
		}
		assertReceiverClosed(t, r, raw)
	}
}
