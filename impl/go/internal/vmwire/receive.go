package vmwire

import (
	"context"
	"errors"
	"io"
	"time"
)

const RequestTimeout = 5 * time.Second

// RequestGrant is a trusted, time-bounded snapshot, not a peer claim. The caller
// must obtain current target/content ownership before each receive. Expiry is
// checked here; revocation and resource/lease cleanup still belong to that owner.
type RequestGrant struct {
	Policy  RequestPolicy
	Expires time.Time
}

// ReceivedRequest owns all decoded strings independently of future receives.
type ReceivedRequest struct {
	Header  Header
	Request BrokerRequest
}

// RequestReceiver owns a server's request-only receive phase, not replies,
// channels or dispatch. All methods require one serialized caller. Any receive
// error is terminal and closes the raw transport without TLS close_notify.
type RequestReceiver struct {
	owner *readyOwnership
	last  uint64
}

// NewRequestReceiver consumes an unmodified server stream minted by Establish.
// Copies share a one-use token; callers must relinquish all stream aliases.
// Rejection does not close or alter the stream (nor revive a consumed alias).
// No endpoint is enabled.
func NewRequestReceiver(stream *ReadyStream) (*RequestReceiver, error) {
	if stream == nil || stream.owner == nil {
		return nil, ErrRequest
	}
	o := stream.owner
	if o.taken || !o.server || stream.Conn != o.conn || stream.Decoder != o.decoder ||
		stream.Agreement != o.agreement || stream.NextSequence != 2 ||
		o.decoder.failed || o.decoder.seq.last != 2 {
		return nil, ErrRequest
	}
	o.taken = true
	*stream = ReadyStream{}
	return &RequestReceiver{owner: o}, nil
}

func (r *RequestReceiver) Close() error {
	if r == nil || r.owner == nil {
		return nil
	}
	o := r.owner
	r.owner = nil
	o.decoder.failed = true
	return o.raw.Close()
}

// Next reads exactly one request without read-ahead, retaining the hello
// decoder's continuous sequence. IDs must strictly increase (gaps allowed).
// The earliest of context deadline, five-second cap and grant expiry bounds IO.
// Current binding/contract are taken only from Establish, never request fields.
// A successful receive does not execute work or guarantee continuing authority.
func (r *RequestReceiver) Next(parent context.Context, grant RequestGrant) (out *ReceivedRequest, result error) {
	if r == nil || r.owner == nil {
		return nil, ErrFailed
	}
	o := r.owner
	deadline := time.Now().Add(RequestTimeout)
	if grant.Expires.IsZero() || grant.Policy.Binding != o.binding || grant.Policy.Contract != o.agreement ||
		!nonzero(grant.Policy.Target[:]) || grant.Policy.Allowed == 0 || grant.Policy.Allowed&^AllOperations != 0 {
		r.Close()
		return nil, ErrRequest
	}
	if grant.Expires.Before(deadline) {
		deadline = grant.Expires
	}
	ctx, cancel := context.WithDeadline(parent, deadline)
	defer cancel()
	deadline, _ = ctx.Deadline()
	defer func() {
		if ctx.Err() != nil {
			result = ctx.Err()
		} else if !time.Now().Before(deadline) {
			result = context.DeadlineExceeded
		}
		if result != nil {
			out = nil
			r.Close()
		}
	}()
	callbackDone := make(chan struct{})
	stop := context.AfterFunc(ctx, func() { o.raw.Close(); close(callbackDone) })
	disarmed := false
	disarm := func() {
		if !disarmed {
			disarmed = true
			if !stop() {
				<-callbackDone
			}
		}
	}
	defer disarm() // join before the final deadline check and successful handoff
	if ctx.Err() != nil {
		return nil, ctx.Err()
	}
	err := o.conn.SetReadDeadline(deadline)
	if err != nil {
		return nil, ErrRequest
	}
	frame, err := o.decoder.readFrame(func(h Header) error {
		if CheckRequestHeader(h) != nil || h.Request <= r.last {
			return ErrRequest
		}
		return nil
	})
	if err != nil {
		// A clean EOF between requests is a routine client disconnect,
		// not an invalid request — propagate it so the serve loop can
		// end quietly. Protocol faults (bad headers, replays, truncation)
		// stay ErrRequest.
		if errors.Is(err, io.EOF) {
			return nil, err
		}
		return nil, ErrRequest
	}
	request, err := DecodeRequestFrame(frame.Header, frame.Payload)
	if err != nil || request.Check(grant.Policy) != nil {
		return nil, ErrRequest
	}
	err = o.conn.SetReadDeadline(time.Time{})
	if err != nil {
		return nil, ErrRequest
	}
	disarm()
	r.last = frame.Request
	return &ReceivedRequest{Header: frame.Header, Request: request}, nil
}
