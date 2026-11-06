package vmwire

import (
	"context"
	"encoding/binary"
	"io"
	"os"
	"testing"
	"time"
)

func writeReady2Frame(t *testing.T, w io.Writer, f Frame) {
	t.Helper()
	h, err := EncodeHeader2(f.Header)
	if err != nil {
		t.Fatal(err)
	}
	p := append(h[:], f.Payload...)
	n, err := w.Write(p)
	if err != nil || n != len(p) {
		t.Fatal("hello2 full write", err)
	}
}

var malformedReady2Fields = []string{"session", "incarnation", "client-nonce", "server-nonce", "phase", "capabilities", "memory", "pids", "aggregate", "channel-window", "channel-count", "schema", "reserved", "version", "sequence", "header-kind", "header-size", "header-request", "header-channel"}

// Shared mutations exercise both owning drivers over actual TLS. Fresh peer
// nonce choices are not pre-agreed: zero/phase misuse is invalid there instead.
func malformedReady2Frame(t *testing.T, f Frame, phase, field string) []byte {
	t.Helper()
	switch field {
	case "session":
		f.Payload[8] ^= 1
	case "incarnation":
		f.Payload[24] ^= 1
	case "client-nonce":
		if phase == "offer" {
			clear(f.Payload[40:72])
		} else {
			f.Payload[40] ^= 1
		}
	case "server-nonce":
		if phase == "ack" {
			clear(f.Payload[72:104])
		} else {
			f.Payload[72] ^= 1
		}
	case "phase":
		f.Payload[1] = 4
	case "capabilities":
		f.Payload[110] ^= 8
	case "memory":
		if phase == "offer" {
			binary.BigEndian.PutUint64(f.Payload[112:120], 2<<20+1)
		} else {
			f.Payload[119] ^= 1
		}
	case "pids":
		if phase == "offer" {
			binary.BigEndian.PutUint32(f.Payload[120:124], 257)
		} else {
			f.Payload[123] ^= 1
		}
	case "aggregate":
		if phase == "offer" {
			binary.BigEndian.PutUint64(f.Payload[128:136], MaxWindowAggregate+1)
		} else {
			f.Payload[135] ^= 1
		}
	case "channel-window":
		if phase == "offer" {
			binary.BigEndian.PutUint32(f.Payload[136:140], MaxChannelWindow+1)
		} else {
			f.Payload[139] ^= 1
		}
	case "channel-count":
		if phase == "offer" {
			binary.BigEndian.PutUint16(f.Payload[140:142], MaxWindowChannels+1)
		} else {
			f.Payload[141] = 4
		}
	case "schema":
		f.Payload[0] = 1
	case "reserved":
		f.Payload[159] = 1
	}
	h, err := EncodeHeader2(f.Header)
	if err != nil {
		t.Fatal(err)
	}
	switch field {
	case "version":
		h[4] = 1
	case "sequence":
		h[31]++
	case "header-kind":
		h[5] = byte(Request)
	case "header-size":
		binary.BigEndian.PutUint32(h[8:12], 65536)
	case "header-request":
		h[23] = 1
	case "header-channel":
		h[15] = 1
	}
	if field == "header-size" {
		return h[:]
	} // require pre-payload refusal
	return append(h[:], f.Payload...)
}

func TestTLSInteropReady2MalformedTranscripts(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, phase := range []string{"offer", "ack", "confirm"} {
		for _, field := range malformedReady2Fields {
			t.Run(phase+"-"+field, func(t *testing.T) {
				cServer := phase != "ack"
				cID, goID := client.identity(server), server.identity(client)
				if cServer {
					cID, goID = server.identity(client), client.identity(server)
				}
				p := startCTLS(t, cServer, cID, "loop-v2-ready2-reject")
				ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
				defer cancel()
				conn, err := AuthenticatedTLS2(ctx, p.raw, !cServer, goID)
				if err != nil {
					t.Fatal(err)
				}
				conn.SetDeadline(time.Now().Add(2 * time.Second))
				c, s := helloPair2(t)
				local := c
				if !cServer {
					local = s
				}
				decoder := NewDecoder2(conn)
				if phase == "confirm" {
					offer := helloNext2(t, c)
					writeReady2Frame(t, conn, offer)
					if c.Sent() != nil {
						t.Fatal("offer commit")
					}
				}
				if phase != "offer" {
					f, err := decoder.ReadFrame()
					if err != nil || local.Receive(f) != nil {
						t.Fatal("pre-mutation hello", err)
					}
				}
				f := helloNext2(t, local)
				data := malformedReady2Frame(t, f, phase, field)
				n, err := conn.Write(data)
				if err != nil || n != len(data) {
					t.Fatal("malformed hello write", err)
				}
				p.wait(t, 0)
				if p.out.String() != "authenticated\n" {
					t.Fatal("malformed transcript reached readiness")
				}
			})
		}
	}
}

func TestTLSInteropReady2ClientCap(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	p := startCTLS(t, false, client.identity(server), "loop-v2-ready2-deadline")
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	conn, err := AuthenticatedTLS2(ctx, p.raw, true, server.identity(client))
	cancel()
	if err != nil {
		t.Fatal(err)
	}
	start := time.Now()
	conn.SetReadDeadline(time.Now().Add(2 * time.Second))
	_, err = NewDecoder2(conn).ReadFrame() // consume offer, never acknowledge
	if err != nil {
		t.Fatal(err)
	}
	p.wait(t, 0)
	if time.Since(start) < 4900*time.Millisecond || time.Since(start) > 8*time.Second {
		t.Fatal("client hello cap changed", time.Since(start))
	}
	if p.out.String() != "authenticated\n" {
		t.Fatal("unacknowledged offer reached readiness")
	}
}

func TestTLSInteropReady2SocketPressure(t *testing.T) {
	helper := os.Getenv("STING_VMTLS_TEST_READY2_FAULT_PEER")
	if helper != "" {
		t.Setenv("STING_VMTLS_TEST_PEER", helper)
	}
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, cServer := range []bool{false, true} {
		for _, cancelPending := range []bool{false, true} {
			name := map[bool]string{false: "C-client", true: "C-server"}[cServer] + map[bool]string{false: "-deadline", true: "-cancel"}[cancelPending]
			t.Run(name, func(t *testing.T) {
				cID, goID := client.identity(server), server.identity(client)
				if cServer {
					cID, goID = server.identity(client), client.identity(server)
				}
				mode := "loop-v2-ready2-pressure-deadline"
				if cancelPending {
					mode = "loop-v2-ready2-pressure-cancel"
				}
				p := startCTLS(t, cServer, cID, mode)
				ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
				conn, err := AuthenticatedTLS2(ctx, p.raw, !cServer, goID)
				cancel()
				if err != nil {
					t.Fatal(err)
				}
				start := time.Now()
				if cServer {
					c, _ := helloPair2(t)
					writeReady2Frame(t, conn, helloNext2(t, c))
				}
				// Never read: fixture fills its real outbound socket to EAGAIN
				// after TLS auth with deliberate junk, then starts the real owner.
				// No successful/well-formed TLS stream is claimed by this fault.
				p.wait(t, 0)
				if !cancelPending && (time.Since(start) < 4900*time.Millisecond || time.Since(start) > 8*time.Second) {
					t.Fatal("write-pressure cap changed", time.Since(start))
				}
				if p.out.String() != "authenticated\n" {
					t.Fatal("backpressured hello reached readiness")
				}
			})
		}
	}
}

func TestTLSInteropReady2FinalExpiry(t *testing.T) {
	helper := os.Getenv("STING_VMTLS_TEST_READY2_FAULT_PEER")
	if helper == "" {
		t.Skip("set STING_VMTLS_TEST_READY2_FAULT_PEER for final-I/O clock injection")
	}
	t.Setenv("STING_VMTLS_TEST_PEER", helper)
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, cServer := range []bool{false, true} {
		cID, goID := client.identity(server), server.identity(client)
		local, peer := helloPair2(t)
		if cServer {
			cID, goID = server.identity(client), client.identity(server)
		} else {
			local = peer
		}
		p := startCTLS(t, cServer, cID, "loop-v2-ready2-final-expiry")
		ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
		conn, err := AuthenticatedTLS2(ctx, p.raw, !cServer, goID)
		if err != nil {
			cancel()
			t.Fatal(err)
		}
		_, err = negotiateHello2(ctx, conn, p.raw, local)
		cancel()
		// The peer may commit its own local readiness: this is not proof that
		// C accepted before expiry. Require C's independent result to be expired.
		if err != nil {
			t.Fatal("final expiry transcript failed before injection", err)
		}
		p.wait(t, 0)
		if p.out.String() != "authenticated\n" {
			t.Fatal("late C completion published readiness")
		}
	}
}

func TestTLSInteropReady2SIGPIPE(t *testing.T) {
	helper := os.Getenv("STING_VMTLS_TEST_READY2_FAULT_PEER")
	if helper != "" {
		t.Setenv("STING_VMTLS_TEST_PEER", helper)
	}
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, cServer := range []bool{false, true} {
		for _, suffix := range []string{"write-shutdown", "write-shutdown-pending"} {
			t.Logf("C server=%v readiness SIGPIPE=%s", cServer, suffix)
			cID, goID := client.identity(server), server.identity(client)
			if cServer {
				cID, goID = server.identity(client), client.identity(server)
			}
			p := startCTLS(t, cServer, cID, "loop-v2-ready2-"+suffix)
			ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
			conn, err := AuthenticatedTLS2(ctx, p.raw, !cServer, goID)
			cancel()
			if err != nil {
				t.Fatal(err)
			}
			if cServer {
				// Send a complete offer, so the server attempts its ACK on
				// the fixture's real write-shutdown socket (EPIPE).
				c, _ := helloPair2(t)
				writeReady2Frame(t, conn, helloNext2(t, c))
			}
			p.wait(t, 0)
			p.raw.Close()
			if p.out.String() != "authenticated\n" {
				t.Fatal("closed peer reached readiness")
			}
		}
	}
}

func TestTLSInteropReady2FinalConfirmation(t *testing.T) {
	helper := os.Getenv("STING_VMTLS_TEST_READY2_FAULT_PEER")
	if helper == "" {
		t.Skip("set STING_VMTLS_TEST_READY2_FAULT_PEER for phase-specific real TLS waits")
	}
	t.Setenv("STING_VMTLS_TEST_PEER", helper)
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, phase := range []string{"confirm-pressure", "confirm-read"} {
		for _, mode := range []string{"deadline", "cancel"} {
			t.Run(phase+"-"+mode, func(t *testing.T) {
				cServer := phase == "confirm-read"
				cID, goID := client.identity(server), server.identity(client)
				if cServer {
					cID, goID = server.identity(client), client.identity(server)
				}
				p := startCTLS(t, cServer, cID, "loop-v2-ready2-"+phase+"-"+mode)
				ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
				conn, err := AuthenticatedTLS2(ctx, p.raw, !cServer, goID)
				cancel()
				if err != nil {
					t.Fatal(err)
				}
				conn.SetDeadline(time.Now().Add(2 * time.Second))
				started := time.Now()
				c, s := helloPair2(t)
				local := s
				if cServer {
					local = c
					writeReady2Frame(t, conn, helloNext2(t, c))
					if c.Sent() != nil {
						t.Fatal("offer commit")
					}
				}
				frame, err := NewDecoder2(conn).ReadFrame()
				if err != nil || local.Receive(frame) != nil {
					t.Fatal("final-phase preparation", err)
				}
				if !cServer {
					// Deliver a valid ACK, then stop reading. The narrow shim
					// fills the real socket only at C's confirmation write and
					// requires real OpenSSL WANT_WRITE + a registered write watch.
					writeReady2Frame(t, conn, helloNext2(t, s))
				} // C server waits for confirmation: deliberately do not send it.
				p.wait(t, 0)
				elapsed := time.Since(started)
				if mode == "deadline" && (elapsed < HelloTimeout-100*time.Millisecond || elapsed > HelloTimeout+2*time.Second) {
					t.Fatal("final-phase cap changed", elapsed)
				}
				if p.out.String() != "authenticated\n" {
					t.Fatal("blocked final phase published readiness", p.out.String())
				}
			})
		}
	}
}
