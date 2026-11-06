package vmwire

import (
	"context"
	"crypto/tls"
	"errors"
	"net"
	"os"
	"sync/atomic"
	"syscall"
	"testing"
	"time"

	"golang.org/x/sys/unix"
)

// Private UNIX sockets let pressure tests saturate a real, non-auto-draining
// send queue. No listener, VM, credentials or background peer readers are used.
func ready2UnixSockets(t *testing.T) (net.Conn, net.Conn) {
	t.Helper()
	fds, err := unix.Socketpair(unix.AF_UNIX, unix.SOCK_STREAM, 0)
	if err != nil {
		t.Fatal(err)
	}
	unix.CloseOnExec(fds[0])
	unix.CloseOnExec(fds[1])
	convert := func(fd int) net.Conn {
		f := os.NewFile(uintptr(fd), "ready2-private")
		conn, err := net.FileConn(f)
		f.Close()
		if err != nil {
			t.Fatal(err)
		}
		return conn
	}
	a, b := convert(fds[0]), convert(fds[1])
	t.Cleanup(func() { a.Close(); b.Close() })
	return a, b
}

type tlsReady2Fixture struct {
	raw    *observedConn
	peer   *tls.Conn
	done   chan readyResult2
	waited bool
}

func (f *tlsReady2Fixture) wait() readyResult2 { f.waited = true; return <-f.done }

func startGoReady2TLS(t *testing.T, parent context.Context, server bool, wrap func(net.Conn) net.Conn) *tlsReady2Fixture {
	t.Helper()
	clientID := newTLSFixture(t, "frontend.sting.invalid", false)
	serverID := newTLSFixture(t, "broker.sting.invalid", false)
	binding, required, available, _, _ := hello2Seed()
	id, peerID, profile := clientID.identity(serverID), serverID.identity(clientID), required
	if server {
		id, peerID, profile = serverID.identity(clientID), clientID.identity(serverID), available
	}
	a, b := ready2UnixSockets(t)
	if wrap != nil {
		a = wrap(a)
	}
	f := &tlsReady2Fixture{raw: observe(a), done: make(chan readyResult2, 1)}
	ctx, cancel := context.WithTimeout(parent, 8*time.Second)
	go func() {
		stream, err := Establish2(ctx, f.raw, server, id, binding, profile)
		f.done <- readyResult2{stream, err}
	}()
	t.Cleanup(func() {
		gate, ok := a.(interface{ releaseReady2Fixture() })
		if ok {
			gate.releaseReady2Fixture()
		}
		cancel()
		f.raw.Close()
		b.Close()
		if !f.waited {
			f.wait()
		} // join even on a failed test assertion
	})
	peerCtx, peerCancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer peerCancel()
	var err error
	f.peer, err = AuthenticatedTLS2(peerCtx, b, !server, peerID)
	if err != nil {
		t.Fatal("peer TLS2 handshake", err)
	}
	f.peer.SetDeadline(time.Now().Add(2 * time.Second))
	return f
}

// Prepare the honest transcript up to the peer's next phase, using the actual
// owner's fresh nonce. No pure model can mint the owner's stream provenance.
func ready2PeerPhase(t *testing.T, f *tlsReady2Fixture, phase string) (*HelloNegotiator2, Frame) {
	t.Helper()
	c, s := helloPair2(t)
	local := c
	if phase == "ack" {
		local = s
	}
	d := NewDecoder2(f.peer)
	if phase == "confirm" {
		offer := helloNext2(t, c)
		writeReady2Frame(t, f.peer, offer)
		if c.Sent() != nil {
			t.Fatal("offer commit")
		}
	}
	if phase != "offer" {
		incoming, err := d.ReadFrame()
		if err != nil || local.Receive(incoming) != nil {
			t.Fatal("peer pre-fault phase", phase, err)
		}
	}
	return local, helloNext2(t, local)
}

func TestEstablish2TLSMalformedTranscripts(t *testing.T) {
	for _, phase := range []string{"offer", "ack", "confirm"} {
		for _, field := range malformedReady2Fields {
			t.Run(phase+"-"+field, func(t *testing.T) {
				f := startGoReady2TLS(t, context.Background(), phase != "ack", nil)
				_, frame := ready2PeerPhase(t, f, phase)
				data := malformedReady2Frame(t, frame, phase, field)
				n, err := f.peer.Write(data)
				if err != nil || n != len(data) {
					t.Fatal("malformed TLS transcript write", err)
				}
				result := f.wait()
				if result.stream != nil || result.err != ErrHello {
					t.Fatal("malformed TLS transcript admitted", result.err)
				}
				select {
				case <-f.raw.closed:
				default:
					t.Fatal("failed owner leaked raw transport")
				}
			})
		}
	}
}

type pressureReady2Conn struct {
	net.Conn
	control    syscall.RawConn
	armed      atomic.Bool
	armOnHello bool // consumed serially by the owning TLS goroutine
	pressured  chan error
}

func (c *pressureReady2Conn) SetDeadline(deadline time.Time) error {
	if c.armOnHello && !deadline.IsZero() {
		c.armOnHello = false
		c.armed.Store(true)
	}
	return c.Conn.SetDeadline(deadline)
}

func (c *pressureReady2Conn) Write(p []byte) (int, error) {
	if c.armed.CompareAndSwap(true, false) {
		// Fault injection writes junk below TLS, at a precise write boundary.
		// The actual TLS ciphertext write still goes through the real net.Conn.
		var fillErr error
		err := c.control.Control(func(fd uintptr) {
			junk := make([]byte, 16384)
			for total := 0; total < 64<<20; {
				n, err := unix.Write(int(fd), junk)
				if err == unix.EINTR {
					continue
				}
				if err == unix.EAGAIN || err == unix.EWOULDBLOCK {
					return
				}
				if err != nil {
					fillErr = err
					return
				}
				if n <= 0 {
					fillErr = errors.New("socket fill made no progress")
					return
				}
				total += n
			}
			fillErr = errors.New("socket did not reach EAGAIN within bounded fill")
		})
		if err != nil {
			fillErr = err
		}
		c.pressured <- fillErr
		if fillErr != nil {
			return 0, fillErr
		}
	}
	return c.Conn.Write(p)
}

func TestEstablish2TLSWritePressure(t *testing.T) {
	for _, phase := range []string{"offer", "ack", "confirm"} {
		for _, mode := range []string{"cancel", "deadline", "cap"} {
			t.Run(phase+"-"+mode, func(t *testing.T) {
				ctx, cancel := context.WithCancel(context.Background())
				defer cancel()
				if mode == "deadline" {
					var expire context.CancelFunc
					ctx, expire = context.WithTimeout(ctx, time.Second)
					defer expire()
				}
				var pressure *pressureReady2Conn
				wrap := func(conn net.Conn) net.Conn {
					control, err := conn.(syscall.Conn).SyscallConn()
					if err != nil {
						t.Fatal(err)
					}
					pressure = &pressureReady2Conn{Conn: conn, control: control, pressured: make(chan error, 1), armOnHello: phase == "offer"}
					return pressure
				}
				f := startGoReady2TLS(t, ctx, phase == "ack", wrap)
				started := time.Now()
				if phase == "confirm" {
					_, ack := ready2PeerPhase(t, f, "ack")
					pressure.armed.Store(true)
					writeReady2Frame(t, f.peer, ack)
				} else if phase == "ack" {
					pressure.armed.Store(true)
					c, _ := helloPair2(t)
					writeReady2Frame(t, f.peer, helloNext2(t, c))
				} // Initial offer pressure is armed by the first hello deadline.
				select {
				case err := <-pressure.pressured:
					if err != nil {
						t.Fatal("real socket saturation", err)
					}
				case <-time.After(2 * time.Second):
					t.Fatal("owner did not enter pressured TLS write")
				}
				if mode == "cancel" {
					select {
					case result := <-f.done:
						f.waited = true
						t.Fatal("pressured write completed before cancellation", result.err)
					case <-time.After(20 * time.Millisecond):
					}
					cancel()
				}
				result := f.wait()
				want := context.DeadlineExceeded
				if mode == "cancel" {
					want = context.Canceled
				}
				if result.stream != nil || result.err != want {
					t.Fatal("pressured TLS write escaped owner", result.err)
				}
				elapsed := time.Since(started)
				if mode == "cap" && (elapsed < HelloTimeout-100*time.Millisecond || elapsed > HelloTimeout+2*time.Second) {
					t.Fatal("real pressured hello cap changed", elapsed)
				}
				select {
				case <-f.raw.closed:
				default:
					t.Fatal("pressured owner leaked transport")
				}
			})
		}
	}
}

func TestEstablish2TLSTerminalReads(t *testing.T) {
	for _, phase := range []string{"offer", "ack", "confirm"} {
		for _, mode := range []string{"cancel", "deadline", "cap", "eof", "truncated-header", "truncated-payload-start", "truncated"} {
			t.Run(phase+"-"+mode, func(t *testing.T) {
				ctx, cancel := context.WithCancel(context.Background())
				defer cancel()
				if mode == "deadline" {
					var expire context.CancelFunc
					ctx, expire = context.WithTimeout(ctx, time.Second)
					defer expire()
				}
				f := startGoReady2TLS(t, ctx, phase != "ack", nil)
				_, frame := ready2PeerPhase(t, f, phase)
				start := time.Now()
				truncated := mode == "truncated" || mode == "truncated-header" || mode == "truncated-payload-start"
				if truncated {
					h, err := EncodeHeader2(frame.Header)
					if err != nil {
						t.Fatal(err)
					}
					data := append(h[:], frame.Payload...)
					cut := len(data) - 1
					if mode == "truncated-header" {
						cut = HeaderSize - 1
					}
					if mode == "truncated-payload-start" {
						cut = HeaderSize
					}
					n, err := f.peer.Write(data[:cut])
					if err != nil || n != cut {
						t.Fatal(err)
					}
				}
				if mode == "eof" || truncated {
					f.peer.NetConn().Close()
				}
				if mode == "cancel" {
					cancel()
				}
				result := f.wait()
				want := ErrHello
				if mode == "cancel" {
					want = context.Canceled
				}
				if mode == "deadline" || mode == "cap" {
					want = context.DeadlineExceeded
				}
				if result.stream != nil || result.err != want {
					t.Fatal("terminal TLS read admitted readiness", phase, mode, result.err)
				}
				if mode == "cap" && (time.Since(start) < HelloTimeout-100*time.Millisecond || time.Since(start) > HelloTimeout+2*time.Second) {
					t.Fatal("read cap changed", time.Since(start))
				}
				select {
				case <-f.raw.closed:
				default:
					t.Fatal("terminal read leaked transport")
				}
			})
		}
	}
}

func TestEstablish2TLSDeadlineSetupAndClearFailures(t *testing.T) {
	for _, server := range []bool{false, true} {
		for _, failCall := range []int{1, 2} {
			wrap := func(conn net.Conn) net.Conn {
				observed := observe(conn)
				observed.failDeadline = failCall
				return observed
			}
			f := startGoReady2TLS(t, context.Background(), server, wrap)
			if failCall == 2 {
				c, s := helloPair2(t)
				local := s
				if server {
					local = c
				}
				ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
				_, err := negotiateHello2(ctx, f.peer, f.peer.NetConn(), local)
				cancel()
				if err != nil {
					t.Fatal("deadline-clear fault preceded full transcript", err)
				}
			}
			result := f.wait()
			if result.stream != nil || result.err != ErrHello {
				t.Fatal("TLS deadline failure escaped readiness", server, failCall, result.err)
			}
			select {
			case <-f.raw.closed:
			default:
				t.Fatal("TLS deadline failure leaked transport")
			}
		}
	}
}

type handoffReady2Conn struct {
	net.Conn
	onClear   func()
	closeGate *gatedCloser
}

func (c *handoffReady2Conn) SetDeadline(deadline time.Time) error {
	err := c.Conn.SetDeadline(deadline)
	if err == nil && deadline.IsZero() {
		c.onClear()
	}
	return err
}
func (c *handoffReady2Conn) Close() error { return c.closeGate.Close() }
func (c *handoffReady2Conn) releaseReady2Fixture() {
	select {
	case <-c.closeGate.release:
	default:
		close(c.closeGate.release)
	}
}

func TestEstablish2TLSJoinsCancellationAtHandoff(t *testing.T) {
	for _, server := range []bool{false, true} {
		ctx, cancel := context.WithCancel(context.Background())
		var gate *gatedCloser
		cleared := make(chan struct{})
		wrap := func(conn net.Conn) net.Conn {
			gate = &gatedCloser{Closer: conn, entered: make(chan struct{}), release: make(chan struct{})}
			return &handoffReady2Conn{Conn: conn, closeGate: gate, onClear: func() { cancel(); <-gate.entered; close(cleared) }}
		}
		f := startGoReady2TLS(t, ctx, server, wrap)
		// Release before fixture teardown even on a failed assertion.
		released := false
		t.Cleanup(func() {
			if !released {
				close(gate.release)
			}
			cancel()
		})
		c, s := helloPair2(t)
		local := s
		if server {
			local = c
		}
		peerCtx, peerCancel := context.WithTimeout(context.Background(), 2*time.Second)
		_, err := negotiateHello2(peerCtx, f.peer, f.peer.NetConn(), local)
		peerCancel()
		if err != nil {
			t.Fatal("actual TLS handoff transcript", err)
		}
		select {
		case <-cleared:
		case <-time.After(2 * time.Second):
			t.Fatal("owner did not reach handoff cancellation")
		}
		select {
		case result := <-f.done:
			f.waited = true
			t.Fatal("handoff escaped active callback", result.err)
		case <-time.After(20 * time.Millisecond):
		}
		close(gate.release)
		released = true
		result := f.wait()
		if result.stream != nil || result.err != context.Canceled {
			t.Fatal("handoff revived cancelled TLS owner", result.err)
		}
	}
}
