// Package xz is a streaming decoder for the .xz file format (1.2.1): stream
// header and footer, blocks, index, stream padding, concatenated streams,
// LZMA2 with the full LZMA decoder, the Delta and all branch (BCJ) filters,
// and the None, CRC32, CRC64 and SHA-256 checks. It follows the decoder
// contract of `sting __decode`.
//
// Semantics shared with the C build:
//   - Magic bytes are checked byte by byte as they arrive. CRC-protected
//     structures (stream header flags, block header, stream footer) are read
//     whole, their CRC32 is checked first (checksum mismatch), then their
//     fields in order.
//   - Block header: reserved flag bits, then Compressed Size (0 or a block
//     of 2^63 bytes or more is corrupt), Uncompressed Size, then per filter
//     its id (an id the format does not define is an unsupported filter),
//     properties size and properties (LZMA2 dictionary over 2^30 bytes is
//     an unsupported dictionary size), then the chain shape (LZMA2 last and
//     only last), then zero Header Padding. Otherwise corrupt input.
//   - LZMA2 is released one chunk at a time: a chunk's header and data are
//     read whole, decoded, checked against the block header's sizes, and
//     only then passed through the filters (see stage) and returned.
//   - At the end of the block the filters flush, then the sizes, Block
//     Padding and the check are verified.
//   - The index is checked against the decoded blocks as it is read; its
//     padding byte by byte; its CRC32 last. The footer: magic, CRC32,
//     flags equal to the header's, Backward Size.
//   - Stream Padding is NUL bytes in multiples of four; the input may end
//     only after a stream footer and its padding.
package xz

import (
	"bufio"
	"crypto/sha256"
	"encoding/binary"
	"hash"
	"hash/crc32"
	"hash/crc64"
	"io"

	"github.com/lambda-run/Sting/codec"
)

const (
	stStream   = iota // expecting the first stream
	stBlock           // expecting a block header or the index
	stChunk           // inside LZMA2 data
	stBlockEnd        // LZMA2 ended; filters flushed
	stPadding         // after a stream footer
)

const unpaddedMax = 0x7FFFFFFFFFFFFFFC

var (
	magic    = [6]byte{0xFD, '7', 'z', 'X', 'Z', 0x00}
	crc64Tab = crc64.MakeTable(crc64.ECMA)
)

type record struct{ unpadded, uncompressed uint64 }

// Reader decodes an xz file.
type Reader struct {
	in    *bufio.Reader
	err   error
	out   []byte
	state int

	flags     [2]byte
	checkID   byte
	checkSize int
	records   []record

	hdrSize   int
	csizeDecl uint64 // ^0 when absent
	usizeDecl uint64
	csize     uint64
	usize     uint64
	stages    []*stage

	lz            lzmaState
	win           window
	needDictReset bool
	needProps     bool
	chunkBuf      []byte
	scratch       []byte

	crc32 uint32
	crc64 uint64
	sha   hash.Hash
	hdr   [1024]byte
}

// NewReader returns a decoder reading an xz file from r.
func NewReader(r io.Reader) *Reader {
	br, ok := r.(*bufio.Reader)
	if !ok {
		br = bufio.NewReaderSize(r, 128<<10)
	}
	return &Reader{in: br}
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

func (z *Reader) step() error {
	switch z.state {
	case stStream:
		b, err := z.readByte()
		if err != nil {
			return err
		}
		return z.streamHeader(b)
	case stBlock:
		b, err := z.readByte()
		if err != nil {
			return err
		}
		if b == 0 {
			return z.index()
		}
		return z.blockHeader(b)
	case stChunk:
		return z.chunk()
	case stBlockEnd:
		return z.blockEnd()
	}
	// Stream Padding, then the end of the input or another stream.
	pad := 0
	for {
		b, err := z.in.ReadByte()
		if err == io.EOF {
			if pad%4 != 0 {
				return codec.ErrCorrupt
			}
			return io.EOF
		}
		if err != nil {
			return err
		}
		if b == 0 {
			pad++
			continue
		}
		if pad%4 != 0 {
			return codec.ErrCorrupt
		}
		return z.streamHeader(b)
	}
}

// streamHeader reads a stream header whose first byte is b.
func (z *Reader) streamHeader(b byte) error {
	if b != magic[0] {
		return codec.ErrCorrupt
	}
	for _, want := range magic[1:] {
		c, err := z.readByte()
		if err != nil {
			return err
		}
		if c != want {
			return codec.ErrCorrupt
		}
	}
	var h [6]byte
	err := codec.ReadFull(z.in, h[:])
	if err != nil {
		return err
	}
	if crc32.ChecksumIEEE(h[:2]) != binary.LittleEndian.Uint32(h[2:]) {
		return codec.ErrChecksum
	}
	if h[0] != 0 || h[1]&0xF0 != 0 {
		return codec.ErrCorrupt
	}
	z.checkID = h[1]
	switch z.checkID {
	case 0x00:
		z.checkSize = 0
	case 0x01:
		z.checkSize = 4
	case 0x04:
		z.checkSize = 8
	case 0x0A:
		z.checkSize = 32
	default:
		return codec.ErrUnsupportedCheck
	}
	z.flags = [2]byte{h[0], h[1]}
	z.records = z.records[:0]
	z.state = stBlock
	return nil
}

// vli decodes a variable-length integer from b: at most 9 bytes, minimal
// encoding, within b.
func vli(b []byte) (uint64, int, bool) {
	var v uint64
	for i := 0; i < 9 && i < len(b); i++ {
		c := b[i]
		v |= uint64(c&0x7F) << (7 * uint(i))
		if c&0x80 == 0 {
			if i > 0 && c == 0 {
				return 0, 0, false
			}
			return v, i + 1, true
		}
	}
	return 0, 0, false
}

func (z *Reader) blockHeader(b byte) error {
	size := (int(b) + 1) * 4
	h := z.hdr[:size]
	h[0] = b
	err := codec.ReadFull(z.in, h[1:])
	if err != nil {
		return err
	}
	end := size - 4
	if crc32.ChecksumIEEE(h[:end]) != binary.LittleEndian.Uint32(h[end:]) {
		return codec.ErrChecksum
	}
	flags := h[1]
	if flags&0x3C != 0 {
		return codec.ErrCorrupt
	}
	p := 2
	z.csizeDecl, z.usizeDecl = ^uint64(0), ^uint64(0)
	if flags&0x40 != 0 {
		v, n, ok := vli(h[p:end])
		if !ok || v == 0 || v > unpaddedMax-uint64(size+z.checkSize) {
			return codec.ErrCorrupt
		}
		z.csizeDecl = v
		p += n
	}
	if flags&0x80 != 0 {
		v, n, ok := vli(h[p:end])
		if !ok {
			return codec.ErrCorrupt
		}
		z.usizeDecl = v
		p += n
	}
	nf := int(flags&3) + 1
	type filter struct {
		id    uint64
		props []byte
	}
	var chain [4]filter
	var dict uint32
	for i := range nf {
		id, n, ok := vli(h[p:end])
		if !ok {
			return codec.ErrCorrupt
		}
		p += n
		switch id {
		case idDelta, idX86, idPowerPC, idIA64, idARM, idARMThumb, idSPARC, idARM64, idRISCV, idLZMA2:
		default:
			return codec.ErrUnsupportedFilter
		}
		psize, n, ok := vli(h[p:end])
		if !ok || psize > uint64(end-p-n) {
			return codec.ErrCorrupt
		}
		p += n
		props := h[p : p+int(psize)]
		p += int(psize)
		switch id {
		case idLZMA2:
			if len(props) != 1 || props[0] > 40 {
				return codec.ErrCorrupt
			}
			if props[0] == 40 {
				dict = 0xFFFFFFFF
			} else {
				dict = (2 | uint32(props[0])&1) << (props[0]/2 + 11)
			}
			if dict > 1<<30 {
				return codec.ErrUnsupportedDictionarySize
			}
		case idDelta:
			if len(props) != 1 {
				return codec.ErrCorrupt
			}
		default:
			if len(props) != 0 && len(props) != 4 {
				return codec.ErrCorrupt
			}
			if len(props) == 4 && binary.LittleEndian.Uint32(props)%bcjAlign[id] != 0 {
				return codec.ErrCorrupt
			}
		}
		chain[i] = filter{id, props}
	}
	for i := range nf {
		if (chain[i].id == idLZMA2) != (i == nf-1) {
			return codec.ErrCorrupt
		}
	}
	for _, c := range h[p:end] {
		if c != 0 {
			return codec.ErrCorrupt
		}
	}
	z.hdrSize = size
	z.csize, z.usize = 0, 0
	z.stages = z.stages[:0]
	for i := range nf - 1 {
		z.stages = append(z.stages, newStage(chain[i].id, chain[i].props))
	}
	z.win.init(dict)
	z.needDictReset, z.needProps = true, true
	z.crc32, z.crc64 = 0, 0
	if z.checkID == 0x0A {
		if z.sha == nil {
			z.sha = sha256.New()
		}
		z.sha.Reset()
	}
	z.state = stChunk
	return nil
}

// chunk reads and decodes one LZMA2 chunk (or the end marker).
func (z *Reader) chunk() error {
	ctrl, err := z.readByte()
	if err != nil {
		return err
	}
	z.csize++
	if ctrl == 0x00 {
		var data []byte
		for i := len(z.stages) - 1; i >= 0; i-- {
			data = z.stages[i].push(data, true)
		}
		z.emit(data)
		z.state = stBlockEnd
		return nil
	}
	dictReset := false
	if ctrl >= 0xE0 || ctrl == 1 {
		z.needProps = true
		dictReset = true
	} else if z.needDictReset {
		return codec.ErrCorrupt
	}
	lzma := ctrl >= 0x80
	if lzma {
		if ctrl >= 0xC0 {
			z.needProps = false
		} else if z.needProps {
			return codec.ErrCorrupt
		}
	} else if ctrl > 2 {
		return codec.ErrCorrupt
	}
	if dictReset {
		z.needDictReset = false
		z.win.reset()
	}
	var h [5]byte
	hl := 2
	if lzma {
		hl = 4
		if ctrl >= 0xC0 {
			hl = 5
		}
	}
	err = codec.ReadFull(z.in, h[:hl])
	if err != nil {
		return err
	}
	z.csize += uint64(hl)
	var usize, csize int
	if lzma {
		usize = int(ctrl&0x1F)<<16 + int(h[0])<<8 + int(h[1]) + 1
		csize = int(h[2])<<8 + int(h[3]) + 1
		if ctrl >= 0xC0 {
			pb := h[4]
			if pb > (4*5+4)*9+8 {
				return codec.ErrCorrupt
			}
			z.lz.pb = uint(pb / 45)
			pb -= byte(z.lz.pb) * 45
			z.lz.lp = uint(pb / 9)
			z.lz.lc = uint(pb) - z.lz.lp*9
			if z.lz.lc+z.lz.lp > 4 {
				return codec.ErrCorrupt
			}
		}
		if ctrl >= 0xA0 {
			z.lz.reset()
		}
	} else {
		usize = int(h[0])<<8 + int(h[1]) + 1
		csize = usize
	}
	if z.chunkBuf == nil {
		z.chunkBuf = make([]byte, 1<<16+chunkPad)
	}
	in := z.chunkBuf[:csize]
	err = codec.ReadFull(z.in, in)
	if err != nil {
		return err
	}
	z.csize += uint64(csize)
	z.win.ensure(usize)
	if lzma {
		clear(z.chunkBuf[csize : csize+chunkPad])
		err = z.lz.chunk(&z.win, z.chunkBuf, csize, usize)
		if err != nil {
			return err
		}
	} else {
		z.win.copyIn(in)
		z.win.written(usize)
	}
	if z.csize > z.csizeDecl || z.usize+uint64(usize) > z.usizeDecl {
		return codec.ErrCorrupt
	}
	z.usize += uint64(usize)
	a, b := z.win.span(usize)
	if len(z.stages) == 0 {
		if b == nil {
			z.emit(a)
			return nil
		}
		z.scratch = append(append(z.scratch[:0], a...), b...)
		z.emit(z.scratch)
		return nil
	}
	data := append(append(z.scratch[:0], a...), b...)
	z.scratch = data
	for i := len(z.stages) - 1; i >= 0; i-- {
		data = z.stages[i].push(data, false)
	}
	z.emit(data)
	return nil
}

// emit releases decoded block data, feeding the block check.
func (z *Reader) emit(b []byte) {
	if len(b) == 0 {
		return
	}
	switch z.checkID {
	case 0x01:
		z.crc32 = crc32.Update(z.crc32, crc32.IEEETable, b)
	case 0x04:
		z.crc64 = crc64.Update(z.crc64, crc64Tab, b)
	case 0x0A:
		z.sha.Write(b)
	}
	z.out = b
}

func (z *Reader) blockEnd() error {
	if z.csizeDecl != ^uint64(0) && z.csize != z.csizeDecl {
		return codec.ErrCorrupt
	}
	if z.usizeDecl != ^uint64(0) && z.usize != z.usizeDecl {
		return codec.ErrCorrupt
	}
	for i := (4 - z.csize%4) % 4; i > 0; i-- {
		b, err := z.readByte()
		if err != nil {
			return err
		}
		if b != 0 {
			return codec.ErrCorrupt
		}
	}
	var c [32]byte
	err := codec.ReadFull(z.in, c[:z.checkSize])
	if err != nil {
		return err
	}
	ok := true
	switch z.checkID {
	case 0x01:
		ok = binary.LittleEndian.Uint32(c[:]) == z.crc32
	case 0x04:
		ok = binary.LittleEndian.Uint64(c[:]) == z.crc64
	case 0x0A:
		var sum [32]byte
		ok = string(z.sha.Sum(sum[:0])) == string(c[:])
	}
	if !ok {
		return codec.ErrChecksum
	}
	unpadded := uint64(z.hdrSize) + z.csize + uint64(z.checkSize)
	z.records = append(z.records, record{unpadded, z.usize})
	z.state = stBlock
	return nil
}

// index reads the index (its indicator byte already read) and the footer.
func (z *Reader) index() error {
	crc := crc32.Update(0, crc32.IEEETable, []byte{0})
	size := uint64(1)
	readVLI := func() (uint64, error) {
		var v uint64
		for i := range 9 {
			b, err := z.readByte()
			if err != nil {
				return 0, err
			}
			crc = crc32.Update(crc, crc32.IEEETable, []byte{b})
			size++
			v |= uint64(b&0x7F) << (7 * uint(i))
			if b&0x80 == 0 {
				if i > 0 && b == 0 {
					return 0, codec.ErrCorrupt
				}
				return v, nil
			}
		}
		return 0, codec.ErrCorrupt
	}
	count, err := readVLI()
	if err != nil {
		return err
	}
	if count != uint64(len(z.records)) {
		return codec.ErrCorrupt
	}
	for _, rec := range z.records {
		v, err := readVLI()
		if err != nil {
			return err
		}
		if v != rec.unpadded {
			return codec.ErrCorrupt
		}
		v, err = readVLI()
		if err != nil {
			return err
		}
		if v != rec.uncompressed {
			return codec.ErrCorrupt
		}
	}
	for size%4 != 0 {
		b, err := z.readByte()
		if err != nil {
			return err
		}
		if b != 0 {
			return codec.ErrCorrupt
		}
		crc = crc32.Update(crc, crc32.IEEETable, []byte{0})
		size++
	}
	var c [4]byte
	err = codec.ReadFull(z.in, c[:])
	if err != nil {
		return err
	}
	if binary.LittleEndian.Uint32(c[:]) != crc {
		return codec.ErrChecksum
	}
	size += 4
	var f [12]byte
	err = codec.ReadFull(z.in, f[:])
	if err != nil {
		return err
	}
	if f[10] != 'Y' || f[11] != 'Z' {
		return codec.ErrCorrupt
	}
	if crc32.ChecksumIEEE(f[4:10]) != binary.LittleEndian.Uint32(f[:4]) {
		return codec.ErrChecksum
	}
	if f[8] != z.flags[0] || f[9] != z.flags[1] {
		return codec.ErrCorrupt
	}
	if (uint64(binary.LittleEndian.Uint32(f[4:8]))+1)*4 != size {
		return codec.ErrCorrupt
	}
	z.state = stPadding
	return nil
}
