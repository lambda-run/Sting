package vmwire

import (
	"context"
	"fmt"
	"os"
	"testing"
	"time"
)

func TestTLSInteropAdmission2Faults(t *testing.T) {
	helper := os.Getenv("STING_VMTLS_TEST_ADMISSION2_FAULT_PEER")
	if helper == "" {
		t.Skip("C admission2 fault peer not configured")
	}
	t.Setenv("STING_VMTLS_TEST_PEER", helper)
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, mode := range []string{"werror", "wover", "wzero", "wpartial", "late"} {
		t.Run("server-"+mode, func(t *testing.T) {
			p := startCTLS(t, true, server.identity(client), "loop-v2-ready2-agree-server-expect-failure-"+mode)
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
			decision, err := c.Admit(context.Background(), grant, op, admissionChannels2(op.Exec))
			if mode == "late" {
				// A full response can cross with the server's final local expiry;
				// either exact acceptance or terminal close is valid ambiguity.
				if err == nil && decision != AdmissionAccept2 {
					t.Fatal("unexpected late response decision", decision)
				}
			} else if err == nil || decision != 0 {
				t.Fatal("client committed after C response failure", decision, err)
			}
			r := typedRequest2(t, op)
			r.Request, r.Plan.key.Request = 1, 1
			payload, err := r.Encode()
			if err != nil {
				t.Fatal(err)
			}
			ref, err := ReferenceRequest2(payload)
			if err != nil {
				t.Fatal(err)
			}
			p.wait(t, 0)
			outcome := "rejected"
			if mode == "late" {
				outcome = "expired"
			}
			expected := fmt.Sprintf("authenticated\nrequest:1:%x\n%s\n", ref.Digest, outcome)
			if p.out.String() != expected {
				t.Fatal("C server fault transcript", p.out.String())
			}
		})
	}
	for _, mode := range []string{"werror", "wover", "wzero", "wpartial", "rzero", "rover", "late"} {
		t.Run("client-"+mode, func(t *testing.T) {
			p := startCTLS(t, false, client.identity(server), "loop-v2-ready2-agree-client-expect-failure-"+mode)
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
			writeFailure := mode == "werror" || mode == "wover" || mode == "wzero" || mode == "wpartial"
			if writeFailure {
				if err == nil {
					t.Fatal("Go server received request after C request-write failure")
				}
			} else {
				if err != nil || !receipt.Permitted() {
					t.Fatal("C client request", mode, err)
				}
				decision, err := s.Respond(context.Background(), true)
				// The C peer can close before Go completes its response write.
				// Either a complete response or a terminal write failure is valid;
				// no successful decision may be invented after an error.
				if err == nil && decision != AdmissionAccept2 || err != nil && decision != 0 {
					t.Fatal("Go response for C reply-read fault", decision, err)
				}
			}
			p.wait(t, 0)
			outcome := "rejected"
			if mode == "late" {
				outcome = "expired"
			}
			expected := "authenticated\n" + outcome + "\n"
			if p.out.String() != expected {
				t.Fatal("C client fault transcript", p.out.String())
			}
		})
	}
}
