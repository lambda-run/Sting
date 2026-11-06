package vmwire

import (
	"context"
	"testing"
	"time"
)

// The server's completed reply reaches the client bound to the exact request
// association; TakeSession then hands the stream back for the next request.
func TestReplyServer2NonExecCompletedReply(t *testing.T) {
	p := newAdmissionPair2(t)
	grant := receive2Grant()
	op := BrokerRequest{Binding: seedRequest(ExecSandbox).Binding,
		Target: seedRequest(ExecSandbox).Target, Operation: DestroySandbox}
	done := p.respondNext(true, grant)
	d, err := p.client.Admit(context.Background(), grant, op, nil)
	if err != nil || d != AdmissionAccept2 {
		t.Fatal("admit", d, err)
	}
	r := <-done
	if r.err != nil || r.decision != AdmissionAccept2 {
		t.Fatal("server admit", r.decision, r.err)
	}
	agreement := p.server.Agreement()
	session, err := p.server.TakeSession()
	if err != nil {
		t.Fatal(err)
	}
	cs, err := p.client.TakeSession()
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { cs.Close() })
	rs, err := NewReplyServer2Session(session, agreement, time.Now().Add(time.Minute))
	if err != nil {
		t.Fatal(err)
	}
	_, err = rs.TakeSession()
	if err == nil {
		t.Fatal("take before send")
	}
	reply := BrokerReply{Binding: agreement.key.Binding, Target: agreement.key.Target,
		Operation: DestroySandbox, Phase: ReplyCompleted, Outcome: ReplySuccess}
	err = rs.Send(context.Background(), reply)
	if err != nil {
		t.Fatal(err)
	}
	// Client reads the exact completed reply over the live session.
	o := cs.owner
	o.conn.SetReadDeadline(time.Now().Add(2 * time.Second))
	frame, err := o.decoder.decoder.readFrameVersion(DecodeHeader2, func(h Header) error {
		if h.Kind != Reply || h.Request != 1 {
			return ErrExchange
		}
		return nil
	})
	if err != nil {
		t.Fatal(err)
	}
	got, err := DecodeReplyFrame(frame.Header, frame.Payload, ReplyExpectation{
		Binding: agreement.key.Binding, Target: agreement.key.Target,
		Operation: DestroySandbox, Request: 1})
	if err != nil || got.Outcome != ReplySuccess {
		t.Fatal("reply", got, err)
	}
	// After commit, the session relinquishes for the next serialized request;
	// a second completion on the emptied owner then refuses.
	next, err := rs.TakeSession()
	if err != nil || !next.live() {
		t.Fatal("take after send", err)
	}
	err = rs.Send(context.Background(), reply)
	if err == nil {
		t.Fatal("second completion accepted")
	}
	next.Close()
}

// Association and phase are enforced before any bytes leave.
func TestReplyServer2AssociationFences(t *testing.T) {
	p := newAdmissionPair2(t)
	grant := receive2Grant()
	op := BrokerRequest{Binding: seedRequest(ExecSandbox).Binding,
		Target: seedRequest(ExecSandbox).Target, Operation: DestroySandbox}
	done := p.respondNext(true, grant)
	d, err := p.client.Admit(context.Background(), grant, op, nil)
	if err != nil || d != AdmissionAccept2 {
		t.Fatal("admit", d, err)
	}
	<-done
	agreement := p.server.Agreement()
	session, err := p.server.TakeSession()
	if err != nil {
		t.Fatal(err)
	}
	rs, err := NewReplyServer2Session(session, agreement, time.Now().Add(time.Minute))
	if err != nil {
		t.Fatal(err)
	}
	bad := replyFor(agreement)
	bad.Target[0]++
	err = rs.Send(context.Background(), bad)
	if err != ErrExchange {
		t.Fatal("wrong association", err)
	}
	if rs.live() {
		t.Fatal("association failure left the owner live")
	}
}

func replyFor(a *AdmissionAgreement2) BrokerReply {
	r := BrokerReply{Binding: a.key.Binding, Target: a.key.Target,
		Operation: a.operation, Phase: ReplyCompleted, Outcome: ReplySuccess}
	if a.operation == ExecSandbox {
		r.Termination = Exited
	}
	return r
}

// An exec completion reply goes through the settled data owner, which proves
// whole-plan channel settlement before a single byte of the reply leaves.
func TestReplyServer2ExecAfterSettlement(t *testing.T) {
	p := newAdmissionPair2(t)
	grant := receive2Grant()
	op := seedRequest(ExecSandbox)
	done := p.respondNext(true, grant)
	d, err := p.client.Admit(context.Background(), grant, op, admissionChannels2(op.Exec))
	if err != nil || d != AdmissionAccept2 {
		t.Fatal("admit", d, err)
	}
	r := <-done
	if r.err != nil || r.decision != AdmissionAccept2 {
		t.Fatal("server admit", r.decision, r.err)
	}
	serverAgreement := p.server.Agreement()
	cs, err := p.client.TakeSession()
	if err != nil {
		t.Fatal(err)
	}
	ss, err := p.server.TakeSession()
	if err != nil {
		t.Fatal(err)
	}
	key := serverAgreement.key
	type dataPair struct {
		client, server *ChannelData2
	}
	pair := &dataPair{}
	pair.client, err = NewChannelData2(cs, key)
	if err != nil {
		t.Fatal(err)
	}
	pair.server, err = NewChannelData2(ss, key)
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	// Full channel settlement on every lane.
	errs := make(chan error, 2)
	go func() {
		var err error
		err = pair.client.SendEnd(ctx, 1)
		if err == nil {
			_, err = receiveEvent2E(ctx, pair.client, End, 2)
		}
		if err == nil {
			_, err = receiveEvent2E(ctx, pair.client, End, 3)
		}
		errs <- err
	}()
	go func() {
		var err error
		err = pair.server.SendEnd(ctx, 2)
		if err == nil {
			err = pair.server.SendEnd(ctx, 3)
		}
		if err == nil {
			_, err = receiveEvent2E(ctx, pair.server, End, 1)
		}
		errs <- err
	}()
	for i := 0; i < 2; i++ {
		err := <-errs
		if err != nil {
			t.Fatal(err)
		}
	}
	err = pair.client.SendDrained(ctx, 2)
	if err != nil {
		t.Fatal(err)
	}
	err = pair.client.SendDrained(ctx, 3)
	if err != nil {
		t.Fatal(err)
	}
	err = pair.server.SendDrained(ctx, 1)
	if err != nil {
		t.Fatal(err)
	}
	receiveEvent2(t, pair.server, Drained2, 2)
	receiveEvent2(t, pair.server, Drained2, 3)
	receiveEvent2(t, pair.client, Drained2, 1)
	if !pair.client.ChannelsSettled() || !pair.server.ChannelsSettled() {
		t.Fatal("unsettled")
	}
	// Server builds the reply owner from the settled data phase.
	rs, err := NewReplyServer2(pair.server, serverAgreement, time.Now().Add(time.Minute))
	if err != nil {
		t.Fatal(err)
	}
	reply := replyForKey(key, ExecSandbox)
	err = rs.Send(ctx, reply)
	if err != nil {
		t.Fatal(err)
	}
	// Client decodes the completed exec reply.
	o := pair.client.session.owner
	o.conn.SetReadDeadline(time.Now().Add(2 * time.Second))
	frame, err := o.decoder.decoder.readFrameVersion(DecodeHeader2, func(h Header) error {
		if h.Kind != Reply || h.Request != key.Request {
			return ErrExchange
		}
		return nil
	})
	if err != nil {
		t.Fatal(err)
	}
	got, err := DecodeReplyFrame(frame.Header, frame.Payload, ReplyExpectation{
		Binding: key.Binding, Target: key.Target, Operation: ExecSandbox, Request: key.Request})
	if err != nil || got.Outcome != ReplySuccess {
		t.Fatal("exec reply", got, err)
	}
}

func replyForKey(key ChannelKey, op Operation) BrokerReply {
	r := BrokerReply{Binding: key.Binding, Target: key.Target,
		Operation: op, Phase: ReplyCompleted, Outcome: ReplySuccess}
	if op == ExecSandbox {
		r.Termination = Exited
	}
	return r
}

// Client receives the server's completed reply bound to its outstanding
// request over real TLS, then the session hands off for the next request.
func TestReplyClient2NonExecCompletedReply(t *testing.T) {
	p := newAdmissionPair2(t)
	grant := receive2Grant()
	op := BrokerRequest{Binding: seedRequest(ExecSandbox).Binding,
		Target: seedRequest(ExecSandbox).Target, Operation: DestroySandbox}
	done := p.respondNext(true, grant)
	d, err := p.client.Admit(context.Background(), grant, op, nil)
	if err != nil || d != AdmissionAccept2 {
		t.Fatal("admit", d, err)
	}
	if r := <-done; r.err != nil || r.decision != AdmissionAccept2 {
		t.Fatal("server admit", r.decision, r.err)
	}
	serverAgreement, clientAgreement := p.server.Agreement(), p.client.Agreement()
	serverSession, err := p.server.TakeSession()
	if err != nil {
		t.Fatal(err)
	}
	clientSession, err := p.client.TakeSession()
	if err != nil {
		t.Fatal(err)
	}
	rs, err := NewReplyServer2Session(serverSession, serverAgreement, time.Now().Add(time.Minute))
	if err != nil {
		t.Fatal(err)
	}
	rc, err := NewReplyClient2Session(clientSession, clientAgreement, time.Now().Add(time.Minute))
	if err != nil {
		t.Fatal(err)
	}
	reply := replyFor(serverAgreement)
	sent := make(chan error, 1)
	go func() { sent <- rs.Send(context.Background(), reply) }()
	got, err := rc.Receive(context.Background())
	if err != nil || got.Outcome != ReplySuccess {
		t.Fatal("client reply", got, err)
	}
	if err := <-sent; err != nil {
		t.Fatal(err)
	}
	// The completed read cannot repeat and the session hands off.
	next, err := rc.TakeSession()
	if err != nil || !next.live() {
		t.Fatal("take", err)
	}
	next.Close()
	ns, err := rs.TakeSession()
	if err != nil {
		t.Fatal(err)
	}
	ns.Close()
}

// A reply for a different request cannot bind the outstanding one: the
// forged frame fences the client owner and transport before delivery.
func TestReplyClient2WrongReplyFences(t *testing.T) {
	p := newAdmissionPair2(t)
	grant := receive2Grant()
	op := BrokerRequest{Binding: seedRequest(ExecSandbox).Binding,
		Target: seedRequest(ExecSandbox).Target, Operation: DestroySandbox}
	done := p.respondNext(true, grant)
	if d, err := p.client.Admit(context.Background(), grant, op, nil); err != nil || d != AdmissionAccept2 {
		t.Fatal("admit", d, err)
	}
	<-done
	clientAgreement := p.client.Agreement()
	clientSession, err := p.client.TakeSession()
	if err != nil {
		t.Fatal(err)
	}
	serverSession, err := p.server.TakeSession()
	if err != nil {
		t.Fatal(err)
	}
	rc, err := NewReplyClient2Session(clientSession, clientAgreement, time.Now().Add(time.Minute))
	if err != nil {
		t.Fatal(err)
	}
	// Forge a reply for a different request ID: the client's expectation
	// rejects it before the reply is delivered.
	payload, err := replyFor(p.server.Agreement()).MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	rawFrame2(t, serverSession, Header{Kind: Reply, Length: ReplySize,
		Request: 99, Sequence: serverSession.sequence}, payload)
	got, err := rc.Receive(context.Background())
	if err == nil || rc.live() {
		t.Fatal("forged reply accepted", got, err, rc.live())
	}
}
