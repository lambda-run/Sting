package zstd

import (
	"encoding/binary"
	"math/bits"

	"github.com/lambda-run/Sting/codec"
)

// rbits reads a zstd backward bitstream (RFC 8878 section 4.1) the way the
// reference BIT_DStream does: c holds the 8 bytes in[p:p+8] (little
// endian), n counts the bits already consumed from the top of c. Reading
// past the start of the stream yields zero bits and pushes n above 64,
// which is how the FSE weight decoder detects the end of its input.
type rbits struct {
	in []byte
	p  int
	c  uint64
	n  uint
}

// init starts reading src from its end. An empty stream or a last byte
// without the end mark is corrupt.
func (b *rbits) init(src []byte) error {
	if len(src) == 0 {
		return codec.ErrCorrupt
	}
	last := src[len(src)-1]
	if last == 0 {
		return codec.ErrCorrupt
	}
	skip := uint(9 - bits.Len8(last))
	if len(src) >= 8 {
		b.in = src
		b.p = len(src) - 8
		b.c = binary.LittleEndian.Uint64(src[b.p:])
		b.n = skip
		return nil
	}
	// A short stream is loaded once into the low bytes of c; with p == 0
	// reload never reads in again.
	var pad [8]byte
	copy(pad[:], src)
	b.in = src
	b.p = 0
	b.c = binary.LittleEndian.Uint64(pad[:])
	b.n = skip + uint(8-len(src))*8
	return nil
}

// reload refills c; it reports whether more bits were consumed than the
// stream holds (BIT_DStream_overflow).
func (b *rbits) reload() bool {
	if b.n > 64 {
		return true
	}
	if b.p >= 8 {
		b.p -= int(b.n >> 3)
		b.n &= 7
		b.c = binary.LittleEndian.Uint64(b.in[b.p:])
		return false
	}
	if b.p == 0 {
		return false
	}
	nb := int(b.n >> 3)
	if nb > b.p {
		nb = b.p
	}
	b.p -= nb
	b.n -= uint(nb) * 8
	b.c = binary.LittleEndian.Uint64(b.in[b.p:])
	return false
}

// fillFast is reload's common case (p >= 8), small enough to inline.
func (b *rbits) fillFast() {
	b.p -= int(b.n >> 3)
	b.n &= 7
	b.c = binary.LittleEndian.Uint64(b.in[b.p:])
}

// get reads k bits (k may be 0). The shift counts are masked so they
// compile to plain shifts: once n reaches 64 the stream is exhausted and
// whatever is read then only feeds values that are discarded (the FSE
// weight decoder stops on overflow) or a stream that fails its exact end
// check, so those bits need not be zero.
func (b *rbits) get(k uint8) uint64 {
	v := (b.c << (b.n & 63)) >> 1 >> ((63 - uint(k)) & 63)
	b.n += uint(k)
	return v
}

// finished reports whether every bit of the stream was consumed exactly.
func (b *rbits) finished() bool {
	return b.p == 0 && b.n == 64
}
