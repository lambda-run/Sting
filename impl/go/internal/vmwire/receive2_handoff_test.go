package vmwire

import (
	"context"
	"errors"
	"net"
	"os"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

// Block only successful deadline removal after parsing/hash/policy, then return
// success even if cancellation closed the raw fd. This isolates the owner's
// final handoff fence instead of accidentally testing a deadline syscall error.
type receive2HandoffConn struct {
	net.Conn
	armed    atomic.Bool
	entered  chan struct{}
	release  chan struct{}
	once     sync.Once
	unfreeze sync.Once
}

// The post-read publication gate now lives at the emulated-deadline clear on
// the session stream reader rather than a conn SetReadDeadline.
func (c *receive2HandoffConn) gateHook() func() {
	return func() {
		if c.armed.Load() {
			c.once.Do(func() { close(c.entered) })
			<-c.release
		}
	}
}
func (c *receive2HandoffConn) resume() { c.unfreeze.Do(func() { close(c.release) }) }

func TestRequestReceiver2FinalHandoffFence(t *testing.T) {
	for _, mode := range []string{"permitted-expiry", "refused-expiry", "cancel"} {
		t.Run(mode, func(t *testing.T) {
			var gate *receive2HandoffConn
			f := startGoReady2TLS(t, context.Background(), true, func(c net.Conn) net.Conn {
				gate = &receive2HandoffConn{Conn: c, entered: make(chan struct{}), release: make(chan struct{})}
				return gate
			})
			client, _ := helloPair2(t)
			peerCtx, peerCancel := context.WithTimeout(context.Background(), 2*time.Second)
			_, err := negotiateHello2(peerCtx, f.peer, f.peer.NetConn(), client)
			peerCancel()
			if err != nil {
				t.Fatal(err)
			}
			ready := f.wait()
			if ready.err != nil {
				t.Fatal(ready.err)
			}
			binding, _, _, _, _ := hello2Seed()
			session, err := NewChannelSession2(ready.stream, binding, true)
			if err != nil {
				t.Fatal(err)
			}
			r, err := NewRequestReceiver2(session)
			if err != nil {
				t.Fatal(err)
			}
			r.session.owner.reader.hook.Store(gate.gateHook())
			ledger := r.session.admission
			grant := receive2Grant()
			ctx, cancel := context.WithCancel(context.Background())
			if mode != "cancel" {
				grant.Expires = time.Now().Add(250 * time.Millisecond)
			}
			if mode == "refused-expiry" {
				grant.Policy.Allowed = 0
			}
			packet, _ := requestPacket2(t, 1, 3)
			_, err = f.peer.Write(packet)
			if err != nil {
				cancel()
				r.Close()
				t.Fatal(err)
			}
			gate.armed.Store(true)
			type result struct {
				receipt *ReceivedRequest2
				err     error
			}
			done := make(chan result, 1)
			waited := false
			t.Cleanup(func() {
				cancel()
				gate.resume()
				if !waited {
					<-done
				}
				r.Close()
			})
			go func() { out, err := r.Next(ctx, grant); done <- result{out, err} }()
			select {
			case <-gate.entered:
			case <-time.After(time.Second):
				t.Fatal("receive never reached post-policy handoff gate")
			}
			if mode == "cancel" {
				cancel()
			}
			// Wait for the actual cancellation callback, not a guessed sleep or
			// injected clock, while deadline removal is still held back.
			select {
			case <-f.raw.closed:
			case <-time.After(time.Second):
				t.Fatal("expiry/cancel did not close raw connection")
			}
			gate.resume()
			got := <-done
			waited = true
			want := context.DeadlineExceeded
			if mode == "cancel" {
				want = context.Canceled
			}
			if got.receipt != nil || !errors.Is(got.err, want) || r.session != nil {
				t.Fatal("late handoff published receipt/owner", got.err)
			}
			u, err := ledger.Usage()
			if err != nil || !u.Failed {
				t.Fatal("late handoff retained live accounting", u, err)
			}
		})
	}
}

func TestTLSInteropReceive2CallbackChain(t *testing.T) {
	helper := os.Getenv("STING_VMTLS_TEST_RECEIVE2_FAULT_PEER")
	if helper == "" {
		t.Skip("C receive2 fault peer not configured")
	}
	t.Setenv("STING_VMTLS_TEST_PEER", helper)
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	rd, wr, err := os.Pipe()
	if err != nil {
		t.Fatal(err)
	}
	defer rd.Close()
	defer wr.Close()
	p := startCTLSWithExtra(t, true, server.identity(client), "loop-v2-ready2-rx2-chain", []*os.File{wr})
	wr.Close()
	binding, required, _, _, _ := hello2Seed()
	ctx, cancel := context.WithTimeout(context.Background(), 4*time.Second)
	defer cancel()
	stream, err := Establish2(ctx, p.raw, false, client.identity(server), binding, required)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { stream.Conn.NetConn().Close() })
	err = rd.SetReadDeadline(time.Now().Add(time.Second))
	if err != nil {
		t.Fatal(err)
	}
	var marker [1]byte
	n, err := rd.Read(marker[:])
	if err != nil || n != 1 || marker[0] != 'w' {
		t.Fatal("C did not reach actual blocked TLS read", n, err)
	}
	first, _ := requestPacket2(t, 7, 3)
	second, _ := requestPacket2(t, 9, 4)
	_, err = stream.Conn.Write(append(first, second...))
	if err != nil {
		t.Fatal(err)
	}
	p.wait(t, 0)
	if p.out.String() != "authenticated\nreceiving\nchained\n" {
		t.Fatal("C callback/recycled-fd lifecycle", p.out.String())
	}
}

func TestRequestReceiver2RealTruncatedTLS(t *testing.T) {
	for _, mode := range []string{"empty", "header", "body"} {
		t.Run(mode, func(t *testing.T) {
			f, r, _ := receiverFixture2(t)
			ledger := r.session.admission
			packet, _ := requestPacket2(t, 1, 3)
			n := 0
			if mode == "header" {
				n = HeaderSize - 1
			}
			if mode == "body" {
				n = len(packet) - 1
			}
			if n > 0 {
				_, err := f.peer.Write(packet[:n])
				if err != nil {
					t.Fatal(err)
				}
			}
			f.peer.NetConn().Close()
			out, err := r.Next(context.Background(), receive2Grant())
			if out != nil || err == nil || r.session != nil {
				t.Fatal("truncated TLS published request/owner", mode, err)
			}
			u, err := ledger.Usage()
			if err != nil || !u.Failed {
				t.Fatal("truncated TLS retained accounting", u, err)
			}
		})
	}
}
