package zstd

import (
	"math/bits"

	"github.com/lambda-run/Sting/codec"
)

// fbits reads a little-endian forward bitstream; bits past the end of src
// read as zero, and the caller checks how far it went.
type fbits struct {
	src []byte
	pos uint // bit position
}

func (f *fbits) peek32() uint32 {
	i := int(f.pos >> 3)
	var v uint32
	for k := range 5 {
		if i+k < len(f.src) {
			v |= uint32(uint64(f.src[i+k]) << (8 * uint(k)) >> (f.pos & 7))
		}
	}
	return v
}

// readNCount decodes an FSE table description (RFC 8878 4.1.1) with the
// acceptance rules of the reference FSE_readNCount: accuracy log 5..15,
// counts must sum exactly, at most maxSym+1 symbols. It returns the bytes
// used, the accuracy log and the number of symbols described.
func readNCount(src []byte, norm *[256]int16, maxSym int) (int, uint8, int, error) {
	f := fbits{src: src}
	for i := range norm {
		norm[i] = 0
	}
	v := f.peek32()
	tableLog := int(v&15) + 5
	if tableLog > 15 {
		return 0, 0, 0, codec.ErrCorrupt
	}
	f.pos += 4
	remaining := (1 << tableLog) + 1
	threshold := 1 << tableLog
	nbBits := tableLog + 1
	charnum := 0
	maxSV1 := maxSym + 1
	previous0 := false
	for {
		if previous0 {
			for {
				r := f.peek32() & 3
				f.pos += 2
				if r == 3 {
					charnum += 3
					continue
				}
				charnum += int(r)
				break
			}
			if charnum >= maxSV1 {
				break
			}
		}
		v = f.peek32()
		max := (2*threshold - 1) - remaining
		var count int
		if int(v)&(threshold-1) < max {
			count = int(v) & (threshold - 1)
			f.pos += uint(nbBits - 1)
		} else {
			count = int(v) & (2*threshold - 1)
			if count >= threshold {
				count -= max
			}
			f.pos += uint(nbBits)
		}
		count--
		if count >= 0 {
			remaining -= count
		} else {
			remaining += count
		}
		norm[charnum] = int16(count)
		charnum++
		previous0 = count == 0
		if remaining < threshold {
			if remaining <= 1 {
				break
			}
			nbBits = bits.Len32(uint32(remaining))
			threshold = 1 << (nbBits - 1)
		}
		if charnum >= maxSV1 {
			break
		}
	}
	if remaining != 1 || charnum > maxSV1 {
		return 0, 0, 0, codec.ErrCorrupt
	}
	used := int((f.pos + 7) >> 3)
	if used > len(src) {
		return 0, 0, 0, codec.ErrCorrupt
	}
	return used, uint8(tableLog), charnum, nil
}

// fseSym is one decoding table cell: the symbol, the bits to read for the
// next state and the base of the next state.
type fseSym struct {
	sym    uint8
	nbBits uint8
	next   uint16
}

// buildFSE spreads the normalized counts over a table of 1<<tableLog cells
// (RFC 8878 4.1.1). The caller guarantees a valid distribution.
func buildFSE(dt []fseSym, norm []int16, tableLog uint8) {
	size := 1 << tableLog
	high := size - 1
	var next [256]uint16
	for s, c := range norm {
		if c == -1 {
			dt[high].sym = uint8(s)
			high--
			next[s] = 1
		} else {
			next[s] = uint16(c)
		}
	}
	mask := size - 1
	step := (size >> 1) + (size >> 3) + 3
	pos := 0
	for s, c := range norm {
		for range int(c) {
			dt[pos].sym = uint8(s)
			pos = (pos + step) & mask
			for pos > high {
				pos = (pos + step) & mask
			}
		}
	}
	for u := range size {
		s := dt[u].sym
		ns := next[s]
		next[s]++
		nb := tableLog - uint8(bits.Len16(ns)-1)
		dt[u].nbBits = nb
		dt[u].next = uint16((int(ns) << nb) - size)
	}
}

// seqSym is a sequence decoding table cell: FSE transition plus the
// symbol's value baseline and extra bits.
type seqSym struct {
	base    uint32
	addBits uint8
	nbBits  uint8
	next    uint16
}

type seqTable struct {
	cells    [512]seqSym
	tableLog uint8
}

var (
	llBase = [36]uint32{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
		16, 18, 20, 22, 24, 28, 32, 40, 48, 64, 0x80, 0x100, 0x200, 0x400, 0x800, 0x1000,
		0x2000, 0x4000, 0x8000, 0x10000}
	llBits = [36]uint8{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		1, 1, 1, 1, 2, 2, 3, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}
	mlBase = [53]uint32{3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18,
		19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34,
		35, 37, 39, 41, 43, 47, 51, 59, 67, 83, 99, 0x83, 0x103, 0x203, 0x403, 0x803,
		0x1003, 0x2003, 0x4003, 0x8003, 0x10003}
	mlBits = [53]uint8{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		1, 1, 1, 1, 2, 2, 3, 3, 4, 4, 5, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}
	llDefault = []int16{4, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1,
		2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 2, 1, 1, 1, 1, 1, -1, -1, -1, -1}
	mlDefault = []int16{1, 4, 3, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1,
		1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
		1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1, -1, -1}
	ofDefault = []int16{1, 1, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1,
		1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1}
)

// The three sequence symbol kinds.
const (
	kindLL = iota
	kindOF
	kindML
)

// symValue maps a sequence code to its baseline and extra bits. Offsets
// carry Offset_Value = (1 << code) + extra.
func symValue(kind int, s uint8) (uint32, uint8) {
	switch kind {
	case kindLL:
		return llBase[s], llBits[s]
	case kindML:
		return mlBase[s], mlBits[s]
	}
	return 1 << s, s
}

func (t *seqTable) build(kind int, norm []int16, tableLog uint8) {
	var dt [512]fseSym
	buildFSE(dt[:1<<tableLog], norm, tableLog)
	for i := range 1 << tableLog {
		b, a := symValue(kind, dt[i].sym)
		t.cells[i] = seqSym{base: b, addBits: a, nbBits: dt[i].nbBits, next: dt[i].next}
	}
	t.tableLog = tableLog
}

func (t *seqTable) rle(kind int, s uint8) {
	b, a := symValue(kind, s)
	t.cells[0] = seqSym{base: b, addBits: a}
	t.tableLog = 0
}

var predefLL, predefML, predefOF seqTable

func init() {
	predefLL.build(kindLL, llDefault, 6)
	predefML.build(kindML, mlDefault, 6)
	predefOF.build(kindOF, ofDefault, 5)
}
