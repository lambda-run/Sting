package vmwire

import (
	"context"
	"testing"
	"time"
)

// A real-TLS admitted exec pair wrapped in buffered owners: client stdin
// (send) reaches the server's receive buffer only after the server grants
// credit, and queues stay bounded by immutable lane capacity.

func TestChannelBuffered2FairProgress(t *testing.T) {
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
	ca, sa := p.client.Agreement(), p.server.Agreement()
	cs, err := p.client.TakeSession()
	if err != nil {
		t.Fatal(err)
	}
	ss, err := p.server.TakeSession()
	if err != nil {
		t.Fatal(err)
	}
	key := ca.Key()
	cd, err := NewChannelData2(cs, key)
	if err != nil {
		t.Fatal(err)
	}
	sd, err := NewChannelData2(ss, key)
	if err != nil {
		t.Fatal(err)
	}
	c, err := NewChannelBuffered2(cd, ca)
	if err != nil {
		t.Fatal(err)
	}
	s, err := NewChannelBuffered2(sd, sa)
	if err != nil {
		t.Fatal(err)
	}
	defer c.Close()
	defer s.Close()
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	// No credit granted yet: enqueue is bounded but pump sends nothing.
	payload := []byte("hello stdin")
	err = c.Enqueue(op.Exec.Stdin, payload)
	if err != nil {
		t.Fatal(err)
	}
	sent, err := c.Pump(ctx)
	if err != nil || sent {
		t.Fatal("pump without credit", sent, err)
	}
	// Server grants stdin credit; client receives the control frame.
	err = s.Grant(ctx, op.Exec.Stdin, uint32(len(payload)))
	if err != nil {
		t.Fatal(err)
	}
	err = c.Receive(ctx, nil)
	if err != nil {
		t.Fatal(err)
	}
	sent, err = c.Pump(ctx)
	if err != nil || !sent {
		t.Fatal("pump with credit", sent, err)
	}
	// Server receives into its owned buffer and reads it back.
	err = s.Receive(ctx, nil)
	if err != nil {
		t.Fatal(err)
	}
	if s.Buffered(op.Exec.Stdin) != uint64(len(payload)) {
		t.Fatal("buffered", s.Buffered(op.Exec.Stdin))
	}
	got, err := s.Read(op.Exec.Stdin, 4096)
	if err != nil || string(got) != string(payload) {
		t.Fatal("read", string(got), err)
	}
	// Over-capacity enqueue refuses without fencing.
	err = c.Enqueue(op.Exec.Stdin, make([]byte, 4096))
	if err != nil {
		t.Fatal(err)
	}
	err = c.Enqueue(op.Exec.Stdin, make([]byte, 8192))
	if err == nil {
		t.Fatal("over-capacity enqueue accepted")
	}
	if !c.live() {
		t.Fatal("refusal fenced the owner")
	}
	// Unknown/receive-direction lanes refuse too.
	err = c.Enqueue(op.Exec.Stdout, []byte("x"))
	if err == nil {
		t.Fatal("receive lane accepted output")
	}
}
