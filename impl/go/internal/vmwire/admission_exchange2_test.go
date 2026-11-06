package vmwire

import (
	"context"
	"errors"
	"net"
	"testing"
	"time"
)

type admissionPair2 struct {
	client *AdmissionClient2
	server *AdmissionServer2
	craw   *observedConn
	sraw   *observedConn
}

func newAdmissionPair2(t *testing.T) *admissionPair2 {
	return newAdmissionPair2Wrap(t, nil)
}

func newAdmissionPair2Wrap(t *testing.T, wrap func(net.Conn, bool) net.Conn) *admissionPair2 {
	t.Helper()
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	binding, required, available, _, _ := hello2Seed()
	a, b := tlsSockets(t)
	if wrap != nil {
		a, b = wrap(a, false), wrap(b, true)
	}
	craw, sraw := observe(a), observe(b)
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	done := make(chan readyResult2, 1)
	go func() {
		s, err := Establish2(ctx, sraw, true, server.identity(client), binding, available)
		done <- readyResult2{s, err}
	}()
	cs, err := Establish2(ctx, craw, false, client.identity(server), binding, required)
	ss := <-done
	if err != nil || ss.err != nil {
		t.Fatalf("admission establishment: %v %v", err, ss.err)
	}
	clientSession, err := NewChannelSession2(cs, binding, false)
	if err != nil {
		t.Fatal(err)
	}
	serverSession, err := NewChannelSession2(ss.stream, binding, true)
	if err != nil {
		t.Fatal(err)
	}
	c, err := NewAdmissionClient2(clientSession)
	if err != nil {
		t.Fatal(err)
	}
	s, err := NewAdmissionServer2(serverSession)
	if err != nil {
		t.Fatal(err)
	}
	p := &admissionPair2{client: c, server: s, craw: craw, sraw: sraw}
	t.Cleanup(func() { c.Close(); s.Close() })
	return p
}

type serverAdmissionResult2 struct {
	receipt  *ReceivedRequest2
	decision AdmissionDecision2
	err      error
}

func (p *admissionPair2) respondNext(accept bool, grant RequestGrant) <-chan serverAdmissionResult2 {
	done := make(chan serverAdmissionResult2, 1)
	go func() {
		r, err := p.server.Next(context.Background(), grant)
		if err != nil {
			done <- serverAdmissionResult2{err: err}
			return
		}
		d, err := p.server.Respond(context.Background(), accept)
		done <- serverAdmissionResult2{receipt: r, decision: d, err: err}
	}()
	return done
}

func admissionChannels2(exec *ExecRequest) []WindowChannel {
	lanes := []WindowChannel{{exec.Stdin, 4096, WindowSend}, {exec.Stdout, 8192, WindowReceive}}
	if !exec.PTY {
		lanes = append(lanes, WindowChannel{exec.Stderr, 16384, WindowReceive})
	}
	return lanes
}

func TestAdmissionExchange2ConstructorAtomicity(t *testing.T) {
	for _, server := range []bool{false, true} {
		f, stream, _ := establishedChannels2(t, server)
		binding, _, _, _, _ := hello2Seed()
		s, err := NewChannelSession2(stream, binding, server)
		if err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { s.Close() })
		if server {
			c, err := NewAdmissionClient2(s)
			if c != nil || err != ErrExchange || !s.live() {
				t.Fatal("server session consumed as client")
			}
		} else {
			a, err := NewAdmissionServer2(s)
			if a != nil || err != ErrExchange || !s.live() {
				t.Fatal("client session consumed as server")
			}
		}
		select {
		case <-f.raw.closed:
			t.Fatal("constructor rejection closed caller")
		default:
		}
	}
	for _, s := range []*ChannelSession2{nil, {}} {
		c, err := NewAdmissionClient2(s)
		if c != nil || err != ErrExchange {
			t.Fatal("default client owner accepted")
		}
		a, err := NewAdmissionServer2(s)
		if a != nil || err != ErrExchange {
			t.Fatal("default server owner accepted")
		}
	}
}

func TestAdmissionExchange2AcceptedAndRefusedPlans(t *testing.T) {
	p := newAdmissionPair2(t)
	grant := receive2Grant()
	op := seedRequest(ExecSandbox)
	done := p.respondNext(true, grant)
	decision, err := p.client.Admit(context.Background(), grant, op, admissionChannels2(op.Exec))
	if err != nil || decision != AdmissionAccept2 {
		t.Fatal("client acceptance", decision, err)
	}
	server := <-done
	if server.err != nil || server.decision != AdmissionAccept2 || !server.receipt.Permitted() {
		t.Fatal("server acceptance", server.decision, server.err)
	}
	cu, err := p.client.session.Usage()
	if err != nil {
		t.Fatal(err)
	}
	su, err := p.server.receiver.session.Usage()
	if err != nil {
		t.Fatal(err)
	}
	want := AdmissionUsage{CapacityBytes: 28672, Channels: 3, Requests: 1, LastRequest: 1}
	if cu != want || su != want {
		t.Fatal("complementary accepted ledger mismatch", cu, su)
	}
	if p.client.sequence != 4 || p.server.sequence != 3 || p.client.last != 1 {
		t.Fatal("full-write sequence counters not advanced")
	}
	// Non-exec operations use the same exact reference, without channel grants.
	done = p.respondNext(true, grant)
	decision, err = p.client.Admit(context.Background(), grant, seedRequest(DestroySandbox), nil)
	if err != nil || decision != AdmissionAccept2 {
		t.Fatal("nonexec admission", decision, err)
	}
	server = <-done
	if server.err != nil || server.decision != AdmissionAccept2 {
		t.Fatal(server.err)
	}
	// Explicit refusal of a permitted plan reserves nothing on either endpoint.
	done = p.respondNext(false, grant)
	decision, err = p.client.Admit(context.Background(), grant, op, admissionChannels2(op.Exec))
	if err != nil || decision != AdmissionRefuse2 {
		t.Fatal("explicit refusal", decision, err)
	}
	server = <-done
	if server.err != nil || server.decision != AdmissionRefuse2 {
		t.Fatal(server.err)
	}
	cu, _ = p.client.session.Usage()
	su, _ = p.server.receiver.session.Usage()
	if cu != want || su != want {
		t.Fatal("refusal changed accepted reservations", cu, su)
	}
	// The same channel IDs are legal after a fully refused plan. Lifetime IDs
	// from accepted work remain globally occupied.
	done = p.respondNext(true, grant)
	decision, err = p.client.Admit(context.Background(), grant, op, admissionChannels2(op.Exec))
	if err != nil || decision != AdmissionRefuse2 {
		t.Fatal("lifetime-ID admission refusal", decision, err)
	}
	server = <-done
	if server.err != nil || server.decision != AdmissionRefuse2 {
		t.Fatal("server lifetime-ID refusal", server.err)
	}
	cu, _ = p.client.session.Usage()
	su, _ = p.server.receiver.session.Usage()
	if cu != want || su != want {
		t.Fatal("duplicate-ID refusal changed reservations")
	}
}

func TestAdmissionExchange2RefusalDoesNotConsumeCapacity(t *testing.T) {
	p := newAdmissionPair2(t)
	grant := receive2Grant()
	op := seedRequest(ExecSandbox)
	lanes := admissionChannels2(op.Exec)
	for i := 0; i < 2; i++ {
		done := p.respondNext(false, grant)
		decision, err := p.client.Admit(context.Background(), grant, op, lanes)
		if err != nil || decision != AdmissionRefuse2 {
			t.Fatal("refused call", decision, err)
		}
		result := <-done
		if result.err != nil || result.decision != AdmissionRefuse2 {
			t.Fatal(result.err)
		}
	}
	u, err := p.client.session.Usage()
	if err != nil || u != (AdmissionUsage{}) {
		t.Fatal("refusals consumed client capacity", u, err)
	}
	u, err = p.server.receiver.session.Usage()
	if err != nil || u != (AdmissionUsage{}) {
		t.Fatal("refusals consumed server capacity", u, err)
	}
	done := p.respondNext(true, grant)
	decision, err := p.client.Admit(context.Background(), grant, op, lanes)
	if err != nil || decision != AdmissionAccept2 {
		t.Fatal("post-refusal acceptance", decision, err)
	}
	result := <-done
	if result.err != nil || result.decision != AdmissionAccept2 {
		t.Fatal(result.err)
	}
}

func TestAdmissionExchange2PolicyRefusalKeepsReceiverLive(t *testing.T) {
	p := newAdmissionPair2(t)
	grant := receive2Grant()
	deny := grant
	deny.Policy.Allowed = 0
	op := seedRequest(ExecSandbox)
	lanes := admissionChannels2(op.Exec)
	done := make(chan serverAdmissionResult2, 1)
	go func() {
		receipt, err := p.server.Next(context.Background(), deny)
		if err != nil {
			done <- serverAdmissionResult2{err: err}
			return
		}
		if receipt.Permitted() {
			done <- serverAdmissionResult2{err: ErrExchange}
			return
		}
		decision, err := p.server.Respond(context.Background(), false)
		done <- serverAdmissionResult2{receipt: receipt, decision: decision, err: err}
	}()
	decision, err := p.client.Admit(context.Background(), grant, op, lanes)
	if err != nil || decision != AdmissionRefuse2 {
		t.Fatal("client policy refusal", decision, err)
	}
	result := <-done
	if result.err != nil || result.decision != AdmissionRefuse2 || result.receipt == nil || result.receipt.Permitted() {
		t.Fatal("server policy refusal", result.decision, result.err)
	}
	cu, err := p.client.session.Usage()
	if err != nil || cu != (AdmissionUsage{}) {
		t.Fatal("policy refusal charged client", cu, err)
	}
	su, err := p.server.receiver.session.Usage()
	if err != nil || su != (AdmissionUsage{}) {
		t.Fatal("policy refusal charged server", su, err)
	}
	// The refused wire request ID is consumed, but the receiver and transport
	// remain live for the next strictly increasing request.
	next := p.respondNext(true, grant)
	decision, err = p.client.Admit(context.Background(), grant, op, lanes)
	if err != nil || decision != AdmissionAccept2 {
		t.Fatal("admission after policy refusal", decision, err)
	}
	result = <-next
	if result.err != nil || result.decision != AdmissionAccept2 {
		t.Fatal(result.err)
	}
	want := AdmissionUsage{CapacityBytes: 28672, Channels: 3, Requests: 1, LastRequest: 2}
	cu, _ = p.client.session.Usage()
	su, _ = p.server.receiver.session.Usage()
	if cu != want || su != want {
		t.Fatal("post-refusal acceptance ledger", cu, su)
	}
}

func TestAdmissionExchange2ServerSerializationAndCopies(t *testing.T) {
	p := newAdmissionPair2(t)
	grant := receive2Grant()
	op := seedRequest(ExecSandbox)
	serverDone := make(chan serverAdmissionResult2, 1)
	go func() {
		r, err := p.server.Next(context.Background(), grant)
		serverDone <- serverAdmissionResult2{receipt: r, err: err}
	}()
	// Drive the server receive with an explicit refusal; it must not create a
	// pending acceptance reservation before the caller chooses a response.
	clientDone := make(chan error, 1)
	go func() {
		_, err := p.client.Admit(context.Background(), grant, op, admissionChannels2(op.Exec))
		clientDone <- err
	}()
	server := <-serverDone
	if server.err != nil {
		t.Fatal(server.err)
	}
	_, err := p.server.Next(context.Background(), grant)
	if err == nil || p.server.receiver != nil {
		t.Fatal("second receive allowed before response")
	}
	<-clientDone // terminal closure, no implicit retry
	copyServer := *p.server
	if copyServer.Close() != ErrFailed {
		t.Fatal("server copy closed original")
	}
	copyClient := *p.client
	if copyClient.Close() != ErrFailed {
		t.Fatal("client copy closed original")
	}
}

func TestAdmissionExchange2RejectsLateReply(t *testing.T) {
	p := newAdmissionPair2(t)
	grant := receive2Grant()
	op := seedRequest(ExecSandbox)
	done := make(chan serverAdmissionResult2, 1)
	go func() {
		r, err := p.server.Next(context.Background(), grant)
		if err != nil {
			done <- serverAdmissionResult2{err: err}
			return
		}
		done <- serverAdmissionResult2{receipt: r}
	}()
	start := time.Now()
	_, err := p.client.Admit(context.Background(), grant, op, admissionChannels2(op.Exec))
	if err == nil || !errors.Is(err, context.DeadlineExceeded) || time.Since(start) < 4900*time.Millisecond {
		t.Fatal("missing admission reply not capped", time.Since(start), err)
	}
	<-done
	select {
	case <-p.craw.closed:
	default:
		t.Fatal("late reply left client transport open")
	}
}
