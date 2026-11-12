package vmwire

import (
	"context"
	"crypto/rand"
	"crypto/tls"
	"io"
	"net"
	"sync"
	"time"
)

// ReadyStream2 owns an explicitly authenticated v2 connection and its continuous
// decoder. It is not an enforcement attestation, admission grant or dispatcher.
// Use serially and close Conn when finished. Do not replace any exported field.
// Copies share one private transfer token; they cannot create additional owners.
type ReadyStream2 struct {
	Conn         *tls.Conn
	Decoder      *Decoder2
	Agreement    Contract2
	NextSequence uint64
	owner        *readyOwnership2
}

type readyOwnership2 struct {
	raw       net.Conn
	conn      *tls.Conn
	reader    *sessionReader
	decoder   *Decoder2
	binding   Binding
	agreement Contract2
	server    bool
	taken     bool // serialized with all other stream access
	/* outbox carries complete frames to a dedicated writer goroutine. A
	 * synchronous sendControl would let a wedged socket write freeze the
	 * data owner's consumer loop — starving r.ch until the peer's own
	 * writer stalls, a full-duplex deadlock that the send fence could only
	 * answer by killing the conn. sendControl returns ErrQueueFull instead
	 * of blocking, so callers can drain inbound work and retry. */
	outbox  chan outFrame
	outDone chan struct{}
	outOnce sync.Once
	werr    sync.Mutex // guards werrv
	werrv   error
	// pend queues channel-0 control frames the data-phase reader consumed
	// but does not own — a Reply can land while a lane drain holds the
	// stream; the reply/admission exchange drains pend before reading.
	pend  sync.Mutex
	pendv []Frame
}

func (o *readyOwnership2) stash(f Frame) {
	o.pend.Lock()
	o.pendv = append(o.pendv, f)
	o.pend.Unlock()
}

func (o *readyOwnership2) unstash(match func(Header) bool) (Frame, bool) {
	o.pend.Lock()
	defer o.pend.Unlock()
	for i, f := range o.pendv {
		if match(f.Header) {
			o.pendv = append(o.pendv[:i], o.pendv[i+1:]...)
			return f, true
		}
	}
	return Frame{}, false
}

type outFrame struct {
	data     []byte
	ack      chan error // non-nil for sync sends: writer reports the write result
	deadline time.Time  // zero = unbounded; otherwise a wedged write fences the conn
}

func (o *readyOwnership2) setWerr(err error) {
	o.werr.Lock()
	if o.werrv == nil {
		o.werrv = err
	}
	o.werr.Unlock()
}

func (o *readyOwnership2) writerErr() error {
	o.werr.Lock()
	defer o.werr.Unlock()
	return o.werrv
}

/* sendControl queues one whole frame for the writer goroutine — never a
 * socket write on the caller's goroutine. ErrQueueFull signals the caller
 * to service inbound work before retrying; a dead writer/conn reports
 * ErrWindow so the owner's fail path fences it. */
func (o *readyOwnership2) sendControl(ctx context.Context, deadline time.Time, frame []byte) error {
	if o.writerErr() != nil {
		return ErrWindow
	}
	select {
	case o.outbox <- outFrame{data: frame, deadline: deadline}:
		return nil
	case <-o.outDone:
		return ErrWindow
	default:
		return ErrQueueFull
	}
}

/* sendControlSync is sendControl plus a wait for the writer's ack — the
 * admission/control path keeps its synchronous write semantics: a failed
 * write fences immediately rather than surfacing on the next owner op. */
func (o *readyOwnership2) sendControlSync(ctx context.Context, frame []byte) error {
	if o.writerErr() != nil {
		return ErrWindow
	}
	ack := make(chan error, 1)
	deadline, _ := ctx.Deadline()
	select {
	case o.outbox <- outFrame{data: frame, ack: ack, deadline: deadline}:
	case <-o.outDone:
		return ErrWindow
	case <-ctx.Done():
		return ctx.Err()
	}
	select {
	case err := <-ack:
		return err
	case <-o.outDone:
		return ErrWindow
	case <-ctx.Done():
		return ctx.Err()
	}
}

/* writeLoop drains outbox in FIFO order — the only goroutine that ever calls
 * writeControl. A write failure latches werr and closes the raw conn so the
 * session reader surfaces it to every owner through the normal stream path. */
func (o *readyOwnership2) writeLoop() {
	for {
		select {
		case f := <-o.outbox:
			var arm *time.Timer
			if !f.deadline.IsZero() {
				arm = time.AfterFunc(time.Until(f.deadline), func() { o.raw.Close() })
			}
			err := writeControl(o.conn, f.data)
			if arm != nil {
				arm.Stop()
			}
			if f.ack != nil {
				f.ack <- err
			}
			if err != nil {
				o.setWerr(err)
				o.raw.Close()
				o.stopWriter()
				return
			}
		case <-o.outDone:
			return
		}
	}
}

/* closeConn gracefully closes o.conn under sendMu: it waits for any in-flight
 * writeControl to finish its record, then emits close_notify before the raw
 * close, so a healthy peer sees a clean EOF rather than unexpected eof. Falls
 * back to raw.Close if conn is already gone. The wait is bounded: a wedged
 * write on a dead-but-open peer would otherwise hold sendMu until its send
 * fence fires (potentially a full grant TTL), stalling the serve loop and
 * the next connection's lease handover, so a grace timer breaks it. */
/* closeConn stops the writer then closes the conn. tls.Conn serializes
 * close_notify against in-flight record writes internally, so no sendMu is
 * held here — a wedged write is broken by the raw-close timer instead. */
// stopWriter closes outDone once, unblocking every outbox waiter and the
// write loop.
func (o *readyOwnership2) stopWriter() {
	if o.outDone != nil {
		o.outOnce.Do(func() { close(o.outDone) })
	}
}

// terminate marks the transport dead: the write loop is stopped and the
// conn closed, so no goroutine or queued write outlives a stream that can
// no longer be read. The session reader invokes it on its terminal error —
// every conn-death path (peer close, raw close, write fault) surfaces there.
func (o *readyOwnership2) terminate() {
	o.stopWriter()
	if o.conn != nil {
		o.conn.Close()
	} else if o.raw != nil {
		o.raw.Close()
	}
}

func (o *readyOwnership2) closeConn() error {
	o.stopWriter()
	timer := time.AfterFunc(2*time.Second, func() {
		if o.raw != nil {
			o.raw.Close()
		}
	})
	defer timer.Stop()
	if o.conn != nil {
		return o.conn.Close()
	}
	if o.raw != nil {
		return o.raw.Close()
	}
	return nil
}

// inspect validates without consuming, so a serialized bound owner can finish
// setup before take. Public fields cannot manufacture provenance or change the
// negotiated metadata/role/binding.
func (s *ReadyStream2) inspect(binding Binding, server bool) (*readyOwnership2, error) {
	if s == nil || s.owner == nil {
		return nil, ErrHello
	}
	o := s.owner
	sequence := uint64(3)
	last := uint64(1)
	if o.server {
		sequence = 2
		last = 2
	}
	if o.taken || o.binding != binding || o.server != server || s.Conn != o.conn || s.Decoder != o.decoder ||
		s.Agreement != o.agreement || s.NextSequence != sequence || o.conn == nil || o.decoder == nil || o.reader == nil ||
		o.conn.ConnectionState().NegotiatedProtocol != BrokerALPN2 || o.decoder.decoder.failed ||
		o.decoder.decoder.seq.last != last || o.decoder.decoder.r != o.reader {
		return nil, ErrHello
	}
	return o, nil
}

func (s *ReadyStream2) take(binding Binding, server bool) (*readyOwnership2, error) {
	o, err := s.inspect(binding, server)
	if err != nil {
		return nil, err
	}
	o.taken = true
	return o, nil
}

// Establish2 takes raw ownership even on configuration failure. Trusted binding,
// identity and available/required profile must come from local bootstrap/probes,
// not the peer. A fresh OS-random nonce is generated per connection. Only pinned
// v2 TLS is accepted, without fallback. TLS and hello each have an independent
// five-second cap and honor ctx. Success removes deadlines and joins/disarms
// cancellation callbacks before transferring the same decoder and connection.
// Later cancellation of ctx does not close a successfully transferred stream.
// This enables no endpoint, request dispatch, channel admission or exec.
func Establish2(ctx context.Context, raw net.Conn, server bool, identity TLSIdentity, binding Binding, contract Contract2) (*ReadyStream2, error) {
	success := false
	defer func() {
		if !success {
			raw.Close()
		}
	}()
	err := ctx.Err()
	if err != nil {
		return nil, err
	}
	var nonce [32]byte
	_, err = rand.Read(nonce[:])
	if err != nil {
		return nil, ErrHello
	}
	var h *HelloNegotiator2
	if server {
		h, err = NewServerHello2(binding, contract, nonce)
	} else {
		h, err = NewClientHello2(binding, contract, nonce)
	}
	if err != nil {
		return nil, err
	}
	defer func() {
		if !success {
			h.Abort()
		}
	}()
	conn, err := AuthenticatedTLS2(ctx, raw, server, identity)
	if err != nil {
		return nil, err
	}
	decoder, err := negotiateHello2(ctx, conn, raw, h)
	if err != nil {
		return nil, err
	}
	agreement, err := h.Agreement()
	if err != nil {
		return nil, err
	}
	err = ctx.Err()
	if err != nil {
		return nil, err
	}
	sequence := uint64(3)
	if server {
		sequence = 2
	}
	o := &readyOwnership2{raw: raw, conn: conn, decoder: decoder, binding: binding, agreement: agreement, server: server}
	/* The outbox is live before the stream goroutine starts: a reader death
	 * calls terminate→stopWriter and must never observe outDone half-set. */
	o.outbox = make(chan outFrame, 512)
	o.outDone = make(chan struct{})
	go o.writeLoop()
	// All framed reads go through a single stream goroutine: socket-level
	// deadlines on tls.Conn poison it permanently and plaintext drained into
	// TLS's buffers is invisible to raw-fd polling.
	o.reader = startSessionReader(conn, o.terminate)
	decoder.decoder.r = o.reader
	success = true
	return &ReadyStream2{Conn: conn, Decoder: decoder, Agreement: agreement, NextSequence: sequence, owner: o}, nil
}

// The private exchange helper also permits deterministic I/O fault tests. Only
// Establish2 can publish provenance, after explicit TLS2 authentication.
func negotiateHello2(parent context.Context, conn net.Conn, raw io.Closer, h *HelloNegotiator2) (decoder *Decoder2, result error) {
	ctx, cancel := context.WithTimeout(parent, HelloTimeout)
	defer cancel()
	deadline, _ := ctx.Deadline()
	defer func() {
		if ctx.Err() != nil {
			result = ctx.Err()
		} else if !time.Now().Before(deadline) {
			result = context.DeadlineExceeded
		}
		if result != nil {
			decoder = nil
			h.Abort()
			raw.Close()
		}
	}()
	callbackDone := make(chan struct{})
	stop := context.AfterFunc(ctx, func() { raw.Close(); close(callbackDone) })
	disarmed := false
	disarm := func() {
		if disarmed {
			return
		}
		disarmed = true
		if !stop() {
			<-callbackDone
		}
	}
	defer disarm()
	err := conn.SetDeadline(deadline)
	if err != nil {
		return nil, ErrHello
	}
	decoder = NewDecoder2(conn)
	err = exchangeHello2(conn, h, decoder)
	if err != nil {
		return nil, ErrHello
	}
	err = conn.SetDeadline(time.Time{})
	if err != nil {
		return nil, ErrHello
	}
	disarm()
	return decoder, nil
}

func exchangeHello2(conn io.ReadWriter, h *HelloNegotiator2, decoder *Decoder2) error {
	for !h.Ready() {
		frame, err := h.Next()
		if err != nil {
			return err
		}
		if frame != nil {
			header, err := EncodeHeader2(frame.Header)
			if err != nil {
				return err
			}
			pending := append(header[:], frame.Payload...)
			for len(pending) > 0 {
				n, err := conn.Write(pending)
				if err != nil {
					return err
				}
				if n <= 0 || n > len(pending) {
					return io.ErrNoProgress
				}
				pending = pending[n:]
			}
			err = h.Sent()
			if err != nil {
				return err
			}
			if h.Ready() {
				break
			}
		}
		incoming, err := decoder.decoder.readFrameVersion(DecodeHeader2, func(header Header) error {
			if header.Kind != Hello || header.Length != HelloSize2 {
				return ErrHello
			}
			return nil
		})
		if err != nil {
			return err
		}
		err = h.Receive(incoming)
		if err != nil {
			return err
		}
	}
	return nil
}
