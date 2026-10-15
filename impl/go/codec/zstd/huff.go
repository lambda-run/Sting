package zstd

import (
	"encoding/binary"
	"math/bits"

	"github.com/lambda-run/Sting/codec"
)

// huffMaxLog is the reference decoder's HUF_TABLELOG_MAX: weights and
// table logs up to 12 are accepted, as libzstd does.
const huffMaxLog = 12

// huffTable is a single-symbol Huffman decoding table: entry = symbol |
// code length << 8, indexed by the next log bits of the stream.
type huffTable struct {
	dt  [1 << huffMaxLog]uint16
	log uint8
}

// read parses a Huffman tree description (RFC 8878 4.2.1) and builds the
// table, with the acceptance rules of the reference HUF_readStats. It
// returns the number of bytes used.
func (h *huffTable) read(src []byte) (int, error) {
	if len(src) == 0 {
		return 0, codec.ErrCorrupt
	}
	var w [256]uint8
	hb := int(src[0])
	var oSize, iSize int
	if hb >= 128 {
		oSize = hb - 127
		iSize = (oSize + 1) / 2
		if iSize+1 > len(src) {
			return 0, codec.ErrCorrupt
		}
		for n := 0; n < oSize; n += 2 {
			b := src[1+n/2]
			w[n] = b >> 4
			w[n+1] = b & 15
		}
	} else {
		iSize = hb
		if iSize+1 > len(src) {
			return 0, codec.ErrCorrupt
		}
		var err error
		oSize, err = fseWeights(src[1:1+iSize], &w)
		if err != nil {
			return 0, err
		}
	}
	var rank [huffMaxLog + 1]uint32
	total := uint32(0)
	for _, x := range w[:oSize] {
		if x > huffMaxLog {
			return 0, codec.ErrCorrupt
		}
		rank[x]++
		total += (1 << x) >> 1
	}
	if total == 0 {
		return 0, codec.ErrCorrupt
	}
	tableLog := bits.Len32(total)
	if tableLog > huffMaxLog {
		return 0, codec.ErrCorrupt
	}
	rest := (uint32(1) << tableLog) - total
	if rest&(rest-1) != 0 {
		return 0, codec.ErrCorrupt
	}
	last := uint8(bits.Len32(rest))
	w[oSize] = last
	rank[last]++
	if rank[1] < 2 || rank[1]&1 != 0 {
		return 0, codec.ErrCorrupt
	}
	var start [huffMaxLog + 2]int
	for x := 1; x <= tableLog; x++ {
		start[x+1] = start[x] + int(rank[x])<<(x-1)
	}
	for s, x := range w[:oSize+1] {
		if x == 0 {
			continue
		}
		e := uint16(s) | uint16(tableLog+1-int(x))<<8
		n := 1 << (x - 1)
		p := start[x]
		for i := p; i < p+n; i++ {
			h.dt[i] = e
		}
		start[x] = p + n
	}
	h.log = uint8(tableLog)
	return iSize + 1, nil
}

// fseWeights decodes FSE-compressed Huffman weights exactly as the
// reference FSE_decompress_wksp: two interleaved states, at most 255
// weights, the end found by bitstream overflow.
func fseWeights(src []byte, w *[256]uint8) (int, error) {
	var norm [256]int16
	used, tableLog, nsym, err := readNCount(src, &norm, 255)
	if err != nil {
		return 0, err
	}
	if tableLog > 6 {
		return 0, codec.ErrCorrupt
	}
	var dt [64]fseSym
	buildFSE(dt[:1<<tableLog], norm[:nsym], tableLog)
	var br rbits
	err = br.init(src[used:])
	if err != nil {
		return 0, err
	}
	s1 := br.get(tableLog)
	br.reload()
	s2 := br.get(tableLog)
	if br.reload() {
		return 0, codec.ErrCorrupt
	}
	n := 0
	for {
		if n > 253 {
			return 0, codec.ErrCorrupt
		}
		e := dt[s1&63]
		w[n] = e.sym
		n++
		s1 = uint64(e.next) + br.get(e.nbBits)
		if br.reload() {
			w[n] = dt[s2&63].sym
			n++
			break
		}
		if n > 253 {
			return 0, codec.ErrCorrupt
		}
		e = dt[s2&63]
		w[n] = e.sym
		n++
		s2 = uint64(e.next) + br.get(e.nbBits)
		if br.reload() {
			w[n] = dt[s1&63].sym
			n++
			break
		}
	}
	return n, nil
}

// decode1 decodes len(dst) literals from one stream, which must be
// consumed exactly.
func (h *huffTable) decode1(dst, src []byte) error {
	var br rbits
	err := br.init(src)
	if err != nil {
		return err
	}
	h.stream(&br, dst)
	if !br.finished() {
		return codec.ErrCorrupt
	}
	return nil
}

// stream decodes len(dst) symbols from br.
func (h *huffTable) stream(br *rbits, dst []byte) {
	shift := (64 - uint(h.log)) & 63
	dt := &h.dt
	i := 0
	for br.p >= 8 && len(dst)-i >= 4 {
		br.p -= int(br.n >> 3)
		n := br.n & 7
		c := binary.LittleEndian.Uint64(br.in[br.p:])
		d := dst[i : i+4 : i+4]
		e := dt[(c<<(n&63))>>shift&4095]
		d[0] = byte(e)
		n += uint(e >> 8)
		e = dt[(c<<(n&63))>>shift&4095]
		d[1] = byte(e)
		n += uint(e >> 8)
		e = dt[(c<<(n&63))>>shift&4095]
		d[2] = byte(e)
		n += uint(e >> 8)
		e = dt[(c<<(n&63))>>shift&4095]
		d[3] = byte(e)
		n += uint(e >> 8)
		br.c, br.n = c, n
		i += 4
	}
	for ; i < len(dst); i++ {
		br.reload()
		e := dt[(br.c<<(br.n&63))>>shift&4095]
		dst[i] = byte(e)
		br.n += uint(e >> 8)
	}
}

// decode4 decodes len(dst) literals from four streams behind a 6-byte jump
// table; each stream must be consumed exactly.
func (h *huffTable) decode4(dst, src []byte) error {
	if len(src) < 10 {
		return codec.ErrCorrupt
	}
	l1 := int(binary.LittleEndian.Uint16(src[0:]))
	l2 := int(binary.LittleEndian.Uint16(src[2:]))
	l3 := int(binary.LittleEndian.Uint16(src[4:]))
	if 6+l1+l2+l3 > len(src) {
		return codec.ErrCorrupt
	}
	seg := (len(dst) + 3) / 4
	if 3*seg > len(dst) {
		return codec.ErrCorrupt
	}
	s := src[6:]
	var b1, b2, b3, b4 rbits
	err := b1.init(s[:l1])
	if err != nil {
		return err
	}
	err = b2.init(s[l1 : l1+l2])
	if err != nil {
		return err
	}
	err = b3.init(s[l1+l2 : l1+l2+l3])
	if err != nil {
		return err
	}
	err = b4.init(s[l1+l2+l3:])
	if err != nil {
		return err
	}
	d1 := dst[:seg]
	d2 := dst[seg : 2*seg]
	d3 := dst[2*seg : 3*seg]
	d4 := dst[3*seg:]
	shift := (64 - uint(h.log)) & 63
	dt := &h.dt
	i := 0
	// All four streams in lockstep while each can take a full reload and
	// has four symbols left (the fourth segment is the shortest).
	for b1.p >= 8 && b2.p >= 8 && b3.p >= 8 && b4.p >= 8 && len(d4)-i >= 4 {
		b1.p -= int(b1.n >> 3)
		b2.p -= int(b2.n >> 3)
		b3.p -= int(b3.n >> 3)
		b4.p -= int(b4.n >> 3)
		n1, n2, n3, n4 := b1.n&7, b2.n&7, b3.n&7, b4.n&7
		c1 := binary.LittleEndian.Uint64(b1.in[b1.p:])
		c2 := binary.LittleEndian.Uint64(b2.in[b2.p:])
		c3 := binary.LittleEndian.Uint64(b3.in[b3.p:])
		c4 := binary.LittleEndian.Uint64(b4.in[b4.p:])
		o1 := d1[i : i+4 : i+4]
		o2 := d2[i : i+4 : i+4]
		o3 := d3[i : i+4 : i+4]
		o4 := d4[i : i+4 : i+4]
		for k := range 4 {
			e1 := dt[(c1<<(n1&63))>>shift&4095]
			e2 := dt[(c2<<(n2&63))>>shift&4095]
			e3 := dt[(c3<<(n3&63))>>shift&4095]
			e4 := dt[(c4<<(n4&63))>>shift&4095]
			o1[k] = byte(e1)
			o2[k] = byte(e2)
			o3[k] = byte(e3)
			o4[k] = byte(e4)
			n1 += uint(e1 >> 8)
			n2 += uint(e2 >> 8)
			n3 += uint(e3 >> 8)
			n4 += uint(e4 >> 8)
		}
		b1.c, b1.n = c1, n1
		b2.c, b2.n = c2, n2
		b3.c, b3.n = c3, n3
		b4.c, b4.n = c4, n4
		i += 4
	}
	h.stream(&b1, d1[i:])
	h.stream(&b2, d2[i:])
	h.stream(&b3, d3[i:])
	h.stream(&b4, d4[i:])
	if !b1.finished() || !b2.finished() || !b3.finished() || !b4.finished() {
		return codec.ErrCorrupt
	}
	return nil
}
