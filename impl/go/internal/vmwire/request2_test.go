package vmwire

import (
	"bytes"
	"context"
	"encoding/binary"
	"fmt"
	"math"
	"math/rand"
	"os"
	"os/exec"
	"reflect"
	"sort"
	"strings"
	"testing"
	"time"
)

func typedRequest2(t testing.TB, op BrokerRequest) BrokerRequest2 {
	t.Helper()
	r := BrokerRequest2{Request: math.MaxUint64, Operation: op}
	if op.Operation == ExecSandbox {
		e := op.Exec
		lanes := []WindowChannel{{e.Stdin, 4096, WindowSend}, {e.Stdout, 8192, WindowReceive}}
		if !e.PTY {
			lanes = append(lanes, WindowChannel{e.Stderr, 16384, WindowReceive})
		}
		sort.Slice(lanes, func(i, j int) bool { return lanes[i].ID < lanes[j].ID })
		var err error
		r.Plan, err = NewChannelPlan2(ChannelKey{Binding: op.Binding, Target: op.Target, Request: r.Request}, lanes)
		if err != nil {
			t.Fatal(err)
		}
	}
	return r
}

func requestPolicy2(r BrokerRequest) RequestPolicy {
	p := RequestPolicy{Binding: r.Binding, Target: r.Target, Contract: Contract{RequiredIsolation, 1 << 28, 64}, Allowed: AllOperations, Baseline: r.Baseline}
	if r.Create != nil {
		p.Project, p.Environment, p.Contract = r.Create.Project, r.Create.Environment, r.Create.Contract
	}
	return p
}

func TestRequest2RoundTripPolicyAndOwnership(t *testing.T) {
	budget := ChannelBudget{MaxWindowAggregate, MaxChannelWindow, MaxWindowChannels}
	for op := CreateSandbox; op <= DiffSandbox; op++ {
		r := typedRequest2(t, seedRequest(op))
		b, err := r.Encode()
		if err != nil {
			t.Fatal(err)
		}
		decoded, err := DecodeRequest2(b)
		if err != nil || !reflect.DeepEqual(decoded, r) {
			t.Fatal("round trip", op, err)
		}
		if b[0] != 2 || b[1] != byte(op) || binary.BigEndian.Uint64(b[56:64]) != math.MaxUint64 || nonzero(b[68:80]) {
			t.Fatal("envelope layout")
		}
		_, err = DecodeRequest(b)
		if err != ErrRequest {
			t.Fatal("v1 accepted v2 envelope")
		}
		old, err := r.Operation.MarshalBinary()
		if err != nil {
			t.Fatal(err)
		}
		_, err = DecodeRequest2(old)
		if err != ErrRequest {
			t.Fatal("v2 accepted v1 envelope")
		}
		policy := requestPolicy2(r.Operation)
		if decoded.Check(policy, r.Request, budget) != nil {
			t.Fatal("valid policy denied")
		}
		for field := 0; field < 8; field++ {
			p, id, limit := policy, r.Request, budget
			switch field {
			case 0:
				p.Binding.Session[0] ^= 1
			case 1:
				p.Binding.Incarnation[0] ^= 1
			case 2:
				p.Target[0] ^= 1
			case 3:
				p.Allowed = 0
			case 4:
				p.Allowed = 0x80
			case 5:
				id--
			case 6:
				limit = ChannelBudget{}
			case 7:
				p.Contract = Contract{}
			}
			if decoded.Check(p, id, limit) != ErrRequest {
				t.Fatal("policy bypass", op, field)
			}
		}
		h := Header{Kind: Request, Length: uint32(len(b)), Request: r.Request, Sequence: 4}
		got, err := DecodeRequestFrame2(h, b)
		if err != nil || !reflect.DeepEqual(got, r) {
			t.Fatal("frame association", err)
		}
		h.Request--
		_, err = DecodeRequestFrame2(h, b)
		if err != ErrRequest {
			t.Fatal("header/request mismatch")
		}
		clear(b)
		if !reflect.DeepEqual(decoded, r) {
			t.Fatal("borrowed decoded strings")
		}
	}
	for _, pty := range []bool{false, true} {
		op := seedRequest(ExecSandbox)
		op.Exec.Stdin, op.Exec.Stdout = math.MaxUint32, 5 // roles need not be ID-sorted
		op.Exec.PTY = pty
		if pty {
			op.Exec.Stderr, op.Exec.Rows, op.Exec.Cols = 0, 24, 80
		}
		r := typedRequest2(t, op)
		b, err := r.Encode()
		if err != nil {
			t.Fatal(err)
		}
		decoded, err := DecodeRequest2(b)
		if err != nil || !reflect.DeepEqual(decoded, r) {
			t.Fatal("PTY/nonordered role round trip", err)
		}
		for _, limit := range []ChannelBudget{{8192, 8192, 3}, {32768, 4096, 8}, {32768, 32768, 1}} {
			if decoded.Check(requestPolicy2(op), r.Request, limit) != ErrRequest {
				t.Fatal("exec budget bypass", pty, limit)
			}
		}
	}
}

func request2Cases(t testing.TB) []requestVector {
	t.Helper()
	var cases []requestVector
	add := func(name string, r BrokerRequest2) []byte {
		b, err := r.Encode()
		if err != nil {
			t.Fatal(err)
		}
		cases = append(cases, requestVector{name, true, b})
		return b
	}
	for op := CreateSandbox; op <= DiffSandbox; op++ {
		add("operation", typedRequest2(t, seedRequest(op)))
	}
	for _, v := range requestVectors(t) {
		if !v.ok {
			continue
		}
		r, err := DecodeRequest(v.p)
		if err != nil {
			t.Fatal(err)
		}
		add("shared-body-"+v.name, typedRequest2(t, r))
	}
	op := seedRequest(ExecSandbox)
	op.Exec.PTY = true
	op.Exec.Stderr, op.Exec.Rows, op.Exec.Cols = 0, 24, 80
	add("pty", typedRequest2(t, op))
	op.Exec.Stdin, op.Exec.Stdout = math.MaxUint32, 5
	add("pty-maximum-id-nonordered-roles", typedRequest2(t, op))
	first := typedRequest2(t, seedRequest(DestroySandbox))
	first.Request = 1
	add("first-request", first)
	// Exact maximum body and one-byte overflow, with fixed-size plan overhead.
	maximum := seedRequest(ExecSandbox)
	maximum.Exec.Cwd, maximum.Exec.Env = "", nil
	maximum.Exec.Argv = []string{"x", strings.Repeat("x", 32768), strings.Repeat("x", 32768), strings.Repeat("x", 32768), strings.Repeat("x", 32719)}
	large := add("maximum-exec-body", typedRequest2(t, maximum))
	if binary.BigEndian.Uint32(large[4:8]) != MaxExecBytes {
		t.Fatal("not exact maximum exec body")
	}
	overflow := bytes.Clone(large)
	end := RequestPrefixSize2 + MaxExecBytes
	overflow = append(overflow[:end], append([]byte{'x'}, overflow[end:]...)...)
	binary.BigEndian.PutUint32(overflow[4:8], MaxExecBytes+1)
	cases = append(cases, requestVector{"body-overflow", false, overflow})
	maximum.Exec.Argv[4] += "x"
	_, err := typedRequest2(t, maximum).Encode()
	if err != ErrRequest {
		t.Fatal("constructed body overflow accepted")
	}
	r := typedRequest2(t, seedRequest(ExecSandbox))
	b := add("exec", r)
	body := int(binary.BigEndian.Uint32(b[4:8]))
	plan := RequestPrefixSize2 + body
	bad := func(name string, mutate func([]byte)) {
		v := bytes.Clone(b)
		mutate(v)
		cases = append(cases, requestVector{name, false, v})
	}
	for _, offset := range []int{2, 3, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79} {
		bad("reserved", func(v []byte) { v[offset] = 1 })
	}
	for _, version := range []byte{0, 1, 3, 255} {
		bad("schema", func(v []byte) { v[0] = version })
	}
	for _, operation := range []byte{0, 1, 3, 4, 5, 255} {
		bad("operation-body", func(v []byte) { v[1] = operation })
	}
	for _, offset := range []int{4, 64} {
		for _, n := range []uint32{0, 1, math.MaxUint32} {
			bad("length", func(v []byte) { binary.BigEndian.PutUint32(v[offset:], n) })
		}
	}
	for _, span := range [][2]int{{8, 24}, {24, 40}, {40, 56}, {56, 64}} {
		bad("zero-association", func(v []byte) { clear(v[span[0]:span[1]]) })
	}
	for _, offset := range []int{8, 24, 40, 56} {
		bad("plan-association", func(v []byte) { v[plan+offset] ^= 1 })
	}
	for i := 0; i < 3; i++ {
		bad("wrong-direction", func(v []byte) { v[plan+72+i*12] = 3 - v[plan+72+i*12] })
		bad("unreferenced-channel", func(v []byte) { binary.BigEndian.PutUint32(v[plan+64+i*12:], uint32(10+i)) })
		bad("zero-capacity", func(v []byte) { clear(v[plan+68+i*12 : plan+72+i*12]) })
	}
	for n := 0; n < len(b); n++ {
		cases = append(cases, requestVector{"truncated", false, bytes.Clone(b[:n])})
	}
	cases = append(cases, requestVector{"trailing", false, append(bytes.Clone(b), 0)})
	// Missing plan, and extra/missing lanes with corrected envelope lengths.
	v := bytes.Clone(b[:plan])
	clear(v[64:68])
	cases = append(cases, requestVector{"missing-plan", false, v})
	for _, count := range []int{2, 4} {
		v := make([]byte, plan+64+count*12)
		copy(v, b)
		binary.BigEndian.PutUint32(v[64:68], uint32(64+count*12))
		binary.BigEndian.PutUint16(v[plan+6:], uint16(count))
		if count == 4 {
			binary.BigEndian.PutUint32(v[plan+100:], 4)
			binary.BigEndian.PutUint32(v[plan+104:], 1)
			v[plan+108] = 1
		}
		cases = append(cases, requestVector{"lane-count", false, v})
	}
	// Non-exec operations cannot carry a well-formed proposal.
	destroy := typedRequest2(t, seedRequest(DestroySandbox))
	v, err = destroy.Encode()
	if err != nil {
		t.Fatal(err)
	}
	proposal, err := r.Plan.Encode()
	if err != nil {
		t.Fatal(err)
	}
	binary.BigEndian.PutUint32(v[64:68], uint32(len(proposal)))
	v = append(v, proposal...)
	cases = append(cases, requestVector{"nonexec-plan", false, v})
	return cases
}

// One reusable generation for codec AND actual owning-receiver checks. Named
// vectors retain independent expected results; bit/random cases add differential
// coverage without replacing those independent oracles.
func request2Corpus(t *testing.T) []requestVector {
	cases := request2Cases(t)
	corpus := append([]requestVector(nil), cases...)
	add := func(name string, b []byte) {
		_, err := DecodeRequest2(b)
		corpus = append(corpus, requestVector{name, err == nil, b})
	}
	_, seed := plan2Seed(t, 1, 1)
	add("standalone-plan", seed)
	base := cases[1].p
	for i := range base {
		for bit := byte(1); bit != 0; bit <<= 1 {
			v := bytes.Clone(base)
			v[i] ^= bit
			add(fmt.Sprintf("bit-%d-%d", i, bit), v)
		}
	}
	rng := rand.New(rand.NewSource(620))
	for i := 0; i < 500; i++ {
		b := make([]byte, rng.Intn(1024))
		rng.Read(b)
		add(fmt.Sprintf("random-%d", i), b)
	}
	return corpus
}

func TestRequest2MalformedAndInterop(t *testing.T) {
	corpus := request2Corpus(t)
	var input, expected bytes.Buffer
	for _, c := range corpus {
		b := c.p
		binary.Write(&input, binary.BigEndian, uint32(len(b)))
		input.Write(b)
		r, err := DecodeRequest2(b)
		if (err == nil) != c.ok {
			t.Fatalf("case %s acceptance: %v", c.name, err)
		}
		if err != nil {
			if !reflect.DeepEqual(r, BrokerRequest2{}) {
				t.Fatal("partial failure output")
			}
			expected.WriteByte(0)
			continue
		}
		out, err := r.Encode()
		if err != nil || !bytes.Equal(out, b) {
			t.Fatal("noncanonical round trip", err)
		}
		expected.WriteByte(1)
		expected.Write(out)
	}
	peer := os.Getenv("STING_VMREQUEST2_TEST_PEER")
	if peer == "" {
		t.Log("C request2 peer not configured; Go corpus checked")
		return
	}
	ctx, cancel := context.WithTimeout(context.Background(), 15*time.Second)
	defer cancel()
	cmd := exec.CommandContext(ctx, peer)
	cmd.Stdin = &input
	var diagnostics bytes.Buffer
	cmd.Stderr = &diagnostics
	out, err := cmd.Output()
	if err != nil {
		t.Fatalf("C peer: %v %s", err, &diagnostics)
	}
	if !bytes.Equal(out, expected.Bytes()) {
		t.Fatal("Go/C envelope disagreement")
	}
	t.Logf("Go/C agree on %d request2 records", len(corpus))
}

func TestRequest2HeaderAndInvalidValues(t *testing.T) {
	r := typedRequest2(t, seedRequest(ExecSandbox))
	for field := 0; field < 6; field++ {
		v := r
		switch field {
		case 0:
			v.Request = 0
		case 1:
			v.Request--
		case 2:
			v.Plan = ChannelPlan2{}
		case 3:
			v.Plan.lanes[0].Direction = WindowReceive
		case 4:
			v.Plan.count = 2
		case 5:
			v.Operation = seedRequest(DestroySandbox)
		}
		out, err := v.Encode()
		if err != ErrRequest || out != nil {
			t.Fatal("invalid constructed request", field, err)
		}
	}
	for _, h := range []Header{{}, {Kind: Request, Length: 79, Request: 1, Sequence: 1}, {Kind: Request, Length: MaxRequestSize2 + 1, Request: 1, Sequence: 1}, {Kind: Reply, Length: 80, Request: 1, Sequence: 1}, {Kind: Request, Length: 80, Sequence: 1}, {Kind: Request, Length: 80, Request: 1}} {
		if CheckRequestHeader2(h) != ErrRequest {
			t.Fatal("invalid header")
		}
	}
	for _, n := range []uint32{80, MaxRequestSize2} {
		if CheckRequestHeader2(Header{Kind: Request, Length: n, Request: 1, Sequence: 1}) != nil {
			t.Fatal("boundary header denied")
		}
	}
}

func FuzzRequest2(f *testing.F) {
	for op := CreateSandbox; op <= DiffSandbox; op++ {
		r := typedRequest2(f, seedRequest(op))
		b, err := r.Encode()
		if err != nil {
			f.Fatal(err)
		}
		f.Add(b)
	}
	f.Fuzz(func(t *testing.T, b []byte) {
		r, err := DecodeRequest2(b)
		if err != nil {
			if !reflect.DeepEqual(r, BrokerRequest2{}) {
				t.Fatal("partial error")
			}
			return
		}
		out, err := r.Encode()
		if err != nil || !bytes.Equal(out, b) {
			t.Fatal("noncanonical request2")
		}
	})
}
