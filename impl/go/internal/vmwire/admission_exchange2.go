package vmwire

import (
	"context"
	"fmt"
	"math"
	"time"
)

// AdmissionServer2 serializes one request and its exact accept/refuse response.
// A fully written accept is only a local transport commit, not peer processing,
// operation completion or resource cleanup. No data/credit/dispatch is enabled.
type AdmissionServer2 struct {
	self     *AdmissionServer2
	receiver *RequestReceiver2
	sequence uint64
	pending  *ReceivedRequest2
	expires  time.Time
	records  []ServerAdmissionRecord2
}

func NewAdmissionServer2(s *ChannelSession2) (*AdmissionServer2, error) {
	r, err := NewRequestReceiver2(s)
	if err != nil {
		return nil, ErrExchange
	}
	a := &AdmissionServer2{receiver: r, sequence: r.session.sequence}
	a.self = a
	return a, nil
}

func (s *AdmissionServer2) owned() bool { return s != nil && s.self == s }

func (s *AdmissionServer2) Close() error {
	if !s.owned() {
		return ErrFailed
	}
	if s.receiver == nil {
		return nil
	}
	r := s.receiver
	s.receiver, s.pending = nil, nil
	return r.Close()
}

// TakeSession relinquishes an idle server exchange for a later owning phase.
// A retained outstanding receipt forbids transfer; no data/dispatch authority is
// implied by this handoff.
func (s *AdmissionServer2) TakeSession() (*ChannelSession2, error) {
	if !s.owned() || s.receiver == nil || s.pending != nil {
		return nil, ErrFailed
	}
	r := s.receiver
	s.receiver, s.pending, s.expires = nil, nil, time.Time{}
	session := r.session
	r.session = nil
	return session, nil
}

// Next retains one immutable receipt until Respond commits. No second request
// can be read ahead while its admission outcome is outstanding.
func (s *AdmissionServer2) Next(ctx context.Context, grant RequestGrant) (out *ReceivedRequest2, result error) {
	if !s.owned() || s.receiver == nil {
		return nil, ErrFailed
	}
	defer func() {
		if result != nil {
			out = nil
			s.Close()
		}
	}()
	if s.pending != nil || s.sequence == 0 || s.receiver.session.owner.decoder.decoder.seq.last == math.MaxUint64 {
		return nil, ErrExchange
	}
	r, err := s.receiver.Next(ctx, grant)
	if err != nil {
		return nil, err
	}
	s.pending, s.expires = r, grant.Expires
	return r, nil
}

// Respond sends acceptance only for a policy-permitted receipt. Exec reservation
// is atomic before acceptance; ordinary capacity/ID refusal sends an exact refuse
// reply without poisoning existing plans. The returned decision is the committed
// local decision, not independently established remote processing.
func (s *AdmissionServer2) Respond(parent context.Context, accept bool) (decision AdmissionDecision2, result error) {
	if !s.owned() || s.receiver == nil {
		return 0, ErrFailed
	}
	defer func() {
		if result != nil {
			decision = 0
			s.Close()
		}
	}()
	if parent == nil || s.pending == nil || s.sequence == 0 || accept && !s.pending.Permitted() {
		return 0, ErrExchange
	}
	r := s.pending
	decision = AdmissionRefuse2
	var lanes []WindowChannel
	if accept {
		decision = AdmissionAccept2
		op, err := r.Request()
		if err != nil {
			return 0, ErrExchange
		}
		if op.Operation.Operation == ExecSandbox {
			key := ChannelKey{Binding: op.Operation.Binding, Target: op.Operation.Target, Request: op.Request}
			lanes, err = op.Plan.LocalChannels(key, s.receiver.session.owner.agreement.ChannelBudget, true)
			if err != nil {
				return 0, ErrExchange
			}
			// A well-formed current request can still exhaust shared lifetime
			// capacity/IDs. Refuse it without disturbing already admitted work.
			if s.receiver.session.Reserve(key, lanes) != nil {
				decision = AdmissionRefuse2
			}
		}
	}
	reply := AdmissionReply2{Reference: r.reference, Decision: decision}
	payload, err := reply.Encode()
	if err != nil {
		return 0, ErrExchange
	}
	header, err := EncodeHeader2(Header{Kind: Reply, Length: AdmissionReplySize2, Request: r.reference.Key.Request, Sequence: s.sequence})
	if err != nil {
		return 0, ErrExchange
	}
	_, err = DecodeAdmissionReplyFrame2(Header{Kind: Reply, Length: AdmissionReplySize2, Request: r.reference.Key.Request, Sequence: s.sequence}, payload[:], r.reference)
	if err != nil {
		return 0, ErrExchange
	}
	o := s.receiver.session.owner
	/* Bound the reply send by the operation's grant expiry, not a fixed
	 * emission fence: the client may legitimately take longer than
	 * ExchangeTimeout to drain it under backpressure, and o.raw.Close()
	 * firing mid-write emits a partial record that poisons the conn. */
	deadline := s.expires
	ctx := parent
	cancel := context.CancelFunc(func() {})
	if !deadline.IsZero() {
		ctx, cancel = context.WithDeadline(parent, deadline)
	} else if dl, ok := parent.Deadline(); ok {
		deadline = dl
	}
	defer cancel()
	defer func() {
		if ctx.Err() != nil {
			result = ctx.Err()
		} else if !deadline.IsZero() && !time.Now().Before(deadline) {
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
		return 0, ctx.Err()
	}
	if o.sendControlSync(ctx, append(header[:], payload[:]...)) != nil {
		return 0, ErrExchange
	}
	disarm()
	s.sequence++
	s.receiver.session.sequence = s.sequence
	// The agreement exists only after the whole reply wrote: the immutable
	// record binds the receipt reference and committed decision.
	rec := ServerAdmissionRecord2{Request: r.reference.Key.Request, Reference: r.reference, Decision: decision}
	if decision == AdmissionAccept2 {
		rec.agreement = newAgreement2(r.reference, lanes)
	}
	s.records = append(s.records, rec)
	s.pending, s.expires = nil, time.Time{}
	return decision, nil
}

// Agreement returns the immutable agreement of the last accepted admission,
// or nil when no admission has been accepted yet.
func (s *AdmissionServer2) Agreement() *AdmissionAgreement2 {
	if !s.owned() {
		return nil
	}
	for i := len(s.records) - 1; i >= 0; i-- {
		if s.records[i].agreement != nil {
			return s.records[i].agreement
		}
	}
	return nil
}

// Records returns an independent snapshot of every committed admission
// record in wire request order, including consumed policy refusals.
func (s *AdmissionServer2) Records() []ServerAdmissionRecord2 {
	if !s.owned() {
		return nil
	}
	return append([]ServerAdmissionRecord2(nil), s.records...)
}

// AdmissionClient2 owns one serialized client admission stream. It retains the
// private ledger for accepted exec plans but exposes no byte/dispatch transition.
type AdmissionClient2 struct {
	self               *AdmissionClient2
	session            *ChannelSession2
	sequence           uint64
	last               uint64
	maxFiles, maxBytes uint64
	outstanding        []ClientAdmissionRecord2
}

func NewAdmissionClient2(s *ChannelSession2) (*AdmissionClient2, error) {
	if !s.live() || s.owner.server || s.owner.decoder.decoder.failed || s.owner.decoder.decoder.seq.last != 1 || s.sequence != 3 {
		return nil, ErrExchange
	}
	u, err := s.Usage()
	if err != nil || u != (AdmissionUsage{}) {
		return nil, ErrExchange
	}
	owned := &ChannelSession2{owner: s.owner, admission: s.admission, sequence: s.sequence}
	owned.self = owned
	c := &AdmissionClient2{session: owned, sequence: s.sequence}
	c.self = c
	*s = ChannelSession2{}
	return c, nil
}

func (c *AdmissionClient2) owned() bool { return c != nil && c.self == c }

func (c *AdmissionClient2) Close() error {
	if !c.owned() {
		return ErrFailed
	}
	if c.session == nil {
		return nil
	}
	s := c.session
	c.session = nil
	return s.Close()
}

// Live reports whether the exchange still owns a live, idle session — the
// state a warm pool may hand to the next serialized operation. An accepted
// exec's TakeSession, a protocol fence, a dead transport or unread input
// all end it; a completed non-exec exchange leaves none.
func (c *AdmissionClient2) Live() bool {
	if !c.owned() || c.session == nil || !c.session.live() {
		return false
	}
	o := c.session.owner
	if o.server || o.reader == nil || o.reader.streamErr() != nil ||
		o.decoder.decoder.failed || o.writerErr() != nil ||
		len(o.reader.ch) > 0 || o.reader.hasHead() {
		return false
	}
	o.pend.Lock()
	pend := len(o.pendv)
	o.pend.Unlock()
	u, err := c.session.Usage()
	return pend == 0 && err == nil && u == (AdmissionUsage{})
}

// TakeSession relinquishes the accepted exchange for a later owning phase such
// as byte/drain transport. It does not grant data, dispatch or resource authority;
// the caller must reconstruct policy/lease ownership separately.
func (c *AdmissionClient2) TakeSession() (*ChannelSession2, error) {
	if !c.owned() || c.session == nil {
		return nil, ErrFailed
	}
	s := c.session
	c.session = nil
	return s, nil
}

// Admit performs one whole request/reference-reply exchange. Exec plan directions
// are TLS-client-relative. Refusal consumes the request ID but reserves no local
// capacity. Acceptance reserves locally only after exact reference verification;
// it still does not authorize dispatch or prove remote resource postconditions.
func (c *AdmissionClient2) Admit(parent context.Context, grant RequestGrant, operation BrokerRequest, channels []WindowChannel) (decision AdmissionDecision2, result error) {
	if !c.owned() || c.session == nil {
		return 0, ErrFailed
	}
	defer func() {
		if result != nil {
			decision = 0
			c.Close()
		}
	}()
	o := c.session.owner
	if parent == nil || grant.Expires.IsZero() || grant.Policy.Binding != o.binding || grant.Policy.Contract != o.agreement.Contract ||
		!nonzero(grant.Policy.Target[:8]) || grant.Policy.Allowed&^AllOperations != 0 || c.last == math.MaxUint64 || c.sequence == 0 {
		return 0, ErrExchange
	}
	id := c.last + 1
	r := BrokerRequest2{Request: id, Operation: operation}
	if operation.Operation == ExecSandbox {
		var err error
		r.Plan, err = NewChannelPlan2(ChannelKey{Binding: operation.Binding, Target: operation.Target, Request: id}, channels)
		if err != nil {
			return 0, ErrExchange
		}
	} else if len(channels) != 0 {
		return 0, ErrExchange
	}
	if e := r.Check(grant.Policy, id, o.agreement.ChannelBudget); e != nil {
		return 0, fmt.Errorf("admit: check: %w", e)
	}
	payload, err := r.Encode()
	if err != nil {
		return 0, fmt.Errorf("admit: encode: %w", err)
	}
	ref, err := ReferenceRequest2(payload)
	if err != nil {
		return 0, ErrExchange
	}
	header, err := EncodeHeader2(Header{Kind: Request, Length: uint32(len(payload)), Request: id, Sequence: c.sequence})
	if err != nil {
		return 0, ErrExchange
	}
	/* Bound the request send by the operation's grant expiry, not a fixed
	 * emission fence: a stalled write under backpressure must not have
	 * o.raw.Close() fire mid-record and emit a partial frame. */
	deadline := grant.Expires
	ctx := parent
	cancel := context.CancelFunc(func() {})
	if !deadline.IsZero() {
		ctx, cancel = context.WithDeadline(parent, deadline)
	} else if dl, ok := parent.Deadline(); ok {
		deadline = dl
	}
	defer cancel()
	defer func() {
		if ctx.Err() != nil {
			result = ctx.Err()
		} else if !deadline.IsZero() && !time.Now().Before(deadline) {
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
		return 0, ctx.Err()
	}
	o.reader.setDeadline(deadline)
	if o.sendControlSync(ctx, append(header[:], payload...)) != nil {
		return 0, ErrExchange
	}
	c.last, c.sequence = id, c.sequence+1
	c.session.sequence = c.sequence
	frame, err := o.decoder.decoder.readFrameVersion(DecodeHeader2, func(h Header) error {
		if CheckAdmissionReplyHeader2(h) != nil || h.Request != id {
			return ErrExchange
		}
		return nil
	})
	if err != nil {
		return 0, fmt.Errorf("admit: rframe: %w", err)
	}
	reply, err := DecodeAdmissionReplyFrame2(frame.Header, frame.Payload, ref)
	if err != nil {
		return 0, fmt.Errorf("admit: replydecode: %w", err)
	}
	var lanes []WindowChannel
	if reply.Decision == AdmissionAccept2 && operation.Operation == ExecSandbox {
		var err error
		lanes, err = r.Plan.LocalChannels(ref.Key, o.agreement.ChannelBudget, false)
		if err != nil || c.session.Reserve(ref.Key, lanes) != nil {
			return 0, ErrExchange
		}
	}
	o.reader.setDeadline(time.Time{})
	disarm()
	// The reply is fully read and verified before the record publishes:
	// the outstanding registry binds each committed request to its exact
	// reference and reply decision, so a replayed reply can never bind.
	rec := ClientAdmissionRecord2{Request: id, Reference: ref, Decision: reply.Decision}
	if reply.Decision == AdmissionAccept2 {
		rec.agreement = newAgreement2(ref, lanes)
	}
	c.outstanding = append(c.outstanding, rec)
	return reply.Decision, nil
}

// Agreement returns the immutable agreement of the last accepted admission,
// or nil when no admission has been accepted yet.
func (c *AdmissionClient2) Agreement() *AdmissionAgreement2 {
	if !c.owned() {
		return nil
	}
	for i := len(c.outstanding) - 1; i >= 0; i-- {
		if c.outstanding[i].agreement != nil {
			return c.outstanding[i].agreement
		}
	}
	return nil
}

// Outstanding returns an independent snapshot of the client's
// outstanding-admission/reply replay registry: every committed wire request
// with its exact reference and reply decision, in request-ID order.
func (c *AdmissionClient2) Outstanding() []ClientAdmissionRecord2 {
	if !c.owned() {
		return nil
	}
	return append([]ClientAdmissionRecord2(nil), c.outstanding...)
}

// Reply sends one bounded completed reply on the exchange's retained session
// for the last accepted admission. Non-exec replies go through this method:
// the exchange keeps the session so the next serialized request proceeds.
// Binding, target and operation must match the agreement's immutable
// association and Phase must be Completed; bounded by the retained grant
// expiry, caller context and five seconds, committing the sequence only
// after the whole header+payload write. A committed reply is a claim, not
// remote processing or cleanup proof.
func (s *AdmissionServer2) Reply(parent context.Context, reply BrokerReply) (result error) {
	if !s.owned() || s.receiver == nil {
		return ErrFailed
	}
	defer func() {
		if result != nil {
			s.Close()
		}
	}()
	agreement := s.Agreement()
	if parent == nil || s.sequence == 0 || agreement == nil || reply.Phase != ReplyCompleted ||
		reply.Binding != agreement.key.Binding || reply.Target != agreement.key.Target ||
		reply.Operation != agreement.operation {
		return ErrExchange
	}
	payload, err := reply.MarshalBinary()
	if err != nil {
		return ErrExchange
	}
	header, err := EncodeHeader2(Header{Kind: Reply, Length: ReplySize,
		Request: agreement.key.Request, Sequence: s.sequence})
	if err != nil {
		return ErrExchange
	}
	o := s.receiver.session.owner
	/* Bound the reply send by the operation's grant expiry, not a fixed
	 * emission fence: the client may legitimately take longer than
	 * ExchangeTimeout to drain it under backpressure, and o.raw.Close()
	 * firing mid-write emits a partial record that poisons the conn. */
	deadline := s.expires
	ctx := parent
	cancel := context.CancelFunc(func() {})
	if !deadline.IsZero() {
		ctx, cancel = context.WithDeadline(parent, deadline)
	} else if dl, ok := parent.Deadline(); ok {
		deadline = dl
	}
	defer cancel()
	defer func() {
		if ctx.Err() != nil {
			result = ctx.Err()
		} else if !deadline.IsZero() && !time.Now().Before(deadline) {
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
		return ctx.Err()
	}
	err = o.sendControlSync(ctx, append(header[:], payload...))
	if err != nil {
		return ErrExchange
	}
	disarm()
	s.sequence++
	s.receiver.session.sequence = s.sequence
	return nil
}

// ReceiveReply reads one bounded completed reply on the client's retained
// session for the last accepted admission. Non-exec replies arrive through
// this method; the exchange keeps the session so the next serialized request
// proceeds. The whole association — kind, request, binding, target,
// operation and Completed phase — is verified before delivery; any other
// frame, mismatch, truncation or failed read fences the exchange.
func (c *AdmissionClient2) ReceiveReply(parent context.Context) (reply BrokerReply, result error) {
	if !c.owned() || c.session == nil {
		return BrokerReply{}, ErrFailed
	}
	defer func() {
		if result != nil {
			c.Close()
		}
	}()
	agreement := c.Agreement()
	if parent == nil || agreement == nil || c.sequence == 0 {
		return BrokerReply{}, ErrExchange
	}
	o := c.session.owner
	deadline := time.Now().Add(ExchangeTimeout)
	ctx, cancel := context.WithDeadline(parent, deadline)
	defer cancel()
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
	o.reader.setDeadline(deadline)
	frame, err := o.decoder.decoder.readFrameVersion(DecodeHeader2, func(h Header) error {
		if h.Kind != Reply || h.Request != agreement.key.Request {
			return ErrExchange
		}
		return nil
	})
	disarm()
	if ctx.Err() != nil {
		return BrokerReply{}, ctx.Err()
	}
	if err != nil {
		return BrokerReply{}, ErrExchange
	}
	expect := ReplyExpectation{Binding: agreement.key.Binding, Target: agreement.key.Target,
		Operation: agreement.operation, Request: agreement.key.Request,
		MaxFiles: MaxDiffFiles, MaxBytes: math.MaxInt64}
	reply, err = DecodeReplyFrame(frame.Header, frame.Payload, expect)
	if err != nil || reply.Phase != ReplyCompleted {
		return BrokerReply{}, ErrExchange
	}
	o.reader.setDeadline(time.Time{})
	return reply, nil
}
