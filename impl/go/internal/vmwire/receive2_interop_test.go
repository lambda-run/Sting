package vmwire

import (
	"context"
	"fmt"
	"math"
	"os"
	"strings"
	"testing"
	"time"
)

func TestTLSInteropReceive2Requests(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, mode := range []string{"allow", "replay", "preflight", "foreign", "fragment", "cutempty", "cuthead", "cutbody", "expiry", "stop", "setup", "cap", "role"} {
		t.Run(mode, func(t *testing.T) {
			cServer := mode != "role"
			cID, goID := server.identity(client), client.identity(server)
			binding, required, available, _, _ := hello2Seed()
			profile := required
			if !cServer {
				cID, goID, profile = client.identity(server), server.identity(client), available
			}
			p := startCTLS(t, cServer, cID, "loop-v2-ready2-rx2-"+mode)
			ctx, cancel := context.WithTimeout(context.Background(), 8*time.Second)
			defer cancel()
			stream, err := Establish2(ctx, p.raw, !cServer, goID, binding, profile)
			if err != nil {
				t.Fatal(err)
			}
			t.Cleanup(func() { stream.Conn.NetConn().Close() })
			expected := "authenticated\n"
			if mode != "setup" && mode != "role" {
				expected += "receiving\n"
			}
			switch mode {
			case "cutempty", "cuthead", "cutbody":
				packet, _ := requestPacket2(t, 1, 3)
				n := 0
				if mode == "cuthead" {
					n = HeaderSize - 1
				}
				if mode == "cutbody" {
					n = len(packet) - 1
				}
				if n > 0 {
					_, err = stream.Conn.Write(packet[:n])
					if err != nil {
						t.Fatal(err)
					}
				}
				stream.Conn.NetConn().Close()
				expected += "rejected\n"
			case "fragment":
				packet, ref := requestPacket2(t, 1, 3)
				for _, b := range packet {
					_, err = stream.Conn.Write([]byte{b})
					if err != nil {
						t.Fatal(err)
					}
				}
				expected += fmt.Sprintf("refused:1:%x\n", ref.Digest)
			case "allow", "replay":
				ids := []uint64{7, 9, math.MaxUint64}
				if mode == "replay" {
					ids = []uint64{7, 7}
				}
				var blob []byte
				for i, id := range ids {
					packet, ref := requestPacket2(t, id, uint64(3+i))
					if mode == "replay" && i == 1 {
						blob = append(blob, packet[:HeaderSize]...)
						expected += "rejected\n"
						continue
					}
					blob = append(blob, packet...)
					state := "permitted"
					if i == 0 {
						state = "refused"
					}
					expected += fmt.Sprintf("%s:%d:%x\n", state, id, ref.Digest)
				}
				// One coalesced TLS write exercises the already-buffered-plaintext
				// kick and continuous framing across separate owning receives.
				_, err = stream.Conn.Write(blob)
				if err != nil {
					t.Fatal(err)
				}
			case "preflight":
				h, err := EncodeHeader2(Header{Kind: Request, Length: MaxRequestSize2 + 1, Request: 1, Sequence: 3})
				if err != nil {
					t.Fatal(err)
				}
				_, err = stream.Conn.Write(h[:])
				if err != nil {
					t.Fatal(err)
				}
				expected += "rejected\n"
			case "foreign":
				packet, _ := requestPacket2(t, 1, 3)
				request, err := DecodeRequest2(packet[HeaderSize:])
				if err != nil {
					t.Fatal(err)
				}
				request.Operation.Session[0] ^= 1
				request.Plan.key.Binding.Session[0] ^= 1
				payload, err := request.Encode()
				if err != nil {
					t.Fatal(err)
				}
				copy(packet[HeaderSize:], payload)
				_, err = stream.Conn.Write(packet)
				if err != nil {
					t.Fatal(err)
				}
				expected += "rejected\n"
			case "expiry", "cap":
				expected += "expired\n"
			case "stop":
				expected += "stopped\n"
			}
			p.wait(t, 0)
			if p.out.String() != expected {
				t.Fatalf("C receive transcript:\n%s\nwant:\n%s", p.out.String(), expected)
			}
			stream.Conn.SetReadDeadline(time.Now().Add(time.Second))
			n, err := stream.Conn.Read(make([]byte, 1))
			if n != 0 || err == nil {
				t.Fatal("C receiver did not close owned transport")
			}
			if mode == "preflight" && strings.Contains(err.Error(), "timeout") {
				t.Fatal("preflight waited for unallocated payload")
			}
		})
	}
}

func TestTLSInteropReceive2WatchFaults(t *testing.T) {
	peer := os.Getenv("STING_VMTLS_TEST_RECEIVE2_FAULT_PEER")
	if peer == "" {
		t.Skip("C receive2 fault peer not configured")
	}
	t.Setenv("STING_VMTLS_TEST_PEER", peer)
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, mode := range []string{"watch1", "watch2", "late", "lateyes", "fzero", "ferror", "fover", "pzero", "perror", "pover", "hasherr"} {
		t.Run(mode, func(t *testing.T) {
			p := startCTLS(t, true, server.identity(client), "loop-v2-ready2-rx2-"+mode)
			binding, required, _, _, _ := hello2Seed()
			ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
			defer cancel()
			stream, err := Establish2(ctx, p.raw, false, client.identity(server), binding, required)
			if err != nil {
				t.Fatal(err)
			}
			t.Cleanup(func() { stream.Conn.NetConn().Close() })
			if mode == "late" || mode == "lateyes" || mode == "pzero" || mode == "perror" || mode == "pover" || mode == "hasherr" {
				packet, _ := requestPacket2(t, 1, 3)
				if mode == "pover" {
					h, err := EncodeHeader2(Header{Kind: Request, Length: MaxRequestSize2, Request: 1, Sequence: 3})
					if err != nil {
						t.Fatal(err)
					}
					packet = h[:]
				}
				_, err = stream.Conn.Write(packet)
				if err != nil {
					t.Fatal(err)
				}
			}
			p.wait(t, 0)
			expected := "authenticated\n"
			if mode == "late" || mode == "lateyes" {
				expected += "receiving\nexpired\n"
			} else if mode != "watch1" {
				expected += "receiving\nrejected\n"
			}
			if p.out.String() != expected {
				t.Fatal("C watch fault lifecycle", p.out.String())
			}
			stream.Conn.SetReadDeadline(time.Now().Add(time.Second))
			n, err := stream.Conn.Read(make([]byte, 1))
			if n != 0 || err == nil {
				t.Fatal("watch failure did not close transport")
			}
		})
	}
}
