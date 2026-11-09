package vmwire

import (
	"context"
	"io"
	"os"
	"sync"
	"sync/atomic"
	"time"
)

// sessionReader owns every plaintext read from a session's TLS conn. A
// dedicated goroutine streams records into an in-memory queue so framed
// reads never touch the socket: a deadline set on *tls.Conn that expires
// mid-record latches a permanentError on the conn, and a raw-fd poll cannot
// see plaintext already drained into TLS's internal buffers. Deadlines and
// idle checks are emulated over the queue instead, which is immune to both.
type sessionReader struct {
	ch       chan []byte
	closed   chan struct{}
	err      atomic.Value // terminal stream error
	headMu   sync.Mutex
	head     []byte
	deadline atomic.Int64 // unixnano, zero means none
	hook     atomic.Value // func(), invoked on each zero-time setDeadline (test seam)
}

// startSessionReader streams src continuously until it errors. Exactly one
// goroutine ever reads src, preserving tls.Conn's one-reader rule. onDead
// is invoked once on the stream's terminal error — the signal that tears
// down the rest of the conn's machinery (write loop, raw transport).
func startSessionReader(src io.Reader, onDead func()) *sessionReader {
	r := &sessionReader{ch: make(chan []byte, 128), closed: make(chan struct{})}
	go func() {
		for {
			buf := make([]byte, 32768)
			n, err := src.Read(buf)
			if n > 0 {
				select {
				case r.ch <- buf[:n]:
				case <-r.closed:
					return
				}
			}
			if err != nil {
				r.err.Store(err)
				close(r.ch)
				if onDead != nil {
					onDead()
				}
				return
			}
		}
	}()
	return r
}

// setDeadline applies an emulated read deadline to subsequent Read calls.
// A zero time clears it. Unlike a conn deadline it can never corrupt a
// partially consumed transport — the stream goroutine keeps reading.
func (r *sessionReader) setDeadline(t time.Time) {
	if t.IsZero() {
		r.deadline.Store(0)
		if h, ok := r.hook.Load().(func()); ok && h != nil {
			h()
		}
		return
	}
	r.deadline.Store(t.UnixNano())
}

// Read implements io.Reader: it serves queued plaintext, returns the stream
// error once the transport fails, or os.ErrDeadlineExceeded when the
// emulated deadline lapses with nothing queued.
func (r *sessionReader) Read(p []byte) (int, error) {
	r.headMu.Lock()
	if len(r.head) > 0 {
		n := copy(p, r.head)
		r.head = r.head[n:]
		r.headMu.Unlock()
		return n, nil
	}
	r.headMu.Unlock()
	var tc <-chan time.Time
	if dl := r.deadline.Load(); dl > 0 {
		rem := time.Until(time.Unix(0, dl))
		if rem <= 0 {
			return 0, os.ErrDeadlineExceeded
		}
		t := time.NewTimer(rem)
		defer t.Stop()
		tc = t.C
	}
	select {
	case b, ok := <-r.ch:
		if !ok {
			if err, _ := r.err.Load().(error); err != nil {
				return 0, err
			}
			return 0, io.EOF
		}
		r.headMu.Lock()
		r.head = b
		n := copy(p, r.head)
		r.head = r.head[n:]
		r.headMu.Unlock()
		return n, nil
	case <-tc:
		return 0, os.ErrDeadlineExceeded
	}
}

// waitReadable reports whether plaintext is queued or the stream has
// errored, bounded by until and ctx. It consumes nothing.
func (r *sessionReader) waitReadable(ctx context.Context, until time.Time) (bool, error) {
	for {
		if len(r.ch) > 0 || r.hasHead() || r.streamErr() != nil {
			return true, nil
		}
		if err := ctx.Err(); err != nil {
			return false, err
		}
		rem := time.Until(until)
		if rem <= 0 {
			return false, nil
		}
		if rem > 20*time.Millisecond {
			rem = 20 * time.Millisecond
		}
		select {
		case <-ctx.Done():
		case <-time.After(rem):
		}
	}
}

func (r *sessionReader) hasHead() bool {
	r.headMu.Lock()
	defer r.headMu.Unlock()
	return len(r.head) > 0
}

func (r *sessionReader) streamErr() error {
	err, _ := r.err.Load().(error)
	return err
}

// close stops the stream goroutine. The transport itself is closed by the
// caller; this only releases the reader.
func (r *sessionReader) close() {
	select {
	case <-r.closed:
	default:
		close(r.closed)
	}
}
