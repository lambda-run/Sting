// Package storepath holds the leaf parts of Sting's Nix source that the
// configuration needs too (spec/env.md section 4.1): nix32, store path
// base names and `nix:` world entries. It imports only the standard
// library.
package storepath

import "errors"

// nix32Alphabet is Nix's base-32 alphabet (NX/src/libutil/base-nix-32.cc):
// the digits and lowercase letters without e, o, u and t.
const nix32Alphabet = "0123456789abcdfghijklmnpqrsvwxyz"

// nix32Digit maps a byte to its digit value, 0xff for bytes outside the
// alphabet.
var nix32Digit = func() (m [256]byte) {
	for i := range m {
		m[i] = 0xff
	}
	for i := range len(nix32Alphabet) {
		m[nix32Alphabet[i]] = byte(i)
	}
	return m
}()

// The decoding errors of section 4.1.
var (
	ErrNix32Length    = errors.New("invalid length")
	ErrNix32Character = errors.New("invalid character")
	ErrNix32Carry     = errors.New("non-zero carry")
)

// Nix32Len is the length of the nix32 text of n bytes: ⌈8n/5⌉.
func Nix32Len(n int) int { return (8*n + 4) / 5 }

// EncodeNix32 renders b in Nix's base-32: character k (0-based from the
// left) holds the 5 bits starting at bit 5(len−1−k) of the little-endian
// bit string of b.
func EncodeNix32(b []byte) string {
	n := Nix32Len(len(b))
	out := make([]byte, n)
	for k := range n {
		bit := 5 * (n - 1 - k)
		i, j := bit/8, uint(bit%8)
		c := b[i] >> j
		if i+1 < len(b) {
			c |= b[i+1] << (8 - j)
		}
		out[k] = nix32Alphabet[c&31]
	}
	return string(out)
}

// DecodeNix32 parses nix32 text. A length L that no byte count encodes to
// (⌈8⌊5L/8⌋/5⌉ ≠ L) is ErrNix32Length, a byte outside the alphabet
// ErrNix32Character, and set bits beyond the last byte ErrNix32Carry.
func DecodeNix32(s string) ([]byte, error) {
	n := 5 * len(s) / 8
	if Nix32Len(n) != len(s) {
		return nil, ErrNix32Length
	}
	out := make([]byte, n)
	for k := range len(s) {
		d := nix32Digit[s[len(s)-1-k]]
		if d == 0xff {
			return nil, ErrNix32Character
		}
		bit := 5 * k
		i, j := bit/8, uint(bit%8)
		if i >= n {
			if d != 0 {
				return nil, ErrNix32Carry
			}
			continue
		}
		out[i] |= d << j
		hi := d >> (8 - j)
		if hi != 0 {
			if i+1 >= n {
				return nil, ErrNix32Carry
			}
			out[i+1] |= hi
		}
	}
	return out, nil
}
