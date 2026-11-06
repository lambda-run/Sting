package vmwire

import (
	"os"
	"testing"
)

func TestTLSInteropData2Faults(t *testing.T) {
	helper := os.Getenv("STING_VMTLS_TEST_DATA2_FAULT_PEER")
	if helper == "" {
		t.Skip("C data2 fault peer not configured")
	}
	t.Setenv("STING_VMTLS_TEST_PEER", helper)
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	binding, required, available, _, _ := hello2Seed()
	for _, cServer := range []bool{true, false} {
		role := map[bool]string{true: "server", false: "client"}[cServer]
		for _, mode := range []string{"werror", "wzero", "wover", "wpartial", "rzero", "rover", "rpartial", "wlate", "rlate", "watch-first", "watch-next"} {
			t.Run(role+"-"+mode, func(t *testing.T) {
				identity, local := client.identity(server), server.identity(client)
				if cServer {
					identity, local = local, identity
				}
				p := startCTLS(t, cServer, identity, "loop-v2-ready2-agree-"+role+"-data-fault-"+mode)
				var session *ChannelSession2
				prefix := "authenticated\naccepted\n"
				channel := uint32(2)
				if cServer {
					session = admissionClientOnly2(t, p, local, binding, required)
					channel = 1
					prefix = "authenticated\n" + expectedRequestReference2(t, seedRequest(ExecSandbox)) + "accepted\n"
				} else {
					session, _ = admissionServerOnly2(t, p, local, binding, available)
				}
				t.Cleanup(func() { session.Close() })
				if mode == "rpartial" || mode == "rlate" {
					rawFrame2(t, session, Header{Kind: End, Channel: channel, Request: 1, Sequence: session.sequence}, nil)
				}
				p.wait(t, 0)
				outcome := "rejected"
				if mode == "wlate" || mode == "rlate" {
					outcome = "expired"
				}
				expected := prefix + outcome + "\n"
				if p.out.String() != expected {
					t.Fatalf("C data fault:\n%s\nwant:\n%s\nstderr:\n%s", p.out.String(), expected, p.errout.String())
				}
			})
		}
	}
}
