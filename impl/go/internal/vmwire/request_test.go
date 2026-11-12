package vmwire

import (
	"bufio"
	"bytes"
	"context"
	"encoding/hex"
	"fmt"
	"math/rand"
	"os"
	"os/exec"
	"strconv"
	"strings"
	"testing"
	"time"
)

type requestVector struct {
	name string
	ok   bool
	p    []byte
}

func requestVectors(t testing.TB) []requestVector {
	return payloadVectors(t, "vm-request.tsv", 60)
}

func payloadVectors(t testing.TB, name string, minimum int) []requestVector {
	t.Helper()
	f, err := os.Open("../../../../spec/vectors/" + name)
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	var vectors []requestVector
	previous := map[string][]byte{}
	s := bufio.NewScanner(f)
	for s.Scan() {
		if strings.HasPrefix(s.Text(), "#") {
			continue
		}
		fields := strings.Split(s.Text(), "\t")
		if len(fields) != 4 || (fields[1] != "ok" && fields[1] != "bad") {
			t.Fatal("invalid request vector")
		}
		var p []byte
		if strings.HasPrefix(fields[2], "@") {
			base, ok := previous[fields[2][1:]]
			if !ok {
				t.Fatal("unknown request base")
			}
			p = bytes.Clone(base)
		} else {
			p, err = hex.DecodeString(fields[2])
			if err != nil {
				t.Fatal(err)
			}
		}
		if fields[3] != "-" {
			for _, edit := range strings.Split(fields[3], ";") {
				key, value, ok := strings.Cut(edit, "=")
				if !ok {
					t.Fatal("invalid request edit")
				}
				if key == "size" {
					n, err := strconv.Atoi(value)
					if err != nil || n < 0 || n > RequestPrefixSize+MaxExecBytes+1 {
						t.Fatal("invalid request size")
					}
					q := make([]byte, n)
					copy(q, p)
					p = q
				} else {
					n, err := strconv.Atoi(key)
					if err != nil {
						t.Fatal(err)
					}
					q, err := hex.DecodeString(value)
					if err != nil || n < 0 || n+len(q) > len(p) {
						t.Fatal("invalid request edit offset")
					}
					copy(p[n:], q)
				}
			}
		}
		previous[fields[0]] = p
		vectors = append(vectors, requestVector{fields[0], fields[1] == "ok", p})
	}
	if s.Err() != nil || len(vectors) < minimum {
		t.Fatal("incomplete request corpus", s.Err())
	}
	return vectors
}

func seedRequest(op Operation) BrokerRequest {
	r := BrokerRequest{Operation: op}
	for i := range r.Session {
		r.Session[i], r.Incarnation[i], r.Target[i] = 0x11, 0x22, 0x33
	}
	switch op {
	case CreateSandbox:
		r.Create = &CreateRequest{Contract: Contract{RequiredIsolation, 1 << 28, 64}}
		for i := range r.Create.Project {
			r.Create.Project[i], r.Create.Environment[i] = 0x44, 0x55
		}
	case ExecSandbox:
		r.Exec = &ExecRequest{Stdin: 1, Stdout: 2, Stderr: 3, Cwd: "src", Argv: []string{"/bin/echo", "hi", ""}, Env: []EnvEntry{{"A", "one"}, {"Z", ""}}}
	case DiffSandbox:
		for i := range r.Baseline {
			r.Baseline[i] = 0x66
		}
	case CommitSandbox, LoadSandbox:
		r.Env = &EnvRequest{Name: "dev"}
	case ManageEnv:
		r.Manage = &ManageEnvRequest{Action: EnvDiff, Name: "dev", Name2: "prod"}
	}
	return r
}

func TestRequestVectors(t *testing.T) {
	for _, v := range requestVectors(t) {
		t.Run(v.name, func(t *testing.T) {
			r, err := DecodeRequest(v.p)
			if !v.ok {
				if err != ErrRequest {
					t.Fatal("invalid request accepted", err)
				}
				return
			}
			if err != nil {
				t.Fatal(err)
			}
			p, err := r.MarshalBinary()
			if err != nil || !bytes.Equal(p, v.p) {
				t.Fatal("noncanonical request re-encoding", err)
			}
			for i := range len(p) {
				_, err := DecodeRequest(p[:i])
				if err != ErrRequest {
					t.Fatal("truncated request accepted", i)
				}
			}
			h := Header{Kind: Request, Length: uint32(len(p)), Request: 1, Sequence: 3}
			_, err = DecodeRequestFrame(h, p)
			if err != nil {
				t.Fatal(err)
			}
			bad := []Header{h, h, h, h, h}
			bad[0].Kind = Reply
			bad[1].Request = 0
			bad[2].Channel = 1
			bad[3].Length++
			bad[4].Sequence = 0
			for _, header := range bad {
				_, err := DecodeRequestFrame(header, p)
				if err != ErrRequest {
					t.Fatal("wrong request header accepted")
				}
			}
		})
	}
	canonical := map[string]Operation{"create": CreateSandbox, "exec": ExecSandbox, "destroy": DestroySandbox, "diff": DiffSandbox,
		"commit": CommitSandbox, "load": LoadSandbox, "list": ListEnvs, "manage-diff": ManageEnv}
	for _, v := range requestVectors(t) {
		op, ok := canonical[v.name]
		if ok {
			p, err := seedRequest(op).MarshalBinary()
			if err != nil || !bytes.Equal(p, v.p) {
				t.Fatal("encoder differs from fixed shared bytes", v.name, err)
			}
		}
	}
}

func TestRequestPolicy(t *testing.T) {
	for op := CreateSandbox; op <= ManageEnv; op++ {
		r := seedRequest(op)
		p := RequestPolicy{Binding: r.Binding, Target: r.Target, Contract: Contract{RequiredIsolation, 1 << 28, 64}, Allowed: 1 << uint(op-1)}
		if r.Create != nil {
			p.Project, p.Environment = r.Create.Project, r.Create.Environment
		}
		p.Baseline = r.Baseline
		if r.Check(p) != nil || r.Check(RequestPolicy{}) != ErrRequest {
			t.Fatal("policy validation mismatch", op)
		}
		bad := []RequestPolicy{p, p, p, p, p, p, p}
		bad[0].Session[0] ^= 1
		bad[1].Incarnation[0] ^= 1
		bad[2].Target[0] ^= 1
		bad[3].Allowed = 0
		bad[4].Allowed = 1 << uint(op%8) // a different op's grant bit
		bad[5].Contract.Pids = 0
		bad[6].Allowed = (1 << uint(op-1)) ^ AllOperations
		for _, policy := range bad {
			if r.Check(policy) != ErrRequest {
				t.Fatal("untrusted binding/target/grant accepted", op)
			}
		}
		if op == CreateSandbox {
			wrong := p
			wrong.Project[0] ^= 1
			if r.Check(wrong) != ErrRequest {
				t.Fatal("changed project grant accepted")
			}
			wrong = p
			wrong.Environment[0] ^= 1
			if r.Check(wrong) != ErrRequest {
				t.Fatal("changed environment grant accepted")
			}
			p.Contract.MemoryBytes++
			if r.Check(p) != ErrRequest {
				t.Fatal("changed resource grant accepted")
			}
		}
		if op == DiffSandbox {
			p.Baseline[0] ^= 1
			if r.Check(p) != ErrRequest {
				t.Fatal("changed baseline grant accepted")
			}
		}
	}
}

func TestRequestBoundsAndOwnership(t *testing.T) {
	r := seedRequest(ExecSandbox)
	r.Exec.Cwd, r.Exec.Env = "", nil
	r.Exec.Argv = []string{"x", strings.Repeat("x", 32768), strings.Repeat("x", 32768), strings.Repeat("x", 32768), strings.Repeat("x", 32719)}
	p, err := r.MarshalBinary()
	if err != nil || len(p) != RequestPrefixSize+MaxExecBytes {
		t.Fatal("exact byte cap", len(p), err)
	}
	decoded, err := DecodeRequest(p)
	if err != nil {
		t.Fatal(err)
	}
	clear(p)
	if decoded.Exec.Argv[0] != "x" || len(decoded.Exec.Argv[4]) != 32719 {
		t.Fatal("decoded argument aliases mutable wire bytes")
	}
	r.Exec.Argv[4] += "x"
	_, err = r.MarshalBinary()
	if err != ErrRequest {
		t.Fatal("aggregate cap not enforced")
	}
	mutators := []func(*ExecRequest){
		func(e *ExecRequest) { e.Argv = nil },
		func(e *ExecRequest) { e.Argv[0] = "" },
		func(e *ExecRequest) { e.Argv[0] = "private-marker\x00" },
		func(e *ExecRequest) { e.Argv[0] = strings.Repeat("x", MaxExecString+1) },
		func(e *ExecRequest) { e.Argv = make([]string, MaxExecItems+1) },
		func(e *ExecRequest) { e.Env = make([]EnvEntry, MaxExecItems+1) },
		func(e *ExecRequest) { e.Cwd = strings.Repeat("a/", 64) + "a" },
		func(e *ExecRequest) { e.Cwd = strings.Repeat("x", 256) },
		func(e *ExecRequest) { e.Env = []EnvEntry{{"A=B", "value"}} },
		func(e *ExecRequest) { e.Env = []EnvEntry{{"A", "private-marker\x00"}} },
		func(e *ExecRequest) { e.Env = []EnvEntry{{"A", "1"}, {"A", "2"}} },
	}
	for _, mutate := range mutators {
		r := seedRequest(ExecSandbox)
		mutate(r.Exec)
		p, err := r.MarshalBinary()
		if err != ErrRequest || p != nil || strings.Contains(err.Error(), "private-marker") {
			t.Fatal("invalid object encoded or disclosed body")
		}
	}
	r = seedRequest(ExecSandbox)
	r.Exec.Argv = make([]string, MaxExecItems)
	for i := range r.Exec.Argv {
		r.Exec.Argv[i] = "x"
	}
	r.Exec.Env = make([]EnvEntry, MaxExecItems)
	for i := range r.Exec.Env {
		r.Exec.Env[i] = EnvEntry{fmt.Sprintf("V%03d", i), ""}
	}
	p, err = r.MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	_, err = DecodeRequest(p)
	if err != nil {
		t.Fatal("maximum item counts rejected", err)
	}
	r = seedRequest(ExecSandbox)
	r.Exec.Cwd = strings.Repeat("a", 64) + strings.Repeat("/"+strings.Repeat("a", 63), 63)
	r.Exec.Env = []EnvEntry{{strings.Repeat("A", 255), ""}}
	p, err = r.MarshalBinary()
	if err != nil || len(r.Exec.Cwd) != 4096 {
		t.Fatal("maximum cwd/name rejected", err)
	}
	_, err = DecodeRequest(p)
	if err != nil {
		t.Fatal(err)
	}
	r.Exec.Env[0].Name += "A"
	_, err = r.MarshalBinary()
	if err != ErrRequest {
		t.Fatal("overlong name accepted")
	}
	r.Exec.Env = nil
	r.Exec.Cwd += "a"
	_, err = r.MarshalBinary()
	if err != ErrRequest {
		t.Fatal("overlong cwd accepted")
	}
}

func TestRequestEarlyHeader(t *testing.T) {
	for _, length := range []uint32{1, RequestPrefixSize - 1, RequestPrefixSize + MaxExecBytes + 1, MaxPayload} {
		h := Header{Kind: Request, Length: length, Request: 1, Sequence: 3}
		p, err := EncodeHeader(h)
		if err != nil {
			t.Fatal(err)
		}
		reader := bytes.NewReader(p[:])
		d := NewDecoder(reader)
		// This is a fresh synthetic application-phase decoder, not a reset of
		// a real ready stream. Seed its already-consumed hello sequence.
		d.seq.last = 2
		_, err = d.readFrame(CheckRequestHeader)
		if err != ErrRequest || reader.Len() != 0 {
			t.Fatal("request size not rejected at header boundary", err)
		}
		_, err = d.ReadFrame()
		if err != ErrFailed {
			t.Fatal("request rejection reopened the decoder", err)
		}
	}
}

func TestRequestCwdValidationAllocation(t *testing.T) {
	for _, path := range []string{"", "src/lib", strings.Repeat("/", 4096)} {
		want := path != strings.Repeat("/", 4096)
		allocs := testing.AllocsPerRun(100, func() {
			if requestCwd(path) != want {
				t.Fatal("unexpected cwd result")
			}
		})
		if allocs != 0 {
			t.Fatal("cwd validation allocated component arrays", allocs)
		}
	}
}

func TestRequestCDifferential(t *testing.T) {
	peer := os.Getenv("STING_VMREQUEST_TEST_PEER")
	if peer == "" {
		t.Skip("run test-platform-vmrequest for mandatory real C differential checks")
	}
	var inputs [][]byte
	var seeds [][]byte
	for _, v := range requestVectors(t) {
		inputs = append(inputs, v.p)
		if v.ok {
			seeds = append(seeds, v.p)
			for n := range len(v.p) {
				inputs = append(inputs, bytes.Clone(v.p[:n]))
			}
		}
	}
	random := rand.New(rand.NewSource(17))
	for range 2048 {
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
		t.Fatal("C request peer failed", err, stderr.String())
	}
	lines := strings.Split(strings.TrimSuffix(string(output), "\n"), "\n")
	if len(lines) != len(inputs) {
		t.Fatal("incomplete differential results")
	}
	for i, p := range inputs {
		r, err := DecodeRequest(p)
		want := "reject"
		if err == nil {
			q, encodeErr := r.MarshalBinary()
			if encodeErr != nil || !bytes.Equal(q, p) {
				t.Fatal("noncanonical Go request")
			}
			want = "accept\t" + hex.EncodeToString(q)
		}
		if lines[i] != want {
			t.Fatal("Go/C request disagreement", i)
		}
	}
}

func FuzzRequest(f *testing.F) {
	for _, v := range requestVectors(f) {
		f.Add(v.p)
	}
	f.Fuzz(func(t *testing.T, p []byte) {
		r, err := DecodeRequest(p)
		if err != nil {
			if err != ErrRequest {
				t.Fatal("nonprivate error")
			}
			return
		}
		q, err := r.MarshalBinary()
		if err != nil || !bytes.Equal(p, q) {
			t.Fatal("accepted noncanonical request")
		}
	})
}
