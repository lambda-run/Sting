package vmwire

import (
	"context"
	"fmt"
	"testing"
	"time"
)

func recvData2(t *testing.T, d *ChannelData2, kind Kind, channel uint32, credit uint64, text string) {
	t.Helper()
	var got ChannelEvent2
	err := d.Receive(context.Background(), func(event ChannelEvent2) error {
		got = event
		got.Data = append([]byte(nil), event.Data...)
		return nil
	})
	if err != nil {
		t.Fatalf("receive kind %d channel %d: %v", kind, channel, err)
	}
	if got.Kind != kind || got.Channel != channel {
		t.Fatalf("received kind/channel %d/%d want %d/%d", got.Kind, got.Channel, kind, channel)
	}
	if kind == Data && string(got.Data) != text {
		t.Fatalf("data %q want %q", got.Data, text)
	}
	if kind == Credit2 && got.Credit != credit {
		t.Fatalf("credit %d want %d", got.Credit, credit)
	}
	if kind != Data && kind != Credit2 && len(got.Data) != 0 {
		t.Fatalf("non-data event carries %d bytes", len(got.Data))
	}
}

func clientDataScript2(t *testing.T, d *ChannelData2) {
	t.Helper()
	ctx := context.Background()
	recvData2(t, d, Credit2, 1, 4, "")
	err := d.SendData(ctx, 1, []byte("ping"))
	if err != nil {
		t.Fatal("client stdin data", err)
	}
	err = d.SendEnd(ctx, 1)
	if err != nil {
		t.Fatal("client stdin eof", err)
	}
	err = d.GrantCredit(ctx, 2, 4)
	if err != nil {
		t.Fatal("client stdout credit", err)
	}
	recvData2(t, d, Drained2, 1, 0, "")
	recvData2(t, d, Data, 2, 0, "pong")
	recvData2(t, d, End, 2, 0, "")
	err = d.SendDrained(ctx, 2)
	if err != nil {
		t.Fatal("client stdout drained", err)
	}
	err = d.GrantCredit(ctx, 3, 4)
	if err != nil {
		t.Fatal("client stderr credit", err)
	}
	recvData2(t, d, Data, 3, 0, "oops")
	recvData2(t, d, End, 3, 0, "")
	err = d.SendDrained(ctx, 3)
	if err != nil {
		t.Fatal("client stderr drained", err)
	}
	if !d.LocallyEnded() || !d.ChannelsSettled() {
		t.Fatal("client settlement flags not reached")
	}
}

func serverDataScript2(t *testing.T, d *ChannelData2) {
	t.Helper()
	ctx := context.Background()
	err := d.GrantCredit(ctx, 1, 4)
	if err != nil {
		t.Fatal("server stdin credit", err)
	}
	recvData2(t, d, Data, 1, 0, "ping")
	recvData2(t, d, End, 1, 0, "")
	err = d.SendDrained(ctx, 1)
	if err != nil {
		t.Fatal("server stdin drained", err)
	}
	recvData2(t, d, Credit2, 2, 4, "")
	err = d.SendData(ctx, 2, []byte("pong"))
	if err != nil {
		t.Fatal("server stdout data", err)
	}
	err = d.SendEnd(ctx, 2)
	if err != nil {
		t.Fatal("server stdout eof", err)
	}
	recvData2(t, d, Drained2, 2, 0, "")
	recvData2(t, d, Credit2, 3, 4, "")
	err = d.SendData(ctx, 3, []byte("oops"))
	if err != nil {
		t.Fatal("server stderr data", err)
	}
	err = d.SendEnd(ctx, 3)
	if err != nil {
		t.Fatal("server stderr eof", err)
	}
	recvData2(t, d, Drained2, 3, 0, "")
	if !d.LocallyEnded() || !d.ChannelsSettled() {
		t.Fatal("server settlement flags not reached")
	}
}

func expectedRequestReference2(t *testing.T, op BrokerRequest) string {
	t.Helper()
	r := typedRequest2(t, op)
	r.Request = 1
	if op.Operation == ExecSandbox {
		r.Plan.key.Request = 1
	}
	payload, err := r.Encode()
	if err != nil {
		t.Fatal(err)
	}
	ref, err := ReferenceRequest2(payload)
	if err != nil {
		t.Fatal(err)
	}
	return fmt.Sprintf("request:1:%x\n", ref.Digest)
}

func TestTLSInteropData2Server(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	p := startCTLS(t, true, server.identity(client), "loop-v2-ready2-agree-server-data")
	binding, required, _, _, _ := hello2Seed()
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	stream, err := Establish2(ctx, p.raw, false, client.identity(server), binding, required)
	if err != nil {
		t.Fatal(err)
	}
	s, err := NewChannelSession2(stream, binding, false)
	if err != nil {
		t.Fatal(err)
	}
	c, err := NewAdmissionClient2(s)
	if err != nil {
		t.Fatal(err)
	}
	grant := receive2Grant()
	op := seedRequest(ExecSandbox)
	decision, err := c.Admit(context.Background(), grant, op, admissionChannels2(op.Exec))
	if err != nil || decision != AdmissionAccept2 {
		t.Fatal("C server admission", decision, err)
	}
	session, err := c.TakeSession()
	if err != nil {
		t.Fatal(err)
	}
	key := ChannelKey{Binding: binding, Target: op.Target, Request: 1}
	d, err := NewChannelData2(session, key)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { d.Close() })
	clientDataScript2(t, d)
	p.wait(t, 0)
	expected := "authenticated\n" + expectedRequestReference2(t, op) + "accepted\ndata-settled\n"
	if p.out.String() != expected {
		t.Fatalf("C data server:\n%s\nwant:\n%s\nstderr:\n%s", p.out.String(), expected, p.errout.String())
	}
}

func TestTLSInteropData2Client(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	p := startCTLS(t, false, client.identity(server), "loop-v2-ready2-agree-client-data")
	binding, _, available, _, _ := hello2Seed()
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	stream, err := Establish2(ctx, p.raw, true, server.identity(client), binding, available)
	if err != nil {
		t.Fatal(err)
	}
	s, err := NewChannelSession2(stream, binding, true)
	if err != nil {
		t.Fatal(err)
	}
	a, err := NewAdmissionServer2(s)
	if err != nil {
		t.Fatal(err)
	}
	grant := receive2Grant()
	receipt, err := a.Next(context.Background(), grant)
	if err != nil || !receipt.Permitted() {
		t.Fatal("C client receipt", err)
	}
	decision, err := a.Respond(context.Background(), true)
	if err != nil || decision != AdmissionAccept2 {
		t.Fatal("C client admission", decision, err)
	}
	session, err := a.TakeSession()
	if err != nil {
		t.Fatal(err)
	}
	key := receiptReferenceKey2(t, receipt)
	d, err := NewChannelData2(session, key)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { d.Close() })
	serverDataScript2(t, d)
	p.wait(t, 0)
	expected := "authenticated\naccepted\ndata-settled\n"
	if p.out.String() != expected {
		t.Fatalf("C data client:\n%s\nwant:\n%s\nstderr:\n%s", p.out.String(), expected, p.errout.String())
	}
}

func receiptReferenceKey2(t *testing.T, receipt *ReceivedRequest2) ChannelKey {
	t.Helper()
	reference := receipt.Reference()
	return ChannelKey{Binding: reference.Key.Binding, Target: reference.Key.Target, Request: reference.Key.Request}
}

// admissionClientOnly2 admits one exec request against a C server and returns
// the consumed client session without constructing a byte-phase owner.
func admissionClientOnly2(t *testing.T, p *cTLSPeer, identity TLSIdentity, binding Binding, required Contract2) *ChannelSession2 {
	t.Helper()
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	stream, err := Establish2(ctx, p.raw, false, identity, binding, required)
	if err != nil {
		t.Fatal(err)
	}
	s, err := NewChannelSession2(stream, binding, false)
	if err != nil {
		t.Fatal(err)
	}
	c, err := NewAdmissionClient2(s)
	if err != nil {
		t.Fatal(err)
	}
	op := seedRequest(ExecSandbox)
	decision, err := c.Admit(context.Background(), receive2Grant(), op, admissionChannels2(op.Exec))
	if err != nil || decision != AdmissionAccept2 {
		t.Fatal("C server admission", decision, err)
	}
	session, err := c.TakeSession()
	if err != nil {
		t.Fatal(err)
	}
	return session
}

func TestTLSInteropData2ServerRejects(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	binding, required, _, _, _ := hello2Seed()
	cases := []struct {
		name   string
		header func(*ChannelSession2) Header
		body   []byte
	}{
		{"no-credit", func(s *ChannelSession2) Header {
			return Header{Kind: Data, Length: 4, Channel: 1, Request: 1, Sequence: s.sequence}
		}, []byte("ping")},
		{"unknown-channel", func(s *ChannelSession2) Header {
			return Header{Kind: Data, Length: 1, Channel: 99, Request: 1, Sequence: s.sequence}
		}, []byte("x")},
		{"wrong-direction-credit", func(s *ChannelSession2) Header {
			return Header{Kind: Credit2, Length: 8, Channel: 1, Request: 1, Sequence: s.sequence}
		}, []byte{0, 0, 0, 0, 0, 0, 0, 4}},
		{"wrong-request", func(s *ChannelSession2) Header {
			return Header{Kind: Data, Length: 1, Channel: 1, Request: 2, Sequence: s.sequence}
		}, []byte("x")},
		{"wrong-sequence", func(s *ChannelSession2) Header {
			return Header{Kind: Data, Length: 1, Channel: 1, Request: 1, Sequence: s.sequence + 1}
		}, []byte("x")},
	}
	for _, test := range cases {
		t.Run(test.name, func(t *testing.T) {
			p := startCTLS(t, true, server.identity(client), "loop-v2-ready2-agree-server-data-bad")
			session := admissionClientOnly2(t, p, client.identity(server), binding, required)
			t.Cleanup(func() { session.Close() })
			rawFrame2(t, session, test.header(session), test.body)
			p.wait(t, 0)
			expected := "authenticated\n" + expectedRequestReference2(t, seedRequest(ExecSandbox)) + "accepted\nrejected\n"
			if p.out.String() != expected {
				t.Fatalf("C data server reject %s:\n%s\nwant:\n%s\nstderr:\n%s", test.name, p.out.String(), expected, p.errout.String())
			}
		})
	}
}

func admissionServerOnly2(t *testing.T, p *cTLSPeer, identity TLSIdentity, binding Binding, available Contract2) (*ChannelSession2, ChannelKey) {
	t.Helper()
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	stream, err := Establish2(ctx, p.raw, true, identity, binding, available)
	if err != nil {
		t.Fatal(err)
	}
	s, err := NewChannelSession2(stream, binding, true)
	if err != nil {
		t.Fatal(err)
	}
	a, err := NewAdmissionServer2(s)
	if err != nil {
		t.Fatal(err)
	}
	receipt, err := a.Next(context.Background(), receive2Grant())
	if err != nil || !receipt.Permitted() {
		t.Fatal("C client receipt", err)
	}
	decision, err := a.Respond(context.Background(), true)
	if err != nil || decision != AdmissionAccept2 {
		t.Fatal("C client admission", decision, err)
	}
	session, err := a.TakeSession()
	if err != nil {
		t.Fatal(err)
	}
	return session, receiptReferenceKey2(t, receipt)
}

func TestTLSInteropData2ClientRejects(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	binding, _, available, _, _ := hello2Seed()
	cases := []struct {
		name   string
		header func(*ChannelSession2) Header
		body   []byte
	}{
		{"no-credit", func(s *ChannelSession2) Header {
			return Header{Kind: Data, Length: 4, Channel: 2, Request: 1, Sequence: s.sequence}
		}, []byte("pong")},
		{"wrong-direction-credit", func(s *ChannelSession2) Header {
			return Header{Kind: Credit2, Length: 8, Channel: 3, Request: 1, Sequence: s.sequence}
		}, []byte{0, 0, 0, 0, 0, 0, 0, 4}},
	}
	for _, test := range cases {
		t.Run(test.name, func(t *testing.T) {
			p := startCTLS(t, false, client.identity(server), "loop-v2-ready2-agree-client-data-bad")
			session, _ := admissionServerOnly2(t, p, server.identity(client), binding, available)
			t.Cleanup(func() { session.Close() })
			rawFrame2(t, session, test.header(session), test.body)
			p.wait(t, 0)
			expected := "authenticated\naccepted\nrejected\n"
			if p.out.String() != expected {
				t.Fatalf("C data client reject %s:\n%s\nwant:\n%s\nstderr:\n%s", test.name, p.out.String(), expected, p.errout.String())
			}
		})
	}
}

func TestTLSInteropData2ClientLocalFailures(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	binding, _, available, _, _ := hello2Seed()
	for _, mode := range []string{"overdraw", "drained-before"} {
		t.Run(mode, func(t *testing.T) {
			p := startCTLS(t, false, client.identity(server), "loop-v2-ready2-agree-client-data-"+mode)
			session, _ := admissionServerOnly2(t, p, server.identity(client), binding, available)
			t.Cleanup(func() { session.Close() })
			p.wait(t, 0)
			expected := "authenticated\naccepted\nrejected\n"
			if p.out.String() != expected {
				t.Fatalf("C data client local failure %s:\n%s\nwant:\n%s\nstderr:\n%s", mode, p.out.String(), expected, p.errout.String())
			}
		})
	}
}

func TestTLSInteropData2ServerSequenceExhausted(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	binding, required, _, _, _ := hello2Seed()
	p := startCTLS(t, true, server.identity(client), "loop-v2-ready2-agree-server-data-sequence-exhausted")
	session := admissionClientOnly2(t, p, client.identity(server), binding, required)
	p.wait(t, 0)
	session.Close()
	expected := "authenticated\n" + expectedRequestReference2(t, seedRequest(ExecSandbox)) + "accepted\nrejected\n"
	if p.out.String() != expected {
		t.Fatalf("C data server sequence exhaustion:\n%s\nwant:\n%s\nstderr:\n%s", p.out.String(), expected, p.errout.String())
	}
}

func TestTLSInteropData2ClientSequenceExhausted(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	binding, _, available, _, _ := hello2Seed()
	p := startCTLS(t, false, client.identity(server), "loop-v2-ready2-agree-client-data-sequence-exhausted")
	session, _ := admissionServerOnly2(t, p, server.identity(client), binding, available)
	p.wait(t, 0)
	session.Close()
	expected := "authenticated\naccepted\nrejected\n"
	if p.out.String() != expected {
		t.Fatalf("C data client sequence exhaustion:\n%s\nwant:\n%s\nstderr:\n%s", p.out.String(), expected, p.errout.String())
	}
}

func TestTLSInteropData2CoalescedFrames(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	binding, required, available, _, _ := hello2Seed()
	for _, cServer := range []bool{true, false} {
		role := map[bool]string{true: "server", false: "client"}[cServer]
		t.Run(role, func(t *testing.T) {
			identity, local := client.identity(server), server.identity(client)
			if cServer {
				identity, local = local, identity
			}
			p := startCTLS(t, cServer, identity, "loop-v2-ready2-agree-"+role+"-data-coalesced")
			var session *ChannelSession2
			creditChannel, endChannel := uint32(1), uint32(2)
			expected := "authenticated\naccepted\ncoalesced\n"
			if cServer {
				session = admissionClientOnly2(t, p, local, binding, required)
				creditChannel, endChannel = 2, 1
				expected = "authenticated\n" + expectedRequestReference2(t, seedRequest(ExecSandbox)) + "accepted\ncoalesced\n"
			} else {
				session, _ = admissionServerOnly2(t, p, local, binding, available)
			}
			t.Cleanup(func() { session.Close() })
			credit, err := EncodeCredit2(4)
			if err != nil {
				t.Fatal(err)
			}
			end, err := EncodeHeader2(Header{Kind: End, Channel: endChannel, Request: 1, Sequence: session.sequence + 1})
			if err != nil {
				t.Fatal(err)
			}
			// A single Write produces one small TLS record with two application
			// frames; there is no later record to wake the second receive.
			rawFrame2(t, session, Header{Kind: Credit2, Length: 8, Channel: creditChannel, Request: 1, Sequence: session.sequence}, append(credit[:], end[:]...))
			p.wait(t, 0)
			if p.out.String() != expected {
				t.Fatalf("C coalesced frames:\n%s\nwant:\n%s\nstderr:\n%s", p.out.String(), expected, p.errout.String())
			}
		})
	}
}

func TestTLSInteropData2Lifecycle(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	binding, required, available, _, _ := hello2Seed()
	for _, cServer := range []bool{true, false} {
		role := map[bool]string{true: "server", false: "client"}[cServer]
		for _, mode := range []string{"arguments", "callback-chain", "stop-now", "stop-wait", "read-expiry", "read-cap", "wstall", "late-data", "truncated-data", "cross-credit", "drained-credit", "eof-race"} {
			t.Run(role+"-"+mode, func(t *testing.T) {
				identity, local := client.identity(server), server.identity(client)
				if cServer {
					identity, local = local, identity
				}
				p := startCTLS(t, cServer, identity, "loop-v2-ready2-agree-"+role+"-data-"+mode)
				var session *ChannelSession2
				var key ChannelKey
				prefix := "authenticated\naccepted\n"
				if cServer {
					session = admissionClientOnly2(t, p, local, binding, required)
					key = ChannelKey{Binding: binding, Target: seedRequest(ExecSandbox).Target, Request: 1}
					prefix = "authenticated\n" + expectedRequestReference2(t, seedRequest(ExecSandbox)) + "accepted\n"
				} else {
					session, key = admissionServerOnly2(t, p, local, binding, available)
				}
				d, err := NewChannelData2(session, key)
				if err != nil {
					t.Fatal(err)
				}
				t.Cleanup(func() { d.Close() })
				ctx := context.Background()
				localSend, localReceive := uint32(2), uint32(1)
				if cServer {
					localSend, localReceive = 1, 2
				}
				outcome := "rejected"
				switch mode {
				case "arguments":
					outcome = "arguments"
				case "stop-now", "stop-wait":
					outcome = "cancelled"
				case "read-expiry", "read-cap", "wstall":
					outcome = "expired"
				case "callback-chain", "late-data", "truncated-data":
					recvData2(t, d, Credit2, localSend, 4, "")
					if mode == "truncated-data" {
						rawFrame2(t, d.session, Header{Kind: Data, Length: 4, Channel: localSend, Request: 1, Sequence: d.sequence}, []byte("p"))
						d.Close()
						break
					}
					if mode == "callback-chain" {
						// Deliver Data and End in one TLS record. The C callback
						// restarts receiving, retires its old completed pending handle,
						// then frees the owner from the second callback and reuses fd 3.
						end, err := EncodeHeader2(Header{Kind: End, Channel: localSend, Request: 1, Sequence: d.sequence + 1})
						if err != nil {
							t.Fatal(err)
						}
						rawFrame2(t, d.session, Header{Kind: Data, Length: 4, Channel: localSend, Request: 1, Sequence: d.sequence}, append([]byte("ping"), end[:]...))
						outcome = "callback-chain"
						break
					}
					err = d.SendData(ctx, localSend, []byte("ping"))
					if err != nil {
						t.Fatal(err)
					}
					err = d.SendEnd(ctx, localSend)
					if err != nil {
						t.Fatal(err)
					}
					recvData2(t, d, Drained2, localSend, 0, "")
					rawFrame2(t, d.session, Header{Kind: Data, Length: 1, Channel: localSend, Request: 1, Sequence: d.sequence}, []byte("x"))
				case "cross-credit", "drained-credit":
					recvData2(t, d, End, localReceive, 0, "")
					if mode == "drained-credit" {
						err = d.SendDrained(ctx, localReceive)
						if err != nil {
							t.Fatal(err)
						}
					}
					credit, err := EncodeCredit2(4)
					if err != nil {
						t.Fatal(err)
					}
					rawFrame2(t, d.session, Header{Kind: Credit2, Length: 8, Channel: localReceive, Request: 1, Sequence: d.sequence}, credit[:])
				case "eof-race":
					if cServer {
						err = d.SendEnd(ctx, 1)
						if err != nil {
							t.Fatal(err)
						}
						recvData2(t, d, End, 2, 0, "")
						recvData2(t, d, End, 3, 0, "")
						err = d.SendDrained(ctx, 2)
						if err != nil {
							t.Fatal(err)
						}
						err = d.SendDrained(ctx, 3)
						if err != nil {
							t.Fatal(err)
						}
						recvData2(t, d, Drained2, 1, 0, "")
					} else {
						err = d.SendEnd(ctx, 2)
						if err != nil {
							t.Fatal(err)
						}
						err = d.SendEnd(ctx, 3)
						if err != nil {
							t.Fatal(err)
						}
						recvData2(t, d, End, 1, 0, "")
						err = d.SendDrained(ctx, 1)
						if err != nil {
							t.Fatal(err)
						}
						recvData2(t, d, Drained2, 2, 0, "")
						recvData2(t, d, Drained2, 3, 0, "")
					}
					if !d.LocallyEnded() || !d.ChannelsSettled() {
						t.Fatal("crossed EOF/drain did not settle")
					}
					outcome = "data-settled"
				}
				p.wait(t, 0)
				expected := prefix + outcome + "\n"
				if p.out.String() != expected {
					t.Fatalf("C data lifecycle:\n%s\nwant:\n%s\nstderr:\n%s", p.out.String(), expected, p.errout.String())
				}
			})
		}
	}
}
