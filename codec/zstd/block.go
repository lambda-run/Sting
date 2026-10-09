package zstd

import (
	"encoding/binary"

	"github.com/lambda-run/Sting/codec"
)

// literals decodes the Literals_Section (RFC 8878 3.1.1.3.1) of src with
// the reference ZSTD_decodeLiteralsBlock's acceptance rules. It returns the
// literals and the section size.
func (z *Reader) literals(src []byte) ([]byte, int, error) {
	if len(src) < 2 {
		return nil, 0, codec.ErrCorrupt
	}
	typ := src[0] & 3
	lhl := (src[0] >> 2) & 3
	switch typ {
	case 0, 1: // raw, RLE
		var lh, size int
		switch lhl {
		case 1:
			lh = 2
			size = int(binary.LittleEndian.Uint16(src) >> 4)
		case 3:
			lh = 3
			if len(src) < 3 {
				return nil, 0, codec.ErrCorrupt
			}
			size = int(uint32(src[0])|uint32(src[1])<<8|uint32(src[2])<<16) >> 4
		default:
			lh = 1
			size = int(src[0] >> 3)
		}
		if typ == 1 && len(src) < lh+1 {
			return nil, 0, codec.ErrCorrupt
		}
		if size > z.blockMax {
			return nil, 0, codec.ErrCorrupt
		}
		if typ == 0 {
			if lh+size > len(src) {
				return nil, 0, codec.ErrCorrupt
			}
			return src[lh : lh+size], lh + size, nil
		}
		lit := z.lit[:size]
		b := src[lh]
		for i := range lit {
			lit[i] = b
		}
		return lit, lh + 1, nil
	}
	// Compressed (2) or treeless (3).
	if typ == 3 && !z.hasHuff {
		return nil, 0, codec.ErrCorrupt
	}
	if len(src) < 5 {
		return nil, 0, codec.ErrCorrupt
	}
	lhc := binary.LittleEndian.Uint32(src)
	var lh, size, csize int
	single := false
	switch lhl {
	case 0, 1:
		single = lhl == 0
		lh = 3
		size = int(lhc>>4) & 0x3FF
		csize = int(lhc>>14) & 0x3FF
	case 2:
		lh = 4
		size = int(lhc>>4) & 0x3FFF
		csize = int(lhc >> 18)
	default:
		lh = 5
		size = int(lhc>>4) & 0x3FFFF
		csize = int(lhc>>22) + int(src[4])<<10
	}
	if size > z.blockMax {
		return nil, 0, codec.ErrCorrupt
	}
	if !single && size < 6 {
		return nil, 0, codec.ErrCorrupt
	}
	if lh+csize > len(src) {
		return nil, 0, codec.ErrCorrupt
	}
	data := src[lh : lh+csize]
	if typ == 2 {
		n, err := z.huff.read(data)
		if err != nil {
			return nil, 0, err
		}
		data = data[n:]
	}
	lit := z.lit[:size]
	var err error
	if single {
		err = z.huff.decode1(lit, data)
	} else {
		err = z.huff.decode4(lit, data)
	}
	if err != nil {
		return nil, 0, err
	}
	z.hasHuff = true
	return lit, lh + csize, nil
}

// seqTableFor reads one symbol compression mode's table description.
func (z *Reader) seqTableFor(kind int, mode byte, src []byte, own *seqTable, cur **seqTable) (int, error) {
	maxSym, maxLog := 35, uint8(9)
	predef := &predefLL
	switch kind {
	case kindOF:
		maxSym, maxLog, predef = 31, 8, &predefOF
	case kindML:
		maxSym, maxLog, predef = 52, 9, &predefML
	}
	switch mode {
	case 0:
		*cur = predef
		return 0, nil
	case 1:
		if len(src) == 0 || int(src[0]) > maxSym {
			return 0, codec.ErrCorrupt
		}
		own.rle(kind, src[0])
		*cur = own
		return 1, nil
	case 2:
		var norm [256]int16
		n, tableLog, nsym, err := readNCount(src, &norm, maxSym)
		if err != nil {
			return 0, err
		}
		if tableLog > maxLog {
			return 0, codec.ErrCorrupt
		}
		own.build(kind, norm[:nsym], tableLog)
		*cur = own
		return n, nil
	}
	if !z.hasSeq {
		return 0, codec.ErrCorrupt
	}
	return 0, nil
}

// block decodes one compressed block (RFC 8878 3.1.1.3) into
// z.hist[start:]; it returns the decoded size. Nothing is released by the
// caller unless the whole block decodes.
func (z *Reader) block(src []byte, start int) (int, error) {
	lits, n, err := z.literals(src)
	if err != nil {
		return 0, err
	}
	src = src[n:]
	if len(src) < 1 {
		return 0, codec.ErrCorrupt
	}
	nbSeq := int(src[0])
	p := 1
	if nbSeq > 0x7F {
		if nbSeq == 0xFF {
			if len(src) < 3 {
				return 0, codec.ErrCorrupt
			}
			nbSeq = int(binary.LittleEndian.Uint16(src[1:])) + 0x7F00
			p = 3
		} else {
			if len(src) < 2 {
				return 0, codec.ErrCorrupt
			}
			nbSeq = (nbSeq-0x80)<<8 + int(src[1])
			p = 2
		}
	}
	dst := z.hist[:cap(z.hist)]
	limit := start + z.blockMax
	if nbSeq == 0 {
		if p != len(src) {
			return 0, codec.ErrCorrupt
		}
		if len(lits) > z.blockMax {
			return 0, codec.ErrCorrupt
		}
		copy(dst[start:], lits)
		return len(lits), nil
	}
	if p >= len(src) {
		return 0, codec.ErrCorrupt
	}
	modes := src[p]
	p++
	if modes&3 != 0 {
		return 0, codec.ErrCorrupt
	}
	k, err := z.seqTableFor(kindLL, modes>>6, src[p:], &z.llTab, &z.llCur)
	if err != nil {
		return 0, err
	}
	p += k
	k, err = z.seqTableFor(kindOF, (modes>>4)&3, src[p:], &z.ofTab, &z.ofCur)
	if err != nil {
		return 0, err
	}
	p += k
	k, err = z.seqTableFor(kindML, (modes>>2)&3, src[p:], &z.mlTab, &z.mlCur)
	if err != nil {
		return 0, err
	}
	p += k
	z.hasSeq = true
	var br rbits
	err = br.init(src[p:])
	if err != nil {
		return 0, err
	}
	llT, ofT, mlT := &z.llCur.cells, &z.ofCur.cells, &z.mlCur.cells
	llS := br.get(z.llCur.tableLog)
	br.reload()
	ofS := br.get(z.ofCur.tableLog)
	br.reload()
	mlS := br.get(z.mlCur.tableLog)
	br.reload()
	r0, r1, r2 := z.reps[0], z.reps[1], z.reps[2]
	window := z.window
	op := start
	lp := 0
	for i := nbSeq; i > 0; i-- {
		if br.p >= 8 {
			br.fillFast()
		} else {
			br.reload()
		}
		llE := llT[llS&511]
		mlE := mlT[mlS&511]
		ofE := ofT[ofS&511]
		ofv := uint64(ofE.base) + br.get(ofE.addBits)
		if br.n > 32 {
			if br.p >= 8 {
				br.fillFast()
			} else {
				br.reload()
			}
		}
		ml := int(mlE.base) + int(br.get(mlE.addBits))
		ll := int(llE.base) + int(br.get(llE.addBits))
		var off uint64
		if ofv > 3 {
			off = ofv - 3
			r0, r1, r2 = off, r0, r1
		} else {
			idx := ofv - 1
			if ll == 0 {
				idx++
			}
			switch idx {
			case 0:
				off = r0
			case 1:
				off = r1
				r0, r1 = r1, r0
			case 2:
				off = r2
				r0, r1, r2 = r2, r0, r1
			default:
				off = r0 - 1
				r0, r1, r2 = off, r0, r1
			}
		}
		if i > 1 {
			if br.n > 38 {
				if br.p >= 8 {
					br.fillFast()
				} else {
					br.reload()
				}
			}
			llS = uint64(llE.next) + br.get(llE.nbBits)
			mlS = uint64(mlE.next) + br.get(mlE.nbBits)
			ofS = uint64(ofE.next) + br.get(ofE.nbBits)
		}
		// Execute the sequence.
		if ll > len(lits)-lp || ll+ml > limit-op {
			return 0, codec.ErrCorrupt
		}
		if ll <= 16 {
			// dst and lits both have slack past their limits.
			l := lits[lp : lp+16]
			d := dst[op : op+16]
			binary.LittleEndian.PutUint64(d, binary.LittleEndian.Uint64(l))
			binary.LittleEndian.PutUint64(d[8:], binary.LittleEndian.Uint64(l[8:]))
		} else {
			copy(dst[op:op+ll], lits[lp:lp+ll])
		}
		op += ll
		lp += ll
		if off == 0 || off > window || off > uint64(op) {
			return 0, codec.ErrCorrupt
		}
		s := op - int(off)
		switch {
		case off >= 16 && ml <= 32:
			// Two non-overlapping 16-byte chunks; the excess lands in
			// the slack and is overwritten by what follows.
			for k := 0; k < ml; k += 16 {
				a := dst[s+k : s+k+16]
				d := dst[op+k : op+k+16]
				binary.LittleEndian.PutUint64(d, binary.LittleEndian.Uint64(a))
				binary.LittleEndian.PutUint64(d[8:], binary.LittleEndian.Uint64(a[8:]))
			}
		case int(off) >= ml:
			copy(dst[op:op+ml], dst[s:s+ml])
		case off >= 8:
			for k := 0; k < ml; k += 8 {
				binary.LittleEndian.PutUint64(dst[op+k:], binary.LittleEndian.Uint64(dst[s+k:]))
			}
		default:
			end := op + ml
			for o := op; o < end; {
				o += copy(dst[o:end], dst[s:o])
			}
		}
		op += ml
	}
	if !br.finished() {
		return 0, codec.ErrCorrupt
	}
	z.reps = [3]uint64{r0, r1, r2}
	rest := lits[lp:]
	if len(rest) > limit-op {
		return 0, codec.ErrCorrupt
	}
	copy(dst[op:], rest)
	op += len(rest)
	return op - start, nil
}
