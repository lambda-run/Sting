package vmwire

import (
	"bytes"
	"context"
	"errors"
	"io"
	"net"
	"strings"
	"sync"
	"testing"
	"time"
)

type readyResult struct {
	stream *ReadyStream
	err    error
}

type observedConn struct {
	net.Conn
	mu                sync.Mutex
	deadlines         []time.Time
	readDeadlines     []time.Time
	writeDeadlines    []time.Time
	failReadDeadline  int
	failWriteDeadline int
	failDeadline      int
	writes            int
	failWrite         int
	writeGate         <-chan struct{}
	closed            chan struct{}
	once              sync.Once
}

func observe(conn net.Conn) *observedConn {
	return &observedConn{Conn: conn, closed: make(chan struct{})}
}
func (c *observedConn) Close() error {
	c.once.Do(func() { close(c.closed) })
	return c.Conn.Close()
}
func (c *observedConn) SetDeadline(deadline time.Time) error {
	c.mu.Lock()
	c.deadlines = append(c.deadlines, deadline)
	fail := c.failDeadline != 0 && c.failDeadline == len(c.deadlines)
	c.mu.Unlock()
	if fail {
		return errors.New("injected deadline failure")
	}
	return c.Conn.SetDeadline(deadline)
}

func (c *observedConn) Write(p []byte) (int, error) {
	c.mu.Lock()
	gate := c.writeGate
	c.writes++
	fail := c.failWrite != 0 && c.failWrite == c.writes
	c.mu.Unlock()
	if fail {
		return 0, errors.New("injected write failure")
	}
	if gate != nil {
		select {
		case <-gate:
		case <-c.closed:
			return 0, net.ErrClosed
		}
	}
	return c.Conn.Write(p)
}

func (c *observedConn) SetReadDeadline(deadline time.Time) error {
	c.mu.Lock()
	c.readDeadlines = append(c.readDeadlines, deadline)
	fail := c.failReadDeadline != 0 && c.failReadDeadline == len(c.readDeadlines)
	c.mu.Unlock()
	if fail {
		return errors.New("injected read deadline failure")
	}
	return c.Conn.SetReadDeadline(deadline)
}

func (c *observedConn) SetWriteDeadline(deadline time.Time) error {
	c.mu.Lock()
	c.writeDeadlines = append(c.writeDeadlines, deadline)
	fail := c.failWriteDeadline != 0 && c.failWriteDeadline == len(c.writeDeadlines)
	c.mu.Unlock()
	if fail {
		return errors.New("injected write deadline failure")
	}
	return c.Conn.SetWriteDeadline(deadline)
}

func TestEstablishTransfersContinuousStreamAndDisarmsCancellation(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	fixture, _ := helloPair(t)
	a, b := tlsSockets(t)
	craw, sraw := observe(a), observe(b)
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	done := make(chan readyResult, 1)
	go func() {
		s, err := Establish(ctx, sraw, true, server.identity(client), fixture.msg.Binding, Contract{RequiredIsolation, 2 << 20, 256})
		done <- readyResult{s, err}
	}()
	c, err := Establish(ctx, craw, false, client.identity(server), fixture.msg.Binding, fixture.msg.Contract)
	s := <-done
	if err != nil || s.err != nil {
		t.Fatalf("establish: client=%v server=%v", err, s.err)
	}
	if c.Agreement != fixture.msg.Contract || s.stream.Agreement != c.Agreement || c.NextSequence != 3 || s.stream.NextSequence != 2 {
		t.Fatal("agreement/sequence changed")
	}
	for _, raw := range []*observedConn{craw, sraw} {
		raw.mu.Lock()
		if len(raw.deadlines) != 2 || raw.deadlines[0].IsZero() || !raw.deadlines[1].IsZero() {
			t.Error("negotiation deadlines not removed")
		}
		raw.mu.Unlock()
	}
	cancel()
	for _, raw := range []*observedConn{craw, sraw} {
		select {
		case <-raw.closed:
			t.Fatal("handoff retained cancellation callback")
		default:
		}
	}
	for _, step := range []struct {
		from, to *ReadyStream
		kind     Kind
	}{{c, s.stream, Request}, {s.stream, c, Reply}} {
		step.from.Conn.SetDeadline(time.Now().Add(time.Second))
		step.to.Conn.SetDeadline(time.Now().Add(time.Second))
		header, err := EncodeHeader(Header{Kind: step.kind, Length: 1, Request: 1, Sequence: step.from.NextSequence})
		if err != nil {
			t.Fatal(err)
		}
		n, err := step.from.Conn.Write(append(header[:], 'x'))
		if err != nil || n != HeaderSize+1 {
			t.Fatal("post-handoff write failed:", err)
		}
		frame, err := step.to.Decoder.ReadFrame()
		if err != nil || frame.Kind != step.kind || frame.Sequence != step.from.NextSequence || !bytes.Equal(frame.Payload, []byte{'x'}) {
			t.Fatal("continuous decoder lost:", err)
		}
	}
}

func TestEstablishRejectsInvalidConfigurationBeforeTLS(t *testing.T) {
	fixture, _ := helloPair(t)
	for _, server := range []bool{false, true} {
		for _, invalid := range []string{"binding", "contract", "identity", "cancelled"} {
			a, b := net.Pipe()
			raw := observe(a)
			binding, contract := fixture.msg.Binding, fixture.msg.Contract
			ctx, cancel := context.WithCancel(context.Background())
			if invalid == "binding" {
				binding = Binding{}
			}
			if invalid == "contract" {
				contract.MemoryBytes = 0
			}
			if invalid == "cancelled" {
				cancel()
			}
			stream, err := Establish(ctx, raw, server, TLSIdentity{}, binding, contract)
			cancel()
			b.Close()
			if stream != nil || err == nil {
				t.Fatal("invalid configuration accepted")
			}
			if invalid == "cancelled" && err != context.Canceled {
				t.Fatal("cancellation lost:", err)
			}
			select {
			case <-raw.closed:
			default:
				t.Fatal("failed establishment leaked transport")
			}
		}
	}
}

func TestEstablishGeneratesFreshNoncesInBothRoles(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, serverRole := range []bool{false, true} {
		var previous [32]byte
		for round := 0; round < 2; round++ {
			c, s := helloPair(t)
			binding := c.msg.Binding
			identity, peerIdentity := client.identity(server), server.identity(client)
			contract, peer := c.msg.Contract, s
			if serverRole {
				identity, peerIdentity = server.identity(client), client.identity(server)
				contract, peer = s.budget, c
			}
			a, b := tlsSockets(t)
			ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
			done := make(chan readyResult, 1)
			go func() {
				stream, err := Establish(ctx, a, serverRole, identity, binding, contract)
				done <- readyResult{stream, err}
			}()
			conn, err := AuthenticatedTLS(ctx, b, !serverRole, peerIdentity)
			if err != nil {
				cancel()
				t.Fatal(err)
			}
			_, err = negotiateHello(ctx, conn, b, peer)
			result := <-done
			cancel()
			if err != nil || result.err != nil {
				t.Fatalf("fresh nonce exchange: peer=%v establish=%v", err, result.err)
			}
			nonce := peer.msg.client
			if serverRole {
				nonce = peer.msg.server
			}
			if !nonzero(nonce[:]) || nonce == previous {
				t.Fatal("zero/reused OS nonce")
			}
			previous = nonce
			a.Close()
			b.Close()
		}
	}
}

func TestEstablishHelloDeadline(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	fixture, _ := helloPair(t)
	for _, timeout := range []time.Duration{time.Second, 0} {
		a, b := tlsSockets(t)
		raw := observe(a)
		ctx := context.Background()
		cancel := func() {}
		if timeout != 0 {
			ctx, cancel = context.WithTimeout(ctx, timeout)
		}
		done := make(chan readyResult, 1)
		started := time.Now()
		go func() {
			stream, err := Establish(ctx, raw, false, client.identity(server), fixture.msg.Binding, fixture.msg.Contract)
			done <- readyResult{stream, err}
		}()
		peer, err := AuthenticatedTLS(context.Background(), b, true, server.identity(client))
		if err != nil {
			cancel()
			t.Fatal(err)
		}
		// Consume the offer, but deliberately send no acknowledgement.
		_, err = NewDecoder(peer).ReadFrame()
		if err != nil {
			cancel()
			t.Fatal(err)
		}
		result := <-done
		cancel()
		if result.stream != nil || result.err != context.DeadlineExceeded {
			t.Fatal("hello deadline lost:", result.err)
		}
		elapsed := time.Since(started)
		if (timeout == 0 && elapsed < HelloTimeout-100*time.Millisecond) || elapsed > HelloTimeout+2*time.Second ||
			(timeout != 0 && elapsed > timeout+time.Second) {
			t.Fatal("independent hello deadline not enforced:", elapsed)
		}
		select {
		case <-raw.closed:
		default:
			t.Fatal("expired hello leaked transport")
		}
	}
}

type writeSignalConn struct {
	net.Conn
	entered chan struct{}
	once    sync.Once
}

func (c *writeSignalConn) Write(p []byte) (int, error) {
	c.once.Do(func() { close(c.entered) })
	return c.Conn.Write(p)
}

func TestHelloCancellationFencesBlockedConfirmationWrite(t *testing.T) {
	c, s := helloPair(t)
	exchangeOffer(t, c, s)
	ack := helloNext(t, s)
	if s.Sent() != nil || c.Receive(ack) != nil {
		t.Fatal("ack failed")
	}
	a, b := net.Pipe()
	defer b.Close()
	raw := observe(a)
	conn := &writeSignalConn{Conn: raw, entered: make(chan struct{})}
	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan error, 1)
	go func() { _, err := negotiateHello(ctx, conn, raw, c); done <- err }()
	<-conn.entered // peer does not read; confirmation cannot complete
	cancel()
	err := <-done
	if err != context.Canceled || c.Ready() || c.Sent() != ErrHello {
		t.Fatal("late confirmation revived cancellation:", err)
	}
	select {
	case <-raw.closed:
	default:
		t.Fatal("cancelled hello leaked transport")
	}
}

type scriptedHelloConn struct {
	net.Conn
	input            *bytes.Reader
	output           bytes.Buffer
	maxWrite         int
	writeError       error
	readError        error
	failDeadlineCall int
	deadlines        int
	reads            int
	onClear          func()
}

func (c *scriptedHelloConn) Read(p []byte) (int, error) {
	c.reads++
	if c.readError != nil {
		return 0, c.readError
	}
	return c.input.Read(p)
}
func (c *scriptedHelloConn) Write(p []byte) (int, error) {
	if c.writeError != nil {
		return 0, c.writeError
	}
	if len(p) > c.maxWrite {
		p = p[:c.maxWrite]
	}
	return c.output.Write(p)
}
func (c *scriptedHelloConn) SetDeadline(time.Time) error {
	c.deadlines++
	if c.deadlines == c.failDeadlineCall {
		return errors.New("fixture-secret-deadline")
	}
	if c.deadlines == 2 && c.onClear != nil {
		c.onClear()
	}
	return nil
}

func TestHelloShortWritesAndPrivateFailures(t *testing.T) {
	for _, mode := range []string{"partial", "zero", "write-error", "read-error", "deadline-error", "clear-error", "cancel-after-confirm", "truncated", "oversized", "request"} {
		c, s := helloPair(t)
		exchangeOffer(t, c, s)
		ack := helloNext(t, s)
		header, err := EncodeHeader(ack.Header)
		if err != nil {
			t.Fatal(err)
		}
		input := append(header[:], ack.Payload...)
		if mode == "truncated" {
			input = input[:len(input)-1]
		}
		if mode == "oversized" || mode == "request" {
			h := Header{Kind: Hello, Length: 65536, Sequence: 1}
			if mode == "request" {
				h = Header{Kind: Request, Length: MaxPayload, Request: 1, Sequence: 1}
			}
			raw, err := EncodeHeader(h)
			if err != nil {
				t.Fatal(err)
			}
			input = raw[:]
		}
		// Reset to client offer: the scripted peer's ack follows that offer.
		c, _ = helloPair(t)
		a, b := net.Pipe()
		raw := observe(a)
		conn := &scriptedHelloConn{Conn: raw, input: bytes.NewReader(input), maxWrite: 1}
		if mode == "zero" {
			conn.maxWrite = 0
		}
		if mode == "write-error" {
			conn.writeError = errors.New("fixture-secret-write")
		}
		if mode == "read-error" {
			conn.readError = errors.New("fixture-secret-read")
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
		decoder, err := negotiateHello(ctx, conn, raw, c)
		cancel()
		b.Close()
		raw.Close()
		if mode == "partial" {
			if err != nil || !c.Ready() || decoder == nil || conn.output.Len() != 2*(HeaderSize+HelloSize) || conn.deadlines != 2 {
				t.Fatal("short writes not committed correctly:", err)
			}
			continue
		}
		if mode == "cancel-after-confirm" {
			if err != context.Canceled || decoder != nil || c.Ready() || c.Sent() != ErrHello {
				t.Fatal("cancelled confirmation escaped handoff:", err)
			}
			continue
		}
		if err != ErrHello || decoder != nil || c.Ready() || strings.Contains(err.Error(), "fixture-secret") {
			t.Fatal("failure leaked/revived hello:", err)
		}
		if (mode == "oversized" || mode == "request") && (conn.input.Len() != 0 || conn.reads != 1) {
			t.Fatal("invalid hello header caused payload read")
		}
	}
}

func TestHelloCancellationInterruptsBlockedRead(t *testing.T) {
	_, s := helloPair(t)
	a, b := net.Pipe()
	defer b.Close()
	raw := observe(a)
	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan error, 1)
	go func() { _, err := negotiateHello(ctx, raw, raw, s); done <- err }()
	cancel()
	err := <-done
	if err != context.Canceled || s.Ready() {
		t.Fatal("blocked hello read cancellation lost:", err)
	}
	_, err = b.Read(make([]byte, 1))
	if err != io.EOF {
		t.Fatal("cancel did not close peer:", err)
	}
}

type gatedCloser struct {
	io.Closer
	entered, release chan struct{}
	once             sync.Once
}

func (c *gatedCloser) Close() error {
	c.once.Do(func() { close(c.entered); <-c.release; c.Closer.Close() })
	return nil
}

func TestHelloJoinsInFlightCancellationBeforeReturning(t *testing.T) {
	c, s := helloPair(t)
	exchangeOffer(t, c, s)
	ack := helloNext(t, s)
	header, err := EncodeHeader(ack.Header)
	if err != nil {
		t.Fatal(err)
	}
	c, _ = helloPair(t)
	a, b := net.Pipe()
	defer b.Close()
	raw := &gatedCloser{Closer: a, entered: make(chan struct{}), release: make(chan struct{})}
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	conn := &scriptedHelloConn{Conn: a, input: bytes.NewReader(append(header[:], ack.Payload...)), maxWrite: 160}
	cleared := make(chan struct{})
	conn.onClear = func() { cancel(); <-raw.entered; close(cleared) }
	done := make(chan error, 1)
	go func() { _, err := negotiateHello(ctx, conn, raw, c); done <- err }()
	<-cleared
	select {
	case err := <-done:
		t.Fatal("handoff escaped an active cancellation callback:", err)
	case <-time.After(10 * time.Millisecond):
	}
	close(raw.release)
	err = <-done
	if err != context.Canceled || c.Ready() || c.Sent() != ErrHello {
		t.Fatal("in-flight cancellation revived readiness:", err)
	}
}
