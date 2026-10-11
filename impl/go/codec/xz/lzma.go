package xz

import "github.com/lambda-run/Sting/codec"

// LZMA as used inside LZMA2 (no end-of-payload marker, sizes known per
// chunk), with liblzma 5.8.1's acceptance rules:
//   - the first byte of each chunk's range coder data must be 0x00;
//   - a match distance must be below the bytes decoded since the last
//     dictionary reset (at most the dictionary size); a repeated match
//     needs a non-empty dictionary;
//   - the end-of-payload marker is corrupt input in LZMA2;
//   - a chunk ends at a symbol boundary exactly at its uncompressed size
//     (a match running past it is corrupt), after which the range coder is
//     normalised once and its code must be 0, and its compressed bytes
//     must have been consumed exactly (reading past them is corrupt).

type prob = uint16

const (
	probInit     = 1024
	numStates    = 12
	posStatesMax = 16
	chunkPad     = 128 // zero bytes after a chunk's data; reads past the data are detected
)

type lenDec struct {
	choice  prob
	choice2 prob
	low     [posStatesMax][8]prob
	mid     [posStatesMax][8]prob
	high    [256]prob
}

type lzmaState struct {
	lc, lp, pb uint
	state      uint32
	rep        [4]uint32

	isMatch    [numStates * posStatesMax]prob
	isRep      [numStates]prob
	isRepG0    [numStates]prob
	isRepG1    [numStates]prob
	isRepG2    [numStates]prob
	isRep0Long [numStates * posStatesMax]prob
	posSlot    [4][64]prob
	posSpecial [115]prob // index 0 unused: reverse() starts at index 1
	align      [16]prob
	matchLen   lenDec
	repLen     lenDec
	literal    [0x300 << 4]prob
}

// reset is a state reset: probabilities, state and repeated distances.
func (s *lzmaState) reset() {
	s.state = 0
	s.rep = [4]uint32{}
	fill := func(p []prob) {
		for i := range p {
			p[i] = probInit
		}
	}
	fill(s.isMatch[:])
	fill(s.isRep[:])
	fill(s.isRepG0[:])
	fill(s.isRepG1[:])
	fill(s.isRepG2[:])
	fill(s.isRep0Long[:])
	for i := range s.posSlot {
		fill(s.posSlot[i][:])
	}
	fill(s.posSpecial[:])
	fill(s.align[:])
	for _, l := range []*lenDec{&s.matchLen, &s.repLen} {
		l.choice, l.choice2 = probInit, probInit
		for i := range l.low {
			fill(l.low[i][:])
			fill(l.mid[i][:])
		}
		fill(l.high[:])
	}
	fill(s.literal[:0x300<<(s.lc+s.lp)])
}

// window is the dictionary: a ring of size dict + one whole chunk, so a
// chunk's output stays intact until it is released. The buffer grows up
// to that size as data arrives (it cannot wrap before), so small inputs
// with large dictionaries stay small.
type window struct {
	buf   []byte
	size  int    // ring size
	pos   int    // next write index
	full  uint32 // bytes since the last dictionary reset, at most dict
	dict  uint32
	total uint64 // bytes since the last dictionary reset (position bits)
}

const maxChunk = 1 << 21

func (w *window) init(dict uint32) {
	w.size = int(dict) + maxChunk
	w.buf = w.buf[:0]
	w.dict = dict
	w.pos = 0
	w.full = 0
	w.total = 0
}

// ensure makes room for n more bytes at pos.
func (w *window) ensure(n int) {
	if len(w.buf) == w.size || w.pos+n <= len(w.buf) {
		return
	}
	l := min(w.size, max(2*len(w.buf), w.pos+n, 1<<16))
	if cap(w.buf) >= l {
		w.buf = w.buf[:l]
		return
	}
	nb := make([]byte, l)
	copy(nb, w.buf[:w.pos])
	w.buf = nb
}

func (w *window) reset() {
	w.full = 0
	w.total = 0
}

// written records n bytes appended at the old position.
func (w *window) written(n int) {
	w.total += uint64(n)
	if uint64(w.full)+uint64(n) >= uint64(w.dict) {
		w.full = w.dict
	} else {
		w.full += uint32(n)
	}
}

// span returns the (at most two) pieces of the ring holding the n bytes
// that end at the write position.
func (w *window) span(n int) ([]byte, []byte) {
	start := w.pos - n
	if start >= 0 {
		return w.buf[start:w.pos], nil
	}
	return w.buf[len(w.buf)+start:], w.buf[:w.pos]
}

// copyIn appends uncompressed chunk data.
func (w *window) copyIn(data []byte) {
	for len(data) > 0 {
		k := copy(w.buf[w.pos:], data)
		data = data[k:]
		w.pos += k
		if w.pos == w.size {
			w.pos = 0
		}
	}
}

// rc is the range decoder state. It is passed and returned by value so
// that, once the small methods are inlined into chunk, it lives in
// registers.
type rc struct {
	rng  uint32
	code uint32
	ip   int
}

// norm reads the next byte when the range is too small. The coder
// normalises before each bit, as liblzma does; chunk normalises once more
// at the end.
func (r rc) norm(in []byte) rc {
	if r.rng < 1<<24 {
		r.rng <<= 8
		r.code = r.code<<8 | uint32(in[r.ip])
		r.ip++
	}
	return r
}

func (r rc) bit(in []byte, p *prob) (rc, uint32) {
	if r.rng < 1<<24 {
		r.rng <<= 8
		r.code = r.code<<8 | uint32(in[r.ip])
		r.ip++
	}
	bound := (r.rng >> 11) * uint32(*p)
	if r.code < bound {
		r.rng = bound
		*p += (2048 - *p) >> 5
		return r, 0
	}
	r.rng -= bound
	r.code -= bound
	*p -= *p >> 5
	return r, 1
}

func (r rc) tree(in []byte, p []prob, bits uint) (rc, uint32) {
	m := uint32(1)
	var b uint32
	for range bits {
		r, b = r.bit(in, &p[m])
		m = m<<1 | b
	}
	return r, m - 1<<bits
}

func (r rc) reverse(in []byte, p []prob, bits uint) (rc, uint32) {
	m := uint32(1)
	var v, b uint32
	for i := range bits {
		r, b = r.bit(in, &p[m])
		m = m<<1 | b
		v |= b << i
	}
	return r, v
}

func (r rc) direct(in []byte, bits uint) (rc, uint32) {
	var v uint32
	for range bits {
		r = r.norm(in)
		r.rng >>= 1
		r.code -= r.rng
		t := 0 - (r.code >> 31)
		r.code += r.rng & t
		v = v<<1 + (t + 1)
	}
	return r, v
}

func (l *lenDec) decode(r rc, in []byte, posState uint32) (rc, uint32) {
	var b, v uint32
	r, b = r.bit(in, &l.choice)
	if b == 0 {
		return r.tree(in, l.low[posState][:], 3)
	}
	r, b = r.bit(in, &l.choice2)
	if b == 0 {
		r, v = r.tree(in, l.mid[posState][:], 3)
		return r, 8 + v
	}
	r, v = r.tree(in, l.high[:], 8)
	return r, 16 + v
}

// literal decodes one literal with its own small register set (inlined
// into chunk it would spill). match is the byte at rep0 | 0x100 after a
// match (state >= 7), else 0.
func literal(r rc, in []byte, probs *[0x300]prob, match uint32) (rc, uint32) {
	rng, code, ip := r.rng, r.code, r.ip
	sym := uint32(1)
	if match != 0 {
		for sym < 0x100 {
			mb := (match >> 7) & 1
			match <<= 1
			if rng < 1<<24 {
				rng <<= 8
				code = code<<8 | uint32(in[ip])
				ip++
			}
			p := &probs[0x100+mb<<8+sym]
			bound := (rng >> 11) * uint32(*p)
			var b uint32
			if code < bound {
				rng = bound
				*p += (2048 - *p) >> 5
			} else {
				rng -= bound
				code -= bound
				*p -= *p >> 5
				b = 1
			}
			sym = sym<<1 | b
			if mb != b {
				break
			}
		}
	}
	lit := (*[0x100]prob)(probs[:0x100])
	for sym < 0x100 {
		if rng < 1<<24 {
			rng <<= 8
			code = code<<8 | uint32(in[ip])
			ip++
		}
		p := &lit[sym&0xFF]
		bound := (rng >> 11) * uint32(*p)
		if code < bound {
			rng = bound
			*p += (2048 - *p) >> 5
			sym <<= 1
		} else {
			rng -= bound
			code -= bound
			*p -= *p >> 5
			sym = sym<<1 | 1
		}
	}
	return rc{rng, code, ip}, sym
}

// chunk decodes one LZMA chunk: in holds exactly its compressed bytes
// followed by chunkPad zero bytes; usize bytes are appended to w.
func (s *lzmaState) chunk(w *window, in []byte, csize, usize int) error {
	if in[0] != 0 {
		return codec.ErrCorrupt
	}
	r := rc{rng: 0xFFFFFFFF, ip: 5}
	r.code = uint32(in[1])<<24 | uint32(in[2])<<16 | uint32(in[3])<<8 | uint32(in[4])
	buf := w.buf
	size := w.size
	pos := w.pos
	full := w.full
	dict := w.dict
	total := w.total
	pbMask := uint32(1)<<s.pb - 1
	lpMask := uint32(1)<<s.lp - 1
	lc := s.lc
	state := s.state
	rep0, rep1, rep2, rep3 := s.rep[0], s.rep[1], s.rep[2], s.rep[3]
	left := usize
	var err error
	var b uint32
	for left > 0 {
		if r.ip > csize {
			err = codec.ErrCorrupt
			break
		}
		posState := uint32(total) & pbMask
		r, b = r.bit(in, &s.isMatch[state<<4|posState])
		if b == 0 {
			// Literal.
			var prev uint32
			if full > 0 {
				p := pos - 1
				if p < 0 {
					p = size - 1
				}
				prev = uint32(buf[p])
			}
			base := 0x300 * ((uint32(total)&lpMask)<<lc + prev>>(8-lc))
			probs := (*[0x300]prob)(s.literal[base : base+0x300])
			var match uint32
			if state >= 7 {
				p := pos - int(rep0) - 1
				if p < 0 {
					p += size
				}
				match = uint32(buf[p]) | 0x100
			}
			var sym uint32
			r, sym = literal(r, in, probs, match)
			buf[pos] = byte(sym)
			pos++
			if pos == size {
				pos = 0
			}
			left--
			total++
			if full < dict {
				full++
			}
			switch {
			case state < 4:
				state = 0
			case state < 10:
				state -= 3
			default:
				state -= 6
			}
			continue
		}
		var n uint32
		r, b = r.bit(in, &s.isRep[state])
		if b == 0 {
			// Match.
			r, n = s.matchLen.decode(r, in, posState)
			var slot, v uint32
			r, slot = r.tree(in, s.posSlot[min(n, 3)][:], 6)
			dist := slot
			if slot >= 4 {
				nd := uint(slot>>1) - 1
				dist = (2 | slot&1) << nd
				if slot < 14 {
					r, v = r.reverse(in, s.posSpecial[dist-slot:], nd)
					dist += v
				} else {
					r, v = r.direct(in, nd-4)
					dist += v << 4
					r, v = r.reverse(in, s.align[:], 4)
					dist += v
				}
			}
			if dist == 0xFFFFFFFF {
				// End-of-payload marker: not allowed in LZMA2.
				err = codec.ErrCorrupt
				break
			}
			rep3, rep2, rep1, rep0 = rep2, rep1, rep0, dist
			if state < 7 {
				state = 7
			} else {
				state = 10
			}
			if rep0 >= full {
				err = codec.ErrCorrupt
				break
			}
		} else {
			if full == 0 {
				err = codec.ErrCorrupt
				break
			}
			r, b = r.bit(in, &s.isRepG0[state])
			if b == 0 {
				r, b = r.bit(in, &s.isRep0Long[state<<4|posState])
				if b == 0 {
					// Short rep: one byte at rep0.
					if state < 7 {
						state = 9
					} else {
						state = 11
					}
					p := pos - int(rep0) - 1
					if p < 0 {
						p += size
					}
					buf[pos] = buf[p]
					pos++
					if pos == size {
						pos = 0
					}
					left--
					total++
					if full < dict {
						full++
					}
					continue
				}
			} else {
				var d uint32
				r, b = r.bit(in, &s.isRepG1[state])
				if b == 0 {
					d = rep1
				} else {
					r, b = r.bit(in, &s.isRepG2[state])
					if b == 0 {
						d = rep2
					} else {
						d = rep3
						rep3 = rep2
					}
					rep2 = rep1
				}
				rep1 = rep0
				rep0 = d
			}
			r, n = s.repLen.decode(r, in, posState)
			if state < 7 {
				state = 8
			} else {
				state = 11
			}
		}
		length := int(n) + 2
		if length > left {
			err = codec.ErrCorrupt
			break
		}
		src := pos - int(rep0) - 1
		if src < 0 {
			src += size
		}
		if src+length <= size && pos+length <= size && (src+length <= pos || pos+length <= src) {
			copy(buf[pos:pos+length], buf[src:src+length])
			pos += length
			if pos == size {
				pos = 0
			}
		} else if src < pos && pos+length <= size {
			d := buf[pos : pos+length]
			sb := buf[src : src+length]
			for k := range d {
				d[k] = sb[k]
			}
			pos += length
			if pos == size {
				pos = 0
			}
		} else {
			for range length {
				buf[pos] = buf[src]
				pos++
				if pos == size {
					pos = 0
				}
				src++
				if src == size {
					src = 0
				}
			}
		}
		left -= length
		total += uint64(length)
		if uint64(full)+uint64(length) >= uint64(dict) {
			full = dict
		} else {
			full += uint32(length)
		}
	}
	if err == nil {
		// Normalise once more; the coder must be at its end exactly.
		r = r.norm(in)
		if r.code != 0 || r.ip != csize {
			err = codec.ErrCorrupt
		}
	}
	if err != nil {
		return err
	}
	s.state = state
	s.rep = [4]uint32{rep0, rep1, rep2, rep3}
	w.pos = pos
	w.full = full
	w.total = total
	return nil
}
