package bzip2

import (
	"bytes"
	"errors"
	"io"
	"math/rand/v2"
	"os"
	"path/filepath"
	"testing"

	"github.com/lambda-run/Sting/codec"
	"github.com/lambda-run/Sting/codec/internal/suite"
)

func decode(b []byte) ([]byte, error) {
	return io.ReadAll(NewReader(bytes.NewReader(b)))
}

func read(t *testing.T, name string) []byte {
	t.Helper()
	b, err := os.ReadFile(name)
	if err != nil {
		t.Fatal(err)
	}
	return b
}

// TestSamples: bzip2 1.0.8's sample1-3.bz2 decode to sample1-3.ref, also
// concatenated as one input.
func TestSamples(t *testing.T) {
	dir := suite.Dir(t, "bzip2")
	var all, allRef []byte
	for _, n := range []string{"sample1", "sample2", "sample3"} {
		in := read(t, filepath.Join(dir, n+".bz2"))
		ref := read(t, filepath.Join(dir, n+".ref"))
		out, err := decode(in)
		if err != nil || !bytes.Equal(out, ref) {
			t.Errorf("%s: %d bytes, %v; want %d bytes", n, len(out), err, len(ref))
		}
		all = append(all, in...)
		allRef = append(allRef, ref...)
	}
	out, err := decode(all)
	if err != nil || !bytes.Equal(out, allRef) {
		t.Errorf("concatenated: %d bytes, %v", len(out), err)
	}
}

// randomisedSum is the SHA-256 of what libbz2 1.0.8 decodes from
// testdata/randomised.bz2: a bzip2 -9 block with the randomised bit set
// and its block and stream CRCs recomputed from libbz2's output (bzip2 -t
// accepts it).
const randomisedSum = "adc3049fad1fc9fd0aeac8e46f6646a11e604118c75e3628ad7adbec1219af80"

func TestRandomised(t *testing.T) {
	out, err := decode(read(t, "testdata/randomised.bz2"))
	if err != nil || len(out) != 17838 || suite.Sum(out) != randomisedSum {
		t.Errorf("%d bytes %s, %v", len(out), suite.Sum(out), err)
	}
}

func TestErrors(t *testing.T) {
	src := read(t, "testdata/randomised.bz2")
	want, _ := decode(src)
	blockCRC := bytes.Clone(src)
	blockCRC[13] ^= 1
	streamCRC := bytes.Clone(src)
	streamCRC[len(streamCRC)-2] ^= 0x10
	cases := []struct {
		name string
		in   []byte
		out  int
		err  error
	}{
		{"empty", nil, 0, codec.ErrUnexpectedEOF},
		{"B", []byte("B"), 0, codec.ErrUnexpectedEOF},
		{"bad magic", []byte("BX"), 0, codec.ErrCorrupt},
		{"level 0", []byte("BZh0"), 0, codec.ErrCorrupt},
		{"header only", []byte("BZh9"), 0, codec.ErrUnexpectedEOF},
		{"empty stream", []byte("BZh9\x17\x72\x45\x38\x50\x90\x00\x00\x00\x00"), 0, nil},
		{"empty stream bad CRC", []byte("BZh9\x17\x72\x45\x38\x50\x90\x00\x00\x00\x01"), 0, codec.ErrChecksum},
		{"bad block magic", []byte("BZh9\x31\x41\x59\x26\x53\x58"), 0, codec.ErrCorrupt},
		{"bad eos magic", []byte("BZh9\x17\x72\x45\x38\x51"), 0, codec.ErrCorrupt},
		{"block CRC", blockCRC, len(want), codec.ErrChecksum},
		{"stream CRC", streamCRC, len(want), codec.ErrChecksum},
		{"trailing garbage", append(bytes.Clone(src), 'x'), len(want), codec.ErrCorrupt},
		{"trailing magic prefix", append(bytes.Clone(src), 'B', 'Z'), len(want), codec.ErrUnexpectedEOF},
		{"two streams", append(bytes.Clone(src), src...), 2 * len(want), nil},
	}
	for _, c := range cases {
		out, err := decode(c.in)
		if err != c.err || len(out) != c.out {
			t.Errorf("%s: %d bytes, %v; want %d bytes, %v", c.name, len(out), err, c.out, c.err)
		}
	}
	// A block's bytes appear only once it is complete.
	for n := range len(src) {
		out, err := decode(src[:n])
		if err != codec.ErrUnexpectedEOF || len(out) != 0 && !bytes.Equal(out, want) {
			t.Fatalf("prefix %d: %d bytes, %v", n, len(out), err)
		}
	}
}

func TestMutations(t *testing.T) {
	r := rand.New(rand.NewPCG(5, 6))
	src := read(t, "testdata/randomised.bz2")
	for range 3000 {
		m := bytes.Clone(src)
		for range 1 + r.IntN(4) {
			m[r.IntN(len(m))] ^= byte(1 + r.IntN(255))
		}
		_, err := decode(m)
		var ce codec.Error
		if err != nil && !errors.As(err, &ce) {
			t.Fatalf("non-contract error %v", err)
		}
	}
}

func FuzzDecode(f *testing.F) {
	b, err := os.ReadFile("testdata/randomised.bz2")
	if err == nil {
		f.Add(b)
	}
	f.Fuzz(func(t *testing.T, b []byte) {
		_, err := decode(b)
		var ce codec.Error
		if err != nil && !errors.As(err, &ce) {
			t.Fatalf("non-contract error %v", err)
		}
	})
}
