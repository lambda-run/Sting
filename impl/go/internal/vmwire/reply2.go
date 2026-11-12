package vmwire

import (
	"context"
	"time"
)

// ReplyServer2 owns one bounded v2 completion-reply send for one admitted
// operation. For exec it consumes the settled channel-data owner (whose
// whole-plan settlement is independently required evidence); for non-exec it
// consumes the bound session handed off after dispatch postconditions. The
// reply binds the agreement's exact request association — binding, target,
// request ID and operation — never peer-derived fields. A full write commits
// the outgoing sequence and is a claim, not remote processing or cleanup
// proof; exec dispatch remains separately required. One serialized caller.
type ReplyServer2 struct {
	self      *ReplyServer2
	data      *ChannelData2    // set for the exec path, consumed
	session   *ChannelSession2 // set for the non-exec path
	key       ChannelKey
	operation Operation
	expires   time.Time
	sent      bool
}

func (s *ReplyServer2) owned() bool { return s != nil && s.self == s }
func (s *ReplyServer2) live() bool {
	return s.owned() && (s.data != nil && s.data.live() || s.session != nil && s.session.live())
}

// NewReplyServer2 consumes the settled channel-data owner of an admitted exec
// request. The owner must have whole-plan settlement evidence — completion
// waits for all required channel settlement, not a local write or process
// exit alone. expires is the admission grant's deadline, still binding.
func NewReplyServer2(d *ChannelData2, agreement *AdmissionAgreement2, expires time.Time) (*ReplyServer2, error) {
	if !d.live() || agreement == nil || agreement.key != d.key || !d.ChannelsSettled() ||
		agreement.operation != ExecSandbox || (!expires.IsZero() && !time.Now().Before(expires)) {
		return nil, ErrExchange
	}
	s := &ReplyServer2{data: d, key: d.key, operation: agreement.operation, expires: expires}
	s.self = s
	return s, nil
}

// NewReplyServer2Session consumes the bound session handed off after a
// non-exec admission once dispatch postconditions are established. The
// agreement must be a non-exec operation; exec replies go through the
// channel-data owner path.
func NewReplyServer2Session(session *ChannelSession2, agreement *AdmissionAgreement2, expires time.Time) (*ReplyServer2, error) {
	if !session.live() || agreement == nil || agreement.operation == ExecSandbox ||
		agreement.operation < CreateSandbox || agreement.operation > ManageEnv ||
		(!expires.IsZero() && !time.Now().Before(expires)) {
		return nil, ErrExchange
	}
	s := &ReplyServer2{session: session, key: agreement.key, operation: agreement.operation, expires: expires}
	s.self = s
	return s, nil
}

// Close fences the owner and the raw transport: it acknowledges no remote
// cancellation, completion or resource cleanup.
func (s *ReplyServer2) Close() error {
	if !s.owned() {
		return ErrFailed
	}
	if s.data != nil {
		return s.data.Close()
	}
	if s.session != nil {
		return s.session.Close()
	}
	return nil
}

// TakeSession relinquishes a fresh session handle for the next serialized
// request, valid only after the completion reply committed on the non-exec
// path; a consumed data owner relinquishes nothing (its plan was single-use
// and the transport continues with the same session handle already held).
// The reply itself is still not remote-processing acknowledgement.
func (s *ReplyServer2) TakeSession() (*ChannelSession2, error) {
	if !s.owned() || !s.sent || s.data != nil || !s.session.live() {
		return nil, ErrExchange
	}
	owned := &ChannelSession2{owner: s.session.owner, admission: s.session.admission, sequence: s.session.sequence}
	owned.self = owned
	*s.session = ChannelSession2{}
	s.session = nil
	return owned, nil
}

// Send writes one completed reply bound to the admitted request. Phase must
// be Completed — acceptance is the admission exchange's job. Binding, target
// and operation must exactly match the agreement's immutable association.
// Bounded by the admission grant expiry, caller context and five seconds;
// commit only after the whole header+payload write succeeds. Any partial,
// mismatched or failed send fences the owner and transport.
func (s *ReplyServer2) Send(ctx context.Context, reply BrokerReply) error {
	if !s.live() || s.sent || ctx == nil || reply.Phase != ReplyCompleted ||
		reply.Binding != s.key.Binding || reply.Target != s.key.Target ||
		reply.Operation != s.operation {
		return s.fail()
	}
	payload, err := reply.MarshalBinary()
	if err != nil {
		return s.fail()
	}
	var o *readyOwnership2
	var sequence *uint64
	if s.data != nil {
		o, sequence = s.data.session.owner, &s.data.sequence
	} else {
		o, sequence = s.session.owner, &s.session.sequence
	}
	header := Header{Kind: Reply, Length: ReplySize, Request: s.key.Request, Sequence: *sequence}
	encoded, err := EncodeHeader2(header)
	if err != nil {
		return s.fail()
	}
	frame := make([]byte, HeaderSize+ReplySize)
	copy(frame, encoded[:])
	copy(frame[HeaderSize:], payload[:])
	/* The reply send is bounded by the admission grant's expiry, not a fixed
	 * data fence: a client may legitimately take longer than DataTimeout to
	 * start reading the reply (agent processing between ops). */
	deadline := s.expires
	ctx, cancel := ctx, func() {}
	if !deadline.IsZero() {
		ctx, cancel = context.WithDeadline(ctx, deadline)
	}
	defer cancel()
	if ctx.Err() != nil {
		return s.failWith(ctx.Err())
	}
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
	/* The reply frame goes through the outbox writer so it stays ordered
	 * with queued data frames; sendControlSync waits for the write result,
	 * preserving the admission path's synchronous fence on a write fault. */
	if err = o.sendControlSync(ctx, frame); err != nil {
		return s.failWith(err)
	}
	disarm()
	if ctx.Err() != nil {
		return s.failWith(ctx.Err())
	}
	if !deadline.IsZero() && !time.Now().Before(deadline) {
		return s.failWith(context.DeadlineExceeded)
	}
	*sequence = *sequence + 1
	s.sent = true
	return nil
}

func (s *ReplyServer2) fence() {
	if s.data != nil {
		s.data.fail()
	}
	if s.session != nil {
		s.session.Close()
	}
}

func (s *ReplyServer2) fail() error {
	s.fence()
	return ErrExchange
}

func (s *ReplyServer2) failWith(err error) error {
	if err == nil {
		err = ErrExchange
	}
	s.fence()
	return err
}

// ReplyClient2 owns the client-side read of exactly one completion reply
// bound to an outstanding admitted request — the client's reply replay
// tracker. For exec it consumes the settled channel-data owner; for non-exec
// the session handed off after admission. The reply must carry the exact
// retained expectation (request ID, binding, target, operation, Completed
// phase); a stale, replayed or mismatched frame fences owner and transport.
// A received reply is a claim, not remote processing or cleanup proof.
type ReplyClient2 struct {
	self      *ReplyClient2
	data      *ChannelData2
	session   *ChannelSession2
	expect    ReplyExpectation
	expires   time.Time
	completed bool
}

func (c *ReplyClient2) owned() bool { return c != nil && c.self == c }
func (c *ReplyClient2) live() bool {
	return c.owned() && (c.data != nil && c.data.live() || c.session != nil && c.session.live())
}

// NewReplyClient2 consumes the settled channel-data owner for an exec
// completion; its whole-plan settlement is independently required evidence.
func NewReplyClient2(d *ChannelData2, agreement *AdmissionAgreement2, expires time.Time) (*ReplyClient2, error) {
	// Whole-plan settlement is normally the evidence the completion is
	// owed; a dispatch failure instead owes a ReplyFailed that arrives
	// pre-settlement and is stashed on the session — admit it too, even
	// after the owner fenced (a send racing the peer's post-reply close
	// fences it with the reply already buffered).
	if !d.owned() || d.session == nil || agreement == nil || agreement.key != d.key ||
		(!d.ChannelsSettled() && !d.ReplyStashed()) ||
		agreement.operation != ExecSandbox || (!expires.IsZero() && !time.Now().Before(expires)) {
		return nil, ErrExchange
	}
	c := &ReplyClient2{data: d, expires: expires, expect: ReplyExpectation{
		Binding: d.key.Binding, Target: d.key.Target, Operation: ExecSandbox, Request: d.key.Request}}
	c.self = c
	return c, nil
}

// NewReplyClient2Session consumes the bound session for a non-exec
// completion read; the agreement must be a non-exec operation.
func NewReplyClient2Session(session *ChannelSession2, agreement *AdmissionAgreement2, expires time.Time) (*ReplyClient2, error) {
	if !session.live() || agreement == nil || agreement.operation == ExecSandbox ||
		agreement.operation < CreateSandbox || agreement.operation > ManageEnv ||
		(!expires.IsZero() && !time.Now().Before(expires)) {
		return nil, ErrExchange
	}
	c := &ReplyClient2{session: session, expires: expires, expect: ReplyExpectation{
		Binding: agreement.key.Binding, Target: agreement.key.Target,
		Operation: agreement.operation, Request: agreement.key.Request}}
	c.self = c
	return c, nil
}

// Close fences the owner and the raw transport.
func (c *ReplyClient2) Close() error {
	if !c.owned() {
		return ErrFailed
	}
	if c.data != nil {
		return c.data.Close()
	}
	if c.session != nil {
		return c.session.Close()
	}
	return nil
}

// TakeSession relinquishes a fresh session handle for the next serialized
// request only after a completed read on the non-exec path; a consumed data
// owner relinquishes nothing.
func (c *ReplyClient2) TakeSession() (*ChannelSession2, error) {
	if !c.owned() || !c.completed || c.data != nil || !c.session.live() {
		return nil, ErrExchange
	}
	owned := &ChannelSession2{owner: c.session.owner, admission: c.session.admission, sequence: c.session.sequence}
	owned.self = owned
	*c.session = ChannelSession2{}
	c.session = nil
	return owned, nil
}

// Receive reads exactly one bounded completion reply against the retained
// expectation, bounded by the admission grant expiry, caller context and
// five seconds. The whole-frame association is verified before the reply is
// returned; any other frame kind, wrong request, mismatched association,
// truncation, partial or failed read fences owner and transport.
func (c *ReplyClient2) Receive(ctx context.Context) (reply BrokerReply, result error) {
	// A fenced data owner may still owe a completion: a dispatch failure's
	// ReplyFailed can sit buffered in the session stash after the owner
	// died — admit the read while its association can still be verified.
	live := c.data != nil && c.data.live() || c.session != nil && c.session.live()
	stashed := c.data != nil && c.data.ReplyStashed()
	if !c.owned() || c.completed || ctx == nil || !live && !stashed {
		return BrokerReply{}, c.fail()
	}
	var o *readyOwnership2
	if c.data != nil {
		o = c.data.session.owner
	} else {
		o = c.session.owner
	}
	ctx, cancel := ctx, func() {}
	if !c.expires.IsZero() {
		ctx, cancel = context.WithDeadline(ctx, c.expires)
	}
	defer cancel()
	if ctx.Err() != nil {
		return BrokerReply{}, c.failWith(ctx.Err())
	}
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
	if !c.expires.IsZero() {
		o.reader.setDeadline(c.expires)
	}
	var frame Frame
	var err error
	if f, ok := o.unstash(func(h Header) bool {
		return h.Kind == Reply && h.Request == c.expect.Request
	}); ok {
		frame = f
	} else {
		frame, err = o.decoder.decoder.readFrameVersion(DecodeHeader2, func(h Header) error {
			if h.Kind != Reply || h.Request != c.expect.Request {
				return ErrExchange
			}
			return nil
		})
	}
	disarm()
	if ctx.Err() != nil {
		return BrokerReply{}, c.failWith(ctx.Err())
	}
	if err != nil {
		return BrokerReply{}, c.failWith(err)
	}
	reply, err = DecodeReplyFrame(frame.Header, frame.Payload, c.expect)
	if err != nil || reply.Phase != ReplyCompleted {
		return BrokerReply{}, c.failWith(err)
	}
	if !c.expires.IsZero() {
		o.reader.setDeadline(time.Time{})
	}
	c.completed = true
	return reply, nil
}

func (c *ReplyClient2) fence() {
	if c.data != nil {
		c.data.fail()
	}
	if c.session != nil {
		c.session.Close()
	}
}

func (c *ReplyClient2) fail() error {
	c.fence()
	return ErrExchange
}

func (c *ReplyClient2) failWith(err error) error {
	if err == nil {
		err = ErrExchange
	}
	c.fence()
	return err
}
