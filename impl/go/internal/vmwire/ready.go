package vmwire

import (
	"context"
	"crypto/rand"
	"crypto/tls"
	"io"
	"net"
	"time"
)

const HelloTimeout = 5 * time.Second

// ReadyStream transfers a locally authenticated, hello-ready connection and
// its continuous decoder to one serialized owner. NextSequence is the first
// outgoing application sequence (client 3/server 2). No application bytes are
// consumed by the hello driver. These fields do not attest enforcement or
// authorize an operation. Application scheduling, queues, deadlines and lease
// cleanup are the next owner's responsibility. Close Conn when finished.
type ReadyStream struct {
	Conn         *tls.Conn
	Decoder      *Decoder
	Agreement    Contract
	NextSequence uint64
	owner        *readyOwnership
}

// Private transfer token also fences copied ReadyStream values. Public metadata
// is retained for existing framing users, but cannot manufacture a receive owner.
type readyOwnership struct {
	raw       net.Conn
	conn      *tls.Conn
	decoder   *Decoder
	binding   Binding
	agreement Contract
	server    bool
	taken     bool // serialized with all other stream access
}

// Establish takes raw ownership, including configuration failures. It consumes
// trusted bootstrap identities/binding and a locally enforced contract/budget,
// never peer-supplied trust or attestation. It authenticates mutual pinned TLS,
// then drives hello with an independent five-second cap (both phases also honor
// ctx). A fresh OS-random nonce is generated for this connection.
//
// On failure raw is closed and no stream is returned. On success ownership is
// transferred with negotiation deadlines/cancellation callbacks removed; later
// cancellation of ctx does not close the transferred stream. This is not a
// production bootstrap/probe provider, endpoint or operation dispatcher.
func Establish(ctx context.Context, raw net.Conn, server bool, identity TLSIdentity, binding Binding, contract Contract) (*ReadyStream, error) {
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
	var h *HelloNegotiator
	if server {
		h, err = NewServerHello(binding, contract, nonce)
	} else {
		h, err = NewClientHello(binding, contract, nonce)
	}
	if err != nil {
		return nil, err
	}
	defer func() {
		if !success {
			h.Abort()
		}
	}()
	conn, err := AuthenticatedTLS(ctx, raw, server, identity)
	if err != nil {
		return nil, err
	}
	decoder, err := negotiateHello(ctx, conn, raw, h)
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
	success = true
	owner := &readyOwnership{raw: raw, conn: conn, decoder: decoder, binding: binding, agreement: agreement, server: server}
	return &ReadyStream{Conn: conn, Decoder: decoder, Agreement: agreement, NextSequence: sequence, owner: owner}, nil
}

// raw.Close interrupts TLS I/O without trying to write close_notify on an
// unresponsive peer. The cancellation callback is joined before handoff/error,
// so a late callback cannot close a successfully transferred connection.
func negotiateHello(parent context.Context, conn net.Conn, raw io.Closer, h *HelloNegotiator) (decoder *Decoder, result error) {
	ctx, cancel := context.WithTimeout(parent, HelloTimeout)
	defer cancel()
	deadline, _ := ctx.Deadline()
	defer func() {
		// Socket expiry and the context timer can race. Normalize after joining
		// cancellation, but before our own deferred cancel, so cancelled or late
		// writes can never publish readiness or revive the negotiator.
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
	decoder = NewDecoder(conn)
	err = exchangeHello(conn, h, decoder)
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

func exchangeHello(conn io.ReadWriter, h *HelloNegotiator, decoder *Decoder) error {
	for !h.Ready() {
		frame, err := h.Next()
		if err != nil {
			return err
		}
		if frame != nil {
			header, err := EncodeHeader(frame.Header)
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
		incoming, err := decoder.readFrame(func(header Header) error {
			if header.Kind != Hello || header.Length != HelloSize {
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
