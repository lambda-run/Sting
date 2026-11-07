//go:build linux

package cgroup

import (
	"bufio"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"io"
	"os"
	"strconv"
)

// The D-Bus wire format of spec/env.md section 8.5 (D-Bus specification
// 0.43): Sting writes little-endian protocol-1 messages and reads
// messages of either byte order.

const (
	msgCall   = 1
	msgReturn = 2
	msgError  = 3
	msgSignal = 4

	flagNoAutoStart = 0x02

	fieldPath        = 1
	fieldInterface   = 2
	fieldMember      = 3
	fieldErrorName   = 4
	fieldReplySerial = 5
	fieldDestination = 6
	fieldSignature   = 8

	maxMessage = 128 << 20

	systemdName  = "org.freedesktop.systemd1"
	systemdPath  = "/org/freedesktop/systemd1"
	managerIface = "org.freedesktop.systemd1.Manager"
	busName      = "org.freedesktop.DBus"
	busPath      = "/org/freedesktop/DBus"

	jobRemovedRule = "type='signal',sender='org.freedesktop.systemd1',path='/org/freedesktop/systemd1',interface='org.freedesktop.systemd1.Manager',member='JobRemoved'"
)

// enc appends little-endian D-Bus values; alignment is counted from the
// start of b, which is the start of the message or of an 8-aligned body.
type enc struct{ b []byte }

func (e *enc) pad(n int) {
	for len(e.b)%n != 0 {
		e.b = append(e.b, 0)
	}
}

func (e *enc) u32(v uint32) {
	e.pad(4)
	e.b = binary.LittleEndian.AppendUint32(e.b, v)
}

func (e *enc) u64(v uint64) {
	e.pad(8)
	e.b = binary.LittleEndian.AppendUint64(e.b, v)
}

// str writes an s or o value.
func (e *enc) str(s string) {
	e.u32(uint32(len(s)))
	e.b = append(e.b, s...)
	e.b = append(e.b, 0)
}

// sig writes a g value.
func (e *enc) sig(s string) {
	e.b = append(e.b, byte(len(s)))
	e.b = append(e.b, s...)
	e.b = append(e.b, 0)
}

// array writes the u32 length of the elements fill appends, padding to
// elemAlign before them.
func (e *enc) array(elemAlign int, fill func()) {
	e.u32(0)
	at := len(e.b) - 4
	e.pad(elemAlign)
	start := len(e.b)
	fill()
	binary.LittleEndian.PutUint32(e.b[at:], uint32(len(e.b)-start))
}

// field is a header field whose value is a string-like type (o, s or g).
type field struct {
	code byte
	sig  string
	val  string
}

// message marshals a whole method call: the fixed header, the header
// fields in the given order, padding to 8, then the body.
func message(serial uint32, flags byte, fields []field, body []byte) []byte {
	e := enc{b: make([]byte, 0, 256+len(body))}
	e.b = append(e.b, 'l', msgCall, flags, 1)
	e.b = binary.LittleEndian.AppendUint32(e.b, uint32(len(body)))
	e.b = binary.LittleEndian.AppendUint32(e.b, serial)
	e.array(8, func() {
		for _, f := range fields {
			e.pad(8)
			e.b = append(e.b, f.code)
			e.sig(f.sig)
			if f.sig == "g" {
				e.sig(f.val)
			} else {
				e.str(f.val)
			}
		}
	})
	e.pad(8)
	return append(e.b, body...)
}

func callFields(path, iface, member, dest, signature string) []field {
	f := []field{
		{fieldPath, "o", path},
		{fieldInterface, "s", iface},
		{fieldMember, "s", member},
		{fieldDestination, "s", dest},
	}
	if signature != "" {
		f = append(f, field{fieldSignature, "g", signature})
	}
	return f
}

// authBytes is the SASL EXTERNAL exchange Sting sends in one write.
func authBytes(euid int) []byte {
	b := []byte("\x00AUTH EXTERNAL ")
	b = hex.AppendEncode(b, []byte(strconv.Itoa(euid)))
	return append(b, "\r\nBEGIN\r\n"...)
}

func helloMsg(serial uint32) []byte {
	return message(serial, 0, callFields(busPath, busName, "Hello", busName, ""), nil)
}

func addMatchMsg(serial uint32) []byte {
	var body enc
	body.str(jobRemovedRule)
	return message(serial, 0, callFields(busPath, busName, "AddMatch", busName, "s"), body.b)
}

// scopeName is the transient unit holding the template.
func scopeName(pid int) string { return "sting-" + strconv.Itoa(pid) + ".scope" }

// startTransientUnitMsg is StartTransientUnit("sting-<pid>.scope", "fail",
// [PIDs au [pid], Delegate b true, MemoryMax t budget, MemorySwapMax t 0], []).
func startTransientUnitMsg(serial uint32, flags byte, pid int, budget uint64) []byte {
	var e enc
	e.str(scopeName(pid))
	e.str("fail")
	e.array(8, func() {
		e.pad(8)
		e.str("PIDs")
		e.sig("au")
		e.array(4, func() { e.u32(uint32(pid)) })
		e.pad(8)
		e.str("Delegate")
		e.sig("b")
		e.u32(1)
		e.pad(8)
		e.str("MemoryMax")
		e.sig("t")
		e.u64(budget)
		e.pad(8)
		e.str("MemorySwapMax")
		e.sig("t")
		e.u64(0)
		slice := os.Getenv("STING_BENCH_SLICE")
		if slice != "" {
			e.pad(8)
			e.str("Slice")
			e.sig("s")
			e.str(slice)
		}
	})
	e.array(8, func() {})
	return message(serial, flags, callFields(systemdPath, managerIface, "StartTransientUnit", systemdName, "ssa(sv)a(sa(sv))"), e.b)
}

// privateStream is everything written on the manager's private socket.
func privateStream(euid, pid int, budget uint64) []byte {
	return append(authBytes(euid), startTransientUnitMsg(1, 0, pid, budget)...)
}

// busCalls is what follows the authentication on the user bus.
func busCalls(pid int, budget uint64) []byte {
	b := helloMsg(1)
	b = append(b, addMatchMsg(2)...)
	return append(b, startTransientUnitMsg(3, flagNoAutoStart, pid, budget)...)
}

// msg is a received message: the header fields Sting looks at and the
// body with its byte order.
type msg struct {
	typ         byte
	serial      uint32
	replySerial uint32
	path        string
	iface       string
	member      string
	errName     string
	signature   string
	order       binary.ByteOrder
	body        []byte
}

var errBadMessage = errors.New("malformed D-Bus message")

// dec reads values from b; alignment is relative to b[0].
type dec struct {
	b     []byte
	off   int
	order binary.ByteOrder
	err   error
}

func (d *dec) align(n int) {
	for d.off%n != 0 {
		if d.off >= len(d.b) || d.b[d.off] != 0 {
			d.fail()
			return
		}
		d.off++
	}
}

func (d *dec) fail() {
	if d.err == nil {
		d.err = errBadMessage
	}
	d.off = len(d.b)
}

func (d *dec) take(n int) []byte {
	if d.err != nil || n < 0 || len(d.b)-d.off < n {
		d.fail()
		return nil
	}
	p := d.b[d.off : d.off+n]
	d.off += n
	return p
}

func (d *dec) u32() uint32 {
	d.align(4)
	p := d.take(4)
	if p == nil {
		return 0
	}
	return d.order.Uint32(p)
}

// str reads an s or o value.
func (d *dec) str() string {
	n := d.u32()
	p := d.take(int(n) + 1)
	if p == nil || p[n] != 0 {
		d.fail()
		return ""
	}
	return string(p[:n])
}

// sig reads a g value.
func (d *dec) sig() string {
	p := d.take(1)
	if p == nil {
		return ""
	}
	q := d.take(int(p[0]) + 1)
	if q == nil || q[p[0]] != 0 {
		d.fail()
		return ""
	}
	return string(q[:p[0]])
}

// alignOf is the alignment of the single complete type starting t.
func alignOf(t byte) int {
	switch t {
	case 'y', 'g', 'v':
		return 1
	case 'n', 'q':
		return 2
	case 'x', 't', 'd', '(', '{':
		return 8
	}
	return 4
}

// one returns the length of the first complete type in s, or 0.
func one(s string) int {
	if s == "" {
		return 0
	}
	switch s[0] {
	case 'a':
		n := one(s[1:])
		if n == 0 {
			return 0
		}
		return 1 + n
	case '(', '{':
		end := byte(')')
		if s[0] == '{' {
			end = '}'
		}
		i := 1
		for i < len(s) && s[i] != end {
			n := one(s[i:])
			if n == 0 {
				return 0
			}
			i += n
		}
		if i >= len(s) {
			return 0
		}
		return i + 1
	}
	return 1
}

// skip passes over one value of the complete type t.
func (d *dec) skip(t string, depth int) {
	if d.err != nil {
		return
	}
	if depth > 64 || t == "" {
		d.fail()
		return
	}
	switch t[0] {
	case 'y':
		d.take(1)
	case 'n', 'q':
		d.align(2)
		d.take(2)
	case 'b', 'i', 'u', 'h':
		d.u32()
	case 'x', 't', 'd':
		d.align(8)
		d.take(8)
	case 's', 'o':
		d.str()
	case 'g':
		d.sig()
	case 'v':
		s := d.sig()
		if one(s) != len(s) {
			d.fail()
			return
		}
		d.skip(s, depth+1)
	case 'a':
		n := d.u32()
		d.align(alignOf(t[1]))
		end := d.off + int(n)
		if n > maxMessage || end > len(d.b) {
			d.fail()
			return
		}
		for d.err == nil && d.off < end {
			d.skip(t[1:], depth+1)
		}
		if d.off != end {
			d.fail()
		}
	case '(', '{':
		d.align(8)
		inner := t[1 : len(t)-1]
		for d.err == nil && inner != "" {
			n := one(inner)
			if n == 0 {
				d.fail()
				return
			}
			d.skip(inner[:n], depth+1)
			inner = inner[n:]
		}
	default:
		d.fail()
	}
}

// readMsg reads one message from r.
func readMsg(r *bufio.Reader) (*msg, error) {
	var fixed [16]byte
	_, err := io.ReadFull(r, fixed[:])
	if err != nil {
		return nil, err
	}
	var order binary.ByteOrder
	switch fixed[0] {
	case 'l':
		order = binary.LittleEndian
	case 'B':
		order = binary.BigEndian
	default:
		return nil, errBadMessage
	}
	if fixed[3] != 1 {
		return nil, errBadMessage
	}
	bodyLen := uint64(order.Uint32(fixed[4:]))
	fieldsLen := uint64(order.Uint32(fixed[12:]))
	total := 16 + (fieldsLen+7)&^7 + bodyLen
	if total > maxMessage {
		return nil, errBadMessage
	}
	b := make([]byte, total)
	copy(b, fixed[:])
	_, err = io.ReadFull(r, b[16:])
	if err != nil {
		if err == io.EOF {
			err = io.ErrUnexpectedEOF
		}
		return nil, err
	}
	m := &msg{typ: fixed[1], serial: order.Uint32(fixed[8:]), order: order}
	d := dec{b: b[:16+fieldsLen], off: 16, order: order}
	for d.err == nil && d.off < len(d.b) {
		d.align(8)
		code := d.take(1)
		s := d.sig()
		if d.err != nil {
			break
		}
		switch {
		case code[0] == fieldReplySerial && s == "u":
			m.replySerial = d.u32()
		case code[0] == fieldSignature && s == "g":
			m.signature = d.sig()
		case (s == "s" || s == "o") && code[0] >= fieldPath && code[0] <= fieldErrorName:
			v := d.str()
			switch code[0] {
			case fieldPath:
				m.path = v
			case fieldInterface:
				m.iface = v
			case fieldMember:
				m.member = v
			case fieldErrorName:
				m.errName = v
			}
		default:
			if one(s) != len(s) {
				d.fail()
				break
			}
			d.skip(s, 0)
		}
	}
	if d.err != nil {
		return nil, d.err
	}
	m.body = b[16+(fieldsLen+7)&^7:]
	return m, nil
}

// args reads the leading values of the body whose types are all s, o, u
// or g, as strings (u in decimal); it fails when the signature does not
// start with want.
func (m *msg) args(want string) ([]string, bool) {
	if len(m.signature) < len(want) || m.signature[:len(want)] != want {
		return nil, false
	}
	d := dec{b: m.body, order: m.order}
	out := make([]string, 0, len(want))
	for i := range len(want) {
		switch want[i] {
		case 's', 'o':
			out = append(out, d.str())
		case 'g':
			out = append(out, d.sig())
		case 'u':
			out = append(out, strconv.FormatUint(uint64(d.u32()), 10))
		}
	}
	return out, d.err == nil
}
