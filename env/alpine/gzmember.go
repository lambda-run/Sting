package alpine

import (
	"compress/flate"
	"encoding/binary"
	"errors"
	"hash"
	"hash/crc32"
	"io"

	"github.com/lambda-run/Sting/codec"
)

// members reads a stream of gzip members one at a time and feeds the
// compressed bytes of each member (header to trailer) into a hash chosen
// per member, which is how apk computes identities and datahashes
// (spec/env.md sections 3.2, 3.3). DEFLATE is decoded by compress/flate
// over this reader's ReadByte, so no compressed byte past a member's
// trailer is consumed; the framing follows codec.GzipReader exactly, so
// errors carry the decoder contract's messages.
type members struct {
	src     io.Reader
	buf     []byte
	r, w    int   // unread bytes are buf[r:w]
	hashed  int   // buf[hashed:r] is consumed but not yet written to h
	srcErr  error // the error that ended src
	h       hash.Hash
	fr      io.ReadCloser
	crc     uint32
	size    uint32
	count   int  // members started
	inBody  bool // inside a member's DEFLATE data
	err     error
	scratch [10]byte
}

func newMembers(r io.Reader) *members {
	return &members{src: r, buf: make([]byte, 64<<10)}
}

// flush writes the consumed, unhashed bytes to the member's hash.
func (m *members) flush() {
	if m.h != nil && m.r > m.hashed {
		m.h.Write(m.buf[m.hashed:m.r])
	}
	m.hashed = m.r
}

// fill refills an exhausted buffer from src.
func (m *members) fill() error {
	m.flush()
	if m.srcErr != nil {
		return m.srcErr
	}
	for {
		n, err := m.src.Read(m.buf)
		m.r, m.w, m.hashed = 0, n, 0
		if err != nil {
			m.srcErr = err
		}
		if n > 0 {
			return nil
		}
		if err != nil {
			return err
		}
	}
}

// rawSrc is the compressed byte stream; flate reads it through ReadByte
// (it is a flate.Reader), so it never reads ahead of the DEFLATE data.
type rawSrc members

// ReadByte returns the next compressed byte.
func (s *rawSrc) ReadByte() (byte, error) {
	if s.r == s.w {
		err := (*members)(s).fill()
		if err != nil {
			return 0, err
		}
	}
	b := s.buf[s.r]
	s.r++
	return b, nil
}

// Read reads compressed bytes.
func (s *rawSrc) Read(p []byte) (int, error) {
	if s.r == s.w {
		err := (*members)(s).fill()
		if err != nil {
			return 0, err
		}
	}
	n := copy(p, s.buf[s.r:s.w])
	s.r += n
	return n, nil
}

// ReadByte reads one compressed byte (header parsing).
func (m *members) ReadByte() (byte, error) { return (*rawSrc)(m).ReadByte() }

func (m *members) full(buf []byte) error {
	return codec.ReadFull((*rawSrc)(m), buf)
}

// next starts the next member, whose compressed bytes go to h (nil: not
// hashed). It returns false at the clean end of the input (after at least
// one member).
func (m *members) next(h hash.Hash) (bool, error) {
	if m.err != nil {
		return false, m.err
	}
	for m.inBody {
		_, err := io.Copy(io.Discard, m)
		if err != nil {
			return false, err
		}
	}
	m.flush()
	m.h = h
	ok, err := m.header()
	if err != nil {
		m.err = err
	}
	return ok, err
}

func (m *members) header() (bool, error) {
	b, err := m.ReadByte()
	if err == io.EOF {
		if m.count > 0 {
			return false, nil
		}
		return false, codec.ErrUnexpectedEOF
	}
	if err != nil {
		return false, err
	}
	m.count++
	if b != 0x1f {
		return false, codec.ErrCorrupt
	}
	b, err = m.ReadByte()
	if err == io.EOF {
		return false, codec.ErrUnexpectedEOF
	}
	if err != nil {
		return false, err
	}
	if b != 0x8b {
		return false, codec.ErrCorrupt
	}
	h := m.scratch[:]
	h[0], h[1] = 0x1f, 0x8b
	err = m.full(h[2:])
	if err != nil {
		return false, err
	}
	if h[2] != 8 || h[3]&0xE0 != 0 {
		return false, codec.ErrCorrupt
	}
	flg := h[3]
	hcrc := crc32.ChecksumIEEE(h)
	if flg&0x04 != 0 { // FEXTRA
		var xl [2]byte
		err = m.full(xl[:])
		if err != nil {
			return false, err
		}
		hcrc = crc32.Update(hcrc, crc32.IEEETable, xl[:])
		n := int(binary.LittleEndian.Uint16(xl[:]))
		buf := make([]byte, n)
		err = m.full(buf)
		if err != nil {
			return false, err
		}
		hcrc = crc32.Update(hcrc, crc32.IEEETable, buf)
	}
	for _, bit := range []byte{0x08, 0x10} { // FNAME, FCOMMENT
		if flg&bit == 0 {
			continue
		}
		for {
			c, err := m.ReadByte()
			if err == io.EOF {
				return false, codec.ErrUnexpectedEOF
			}
			if err != nil {
				return false, err
			}
			hcrc = crc32.Update(hcrc, crc32.IEEETable, []byte{c})
			if c == 0 {
				break
			}
		}
	}
	if flg&0x02 != 0 { // FHCRC
		var c [2]byte
		err = m.full(c[:])
		if err != nil {
			return false, err
		}
		if binary.LittleEndian.Uint16(c[:]) != uint16(hcrc) {
			return false, codec.ErrChecksum
		}
	}
	if m.fr == nil {
		m.fr = flate.NewReader((*rawSrc)(m))
	} else {
		err = m.fr.(flate.Resetter).Reset((*rawSrc)(m), nil)
		if err != nil {
			return false, err
		}
	}
	m.crc, m.size = 0, 0
	m.inBody = true
	return true, nil
}

// Read returns the current member's decompressed bytes; io.EOF at its end,
// after the trailer has been checked and every compressed byte hashed.
func (m *members) Read(p []byte) (int, error) {
	if m.err != nil {
		return 0, m.err
	}
	if !m.inBody {
		return 0, io.EOF
	}
	n, err := m.fr.Read(p)
	if n > 0 {
		m.crc = crc32.Update(m.crc, crc32.IEEETable, p[:n])
		m.size += uint32(n)
	}
	if err == io.EOF {
		m.inBody = false
		var t [8]byte
		terr := m.full(t[:])
		if terr == nil && (binary.LittleEndian.Uint32(t[:4]) != m.crc || binary.LittleEndian.Uint32(t[4:]) != m.size) {
			terr = codec.ErrChecksum
		}
		m.flush()
		if terr != nil {
			m.err = terr
			return n, nil
		}
		if n > 0 {
			return n, nil
		}
		return 0, io.EOF
	}
	if err != nil {
		m.err = flateError(err)
		return n, nil
	}
	return n, nil
}

func flateError(err error) error {
	if err == io.ErrUnexpectedEOF || err == io.EOF {
		return codec.ErrUnexpectedEOF
	}
	var ce flate.CorruptInputError
	if errors.As(err, &ce) {
		return codec.ErrCorrupt
	}
	return err
}

// drain decodes the rest of the member and every following member,
// returning the total number of members, for the "expected N gzip
// members, found M" errors.
func (m *members) drain() (int, error) {
	for {
		ok, err := m.next(nil)
		if err != nil {
			return m.count, err
		}
		if !ok {
			return m.count, nil
		}
	}
}

// gzipDetail is a decoder error as a corrupt-index/package detail.
func gzipDetail(err error) (string, bool) {
	var e codec.Error
	if errors.As(err, &e) {
		return "gzip: " + string(e), true
	}
	return "", false
}
