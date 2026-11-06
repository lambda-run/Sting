package vmwire

import (
	"bytes"
	"context"
	"encoding/binary"
	"encoding/hex"
	"os"
	"os/exec"
	"testing"
	"time"
)

func admissionReferenceSeed2(t testing.TB) (RequestReference2, []byte) {
	t.Helper()
	b, err := typedRequest2(t, seedRequest(ExecSandbox)).Encode()
	if err != nil {
		t.Fatal(err)
	}
	r, err := ReferenceRequest2(b)
	if err != nil {
		t.Fatal(err)
	}
	return r, b
}

func TestAdmissionReply2ReferenceAndAssociation(t *testing.T) {
	ref, b := admissionReferenceSeed2(t)
	for _, decision := range []AdmissionDecision2{AdmissionAccept2, AdmissionRefuse2} {
		r := AdmissionReply2{Reference: ref, Decision: decision}
		p, err := r.Encode()
		if err != nil {
			t.Fatal(err)
		}
		if p[0] != 2 || p[1] != byte(ExecSandbox) || p[2] != byte(decision) || nonzero(p[3:8]) || nonzero(p[96:]) || !bytes.Equal(p[64:96], ref.Digest[:]) {
			t.Fatal("layout")
		}
		decoded, err := DecodeAdmissionReply2(p[:])
		if err != nil || decoded != r || decoded.Check(ref) != nil {
			t.Fatal("round trip", err)
		}
		h := Header{Kind: Reply, Length: AdmissionReplySize2, Request: ref.Key.Request, Sequence: 3}
		framed, err := DecodeAdmissionReplyFrame2(h, p[:], ref)
		if err != nil || framed != r {
			t.Fatal("frame", err)
		}
		h.Request--
		_, err = DecodeAdmissionReplyFrame2(h, p[:], ref)
		if err != ErrReply {
			t.Fatal("header request mismatch")
		}
		for field := 0; field < 6; field++ {
			wrong := ref
			switch field {
			case 0:
				wrong.Key.Binding.Session[0] ^= 1
			case 1:
				wrong.Key.Binding.Incarnation[0] ^= 1
			case 2:
				wrong.Key.Target[0] ^= 1
			case 3:
				wrong.Key.Request--
			case 4:
				wrong.Operation = DestroySandbox
			case 5:
				wrong.Digest[0] ^= 1
			}
			if r.Check(wrong) != ErrReply {
				t.Fatal("wrong reference accepted", field, decision)
			}
			_, err = DecodeAdmissionReplyFrame2(Header{Kind: Reply, Length: AdmissionReplySize2, Request: wrong.Key.Request, Sequence: 3}, p[:], wrong)
			if err != ErrReply {
				t.Fatal("frame adopted peer expectation")
			}
		}
		_, err = DecodeReply(p[:])
		if err != ErrReply {
			t.Fatal("v1 accepted admission")
		}
	}
	// Every semantically meaningful part is included, not just channel metadata.
	for field := 0; field < 9; field++ {
		r := typedRequest2(t, seedRequest(ExecSandbox))
		switch field {
		case 0:
			r.Operation.Exec.Argv[1] = "changed"
		case 1:
			r.Operation.Exec.Env[0].Value = "changed"
		case 2:
			r.Operation.Exec.Cwd = "different"
		case 3:
			r.Plan.lanes[0].Capacity++
		case 4:
			r.Request--
			r.Plan.key.Request--
		case 5:
			r.Operation.Session[0] ^= 1
			r.Plan.key.Binding.Session[0] ^= 1
		case 6:
			r.Operation.Incarnation[0] ^= 1
			r.Plan.key.Binding.Incarnation[0] ^= 1
		case 7:
			r.Operation.Target[0] ^= 1
			r.Plan.key.Target[0] ^= 1
		case 8:
			r = typedRequest2(t, seedRequest(DestroySandbox))
		}
		p, err := r.Encode()
		if err != nil {
			t.Fatal(err)
		}
		other, err := ReferenceRequest2(p)
		if err != nil || other.Digest == ref.Digest {
			t.Fatal("reference omitted operation field", field, err)
		}
	}
	saved := ref
	clear(b)
	if ref != saved {
		t.Fatal("borrowed reference metadata")
	}
	for _, p := range [][]byte{nil, make([]byte, 80), {1}} {
		r, err := ReferenceRequest2(p)
		if err != ErrRequest || r != (RequestReference2{}) {
			t.Fatal("invalid bytes received reference")
		}
	}
}

func admissionReplyCorpus2(t testing.TB) [][]byte {
	t.Helper()
	ref, _ := admissionReferenceSeed2(t)
	var corpus [][]byte
	for op := CreateSandbox; op <= DiffSandbox; op++ {
		for _, decision := range []AdmissionDecision2{AdmissionAccept2, AdmissionRefuse2} {
			ref.Operation = op
			p, err := (AdmissionReply2{Reference: ref, Decision: decision}).Encode()
			if err != nil {
				t.Fatal(err)
			}
			corpus = append(corpus, p[:])
		}
	}
	b := corpus[0]
	for n := 0; n < len(b); n++ {
		corpus = append(corpus, bytes.Clone(b[:n]))
	}
	corpus = append(corpus, append(bytes.Clone(b), 0))
	for i := range b {
		for bit := byte(1); bit != 0; bit <<= 1 {
			p := bytes.Clone(b)
			p[i] ^= bit
			corpus = append(corpus, p)
		}
	}
	return corpus
}

func TestAdmissionReply2StrictSchema(t *testing.T) {
	ref, _ := admissionReferenceSeed2(t)
	p, err := (AdmissionReply2{Reference: ref, Decision: AdmissionAccept2}).Encode()
	if err != nil {
		t.Fatal(err)
	}
	var bad [][]byte
	for _, span := range [][2]int{{8, 24}, {24, 40}, {40, 56}, {56, 64}} {
		b := bytes.Clone(p[:])
		clear(b[span[0]:span[1]])
		bad = append(bad, b)
	}
	for _, off := range []int{0, 1, 2} {
		for _, v := range []byte{0, 3, 255} {
			if off == 1 && v == 3 {
				continue
			}
			b := bytes.Clone(p[:])
			b[off] = v
			bad = append(bad, b)
		}
	}
	for _, off := range append([]int{3, 4, 5, 6, 7}, []int{96, 97, 98, 99, 100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111}...) {
		b := bytes.Clone(p[:])
		b[off] = 1
		bad = append(bad, b)
	}
	for _, b := range bad {
		r, err := DecodeAdmissionReply2(b)
		if err != ErrReply || r != (AdmissionReply2{}) {
			t.Fatal("accepted malformed reply")
		}
	}
	for _, h := range []Header{{}, {Kind: Reply, Length: 111, Request: 1, Sequence: 1}, {Kind: Reply, Length: 113, Request: 1, Sequence: 1}, {Kind: Request, Length: 112, Request: 1, Sequence: 1}, {Kind: Reply, Length: 112, Sequence: 1}, {Kind: Reply, Length: 112, Request: 1}} {
		if CheckAdmissionReplyHeader2(h) != ErrReply {
			t.Fatal("invalid header")
		}
	}
	for _, r := range []AdmissionReply2{{}, {Reference: ref}, {Reference: ref, Decision: 3}} {
		out, err := r.Encode()
		if err != ErrReply || out != ([AdmissionReplySize2]byte{}) {
			t.Fatal("invalid output")
		}
	}
}

func TestAdmissionReply2Interop(t *testing.T) {
	var input, expected bytes.Buffer
	for _, c := range request2Cases(t) {
		input.WriteByte(1)
		binary.Write(&input, binary.BigEndian, uint32(len(c.p)))
		input.Write(c.p)
		ref, err := ReferenceRequest2(c.p)
		if err != nil {
			expected.WriteByte(0)
			continue
		}
		p, err := (AdmissionReply2{Reference: ref, Decision: AdmissionAccept2}).Encode()
		if err != nil {
			t.Fatal(err)
		}
		expected.WriteByte(1)
		expected.Write(p[:])
	}
	corpus := admissionReplyCorpus2(t)
	for _, b := range corpus {
		input.WriteByte(2)
		binary.Write(&input, binary.BigEndian, uint32(len(b)))
		input.Write(b)
		r, err := DecodeAdmissionReply2(b)
		if err != nil {
			if r != (AdmissionReply2{}) {
				t.Fatal("partial output")
			}
			expected.WriteByte(0)
			continue
		}
		p, err := r.Encode()
		if err != nil || !bytes.Equal(p[:], b) {
			t.Fatal("noncanonical")
		}
		expected.WriteByte(1)
		expected.Write(p[:])
	}
	peer := os.Getenv("STING_VMADMITREPLY2_TEST_PEER")
	if peer == "" {
		t.Log("C admission reply peer not configured")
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
		t.Fatal("Go/C reference or reply disagreement")
	}
	t.Logf("Go/C agree on %d request references and %d reply records", len(request2Cases(t)), len(corpus))
}

func TestAdmissionReply2GoldenReference(t *testing.T) {
	r := typedRequest2(t, seedRequest(DestroySandbox))
	p, err := r.Encode()
	if err != nil {
		t.Fatal(err)
	}
	ref, err := ReferenceRequest2(p)
	if err != nil {
		t.Fatal(err)
	}
	const golden = "469ffb83415aba251573843193dd3d9a5cc8b7294ce1fd70d4712e37b0134ee5"
	if hex.EncodeToString(ref.Digest[:]) != golden {
		t.Fatalf("golden reference: %x", ref.Digest)
	}
}

func FuzzAdmissionReply2(f *testing.F) {
	ref, _ := admissionReferenceSeed2(f)
	p, err := (AdmissionReply2{Reference: ref, Decision: AdmissionAccept2}).Encode()
	if err != nil {
		f.Fatal(err)
	}
	f.Add(p[:])
	f.Add([]byte{})
	f.Fuzz(func(t *testing.T, b []byte) {
		r, err := DecodeAdmissionReply2(b)
		if err != nil {
			if r != (AdmissionReply2{}) {
				t.Fatal("partial output")
			}
			return
		}
		out, err := r.Encode()
		if err != nil || !bytes.Equal(out[:], b) {
			t.Fatal("noncanonical")
		}
	})
}
