package vmwire

import (
	"context"
	"fmt"
	"testing"
	"time"
)

func admissionClientFromStream2(stream *ReadyStream2, binding Binding) (*AdmissionClient2, error) {
	s, err := NewChannelSession2(stream, binding, false)
	if err != nil {
		return nil, err
	}
	return NewAdmissionClient2(s)
}

func admissionServerFromStream2(stream *ReadyStream2, binding Binding) (*AdmissionServer2, error) {
	s, err := NewChannelSession2(stream, binding, true)
	if err != nil {
		return nil, err
	}
	return NewAdmissionServer2(s)
}

func TestTLSInteropAdmission2Server(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, mode := range []string{"accept", "refuse", "policy-refuse", "duplicate", "refuse-next"} {
		t.Run(mode, func(t *testing.T) {
			p := startCTLS(t, true, server.identity(client), "loop-v2-ready2-agree-server-"+mode)
			binding, required, _, _, _ := hello2Seed()
			ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
			defer cancel()
			stream, err := Establish2(ctx, p.raw, false, client.identity(server), binding, required)
			if err != nil {
				t.Fatal(err)
			}
			c, err := admissionClientFromStream2(stream, binding)
			if err != nil {
				t.Fatal(err)
			}
			t.Cleanup(func() { c.Close() })
			grant := receive2Grant()
			op := seedRequest(ExecSandbox)
			count := 1
			if mode == "duplicate" || mode == "refuse-next" {
				count = 2
			}
			expected := "authenticated\n"
			for i := 0; i < count; i++ {
				r := typedRequest2(t, op)
				r.Request = uint64(i + 1)
				r.Plan.key.Request = r.Request
				payload, err := r.Encode()
				if err != nil {
					t.Fatal(err)
				}
				ref, err := ReferenceRequest2(payload)
				if err != nil {
					t.Fatal(err)
				}
				expected += fmt.Sprintf("request:%d:%x\n", ref.Key.Request, ref.Digest)
				decision, err := c.Admit(context.Background(), grant, op, admissionChannels2(op.Exec))
				want := AdmissionAccept2
				if mode == "refuse" || mode == "policy-refuse" || (mode == "refuse-next" && i == 0) || (i == 1 && mode != "refuse-next") {
					want = AdmissionRefuse2
				}
				if err != nil || decision != want {
					t.Fatal("C server decision", mode, i, decision, err)
				}
				if want == AdmissionAccept2 {
					expected += fmt.Sprintf("accepted\nusage:28672:3:1:%d\n", i+1)
				} else {
					expected += "refused\n"
					if i == 0 {
						expected += "usage:0:0:0:0\n"
					} else {
						expected += "usage:28672:3:1:1\n"
					}
				}
			}
			p.wait(t, 0)
			if p.out.String() != expected {
				t.Fatalf("C admission server:\n%s\nwant:\n%s", p.out.String(), expected)
			}
		})
	}
}

func TestTLSInteropAdmission2Client(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, mode := range []string{"accept", "refuse", "duplicate", "destroy", "refuse-next"} {
		t.Run(mode, func(t *testing.T) {
			p := startCTLS(t, false, client.identity(server), "loop-v2-ready2-agree-client-"+mode)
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
			grant := receive2Grant()
			count := 1
			if mode == "duplicate" || mode == "refuse-next" {
				count = 2
			}
			expected := "authenticated\n"
			for i := 0; i < count; i++ {
				receipt, err := s.Next(context.Background(), grant)
				if err != nil || !receipt.Permitted() {
					t.Fatal("C client receipt", mode, i, err)
				}
				op := seedRequest(ExecSandbox)
				if mode == "destroy" {
					op = seedRequest(DestroySandbox)
				}
				r := typedRequest2(t, op)
				r.Request = uint64(i + 1)
				if op.Operation == ExecSandbox {
					r.Plan.key.Request = r.Request
				}
				payload, err := r.Encode()
				if err != nil {
					t.Fatal(err)
				}
				ref, err := ReferenceRequest2(payload)
				if err != nil {
					t.Fatal(err)
				}
				if receipt.Reference() != ref {
					t.Fatal("C client canonical operation changed", mode, i)
				}
				accept := mode != "refuse" && !(mode == "refuse-next" && i == 0)
				decision, err := s.Respond(context.Background(), accept)
				want := AdmissionAccept2
				if mode == "refuse" || (mode == "refuse-next" && i == 0) || (i == 1 && mode != "refuse-next") {
					want = AdmissionRefuse2
				}
				if err != nil || decision != want {
					t.Fatal("Go server response", decision, err)
				}
				if want == AdmissionAccept2 {
					expected += "accepted\n"
				} else {
					expected += "refused\n"
				}
				if want == AdmissionAccept2 && mode != "destroy" {
					expected += fmt.Sprintf("usage:28672:3:1:%d\n", i+1)
				} else if i == 1 {
					expected += "usage:28672:3:1:1\n"
				} else {
					expected += "usage:0:0:0:0\n"
				}
			}
			p.wait(t, 0)
			if p.out.String() != expected {
				t.Fatalf("C admission client:\n%s\nwant:\n%s", p.out.String(), expected)
			}
		})
	}
}
