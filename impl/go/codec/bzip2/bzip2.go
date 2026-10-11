// Package bzip2 is a streaming bzip2 decoder with the exact acceptance
// rules and output of the reference bzip2 1.0.8 (decompress.c, bzlib.c),
// including randomised blocks and concatenated streams. It follows the
// decoder contract of `sting __decode`.
//
// Semantics shared with the C build:
//   - Every check sits where decompress.c makes it, in bitstream order; the
//     input ending before a check is reached is unexpected end of input.
//   - Huffman codes are decoded with the reference limit/base/perm
//     procedure, so invalid code length sets behave as in bzip2 (a code
//     longer than 20 bits, or a perm index outside the alphabet, is
//     corrupt input).
//   - A block's Huffman/MTF stage completes before any of its output; the
//     inverse BWT and run-length decoding then stream the block, and the
//     block CRC is compared after its last byte (checksum mismatch). A
//     block whose run-length data ends in a run of four without a count
//     byte writes what bzip2 writes, then is corrupt input.
//   - The stream CRC is compared after the end-of-stream marker; the rest
//     of the last byte is skipped and the input may end or start another
//     stream ('B', 'Z', 'h' checked byte by byte).
package bzip2

import (
	"bufio"
	"io"

	"github.com/lambda-run/Sting/codec"
)

const (
	maxGroups    = 6
	maxAlpha     = 258
	maxSelectors = 18002
	maxCodeLen   = 23
	groupSize    = 50
	tableBits    = 10
)

const (
	stStream = iota // expecting a stream header
	stBlock         // expecting a block header or the end of stream
	stOutput        // writing a block
	stNext          // after a stream: end of input or another stream
)

// group is one Huffman table: the reference limit/base/perm arrays plus
// a lookup table over the next tableBits bits.
type group struct {
	limit  [maxCodeLen]int32
	base   [maxCodeLen]int32
	perm   [maxAlpha]int32
	minLen int
	fast   [1 << tableBits]uint32 // sym | len<<16; fastSlow / fastBad flags
}

const (
	fastSlow = 1 << 30 // needs more than tableBits bits
	fastBad  = 1 << 31 // corrupt: perm index out of range
)

// Reader decodes bzip2 streams.
type Reader struct {
	in  *bufio.Reader
	err error

	bits  uint64 // bit buffer, the next bits in the low nbits bits
	nbits uint
	inErr error // first error from the input (io.EOF at its end)

	state     int
	streams   int
	nblockMax int
	combined  uint32

	// Block decoding.
	groups    [maxGroups]group
	selectors [maxSelectors]uint8
	tt        []uint32
	storedCRC uint32
	crc       uint32

	// Inverse BWT and run-length state (bzlib.c unRLE_obuf_to_output_FAST).
	tPos   uint32
	used   int
	nblock int
	k0     int
	outLen int
	outCh  byte
	rand   bool
	rNToGo int
	rTPos  int
}

// NewReader returns a decoder reading bzip2 data from r.
func NewReader(r io.Reader) *Reader {
	br, ok := r.(*bufio.Reader)
	if !ok {
		br = bufio.NewReaderSize(r, 128<<10)
	}
	return &Reader{in: br}
}

// fill tops the bit buffer up to at least 57 bits while input remains.
func (z *Reader) fill() {
	for z.nbits <= 56 && z.inErr == nil {
		b, err := z.in.ReadByte()
		if err != nil {
			z.inErr = err
			return
		}
		z.bits = z.bits<<8 | uint64(b)
		z.nbits += 8
	}
}

// eofErr is the error for wanting more bits than the input has.
func (z *Reader) eofErr() error {
	if z.inErr != nil && z.inErr != io.EOF {
		return z.inErr
	}
	return codec.ErrUnexpectedEOF
}

func (z *Reader) getBits(n uint) (uint32, error) {
	if z.nbits < n {
		z.fill()
		if z.nbits < n {
			return 0, z.eofErr()
		}
	}
	z.nbits -= n
	return uint32(z.bits>>z.nbits) & (1<<n - 1), nil
}

// Read implements io.Reader.
func (z *Reader) Read(p []byte) (int, error) {
	for {
		if z.err != nil {
			return 0, z.err
		}
		if z.state == stOutput {
			if len(p) == 0 {
				return 0, nil
			}
			n := z.output(p)
			if n > 0 {
				return n, nil
			}
			continue
		}
		z.err = z.step()
	}
}

func (z *Reader) step() error {
	switch z.state {
	case stNext:
		// Skip to a byte boundary; the input may end here.
		z.nbits -= z.nbits % 8
		if z.nbits == 0 {
			z.fill()
			if z.nbits == 0 {
				if z.inErr != io.EOF {
					return z.inErr
				}
				return io.EOF
			}
		}
		return z.streamHeader()
	case stStream:
		return z.streamHeader()
	}
	return z.blockHeader()
}

func (z *Reader) streamHeader() error {
	for _, want := range []uint32{'B', 'Z', 'h'} {
		c, err := z.getBits(8)
		if err != nil {
			return err
		}
		if c != want {
			return codec.ErrCorrupt
		}
	}
	c, err := z.getBits(8)
	if err != nil {
		return err
	}
	if c < '1' || c > '9' {
		return codec.ErrCorrupt
	}
	z.nblockMax = 100000 * int(c-'0')
	if cap(z.tt) < z.nblockMax {
		z.tt = make([]uint32, z.nblockMax)
	}
	z.tt = z.tt[:z.nblockMax]
	z.combined = 0
	z.streams++
	z.state = stBlock
	return nil
}

func (z *Reader) blockHeader() error {
	c, err := z.getBits(8)
	if err != nil {
		return err
	}
	if c == 0x17 {
		for _, want := range []uint32{0x72, 0x45, 0x38, 0x50, 0x90} {
			c, err = z.getBits(8)
			if err != nil {
				return err
			}
			if c != want {
				return codec.ErrCorrupt
			}
		}
		stored, err := z.getBits(32)
		if err != nil {
			return err
		}
		if stored != z.combined {
			return codec.ErrChecksum
		}
		z.state = stNext
		return nil
	}
	if c != 0x31 {
		return codec.ErrCorrupt
	}
	for _, want := range []uint32{0x41, 0x59, 0x26, 0x53, 0x59} {
		c, err = z.getBits(8)
		if err != nil {
			return err
		}
		if c != want {
			return codec.ErrCorrupt
		}
	}
	z.storedCRC, err = z.getBits(32)
	if err != nil {
		return err
	}
	rnd, err := z.getBits(1)
	if err != nil {
		return err
	}
	origPtr, err := z.getBits(24)
	if err != nil {
		return err
	}
	if int(origPtr) > 10+z.nblockMax {
		return codec.ErrCorrupt
	}
	return z.blockBody(rnd == 1, int(origPtr))
}

func (z *Reader) blockBody(rnd bool, origPtr int) error {
	// Mapping table.
	used16, err := z.getBits(16)
	if err != nil {
		return err
	}
	var seqToUnseq [256]byte
	nInUse := 0
	for i := range 16 {
		if used16&(0x8000>>i) == 0 {
			continue
		}
		u, err := z.getBits(16)
		if err != nil {
			return err
		}
		for j := range 16 {
			if u&(0x8000>>j) != 0 {
				seqToUnseq[nInUse] = byte(i*16 + j)
				nInUse++
			}
		}
	}
	if nInUse == 0 {
		return codec.ErrCorrupt
	}
	alphaSize := nInUse + 2
	// Selectors.
	ng, err := z.getBits(3)
	if err != nil {
		return err
	}
	nGroups := int(ng)
	if nGroups < 2 || nGroups > maxGroups {
		return codec.ErrCorrupt
	}
	ns, err := z.getBits(15)
	if err != nil {
		return err
	}
	nSelectors := int(ns)
	if nSelectors < 1 {
		return codec.ErrCorrupt
	}
	for i := range nSelectors {
		j := 0
		for {
			b, err := z.getBits(1)
			if err != nil {
				return err
			}
			if b == 0 {
				break
			}
			j++
			if j >= nGroups {
				return codec.ErrCorrupt
			}
		}
		if i < maxSelectors {
			z.selectors[i] = uint8(j)
		}
	}
	nSelectors = min(nSelectors, maxSelectors)
	pos := [maxGroups]uint8{0, 1, 2, 3, 4, 5}
	for i := range nSelectors {
		v := z.selectors[i]
		tmp := pos[v]
		for ; v > 0; v-- {
			pos[v] = pos[v-1]
		}
		pos[0] = tmp
		z.selectors[i] = tmp
	}
	// Coding tables.
	var lens [maxGroups][maxAlpha]uint8
	for t := range nGroups {
		cur, err := z.getBits(5)
		if err != nil {
			return err
		}
		curr := int(cur)
		for i := range alphaSize {
			for {
				if curr < 1 || curr > 20 {
					return codec.ErrCorrupt
				}
				b, err := z.getBits(1)
				if err != nil {
					return err
				}
				if b == 0 {
					break
				}
				b, err = z.getBits(1)
				if err != nil {
					return err
				}
				if b == 0 {
					curr++
				} else {
					curr--
				}
			}
			lens[t][i] = uint8(curr)
		}
	}
	for t := range nGroups {
		z.groups[t].build(lens[t][:alphaSize], alphaSize)
	}
	return z.mtf(nSelectors, alphaSize, nInUse, &seqToUnseq, rnd, origPtr)
}

// build is BZ2_hbCreateDecodeTables plus the lookup table.
func (g *group) build(length []uint8, alphaSize int) {
	minLen, maxLen := 32, 0
	for _, l := range length {
		maxLen = max(maxLen, int(l))
		minLen = min(minLen, int(l))
	}
	pp := 0
	for i := minLen; i <= maxLen; i++ {
		for j, l := range length {
			if int(l) == i {
				g.perm[pp] = int32(j)
				pp++
			}
		}
	}
	g.base = [maxCodeLen]int32{}
	for _, l := range length {
		g.base[l+1]++
	}
	for i := 1; i < maxCodeLen; i++ {
		g.base[i] += g.base[i-1]
	}
	g.limit = [maxCodeLen]int32{}
	vec := int32(0)
	for i := minLen; i <= maxLen; i++ {
		vec += g.base[i+1] - g.base[i]
		g.limit[i] = vec - 1
		vec <<= 1
	}
	for i := minLen + 1; i <= maxLen; i++ {
		g.base[i] = (g.limit[i-1]+1)<<1 - g.base[i]
	}
	g.minLen = minLen
	// Lookup table: run the reference procedure over every tableBits-bit
	// prefix; entries that need more bits fall back to the slow path.
	for v := range 1 << tableBits {
		e := uint32(fastSlow)
		for zn := minLen; zn <= tableBits; zn++ {
			zvec := int32(v >> (tableBits - zn))
			if zvec <= g.limit[zn] {
				idx := zvec - g.base[zn]
				if idx < 0 || int(idx) >= alphaSize {
					e = fastBad | uint32(zn)<<16
				} else {
					e = uint32(g.perm[idx]) | uint32(zn)<<16
				}
				break
			}
		}
		g.fast[v] = e
	}
}

// sym decodes one symbol with group g (GET_MTF_VAL).
func (z *Reader) sym(g *group, alphaSize int) (int, error) {
	if z.nbits < 21 {
		z.fill()
	}
	avail := z.nbits
	var peek uint32
	if avail >= tableBits {
		peek = uint32(z.bits>>(avail-tableBits)) & (1<<tableBits - 1)
	} else {
		peek = uint32(z.bits<<(tableBits-avail)) & (1<<tableBits - 1)
	}
	e := g.fast[peek]
	if e&fastSlow == 0 {
		zn := uint(e>>16) & 0xFF
		if zn > avail {
			return 0, z.eofErr()
		}
		if e&fastBad != 0 {
			return 0, codec.ErrCorrupt
		}
		z.nbits -= zn
		return int(e & 0xFFFF), nil
	}
	// Exact reference procedure, bit by bit.
	zn := uint(g.minLen)
	for {
		if zn > avail {
			return 0, z.eofErr()
		}
		zvec := int32(uint32(z.bits>>(avail-zn)) & (1<<zn - 1))
		if zn > 20 {
			return 0, codec.ErrCorrupt
		}
		if zvec <= g.limit[zn] {
			idx := zvec - g.base[zn]
			if idx < 0 || int(idx) >= alphaSize {
				return 0, codec.ErrCorrupt
			}
			z.nbits -= zn
			return int(g.perm[idx]), nil
		}
		zn++
	}
}

// mtf decodes the block's symbols into tt and sets up the output state.
func (z *Reader) mtf(nSelectors, alphaSize, nInUse int, seqToUnseq *[256]byte, rnd bool, origPtr int) error {
	eob := nInUse + 1
	nblockMax := z.nblockMax
	tt := z.tt
	var unzftab [256]int32
	var mtfList [256]byte
	for i := range mtfList {
		mtfList[i] = byte(i)
	}
	groupNo := -1
	groupPos := 0
	var g *group
	next := func() (int, error) {
		if groupPos == 0 {
			groupNo++
			if groupNo >= nSelectors {
				return 0, codec.ErrCorrupt
			}
			groupPos = groupSize
			g = &z.groups[z.selectors[groupNo]]
		}
		groupPos--
		return z.sym(g, alphaSize)
	}
	nblock := 0
	s, err := next()
	if err != nil {
		return err
	}
	for s != eob {
		if s <= 1 {
			es := -1
			n := 1
			for {
				if n >= 2*1024*1024 {
					return codec.ErrCorrupt
				}
				es += (s + 1) * n
				n *= 2
				s, err = next()
				if err != nil {
					return err
				}
				if s > 1 {
					break
				}
			}
			es++
			uc := seqToUnseq[mtfList[0]]
			unzftab[uc] += int32(es)
			if es > nblockMax-nblock {
				return codec.ErrCorrupt
			}
			v := uint32(uc)
			for k := nblock; k < nblock+es; k++ {
				tt[k] = v
			}
			nblock += es
			continue
		}
		if nblock >= nblockMax {
			return codec.ErrCorrupt
		}
		nn := s - 1
		uc := mtfList[nn]
		copy(mtfList[1:nn+1], mtfList[:nn])
		mtfList[0] = uc
		b := seqToUnseq[uc]
		unzftab[b]++
		tt[nblock] = uint32(b)
		nblock++
		s, err = next()
		if err != nil {
			return err
		}
	}
	if origPtr < 0 || origPtr >= nblock {
		return codec.ErrCorrupt
	}
	for _, c := range unzftab {
		if c < 0 || int(c) > nblock {
			return codec.ErrCorrupt
		}
	}
	var cftab [257]int32
	for i := 1; i <= 256; i++ {
		cftab[i] = cftab[i-1] + unzftab[i-1]
		if cftab[i] < 0 || int(cftab[i]) > nblock || cftab[i-1] > cftab[i] {
			return codec.ErrCorrupt
		}
	}
	for i := range nblock {
		uc := tt[i] & 0xFF
		tt[cftab[uc]] |= uint32(i) << 8
		cftab[uc]++
	}
	z.nblock = nblock
	z.tPos = tt[origPtr] >> 8
	z.used = 0
	z.outLen = 0
	z.outCh = 0
	z.crc = 0xFFFFFFFF
	z.rand = rnd
	z.rNToGo, z.rTPos = 0, 0
	z.k0 = z.get()
	z.used++
	z.state = stOutput
	return nil
}

// get is BZ_GET_FAST followed, in randomised blocks, by BZ_RAND_UPD_MASK
// and the mask. The reference's tPos bound check cannot fail: tt holds a
// permutation of 0..nblock-1 in its high bits.
func (z *Reader) get() int {
	z.tPos = z.tt[z.tPos]
	c := int(z.tPos & 0xFF)
	z.tPos >>= 8
	if z.rand {
		if z.rNToGo == 0 {
			z.rNToGo = int(rNums[z.rTPos])
			z.rTPos++
			if z.rTPos == 512 {
				z.rTPos = 0
			}
		}
		z.rNToGo--
		if z.rNToGo == 1 {
			c ^= 1
		}
	}
	return c
}

// output runs the run-length decoder into p (unRLE_obuf_to_output_FAST).
// The walk may read past the block's end through the cyclic T vector, as
// the reference does; a block whose last run of four has no count byte
// writes the run bzip2 writes and is then corrupt input.
func (z *Reader) output(p []byte) int {
	n := 0
	end := z.nblock + 1
	done, bad := false, false
	for {
		if z.outLen > 0 {
			k := min(z.outLen, len(p)-n)
			c := z.outCh
			q := p[n : n+k]
			for i := range q {
				q[i] = c
			}
			n += k
			z.outLen -= k
			if z.outLen > 0 {
				break
			}
		}
		if z.used == end {
			done = true
			break
		}
		if z.used > end {
			bad = true
			break
		}
		z.outLen = 1
		z.outCh = byte(z.k0)
		k1 := z.get()
		z.used++
		if z.used == end {
			continue
		}
		if k1 != z.k0 {
			z.k0 = k1
			continue
		}
		z.outLen = 2
		k1 = z.get()
		z.used++
		if z.used == end {
			continue
		}
		if k1 != z.k0 {
			z.k0 = k1
			continue
		}
		z.outLen = 3
		k1 = z.get()
		z.used++
		if z.used == end {
			continue
		}
		if k1 != z.k0 {
			z.k0 = k1
			continue
		}
		k1 = z.get()
		z.used++
		z.outLen = k1 + 4
		z.k0 = z.get()
		z.used++
	}
	z.crc = crcUpdate(z.crc, p[:n])
	switch {
	case bad:
		z.err = codec.ErrCorrupt
	case done:
		blockCRC := ^z.crc
		if blockCRC != z.storedCRC {
			z.err = codec.ErrChecksum
			break
		}
		z.combined = (z.combined<<1 | z.combined>>31) ^ blockCRC
		z.state = stBlock
	}
	return n
}
