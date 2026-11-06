package vmwire

import (
	"bytes"
	"context"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"fmt"
	"math"
	"os"
	"strings"
	"testing"
	"time"
)

// Expectations come from the shared named request vectors and explicit transport
// scenarios, NOT from accepting the output of the decoder being tested.
type owningTranscript2 struct {
	name      string
	prefix    []byte // optional valid first request, refused under deny-all policy
	prefixRef RequestReference2
	packet    []byte
	ref       RequestReference2
	valid     bool
	eof       bool
}

func owningPacket2(t *testing.T, payload []byte) []byte {
	t.Helper()
	h, err := EncodeHeader2(Header{Kind: Request, Length: RequestPrefixSize2, Request: 1, Sequence: 3})
	if err != nil {
		t.Fatal(err)
	}
	// Deliberately do not run the header encoder over adversarial length/ID.
	binary.BigEndian.PutUint32(h[8:12], uint32(len(payload)))
	if len(payload) >= 64 && binary.BigEndian.Uint64(payload[56:64]) != 0 {
		copy(h[16:24], payload[56:64])
	}
	return append(h[:], payload...)
}

func owningTranscripts2(t *testing.T) []owningTranscript2 {
	t.Helper()
	var cases []owningTranscript2
	for _, v := range request2Corpus(t) {
		c := owningTranscript2{name: "payload-" + v.name, packet: owningPacket2(t, v.p), valid: v.ok}
		if v.ok {
			var err error
			c.ref, err = ReferenceRequest2(v.p)
			if err != nil {
				t.Fatal("invalid positive vector", v.name, err)
			}
		}
		cases = append(cases, c)
	}
	data, err := os.ReadFile("../../../../spec/vectors/vm-wire2.tsv")
	if err != nil {
		t.Fatal(err)
	}
	for _, line := range strings.Split(string(data), "\n") {
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		fields := strings.Split(line, "\t")
		if len(fields) != 3 {
			t.Fatal("invalid framing vector")
		}
		raw, err := hex.DecodeString(fields[2])
		if err != nil {
			t.Fatal(err)
		}
		// None of these header-only transcripts is a complete request envelope,
		// even when it is a valid local framing-codec vector.
		cases = append(cases, owningTranscript2{name: "framing-" + fields[0], packet: raw, eof: true})
	}
	packet, _ := requestPacket2(t, 1, 3)
	for n := 0; n < HeaderSize; n++ {
		cases = append(cases, owningTranscript2{name: fmt.Sprintf("tls-header-eof-%d", n), packet: bytes.Clone(packet[:n]), eof: true})
	}
	for n := HeaderSize; n < len(packet); n++ {
		cases = append(cases, owningTranscript2{name: fmt.Sprintf("tls-body-eof-%d", n-HeaderSize), packet: bytes.Clone(packet[:n]), eof: true})
	}
	for _, name := range []string{"repeated-id", "decreased-id", "after-max-id", "repeated-sequence", "skipped-sequence", "zero-sequence", "zero-request", "foreign-target-replay", "envelope-id", "v1-request", "request-channel"} {
		firstID := uint64(7)
		if name == "after-max-id" {
			firstID = math.MaxUint64
		}
		prefix, prefixRef := requestPacket2(t, firstID, 3)
		bad, _ := requestPacket2(t, 9, 4)
		switch name {
		case "repeated-id":
			binary.BigEndian.PutUint64(bad[16:24], 7)
			bad = bad[:HeaderSize]
		case "decreased-id", "after-max-id":
			binary.BigEndian.PutUint64(bad[16:24], 1)
			bad = bad[:HeaderSize]
		case "repeated-sequence":
			binary.BigEndian.PutUint64(bad[24:32], 3)
			bad = bad[:HeaderSize]
		case "skipped-sequence":
			binary.BigEndian.PutUint64(bad[24:32], 5)
			bad = bad[:HeaderSize]
		case "zero-sequence":
			clear(bad[24:32])
			bad = bad[:HeaderSize]
		case "zero-request":
			clear(bad[16:24])
			bad = bad[:HeaderSize]
		case "foreign-target-replay":
			r := typedRequest2(t, seedRequest(ExecSandbox))
			r.Request = 7
			r.Plan.key.Request = 7
			r.Operation.Target[0] ^= 1
			r.Plan.key.Target[0] ^= 1
			p, err := r.Encode()
			if err != nil {
				t.Fatal(err)
			}
			bad = owningPacket2(t, p)
			binary.BigEndian.PutUint64(bad[24:32], 4)
		case "envelope-id":
			binary.BigEndian.PutUint64(bad[16:24], 10)
		case "v1-request":
			bad[4] = 1
		case "request-channel":
			binary.BigEndian.PutUint32(bad[12:16], 1)
		}
		cases = append(cases, owningTranscript2{name: name, prefix: prefix, prefixRef: prefixRef, packet: bad})
	}
	return cases
}

func TestReceive2OwningCorpus(t *testing.T) {
	cases := owningTranscripts2(t)
	if len(cases) < 3100 {
		t.Fatal("incomplete owning transcript corpus", len(cases))
	}
	shards := 4
	total := len(cases)
	shard := os.Getenv("STING_RECEIVE2_CORPUS_SHARD")
	if shard != "" {
		n, err := fmt.Sscanf(shard, "%d", &shards)
		if err != nil || n != 1 || shards < 1 || shards > 32 {
			t.Fatal("invalid corpus shard count")
		}
		i := os.Getenv("STING_RECEIVE2_CORPUS_INDEX")
		if i != "" {
			var index int
			n, err := fmt.Sscanf(i, "%d", &index)
			if err != nil || n != 1 || index < 0 || index >= shards {
				t.Fatal("invalid corpus shard index")
			}
			var selected []owningTranscript2
			for k, c := range cases {
				if k%shards == index {
					selected = append(selected, c)
				}
			}
			cases = selected
		}
	}
	t.Run("Go", func(t *testing.T) {
		for i, c := range cases {
			t.Run(fmt.Sprintf("%04d-%s", i, c.name), func(t *testing.T) {
				f, r, _ := receiverFixture2(t)
				ledger := r.session.admission
				g := receive2Grant()
				g.Policy.Allowed = 0
				blob := append(bytes.Clone(c.prefix), c.packet...)
				wrote := make(chan error, 1)
				joined := false
				// Maximum envelopes exceed the socket buffer: read and write must
				// proceed together, with no abandoned writer on early rejection.
				t.Cleanup(func() {
					r.Close()
					if !joined {
						<-wrote
					}
				})
				go func() {
					var err error
					if len(blob) != 0 {
						_, err = f.peer.Write(blob)
					}
					if c.eof {
						f.peer.NetConn().Close()
					}
					wrote <- err
				}()
				ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
				defer cancel()
				var first *ReceivedRequest2
				if len(c.prefix) != 0 {
					var err error
					first, err = r.Next(ctx, g)
					if err != nil || first.Permitted() || first.Reference() != c.prefixRef {
						t.Fatal("prefix refusal", err)
					}
				}
				out, err := r.Next(ctx, g)
				if c.valid {
					if err != nil || out == nil || out.Permitted() || out.Reference() != c.ref || out.Header().Request != c.ref.Key.Request {
						t.Fatal("valid request did not produce exact refused receipt", err)
					}
					_, err = out.Request()
					if err != ErrRequest {
						t.Fatal("refused receipt exposed operation")
					}
					u, err := ledger.Usage()
					if err != nil || u != (AdmissionUsage{}) {
						t.Fatal("refusal reserved/changed ledger", u, err)
					}
					select {
					case <-f.raw.closed:
						t.Fatal("policy refusal closed live transport")
					default:
					}
				} else {
					if out != nil || err == nil || errors.Is(err, context.DeadlineExceeded) || r.session != nil {
						t.Fatal("malformed transcript did not terminally fence before timeout", err)
					}
					u, err := ledger.Usage()
					if err != nil || !u.Failed || u.Channels != 0 || u.Requests != 0 {
						t.Fatal("terminal transcript retained accounting", u, err)
					}
				}
				if first != nil && first.Reference() != c.prefixRef {
					t.Fatal("saved prefix receipt changed after terminal receive")
				}
				err = <-wrote
				joined = true
				if c.valid && err != nil {
					t.Fatal("valid transcript writer", err)
				}
			})
		}
	})
	t.Run("C", func(t *testing.T) {
		if os.Getenv("STING_VMTLS_TEST_PEER") == "" {
			t.Skip("C owning corpus requires TLS peer")
		}
		client := newTLSFixture(t, "frontend.sting.invalid", false)
		server := newTLSFixture(t, "broker.sting.invalid", false)
		for i, c := range cases {
			t.Run(fmt.Sprintf("%04d-%s", i, c.name), func(t *testing.T) {
				mode := "corpusbad"
				if c.valid {
					mode = "corpusok"
				}
				if len(c.prefix) != 0 {
					mode = "corpusreplay"
				}
				p := startCTLS(t, true, server.identity(client), "loop-v2-ready2-rx2-"+mode)
				binding, required, _, _, _ := hello2Seed()
				ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
				defer cancel()
				stream, err := Establish2(ctx, p.raw, false, client.identity(server), binding, required)
				if err != nil {
					t.Fatal(err)
				}
				t.Cleanup(func() { stream.Conn.NetConn().Close() })
				blob := append(bytes.Clone(c.prefix), c.packet...)
				if len(blob) != 0 {
					_, err = stream.Conn.Write(blob)
					if c.valid && err != nil {
						t.Fatal(err)
					}
				}
				if c.eof {
					stream.Conn.NetConn().Close()
				}
				p.wait(t, 0)
				expected := "authenticated\nreceiving\n"
				if len(c.prefix) != 0 {
					expected += fmt.Sprintf("refused:%d:%x\n", c.prefixRef.Key.Request, c.prefixRef.Digest)
				}
				if c.valid {
					expected += fmt.Sprintf("refused:%d:%x\n", c.ref.Key.Request, c.ref.Digest)
				} else {
					expected += "rejected\n"
				}
				if p.out.String() != expected {
					t.Fatalf("owning C transcript: %s; want %s", p.out.String(), expected)
				}
			})
		}
	})
	t.Logf("owning request-only transcript matrix: %d selected of %d total cases per configured implementation", len(cases), total)
}
