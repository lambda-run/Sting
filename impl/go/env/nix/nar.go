package nix

import (
	"bufio"
	"encoding/binary"
	"errors"
	"io"
	"strings"

	"github.com/lambda-run/Sting/env/store"
)

// NAR parser limits (NX/src/libutil/archive.cc).
const (
	narMagic     = "nix-archive-1"
	narMaxDepth  = 64
	narMaxTag    = 32
	narMaxName   = 255
	narMaxTarget = 4095
)

// Entry is one node of a parsed NAR placed under nix/store/<base>
// (section 4.3): Type 'd' (mode 0555), 'f' (0444, or 0555 when
// executable) or 'l' (0777).
type Entry struct {
	Type   byte
	Mode   uint32
	Size   int64
	SHA256 [32]byte
	Path   string
	Target string
}

// PutFile stores the content of one regular file (exactly size bytes from
// r) as an object with mode and sets *sum to its SHA-256. It must consume
// r before it returns (or return an error); an asynchronous writer may
// copy the content and set *sum later, before its caller reads the
// entries.
type PutFile func(r io.Reader, size int64, mode uint32, sum *[32]byte) error

// narError is a `corrupt NAR (<detail>)` detail of the NAR grammar.
type narError string

func (e narError) Error() string { return string(e) }

// The NAR grammar details (`<path>: corrupt NAR (<detail>)`).
const (
	errNarMagic      narError = "bad magic"
	errNarEnd        narError = "unexpected end"
	errNarPadding    narError = "bad padding"
	errNarLong       narError = "string too long"
	errNarSorted     narError = "entries not sorted"
	errNarName       narError = "bad entry name"
	errNarNameLong   narError = "name too long"
	errNarTarget     narError = "bad symlink target"
	errNarDepth      narError = "too deep"
	errNarExecutable narError = "executable flag not empty"
	errNarTrailing   narError = "trailing data"
)

func errNarExpected(tok string) error { return narError(`expected "` + tok + `"`) }

// narParser reads one NAR from a buffered stream.
type narParser struct {
	r       *bufio.Reader
	put     PutFile
	entries []*Entry
	buf     [narMaxTarget + 8]byte
	pad     [8]byte
}

// ParseNAR parses a NAR from r into entries under root (`nix/store/<base>`),
// storing every regular file through put. Grammar violations are narError
// values (their text is the detail); errors of r and put are returned as
// they are. After the root node, any further byte is "trailing data"; r
// is not read beyond the first such byte.
func ParseNAR(r *bufio.Reader, root string, put PutFile) ([]*Entry, error) {
	p := &narParser{r: r, put: put}
	magic, err := p.str(len(narMagic), errNarMagic)
	if err != nil {
		return nil, err
	}
	if magic != narMagic {
		return nil, errNarMagic
	}
	err = p.node(root, 0)
	if err != nil {
		return nil, err
	}
	_, err = r.ReadByte()
	if err == nil {
		return p.entries, errNarTrailing
	}
	if err != io.EOF {
		return nil, err
	}
	return p.entries, nil
}

func (p *narParser) full(b []byte) error {
	_, err := io.ReadFull(p.r, b)
	if err == io.EOF || err == io.ErrUnexpectedEOF {
		return errNarEnd
	}
	return err
}

func (p *narParser) u64() (uint64, error) {
	err := p.full(p.buf[:8])
	if err != nil {
		return 0, err
	}
	return binary.LittleEndian.Uint64(p.buf[:8]), nil
}

func (p *narParser) padding(n uint64) error {
	if n%8 == 0 {
		return nil
	}
	pad := p.pad[:8-n%8]
	err := p.full(pad)
	if err != nil {
		return err
	}
	for _, b := range pad {
		if b != 0 {
			return errNarPadding
		}
	}
	return nil
}

// str reads a string of at most max bytes; a longer one is tooLong.
func (p *narParser) str(max int, tooLong error) (string, error) {
	n, err := p.u64()
	if err != nil {
		return "", err
	}
	if n > uint64(max) {
		return "", tooLong
	}
	b := p.buf[:n]
	err = p.full(b)
	if err != nil {
		return "", err
	}
	err = p.padding(n)
	if err != nil {
		return "", err
	}
	return string(b), nil
}

func (p *narParser) tag() (string, error) { return p.str(narMaxTag, errNarLong) }

func (p *narParser) expect(tok string) error {
	t, err := p.tag()
	if err != nil {
		return err
	}
	if t != tok {
		return errNarExpected(tok)
	}
	return nil
}

func (p *narParser) node(path string, depth int) error {
	if depth >= narMaxDepth {
		return errNarDepth
	}
	err := p.expect("(")
	if err != nil {
		return err
	}
	err = p.expect("type")
	if err != nil {
		return err
	}
	typ, err := p.tag()
	if err != nil {
		return err
	}
	switch typ {
	case "regular":
		return p.regular(path)
	case "symlink":
		err = p.expect("target")
		if err != nil {
			return err
		}
		target, err := p.str(narMaxTarget, errNarTarget)
		if err != nil {
			return err
		}
		if target == "" || strings.IndexByte(target, 0) >= 0 {
			return errNarTarget
		}
		p.entries = append(p.entries, &Entry{Type: 'l', Mode: 0o777, Path: path, Target: target})
		return p.expect(")")
	case "directory":
		return p.directory(path, depth)
	}
	return narError(`unknown node type "` + store.Esc(typ) + `"`)
}

func (p *narParser) regular(path string) error {
	t, err := p.tag()
	if err != nil {
		return err
	}
	mode := uint32(0o444)
	if t == "executable" {
		_, err = p.str(0, errNarExecutable)
		if err != nil {
			return err
		}
		mode = 0o555
		t, err = p.tag()
		if err != nil {
			return err
		}
	}
	if t != "contents" {
		return errNarExpected("contents")
	}
	size, err := p.u64()
	if err != nil {
		return err
	}
	if size > 1<<62 {
		return errNarEnd
	}
	e := &Entry{Type: 'f', Mode: mode, Size: int64(size), Path: path}
	lr := &io.LimitedReader{R: p.r, N: int64(size)}
	err = p.put(&eofReader{lr}, int64(size), mode, &e.SHA256)
	if err != nil {
		return err
	}
	if lr.N != 0 {
		return errNarEnd
	}
	err = p.padding(size)
	if err != nil {
		return err
	}
	p.entries = append(p.entries, e)
	return p.expect(")")
}

// eofReader turns an early end of a file's contents (the NAR stream ended
// inside it) into errNarEnd for the object writer.
type eofReader struct{ lr *io.LimitedReader }

func (e *eofReader) Read(b []byte) (int, error) {
	n, err := e.lr.Read(b)
	if err == io.EOF && e.lr.N > 0 {
		return n, errNarEnd
	}
	return n, err
}

func (p *narParser) directory(path string, depth int) error {
	p.entries = append(p.entries, &Entry{Type: 'd', Mode: 0o555, Path: path})
	prev := ""
	for {
		t, err := p.tag()
		if err != nil {
			return err
		}
		if t == ")" {
			return nil
		}
		if t != "entry" {
			return narError(`expected "entry" or ")"`)
		}
		err = p.expect("(")
		if err != nil {
			return err
		}
		err = p.expect("name")
		if err != nil {
			return err
		}
		name, err := p.str(narMaxName, errNarNameLong)
		if err != nil {
			return err
		}
		if name == "" || name == "." || name == ".." || strings.ContainsAny(name, "/\x00") {
			return errNarName
		}
		if name <= prev {
			return errNarSorted
		}
		prev = name
		err = p.expect("node")
		if err != nil {
			return err
		}
		err = p.node(path+"/"+name, depth+1)
		if err != nil {
			return err
		}
		err = p.expect(")")
		if err != nil {
			return err
		}
	}
}

// IsNARError reports whether err is a NAR grammar error.
func IsNARError(err error) bool {
	var e narError
	return errors.As(err, &e)
}
