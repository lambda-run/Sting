// Package zstd is a streaming Zstandard decoder (RFC 8878) without
// dictionary support, following the decoder contract of `sting __decode`.
//
// Semantics shared with the C build:
//   - Frames and skippable frames may be concatenated; the input may end
//     only between frames (and must hold at least one).
//   - Magic numbers are checked byte by byte as they arrive; the rest of a
//     frame header is read whole, then checked in this order: reserved bit
//     (corrupt input), Dictionary_ID != 0 (unsupported dictionary),
//     Window_Size > 2^27 (unsupported window size).
//   - Output is released one block at a time: a block is read whole
//     (Block_Size bytes), decoded, and returned only if it decodes
//     completely; the Frame_Content_Size check (total so far above it, or
//     the last block ending below it) also happens before release.
//   - Every bitstream must be consumed exactly; offsets must stay within
//     both the frame's output and Window_Size; Huffman/FSE acceptance is
//     the reference libzstd's.
//   - The 4-byte content checksum (low 32 bits of XXH64) is read after the
//     last block has been returned.
package zstd

import (
	"bufio"
	"encoding/binary"
	"io"

	"github.com/lambda-run/Sting/codec"
)

const (
	maxWindow = 1 << 27
	maxBlock  = 128 << 10
	slack     = 64 // spare bytes past a block's maximum in the history
)

const (
	stFrame = iota // expecting a frame (or the end of the input)
	stBlock        // expecting a block header
	stCheck        // expecting the content checksum
)

// Reader decodes a zstd stream.
type Reader struct {
	in     *bufio.Reader
	err    error
	out    []byte
	state  int
	frames int

	window   uint64
	blockMax int
	fcs      uint64
	hasFCS   bool
	check    bool
	produced uint64
	xx       xxh64

	hist []byte // frame history and the block being decoded
	cbuf []byte
	lit  []byte

	huff    huffTable
	hasHuff bool
	hasSeq  bool
	llTab   seqTable
	ofTab   seqTable
	mlTab   seqTable
	llCur   *seqTable
	ofCur   *seqTable
	mlCur   *seqTable
	reps    [3]uint64
}

// NewReader returns a decoder reading compressed data from r.
func NewReader(r io.Reader) *Reader {
	br, ok := r.(*bufio.Reader)
	if !ok {
		br = bufio.NewReaderSize(r, 128<<10)
	}
	return &Reader{in: br, lit: make([]byte, maxBlock+slack)}
}

// Read implements io.Reader.
func (z *Reader) Read(p []byte) (int, error) {
	for len(z.out) == 0 {
		if z.err != nil {
			return 0, z.err
		}
		z.err = z.step()
	}
	n := copy(p, z.out)
	z.out = z.out[n:]
	return n, nil
}

// WriteTo implements io.WriterTo, handing decoded data to w without an
// intermediate copy; it stops at the first error, after writing every
// byte decoded before it.
func (z *Reader) WriteTo(w io.Writer) (int64, error) {
	var n int64
	for {
		if len(z.out) > 0 {
			k, err := w.Write(z.out)
			n += int64(k)
			z.out = z.out[k:]
			if err != nil {
				return n, err
			}
			continue
		}
		if z.err == io.EOF {
			return n, nil
		}
		if z.err != nil {
			return n, z.err
		}
		z.err = z.step()
	}
}

func (z *Reader) readByte() (byte, error) {
	b, err := z.in.ReadByte()
	if err == io.EOF {
		return 0, codec.ErrUnexpectedEOF
	}
	return b, err
}

// magic checks the bytes after the first one of a magic number.
func (z *Reader) magic(rest ...byte) error {
	for _, want := range rest {
		b, err := z.readByte()
		if err != nil {
			return err
		}
		if b != want {
			return codec.ErrCorrupt
		}
	}
	return nil
}

func (z *Reader) step() error {
	switch z.state {
	case stBlock:
		return z.nextBlock()
	case stCheck:
		var c [4]byte
		err := codec.ReadFull(z.in, c[:])
		if err != nil {
			return err
		}
		if binary.LittleEndian.Uint32(c[:]) != uint32(z.xx.sum()) {
			return codec.ErrChecksum
		}
		z.state = stFrame
		return nil
	}
	b, err := z.in.ReadByte()
	if err == io.EOF {
		if z.frames > 0 {
			return io.EOF
		}
		return codec.ErrUnexpectedEOF
	}
	if err != nil {
		return err
	}
	z.frames++
	switch {
	case b == 0x28:
		err = z.magic(0xB5, 0x2F, 0xFD)
		if err != nil {
			return err
		}
		return z.frameHeader()
	case b&0xF0 == 0x50:
		err = z.magic(0x2A, 0x4D, 0x18)
		if err != nil {
			return err
		}
		var s [4]byte
		err = codec.ReadFull(z.in, s[:])
		if err != nil {
			return err
		}
		size := int(binary.LittleEndian.Uint32(s[:]))
		n, err := z.in.Discard(size)
		if n < size {
			if err == io.EOF || err == nil {
				return codec.ErrUnexpectedEOF
			}
			return err
		}
		return nil
	}
	return codec.ErrCorrupt
}

func (z *Reader) frameHeader() error {
	fhd, err := z.readByte()
	if err != nil {
		return err
	}
	single := fhd&0x20 != 0
	didSize := [4]int{0, 1, 2, 4}[fhd&3]
	fcsSize := [4]int{0, 2, 4, 8}[fhd>>6]
	if fcsSize == 0 && single {
		fcsSize = 1
	}
	wdSize := 1
	if single {
		wdSize = 0
	}
	var h [14]byte
	hb := h[:wdSize+didSize+fcsSize]
	err = codec.ReadFull(z.in, hb)
	if err != nil {
		return err
	}
	if fhd&0x08 != 0 {
		return codec.ErrCorrupt
	}
	did := le(hb[wdSize : wdSize+didSize])
	if did != 0 {
		return codec.ErrUnsupportedDictionary
	}
	z.hasFCS = fcsSize > 0
	z.fcs = le(hb[wdSize+didSize:])
	if fcsSize == 2 {
		z.fcs += 256
	}
	if single {
		z.window = z.fcs
	} else {
		wd := hb[0]
		base := uint64(1) << (10 + wd>>3)
		z.window = base + (base>>3)*uint64(wd&7)
	}
	if z.window > maxWindow {
		return codec.ErrUnsupportedWindowSize
	}
	z.blockMax = int(min(z.window, maxBlock))
	z.check = fhd&0x04 != 0
	z.xx.reset()
	z.produced = 0
	z.hist = z.hist[:0]
	z.hasHuff = false
	z.hasSeq = false
	z.reps = [3]uint64{1, 4, 8}
	z.state = stBlock
	return nil
}

func le(b []byte) uint64 {
	var v uint64
	for i, c := range b {
		v |= uint64(c) << (8 * i)
	}
	return v
}

// room makes space for one more block after the history, sliding the
// history down to the window or growing the buffer as needed.
func (z *Reader) room() {
	need := len(z.hist) + z.blockMax + slack
	if need <= cap(z.hist) {
		return
	}
	if uint64(len(z.hist)) > z.window {
		keep := int(z.window)
		copy(z.hist, z.hist[len(z.hist)-keep:])
		z.hist = z.hist[:keep]
		need = keep + z.blockMax + slack
		if need <= cap(z.hist) {
			return
		}
	}
	// Grow geometrically up to window + extra, where extra (how much
	// output passes between two slides) is the window itself, at most
	// 16 MiB beyond it, and at least 1 MiB.
	extra := min(max(int(z.window), 1<<20), int(z.window)/2+16<<20)
	limit := int(z.window) + extra + z.blockMax + slack
	c := max(need, min(2*cap(z.hist), limit), 64<<10)
	nh := make([]byte, len(z.hist), c)
	copy(nh, z.hist)
	z.hist = nh
}

func (z *Reader) nextBlock() error {
	var h [3]byte
	err := codec.ReadFull(z.in, h[:])
	if err != nil {
		return err
	}
	hv := uint32(h[0]) | uint32(h[1])<<8 | uint32(h[2])<<16
	last := hv&1 != 0
	typ := (hv >> 1) & 3
	size := int(hv >> 3)
	// libzstd also checks an RLE block's one input byte against the maximum.
	if typ == 3 || size > z.blockMax || typ == 1 && z.blockMax < 1 {
		return codec.ErrCorrupt
	}
	z.room()
	start := len(z.hist)
	dst := z.hist[start : start+z.blockMax]
	var n int
	switch typ {
	case 0:
		err = codec.ReadFull(z.in, dst[:size])
		n = size
	case 1:
		var b byte
		b, err = z.readByte()
		if err == nil {
			d := dst[:size]
			for i := range d {
				d[i] = b
			}
			n = size
		}
	default:
		if cap(z.cbuf) < size {
			// Slack: raw literals are read 16 bytes at a time.
			z.cbuf = make([]byte, maxBlock+slack)
		}
		src := z.cbuf[:size]
		err = codec.ReadFull(z.in, src)
		if err == nil {
			n, err = z.block(src, start)
		}
	}
	if err != nil {
		return err
	}
	z.produced += uint64(n)
	if z.hasFCS && (z.produced > z.fcs || last && z.produced != z.fcs) {
		return codec.ErrCorrupt
	}
	z.hist = z.hist[:start+n]
	z.out = z.hist[start:]
	if z.check {
		z.xx.write(z.out)
	}
	if last {
		z.state = stFrame
		if z.check {
			z.state = stCheck
		}
	}
	return nil
}
