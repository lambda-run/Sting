package vmwire

import (
	"context"
	"testing"
	"time"
)

func TestTLSInteropReady2BoundChannels(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, cServer := range []bool{false, true} {
		for _, mode := range []string{"loop-v2-ready2-bound-close", "loop-v2-ready2-bound-fence", "loop-v2-ready2-bound-retained", "loop-v2-ready2-bound-count"} {
			t.Run(mode+map[bool]string{false: "-C-client", true: "-C-server"}[cServer], func(t *testing.T) {
				cID, goID := client.identity(server), server.identity(client)
				binding, required, available, _, _ := hello2Seed()
				profile := available
				if cServer {
					cID, goID, profile = server.identity(client), client.identity(server), required
				}
				p := startCTLS(t, cServer, cID, mode)
				ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
				defer cancel()
				stream, err := Establish2(ctx, p.raw, !cServer, goID, binding, profile)
				if err != nil {
					t.Fatal(err)
				}
				sequence := stream.NextSequence
				session, err := NewChannelSession2(stream, binding, !cServer)
				if err != nil {
					t.Fatal(err)
				}
				t.Cleanup(func() { session.Close() })
				cancel()
				// Private test-only framing access: neither public session API
				// exposes raw I/O, a decoder or mutable admission state.
				ready2Application(t, &ReadyStream2{Conn: session.owner.conn, Decoder: session.owner.decoder, NextSequence: sequence}, !cServer)
				p.wait(t, 0)
				if p.out.String() != "authenticated\nbound\n" {
					t.Fatal("C bound owner not reached", p.out.String())
				}
				session.owner.conn.SetReadDeadline(time.Now().Add(time.Second))
				n, err := session.owner.conn.Read(make([]byte, 1))
				if n != 0 || err == nil {
					t.Fatal("C close/fence did not close transport", err)
				}
				if session.Close() != nil {
					t.Fatal("bound Go close failed")
				}
			})
		}
	}
}
