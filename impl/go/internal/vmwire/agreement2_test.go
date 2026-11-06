package vmwire

import (
	"context"
	"testing"
)

// Both endpoints derive the identical complementary agreement for one
// accepted exec admission: same key/operation/lane IDs and capacities with
// mirrored directions relative to each TLS role.

func TestAgreement2ComplementaryExec(t *testing.T) {
	p := newAdmissionPair2(t)
	grant := receive2Grant()
	op := seedRequest(ExecSandbox)
	done := p.respondNext(true, grant)
	decision, err := p.client.Admit(context.Background(), grant, op, admissionChannels2(op.Exec))
	if err != nil || decision != AdmissionAccept2 {
		t.Fatal("client acceptance", decision, err)
	}
	server := <-done
	if server.err != nil || server.decision != AdmissionAccept2 {
		t.Fatal("server acceptance", server.decision, server.err)
	}
	ca, sa := p.client.Agreement(), p.server.Agreement()
	if ca == nil || sa == nil {
		t.Fatal("missing agreements", ca, sa)
	}
	if ca.Key() != sa.Key() || ca.Operation() != sa.Operation() {
		t.Fatal("agreement association mismatch", ca.Key(), sa.Key())
	}
	cl, sl := ca.Lanes(), sa.Lanes()
	if len(cl) != len(sl) || len(cl) == 0 {
		t.Fatal("lane count mismatch", cl, sl)
	}
	seen := map[uint32]bool{}
	for i := range cl {
		if cl[i].ID != sl[i].ID || cl[i].Capacity != sl[i].Capacity {
			t.Fatal("lane identity mismatch", cl[i], sl[i])
		}
		if cl[i].Direction == sl[i].Direction {
			t.Fatal("lanes not complementary", cl[i], sl[i])
		}
		seen[cl[i].ID] = true
	}
	for _, id := range []uint32{op.Exec.Stdin, op.Exec.Stdout, op.Exec.Stderr} {
		if !seen[id] {
			t.Fatal("agreement missing exec lane", id)
		}
	}
}

// The client's outstanding registry is the outstanding-admission/reply
// replay owner: every committed request, in request order, with its exact
// reference and decision; accept and refuse both produce records, only
// accept produces an agreement.

func TestAgreement2ClientOutstanding(t *testing.T) {
	p := newAdmissionPair2(t)
	grant := receive2Grant()
	op := seedRequest(ExecSandbox)
	done := p.respondNext(true, grant)
	d, err := p.client.Admit(context.Background(), grant, op, admissionChannels2(op.Exec))
	if err != nil || d != AdmissionAccept2 {
		t.Fatal("accept admit", d, err)
	}
	<-done
	// A refused admission still consumes the wire ID and publishes a record.
	done = p.respondNext(false, grant)
	nonexec := BrokerRequest{Binding: op.Binding, Target: op.Target, Operation: DestroySandbox}
	d, err = p.client.Admit(context.Background(), grant, nonexec, nil)
	if err != nil || d != AdmissionRefuse2 {
		t.Fatal("refuse admit", d, err)
	}
	<-done
	out := p.client.Outstanding()
	if len(out) != 2 {
		t.Fatal("outstanding count", len(out))
	}
	if out[0].Request != 1 || out[1].Request != 2 {
		t.Fatal("request order", out[0].Request, out[1].Request)
	}
	if out[0].Decision != AdmissionAccept2 || out[0].Agreement() == nil {
		t.Fatal("first record must be an accepted agreement")
	}
	if out[1].Decision != AdmissionRefuse2 || out[1].Agreement() != nil {
		t.Fatal("refused record must carry no agreement")
	}
	if out[0].Reference.Key != p.client.Agreement().Key() {
		t.Fatal("record reference does not match agreement key")
	}
	// Snapshot independence: mutating the returned slice cannot affect the owner.
	out[0].Request = 99
	fresh := p.client.Outstanding()
	if fresh[0].Request != 1 {
		t.Fatal("snapshot aliases internal registry")
	}
}

// The server's records mirror the client's outstanding registry: identical
// request order, references and decisions, with borrowed agreements on
// accepts only — including the consumed policy refusal.

func TestAgreement2ServerRecords(t *testing.T) {
	p := newAdmissionPair2(t)
	grant := receive2Grant()
	op := seedRequest(ExecSandbox)
	done := p.respondNext(true, grant)
	d, err := p.client.Admit(context.Background(), grant, op, admissionChannels2(op.Exec))
	if err != nil || d != AdmissionAccept2 {
		t.Fatal("accept admit", d, err)
	}
	<-done
	done = p.respondNext(false, grant)
	nonexec := BrokerRequest{Binding: op.Binding, Target: op.Target, Operation: DestroySandbox}
	d, err = p.client.Admit(context.Background(), grant, nonexec, nil)
	if err != nil || d != AdmissionRefuse2 {
		t.Fatal("refuse admit", d, err)
	}
	<-done
	recs := p.server.Records()
	out := p.client.Outstanding()
	if len(recs) != len(out) || len(recs) != 2 {
		t.Fatal("record parity", len(recs), len(out))
	}
	for i := range recs {
		if recs[i].Request != out[i].Request || recs[i].Decision != out[i].Decision ||
			recs[i].Reference != out[i].Reference {
			t.Fatal("record mismatch", i, recs[i], out[i])
		}
	}
	if p.server.Agreement() == nil || p.server.Agreement().Key() != p.client.Agreement().Key() {
		t.Fatal("last agreements mismatch")
	}
	// A non-exec accept produces an agreement with an empty lane plan.
	done = p.respondNext(true, grant)
	d, err = p.client.Admit(context.Background(), grant, nonexec, nil)
	if err != nil || d != AdmissionAccept2 {
		t.Fatal("nonexec admit", d, err)
	}
	<-done
	ca := p.client.Agreement()
	if ca == nil || ca.Lanes() != nil || ca.Operation() != DestroySandbox {
		t.Fatal("nonexec agreement", ca)
	}
}

// Copies of agreement lanes are independent: mutating a returned snapshot
// cannot change the immutable plan.

func TestAgreement2Immutability(t *testing.T) {
	p := newAdmissionPair2(t)
	grant := receive2Grant()
	op := seedRequest(ExecSandbox)
	done := p.respondNext(true, grant)
	d, err := p.client.Admit(context.Background(), grant, op, admissionChannels2(op.Exec))
	if err != nil || d != AdmissionAccept2 {
		t.Fatal("admit", d, err)
	}
	<-done
	a := p.client.Agreement()
	lanes := a.Lanes()
	if len(lanes) == 0 {
		t.Fatal("no lanes")
	}
	lanes[0].Capacity = 0
	if a.Lanes()[0].Capacity == 0 {
		t.Fatal("lane snapshot aliases the agreement")
	}
	// Nil agreement accessors are safe.
	var nilA *AdmissionAgreement2
	if nilA.Key() != (ChannelKey{}) || nilA.Operation() != 0 || nilA.Lanes() != nil {
		t.Fatal("nil agreement accessors")
	}
}
