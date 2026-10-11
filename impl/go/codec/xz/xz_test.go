package xz

import (
	"bytes"
	"encoding/binary"
	"errors"
	"hash/crc32"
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

const (
	sumEmpty = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"
	sumHello = "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046" // "Hello\nWorld!\n"
	sumLorem = "a643326fcc1346e96252c48931c32085ac7e3304adebd2e6e25390108c0b649e"
	sumArm64 = "022bfaefea07d1647ac4ffdebd3a3e511202664207a3cd67f5af5b32e87ef524"
)

// suiteFiles is the expected result of `sting __decode xz` for every file
// in tukaani-project/xz tests/files (see its README): good files decode to
// the output of xz 5.8.1 -dc (length and SHA-256); bad and unsupported
// files fail with the given message after writing out bytes. Files in the
// .lzma and .lz formats are not xz: corrupt input at their first byte.
var suiteFiles = map[string]struct {
	out int
	sum string // good files
	err error
}{
	"good-0-empty.xz":            {0, sumEmpty, nil},
	"good-0cat-empty.xz":         {0, sumEmpty, nil},
	"good-0catpad-empty.xz":      {0, sumEmpty, nil},
	"good-0pad-empty.xz":         {0, sumEmpty, nil},
	"good-1-3delta-lzma2.xz":     {457, sumLorem, nil},
	"good-1-arm64-lzma2-1.xz":    {8576, sumArm64, nil},
	"good-1-arm64-lzma2-2.xz":    {8576, sumArm64, nil},
	"good-1-block_header-1.xz":   {13, sumHello, nil},
	"good-1-block_header-2.xz":   {13, sumHello, nil},
	"good-1-block_header-3.xz":   {13, sumHello, nil},
	"good-1-check-crc32.xz":      {13, sumHello, nil},
	"good-1-check-crc64.xz":      {13, sumHello, nil},
	"good-1-check-none.xz":       {13, sumHello, nil},
	"good-1-check-sha256.xz":     {13, sumHello, nil},
	"good-1-delta-lzma2.tiff.xz": {929138, "ecfff4f7718dc4fcf0c5dba8813c29a2648053f9efbbc17d7946d2c37092885a", nil},
	"good-1-empty-bcj-lzma2.xz":  {0, sumEmpty, nil},
	"good-1-lzma2-1.xz":          {457, sumLorem, nil},
	"good-1-lzma2-2.xz":          {457, sumLorem, nil},
	"good-1-lzma2-3.xz":          {457, sumLorem, nil},
	"good-1-lzma2-4.xz":          {457, sumLorem, nil},
	"good-1-lzma2-5.xz":          {0, sumEmpty, nil},
	"good-2-lzma2.xz":            {13, sumHello, nil},

	// Check ID 0x02: defined size, undefined algorithm.
	"unsupported-check.xz": {0, "", codec.ErrUnsupportedCheck},
	// Non-null Header Padding: the contract has no "unsupported header".
	"unsupported-block_header.xz": {0, "", codec.ErrCorrupt},
	// Filter ID 0x7F is not defined by the format.
	"unsupported-filter_flags-1.xz": {0, "", codec.ErrUnsupportedFilter},
	// Delta as the last filter / two LZMA2 filters: defined ids, invalid chain.
	"unsupported-filter_flags-2.xz": {0, "", codec.ErrCorrupt},
	"unsupported-filter_flags-3.xz": {0, "", codec.ErrCorrupt},

	"bad-0-backward_size.xz":           {0, "", codec.ErrCorrupt},
	"bad-0-empty-truncated.xz":         {0, "", codec.ErrUnexpectedEOF},
	"bad-0-footer_magic.xz":            {0, "", codec.ErrCorrupt},
	"bad-0-header_magic.xz":            {0, "", codec.ErrCorrupt},
	"bad-0-nonempty_index.xz":          {0, "", codec.ErrCorrupt},
	"bad-0cat-alone.xz":                {0, "", codec.ErrCorrupt},
	"bad-0cat-header_magic.xz":         {0, "", codec.ErrCorrupt},
	"bad-0catpad-empty.xz":             {0, "", codec.ErrCorrupt},
	"bad-0pad-empty.xz":                {0, "", codec.ErrCorrupt},
	"bad-1-block_header-1.xz":          {0, "", codec.ErrCorrupt},
	"bad-1-block_header-2.xz":          {0, "", codec.ErrCorrupt},
	"bad-1-block_header-3.xz":          {0, "", codec.ErrChecksum}, // header CRC32
	"bad-1-block_header-4.xz":          {0, "", codec.ErrCorrupt},
	"bad-1-block_header-5.xz":          {0, "", codec.ErrCorrupt},
	"bad-1-block_header-6.xz":          {0, "", codec.ErrCorrupt},
	"bad-1-check-crc32-2.xz":           {13, "", codec.ErrChecksum},
	"bad-1-check-crc32.xz":             {13, "", codec.ErrChecksum},
	"bad-1-check-crc64.xz":             {13, "", codec.ErrChecksum},
	"bad-1-check-sha256.xz":            {13, "", codec.ErrChecksum},
	"bad-1-lzma2-1.xz":                 {0, "", codec.ErrCorrupt},
	"bad-1-lzma2-10.xz":                {0, "", codec.ErrUnexpectedEOF}, // chunk runs past the file
	"bad-1-lzma2-11.xz":                {13, "", codec.ErrCorrupt},
	"bad-1-lzma2-2.xz":                 {227, "", codec.ErrCorrupt},
	"bad-1-lzma2-3.xz":                 {227, "", codec.ErrCorrupt},
	"bad-1-lzma2-4.xz":                 {53, "", codec.ErrCorrupt},
	"bad-1-lzma2-5.xz":                 {53, "", codec.ErrCorrupt},
	"bad-1-lzma2-6.xz":                 {6, "", codec.ErrCorrupt},
	"bad-1-lzma2-7.xz":                 {0, "", codec.ErrCorrupt},
	"bad-1-lzma2-8.xz":                 {227, "", codec.ErrCorrupt},
	"bad-1-lzma2-9.xz":                 {13, "", codec.ErrUnexpectedEOF}, // second chunk truncated
	"bad-1-stream_flags-1.xz":          {13, "", codec.ErrCorrupt},
	"bad-1-stream_flags-2.xz":          {0, "", codec.ErrChecksum},
	"bad-1-stream_flags-3.xz":          {13, "", codec.ErrChecksum},
	"bad-1-vli-1.xz":                   {0, "", codec.ErrCorrupt},
	"bad-1-vli-2.xz":                   {0, "", codec.ErrCorrupt},
	"bad-2-compressed_data_padding.xz": {6, "", codec.ErrCorrupt},
	"bad-2-index-1.xz":                 {13, "", codec.ErrCorrupt},
	"bad-2-index-2.xz":                 {13, "", codec.ErrCorrupt},
	"bad-2-index-3.xz":                 {13, "", codec.ErrCorrupt},
	"bad-2-index-4.xz":                 {13, "", codec.ErrChecksum},
	"bad-2-index-5.xz":                 {13, "", codec.ErrCorrupt},
	"bad-3-index-uncomp-overflow.xz":   {13, "", codec.ErrCorrupt},

	"good-known_size-with_eopm.lzma":         {0, "", codec.ErrCorrupt},
	"good-known_size-without_eopm.lzma":      {0, "", codec.ErrCorrupt},
	"good-unknown_size-with_eopm.lzma":       {0, "", codec.ErrCorrupt},
	"bad-too_big_size-with_eopm.lzma":        {0, "", codec.ErrCorrupt},
	"bad-too_small_size-without_eopm-1.lzma": {0, "", codec.ErrCorrupt},
	"bad-too_small_size-without_eopm-2.lzma": {0, "", codec.ErrCorrupt},
	"bad-too_small_size-without_eopm-3.lzma": {0, "", codec.ErrCorrupt},
	"bad-unknown_size-without_eopm.lzma":     {0, "", codec.ErrCorrupt},
	"good-1-v0.lz":                           {0, "", codec.ErrCorrupt},
	"good-1-v0-trailing-1.lz":                {0, "", codec.ErrCorrupt},
	"good-1-v1.lz":                           {0, "", codec.ErrCorrupt},
	"good-1-v1-trailing-1.lz":                {0, "", codec.ErrCorrupt},
	"good-1-v1-trailing-2.lz":                {0, "", codec.ErrCorrupt},
	"good-2-v0-v1.lz":                        {0, "", codec.ErrCorrupt},
	"good-2-v1-v0.lz":                        {0, "", codec.ErrCorrupt},
	"good-2-v1-v1.lz":                        {0, "", codec.ErrCorrupt},
	"unsupported-1-v234.lz":                  {0, "", codec.ErrCorrupt},
	"bad-1-v0-uncomp-size.lz":                {0, "", codec.ErrCorrupt},
	"bad-1-v1-crc32.lz":                      {0, "", codec.ErrCorrupt},
	"bad-1-v1-dict-1.lz":                     {0, "", codec.ErrCorrupt},
	"bad-1-v1-dict-2.lz":                     {0, "", codec.ErrCorrupt},
	"bad-1-v1-magic-1.lz":                    {0, "", codec.ErrCorrupt},
	"bad-1-v1-magic-2.lz":                    {0, "", codec.ErrCorrupt},
	"bad-1-v1-member-size.lz":                {0, "", codec.ErrCorrupt},
	"bad-1-v1-trailing-magic.lz":             {0, "", codec.ErrCorrupt},
	"bad-1-v1-uncomp-size.lz":                {0, "", codec.ErrCorrupt},
}

func TestSuite(t *testing.T) {
	dir := suite.Dir(t, "tukaani-project__xz/tests/files")
	ents, err := os.ReadDir(dir)
	if err != nil {
		t.Fatal(err)
	}
	seen := 0
	for _, e := range ents {
		if e.Name() == "README" {
			continue
		}
		want, ok := suiteFiles[e.Name()]
		if !ok {
			t.Errorf("%s: not in the table", e.Name())
			continue
		}
		seen++
		out, err := decode(read(t, filepath.Join(dir, e.Name())))
		if err != want.err || len(out) != want.out || want.sum != "" && suite.Sum(out) != want.sum {
			t.Errorf("%s: %d bytes, %v; want %d bytes, %v", e.Name(), len(out), err, want.out, want.err)
		}
	}
	if seen != len(suiteFiles) {
		t.Errorf("%d suite files, table has %d", seen, len(suiteFiles))
	}
}

// TestVectors decodes testdata made with xz 5.8.1 from input.bin (8 KiB
// of x86-64 code and 8 KiB of text): every check, every branch filter
// (x86 also with start=4096), Delta+x86, 4 KiB blocks, lc=0 lp=2 pb=0,
// preset 0, and two streams with 4 and 8 bytes of Stream Padding.
func TestVectors(t *testing.T) {
	input := read(t, "testdata/input.bin")
	names, err := filepath.Glob("testdata/*.xz")
	if err != nil || len(names) != 18 {
		t.Fatalf("testdata: %v %d", err, len(names))
	}
	for _, name := range names {
		out, err := decode(read(t, name))
		if err != nil || !bytes.Equal(out, input) {
			t.Errorf("%s: %d bytes, %v", name, len(out), err)
		}
	}
}

// TestTruncated: every proper prefix is unexpected end of input and what
// was returned is a prefix of the output.
func TestTruncated(t *testing.T) {
	input := read(t, "testdata/input.bin")
	for _, name := range []string{"check-sha256.xz", "bcj-x86.xz", "blocks.xz", "streams.xz"} {
		full := read(t, "testdata/"+name)
		// Stream Padding may be cut at a multiple of four bytes.
		end := len(full)
		if name == "streams.xz" {
			end -= 8
		}
		for n := range end {
			out, err := decode(full[:n])
			if name == "streams.xz" {
				// The first stream ends with "YZ" before 4 bytes of padding:
				// ending there or after the padding is valid, inside it not.
				pad := bytes.Index(full, []byte("YZ\x00\x00\x00\x00\xfd7zXZ")) + 2
				if n == pad || n == pad+4 {
					if err != nil || len(out) != 8192 {
						t.Fatalf("%s prefix %d: %d bytes, %v", name, n, len(out), err)
					}
					continue
				}
				if n > pad && n < pad+4 {
					if err != codec.ErrCorrupt || len(out) != 8192 {
						t.Fatalf("%s prefix %d: %d bytes, %v", name, n, len(out), err)
					}
					continue
				}
			}
			if err != codec.ErrUnexpectedEOF || !bytes.HasPrefix(input, out) {
				t.Fatalf("%s prefix %d: %d bytes, %v", name, n, len(out), err)
			}
		}
	}
}

// stream builds an xz stream with check none and one block whose header
// carries the given filter flags, followed by data.
func stream(filters []byte, data []byte) []byte {
	b := []byte{0xFD, '7', 'z', 'X', 'Z', 0, 0, 0}
	b = binary.LittleEndian.AppendUint32(b, crc32.ChecksumIEEE([]byte{0, 0}))
	nf := 0
	for i := 0; i < len(filters); {
		// filters is a list of id, size, props... with one-byte VLIs.
		i += 2 + int(filters[i+1])
		nf++
	}
	h := []byte{0, byte(nf - 1)}
	h = append(h, filters...)
	for (len(h)+4)%4 != 0 {
		h = append(h, 0)
	}
	h[0] = byte((len(h)+4)/4 - 1)
	h = binary.LittleEndian.AppendUint32(h, crc32.ChecksumIEEE(h))
	b = append(b, h...)
	return append(b, data...)
}

func TestHeaders(t *testing.T) {
	lzma2 := func(dict byte) []byte { return []byte{0x21, 1, dict} }
	cases := []struct {
		name    string
		filters []byte
		err     error
	}{
		{"dict 1 GiB", lzma2(36), codec.ErrUnexpectedEOF},
		{"dict 1.5 GiB", lzma2(37), codec.ErrUnsupportedDictionarySize},
		{"dict 4 GiB-1", lzma2(40), codec.ErrUnsupportedDictionarySize},
		{"dict byte 41", lzma2(41), codec.ErrCorrupt},
		{"LZMA2 props size 2", []byte{0x21, 2, 0, 0}, codec.ErrCorrupt},
		{"filter 0x0C", append([]byte{0x0C, 0}, lzma2(0)...), codec.ErrUnsupportedFilter},
		{"filter 0x02", append([]byte{0x02, 0}, lzma2(0)...), codec.ErrUnsupportedFilter},
		{"unsupported before bad props", append([]byte{0x0C, 9}, lzma2(0)...), codec.ErrUnsupportedFilter},
		{"PowerPC start 2", append([]byte{0x05, 4, 2, 0, 0, 0}, lzma2(0)...), codec.ErrCorrupt},
		{"IA-64 start 16", append([]byte{0x06, 4, 16, 0, 0, 0}, lzma2(0)...), codec.ErrUnexpectedEOF},
		{"ARM-Thumb start 1", append([]byte{0x08, 4, 1, 0, 0, 0}, lzma2(0)...), codec.ErrCorrupt},
		{"x86 start 1", append([]byte{0x04, 4, 1, 0, 0, 0}, lzma2(0)...), codec.ErrUnexpectedEOF},
		{"BCJ props size 1", append([]byte{0x04, 1, 0}, lzma2(0)...), codec.ErrCorrupt},
		{"Delta props size 0", append([]byte{0x03, 0}, lzma2(0)...), codec.ErrCorrupt},
		{"Delta last", []byte{0x03, 1, 0}, codec.ErrCorrupt},
		{"LZMA2 twice", append(lzma2(0), lzma2(0)...), codec.ErrCorrupt},
	}
	for _, c := range cases {
		_, err := decode(stream(c.filters, nil))
		if err != c.err {
			t.Errorf("%s: %v, want %v", c.name, err, c.err)
		}
	}
	// LZMA2 data: an uncompressed chunk with dictionary reset, "abc".
	good := []byte{0x01, 0x00, 0x02, 'a', 'b', 'c', 0x00}
	lz := lzma2(0)
	chunks := []struct {
		name string
		data []byte
		out  int
		err  error
	}{
		{"first chunk without dictionary reset", []byte{0x02, 0x00, 0x02, 'a', 'b', 'c', 0x00}, 0, codec.ErrCorrupt},
		{"control 0x03", []byte{0x03}, 0, codec.ErrCorrupt},
		{"LZMA without properties", []byte{0x01, 0x00, 0x00, 'a', 0xA0, 0, 0, 0, 4}, 1, codec.ErrCorrupt},
		{"properties 225", []byte{0xE0, 0, 0, 0, 4, 225}, 0, codec.ErrCorrupt},
		{"properties lc+lp=5", []byte{0xE0, 0, 0, 0, 4, 5*9 + 0 + 4 + 9*1}, 0, codec.ErrCorrupt},
		{"padding non-zero", append(bytes.Clone(good), 1), 3, codec.ErrCorrupt},
		{"index missing", append(bytes.Clone(good), 0), 3, codec.ErrUnexpectedEOF},
	}
	for _, c := range chunks {
		out, err := decode(stream(lz, c.data))
		if err != c.err || len(out) != c.out {
			t.Errorf("%s: %d bytes, %v; want %d bytes, %v", c.name, len(out), err, c.out, c.err)
		}
	}
	empty := read(t, "testdata/check-none.xz")
	trailing := []struct {
		name string
		tail []byte
		err  error
	}{
		{"padding 4", []byte{0, 0, 0, 0}, nil},
		{"padding 3", []byte{0, 0, 0}, codec.ErrCorrupt},
		{"padding 5 then stream", append([]byte{0, 0, 0, 0, 0}, empty...), codec.ErrCorrupt},
		{"garbage", []byte{'x'}, codec.ErrCorrupt},
		{"magic prefix", []byte{0xFD, '7'}, codec.ErrUnexpectedEOF},
	}
	input := read(t, "testdata/input.bin")
	for _, c := range trailing {
		out, err := decode(append(bytes.Clone(empty), c.tail...))
		if err != c.err || !bytes.Equal(out, input) {
			t.Errorf("%s: %d bytes, %v; want %v", c.name, len(out), err, c.err)
		}
	}
	_, err := decode(nil)
	if err != codec.ErrUnexpectedEOF {
		t.Errorf("empty input: %v", err)
	}
}

// TestMutations: random corruptions never panic and fail only with
// contract errors.
func TestMutations(t *testing.T) {
	r := rand.New(rand.NewPCG(3, 4))
	for _, name := range []string{"check-crc64.xz", "bcj-x86.xz", "delta-x86.xz", "blocks.xz"} {
		src := read(t, "testdata/"+name)
		for range 1000 {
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
	for _, name := range []string{"check-crc32.xz", "bcj-arm64.xz", "streams.xz"} {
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
