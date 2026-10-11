package xz

import "encoding/binary"

// Filter ids defined by the xz file format (1.2.1).
const (
	idDelta    = 0x03
	idX86      = 0x04
	idPowerPC  = 0x05
	idIA64     = 0x06
	idARM      = 0x07
	idARMThumb = 0x08
	idSPARC    = 0x09
	idARM64    = 0x0A
	idRISCV    = 0x0B
	idLZMA2    = 0x21
)

// bcjAlign is each branch filter's start offset alignment (liblzma
// lzma_simple_coder_init); an unaligned start offset is corrupt input.
var bcjAlign = map[uint64]uint32{
	idX86: 1, idPowerPC: 4, idIA64: 16, idARM: 4, idARMThumb: 2,
	idSPARC: 4, idARM64: 4, idRISCV: 2,
}

// stage is one non-last filter of a block's chain, decoding in place.
//
// Release framing (shared with the C build): a stage keeps the bytes its
// filter function could not convert yet (u); new data is appended, the
// function runs over all of u and the converted prefix is passed on. At
// the end of the block the function runs once more over what is left and
// everything is passed on unconverted.
type stage struct {
	id  uint64
	pos uint32 // now_pos: start offset + bytes passed on so far
	u   []byte

	// x86 state
	prevMask uint32
	prevPos  uint32

	// Delta state
	dist uint8 // distance mod 256 (256 wraps to 0, as liblzma's & 0xFF)
	hist [256]byte
	hpos uint8
}

func newStage(id uint64, props []byte) *stage {
	s := &stage{id: id}
	switch id {
	case idDelta:
		s.dist = props[0] + 1
	default:
		if len(props) == 4 {
			s.pos = binary.LittleEndian.Uint32(props)
		}
		s.prevPos = ^uint32(4) // (uint32_t)(-5)
	}
	return s
}

// push filters data; the returned slice is valid until the next call.
func (s *stage) push(data []byte, final bool) []byte {
	if s.id == idDelta {
		s.delta(data)
		return data
	}
	if len(s.u) == 0 && !final {
		// Convert in place when nothing is held back.
		n := s.code(data)
		s.u = append(s.u, data[n:]...)
		return data[:n]
	}
	s.u = append(s.u, data...)
	n := s.code(s.u)
	if final {
		n = len(s.u)
	}
	out := s.u[:n]
	// The held-back tail moves to a fresh buffer so out stays valid.
	rest := append([]byte(nil), s.u[n:]...)
	s.u = rest
	return out
}

// code runs the branch filter over buf, returning how many bytes were
// converted, and advances the position.
func (s *stage) code(buf []byte) int {
	var n int
	switch s.id {
	case idX86:
		n = s.x86(buf)
	case idPowerPC:
		n = powerpc(s.pos, buf)
	case idIA64:
		n = ia64(s.pos, buf)
	case idARM:
		n = arm(s.pos, buf)
	case idARMThumb:
		n = armThumb(s.pos, buf)
	case idSPARC:
		n = sparc(s.pos, buf)
	case idARM64:
		n = arm64(s.pos, buf)
	case idRISCV:
		n = riscv(s.pos, buf)
	}
	s.pos += uint32(n)
	return n
}

func (s *stage) delta(buf []byte) {
	d := s.dist
	for i := range buf {
		b := buf[i] + s.hist[uint8(d+s.hpos)]
		buf[i] = b
		s.hist[s.hpos] = b
		s.hpos--
	}
}

// The branch converters below are liblzma 5.8.1 src/liblzma/simple/*.c
// decoders, line for line.

func test86(b byte) bool { return b == 0 || b == 0xFF }

func (s *stage) x86(buf []byte) int {
	maskToBit := [5]uint32{0, 1, 2, 2, 3}
	prevMask := s.prevMask
	prevPos := s.prevPos
	nowPos := s.pos
	if len(buf) < 5 {
		return 0
	}
	if nowPos-prevPos > 5 {
		prevPos = nowPos - 5
	}
	limit := len(buf) - 5
	i := 0
	for i <= limit {
		b := buf[i]
		if b != 0xE8 && b != 0xE9 {
			i++
			continue
		}
		offset := nowPos + uint32(i) - prevPos
		prevPos = nowPos + uint32(i)
		if offset > 5 {
			prevMask = 0
		} else {
			for range offset {
				prevMask &= 0x77
				prevMask <<= 1
			}
		}
		b = buf[i+4]
		if test86(b) && (prevMask>>1) <= 4 && (prevMask>>1) != 3 {
			src := uint32(b)<<24 | uint32(buf[i+3])<<16 | uint32(buf[i+2])<<8 | uint32(buf[i+1])
			var dest uint32
			for {
				dest = src - (nowPos + uint32(i) + 5)
				if prevMask == 0 {
					break
				}
				k := maskToBit[prevMask>>1]
				b = byte(dest >> (24 - k*8))
				if !test86(b) {
					break
				}
				src = dest ^ (1<<(32-k*8) - 1)
			}
			buf[i+4] = ^byte(((dest >> 24) & 1) - 1)
			buf[i+3] = byte(dest >> 16)
			buf[i+2] = byte(dest >> 8)
			buf[i+1] = byte(dest)
			i += 5
			prevMask = 0
		} else {
			i++
			prevMask |= 1
			if test86(b) {
				prevMask |= 0x10
			}
		}
	}
	s.prevMask = prevMask
	s.prevPos = prevPos
	return i
}

func powerpc(nowPos uint32, buf []byte) int {
	size := len(buf) &^ 3
	i := 0
	for ; i < size; i += 4 {
		if buf[i]>>2 == 0x12 && buf[i+3]&3 == 1 {
			src := (uint32(buf[i])&3)<<24 | uint32(buf[i+1])<<16 | uint32(buf[i+2])<<8 | uint32(buf[i+3])&^3
			dest := src - (nowPos + uint32(i))
			buf[i] = 0x48 | byte((dest>>24)&0x03)
			buf[i+1] = byte(dest >> 16)
			buf[i+2] = byte(dest >> 8)
			buf[i+3] &= 0x03
			buf[i+3] |= byte(dest)
		}
	}
	return i
}

func ia64(nowPos uint32, buf []byte) int {
	branchTable := [32]uint32{
		0, 0, 0, 0, 0, 0, 0, 0,
		0, 0, 0, 0, 0, 0, 0, 0,
		4, 4, 6, 6, 0, 0, 7, 7,
		4, 4, 0, 0, 4, 4, 0, 0,
	}
	size := len(buf) &^ 15
	i := 0
	for ; i < size; i += 16 {
		mask := branchTable[buf[i]&0x1F]
		bitPos := uint32(5)
		for slot := 0; slot < 3; slot, bitPos = slot+1, bitPos+41 {
			if (mask>>slot)&1 == 0 {
				continue
			}
			bytePos := int(bitPos >> 3)
			bitRes := bitPos & 7
			var instruction uint64
			for j := range 6 {
				instruction += uint64(buf[i+j+bytePos]) << (8 * j)
			}
			instNorm := instruction >> bitRes
			if (instNorm>>37)&0xF == 0x5 && (instNorm>>9)&0x7 == 0 {
				src := uint32((instNorm >> 13) & 0xFFFFF)
				src |= uint32((instNorm>>36)&1) << 20
				src <<= 4
				dest := src - (nowPos + uint32(i))
				dest >>= 4
				instNorm &^= uint64(0x8FFFFF) << 13
				instNorm |= uint64(dest&0xFFFFF) << 13
				instNorm |= uint64(dest&0x100000) << (36 - 20)
				instruction &= (1 << bitRes) - 1
				instruction |= instNorm << bitRes
				for j := range 6 {
					buf[i+j+bytePos] = byte(instruction >> (8 * j))
				}
			}
		}
	}
	return i
}

func arm(nowPos uint32, buf []byte) int {
	size := len(buf) &^ 3
	i := 0
	for ; i < size; i += 4 {
		if buf[i+3] == 0xEB {
			src := uint32(buf[i+2])<<16 | uint32(buf[i+1])<<8 | uint32(buf[i])
			src <<= 2
			dest := src - (nowPos + uint32(i) + 8)
			dest >>= 2
			buf[i+2] = byte(dest >> 16)
			buf[i+1] = byte(dest >> 8)
			buf[i] = byte(dest)
		}
	}
	return i
}

func armThumb(nowPos uint32, buf []byte) int {
	if len(buf) < 4 {
		return 0
	}
	size := len(buf) - 4
	i := 0
	for ; i <= size; i += 2 {
		if buf[i+1]&0xF8 == 0xF0 && buf[i+3]&0xF8 == 0xF8 {
			src := (uint32(buf[i+1])&7)<<19 | uint32(buf[i])<<11 | (uint32(buf[i+3])&7)<<8 | uint32(buf[i+2])
			src <<= 1
			dest := src - (nowPos + uint32(i) + 4)
			dest >>= 1
			buf[i+1] = 0xF0 | byte((dest>>19)&0x7)
			buf[i] = byte(dest >> 11)
			buf[i+3] = 0xF8 | byte((dest>>8)&0x7)
			buf[i+2] = byte(dest)
			i += 2
		}
	}
	return i
}

func sparc(nowPos uint32, buf []byte) int {
	size := len(buf) &^ 3
	i := 0
	for ; i < size; i += 4 {
		if (buf[i] == 0x40 && buf[i+1]&0xC0 == 0x00) || (buf[i] == 0x7F && buf[i+1]&0xC0 == 0xC0) {
			src := uint32(buf[i])<<24 | uint32(buf[i+1])<<16 | uint32(buf[i+2])<<8 | uint32(buf[i+3])
			src <<= 2
			dest := src - (nowPos + uint32(i))
			dest >>= 2
			dest = ((0-((dest>>22)&1))<<22)&0x3FFFFFFF | dest&0x3FFFFF | 0x40000000
			buf[i] = byte(dest >> 24)
			buf[i+1] = byte(dest >> 16)
			buf[i+2] = byte(dest >> 8)
			buf[i+3] = byte(dest)
		}
	}
	return i
}

func arm64(nowPos uint32, buf []byte) int {
	size := len(buf) &^ 3
	i := 0
	for ; i < size; i += 4 {
		pc := nowPos + uint32(i)
		instr := binary.LittleEndian.Uint32(buf[i:])
		if instr>>26 == 0x25 {
			src := instr
			instr = 0x94000000
			pc >>= 2
			pc = 0 - pc
			instr |= (src + pc) & 0x03FFFFFF
			binary.LittleEndian.PutUint32(buf[i:], instr)
		} else if instr&0x9F000000 == 0x90000000 {
			src := (instr>>29)&3 | (instr>>3)&0x001FFFFC
			if (src+0x00020000)&0x001C0000 != 0 {
				continue
			}
			instr &= 0x9000001F
			pc >>= 12
			pc = 0 - pc
			dest := src + pc
			instr |= (dest & 3) << 29
			instr |= (dest & 0x0003FFFC) << 3
			instr |= (0 - (dest & 0x00020000)) & 0x00E00000
			binary.LittleEndian.PutUint32(buf[i:], instr)
		}
	}
	return i
}

func riscv(nowPos uint32, buf []byte) int {
	if len(buf) < 8 {
		return 0
	}
	size := len(buf) - 8
	i := 0
	for ; i <= size; i += 2 {
		inst := uint32(buf[i])
		if inst == 0xEF {
			// JAL
			b1 := uint32(buf[i+1])
			if b1&0x0D != 0 {
				continue
			}
			b2 := uint32(buf[i+2])
			b3 := uint32(buf[i+3])
			pc := nowPos + uint32(i)
			addr := (b1&0xF0)<<13 | b2<<9 | b3<<1
			addr -= pc
			buf[i+1] = byte(b1&0x0F | (addr>>8)&0xF0)
			buf[i+2] = byte((addr>>16)&0x0F | (addr>>7)&0x10 | (addr<<4)&0xE0)
			buf[i+3] = byte((addr>>4)&0x7F | (addr>>13)&0x80)
			i += 4 - 2
		} else if inst&0x7F == 0x17 {
			// AUIPC
			var inst2 uint32
			inst |= uint32(buf[i+1]) << 8
			inst |= uint32(buf[i+2]) << 16
			inst |= uint32(buf[i+3]) << 24
			if inst&0xE80 != 0 {
				// AUIPC's rd doesn't equal x0 or x2.
				inst2 = binary.LittleEndian.Uint32(buf[i+4:])
				if ((inst<<8)^(inst2-3))&0xF8003 != 0 {
					i += 6 - 2
					continue
				}
				addr := inst & 0xFFFFF000
				addr += inst2 >> 20
				inst = 0x17 | 2<<7 | inst2<<12
				inst2 = addr
			} else {
				// AUIPC's rd equals x0 or x2.
				inst2Rs1 := inst >> 27
				if (inst-0x3117)<<18 >= inst2Rs1&0x1D {
					i += 4 - 2
					continue
				}
				addr := binary.BigEndian.Uint32(buf[i+4:])
				addr -= nowPos + uint32(i)
				inst2 = inst>>12 | addr<<20
				inst = 0x17 | inst2Rs1<<7 | (addr+0x800)&0xFFFFF000
			}
			binary.LittleEndian.PutUint32(buf[i:], inst)
			binary.LittleEndian.PutUint32(buf[i+4:], inst2)
			i += 8 - 2
		}
	}
	return i
}
