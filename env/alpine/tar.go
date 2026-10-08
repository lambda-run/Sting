package alpine

import (
	"bytes"
	"encoding/hex"
	"errors"
	"io"
	"strings"
)

// Tar entry types kept from apk's typeflags (AT/src/tar.c).
const (
	tarReg     = '0'
	tarLink    = '1'
	tarSymlink = '2'
	tarChar    = '3'
	tarBlock   = '4'
	tarDir     = '5'
	tarFIFO    = '6'
)

// errTarFormat is a tar stream apk's parser rejects.
var errTarFormat = errors.New("invalid tar header")

// errNameTooLong is apk's ENAMETOOLONG for a name or link target of
// PATH_MAX-10 bytes or more.
var errNameTooLong = errors.New("name too long")

const pathMax = 4096

// tarEntry is one archive member as apk_tar_parse hands it to its parser.
type tarEntry struct {
	Name  string
	Type  byte // tarReg (also '7'), tarLink, tarSymlink, tarChar, tarBlock, tarDir, tarFIFO
	Mode  uint32
	Size  int64
	Mtime int64
	Link  string
	Uname string
	Gname string
	UID   int64
	GID   int64
	SHA1  []byte // APK-TOOLS.checksum.SHA1, nil when absent or malformed
}

// tarReader is apk's tar dialect (AT/src/tar.c apk_tar_parse) over a stream
// that ends cleanly at a block boundary (one gzip member).
type tarReader struct {
	r        io.Reader
	left     int64 // unread bytes of the current entry's data
	pad      int64 // padding after the data
	pax      []byte
	longname string
	hasLong  bool
	ended    bool // an all-zero header was seen
	hdr      [512]byte
}

func newTarReader(r io.Reader) *tarReader { return &tarReader{r: r} }

// readBlock reads one 512-byte record: (false, nil) at a clean end of the
// stream, errTarFormat for a partial record.
func (t *tarReader) readBlock(b []byte) (bool, error) {
	n, err := io.ReadFull(t.r, b)
	if err == io.EOF {
		return false, nil
	}
	if err == io.ErrUnexpectedEOF {
		_ = n
		return false, errTarFormat
	}
	return err == nil, err
}

func (t *tarReader) skip(n int64) error {
	if n <= 0 {
		return nil
	}
	m, err := io.CopyN(io.Discard, t.r, n)
	if err == io.EOF && m < n {
		return errTarFormat
	}
	return err
}

// octal is get_octal: digits, then only NUL or space.
func octal(b []byte, bad *bool) int64 {
	var v int64
	i := 0
	for i < len(b) && b[i] >= '0' && b[i] <= '7' {
		v = v*8 + int64(b[i]-'0')
		i++
	}
	for ; i < len(b); i++ {
		if b[i] != 0 && b[i] != ' ' {
			*bad = true
		}
	}
	return v
}

func cstr(b []byte) string {
	i := bytes.IndexByte(b, 0)
	if i >= 0 {
		b = b[:i]
	}
	return string(b)
}

// pullUint is apk_blob_pull_uint(…, 10) on bytes.
func pullDec(b []byte) (uint64, []byte) {
	var v uint64
	i := 0
	for i < len(b) && b[i] >= '0' && b[i] <= '9' {
		v = v*10 + uint64(b[i]-'0')
		i++
	}
	return v, b[i:]
}

// applyPax is handle_extended_header.
func applyPax(e *tarEntry, hdr []byte) {
	for {
		start := len(hdr)
		length, rest := pullDec(hdr)
		if len(rest) > 0 && rest[0] == ' ' {
			rest = rest[1:]
		} else {
			rest = nil
		}
		if rest == nil {
			return
		}
		eq := bytes.IndexByte(rest, '=')
		if eq < 0 {
			return
		}
		name := rest[:eq]
		rest = rest[eq+1:]
		consumed := uint64(start - len(rest))
		if length < consumed+1 {
			return
		}
		length -= consumed + 1
		if uint64(len(rest)) < length {
			return
		}
		value := rest[:length]
		rest = rest[length:]
		if len(rest) > 0 && rest[0] == '\n' {
			rest = rest[1:]
		} else {
			return
		}
		hdr = rest
		switch {
		case string(name) == "path":
			e.Name = cstr(value)
		case string(name) == "linkpath":
			e.Link = cstr(value)
		case string(name) == "APK-TOOLS.checksum.SHA1":
			if e.SHA1 == nil && len(value) >= 40 {
				d := make([]byte, 20)
				_, err := hex.Decode(d, value[:40])
				if err == nil {
					e.SHA1 = d
				}
			}
		}
	}
}

// Next returns the next entry apk would hand to its parser (types with a
// file mode: regular, hardlink, symlink, char, block, directory, FIFO);
// io.EOF at the end of the archive. The entry's data is read with Read.
func (t *tarReader) Next() (*tarEntry, error) {
	err := t.skip(t.left + t.pad)
	if err != nil {
		return nil, err
	}
	t.left, t.pad = 0, 0
	b := t.hdr[:]
	for {
		ok, err := t.readBlock(b)
		if err != nil {
			return nil, err
		}
		if !ok {
			return nil, io.EOF
		}
		if b[0] == 0 {
			if t.ended {
				return nil, t.drain()
			}
			t.ended = true
			continue
		}
		if !bytes.HasPrefix(b[257:], []byte("ustar")) {
			return nil, errTarFormat
		}
		bad := false
		e := &tarEntry{
			Size:  octal(b[124:136], &bad),
			Mode:  uint32(octal(b[100:108], &bad)) & 07777,
			Mtime: octal(b[136:148], &bad),
			Uname: cstr(b[265:297]),
			Gname: cstr(b[297:329]),
		}
		e.UID = octal(b[108:116], &bad)
		e.GID = octal(b[116:124], &bad)
		octal(b[329:337], &bad)
		octal(b[337:345], &bad)
		if bad {
			return nil, errTarFormat
		}
		typ := b[156]
		name := cstr(b[0:100])
		if t.hasLong {
			name = t.longname
		}
		if b[345] != 0 && typ != 'x' && typ != 'g' {
			name = cstr(b[345:500]) + "/" + cstr(b[0:100])
		}
		e.Name = name
		if e.Size >= 1<<62 {
			return nil, errTarFormat
		}
		if t.pax != nil {
			applyPax(e, t.pax)
		}
		toskip := (e.Size + 511) &^ 511
		linkname := cstr(b[157:257])
		mode := false
		switch typ {
		case 'L':
			buf := make([]byte, e.Size)
			_, err = io.ReadFull(t.r, buf)
			if err != nil {
				return nil, errTarFormat
			}
			t.longname = cstr(buf)
			t.hasLong = true
			toskip -= e.Size
		case '0', '7':
			e.Type = tarReg
			mode = true
		case '1':
			e.Type = tarLink
			if e.Link == "" {
				e.Link = linkname
			}
			mode = true
		case '2':
			e.Type = tarSymlink
			if e.Link == "" {
				e.Link = linkname
			}
			mode = true
		case '3', '4', '5', '6':
			e.Type = typ
			mode = true
		case 'x':
			buf := make([]byte, e.Size)
			_, err = io.ReadFull(t.r, buf)
			if err != nil {
				return nil, errTarFormat
			}
			t.pax = buf
			toskip -= e.Size
		}
		if len(e.Name) >= pathMax-10 || len(e.Link) >= pathMax-10 {
			return nil, errNameTooLong
		}
		if mode {
			t.left = e.Size
			t.pad = toskip - e.Size
			t.pax = nil
			t.hasLong = false
			return e, nil
		}
		err = t.skip(toskip)
		if err != nil {
			return nil, err
		}
	}
}

// drain reads the remaining end-of-archive records: anything but zero
// records up to the end of the stream is an error.
func (t *tarReader) drain() error {
	b := t.hdr[:]
	for {
		ok, err := t.readBlock(b)
		if err != nil {
			return err
		}
		if !ok {
			return io.EOF
		}
		if b[0] != 0 {
			return errTarFormat
		}
	}
}

// Read reads the current entry's data.
func (t *tarReader) Read(p []byte) (int, error) {
	if t.left <= 0 {
		return 0, io.EOF
	}
	if int64(len(p)) > t.left {
		p = p[:t.left]
	}
	n, err := t.r.Read(p)
	t.left -= int64(n)
	if err == io.EOF {
		if t.left > 0 {
			return n, errTarFormat
		}
		err = nil
	}
	return n, err
}

// maliciousPath is apk_fs_is_malicious_pathname (AT/src/fs_fsys.c) on a
// name whose trailing '/' was removed; the empty path is rejected too.
func maliciousPath(p string) bool {
	if p == "" {
		return true
	}
	for _, c := range strings.Split(p, "/") {
		if c == "" || c == "." || c == ".." {
			return true
		}
		for i := range len(c) {
			if c[i] < 0x20 || c[i] == 0x7f {
				return true
			}
		}
		if len(c) == 5+48 && strings.HasPrefix(c, ".apk.") {
			return true
		}
	}
	return false
}
