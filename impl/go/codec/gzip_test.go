package codec

import (
	"bytes"
	"compress/gzip"
	"encoding/binary"
	"errors"
	"hash/crc32"
	"io"
	"math/rand/v2"
	"testing"
)

func gunzip(b []byte) ([]byte, error) {
	return io.ReadAll(NewGzipReader(bytes.NewReader(b)))
}

func gz(t *testing.T, data []byte, hdr gzip.Header) []byte {
	t.Helper()
	var b bytes.Buffer
	w := gzip.NewWriter(&b)
	w.Header = hdr
	_, err := w.Write(data)
	if err != nil {
		t.Fatal(err)
	}
	err = w.Close()
	if err != nil {
		t.Fatal(err)
	}
	return b.Bytes()
}

func sample() []byte {
	r := rand.New(rand.NewPCG(7, 8))
	b := make([]byte, 100000)
	for i := range b {
		b[i] = "abcdefgh \n"[r.IntN(10)]
	}
	return b
}

// withHCRC sets FHCRC on a member without FEXTRA/FNAME/FCOMMENT.
func withHCRC(m []byte, delta uint16) []byte {
	h := bytes.Clone(m[:10])
	h[3] |= 0x02
	c := uint16(crc32.ChecksumIEEE(h)) + delta
	out := append(h, byte(c), byte(c>>8))
	return append(out, m[10:]...)
}

func TestGzip(t *testing.T) {
	data := sample()
	plain := gz(t, data, gzip.Header{})
	named := gz(t, data[:1000], gzip.Header{Name: "file.txt", Comment: "hi", Extra: []byte("ex")})
	longName := gz(t, data[:10], gzip.Header{Name: string(bytes.Repeat([]byte("n"), 5000))})
	badCRC := bytes.Clone(plain)
	badCRC[len(badCRC)-8] ^= 1
	badSize := bytes.Clone(plain)
	badSize[len(badSize)-1] ^= 1
	reserved := bytes.Clone(plain)
	reserved[3] |= 0x20
	method := bytes.Clone(plain)
	method[2] = 7
	cases := []struct {
		name string
		in   []byte
		out  int
		err  error
	}{
		{"plain", plain, len(data), nil},
		{"members", append(append(bytes.Clone(plain), named...), longName...), len(data) + 1010, nil},
		{"empty", nil, 0, ErrUnexpectedEOF},
		{"one byte", []byte{0x1f}, 0, ErrUnexpectedEOF},
		{"bad magic", []byte{0x1f, 0x8c}, 0, ErrCorrupt},
		{"short header", []byte{0x1f, 0x8b, 8}, 0, ErrUnexpectedEOF},
		{"method", method, 0, ErrCorrupt},
		{"reserved flag", reserved, 0, ErrCorrupt},
		{"header CRC", withHCRC(plain, 0), len(data), nil},
		{"bad header CRC", withHCRC(plain, 1), 0, ErrChecksum},
		{"CRC32", badCRC, len(data), ErrChecksum},
		{"ISIZE", badSize, len(data), ErrChecksum},
		{"trailing garbage", append(bytes.Clone(plain), 0), len(data), ErrCorrupt},
		{"trailing magic", append(bytes.Clone(plain), 0x1f), len(data), ErrUnexpectedEOF},
		{"corrupt deflate", append([]byte{0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 0}, 0xff, 0xff), 0, ErrCorrupt},
	}
	for _, c := range cases {
		out, err := gunzip(c.in)
		if err != c.err || len(out) != c.out {
			t.Errorf("%s: %d bytes, %v; want %d bytes, %v", c.name, len(out), err, c.out, c.err)
		}
	}
	for n := range len(named) {
		out, err := gunzip(named[:n])
		if err != ErrUnexpectedEOF || !bytes.HasPrefix(data, out) {
			t.Fatalf("prefix %d: %d bytes, %v", n, len(out), err)
		}
	}
	if binary.LittleEndian.Uint32(plain[len(plain)-4:]) != uint32(len(data)) {
		t.Fatal("ISIZE layout")
	}
}

func TestGzipMutations(t *testing.T) {
	r := rand.New(rand.NewPCG(9, 10))
	src := gz(t, sample()[:5000], gzip.Header{Name: "x"})
	for range 3000 {
		m := bytes.Clone(src)
		for range 1 + r.IntN(3) {
			m[r.IntN(len(m))] ^= byte(1 + r.IntN(255))
		}
		_, err := gunzip(m)
		var ce Error
		if err != nil && !errors.As(err, &ce) {
			t.Fatalf("non-contract error %v", err)
		}
	}
}
