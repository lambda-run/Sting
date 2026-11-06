package vmwire

import (
	"bytes"
	"context"
	"encoding/hex"
	"math"
	"math/rand"
	"os"
	"os/exec"
	"strings"
	"testing"
	"time"
)

func replyVectors(t testing.TB) []requestVector { return payloadVectors(t, "vm-reply.tsv", 50) }

func replyExpected(r BrokerReply) ReplyExpectation {
	return ReplyExpectation{Binding: r.Binding, Target: r.Target, Operation: r.Operation, Request: 17, MaxFiles: MaxDiffFiles, MaxBytes: math.MaxInt64}
}

func TestReplyVectors(t *testing.T) {
	for _, v := range replyVectors(t) {
		t.Run(v.name, func(t *testing.T) {
			r, err := DecodeReply(v.p)
			if !v.ok {
				if err != ErrReply || r != (BrokerReply{}) {
					t.Fatal("invalid reply accepted or output disclosed", err)
				}
				return
			}
			if err != nil {
				t.Fatal(err)
			}
			p, err := r.MarshalBinary()
			if err != nil || !bytes.Equal(p, v.p) {
				t.Fatal("noncanonical reply", err)
			}
			for i := range len(p) {
				_, err := DecodeReply(p[:i])
				if err != ErrReply {
					t.Fatal("truncation accepted", i)
				}
			}
			if v.name == "exit" && (r.Operation != ExecSandbox || r.Phase != ReplyCompleted || r.Outcome != ReplySuccess || r.Termination != Exited || r.ExitCode != 17) {
				t.Fatal("fixed exit semantics changed")
			}
			if v.name == "diff" && (r.Operation != DiffSandbox || r.Files != 3 || r.Bytes != 4096 || r.Manifest[0] != 0x44) {
				t.Fatal("fixed diff semantics changed")
			}
			h := Header{Kind: Reply, Length: ReplySize, Request: 17, Sequence: 2}
			expected := replyExpected(r)
			decoded, err := DecodeReplyFrame(h, p, expected)
			if err != nil || decoded != r {
				t.Fatal("expected reply rejected", err)
			}
			bad := []ReplyExpectation{expected, expected, expected, expected, expected, expected, expected, expected, expected}
			bad[0].Session[0] ^= 1
			bad[1].Incarnation[0] ^= 1
			bad[2].Target[0] ^= 1
			bad[3].Operation = r.Operation%4 + 1
			bad[4].Request++
			bad[5] = ReplyExpectation{}
			bad[6].MaxFiles++
			bad[7].MaxBytes++
			bad[8].Operation = 255
			for _, e := range bad {
				_, err := DecodeReplyFrame(h, p, e)
				if err != ErrReply {
					t.Fatal("unsolicited/mismatched/unbounded reply accepted")
				}
			}
			if r.Files > 0 {
				e := expected
				e.MaxFiles = r.Files - 1
				_, err := DecodeReplyFrame(h, p, e)
				if err != ErrReply {
					t.Fatal("file budget exceeded")
				}
			}
			if r.Bytes > 0 {
				e := expected
				e.MaxBytes = r.Bytes - 1
				_, err := DecodeReplyFrame(h, p, e)
				if err != ErrReply {
					t.Fatal("byte budget exceeded")
				}
			}
			clear(p)
			if decoded != r {
				t.Fatal("reply aliases caller bytes")
			}
		})
	}
}

func TestReplyEarlyHeader(t *testing.T) {
	for _, h := range []Header{
		{Kind: Reply, Length: 1, Request: 1, Sequence: 2},
		{Kind: Reply, Length: ReplySize - 1, Request: 1, Sequence: 2},
		{Kind: Reply, Length: ReplySize + 1, Request: 1, Sequence: 2},
		{Kind: Reply, Length: MaxPayload, Request: 1, Sequence: 2},
		{Kind: Request, Length: ReplySize, Request: 1, Sequence: 2},
	} {
		p, err := EncodeHeader(h)
		if err != nil {
			t.Fatal(err)
		}
		d := NewDecoder(bytes.NewReader(p[:]))
		d.seq.last = 1
		_, err = d.readFrame(CheckReplyHeader)
		if err != ErrReply {
			t.Fatal("reply not rejected before reading missing payload", err)
		}
		_, err = d.ReadFrame()
		if err != ErrFailed {
			t.Fatal("decoder revived after header rejection")
		}
	}
	for _, h := range []Header{{Kind: Reply, Length: ReplySize, Sequence: 2}, {Kind: Reply, Length: ReplySize, Request: 1}, {Kind: Reply, Length: ReplySize, Request: 1, Sequence: 2, Channel: 1}} {
		if CheckReplyHeader(h) != ErrReply {
			t.Fatal("invalid framing combination accepted")
		}
	}
}

func TestReplyEncoderValidation(t *testing.T) {
	rq := seedRequest(ExecSandbox)
	base := BrokerReply{Binding: rq.Binding, Target: rq.Target, Operation: ExecSandbox, Phase: ReplyCompleted, Outcome: ReplySuccess, Termination: Exited}
	for _, mutate := range []func(*BrokerReply){
		func(r *BrokerReply) { r.Session = [16]byte{} },
		func(r *BrokerReply) { r.Incarnation = [16]byte{} },
		func(r *BrokerReply) { r.Target = [16]byte{} },
		func(r *BrokerReply) { r.Operation = 0 },
		func(r *BrokerReply) { r.Operation = 255 },
		func(r *BrokerReply) { r.Phase = ReplyAccepted },
		func(r *BrokerReply) { r.Phase = 3 },
		func(r *BrokerReply) { r.Outcome = 0 },
		func(r *BrokerReply) { r.Outcome = ReplyFailed },
		func(r *BrokerReply) { r.Termination = 0 },
		func(r *BrokerReply) { r.Termination = Signaled; r.Signal = 65 },
		func(r *BrokerReply) { r.Signal = 9 },
		func(r *BrokerReply) { r.Files = 1 },
		func(r *BrokerReply) { r.Bytes = 1 },
		func(r *BrokerReply) { r.Manifest[0] = 1 },
	} {
		r := base
		mutate(&r)
		p, err := r.MarshalBinary()
		if err != ErrReply || p != nil {
			t.Fatal("invalid reply object encoded")
		}
	}
	_, err := (BrokerReply{}).MarshalBinary()
	if err != ErrReply {
		t.Fatal("default reply accepted")
	}
}

func TestReplyCDifferential(t *testing.T) {
	peer := os.Getenv("STING_VMREPLY_TEST_PEER")
	if peer == "" {
		t.Skip("run test-platform-vmreply for mandatory real C differential checks")
	}
	var inputs [][]byte
	var seeds [][]byte
	for _, v := range replyVectors(t) {
		inputs = append(inputs, v.p)
		if v.ok {
			seeds = append(seeds, v.p)
			for n := range len(v.p) {
				inputs = append(inputs, bytes.Clone(v.p[:n]))
			}
		}
	}
	random := rand.New(rand.NewSource(19))
	for range 4096 {
		p := bytes.Clone(seeds[random.Intn(len(seeds))])
		p[random.Intn(len(p))] ^= byte(1 << uint(random.Intn(8)))
		inputs = append(inputs, p)
	}
	var input strings.Builder
	for _, p := range inputs {
		input.WriteString(hex.EncodeToString(p))
		input.WriteByte('\n')
	}
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()
	cmd := exec.CommandContext(ctx, peer, "--check")
	cmd.Env = []string{"PATH=/nonexistent", "LC_ALL=C", "UBSAN_OPTIONS=halt_on_error=1", "ASAN_OPTIONS=halt_on_error=1"}
	cmd.Stdin = strings.NewReader(input.String())
	var stderr bytes.Buffer
	cmd.Stderr = &stderr
	output, err := cmd.Output()
	if err != nil || stderr.Len() != 0 {
		t.Fatal("C reply peer failed", err, stderr.String())
	}
	lines := strings.Split(strings.TrimSuffix(string(output), "\n"), "\n")
	if len(lines) != len(inputs) {
		t.Fatal("incomplete differential replies")
	}
	for i, p := range inputs {
		r, err := DecodeReply(p)
		want := "reject"
		if err == nil {
			q, encodeErr := r.MarshalBinary()
			if encodeErr != nil || !bytes.Equal(q, p) {
				t.Fatal("noncanonical Go reply")
			}
			want = "accept\t" + hex.EncodeToString(q)
		}
		if lines[i] != want {
			t.Fatal("Go/C reply disagreement", i)
		}
	}
}

func FuzzReply(f *testing.F) {
	for _, v := range replyVectors(f) {
		f.Add(v.p)
	}
	f.Fuzz(func(t *testing.T, p []byte) {
		r, err := DecodeReply(p)
		if err != nil {
			if err != ErrReply {
				t.Fatal("nonprivate reply error")
			}
			return
		}
		q, err := r.MarshalBinary()
		if err != nil || !bytes.Equal(p, q) {
			t.Fatal("noncanonical reply accepted")
		}
	})
}
