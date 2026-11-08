package vmwire

import (
	"context"
	"math"
	"time"
)

// ControlServer owns a serialized control-only receive/reply stream. It admits
// one create/destroy/diff request at a time, with no queue or read-ahead. Callers
// must serialize methods and relinquish every ready-stream alias. No endpoint,
// execution dispatcher, lease cleanup or channel/credit owner is enabled.
type ControlServer struct {
	receiver *RequestReceiver
	sequence uint64
	pending  *ReplyExpectation
	expires  time.Time
	accepted bool
}

func NewControlServer(stream *ReadyStream) (*ControlServer, error) {
	r, err := NewRequestReceiver(stream)
	if err != nil {
		return nil, err
	}
	return &ControlServer{receiver: r, sequence: 2}, nil
}

func (s *ControlServer) Close() error {
	if s == nil || s.receiver == nil {
		return nil
	}
	r := s.receiver
	s.receiver, s.pending = nil, nil
	return r.Close()
}

// Next receives one authorized-by-snapshot control request and retains immutable
// local reply association/budgets/expiry. It cannot receive another until a full
// completed reply commits. Exec is rejected before handoff because no channel
// credit/EOF/drain owner exists. Any error, including misuse, is terminal.
func (s *ControlServer) Next(ctx context.Context, grant ExchangeGrant) (out *ReceivedRequest, result error) {
	if s == nil || s.receiver == nil || s.receiver.owner == nil {
		return nil, ErrFailed
	}
	defer func() {
		if result != nil {
			out = nil
			s.Close()
		}
	}()
	if s.pending != nil || s.sequence == 0 || s.receiver.last == math.MaxUint64 ||
		s.receiver.owner.decoder.seq.last == math.MaxUint64 || grant.MaxFiles > MaxDiffFiles || grant.MaxBytes > math.MaxInt64 {
		return nil, ErrExchange
	}
	r, err := s.receiver.Next(ctx, grant.RequestGrant)
	if err != nil {
		return nil, err
	}
	if r.Request.Operation == ExecSandbox {
		return nil, ErrExchange
	}
	if ctx.Err() != nil {
		return nil, ctx.Err()
	}
	if !time.Now().Before(grant.Expires) {
		return nil, context.DeadlineExceeded
	}
	s.pending = &ReplyExpectation{Binding: grant.Policy.Binding, Target: grant.Policy.Target, Operation: r.Request.Operation,
		Request: r.Header.Request, MaxFiles: grant.MaxFiles, MaxBytes: grant.MaxBytes}
	s.expires, s.accepted = grant.Expires, false
	return r, nil
}

// Send binds a reply to the outstanding request. Accepted may commit once;
// completed may commit directly or after accepted. A nil error means all bytes
// committed, not that operation/cleanup claims were independently established.
// The trusted lifecycle owner must establish postconditions before calling Send.
//
// Each send is bounded by the original request grant's expiry, caller context
// and five seconds; the caller cannot extend the grant during reply emission.
// Cancellation/partial failure closes raw IO, never retries, and never clears an
// outstanding operation as remotely completed. A full completed write permits
// the next request; it does not authorize host Apply or prove resources freed.
func (s *ControlServer) Send(parent context.Context, reply BrokerReply) (result error) {
	if s == nil || s.receiver == nil || s.receiver.owner == nil {
		return ErrFailed
	}
	defer func() {
		if result != nil {
			s.Close()
		}
	}()
	if s.pending == nil || s.sequence == 0 || (reply.Phase == ReplyAccepted && (s.accepted || s.sequence == math.MaxUint64)) {
		return ErrExchange
	}
	payload, err := reply.MarshalBinary()
	if err != nil {
		return ErrExchange
	}
	header := Header{Kind: Reply, Length: ReplySize, Request: s.pending.Request, Sequence: s.sequence}
	_, err = DecodeReplyFrame(header, payload, *s.pending)
	if err != nil {
		return ErrExchange
	}
	encoded, err := EncodeHeader(header)
	if err != nil {
		return ErrExchange
	}
	deadline := time.Now().Add(ExchangeTimeout)
	if s.expires.Before(deadline) {
		deadline = s.expires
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
	o := s.receiver.owner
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
		return ctx.Err()
	}
	/* No SetWriteDeadline on o.conn: a deadline firing mid-record emits a
	 * partial ciphertext and poisons the conn permanently; the ctx AfterFunc
	 * (o.raw.Close) already bounds the write. */
	err = writeControl(o.conn, append(encoded[:], payload...))
	if err != nil {
		return ErrExchange
	}
	disarm()
	s.sequence++
	if reply.Phase == ReplyCompleted {
		s.pending = nil
		s.expires = time.Time{}
	} else {
		s.accepted = true
	}
	return nil
}
