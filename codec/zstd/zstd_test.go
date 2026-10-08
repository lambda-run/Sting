package zstd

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

// TestGolden runs facebook/zstd tests/golden-decompression (outputs as
// produced by zstd 1.5.7 -dc) and golden-decompression-errors (each must
// be rejected as corrupt input).
func TestGolden(t *testing.T) {
	dir := suite.Dir(t, "facebook__zstd/tests")
	good := map[string]struct {
		size int
		sum  string
	}{
		"block-128k.zst":      {131068, "672003418993584239ec5c79232de911699178ad820cd3ca9779abbfe7f7ba7d"},
		"empty-block.zst":     {0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
		"rle-first-block.zst": {1048576, "30e14955ebf1352266dc2ff8067e68104607e750abb9d3b36582b8af909fcb58"},
		"zeroSeq_2B.zst":      {13, "03ba204e50d126e4674c005e04d82e84c21366780af1f43bd54a37816b6ab340"},
	}
	bad := map[string]codec.Error{
		"off0.bin.zst":             codec.ErrCorrupt, // offset 0
		"truncated_huff_state.zst": codec.ErrCorrupt, // Huffman stream not consumed exactly
		"zeroSeq_extraneous.zst":   codec.ErrCorrupt, // bytes after a zero-sequence section
	}
	check := func(sub string, n int) {
		names, err := filepath.Glob(filepath.Join(dir, sub, "*.zst"))
		if err != nil {
			t.Fatal(err)
		}
		if len(names) != n {
			t.Errorf("%s has %d files, the table %d", sub, len(names), n)
		}
	}
	check("golden-decompression", len(good))
	check("golden-decompression-errors", len(bad))
	for name, want := range good {
		out, err := decode(read(t, filepath.Join(dir, "golden-decompression", name)))
		if err != nil || len(out) != want.size || suite.Sum(out) != want.sum {
			t.Errorf("%s: %d bytes, %v; want %d bytes %s", name, len(out), err, want.size, want.sum)
		}
	}
	for name, want := range bad {
		_, err := decode(read(t, filepath.Join(dir, "golden-decompression-errors", name)))
		if err != want {
			t.Errorf("%s: %v, want %v", name, err, want)
		}
	}
}

// TestVectors decodes testdata made with zstd 1.5.7 from input.bin
// (code.bin + text.bin): -1, -19 --check, --no-content-size, two frames,
// and skippable frames ("5a 2a 4d 18 05 00 00 00 hello") around them.
func TestVectors(t *testing.T) {
	input := read(t, "testdata/input.bin")
	code := read(t, "testdata/code.bin")
	text := read(t, "testdata/text.bin")
	for name, want := range map[string][]byte{
		"l1.zst": input, "l19check.zst": input, "nosize.zst": input,
		"code.zst": code, "text.zst": text, "multi.zst": input, "skippable.zst": input,
	} {
		out, err := decode(read(t, "testdata/"+name))
		if err != nil || !bytes.Equal(out, want) {
			t.Errorf("%s: %d bytes, %v", name, len(out), err)
		}
	}
}

// TestTruncated: every proper prefix of a valid file is unexpected end of
// input, and what was returned is a prefix of the output.
func TestTruncated(t *testing.T) {
	full := read(t, "testdata/l19check.zst")
	input := read(t, "testdata/input.bin")
	for n := range len(full) {
		out, err := decode(full[:n])
		if err != codec.ErrUnexpectedEOF || !bytes.HasPrefix(input, out) {
			t.Fatalf("prefix %d: %d bytes, %v", n, len(out), err)
		}
	}
}

func TestErrors(t *testing.T) {
	frame := func(fhd byte, rest ...byte) []byte {
		return append([]byte{0x28, 0xB5, 0x2F, 0xFD, fhd}, rest...)
	}
	emptyLast := []byte{0x01, 0x00, 0x00} // last raw block of size 0
	text := read(t, "testdata/text.zst")
	sum := read(t, "testdata/l19check.zst")
	badSum := bytes.Clone(sum)
	badSum[len(badSum)-1] ^= 1
	cases := []struct {
		name string
		in   []byte
		out  int
		err  error
	}{
		{"empty", nil, 0, codec.ErrUnexpectedEOF},
		{"magic prefix", []byte{0x28, 0xB5}, 0, codec.ErrUnexpectedEOF},
		{"bad magic", []byte{0x28, 0xB6}, 0, codec.ErrCorrupt},
		{"skippable prefix", []byte{0x5F, 0x2A, 0x4D}, 0, codec.ErrUnexpectedEOF},
		{"skippable short", []byte{0x50, 0x2A, 0x4D, 0x18, 4, 0, 0, 0, 1}, 0, codec.ErrUnexpectedEOF},
		{"only skippable", []byte{0x50, 0x2A, 0x4D, 0x18, 0, 0, 0, 0}, 0, nil},
		{"reserved bit", frame(0x08, 0x58), 0, codec.ErrCorrupt},
		{"reserved before dictionary", frame(0x09, 0x58, 1), 0, codec.ErrCorrupt},
		{"dictionary", frame(0x01, 0x58, 7), 0, codec.ErrUnsupportedDictionary},
		{"dictionary zero", append(frame(0x01, 0x58, 0), emptyLast...), 0, nil},
		{"dictionary before window", frame(0x01, 0x90, 7), 0, codec.ErrUnsupportedDictionary},
		{"window 2^27", append(frame(0x00, 17<<3), emptyLast...), 0, nil},
		{"window 2^27+2^24", frame(0x00, 17<<3|1), 0, codec.ErrUnsupportedWindowSize},
		{"window 2^28", frame(0x00, 18<<3), 0, codec.ErrUnsupportedWindowSize},
		{"single segment FCS 2^27+1", frame(0xA0, 1, 0, 0, 8), 0, codec.ErrUnsupportedWindowSize},
		{"header truncated", frame(0x00), 0, codec.ErrUnexpectedEOF},
		{"reserved block type", frame(0x00, 0x58, 0x07, 0, 0), 0, codec.ErrCorrupt},
		{"block over window", frame(0x20, 4, 0x29, 0, 0, 1, 2, 3, 4, 5), 0, codec.ErrCorrupt},
		{"FCS short", frame(0x20, 5, 0x21, 0, 0, 1, 2, 3, 4), 0, codec.ErrCorrupt},
		{"FCS ok", frame(0x20, 4, 0x21, 0, 0, 1, 2, 3, 4), 4, nil},
		{"RLE with zero maximum", frame(0x20, 0, 0x03, 0, 0, 9), 0, codec.ErrCorrupt},
		{"compressed size 0", frame(0x00, 0x58, 0x05, 0, 0), 0, codec.ErrCorrupt},
		{"checksum", badSum, 16384, codec.ErrChecksum},
		{"trailing garbage", append(bytes.Clone(text), 'x'), 8192, codec.ErrCorrupt},
		{"trailing magic prefix", append(bytes.Clone(text), 0x28, 0xB5), 8192, codec.ErrUnexpectedEOF},
	}
	for _, c := range cases {
		out, err := decode(c.in)
		if err != c.err || len(out) != c.out {
			t.Errorf("%s: %d bytes, %v; want %d bytes, %v", c.name, len(out), err, c.out, c.err)
		}
	}
}

// TestMutations: random corruptions never panic and fail only with
// contract errors.
func TestMutations(t *testing.T) {
	r := rand.New(rand.NewPCG(1, 2))
	for _, name := range []string{"l1.zst", "l19check.zst", "skippable.zst"} {
		src := read(t, "testdata/"+name)
		for range 2000 {
			m := bytes.Clone(src)
			for range 1 + r.IntN(4) {
				m[r.IntN(len(m))] ^= byte(1 + r.IntN(255))
			}
			_, err := decode(m)
			var ce codec.Error
			if err != nil && !errors.As(err, &ce) {
				t.Fatalf("%s: non-contract error %v", name, err)
			}
		}
	}
}

func FuzzDecode(f *testing.F) {
	for _, name := range []string{"l1.zst", "multi.zst", "skippable.zst", "nosize.zst"} {
		b, err := os.ReadFile("testdata/" + name)
		if err == nil {
			f.Add(b)
		}
	}
	f.Fuzz(func(t *testing.T, b []byte) {
		_, err := decode(b)
		var ce codec.Error
		if err != nil && !errors.As(err, &ce) {
			t.Fatalf("non-contract error %v", err)
		}
	})
}
