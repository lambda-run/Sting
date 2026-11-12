package vmwire

import (
	"context"
	"errors"
	"io"
	"time"
)

// ReceivedRequest2 privately owns canonical bytes and a whole-operation reference.
// Permitted is a time-bounded policy result, NOT acceptance or dispatch authority.
type ReceivedRequest2 struct {
	header    Header
	reference RequestReference2
	payload   []byte
	permitted bool
}

func (r *ReceivedRequest2) Header() Header {
	if r == nil {
		return Header{}
	}
	return r.header
}
func (r *ReceivedRequest2) Reference() RequestReference2 {
	if r == nil {
		return RequestReference2{}
	}
	return r.reference
}
func (r *ReceivedRequest2) Permitted() bool { return r != nil && r.permitted }

// Request returns independent mutable metadata/strings; mutation cannot change
// the canonical operation/reference. Refusal exposes no decoded operation.
func (r *ReceivedRequest2) Request() (BrokerRequest2, error) {
	if !r.Permitted() {
		return BrokerRequest2{}, ErrRequest
	}
	return DecodeRequest2(r.payload)
}

// RequestReceiver2 exclusively owns a fresh server ChannelSession2 in a request-
// only phase. One serialized caller; copies/defaults cannot consume or close it.
// No raw I/O, ledger, admission reply, credit or dispatcher escapes this owner.
type RequestReceiver2 struct {
	self    *RequestReceiver2
	session *ChannelSession2
	last    uint64 // EVERY syntactically admitted wire header, including policy refusals
}

func NewRequestReceiver2(s *ChannelSession2) (*RequestReceiver2, error) {
	if !s.live() || !s.owner.server || s.owner.decoder.decoder.failed || s.owner.decoder.decoder.seq.last != 2 {
		return nil, ErrRequest
	}
	u, err := s.Usage()
	if err != nil || u != (AdmissionUsage{}) {
		return nil, ErrRequest
	}
	// Move rather than retain the caller-visible session handle. All aliases to
	// that handle become invalid; private ready aliases remain relinquished.
	owned := &ChannelSession2{owner: s.owner, admission: s.admission, sequence: s.sequence}
	owned.self = owned
	r := &RequestReceiver2{session: owned}
	r.self = r
	*s = ChannelSession2{}
	return r, nil
}

func (r *RequestReceiver2) owned() bool { return r != nil && r.self == r }
func (r *RequestReceiver2) Close() error {
	if !r.owned() {
		return ErrFailed
	}
	if r.session == nil {
		return nil
	}
	s := r.session
	r.session = nil
	return s.Close()
}

// Next reads exactly one v2 request, consuming its ID before payload allocation.
// A valid same-binding request denied by current policy returns a non-permitted
// receipt with its exact reference and leaves transport live. Syntax/binding/
// replay/I/O/expiry errors are terminal. No reply or ledger reservation occurs.
// Allowed=0 is a valid deny-all policy, not an invalid configuration.
func (r *RequestReceiver2) Next(parent context.Context, grant RequestGrant) (out *ReceivedRequest2, result error) {
	if !r.owned() || r.session == nil {
		return nil, ErrFailed
	}
	s := r.session
	o := s.owner
	if parent == nil || grant.Expires.IsZero() || grant.Policy.Binding != o.binding || grant.Policy.Contract != o.agreement.Contract ||
		!nonzero(grant.Policy.Target[:]) || grant.Policy.Allowed&^AllOperations != 0 {
		r.Close()
		return nil, ErrRequest
	}
	deadline := time.Now().Add(RequestTimeout)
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
	defer disarm() // joins cancellation BEFORE final time check/publication
	if ctx.Err() != nil {
		return nil, ctx.Err()
	}
	o.reader.setDeadline(deadline)
	frame, err := o.decoder.decoder.readFrameVersion(DecodeHeader2, func(h Header) error {
		if CheckRequestHeader2(h) != nil || h.Request <= r.last {
			return ErrRequest
		}
		r.last = h.Request // distinct from ledger LastRequest, even when policy refuses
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
	request, err := DecodeRequestFrame2(frame.Header, frame.Payload)
	if err != nil || request.Operation.Binding != o.binding {
		return nil, ErrRequest
	}
	ref, err := ReferenceRequest2(frame.Payload)
	if err != nil {
		return nil, ErrRequest
	}
	permitted := request.Check(grant.Policy, frame.Request, o.agreement.ChannelBudget) == nil
	o.reader.setDeadline(time.Time{})
	disarm()
	return &ReceivedRequest2{header: frame.Header, reference: ref, payload: frame.Payload, permitted: permitted}, nil
}
