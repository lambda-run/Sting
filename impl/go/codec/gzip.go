package codec

import (
	"bufio"
	"compress/flate"
	"encoding/binary"
	"errors"
	"hash/crc32"
	"io"
)

// GzipReader decodes concatenated RFC 1952 gzip members.
//
// The member framing is parsed here; the DEFLATE data is decoded by
// compress/flate, which is handed a ByteReader so it never reads past the
// end of the compressed data. Semantics (shared with the C build):
//   - ID1 ID2 (1f 8b) are checked byte by byte as they arrive; the other
//     8 fixed header bytes are read whole, then CM != 8 or reserved FLG
//     bits (0xE0) are corrupt input. FEXTRA, FNAME and FCOMMENT have no
//     length limit. An FHCRC that does not match is a checksum mismatch.
//   - Every byte DEFLATE decodes before an error is returned (flate's own
//     behaviour); the trailer's CRC32, then ISIZE, are checked after all
//     of the member's bytes have been returned.
//   - After a member the input may end; anything else must start a member.
type GzipReader struct {
	r       *bufio.Reader
	fr      io.ReadCloser
	crc     uint32
	size    uint32
	started bool // at least one member header has been read
	inBody  bool
	done    bool
	err     error
	hdr     [10]byte
}

// NewGzipReader returns a reader decoding the gzip members of r.
func NewGzipReader(r io.Reader) *GzipReader {
	br, ok := r.(*bufio.Reader)
	if !ok {
		br = bufio.NewReaderSize(r, 64<<10)
	}
	return &GzipReader{r: br}
}

// Read implements io.Reader.
func (z *GzipReader) Read(p []byte) (int, error) {
	for {
		if z.err != nil {
			return 0, z.err
		}
		if z.done {
			return 0, io.EOF
		}
		if !z.inBody {
			z.err = z.header()
			continue
		}
		if len(p) == 0 {
			return 0, nil
		}
		n, err := z.fr.Read(p)
		if n > 0 {
			z.crc = crc32.Update(z.crc, crc32.IEEETable, p[:n])
			z.size += uint32(n)
		}
		if err == io.EOF {
			z.inBody = false
			z.err = z.trailer()
			if n > 0 {
				return n, nil
			}
			continue
		}
		if err != nil {
			z.err = flateError(err)
			if n > 0 {
				return n, nil
			}
			continue
		}
		if n > 0 {
			return n, nil
		}
	}
}

func flateError(err error) error {
	if err == io.ErrUnexpectedEOF || err == io.EOF {
		return ErrUnexpectedEOF
	}
	var ce flate.CorruptInputError
	if errors.As(err, &ce) {
		return ErrCorrupt
	}
	return err
}

// header reads one member header, or notes the clean end of the input.
func (z *GzipReader) header() error {
	b, err := z.r.ReadByte()
	if err == io.EOF {
		if z.started {
			z.done = true
			return nil
		}
		return ErrUnexpectedEOF
	}
	if err != nil {
		return err
	}
	z.started = true
	if b != 0x1f {
		return ErrCorrupt
	}
	b, err = z.r.ReadByte()
	if err == io.EOF {
		return ErrUnexpectedEOF
	}
	if err != nil {
		return err
	}
	if b != 0x8b {
		return ErrCorrupt
	}
	h := z.hdr[:]
	h[0], h[1] = 0x1f, 0x8b
	err = ReadFull(z.r, h[2:])
	if err != nil {
		return err
	}
	if h[2] != 8 || h[3]&0xE0 != 0 {
		return ErrCorrupt
	}
	flg := h[3]
	hcrc := crc32.ChecksumIEEE(h)
	if flg&0x04 != 0 { // FEXTRA
		var xl [2]byte
		err = ReadFull(z.r, xl[:])
		if err != nil {
			return err
		}
		hcrc = crc32.Update(hcrc, crc32.IEEETable, xl[:])
		n := int(binary.LittleEndian.Uint16(xl[:]))
		for n > 0 {
			chunk, perr := z.r.Peek(min(n, z.r.Size()))
			if len(chunk) == 0 && perr != nil {
				if perr == io.EOF {
					return ErrUnexpectedEOF
				}
				return perr
			}
			hcrc = crc32.Update(hcrc, crc32.IEEETable, chunk)
			_, _ = z.r.Discard(len(chunk))
			n -= len(chunk)
		}
	}
	for _, bit := range []byte{0x08, 0x10} { // FNAME, FCOMMENT
		if flg&bit == 0 {
			continue
		}
		hcrc, err = z.zeroTerminated(hcrc)
		if err != nil {
			return err
		}
	}
	if flg&0x02 != 0 { // FHCRC
		var c [2]byte
		err = ReadFull(z.r, c[:])
		if err != nil {
			return err
		}
		if binary.LittleEndian.Uint16(c[:]) != uint16(hcrc) {
			return ErrChecksum
		}
	}
	if z.fr == nil {
		z.fr = flate.NewReader(z.r)
	} else {
		err = z.fr.(flate.Resetter).Reset(z.r, nil)
		if err != nil {
			return err
		}
	}
	z.crc, z.size = 0, 0
	z.inBody = true
	return nil
}

// zeroTerminated skips a NUL-terminated header field, hashing it.
func (z *GzipReader) zeroTerminated(hcrc uint32) (uint32, error) {
	for {
		buf, err := z.r.Peek(1)
		if len(buf) == 0 {
			if err == io.EOF {
				return 0, ErrUnexpectedEOF
			}
			return 0, err
		}
		n := z.r.Buffered()
		buf, _ = z.r.Peek(n)
		for i, c := range buf {
			if c == 0 {
				hcrc = crc32.Update(hcrc, crc32.IEEETable, buf[:i+1])
				_, _ = z.r.Discard(i + 1)
				return hcrc, nil
			}
		}
		hcrc = crc32.Update(hcrc, crc32.IEEETable, buf)
		_, _ = z.r.Discard(n)
	}
}

func (z *GzipReader) trailer() error {
	var t [8]byte
	err := ReadFull(z.r, t[:])
	if err != nil {
		return err
	}
	if binary.LittleEndian.Uint32(t[:4]) != z.crc || binary.LittleEndian.Uint32(t[4:]) != z.size {
		return ErrChecksum
	}
	return nil
}
