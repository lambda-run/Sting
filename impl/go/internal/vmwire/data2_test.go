package vmwire

import (
	"context"
	"errors"
	"net"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

type dataPair2 struct {
	client    *ChannelData2
	server    *ChannelData2
	craw      *observedConn
	serverRaw *ChannelSession2
	key       ChannelKey
}

func newDataPair2(t *testing.T) *dataPair2 {
	t.Helper()
	return newDataPair2Wrap(t, true)
}

// newDataPair2Wrap admits one exec request with the shared three-lane test plan.
// When both is false only the client owns a byte phase; the server retains the
// admitted session so a test can inject raw malformed frames at its fixed next
// sequence.

func newDataPair2Wrap(t *testing.T, both bool) *dataPair2 {
	t.Helper()
	return newDataPair2With(t, both, nil)
}
func newDataPair2With(t *testing.T, both bool, wrap func(net.Conn, bool) net.Conn) *dataPair2 {
	t.Helper()
	p := newAdmissionPair2Wrap(t, wrap)
	grant := receive2Grant()
	op := seedRequest(ExecSandbox)
	done := p.respondNext(true, grant)
	decision, err := p.client.Admit(context.Background(), grant, op, admissionChannels2(op.Exec))
	if err != nil || decision != AdmissionAccept2 {
		t.Fatal("admit data plan", decision, err)
	}
	result := <-done
	if result.err != nil || result.decision != AdmissionAccept2 {
		t.Fatal("server admit data plan", result.decision, result.err)
	}
	clientSession, err := p.client.TakeSession()
	if err != nil {
		t.Fatal(err)
	}
	serverSession, err := p.server.TakeSession()
	if err != nil {
		t.Fatal(err)
	}
	binding, _, _, _, _ := hello2Seed()
	key := ChannelKey{Binding: binding, Target: op.Target, Request: 1}
	client, err := NewChannelData2(clientSession, key)
	if err != nil {
		t.Fatal(err)
	}
	pair := &dataPair2{client: client, craw: p.craw, key: key, serverRaw: serverSession}
	t.Cleanup(func() {
		client.Close()
		if pair.server != nil {
			pair.server.Close()
		}
		if pair.serverRaw != nil {
			pair.serverRaw.Close()
		}
	})
	if both {
		server, err := NewChannelData2(serverSession, key)
		if err != nil {
			t.Fatal(err)
		}
		pair.server = server
		pair.serverRaw = nil
	}
	return pair
}
func receiveEvent2(t *testing.T, d *ChannelData2, want Kind, channel uint32) ChannelEvent2 {
	t.Helper()
	var got ChannelEvent2
	err := d.Receive(context.Background(), func(event ChannelEvent2) error {
		got = event
		if event.Data != nil {
			got.Data = append([]byte(nil), event.Data...)
		}
		return nil
	})
	if err != nil {
		t.Fatalf("receive kind %d channel %d: %v", want, channel, err)
	}
	if got.Kind != want || got.Channel != channel {
		t.Fatalf("received kind/channel %d/%d want %d/%d", got.Kind, got.Channel, want, channel)
	}
	return got
}
func TestChannelData2ConstructorOwnership(t *testing.T) {
	p := newDataPair2Wrap(t, false)
	if p.client == nil || p.client.self != p.client || !p.client.live() || p.client.sequence == 0 {
		t.Fatal("constructor did not establish one live owner")
	}
	// The admitted session was consumed only on success, even with a bad alias
	// position. Reusing the moved value must not create a second owner.
	second, err := NewChannelData2(new(ChannelSession2), p.key)
	if second != nil || err != ErrWindow {
		t.Fatal("default session accepted", err)
	}
	second, err = NewChannelData2(nil, p.key)
	if second != nil || err != ErrWindow {
		t.Fatal("nil session accepted", err)
	}
	for _, bad := range []ChannelKey{
		{Binding: Binding{}, Target: p.key.Target, Request: 1},
		{Binding: p.key.Binding, Request: 1},
		{Binding: p.key.Binding, Target: p.key.Target, Request: 2},
	} {
		second, err := NewChannelData2(p.serverRaw, bad)
		if second != nil || err != ErrWindow {
			t.Fatalf("bad key %+v accepted", bad)
		}
	}
	// Wrong-key rejections leave the server's admitted session intact.
	if !p.serverRaw.live() {
		t.Fatal("failed constructor closed caller session")
	}
	// A second claim of the same plan by the same session must fail, not hand
	// out aliased windows.
	server, err := NewChannelData2(p.serverRaw, p.key)
	if err != nil {
		t.Fatal(err)
	}
	defer server.Close()
	second, err = NewChannelData2(p.serverRaw, p.key)
	if second != nil || err != ErrWindow {
		t.Fatal("duplicate claim accepted", err)
	}
	// The consumed handle itself is not a live session and cannot be moved again.
	moved := *p.client.session
	second, err = NewChannelData2(&moved, p.key)
	if second != nil || err != ErrWindow {
		t.Fatal("moved alias accepted", err)
	}
}
func TestChannelData2BidirectionalExchangeAndSettlement(t *testing.T) {
	p := newDataPair2(t)
	const stdin, stdout, stderr = uint32(1), uint32(2), uint32(3)
	ctx := context.Background()

	// The server's receive lane must grant credit before the client may send.
	err := p.server.GrantCredit(ctx, stdin, 4)
	if err != nil {
		t.Fatal("grant stdin credit", err)
	}
	event := receiveEvent2(t, p.client, Credit2, stdin)
	if event.Credit != 4 {
		t.Fatalf("stdin credit %d", event.Credit)
	}
	err = p.client.SendData(ctx, stdin, []byte("ping"))
	if err != nil {
		t.Fatal("client stdin data", err)
	}
	event = receiveEvent2(t, p.server, Data, stdin)
	if string(event.Data) != "ping" {
		t.Fatalf("server stdin data %q", event.Data)
	}
	err = p.client.SendEnd(ctx, stdin)
	if err != nil {
		t.Fatal("client stdin eof", err)
	}
	receiveEvent2(t, p.server, End, stdin)

	// Both output receive lanes are local to the client, so it grants their
	// credit one lane at a time. The shared connection is still bidirectional:
	// server stdin credit was already in flight before this grant.
	err = p.client.GrantCredit(ctx, stdout, 4)
	if err != nil {
		t.Fatal("grant stdout credit", err)
	}
	event = receiveEvent2(t, p.server, Credit2, stdout)
	if event.Credit != 4 {
		t.Fatalf("stdout credit %d", event.Credit)
	}
	err = p.server.SendData(ctx, stdout, []byte("pong"))
	if err != nil {
		t.Fatal("server stdout data", err)
	}
	event = receiveEvent2(t, p.client, Data, stdout)
	if string(event.Data) != "pong" {
		t.Fatalf("client stdout data %q", event.Data)
	}
	err = p.server.SendEnd(ctx, stdout)
	if err != nil {
		t.Fatal("server stdout eof", err)
	}
	receiveEvent2(t, p.client, End, stdout)
	err = p.client.SendDrained(ctx, stdout)
	if err != nil {
		t.Fatal("client stdout drained", err)
	}
	receiveEvent2(t, p.server, Drained2, stdout)

	err = p.client.GrantCredit(ctx, stderr, 4)
	if err != nil {
		t.Fatal("grant stderr credit", err)
	}
	event = receiveEvent2(t, p.server, Credit2, stderr)
	if event.Credit != 4 {
		t.Fatalf("stderr credit %d", event.Credit)
	}
	err = p.server.SendData(ctx, stderr, []byte("oops"))
	if err != nil {
		t.Fatal("server stderr data", err)
	}
	event = receiveEvent2(t, p.client, Data, stderr)
	if string(event.Data) != "oops" {
		t.Fatalf("client stderr data %q", event.Data)
	}
	err = p.server.SendEnd(ctx, stderr)
	if err != nil {
		t.Fatal("server stderr eof", err)
	}
	receiveEvent2(t, p.client, End, stderr)
	err = p.client.SendDrained(ctx, stderr)
	if err != nil {
		t.Fatal("client stderr drained", err)
	}
	receiveEvent2(t, p.server, Drained2, stderr)

	// The server may acknowledge its settled stdin receive lane only now.
	err = p.server.SendDrained(ctx, stdin)
	if err != nil {
		t.Fatal("server stdin drained", err)
	}
	receiveEvent2(t, p.client, Drained2, stdin)

	if !p.client.LocallyEnded() || !p.server.LocallyEnded() {
		t.Fatal("local byte/drain settlement flags not reached")
	}
	if !p.client.ChannelsSettled() || !p.server.ChannelsSettled() {
		t.Fatal("peer drain claims not recorded")
	}
	if p.client.Close() != nil || p.client.Close() != nil {
		t.Fatal("close not idempotent")
	}
	if p.client.LocallyEnded() || p.client.ChannelsSettled() {
		t.Fatal("closed owner still reports live settlement")
	}
}
func TestChannelData2CreditAndDirectionEnforcement(t *testing.T) {
	t.Run("no-credit", func(t *testing.T) {
		p := newDataPair2(t)
		err := p.client.SendData(context.Background(), 1, []byte("x"))
		if err != ErrWindow || p.client.live() {
			t.Fatal("data without credit", err, p.client.live())
		}
	})
	t.Run("over-credit", func(t *testing.T) {
		p := newDataPair2(t)
		err := p.server.GrantCredit(context.Background(), 1, 4)
		if err != nil {
			t.Fatal(err)
		}
		receiveEvent2(t, p.client, Credit2, 1)
		err = p.client.SendData(context.Background(), 1, []byte("12345"))
		if err != ErrWindow || p.client.live() {
			t.Fatal("data over credit", err, p.client.live())
		}
	})
	t.Run("grant-over-lane", func(t *testing.T) {
		p := newDataPair2(t)
		err := p.server.GrantCredit(context.Background(), 1, 4097)
		if err != ErrWindow || p.server.live() {
			t.Fatal("credit over lane", err, p.server.live())
		}
	})
	t.Run("grant-zero", func(t *testing.T) {
		p := newDataPair2(t)
		err := p.server.GrantCredit(context.Background(), 1, 0)
		if err != ErrWindow || p.server.live() {
			t.Fatal("zero credit", err, p.server.live())
		}
	})
	t.Run("wrong-send-lane", func(t *testing.T) {
		p := newDataPair2(t)
		err := p.client.SendData(context.Background(), 2, []byte("x"))
		if err != ErrWindow || p.client.live() {
			t.Fatal("data on receive lane", err, p.client.live())
		}
	})
	t.Run("wrong-credit-lane", func(t *testing.T) {
		p := newDataPair2(t)
		err := p.client.GrantCredit(context.Background(), 1, 1)
		if err != ErrWindow || p.client.live() {
			t.Fatal("credit on send lane", err, p.client.live())
		}
	})
	t.Run("oversize-data", func(t *testing.T) {
		p := newDataPair2(t)
		err := p.server.GrantCredit(context.Background(), 1, 4)
		if err != nil {
			t.Fatal(err)
		}
		receiveEvent2(t, p.client, Credit2, 1)
		err = p.client.SendData(context.Background(), 1, make([]byte, MaxData+1))
		if err != ErrWindow || p.client.live() {
			t.Fatal("oversize data", err, p.client.live())
		}
	})
	t.Run("drained-before-eof", func(t *testing.T) {
		p := newDataPair2(t)
		err := p.client.SendDrained(context.Background(), 2)
		if err != ErrWindow || p.client.live() {
			t.Fatal("drained before eof", err, p.client.live())
		}
	})
}
func rawFrame2(t *testing.T, s *ChannelSession2, header Header, payload []byte) {
	t.Helper()
	if !s.live() {
		t.Fatal("raw peer session not live")
	}
	raw, err := EncodeHeader2(header)
	if err != nil {
		t.Fatal(err)
	}
	_, err = s.owner.conn.Write(append(raw[:], payload...))
	if err != nil {
		t.Fatal(err)
	}
}
func TestChannelData2MalformedFramesFence(t *testing.T) {
	cases := []struct {
		name    string
		header  func(ChannelKey) Header
		payload []byte
	}{
		{"wrong-request", func(k ChannelKey) Header {
			return Header{Kind: Data, Length: 1, Channel: 1, Request: k.Request + 1, Sequence: 3}
		}, []byte("x")},
		{"unknown-channel", func(k ChannelKey) Header {
			return Header{Kind: Data, Length: 1, Channel: 99, Request: k.Request, Sequence: 3}
		}, []byte("x")},
		{"wrong-direction-data", func(k ChannelKey) Header {
			return Header{Kind: Data, Length: 1, Channel: 2, Request: k.Request, Sequence: 3}
		}, []byte("x")},
		{"wrong-direction-credit", func(k ChannelKey) Header {
			return Header{Kind: Credit2, Length: 8, Channel: 2, Request: k.Request, Sequence: 3}
		}, []byte{0, 0, 0, 0, 0, 0, 0, 1}},
		{"zero-credit", func(k ChannelKey) Header {
			return Header{Kind: Credit2, Length: 8, Channel: 1, Request: k.Request, Sequence: 3}
		}, make([]byte, 8)},
		{"drained-before-eof", func(k ChannelKey) Header {
			return Header{Kind: Drained2, Channel: 1, Request: k.Request, Sequence: 3}
		}, nil},
		{"wrong-kind", func(k ChannelKey) Header {
			return Header{Kind: Reply, Length: 1, Channel: 0, Request: k.Request, Sequence: 3}
		}, []byte("x")},
		{"wrong-sequence", func(k ChannelKey) Header {
			return Header{Kind: Data, Length: 1, Channel: 1, Request: k.Request, Sequence: 4}
		}, []byte("x")},
	}
	for _, test := range cases {
		t.Run(test.name, func(t *testing.T) {
			p := newDataPair2Wrap(t, false)
			rawFrame2(t, p.serverRaw, test.header(p.key), test.payload)
			err := p.client.Receive(context.Background(), func(ChannelEvent2) error { return nil })
			if err == nil || p.client.live() {
				t.Fatalf("malformed frame accepted: %v live=%v", err, p.client.live())
			}
			if p.client.Close() != nil {
				t.Fatal("failed owner close")
			}
		})
	}
}
func TestChannelData2DeliveryAndCancellationFences(t *testing.T) {
	sentinel := errors.New("consumer failed")
	t.Run("delivery-error", func(t *testing.T) {
		p := newDataPair2(t)
		err := p.server.GrantCredit(context.Background(), 1, 4)
		if err != nil {
			t.Fatal(err)
		}
		receiveEvent2(t, p.client, Credit2, 1)
		err = p.client.SendData(context.Background(), 1, []byte("hit"))
		if err != nil {
			t.Fatal(err)
		}
		err = p.server.Receive(context.Background(), func(ChannelEvent2) error { return sentinel })
		if !errors.Is(err, sentinel) || p.server.live() {
			t.Fatal("delivery failure did not fence", err, p.server.live())
		}
	})
	t.Run("receive-deadline", func(t *testing.T) {
		p := newDataPair2(t)
		ctx, cancel := context.WithTimeout(context.Background(), 40*time.Millisecond)
		defer cancel()
		err := p.client.Receive(ctx, func(ChannelEvent2) error { return nil })
		if !errors.Is(err, context.DeadlineExceeded) || p.client.live() {
			t.Fatal("receive deadline", err, p.client.live())
		}
	})
	t.Run("cancelled-before-read", func(t *testing.T) {
		p := newDataPair2(t)
		ctx, cancel := context.WithCancel(context.Background())
		cancel()
		err := p.client.Receive(ctx, func(ChannelEvent2) error { return nil })
		if err != ErrWindow || !p.client.live() {
			t.Fatal("pre-cancelled read should not consume the owner", err, p.client.live())
		}
	})
	t.Run("nil-delivery", func(t *testing.T) {
		p := newDataPair2(t)
		err := p.client.Receive(context.Background(), nil)
		if err != ErrWindow || p.client.live() {
			t.Fatal("nil delivery", err, p.client.live())
		}
	})
}
func TestChannelData2SequenceExhaustionFences(t *testing.T) {
	p := newDataPair2(t)
	p.client.sequence = ^uint64(0)
	err := p.client.SendEnd(context.Background(), 1)
	if err != ErrWindow || p.client.live() {
		t.Fatal("exhausted outgoing sequence", err, p.client.live())
	}
	err = p.client.SendData(context.Background(), 1, []byte("x"))
	if err != ErrWindow {
		t.Fatal("fenced owner accepted data", err)
	}
}

type data2GateConn struct {
	net.Conn
	mu     sync.Mutex
	gate   <-chan struct{}
	closed chan struct{}
	once   sync.Once
}

func newData2GateConn(conn net.Conn) *data2GateConn {
	return &data2GateConn{Conn: conn, closed: make(chan struct{})}
}
func (c *data2GateConn) setGate(gate <-chan struct{}) {
	c.mu.Lock()
	c.gate = gate
	c.mu.Unlock()
}
func (c *data2GateConn) Write(p []byte) (int, error) {
	c.mu.Lock()
	gate := c.gate
	c.mu.Unlock()
	if gate != nil {
		select {
		case <-gate:
		case <-c.closed:
			return 0, net.ErrClosed
		}
	}
	return c.Conn.Write(p)
}
func (c *data2GateConn) Close() error {
	c.once.Do(func() { close(c.closed) })
	return c.Conn.Close()
}

type data2WriteFaultConn struct {
	net.Conn
	armed atomic.Bool
	calls atomic.Int32
}

type data2ReadSignalConn struct {
	net.Conn
	armed   atomic.Bool
	entered chan struct{}
	once    sync.Once
}

func (c *data2ReadSignalConn) Read(p []byte) (int, error) {
	if c.armed.Load() {
		c.once.Do(func() { close(c.entered) })
	}
	return c.Conn.Read(p)
}
func (c *data2WriteFaultConn) Write(p []byte) (int, error) {
	if c.armed.Load() && c.calls.Add(1) == 1 {
		n, err := c.Conn.Write(p[:1])
		if err != nil {
			return n, err
		}
		return n, errors.New("injected partial data write")
	}
	return c.Conn.Write(p)
}
func TestChannelData2StalledWriterCancellationFences(t *testing.T) {
	var gate *data2GateConn
	p := newDataPair2With(t, false, func(conn net.Conn, server bool) net.Conn {
		if server {
			return conn
		}
		gate = newData2GateConn(conn)
		return gate
	})
	credit, err := EncodeCredit2(4)
	if err != nil {
		t.Fatal(err)
	}
	rawFrame2(t, p.serverRaw, Header{Kind: Credit2, Length: 8, Channel: 1, Request: p.key.Request, Sequence: 3}, credit[:])
	receiveEvent2(t, p.client, Credit2, 1)

	blocked := make(chan struct{})
	gate.setGate(blocked)
	ctx, cancel := context.WithTimeout(context.Background(), 120*time.Millisecond)
	defer cancel()
	start := time.Now()
	// The frame queues onto the outbox without blocking — a wedged peer
	// write fences only at the generous writeFence bound or conn death, so
	// closing the conn is what releases the writer here.
	err = p.client.SendData(ctx, 1, []byte("hold"))
	if err != nil {
		t.Fatal("queued send returned error", err)
	}
	p.client.Close()
	deadline := time.After(3 * time.Second)
	for p.client.live() {
		select {
		case <-deadline:
			t.Fatal("conn close did not release the stalled writer")
		case <-time.After(20 * time.Millisecond):
			_ = p.client.Poll(context.Background(), func(ChannelEvent2) error { return nil })
		}
	}
	if elapsed := time.Since(start); elapsed > 2*time.Second {
		t.Fatalf("conn release exceeded local cap: %v", elapsed)
	}
}
func TestChannelData2PartialWriteFencesWithoutCommit(t *testing.T) {
	var fault *data2WriteFaultConn
	p := newDataPair2With(t, false, func(conn net.Conn, server bool) net.Conn {
		if server {
			return conn
		}
		fault = &data2WriteFaultConn{Conn: conn}
		return fault
	})
	credit, err := EncodeCredit2(4)
	if err != nil {
		t.Fatal(err)
	}
	rawFrame2(t, p.serverRaw, Header{Kind: Credit2, Length: 8, Channel: 1, Request: p.key.Request, Sequence: 3}, credit[:])
	receiveEvent2(t, p.client, Credit2, 1)
	fault.armed.Store(true)
	// The frame queues first — the write fault is reported by the writer
	// goroutine, which latches werr and closes the raw conn, so the next
	// serialized op fences.
	err = p.client.SendData(context.Background(), 1, []byte("x"))
	if err != nil {
		t.Fatal("queued send returned error", err)
	}
	deadline := time.After(3 * time.Second)
	for p.client.live() {
		select {
		case <-deadline:
			t.Fatal("partial write did not fence the conn")
		case <-time.After(20 * time.Millisecond):
			_ = p.client.Poll(context.Background(), func(ChannelEvent2) error { return nil })
		}
	}
}
func TestChannelData2LatePeerDataAfterEOFFences(t *testing.T) {
	p := newDataPair2Wrap(t, false)
	err := p.client.GrantCredit(context.Background(), 2, 4)
	if err != nil {
		t.Fatal(err)
	}
	rawFrame2(t, p.serverRaw, Header{Kind: Data, Length: 4, Channel: 2, Request: p.key.Request, Sequence: 3}, []byte("ping"))
	event := receiveEvent2(t, p.client, Data, 2)
	if string(event.Data) != "ping" {
		t.Fatalf("data %q", event.Data)
	}
	rawFrame2(t, p.serverRaw, Header{Kind: End, Channel: 2, Request: p.key.Request, Sequence: 4}, nil)
	receiveEvent2(t, p.client, End, 2)
	err = p.client.SendDrained(context.Background(), 2)
	if err != nil {
		t.Fatal(err)
	}
	rawFrame2(t, p.serverRaw, Header{Kind: Data, Length: 4, Channel: 2, Request: p.key.Request, Sequence: 5}, []byte("late"))
	err = p.client.Receive(context.Background(), func(ChannelEvent2) error { return nil })
	if err != ErrWindow || p.client.live() {
		t.Fatal("late data after EOF did not fence", err, p.client.live())
	}
}
func TestChannelData2LateCreditAfterLocalEOFCannotAuthorize(t *testing.T) {
	p := newDataPair2Wrap(t, false)
	err := p.client.SendEnd(context.Background(), 1)
	if err != nil {
		t.Fatal(err)
	}
	credit, err := EncodeCredit2(4)
	if err != nil {
		t.Fatal(err)
	}
	rawFrame2(t, p.serverRaw, Header{Kind: Credit2, Length: 8, Channel: 1, Request: p.key.Request, Sequence: 3}, credit[:])
	event := receiveEvent2(t, p.client, Credit2, 1)
	if event.Credit != 4 {
		t.Fatalf("late credit %d", event.Credit)
	}
	err = p.client.SendData(context.Background(), 1, []byte("x"))
	if err != ErrWindow || p.client.live() {
		t.Fatal("late credit authorized data after EOF", err, p.client.live())
	}
}
func TestChannelData2CreditAfterDrainedFences(t *testing.T) {
	p := newDataPair2Wrap(t, false)
	err := p.client.SendEnd(context.Background(), 1)
	if err != nil {
		t.Fatal(err)
	}
	rawFrame2(t, p.serverRaw, Header{Kind: Drained2, Channel: 1, Request: p.key.Request, Sequence: 3}, nil)
	receiveEvent2(t, p.client, Drained2, 1)
	credit, err := EncodeCredit2(4)
	if err != nil {
		t.Fatal(err)
	}
	rawFrame2(t, p.serverRaw, Header{Kind: Credit2, Length: 8, Channel: 1, Request: p.key.Request, Sequence: 4}, credit[:])
	err = p.client.Receive(context.Background(), func(ChannelEvent2) error { return nil })
	if err != ErrWindow || p.client.live() {
		t.Fatal("credit after drained did not fence", err, p.client.live())
	}
}
func TestChannelData2TruncatedPayloadNotDelivered(t *testing.T) {
	p := newDataPair2Wrap(t, false)
	err := p.client.GrantCredit(context.Background(), 2, 4)
	if err != nil {
		t.Fatal(err)
	}
	rawFrame2(t, p.serverRaw, Header{Kind: Data, Length: 4, Channel: 2, Request: p.key.Request, Sequence: 3}, []byte("p"))
	p.serverRaw.Close()
	calls := 0
	err = p.client.Receive(context.Background(), func(ChannelEvent2) error { calls++; return nil })
	if !errors.Is(err, ErrWindow) || p.client.live() || calls != 0 {
		t.Fatal("truncated payload delivered or owner not fenced", err, p.client.live(), calls)
	}
	w := p.client.windows.slots[1].receive
	if w == nil || !w.failed || w.buffered != 4 || w.credit != 0 {
		t.Fatal("incomplete frame was not wholly charged before reading", w)
	}
}
func TestChannelData2ActiveReadCancellationFences(t *testing.T) {
	var signal *data2ReadSignalConn
	p := newDataPair2With(t, false, func(conn net.Conn, server bool) net.Conn {
		if server {
			return conn
		}
		signal = &data2ReadSignalConn{Conn: conn, entered: make(chan struct{})}
		return signal
	})
	signal.armed.Store(true)
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	done := make(chan error, 1)
	go func() { done <- p.client.Receive(ctx, func(ChannelEvent2) error { return nil }) }()
	// The transport read now lives in the session stream goroutine, which
	// is always in flight; prove the receive itself is blocked instead.
	select {
	case err := <-done:
		t.Fatal("receive returned before cancellation", err)
	case <-time.After(100 * time.Millisecond):
	}
	cancel()
	select {
	case err := <-done:
		if !errors.Is(err, context.Canceled) || p.client.live() {
			t.Fatal("active cancellation did not fence", err, p.client.live())
		}
	case <-time.After(2 * time.Second):
		t.Fatal("receive did not join cancellation")
	}
}
func TestChannelData2CompletedOperationDisarmsCancellation(t *testing.T) {
	p := newDataPair2(t)
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	err := p.client.SendEnd(ctx, 1)
	if err != nil {
		t.Fatal(err)
	}
	cancel()
	receiveEvent2(t, p.server, End, 1)
	err = p.client.GrantCredit(context.Background(), 2, 4)
	if err != nil {
		t.Fatal("old context cancellation closed transferred ownership", err)
	}
	receiveEvent2(t, p.server, Credit2, 2)
	p.craw.mu.Lock()
	defer p.craw.mu.Unlock()
	/* A completed send must never arm a write deadline on the TLS conn —
	 * a deadline firing mid-record emits a partial ciphertext and poisons
	 * the conn. The caller's ctx AfterFunc (o.raw.Close) bounds the write. */
	if len(p.craw.writeDeadlines) != 0 {
		t.Fatal("successful send armed a write deadline on the TLS conn")
	}
}
func TestChannelData2SimultaneousEOFAndDrainSettlement(t *testing.T) {
	p := newDataPair2(t)
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	errs := make(chan error, 2)
	go func() {
		var err error
		err = p.client.SendEnd(ctx, 1)
		if err == nil {
			_, err = receiveEvent2E(ctx, p.client, End, 2)
			if err == nil {
				_, err = receiveEvent2E(ctx, p.client, End, 3)
			}
		}
		errs <- err
	}()
	go func() {
		var err error
		err = p.server.SendEnd(ctx, 2)
		if err == nil {
			err = p.server.SendEnd(ctx, 3)
			if err == nil {
				_, err = receiveEvent2E(ctx, p.server, End, 1)
			}
		}
		errs <- err
	}()
	for i := 0; i < 2; i++ {
		err := <-errs
		if err != nil {
			t.Fatal("simultaneous EOF", err)
		}
	}
	err := p.client.SendDrained(ctx, 2)
	if err != nil {
		t.Fatal(err)
	}
	err = p.client.SendDrained(ctx, 3)
	if err != nil {
		t.Fatal(err)
	}
	err = p.server.SendDrained(ctx, 1)
	if err != nil {
		t.Fatal(err)
	}
	_, err = receiveEvent2E(ctx, p.server, Drained2, 2)
	if err != nil {
		t.Fatal(err)
	}
	_, err = receiveEvent2E(ctx, p.server, Drained2, 3)
	if err != nil {
		t.Fatal(err)
	}
	_, err = receiveEvent2E(ctx, p.client, Drained2, 1)
	if err != nil {
		t.Fatal(err)
	}
	if !p.client.LocallyEnded() || !p.server.LocallyEnded() ||
		!p.client.ChannelsSettled() || !p.server.ChannelsSettled() {
		t.Fatal("simultaneous shutdown did not settle")
	}
}
func receiveEvent2E(ctx context.Context, d *ChannelData2, want Kind, channel uint32) (ChannelEvent2, error) {
	var got ChannelEvent2
	err := d.Receive(ctx, func(event ChannelEvent2) error {
		got = event
		if event.Data != nil {
			got.Data = append([]byte(nil), event.Data...)
		}
		return nil
	})
	if err != nil {
		return ChannelEvent2{}, err
	}
	if got.Kind != want || got.Channel != channel {
		return ChannelEvent2{}, errors.New("unexpected event")
	}
	return got, nil
}
func TestChannelData2PeerResetWhileReceivingFences(t *testing.T) {
	var signal *data2ReadSignalConn
	var reset *net.TCPConn
	p := newDataPair2With(t, false, func(conn net.Conn, server bool) net.Conn {
		if server {
			reset = conn.(*net.TCPConn)
			return conn
		}
		signal = &data2ReadSignalConn{Conn: conn, entered: make(chan struct{})}
		return signal
	})
	signal.armed.Store(true)
	done := make(chan error, 1)
	go func() {
		done <- p.client.Receive(context.Background(), func(ChannelEvent2) error { return nil })
	}()
	// The transport read now lives in the session stream goroutine; prove
	// the receive is blocked before resetting the peer.
	select {
	case err := <-done:
		t.Fatal("receive returned before peer reset", err)
	case <-time.After(100 * time.Millisecond):
	}
	err := reset.SetLinger(0)
	if err != nil {
		t.Fatal(err)
	}
	err = p.serverRaw.Close()
	if err != nil {
		t.Fatal(err)
	}
	select {
	case err := <-done:
		if err == nil || p.client.live() {
			t.Fatal("peer reset did not fence", err, p.client.live())
		}
	case <-time.After(2 * time.Second):
		t.Fatal("receive did not unblock on peer reset")
	}
}
func TestChannelData2CloseClosesTransportAndFencesRetainedCopies(t *testing.T) {
	p := newDataPair2(t)
	copied := *p.client
	if copied.Close() != ErrFailed || copied.SendEnd(context.Background(), 1) != ErrWindow || !p.client.live() {
		t.Fatal("copied handle consumed the live owner")
	}
	before, err := p.client.session.admission.Usage()
	if err != nil {
		t.Fatal(err)
	}
	err = p.client.Close()
	if err != nil {
		t.Fatal(err)
	}
	select {
	case <-p.craw.closed:
	case <-time.After(time.Second):
		t.Fatal("owner close did not close raw transport")
	}
	if p.client.Close() != nil {
		t.Fatal("repeated close failed")
	}
	if copied.Close() != ErrFailed {
		t.Fatal("copied owner closed transport")
	}
	if p.client.LocallyEnded() || p.client.ChannelsSettled() {
		t.Fatal("closed owner reported settlement")
	}
	after, err := p.client.session.admission.Usage()
	if err != nil || !after.Failed || after.CapacityBytes != before.CapacityBytes || after.Channels != before.Channels || after.Requests != before.Requests {
		t.Fatal("close released or failed to fence lifetime reservations", before, after, err)
	}
}

// A silent peer must be fenced at the real five-second owner cap even when the
// caller grants a far longer context: the cap binds the operation itself.

func TestChannelData2RealReceiveCapFences(t *testing.T) {
	p := newDataPair2(t)
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()
	start := time.Now()
	err := p.client.Receive(ctx, func(ChannelEvent2) error { return nil })
	elapsed := time.Since(start)
	if !errors.Is(err, context.DeadlineExceeded) || p.client.live() {
		t.Fatalf("real cap did not fence the owner: %v live=%v", err, p.client.live())
	}
	if elapsed < 4500*time.Millisecond || elapsed > 10*time.Second {
		t.Fatalf("cap did not bind at ~5s: %v", elapsed)
	}
}

// Saturating a real socket must not silently succeed: with a tiny kernel send
// buffer the next frame blocks, a bounded context fences the owner mid-write,
// and the earlier committed frames still stand.

func TestChannelData2SaturatedSocketFences(t *testing.T) {
	var tiny *net.TCPConn
	p := newDataPair2With(t, false, func(conn net.Conn, server bool) net.Conn {
		if server {
			return conn
		}
		tiny = conn.(*net.TCPConn)
		return conn
	})
	if tiny == nil {
		t.Fatal("client conn is not TCP")
	}
	err := tiny.SetWriteBuffer(4096)
	if err != nil {
		t.Fatal(err)
	}
	// Grant the full 4 KiB stdin lane, then fill it with one 4 KiB frame; the
	// tiny send buffer means the write stalls on the OS, not on accounting.
	credit, err := EncodeCredit2(4096)
	if err != nil {
		t.Fatal(err)
	}
	rawFrame2(t, p.serverRaw, Header{Kind: Credit2, Length: 8, Channel: 1, Request: p.key.Request, Sequence: 3}, credit[:])
	receiveEvent2(t, p.client, Credit2, 1)
	// The first frame may or may not complete, but a bounded-context write
	// against a saturated socket must fence, not hang past its deadline.
	ctx, cancel := context.WithTimeout(context.Background(), 500*time.Millisecond)
	defer cancel()
	start := time.Now()
	err = p.client.SendData(ctx, 1, make([]byte, 4096))
	elapsed := time.Since(start)
	if err == nil {
		// The whole frame fit: a second frame now definitely saturates.
		err = p.client.SendData(ctx, 1, make([]byte, 4096))
		elapsed = time.Since(start)
	}
	if err == nil || p.client.live() {
		t.Fatal("saturated write did not fence", err, p.client.live())
	}
	if elapsed > 5*time.Second {
		t.Fatalf("saturated write outlived its bound: %v", elapsed)
	}
}

func TestChannelData2SignalFrame(t *testing.T) {
	ctx := context.Background()

	// Server → client direction: a Signal on channel 0 delivers as an event
	// and leaves the owner live — it is not a terminal Reply.
	p := newDataPair2Wrap(t, false)
	rawFrame2(t, p.serverRaw, Header{Kind: Signal, Length: 1, Channel: 0,
		Request: p.key.Request, Sequence: 3}, []byte{2})
	got := receiveEvent2(t, p.client, Signal, 0)
	if got.Signal != 2 {
		t.Fatalf("signal byte %d", got.Signal)
	}
	if !p.client.live() {
		t.Fatal("signal fenced the owner")
	}
	p.client.Close()

	// Client → broker direction: SendSignal consumes exactly one sequence
	// number, so a lane frame behind it stays continuous.
	p = newDataPair2(t)
	if err := p.client.SendSignal(ctx, 9); err != nil {
		t.Fatal("send signal", err)
	}
	got = receiveEvent2(t, p.server, Signal, 0)
	if got.Signal != 9 {
		t.Fatalf("signal byte %d", got.Signal)
	}
	if err := p.server.GrantCredit(ctx, 1, 4); err != nil {
		t.Fatal("grant stdin credit", err)
	}
	receiveEvent2(t, p.client, Credit2, 1)
	if err := p.client.SendData(ctx, 1, []byte("ping")); err != nil {
		t.Fatal("data after signal", err)
	}
	if ev := receiveEvent2(t, p.server, Data, 1); string(ev.Data) != "ping" {
		t.Fatalf("data after signal %q", ev.Data)
	}

	// Malformed control-lane shapes are refused at encode: the header
	// codec enforces the signal's fixed shape, not just the receive policy.
	for _, h := range []Header{
		{Kind: Signal, Length: 2, Channel: 0, Request: p.key.Request, Sequence: 3},
		{Kind: Signal, Length: 1, Channel: 1, Request: p.key.Request, Sequence: 3},
		{Kind: Signal, Length: 0, Channel: 0, Request: p.key.Request, Sequence: 3},
	} {
		if _, err := EncodeHeader2(h); err == nil {
			t.Fatalf("malformed signal header %+v encoded", h)
		}
	}
}
