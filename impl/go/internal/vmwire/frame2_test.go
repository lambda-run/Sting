package vmwire

import (
	"bytes"
	"encoding/hex"
	"io"
	"math"
	"os"
	"os/exec"
	"strings"
	"testing"
	"testing/iotest"
)

func wire2Vectors(t *testing.T, file string, credit bool, input, expected *bytes.Buffer) int {
	t.Helper()
	data, err := os.ReadFile("../../../../spec/vectors/" + file)
	if err != nil {
		t.Fatal(err)
	}
	count := 0
	for _, line := range strings.Split(string(data), "\n") {
		if line == "" || line[0] == '#' {
			continue
		}
		fields := strings.Split(line, "\t")
		if len(fields) != 3 {
			t.Fatal("invalid v2 vector")
		}
		text := fields[2]
		if text == "-" {
			text = ""
		}
		raw, err := hex.DecodeString(text)
		if err != nil {
			t.Fatal(err)
		}
		prefix := "h"
		if credit {
			prefix = "c"
		}
		input.WriteString(prefix + "\t" + fields[2] + "\n")
		if fields[1] == "accept" {
			expected.WriteString("accept\t" + text + "\n")
		} else if fields[1] == "reject" {
			expected.WriteString("reject\n")
		} else {
			t.Fatal("invalid vector result")
		}
		t.Run(fields[0], func(t *testing.T) {
			var encoded []byte
			if credit {
				n, err := DecodeCredit2(raw)
				if err == nil {
					b, encodeErr := EncodeCredit2(n)
					if encodeErr != nil {
						t.Fatal(encodeErr)
					}
					encoded = b[:]
				}
			} else {
				h, err := DecodeHeader2(raw)
				if err == nil {
					b, encodeErr := EncodeHeader2(h)
					if encodeErr != nil {
						t.Fatal(encodeErr)
					}
					encoded = b[:]
				}
			}
			if fields[1] == "accept" && !bytes.Equal(encoded, raw) || fields[1] == "reject" && encoded != nil {
				t.Fatal("v2 acceptance/roundtrip changed")
			}
		})
		// Compare real C decoding for all truncations and single-bit mutations,
		// not only the independently expected canonical/malformed vectors.
		for cut := 0; cut < len(raw); cut++ {
			wire2Differential(credit, raw[:cut], input, expected)
		}
		for i := range raw {
			for bit := uint(0); bit < 8; bit++ {
				changed := append([]byte{}, raw...)
				changed[i] ^= byte(1 << bit)
				wire2Differential(credit, changed, input, expected)
			}
		}
		count++
	}
	return count
}

func wire2Differential(credit bool, raw []byte, input, expected *bytes.Buffer) {
	prefix, text := "h", hex.EncodeToString(raw)
	var err error
	if credit {
		prefix = "c"
		_, err = DecodeCredit2(raw)
	} else {
		_, err = DecodeHeader2(raw)
	}
	if text == "" {
		text = "-"
	}
	input.WriteString(prefix + "\t" + text + "\n")
	if err != nil {
		expected.WriteString("reject\n")
	} else {
		expected.WriteString("accept\t" + text + "\n")
	}
}

func TestWire2Vectors(t *testing.T) {
	var input, expected bytes.Buffer
	if wire2Vectors(t, "vm-wire2.tsv", false, &input, &expected) != 31 || wire2Vectors(t, "vm-credit2.tsv", true, &input, &expected) != 14 {
		t.Fatal("missing v2 shared vectors")
	}
	peer := os.Getenv("STING_VMWIRE2_TEST_PEER")
	if peer == "" {
		t.Log("C v2 differential requires test-platform-vmwire2")
		return
	}
	cmd := exec.Command(peer, "--peer")
	cmd.Stdin = &input
	got, err := cmd.CombinedOutput()
	if err != nil || !bytes.Equal(got, expected.Bytes()) {
		t.Fatalf("C v2 differential: %v\n%s", err, got)
	}
}

func wire2Frame(t *testing.T, kind Kind, seq uint64, payload []byte) []byte {
	t.Helper()
	h, err := EncodeHeader2(Header{kind, uint32(len(payload)), 1, 1, seq})
	if err != nil {
		t.Fatal(err)
	}
	return append(h[:], payload...)
}

func TestWire2Stream(t *testing.T) {
	credit, _ := EncodeCredit2(1)
	first := wire2Frame(t, Credit2, 1, credit[:])
	all := append(append([]byte{}, first...), wire2Frame(t, Drained2, 2, nil)...)
	for _, reader := range []io.Reader{bytes.NewReader(all), iotest.OneByteReader(bytes.NewReader(all))} {
		d := NewDecoder2(reader)
		for _, kind := range []Kind{Credit2, Drained2} {
			f, err := d.ReadFrame()
			if err != nil || f.Kind != kind {
				t.Fatal("v2 fragmented/coalesced", err)
			}
		}
		_, err := d.ReadFrame()
		if err != io.EOF {
			t.Fatal("v2 boundary EOF", err)
		}
		_, err = d.ReadFrame()
		if err != ErrFailed {
			t.Fatal("v2 EOF reopened")
		}
	}
	for size := 0; size <= len(all); size++ {
		d := NewDecoder2(bytes.NewReader(all[:size]))
		for {
			_, err := d.ReadFrame()
			if err == nil {
				continue
			}
			clean := size == 0 || size == len(first) || size == len(all)
			if clean && err != io.EOF || !clean && err != io.ErrUnexpectedEOF {
				t.Fatalf("v2 truncation %d: %v", size, err)
			}
			break
		}
	}
	for _, seq := range []uint64{0, 1, 3, math.MaxUint64} {
		bad := append(append([]byte{}, first...), wire2Frame(t, Drained2, 2, nil)...)
		for i := 0; i < 8; i++ {
			bad[len(first)+24+i] = byte(seq >> (56 - 8*i))
		}
		d := NewDecoder2(bytes.NewReader(bad))
		_, _ = d.ReadFrame()
		_, err := d.ReadFrame()
		if err == nil {
			t.Fatal("v2 accepted invalid sequence", seq)
		}
		_, err = d.ReadFrame()
		if err != ErrFailed {
			t.Fatal("v2 sequence failure reopened")
		}
	}
}

func TestWire2VersionIsolation(t *testing.T) {
	for _, kind := range []Kind{Data, Credit2, Drained2} {
		payload := []byte{1}
		if kind == Credit2 {
			payload = make([]byte, 8)
		}
		if kind == Drained2 {
			payload = nil
		}
		v2 := wire2Frame(t, kind, 1, payload)
		reader := bytes.NewReader(v2)
		d := NewDecoder(reader)
		_, err := d.ReadFrame()
		if err != ErrHeader || reader.Len() != len(payload) {
			t.Fatal("v1 adopted v2/read its payload", err)
		}
		v1 := append([]byte{}, v2...)
		v1[4] = 1
		reader = bytes.NewReader(v1)
		d2 := NewDecoder2(reader)
		_, err = d2.ReadFrame()
		if err != ErrHeader || reader.Len() != len(payload) {
			t.Fatal("v2 adopted v1/read its payload", err)
		}
		if kind != Data {
			_, err = EncodeHeader(Header{kind, uint32(len(payload)), 1, 1, 1})
			if err != ErrHeader {
				t.Fatal("v1 encoder adopted v2 kind")
			}
		}
	}
}

func TestWire2CreditAssociation(t *testing.T) {
	h := Header{Credit2, 8, 1, 1, 1}
	b, _ := EncodeCredit2(4096)
	n, err := DecodeCreditFrame2(h, b[:], 1, 1, 4096)
	if err != nil || n != 4096 {
		t.Fatal("exact credit rejected")
	}
	for _, limit := range []uint64{0, 4095, MaxCredit2 + 1, math.MaxUint64} {
		_, err := DecodeCreditFrame2(h, b[:], 1, 1, limit)
		if err == nil {
			t.Fatal("bad credit limit accepted")
		}
	}
	for _, pair := range [][2]uint64{{0, 1}, {1, 0}, {2, 1}, {1, 2}} {
		_, err := DecodeCreditFrame2(h, b[:], pair[0], uint32(pair[1]), 4096)
		if err == nil {
			t.Fatal("wrong credit association accepted")
		}
	}
	for _, n := range []uint64{0, MaxCredit2 + 1, math.MaxUint64} {
		_, err := EncodeCredit2(n)
		if err != ErrHeader {
			t.Fatal("invalid encoded credit")
		}
	}
}

func TestWire2PreservesV1Shapes(t *testing.T) {
	data, err := os.ReadFile("../../../../spec/vectors/vm-wire.tsv")
	if err != nil {
		t.Fatal(err)
	}
	for _, line := range strings.Split(string(data), "\n") {
		if line == "" || line[0] == '#' {
			continue
		}
		fields := strings.Split(line, "\t")
		raw, err := hex.DecodeString(fields[2])
		if err != nil {
			t.Fatal(err)
		}
		if len(raw) < 5 || raw[4] != 1 {
			continue
		}
		before, oldErr := DecodeHeader(raw)
		raw[4] = 2
		after, newErr := DecodeHeader2(raw)
		if (oldErr == nil) != (newErr == nil) || oldErr == nil && before != after {
			t.Fatal("changed existing kind semantics", fields[0])
		}
	}
	credit, _ := EncodeCredit2(1)
	all := append(wire2Frame(t, Credit2, math.MaxUint64, credit[:]), wire2Frame(t, Drained2, 1, nil)...)
	d := NewDecoder2(bytes.NewReader(all))
	d.decoder.seq.last = math.MaxUint64 - 1
	_, err = d.ReadFrame()
	if err != nil {
		t.Fatal("final sequence rejected", err)
	}
	_, err = d.ReadFrame()
	if err != ErrSequence {
		t.Fatal("v2 sequence wrapped", err)
	}
}

func FuzzWire2(f *testing.F) {
	f.Add([]byte("STVM\x02\x08\x00\x00"))
	f.Add([]byte{0, 0, 0, 0, 0, 0, 0, 1})
	h, _ := EncodeHeader2(Header{Credit2, 8, 1, 1, 1})
	f.Add(h[:])
	f.Fuzz(func(t *testing.T, b []byte) {
		h, err := DecodeHeader2(b)
		if err == nil {
			out, encodeErr := EncodeHeader2(h)
			if encodeErr != nil || !bytes.Equal(out[:], b) {
				t.Fatal("v2 header roundtrip changed")
			}
			_, oldErr := DecodeHeader(b)
			if oldErr == nil {
				t.Fatal("v1 accepted v2 header")
			}
		}
		n, err := DecodeCredit2(b)
		if err == nil {
			out, encodeErr := EncodeCredit2(n)
			if encodeErr != nil || !bytes.Equal(out[:], b) {
				t.Fatal("v2 credit roundtrip changed")
			}
		}
	})
}
