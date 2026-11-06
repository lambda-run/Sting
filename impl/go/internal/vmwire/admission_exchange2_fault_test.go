package vmwire

import (
	"context"
	"errors"
	"net"
	"sync/atomic"
	"testing"
	"time"
)

type admission2WriteFaultConn struct {
	net.Conn
	armed atomic.Bool
	calls atomic.Int32
	kind  string
}

func (c *admission2WriteFaultConn) Write(p []byte) (int, error) {
	if c.armed.Load() && c.calls.Add(1) == 1 {
		switch c.kind {
		case "partial":
			n, err := c.Conn.Write(p[:1])
			if err != nil {
				return n, err
			}
			return n, errors.New("injected partial admission write")
		case "zero":
			return 0, errors.New("injected zero admission write")
		case "over":
			return len(p) + 1, errors.New("injected excessive admission write")
		default:
			return 0, errors.New("injected admission write error")
		}
	}
	return c.Conn.Write(p)
}

type admission2CountWriter struct{ kind string }

func (w admission2CountWriter) Write(p []byte) (int, error) {
	if w.kind == "zero" {
		return 0, nil
	}
	return len(p) + 1, nil
}

func TestAdmissionExchange2InvalidWriteCounts(t *testing.T) {
	for _, kind := range []string{"zero", "over"} {
		if writeControl(admission2CountWriter{kind: kind}, []byte{1}) == nil {
			t.Fatal("invalid write count accepted", kind)
		}
	}
}

func TestAdmissionExchange2WriteFailuresFence(t *testing.T) {
	for _, serverSide := range []bool{false, true} {
		for _, kind := range []string{"partial", "zero", "over", "error"} {
			t.Run(map[bool]string{false: "client", true: "server"}[serverSide]+"-"+kind, func(t *testing.T) {
				var fault *admission2WriteFaultConn
				p := newAdmissionPair2Wrap(t, func(conn net.Conn, server bool) net.Conn {
					if server == serverSide {
						fault = &admission2WriteFaultConn{Conn: conn, kind: kind}
						return fault
					}
					return conn
				})
				grant := receive2Grant()
				op := seedRequest(ExecSandbox)
				clientLedger := p.client.session.admission
				serverLedger := p.server.receiver.session.admission
				done := make(chan serverAdmissionResult2, 1)
				go func() {
					receipt, err := p.server.Next(context.Background(), grant)
					if err != nil {
						done <- serverAdmissionResult2{err: err}
						return
					}
					if serverSide {
						fault.armed.Store(true)
						decision, err := p.server.Respond(context.Background(), true)
						done <- serverAdmissionResult2{decision: decision, err: err}
						return
					}
					done <- serverAdmissionResult2{receipt: receipt}
				}()
				if !serverSide {
					fault.armed.Store(true)
				}
				decision, err := p.client.Admit(context.Background(), grant, op, admissionChannels2(op.Exec))
				if err == nil || decision != 0 || p.client.session != nil {
					t.Fatal("client published admission after write failure", decision, err)
				}
				result := <-done
				if serverSide && (result.err == nil || result.decision != 0) {
					t.Fatal("server committed failed response", result.decision, result.err)
				}
				cu, err := clientLedger.Usage()
				if err != nil || !cu.Failed {
					t.Fatal("client ledger not fenced", cu, err)
				}
				su, err := serverLedger.Usage()
				if err != nil || !su.Failed {
					t.Fatal("server ledger not fenced", su, err)
				}
				if !serverSide {
					if cu.Channels != 0 || su.Channels != 0 || p.client.last != 0 || p.client.sequence != 3 {
						t.Fatal("partial request committed IDs/capacity", cu, su, p.client.last, p.client.sequence)
					}
				} else {
					if cu.Channels != 0 || su.Channels != 3 || su.CapacityBytes != 28672 || p.server.sequence != 2 || p.client.last != 1 {
						t.Fatal("partial response mismatched ledger/sequence state", cu, su, p.server.sequence, p.client.last)
					}
				}
			})
		}
	}
}

// Test-only malformed responder. Production admission replies always come from
// Respond; this writes a deliberately wrong reference on the retained TLS owner.
func sendAdmissionTestReply2(s *AdmissionServer2, ref RequestReference2, decision AdmissionDecision2, request, sequence uint64) error {
	payload, err := (AdmissionReply2{Reference: ref, Decision: decision}).Encode()
	if err != nil {
		return err
	}
	header, err := EncodeHeader2(Header{Kind: Reply, Length: AdmissionReplySize2, Request: request, Sequence: sequence})
	if err != nil {
		return err
	}
	return writeControl(s.receiver.session.owner.conn, append(header[:], payload[:]...))
}

func TestAdmissionExchange2RejectsWrongReference(t *testing.T) {
	for _, mode := range []string{"digest", "operation", "request", "header-request"} {
		t.Run(mode, func(t *testing.T) {
			p := newAdmissionPair2(t)
			grant := receive2Grant()
			op := seedRequest(ExecSandbox)
			ledger := p.client.session.admission
			done := make(chan error, 1)
			go func() {
				receipt, err := p.server.Next(context.Background(), grant)
				if err != nil {
					done <- err
					return
				}
				ref := receipt.Reference()
				request := ref.Key.Request
				switch mode {
				case "digest":
					ref.Digest[0] ^= 1
				case "operation":
					ref.Operation = DestroySandbox
				case "request":
					ref.Key.Request++
				case "header-request":
					request++
				}
				done <- sendAdmissionTestReply2(p.server, ref, AdmissionAccept2, request, 2)
			}()
			decision, err := p.client.Admit(context.Background(), grant, op, admissionChannels2(op.Exec))
			if err == nil || decision != 0 || p.client.session != nil {
				t.Fatal("client accepted wrong admission reference", mode, decision, err)
			}
			err = <-done
			if err != nil {
				t.Fatal(err)
			}
			u, err := ledger.Usage()
			if err != nil || !u.Failed || u.Channels != 0 || u.CapacityBytes != 0 {
				t.Fatal("wrong reference reserved or retained capacity", u, err)
			}
			select {
			case <-p.craw.closed:
			default:
				t.Fatal("wrong reference did not close client")
			}
		})
	}
}

func TestAdmissionExchange2RejectsOldReplyForNewRequest(t *testing.T) {
	p := newAdmissionPair2(t)
	grant := receive2Grant()
	op := seedRequest(ExecSandbox)
	done := p.respondNext(true, grant)
	decision, err := p.client.Admit(context.Background(), grant, op, admissionChannels2(op.Exec))
	if err != nil || decision != AdmissionAccept2 {
		t.Fatal(err)
	}
	first := <-done
	if first.err != nil {
		t.Fatal(first.err)
	}
	ledger := p.client.session.admission
	manual := make(chan error, 1)
	go func() {
		_, err := p.server.Next(context.Background(), grant)
		if err != nil {
			manual <- err
			return
		}
		manual <- sendAdmissionTestReply2(p.server, first.receipt.Reference(), AdmissionAccept2, 2, 3)
	}()
	decision, err = p.client.Admit(context.Background(), grant, op, admissionChannels2(op.Exec))
	if err == nil || decision != 0 {
		t.Fatal("old acceptance reused for new request", decision, err)
	}
	err = <-manual
	if err != nil {
		t.Fatal(err)
	}
	u, err := ledger.Usage()
	if err != nil || !u.Failed || u.Requests != 1 || u.LastRequest != 1 {
		t.Fatal("old reply changed accepted watermark", u, err)
	}
}

func TestAdmissionExchange2RefusedReceiptCannotBeAccepted(t *testing.T) {
	p := newAdmissionPair2(t)
	grant := receive2Grant()
	serverGrant := grant
	serverGrant.Policy.Allowed = 0
	op := seedRequest(ExecSandbox)
	done := make(chan serverAdmissionResult2, 1)
	go func() {
		receipt, err := p.server.Next(context.Background(), serverGrant)
		if err != nil {
			done <- serverAdmissionResult2{err: err}
			return
		}
		if receipt.Permitted() {
			done <- serverAdmissionResult2{err: ErrExchange}
			return
		}
		decision, err := p.server.Respond(context.Background(), true)
		done <- serverAdmissionResult2{decision: decision, err: err}
	}()
	decision, err := p.client.Admit(context.Background(), grant, op, admissionChannels2(op.Exec))
	if err == nil || decision != 0 {
		t.Fatal("client admitted without server response")
	}
	result := <-done
	if result.err == nil || result.decision != 0 {
		t.Fatal("policy-refused receipt accepted", result.decision, result.err)
	}
}

func TestAdmissionExchange2ResponseGrantExpiry(t *testing.T) {
	p := newAdmissionPair2(t)
	grant := receive2Grant()
	grant.Expires = time.Now().Add(50 * time.Millisecond)
	op := seedRequest(ExecSandbox)
	done := make(chan serverAdmissionResult2, 1)
	go func() {
		receipt, err := p.server.Next(context.Background(), grant)
		if err != nil {
			done <- serverAdmissionResult2{err: err}
			return
		}
		time.Sleep(80 * time.Millisecond)
		decision, err := p.server.Respond(context.Background(), true)
		done <- serverAdmissionResult2{receipt: receipt, decision: decision, err: err}
	}()
	decision, err := p.client.Admit(context.Background(), grant, op, admissionChannels2(op.Exec))
	if err == nil || decision != 0 {
		t.Fatal("client succeeded beyond grant")
	}
	result := <-done
	if result.err == nil || result.decision != 0 {
		t.Fatal("server committed expired response", result.decision, result.err)
	}
}

func TestTLSInteropAdmission2ClientCap(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	p := startCTLS(t, false, client.identity(server), "loop-v2-ready2-agree-client-cap")
	binding, _, available, _, _ := hello2Seed()
	ctx, cancel := context.WithTimeout(context.Background(), 8*time.Second)
	defer cancel()
	stream, err := Establish2(ctx, p.raw, true, server.identity(client), binding, available)
	if err != nil {
		t.Fatal(err)
	}
	s, err := admissionServerFromStream2(stream, binding)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { s.Close() })
	start := time.Now()
	receipt, err := s.Next(context.Background(), receive2Grant())
	if err != nil || !receipt.Permitted() {
		t.Fatal("C capped request", err)
	}
	p.wait(t, 0)
	if p.out.String() != "authenticated\nexpired\n" || time.Since(start) < 4900*time.Millisecond {
		t.Fatal("C admission reply cap", time.Since(start), p.out.String())
	}
}

func TestTLSInteropAdmission2ClientRejectsWrongReference(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	p := startCTLS(t, false, client.identity(server), "loop-v2-ready2-agree-client-expect-badreply")
	binding, _, available, _, _ := hello2Seed()
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	stream, err := Establish2(ctx, p.raw, true, server.identity(client), binding, available)
	if err != nil {
		t.Fatal(err)
	}
	s, err := admissionServerFromStream2(stream, binding)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { s.Close() })
	receipt, err := s.Next(context.Background(), receive2Grant())
	if err != nil {
		t.Fatal(err)
	}
	ref := receipt.Reference()
	ref.Digest[0] ^= 1
	if sendAdmissionTestReply2(s, ref, AdmissionAccept2, ref.Key.Request, 2) != nil {
		t.Fatal("send malformed reference")
	}
	p.wait(t, 0)
	if p.out.String() != "authenticated\nrejected\n" {
		t.Fatal("C client accepted wrong reference", p.out.String())
	}
}
