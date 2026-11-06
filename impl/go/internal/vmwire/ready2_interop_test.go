package vmwire

import (
	"bytes"
	"context"
	"os"
	"testing"
	"time"
)

func ready2Application(t *testing.T, stream *ReadyStream2, server bool) {
	t.Helper()
	stream.Conn.SetDeadline(time.Now().Add(2 * time.Second))
	kind := Request
	if server {
		kind = Reply
	}
	h, err := EncodeHeader2(Header{Kind: kind, Length: 1, Request: 1, Sequence: stream.NextSequence})
	if err != nil {
		t.Fatal(err)
	}
	write := func() {
		data := append(h[:], 'x')
		n, err := stream.Conn.Write(data)
		if err != nil || n != len(data) {
			t.Fatal("ready2 application write", err)
		}
	}
	if !server {
		write()
	}
	f, err := stream.Decoder.ReadFrame()
	if err != nil || f.Kind == kind || f.Request != 1 || f.Channel != 0 || !bytes.Equal(f.Payload, []byte{'x'}) {
		t.Fatal("ready2 continuous application read", err)
	}
	if server {
		write()
	}
}

func TestTLSInteropReady2Owners(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, cServer := range []bool{false, true} {
		for _, mode := range []string{"loop-v2-ready2-data", "loop-v2-ready2-retained", "loop-v2-ready2-cleanup"} {
			t.Run(mode+map[bool]string{true: "-C-server", false: "-C-client"}[cServer], func(t *testing.T) {
				binding, required, available, _, _ := hello2Seed()
				cID, goID, profile := client.identity(server), server.identity(client), available
				if cServer {
					cID, goID, profile = server.identity(client), client.identity(server), required
				}
				p := startCTLS(t, cServer, cID, mode)
				ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
				defer cancel()
				stream, err := Establish2(ctx, p.raw, !cServer, goID, binding, profile)
				if err != nil || stream.Agreement != required {
					t.Fatal("Go/C readiness2", err)
				}
				cancel()
				ready2Application(t, stream, !cServer)
				p.wait(t, 0)
				if p.out.String() != "authenticated\nready\n" {
					t.Fatal("missing separate authentication/readiness", p.out.String())
				}
			})
		}
	}
}

func TestTLSInteropReady2Admission(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, cServer := range []bool{false, true} {
		cID, goID := client.identity(server), server.identity(client)
		if cServer {
			cID, goID = server.identity(client), client.identity(server)
		}
		for _, mode := range []string{"reject-ready2", "loop-v2-ready2-invalid", "loop-v2-ready2-wrong-role", "v2-preauth-ready2", "reject-ready-role"} {
			p := startCTLS(t, cServer, cID, mode)
			if mode != "v2-preauth-ready2" {
				authenticate := AuthenticatedTLS2
				if mode == "reject-ready2" || mode == "reject-ready-role" {
					authenticate = AuthenticatedTLS
				}
				ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
				conn, err := authenticate(ctx, p.raw, !cServer, goID)
				cancel()
				if err != nil {
					t.Fatal(err)
				}
				conn.SetReadDeadline(time.Now().Add(time.Second))
				n, err := conn.Read(make([]byte, 1))
				if n != 0 || err == nil {
					t.Fatal("invalid admission exposed hello bytes")
				}
			}
			p.wait(t, 0)
			want := "authenticated\n"
			if mode == "v2-preauth-ready2" {
				want = ""
			}
			if p.out.String() != want {
				t.Fatal("invalid admission exposed readiness", p.out.String())
			}
		}
	}
}

func TestTLSInteropReady2FragmentationAndNonces(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, cServer := range []bool{false, true} {
		var previous [32]byte
		for round := 0; round < 2; round++ {
			cID, goID := client.identity(server), server.identity(client)
			c, s := helloPair2(t)
			local := s
			if cServer {
				cID, goID, local = server.identity(client), client.identity(server), c
			}
			p := startCTLS(t, cServer, cID, "loop-v2-ready2-data")
			ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
			t.Cleanup(cancel)
			conn, err := AuthenticatedTLS2(ctx, p.raw, !cServer, goID)
			if err != nil {
				t.Fatal(err)
			}
			conn.SetDeadline(time.Now().Add(2 * time.Second))
			decoder := NewDecoder2(conn)
			for !local.Ready() {
				f, err := local.Next()
				if err != nil {
					t.Fatal(err)
				}
				if f != nil {
					h, err := EncodeHeader2(f.Header)
					if err != nil {
						t.Fatal(err)
					}
					data := append(h[:], f.Payload...)
					// In round 1, place application bytes in the final hello TLS
					// write; in round 0, split every header/payload byte.
					if cServer && round == 1 && f.Payload[1] == 3 {
						app, err := EncodeHeader2(Header{Kind: Request, Length: 1, Request: 1, Sequence: 3})
						if err != nil {
							t.Fatal(err)
						}
						data = append(data, append(app[:], 'x')...)
					}
					for len(data) != 0 {
						part := data
						if round == 0 {
							part = part[:1]
						}
						n, err := conn.Write(part)
						if err != nil || n != len(part) {
							t.Fatal("fragmented hello2 write", err)
						}
						data = data[n:]
					}
					if local.Sent() != nil {
						t.Fatal("hello2 commit")
					}
					if local.Ready() {
						break
					}
				}
				incoming, err := decoder.ReadFrame()
				if err != nil || local.Receive(incoming) != nil {
					t.Fatal("hello2 read", err)
				}
			}
			nonce := local.base.msg.client
			if cServer {
				nonce = local.base.msg.server
			}
			if !nonzero(nonce[:]) || nonce == previous {
				t.Fatal("C nonce zero/reused")
			}
			previous = nonce
			stream := &ReadyStream2{Conn: conn, Decoder: decoder, NextSequence: 2}
			if cServer {
				stream.NextSequence = 3
				if round == 1 {
					f, err := decoder.ReadFrame()
					if err != nil || f.Sequence != 2 || f.Kind != Reply || !bytes.Equal(f.Payload, []byte{'x'}) {
						t.Fatal("coalesced C application", err)
					}
				} else {
					ready2Application(t, stream, false)
				}
			} else {
				ready2Application(t, stream, true)
			}
			p.wait(t, 0)
			cancel()
		}
	}
}

func TestTLSInteropReady2FailureLifecycle(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, mode := range []string{"loop-v2-ready2-cancel", "loop-v2-ready2-cancel-immediate", "loop-v2-ready2-deadline", "loop-v2-ready2-reject"} {
		p := startCTLS(t, true, server.identity(client), mode)
		ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
		conn, err := AuthenticatedTLS2(ctx, p.raw, false, client.identity(server))
		cancel()
		if err != nil {
			t.Fatal(err)
		}
		start := time.Now()
		if mode == "loop-v2-ready2-reject" {
			h, err := EncodeHeader2(Header{Kind: Hello, Length: 65536, Sequence: 1})
			if err != nil {
				t.Fatal(err)
			}
			_, err = conn.Write(h[:]) // no payload: reject header before allocation/read
			if err != nil {
				t.Fatal(err)
			}
		}
		p.wait(t, 0)
		if mode == "loop-v2-ready2-deadline" && (time.Since(start) < 4900*time.Millisecond || time.Since(start) > 8*time.Second) {
			t.Fatal("C hello cap changed", time.Since(start))
		}
		conn.SetReadDeadline(time.Now().Add(time.Second))
		n, err := conn.Read(make([]byte, 1))
		if n != 0 || err == nil {
			t.Fatal("failed C hello leaked transport")
		}
		if p.out.String() != "authenticated\n" {
			t.Fatal("failed hello exposed readiness", p.out.String())
		}
	}
}

func TestTLSInteropReady2PartialConfirmation(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, cut := range []int{0, HeaderSize - 1, HeaderSize, HeaderSize + HelloSize2 - 1} {
		p := startCTLS(t, true, server.identity(client), "loop-v2-ready2-reject")
		ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
		conn, err := AuthenticatedTLS2(ctx, p.raw, false, client.identity(server))
		cancel()
		if err != nil {
			t.Fatal(err)
		}
		c, _ := helloPair2(t)
		f := helloNext2(t, c)
		h, _ := EncodeHeader2(f.Header)
		_, err = conn.Write(append(h[:], f.Payload...))
		if err != nil || c.Sent() != nil {
			t.Fatal("offer write", err)
		}
		ack, err := NewDecoder2(conn).ReadFrame()
		if err != nil || c.Receive(ack) != nil {
			t.Fatal("ack read", err)
		}
		f = helloNext2(t, c)
		h, _ = EncodeHeader2(f.Header)
		data := append(h[:], f.Payload...)
		if cut != 0 {
			_, err = conn.Write(data[:cut])
			if err != nil {
				t.Fatal(err)
			}
		}
		p.raw.Close()
		p.wait(t, 0)
		if p.out.String() != "authenticated\n" {
			t.Fatal("partial confirmation published readiness")
		}
	}
}

func TestTLSInteropReady2Faults(t *testing.T) {
	helper := os.Getenv("STING_VMTLS_TEST_READY2_FAULT_PEER")
	if helper == "" {
		t.Skip("set STING_VMTLS_TEST_READY2_FAULT_PEER for production-owner fault shims")
	}
	t.Setenv("STING_VMTLS_TEST_PEER", helper)
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, cServer := range []bool{false, true} {
		for _, fault := range []string{"watch-setup", "watch-again", "random-fail", "write-partial", "write-zero", "write-over", "write-error"} {
			t.Logf("C server=%v readiness fault=%s", cServer, fault)
			cID, goID := client.identity(server), server.identity(client)
			if cServer {
				cID, goID = server.identity(client), client.identity(server)
			}
			p := startCTLS(t, cServer, cID, "loop-v2-ready2-"+fault)
			ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
			if fault == "write-partial" {
				binding, required, available, _, _ := hello2Seed()
				profile := available
				if cServer {
					profile = required
				}
				s, err := Establish2(ctx, p.raw, !cServer, goID, binding, profile)
				if err != nil {
					cancel()
					t.Fatal("C short write exchange", err)
				}
				ready2Application(t, s, !cServer)
			} else {
				conn, err := AuthenticatedTLS2(ctx, p.raw, !cServer, goID)
				if err != nil {
					cancel()
					t.Fatal(err)
				}
				if cServer && (fault == "write-zero" || fault == "write-over" || fault == "write-error") {
					c, _ := helloPair2(t)
					f := helloNext2(t, c)
					h, _ := EncodeHeader2(f.Header)
					_, err = conn.Write(append(h[:], f.Payload...))
					if err != nil {
						cancel()
						t.Fatal(err)
					}
				}
				if cServer && fault == "watch-again" {
					// Wake the server's initial read watch, then force AGAIN
					// with an incomplete header so re-registration is exercised.
					_, err = conn.Write([]byte{'S'})
					if err != nil {
						cancel()
						t.Fatal(err)
					}
				}
			}
			cancel()
			p.wait(t, 0)
			want := "authenticated\n"
			if fault == "write-partial" {
				want += "ready\n"
			}
			if p.out.String() != want {
				t.Fatal("C fault exposed readiness", cServer, fault, p.out.String())
			}
		}
	}
}
