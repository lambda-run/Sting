// Package toml decodes TOML 1.1.0 documents into a position-carrying tree
// and renders that tree as the canonical tagged JSON used by toml-test.
//
// The decoder accepts exactly the TOML 1.1.0 grammar. Errors carry the
// 1-based line (counting LF) and 1-based column (counting code points from
// the start of the line) of the offending input. A single leading byte
// order mark is skipped and does not count toward positions.
package toml

import (
	"fmt"
	"math"
	"sort"
	"strconv"
)

// Error is a decoding error at a position in the input.
type Error struct {
	Line, Col int
	Msg       string
}

func (e *Error) Error() string {
	return fmt.Sprintf("%d:%d: %s", e.Line, e.Col, e.Msg)
}

// Kind identifies the type of a Value.
type Kind int

// Value kinds.
const (
	KindString Kind = iota + 1
	KindInteger
	KindFloat
	KindBool
	KindDatetime      // offset date-time
	KindDatetimeLocal // local date-time
	KindDateLocal     // local date
	KindTimeLocal     // local time
	KindArray
	KindTable
)

// Value is one TOML value with the position where it starts.
type Value struct {
	Kind      Kind
	Line, Col int
	Str       string   // KindString
	Int       int64    // KindInteger
	Float     float64  // KindFloat
	Bool      bool     // KindBool
	Time      DateTime // KindDatetime, KindDatetimeLocal, KindDateLocal, KindTimeLocal
	Array     *Array   // KindArray
	Table     *Table   // KindTable
}

// DateTime holds the fields of the four date/time kinds; fields that the
// kind does not have are zero.
type DateTime struct {
	Year, Month, Day     int
	Hour, Minute, Second int
	Frac                 string // fraction digits as written, at most 9
	Zone                 byte   // 'Z', '+' or '-' for offset date-times, else 0
	OffsetMinutes        int    // absolute offset, when Zone is '+' or '-'
}

// Array is a static array or an array of tables.
type Array struct {
	Values []*Value
	tables bool
}

// IsTables reports whether the array was built by [[header]] sections.
func (a *Array) IsTables() bool { return a.tables }

// KeyValue is one entry of a table: the key's last segment with its
// position, and the value.
type KeyValue struct {
	Key       string
	Line, Col int
	Value     *Value
}

type tableState int

const (
	stateImplicit tableState = iota // created as a parent by a header
	stateExplicit                   // defined by a header (or array-of-tables element)
	stateDotted                     // created by dotted keys
	stateInline                     // inline table, frozen
)

// Table is a TOML table; Entries keep insertion order.
type Table struct {
	Entries []*KeyValue
	index   map[string]int
	state   tableState
}

func newTable(s tableState) *Table {
	return &Table{state: s}
}

// Get returns the entry for key, or nil.
func (t *Table) Get(key string) *KeyValue {
	i, ok := t.index[key]
	if !ok {
		return nil
	}
	return t.Entries[i]
}

func (t *Table) add(kv *KeyValue) {
	if t.index == nil {
		t.index = make(map[string]int)
	}
	t.index[kv.Key] = len(t.Entries)
	t.Entries = append(t.Entries, kv)
}

// TaggedJSON renders the table as canonical toml-test tagged JSON (no
// trailing newline): keys sorted by byte order, scalars as
// {"type":T,"value":S}.
func (t *Table) TaggedJSON() []byte {
	return appendTable(nil, t)
}

func appendTable(b []byte, t *Table) []byte {
	idx := make([]int, len(t.Entries))
	for i := range idx {
		idx[i] = i
	}
	sort.Slice(idx, func(i, j int) bool { return t.Entries[idx[i]].Key < t.Entries[idx[j]].Key })
	b = append(b, '{')
	for n, i := range idx {
		if n > 0 {
			b = append(b, ',')
		}
		kv := t.Entries[i]
		b = appendJSONString(b, kv.Key)
		b = append(b, ':')
		b = appendValue(b, kv.Value)
	}
	return append(b, '}')
}

func appendValue(b []byte, v *Value) []byte {
	switch v.Kind {
	case KindTable:
		return appendTable(b, v.Table)
	case KindArray:
		b = append(b, '[')
		for i, e := range v.Array.Values {
			if i > 0 {
				b = append(b, ',')
			}
			b = appendValue(b, e)
		}
		return append(b, ']')
	}
	var typ, val string
	switch v.Kind {
	case KindString:
		typ, val = "string", v.Str
	case KindInteger:
		typ, val = "integer", strconv.FormatInt(v.Int, 10)
	case KindFloat:
		typ, val = "float", FormatFloat(v.Float)
	case KindBool:
		typ, val = "bool", strconv.FormatBool(v.Bool)
	case KindDatetime:
		typ, val = "datetime", v.Time.format(v.Kind)
	case KindDatetimeLocal:
		typ, val = "datetime-local", v.Time.format(v.Kind)
	case KindDateLocal:
		typ, val = "date-local", v.Time.format(v.Kind)
	case KindTimeLocal:
		typ, val = "time-local", v.Time.format(v.Kind)
	}
	b = append(b, `{"type":"`...)
	b = append(b, typ...)
	b = append(b, `","value":`...)
	b = appendJSONString(b, val)
	return append(b, '}')
}

// FormatFloat formats f as in tagged JSON: Go's 'g' shortest form, with
// "inf", "-inf" and "nan" for the special values.
func FormatFloat(f float64) string {
	switch {
	case math.IsNaN(f):
		return "nan"
	case math.IsInf(f, 1):
		return "inf"
	case math.IsInf(f, -1):
		return "-inf"
	}
	return strconv.FormatFloat(f, 'g', -1, 64)
}

// format formats the date/time as YYYY-MM-DDTHH:MM:SS[.frac][Z|±HH:MM],
// keeping the parts that kind k has.
func (d DateTime) format(k Kind) string {
	var b []byte
	if k != KindTimeLocal {
		b = fmt.Appendf(b, "%04d-%02d-%02d", d.Year, d.Month, d.Day)
		if k == KindDateLocal {
			return string(b)
		}
		b = append(b, 'T')
	}
	b = fmt.Appendf(b, "%02d:%02d:%02d", d.Hour, d.Minute, d.Second)
	if d.Frac != "" {
		b = append(b, '.')
		b = append(b, d.Frac...)
	}
	switch d.Zone {
	case 'Z':
		b = append(b, 'Z')
	case '+', '-':
		b = fmt.Appendf(b, "%c%02d:%02d", d.Zone, d.OffsetMinutes/60, d.OffsetMinutes%60)
	}
	return string(b)
}

// appendJSONString appends s as a JSON string: \" \\ \b \f \n \r \t,
// other C0 controls and DEL as \u00xx, everything else raw.
func appendJSONString(b []byte, s string) []byte {
	const hex = "0123456789abcdef"
	b = append(b, '"')
	for i := range len(s) {
		c := s[i]
		switch c {
		case '"':
			b = append(b, '\\', '"')
		case '\\':
			b = append(b, '\\', '\\')
		case '\b':
			b = append(b, '\\', 'b')
		case '\f':
			b = append(b, '\\', 'f')
		case '\n':
			b = append(b, '\\', 'n')
		case '\r':
			b = append(b, '\\', 'r')
		case '\t':
			b = append(b, '\\', 't')
		default:
			if c < 0x20 || c == 0x7f {
				b = append(b, '\\', 'u', '0', '0', hex[c>>4], hex[c&15])
			} else {
				b = append(b, c)
			}
		}
	}
	return append(b, '"')
}
