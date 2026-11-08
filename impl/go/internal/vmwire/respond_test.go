package vmwire

import (
	"context"
	"math"
	"testing"
	"time"
)

func controlServerPair(t *testing.T) (*ControlExchange, *ControlServer, *observedConn) {
	t.Helper()
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	a, b := tlsSockets(t)
	raw := observe(b)
	t.Cleanup(func() { a.Close(); b.Close() })
	grant := exchangeGrant()
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	done := make(chan readyResult, 1)
	go func() {
		s, err := Establish(ctx, raw, true, server.identity(client), grant.Policy.Binding, grant.Policy.Contract)
		done <- readyResult{s, err}
	}()
	c, err := Establish(ctx, a, false, client.identity(server), grant.Policy.Binding, grant.Policy.Contract)
	s := <-done
	if err != nil || s.err != nil {
		t.Fatal("server readiness", err, s.err)
	}
	copy := *s.stream
	owner, err := NewControlServer(s.stream)
	if err != nil || s.stream.Conn != nil || s.stream.Decoder != nil {
		t.Fatal("server transfer", err)
	}
	_, err = NewControlServer(&copy)
	if err == nil {
		t.Fatal("copied server reused")
	}
	_, err = NewControlServer(c)
	if err == nil || c.Conn == nil {
		t.Fatal("client role consumed as server")
	}
	exchange, err := NewControlExchange(c)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { exchange.Close(); owner.Close() })
	return exchange, owner, raw
}

func ownedReply(r *ReceivedRequest, phase ReplyPhase, outcome ReplyOutcome) BrokerReply {
	return BrokerReply{Binding: r.Request.Binding, Target: r.Request.Target, Operation: r.Request.Operation, Phase: phase, Outcome: outcome}
}

func TestControlServerRoundTrips(t *testing.T) {
	for _, accepted := range []bool{false, true} {
		client, server, raw := controlServerPair(t)
		done := make(chan error, 1)
		go func() {
			for range 2 {
				r, err := server.Next(context.Background(), exchangeGrant())
				if err != nil {
					done <- err
					return
				}
				if accepted {
					err = server.Send(context.Background(), ownedReply(r, ReplyAccepted, 0))
					if err != nil {
						done <- err
						return
					}
				}
				ctx, cancel := context.WithCancel(context.Background())
				err = server.Send(ctx, ownedReply(r, ReplyCompleted, ReplyRejected))
				cancel() // no callback can survive a completed write
				if err != nil {
					done <- err
					return
				}
			}
			done <- nil
		}()
		for range 2 {
			reply, err := client.Call(context.Background(), exchangeGrant(), seedRequest(DestroySandbox))
			if err != nil || reply.Phase != ReplyCompleted || reply.Outcome != ReplyRejected {
				t.Fatal("owned server roundtrip", err)
			}
		}
		err := <-done
		if err != nil || server.pending != nil || server.sequence != 4+2*boolInt(accepted) {
			t.Fatal("server commit state", err)
		}
		select {
		case <-raw.closed:
			t.Fatal("success retained cancel ownership")
		default:
		}
	}
}

func pendingControlServer(t *testing.T) (*ControlServer, *ReceivedRequest, *observedConn, <-chan error) {
	t.Helper()
	client, server, raw := controlServerPair(t)
	done := make(chan error, 1)
	go func() {
		_, err := client.Call(context.Background(), exchangeGrant(), seedRequest(DestroySandbox))
		done <- err
	}()
	r, err := server.Next(context.Background(), exchangeGrant())
	if err != nil {
		t.Fatal(err)
	}
	return server, r, raw, done
}

func TestControlServerRejectsMisuse(t *testing.T) {
	for _, name := range []string{"duplicate-accepted", "next-before-completed", "target", "binding", "operation", "extra-completed", "expired", "cancelled", "sequence-wrap", "accepted-at-final-sequence"} {
		t.Run(name, func(t *testing.T) {
			s, r, raw, done := pendingControlServer(t)
			reply := ownedReply(r, ReplyCompleted, ReplySuccess)
			ctx, cancel := context.WithCancel(context.Background())
			defer cancel()
			want := ErrExchange
			switch name {
			case "duplicate-accepted":
				reply = ownedReply(r, ReplyAccepted, 0)
				err := s.Send(ctx, reply)
				if err != nil {
					t.Fatal(err)
				}
			case "target":
				reply.Target[0] ^= 1
			case "binding":
				reply.Incarnation[0] ^= 1
			case "operation":
				reply.Operation = CreateSandbox
			case "expired":
				s.expires = time.Now().Add(-time.Second)
				want = context.DeadlineExceeded
			case "cancelled":
				cancel()
				want = context.Canceled
			case "sequence-wrap":
				s.sequence = 0
			case "accepted-at-final-sequence":
				s.sequence = math.MaxUint64
				reply = ownedReply(r, ReplyAccepted, 0)
			case "extra-completed":
				err := s.Send(ctx, reply)
				if err != nil {
					t.Fatal(err)
				}
			}
			var err error
			if name == "next-before-completed" {
				_, err = s.Next(ctx, exchangeGrant())
			} else {
				err = s.Send(ctx, reply)
			}
			if err != want || s.receiver != nil {
				t.Fatal("invalid server action accepted", err)
			}
			select {
			case <-raw.closed:
			default:
				t.Fatal("failed server leaked IO")
			}
			<-done
			if s.Send(context.Background(), reply) != ErrFailed || s.Close() != nil {
				t.Fatal("terminal server revived")
			}
		})
	}
}

func TestControlServerBlockedWrites(t *testing.T) {
	for _, name := range []string{"cancel", "deadline", "expiry"} {
		t.Run(name, func(t *testing.T) {
			s, r, raw, done := pendingControlServer(t)
			raw.mu.Lock()
			raw.writeGate = make(chan struct{})
			raw.mu.Unlock()
			ctx, cancel := context.WithCancel(context.Background())
			defer cancel()
			want := context.DeadlineExceeded
			if name == "cancel" {
				timer := time.AfterFunc(30*time.Millisecond, cancel)
				defer timer.Stop()
				want = context.Canceled
			}
			if name == "deadline" {
				var stop context.CancelFunc
				ctx, stop = context.WithTimeout(ctx, 30*time.Millisecond)
				defer stop()
			}
			if name == "expiry" {
				s.expires = time.Now().Add(30 * time.Millisecond)
			}
			start := time.Now()
			err := s.Send(ctx, ownedReply(r, ReplyCompleted, ReplySuccess))
			if err != want || time.Since(start) > time.Second || s.receiver != nil || s.sequence != 2 {
				t.Fatal("blocked send committed or leaked", err)
			}
			<-done
		})
	}
}

func TestControlServerFinalSequence(t *testing.T) {
	client, s, _ := controlServerPair(t)
	s.sequence = math.MaxUint64
	client.owner.decoder.seq.last = math.MaxUint64 - 1 // synthetic boundary fixture only
	done := make(chan error, 1)
	go func() {
		_, err := client.Call(context.Background(), exchangeGrant(), seedRequest(DestroySandbox))
		done <- err
	}()
	r, err := s.Next(context.Background(), exchangeGrant())
	if err != nil {
		t.Fatal(err)
	}
	err = s.Send(context.Background(), ownedReply(r, ReplyCompleted, ReplySuccess))
	if err != nil || s.sequence != 0 || s.pending != nil {
		t.Fatal("final completed write", err)
	}
	clientErr := <-done
	if clientErr != nil {
		t.Fatal("final reply was not received", clientErr)
	}
	_, err = s.Next(context.Background(), exchangeGrant())
	if err != ErrExchange || s.receiver != nil {
		t.Fatal("server counter wrapped", err)
	}
}

func TestControlServerUnsupportedExecAndBudgets(t *testing.T) {
	client, server, _ := controlServerPair(t)
	_, err := client.owner.conn.Write(requestBytes(t, 1, 3, nil))
	if err != nil {
		t.Fatal(err)
	}
	out, err := server.Next(context.Background(), exchangeGrant())
	if out != nil || err != ErrExchange || server.receiver != nil {
		t.Fatal("exec admitted without channels", err)
	}

	client, server, _ = controlServerPair(t)
	request := seedRequest(DiffSandbox)
	grant := exchangeGrant()
	grant.Policy.Baseline = request.Baseline
	clientGrant := grant
	done := make(chan error, 1)
	go func() { _, err := client.Call(context.Background(), clientGrant, request); done <- err }()
	grant.MaxFiles = 2
	r, err := server.Next(context.Background(), grant)
	if err != nil {
		t.Fatal(err)
	}
	reply := ownedReply(r, ReplyCompleted, ReplySuccess)
	for i := range reply.Manifest {
		reply.Manifest[i] = 0x44
	}
	reply.Files, reply.Bytes = 3, 4096
	err = server.Send(context.Background(), reply)
	if err != ErrExchange || server.receiver != nil {
		t.Fatal("server exceeded its own result budget", err)
	}
	<-done
}

func TestControlServerDeadlineFaultsAndInputOwnership(t *testing.T) {
	for _, failAt := range []int{0, 1} {
		s, r, raw, done := pendingControlServer(t)
		reply := ownedReply(r, ReplyCompleted, ReplySuccess)
		// Returned request metadata must not remain the reply association source.
		r.Request.Target[0] ^= 1
		r.Request.Operation = ExecSandbox
		r.Header.Request++
		raw.mu.Lock()
		start := raw.writes
		if failAt != 0 {
			raw.failWrite = start + failAt
		}
		raw.mu.Unlock()
		err := s.Send(context.Background(), reply)
		if failAt == 0 {
			if err != nil || s.pending != nil {
				t.Fatal("reply association borrowed returned object", err)
			}
			raw.mu.Lock()
			deadlines := len(raw.writeDeadlines)
			raw.mu.Unlock()
			/* A reply send must never arm a write deadline on the TLS conn —
			 * a deadline firing mid-record emits a partial ciphertext and
			 * poisons the conn. The caller's ctx AfterFunc (o.raw.Close)
			 * bounds the write. */
			if deadlines != 0 {
				t.Fatal("reply send armed a write deadline on the TLS conn")
			}
		} else {
			if err != ErrExchange || s.receiver != nil {
				t.Fatal("write fault published successful send", err)
			}
		}
		<-done
	}
}

func TestServerSendFiveSecondCap(t *testing.T) {
	s, r, raw, done := pendingControlServer(t)
	raw.mu.Lock()
	raw.writeGate = make(chan struct{})
	raw.mu.Unlock()
	start := time.Now()
	err := s.Send(context.Background(), ownedReply(r, ReplyCompleted, ReplySuccess))
	if err != context.DeadlineExceeded || time.Since(start) < ExchangeTimeout-100*time.Millisecond || time.Since(start) > ExchangeTimeout+2*time.Second || s.sequence != 2 {
		t.Fatal("real send cap/failed full-write commit", err, time.Since(start))
	}
	<-done
}

func TestControlServerPreflightAndFinalIncoming(t *testing.T) {
	_, server, _ := controlServerPair(t)
	err := server.Send(context.Background(), BrokerReply{})
	if err != ErrExchange || server.receiver != nil {
		t.Fatal("send without request admitted", err)
	}
	_, err = NewControlServer(&ReadyStream{})
	if err == nil {
		t.Fatal("manufactured server readiness admitted")
	}
	_, server, _ = controlServerPair(t)
	grant := exchangeGrant()
	grant.MaxFiles++
	out, err := server.Next(context.Background(), grant)
	if out != nil || err != ErrExchange || server.receiver != nil {
		t.Fatal("invalid result budget read a request", err)
	}

	for _, counter := range []string{"request", "sequence"} {
		client, server, _ := controlServerPair(t)
		if counter == "request" {
			client.last = math.MaxUint64 - 1
		} else {
			client.sequence = math.MaxUint64
			server.receiver.owner.decoder.seq.last = math.MaxUint64 - 1
		}
		done := make(chan error, 1)
		go func() {
			_, err := client.Call(context.Background(), exchangeGrant(), seedRequest(DestroySandbox))
			done <- err
		}()
		r, err := server.Next(context.Background(), exchangeGrant())
		if err != nil {
			t.Fatal("final incoming request rejected", err)
		}
		err = server.Send(context.Background(), ownedReply(r, ReplyCompleted, ReplySuccess))
		clientErr := <-done
		if err != nil || clientErr != nil {
			t.Fatal("final request did not complete", err, clientErr)
		}
		out, err := server.Next(context.Background(), exchangeGrant())
		if out != nil || err != ErrExchange || server.receiver != nil {
			t.Fatal("exhausted incoming stream reused", counter, err)
		}
	}
}
