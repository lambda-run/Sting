package vmwire

import (
	"context"
	"errors"
	"io"
	"math"
	"time"
)

const ExchangeTimeout = 5 * time.Second

var ErrExchange = errors.New("vmwire: invalid or unsupported control exchange")

// ExchangeGrant is a locally owned, current expected-target grant and explicit
// result budgets. It is not reconstructed from reply fields. Expiry bounds this
// call only; dynamic revocation, idle leases and resource cleanup remain external.
type ExchangeGrant struct {
	RequestGrant
	MaxFiles, MaxBytes uint64
}

// ControlExchange owns one serialized client control-only request/reply stream.
// It has no queue, workers, channels or endpoint. Relinquish all stream aliases;
// serialize Call/Close and use Call's context to interrupt in-flight IO.
type ControlExchange struct {
	owner          *readyOwnership
	last, sequence uint64
}

func NewControlExchange(stream *ReadyStream) (*ControlExchange, error) {
	if stream == nil || stream.owner == nil {
		return nil, ErrExchange
	}
	o := stream.owner
	if o.taken || o.server || stream.Conn != o.conn || stream.Decoder != o.decoder ||
		stream.Agreement != o.agreement || stream.NextSequence != 3 || o.decoder.failed || o.decoder.seq.last != 1 {
		return nil, ErrExchange
	}
	o.taken = true
	*stream = ReadyStream{}
	return &ControlExchange{owner: o, sequence: 3}, nil
}

func (c *ControlExchange) Close() error {
	if c == nil || c.owner == nil {
		return nil
	}
	o := c.owner
	c.owner = nil
	o.decoder.failed = true
	return o.raw.Close()
}

func writeControl(w io.Writer, p []byte) error {
	for len(p) > 0 {
		n, err := w.Write(p)
		if err != nil {
			return ErrExchange
		}
		if n <= 0 || n > len(p) {
			return ErrExchange
		}
		p = p[n:]
	}
	return nil
}

// Call validates a trusted grant before writing, assigns a strictly increasing
// request ID, fully commits one request and consumes at most one accepted plus
// one completed reply. No accepted result escapes as completion. Direct terminal
// rejection/failure is allowed; these are returned claims with nil Go error.
// Any local/transport/protocol/time failure is terminal, closes raw IO and returns
// no result. There is no implicit retry after an ambiguous/partial write.
//
// Only create/destroy/diff are supported: exec requires a channel/credit/drain
// owner and is refused before writing. The earliest of context, grant expiry and
// a five-second whole-call cap bounds writes and reads together. No endpoint,
// actual operation dispatch, cleanup guarantee or host Apply is enabled.
func (c *ControlExchange) Call(parent context.Context, grant ExchangeGrant, request BrokerRequest) (out *BrokerReply, result error) {
	if c == nil || c.owner == nil {
		return nil, ErrFailed
	}
	o := c.owner
	defer func() {
		if result != nil {
			out = nil
			c.Close()
		}
	}()
	if grant.Expires.IsZero() || grant.Policy.Binding != o.binding || grant.Policy.Contract != o.agreement ||
		grant.MaxFiles > MaxDiffFiles || grant.MaxBytes > math.MaxInt64 || request.Operation == ExecSandbox ||
		request.Check(grant.Policy) != nil || c.last == math.MaxUint64 || c.sequence == 0 || o.decoder.seq.last == math.MaxUint64 {
		return nil, ErrExchange
	}
	deadline := time.Now().Add(ExchangeTimeout)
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
	defer disarm()
	if ctx.Err() != nil {
		return nil, ctx.Err()
	}
	err := o.conn.SetDeadline(deadline)
	if err != nil {
		return nil, ErrExchange
	}
	payload, err := request.MarshalBinary()
	if err != nil {
		return nil, ErrExchange
	}
	id := c.last + 1
	header, err := EncodeHeader(Header{Kind: Request, Length: uint32(len(payload)), Request: id, Sequence: c.sequence})
	if err != nil {
		return nil, ErrExchange
	}
	err = writeControl(o.conn, append(header[:], payload...))
	if err != nil {
		return nil, ErrExchange
	}
	// IDs/sequences are committed only after a full write. Any earlier failure
	// already fences the transport, so neither can ever be retried/reset.
	c.last = id
	c.sequence++
	expected := ReplyExpectation{Binding: o.binding, Target: grant.Policy.Target, Operation: request.Operation,
		Request: id, MaxFiles: grant.MaxFiles, MaxBytes: grant.MaxBytes}
	accepted := false
	for {
		frame, err := o.decoder.readFrame(func(h Header) error {
			if CheckReplyHeader(h) != nil || h.Request != id {
				return ErrExchange
			}
			return nil
		})
		if err != nil {
			return nil, ErrExchange
		}
		reply, err := DecodeReplyFrame(frame.Header, frame.Payload, expected)
		if err != nil {
			return nil, ErrExchange
		}
		if reply.Phase == ReplyAccepted {
			if accepted {
				return nil, ErrExchange
			}
			accepted = true
			continue
		}
		err = o.conn.SetDeadline(time.Time{})
		if err != nil {
			return nil, ErrExchange
		}
		disarm()
		return &reply, nil
	}
}
