package sandbox

import (
	"encoding/binary"
	"errors"
)

var errProtocol = errors.New("sandbox: malformed control message")

// enc builds a payload.
type enc []byte

func (e enc) num(v uint64) enc { return binary.AppendUvarint(e, v) }

func (e enc) str(s string) enc { return append(e.num(uint64(len(s))), s...) }

func (e enc) strs(ss []string) enc {
	e = e.num(uint64(len(ss)))
	for _, s := range ss {
		e = e.str(s)
	}
	return e
}

// dec consumes a payload; the first error sticks and later reads return
// zero values.
type dec struct {
	b   []byte
	err error
}

func (d *dec) num() uint64 {
	if d.err != nil {
		return 0
	}
	v, n := binary.Uvarint(d.b)
	if n <= 0 {
		d.err = errProtocol
		return 0
	}
	d.b = d.b[n:]
	return v
}

func (d *dec) str() string {
	n := d.num()
	if d.err != nil {
		return ""
	}
	if n > uint64(len(d.b)) {
		d.err = errProtocol
		return ""
	}
	s := string(d.b[:n])
	d.b = d.b[n:]
	return s
}

func (d *dec) strs() []string {
	n := d.num()
	if d.err != nil || n > uint64(len(d.b)) {
		d.err = errProtocol
		return nil
	}
	out := make([]string, 0, n)
	for range n {
		out = append(out, d.str())
	}
	return out
}
