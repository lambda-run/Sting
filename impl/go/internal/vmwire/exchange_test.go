package vmwire

import (
	"bytes"
	"context"
	"math"
	"testing"
	"time"
)

func exchangePair(t *testing.T) (*ControlExchange, *RequestReceiver, *ReadyStream) {
	t.Helper()
	client, server, _, _ := requestReceiverPair(t)
	copy := *client
	c, err := NewControlExchange(client)
	if err != nil || client.Conn != nil || client.Decoder != nil {
		t.Fatal("exchange transfer", err)
	}
	t.Cleanup(func() { c.Close() })
	_, err = NewControlExchange(&copy)
	if err != ErrExchange {
		t.Fatal("copied client reused")
	}
	return c, server, &copy
}

func exchangeGrant() ExchangeGrant {
	return ExchangeGrant{RequestGrant: receiveGrant(), MaxFiles: MaxDiffFiles, MaxBytes: math.MaxInt64}
}

func controlReply(t *testing.T, request *ReceivedRequest, phase ReplyPhase, outcome ReplyOutcome, sequence uint64, mutate func(*BrokerReply, *Header)) []byte {
	t.Helper()
	r := BrokerReply{Binding: request.Request.Binding, Target: request.Request.Target, Operation: request.Request.Operation, Phase: phase, Outcome: outcome}
	h := Header{Kind: Reply, Length: ReplySize, Request: request.Header.Request, Sequence: sequence}
	if mutate != nil {
		mutate(&r, &h)
	}
	p, err := r.MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	header, err := EncodeHeader(h)
	if err != nil {
		t.Fatal(err)
	}
	return append(header[:], p...)
}

func TestControlExchangeRoundTrips(t *testing.T) {
	for _, phase := range []bool{false, true} {
		c, server, alias := exchangePair(t)
		done := make(chan error, 1)
		go func() {
			sequence := uint64(2)
			for round := range 2 {
				request, err := server.Next(context.Background(), receiveGrant())
				if err != nil {
					done <- err
					return
				}
				if request.Header.Request != uint64(round+1) || request.Header.Sequence != uint64(round+3) {
					done <- ErrExchange
					return
				}
				var p []byte
				if phase {
					p = controlReply(t, request, ReplyAccepted, 0, sequence, nil)
					sequence++
				}
				p = append(p, controlReply(t, request, ReplyCompleted, ReplyRejected, sequence, nil)...)
				sequence++
				_, err = aliasPeerWrite(server, p)
				if err != nil {
					done <- err
					return
				}
			}
			done <- nil
		}()
		for range 2 {
			ctx, cancel := context.WithCancel(context.Background())
			reply, err := c.Call(ctx, exchangeGrant(), seedRequest(DestroySandbox))
			cancel() // callback must not survive successful transfer
			if err != nil || reply.Phase != ReplyCompleted || reply.Outcome != ReplyRejected {
				t.Fatal("accepted confused with completed", err)
			}
		}
		err := <-done
		if err != nil {
			t.Fatal(err)
		}
		if c.last != 2 || c.sequence != 5 || alias.Decoder.seq.last != 3+2*boolInt(phase) {
			t.Fatal("continuous request/reply state lost")
		}
		raw := c.owner.raw.(*observedConn)
		raw.mu.Lock()
		deadlines := append([]time.Time(nil), raw.deadlines...)
		raw.mu.Unlock()
		if len(deadlines) < 4 || deadlines[len(deadlines)-4].IsZero() || !deadlines[len(deadlines)-3].IsZero() ||
			deadlines[len(deadlines)-2].IsZero() || !deadlines[len(deadlines)-1].IsZero() {
			t.Fatal("whole-call deadlines not removed")
		}
	}
}

func boolInt(b bool) uint64 {
	if b {
		return 1
	}
	return 0
}
func aliasPeerWrite(server *RequestReceiver, p []byte) (int, error) {
	return server.owner.conn.Write(p)
}

func TestControlExchangeRejectsReplies(t *testing.T) {
	for _, name := range []string{"duplicate-accepted", "wrong-id", "binding", "target", "operation", "wrong-kind", "data", "sequence-replay", "sequence-skip", "oversize", "malformed", "truncated", "accepted-eof", "late-completed"} {
		t.Run(name, func(t *testing.T) {
			c, server, _ := exchangePair(t)
			done := make(chan error, 1)
			go func() {
				request, err := server.Next(context.Background(), receiveGrant())
				if err != nil {
					done <- err
					return
				}
				p := controlReply(t, request, ReplyCompleted, ReplySuccess, 2, func(r *BrokerReply, h *Header) {
					switch name {
					case "wrong-id":
						h.Request++
					case "binding":
						r.Incarnation[0] ^= 1
					case "target":
						r.Target[0] ^= 1
					case "operation":
						r.Operation = CreateSandbox
					case "wrong-kind":
						h.Kind = Request
					case "data":
						h.Kind, h.Channel = Data, 1
					case "sequence-replay":
						h.Sequence = 1
					case "sequence-skip":
						h.Sequence = 3
					}
				})
				switch name {
				case "duplicate-accepted":
					p = append(controlReply(t, request, ReplyAccepted, 0, 2, nil), controlReply(t, request, ReplyAccepted, 0, 3, nil)...)
				case "accepted-eof":
					p = controlReply(t, request, ReplyAccepted, 0, 2, nil)
				case "oversize":
					h, _ := EncodeHeader(Header{Kind: Reply, Length: MaxPayload, Request: 1, Sequence: 2})
					p = h[:]
				case "malformed":
					p[HeaderSize+4] = 1
				case "truncated":
					p = p[:HeaderSize+1]
				case "late-completed":
					p = append(p, controlReply(t, request, ReplyCompleted, ReplySuccess, 3, nil)...)
				}
				_, err = aliasPeerWrite(server, p)
				if name == "late-completed" && err == nil {
					_, err = server.Next(context.Background(), receiveGrant())
				} else if name == "truncated" || name == "accepted-eof" {
					server.Close()
				}
				done <- err
			}()
			out, err := c.Call(context.Background(), exchangeGrant(), seedRequest(DestroySandbox))
			if name == "late-completed" {
				if err != nil || out == nil {
					t.Fatal(err)
				}
				out, err = c.Call(context.Background(), exchangeGrant(), seedRequest(DestroySandbox))
			}
			if err != ErrExchange || out != nil {
				t.Fatal("invalid reply accepted", err)
			}
			writeErr := <-done
			if writeErr != nil {
				t.Fatal(writeErr)
			}
			out, err = c.Call(context.Background(), exchangeGrant(), seedRequest(DestroySandbox))
			if out != nil || err != ErrFailed {
				t.Fatal("failed exchange revived", err)
			}
		})
	}
}

func TestControlExchangeDeadlineAndGrant(t *testing.T) {
	for _, name := range []string{"expiry", "cancelled", "deadline", "unsupported-exec", "wrong-grant", "id-overflow", "sequence-overflow", "default-grant", "over-budget"} {
		t.Run(name, func(t *testing.T) {
			c, _, _ := exchangePair(t)
			grant := exchangeGrant()
			request := seedRequest(DestroySandbox)
			ctx, cancel := context.WithCancel(context.Background())
			defer cancel()
			want := ErrExchange
			switch name {
			case "expiry":
				grant.Expires = time.Now().Add(-time.Second)
				want = context.DeadlineExceeded
			case "cancelled":
				cancel()
				want = context.Canceled
			case "deadline":
				var stop context.CancelFunc
				ctx, stop = context.WithTimeout(ctx, 30*time.Millisecond)
				defer stop()
				want = context.DeadlineExceeded
			case "unsupported-exec":
				request = seedRequest(ExecSandbox)
			case "wrong-grant":
				grant.Policy.Target[0] ^= 1
			case "id-overflow":
				c.last = math.MaxUint64
			case "sequence-overflow":
				c.sequence = 0
			case "default-grant":
				grant = ExchangeGrant{}
			case "over-budget":
				grant.MaxFiles++
			}
			start := time.Now()
			out, err := c.Call(ctx, grant, request)
			if out != nil || err != want || time.Since(start) > time.Second {
				t.Fatal("invalid/late call accepted", err)
			}
			out, err = c.Call(context.Background(), exchangeGrant(), request)
			if out != nil || err != ErrFailed {
				t.Fatal("terminal call reopened", err)
			}
		})
	}
}

type controlWriter struct {
	bytes.Buffer
	mode int
}

func (w *controlWriter) Write(p []byte) (int, error) {
	switch w.mode {
	case 0:
		return 0, nil
	case 1:
		return len(p) + 1, nil
	case 2:
		return 0, ErrExchange
	default:
		return w.Buffer.Write(p[:1])
	}
}
func TestControlExchangeFullWrite(t *testing.T) {
	for mode := range 4 {
		w := &controlWriter{mode: mode}
		p := []byte("header-and-owned-control-payload")
		err := writeControl(w, p)
		if mode == 3 {
			if err != nil || !bytes.Equal(w.Bytes(), p) {
				t.Fatal("partial-write commit", err)
			}
		} else if err != ErrExchange {
			t.Fatal("invalid write progress accepted")
		}
	}
}

func TestControlExchangeDeadlineFaults(t *testing.T) {
	for _, failAt := range []int{1, 2} {
		c, server, _ := exchangePair(t)
		raw := c.owner.raw.(*observedConn)
		raw.mu.Lock()
		start := len(raw.deadlines)
		raw.failDeadline = start + failAt
		raw.mu.Unlock()
		done := make(chan error, 1)
		if failAt == 2 {
			go func() {
				request, err := server.Next(context.Background(), receiveGrant())
				if err == nil {
					_, err = aliasPeerWrite(server, controlReply(t, request, ReplyCompleted, ReplySuccess, 2, nil))
				}
				done <- err
			}()
		}
		out, err := c.Call(context.Background(), exchangeGrant(), seedRequest(DestroySandbox))
		if out != nil || err != ErrExchange {
			t.Fatal("deadline failure published completion", err)
		}
		select {
		case <-raw.closed:
		default:
			t.Fatal("deadline fault leaked transport")
		}
		if failAt == 2 {
			writeErr := <-done
			if writeErr != nil {
				t.Fatal(writeErr)
			}
		}
	}
}

func TestControlExchangeInterruptedIO(t *testing.T) {
	for _, name := range []string{"blocked-write", "accepted-read", "grant-expiry"} {
		t.Run(name, func(t *testing.T) {
			c, server, _ := exchangePair(t)
			raw := c.owner.raw.(*observedConn)
			ctx, cancel := context.WithCancel(context.Background())
			defer cancel()
			grant := exchangeGrant()
			done := make(chan error, 1)
			if name == "blocked-write" {
				raw.mu.Lock()
				raw.writeGate = make(chan struct{})
				raw.mu.Unlock()
				timer := time.AfterFunc(30*time.Millisecond, cancel)
				defer timer.Stop()
			} else {
				if name == "grant-expiry" {
					grant.Expires = time.Now().Add(100 * time.Millisecond)
				}
				go func() {
					request, err := server.Next(context.Background(), receiveGrant())
					if err == nil {
						_, err = aliasPeerWrite(server, controlReply(t, request, ReplyAccepted, 0, 2, nil))
					}
					if name == "accepted-read" {
						cancel()
					}
					done <- err
				}()
			}
			start := time.Now()
			out, err := c.Call(ctx, grant, seedRequest(DestroySandbox))
			want := context.Canceled
			if name == "grant-expiry" {
				want = context.DeadlineExceeded
			}
			if out != nil || err != want || time.Since(start) > time.Second {
				t.Fatal("interrupted exchange", err)
			}
			select {
			case <-raw.closed:
			default:
				t.Fatal("interrupted exchange leaked IO")
			}
			if name != "blocked-write" {
				writeErr := <-done
				if writeErr != nil {
					t.Fatal(writeErr)
				}
			}
		})
	}
}

func TestExchangeFiveSecondCap(t *testing.T) {
	c, _, _ := exchangePair(t)
	start := time.Now()
	out, err := c.Call(context.Background(), exchangeGrant(), seedRequest(DestroySandbox))
	if out != nil || err != context.DeadlineExceeded || time.Since(start) < ExchangeTimeout-100*time.Millisecond || time.Since(start) > ExchangeTimeout+2*time.Second {
		t.Fatal("real whole-call cap", err, time.Since(start))
	}
}

func TestControlExchangeFinalCounters(t *testing.T) {
	for _, field := range []string{"request", "sequence", "reply-sequence"} {
		c, server, _ := exchangePair(t)
		if field == "request" {
			c.last = math.MaxUint64 - 1
		} else if field == "sequence" {
			c.sequence = math.MaxUint64
			// Synthetic boundary fixture only, not a real stream reset.
			server.owner.decoder.seq.last = math.MaxUint64 - 1
		} else {
			c.owner.decoder.seq.last = math.MaxUint64 - 1
		}
		done := make(chan error, 1)
		go func() {
			r, err := server.Next(context.Background(), receiveGrant())
			if err == nil {
				sequence := uint64(2)
				if field == "reply-sequence" {
					sequence = math.MaxUint64
				}
				_, err = aliasPeerWrite(server, controlReply(t, r, ReplyCompleted, ReplySuccess, sequence, nil))
			}
			done <- err
		}()
		out, err := c.Call(context.Background(), exchangeGrant(), seedRequest(DestroySandbox))
		if err != nil || out == nil {
			t.Fatal("final nonwrapped value rejected", field, err)
		}
		writeErr := <-done
		if writeErr != nil {
			t.Fatal(writeErr)
		}
		out, err = c.Call(context.Background(), exchangeGrant(), seedRequest(DestroySandbox))
		if out != nil || err != ErrExchange || c.owner != nil {
			t.Fatal("counter wrapped/reused", field, err)
		}
	}
}
