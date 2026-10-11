package toml

import (
	"bytes"
	"fmt"
	"math"
	"strconv"
	"strings"
	"unicode/utf8"
)

// MaxDepth is the deepest allowed nesting of arrays and inline tables; a
// top-level array or inline table is at depth 1.
const MaxDepth = 128

// Parse decodes a TOML 1.1.0 document. On failure the error is an *Error.
func Parse(data []byte) (doc *Table, err error) {
	data = bytes.TrimPrefix(data, []byte("\xef\xbb\xbf"))
	p := &parser{data: data, line: 1, col: 1}
	defer func() {
		r := recover()
		if r == nil {
			return
		}
		e, ok := r.(*Error)
		if !ok {
			panic(r)
		}
		doc, err = nil, e
	}()
	p.checkBytes()
	p.root = newTable(stateExplicit)
	p.cur = p.root
	p.document()
	return p.root, nil
}

type parser struct {
	data []byte
	pos  int
	root *Table
	cur  *Table // table receiving key/value pairs of the current section

	// position cache: line/col of offset cOff
	cOff, line, col int
}

// position returns the line and column of byte offset off.
func (p *parser) position(off int) (int, int) {
	if off < p.cOff {
		p.cOff, p.line, p.col = 0, 1, 1
	}
	for i := p.cOff; i < off; i++ {
		c := p.data[i]
		if c == '\n' {
			p.line++
			p.col = 1
		} else if c&0xc0 != 0x80 {
			p.col++
		}
	}
	p.cOff = off
	return p.line, p.col
}

func (p *parser) failAt(off int, format string, args ...any) {
	line, col := p.position(off)
	panic(&Error{Line: line, Col: col, Msg: fmt.Sprintf(format, args...)})
}

// describe names the input at off for "found X" messages.
func (p *parser) describe(off int) string {
	if off >= len(p.data) {
		return "end of file"
	}
	switch p.data[off] {
	case '\n', '\r':
		return "newline"
	case '\t':
		return "tab"
	case ' ':
		return "space"
	}
	r, _ := utf8.DecodeRune(p.data[off:])
	return "'" + string(r) + "'"
}

// quote formats a key for messages, escaped like a JSON string.
func quote(s string) string {
	return string(appendJSONString(nil, s))
}

// checkBytes rejects invalid UTF-8, a BOM, bare CR and control characters
// anywhere in the input; none of them can occur in a valid document.
func (p *parser) checkBytes() {
	d := p.data
	for i := 0; i < len(d); {
		c := d[i]
		if c < 0x80 {
			switch {
			case c == '\r':
				if i+1 >= len(d) || d[i+1] != '\n' {
					p.failAt(i, "carriage return not followed by line feed")
				}
				i += 2
				continue
			case (c < 0x20 && c != '\t' && c != '\n') || c == 0x7f:
				p.failAt(i, "control character U+%04X is not allowed", c)
			}
			i++
			continue
		}
		r, size := utf8.DecodeRune(d[i:])
		if r == utf8.RuneError && size <= 1 {
			p.failAt(i, "invalid UTF-8")
		}
		if r == 0xfeff {
			p.failAt(i, "byte order mark is only allowed at the start of the document")
		}
		i += size
	}
}

func (p *parser) eof() bool { return p.pos >= len(p.data) }

func (p *parser) peek() byte {
	if p.pos >= len(p.data) {
		return 0
	}
	return p.data[p.pos]
}

func (p *parser) skipWS() {
	for p.pos < len(p.data) && (p.data[p.pos] == ' ' || p.data[p.pos] == '\t') {
		p.pos++
	}
}

func (p *parser) skipComment() {
	for p.pos < len(p.data) && p.data[p.pos] != '\n' && p.data[p.pos] != '\r' {
		p.pos++
	}
}

// skipNewline consumes LF or CRLF and reports whether it did.
func (p *parser) skipNewline() bool {
	switch p.peek() {
	case '\n':
		p.pos++
		return true
	case '\r':
		p.pos += 2
		return true
	}
	return false
}

// skipWCN skips whitespace, comments and newlines.
func (p *parser) skipWCN() {
	for {
		p.skipWS()
		if p.peek() == '#' {
			p.skipComment()
		}
		if !p.skipNewline() {
			return
		}
	}
}

func (p *parser) document() {
	for {
		p.skipWS()
		if p.eof() {
			return
		}
		if p.skipNewline() {
			continue
		}
		switch p.peek() {
		case '#':
			p.skipComment()
		case '[':
			p.header()
		default:
			p.keyval(p.cur, 0)
		}
		p.skipWS()
		if p.peek() == '#' {
			p.skipComment()
		}
		if p.eof() {
			return
		}
		if !p.skipNewline() {
			p.failAt(p.pos, "expected newline or end of file, found %s", p.describe(p.pos))
		}
	}
}

type keySeg struct {
	name      string
	off       int
	line, col int
}

func isBare(c byte) bool {
	return c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c >= '0' && c <= '9' || c == '_' || c == '-'
}

// key parses a possibly dotted key and the whitespace after it.
func (p *parser) key() []keySeg {
	var segs []keySeg
	for {
		start := p.pos
		var name string
		switch c := p.peek(); {
		case p.eof():
			p.failAt(p.pos, "expected key, found end of file")
		case isBare(c):
			for p.pos < len(p.data) && isBare(p.data[p.pos]) {
				p.pos++
			}
			name = string(p.data[start:p.pos])
		case p.hasPrefix(`"""`) || p.hasPrefix("'''"):
			p.failAt(p.pos, "multi-line strings cannot be keys")
		case c == '"':
			name = p.basicString()
		case c == '\'':
			name = p.literalString()
		default:
			p.failAt(p.pos, "expected key, found %s", p.describe(p.pos))
		}
		line, col := p.position(start)
		segs = append(segs, keySeg{name: name, off: start, line: line, col: col})
		p.skipWS()
		if p.peek() != '.' {
			return segs
		}
		p.pos++
		p.skipWS()
	}
}

func (p *parser) header() {
	p.pos++ // [
	aot := p.peek() == '['
	if aot {
		p.pos++
	}
	p.skipWS()
	segs := p.key()
	if p.peek() != ']' {
		p.headerClose(aot)
	}
	p.pos++
	if aot {
		if p.peek() != ']' {
			p.headerClose(aot)
		}
		p.pos++
	}

	t := p.root
	for _, k := range segs[:len(segs)-1] {
		kv := t.Get(k.name)
		if kv == nil {
			nt := newTable(stateImplicit)
			t.add(&KeyValue{Key: k.name, Line: k.line, Col: k.col,
				Value: &Value{Kind: KindTable, Line: k.line, Col: k.col, Table: nt}})
			t = nt
			continue
		}
		v := kv.Value
		switch {
		case v.Kind == KindTable && v.Table.state == stateInline:
			p.failAt(k.off, "cannot extend inline table %s", quote(k.name))
		case v.Kind == KindTable:
			t = v.Table
		case v.Kind == KindArray && v.Array.tables:
			t = v.Array.Values[len(v.Array.Values)-1].Table
		default:
			p.failAt(k.off, "key %s is not a table", quote(k.name))
		}
	}
	k := segs[len(segs)-1]
	kv := t.Get(k.name)
	if !aot {
		switch {
		case kv == nil:
			nt := newTable(stateExplicit)
			t.add(&KeyValue{Key: k.name, Line: k.line, Col: k.col,
				Value: &Value{Kind: KindTable, Line: k.line, Col: k.col, Table: nt}})
			p.cur = nt
		case kv.Value.Kind == KindTable && kv.Value.Table.state == stateImplicit:
			kv.Value.Table.state = stateExplicit
			p.cur = kv.Value.Table
		case kv.Value.Kind == KindTable:
			p.failAt(k.off, "table %s is already defined", quote(k.name))
		case kv.Value.Kind == KindArray && kv.Value.Array.tables:
			p.failAt(k.off, "table %s is already defined as an array of tables", quote(k.name))
		default:
			p.failAt(k.off, "key %s is already defined", quote(k.name))
		}
		return
	}
	elem := &Value{Kind: KindTable, Line: k.line, Col: k.col, Table: newTable(stateExplicit)}
	switch {
	case kv == nil:
		arr := &Array{Values: []*Value{elem}, tables: true}
		t.add(&KeyValue{Key: k.name, Line: k.line, Col: k.col,
			Value: &Value{Kind: KindArray, Line: k.line, Col: k.col, Array: arr}})
	case kv.Value.Kind == KindArray && kv.Value.Array.tables:
		kv.Value.Array.Values = append(kv.Value.Array.Values, elem)
	case kv.Value.Kind == KindArray:
		p.failAt(k.off, "cannot append to static array %s", quote(k.name))
	case kv.Value.Kind == KindTable:
		p.failAt(k.off, "key %s is already defined as a table", quote(k.name))
	default:
		p.failAt(k.off, "key %s is already defined", quote(k.name))
	}
	p.cur = elem.Table
}

func (p *parser) headerClose(aot bool) {
	if aot {
		p.failAt(p.pos, "expected ']]' at end of array of tables header, found %s", p.describe(p.pos))
	}
	p.failAt(p.pos, "expected ']' at end of table header, found %s", p.describe(p.pos))
}

// keyval parses key = value into t; depth is the nesting depth of t's
// enclosing inline table (0 outside inline tables).
func (p *parser) keyval(t *Table, depth int) {
	segs := p.key()
	if p.peek() != '=' {
		p.failAt(p.pos, "expected '=' after key, found %s", p.describe(p.pos))
	}
	p.pos++
	p.skipWS()
	v := p.value(depth)
	for _, k := range segs[:len(segs)-1] {
		kv := t.Get(k.name)
		if kv == nil {
			nt := newTable(stateDotted)
			t.add(&KeyValue{Key: k.name, Line: k.line, Col: k.col,
				Value: &Value{Kind: KindTable, Line: k.line, Col: k.col, Table: nt}})
			t = nt
			continue
		}
		switch {
		case kv.Value.Kind != KindTable:
			p.failAt(k.off, "key %s is not a table", quote(k.name))
		case kv.Value.Table.state == stateInline:
			p.failAt(k.off, "cannot extend inline table %s", quote(k.name))
		case kv.Value.Table.state != stateDotted:
			p.failAt(k.off, "cannot extend table %s with dotted keys", quote(k.name))
		}
		t = kv.Value.Table
	}
	k := segs[len(segs)-1]
	if t.Get(k.name) != nil {
		p.failAt(k.off, "duplicate key %s", quote(k.name))
	}
	t.add(&KeyValue{Key: k.name, Line: k.line, Col: k.col, Value: v})
}

// value parses a value; depth is the nesting depth of its container.
func (p *parser) value(depth int) *Value {
	start := p.pos
	line, col := p.position(start)
	v := &Value{Line: line, Col: col}
	switch p.peek() {
	case '"':
		v.Kind, v.Str = KindString, p.basicString()
	case '\'':
		v.Kind, v.Str = KindString, p.literalString()
	case '[':
		if depth+1 > MaxDepth {
			p.failAt(start, "maximum nesting depth of %d exceeded", MaxDepth)
		}
		v.Kind, v.Array = KindArray, p.array(depth+1)
	case '{':
		if depth+1 > MaxDepth {
			p.failAt(start, "maximum nesting depth of %d exceeded", MaxDepth)
		}
		v.Kind, v.Table = KindTable, p.inlineTable(depth+1)
	default:
		p.scalar(v)
	}
	return v
}

func (p *parser) array(depth int) *Array {
	p.pos++
	a := &Array{}
	for {
		p.skipWCN()
		if p.peek() == ']' {
			p.pos++
			return a
		}
		a.Values = append(a.Values, p.value(depth))
		p.skipWCN()
		switch p.peek() {
		case ',':
			p.pos++
		case ']':
			p.pos++
			return a
		default:
			p.failAt(p.pos, "expected ',' or ']' in array, found %s", p.describe(p.pos))
		}
	}
}

func (p *parser) inlineTable(depth int) *Table {
	p.pos++
	t := newTable(stateInline)
	for {
		p.skipWCN()
		if p.peek() == '}' {
			p.pos++
			return t
		}
		p.keyval(t, depth)
		p.skipWCN()
		switch p.peek() {
		case ',':
			p.pos++
		case '}':
			p.pos++
			return t
		default:
			p.failAt(p.pos, "expected ',' or '}' in inline table, found %s", p.describe(p.pos))
		}
	}
}

func (p *parser) hasPrefix(s string) bool {
	return bytes.HasPrefix(p.data[p.pos:], []byte(s))
}

// basicString parses a basic or multi-line basic string at '"'.
func (p *parser) basicString() string {
	if p.hasPrefix(`"""`) {
		return p.multiline('"')
	}
	p.pos++
	var b strings.Builder
	for {
		if p.eof() {
			p.failAt(p.pos, "unterminated string")
		}
		switch c := p.data[p.pos]; c {
		case '"':
			p.pos++
			return b.String()
		case '\n', '\r':
			p.failAt(p.pos, "unterminated string")
		case '\\':
			p.escape(&b)
		default:
			b.WriteByte(c)
			p.pos++
		}
	}
}

// literalString parses a literal or multi-line literal string at '\”.
func (p *parser) literalString() string {
	if p.hasPrefix(`'''`) {
		return p.multiline('\'')
	}
	p.pos++
	start := p.pos
	for {
		if p.eof() {
			p.failAt(p.pos, "unterminated string")
		}
		switch p.data[p.pos] {
		case '\'':
			s := string(p.data[start:p.pos])
			p.pos++
			return s
		case '\n', '\r':
			p.failAt(p.pos, "unterminated string")
		}
		p.pos++
	}
}

// multiline parses a multi-line string delimited by three q characters;
// CRLF in the body becomes LF.
func (p *parser) multiline(q byte) string {
	p.pos += 3
	p.skipNewline()
	var b strings.Builder
	for {
		if p.eof() {
			p.failAt(p.pos, "unterminated multi-line string")
		}
		c := p.data[p.pos]
		switch {
		case c == q:
			n := 0
			for p.pos+n < len(p.data) && p.data[p.pos+n] == q {
				n++
			}
			if n < 3 {
				b.WriteString(strings.Repeat(string(q), n))
				p.pos += n
				continue
			}
			if n > 5 {
				p.failAt(p.pos, "too many quotes at end of multi-line string")
			}
			b.WriteString(strings.Repeat(string(q), n-3))
			p.pos += n
			return b.String()
		case c == '\r':
			b.WriteByte('\n')
			p.pos += 2
		case c == '\\' && q == '"':
			if !p.lineEndingBackslash() {
				p.escape(&b)
			}
		default:
			b.WriteByte(c)
			p.pos++
		}
	}
}

// lineEndingBackslash consumes a backslash followed by optional spaces
// or tabs, a newline, and all whitespace and newlines after it.
func (p *parser) lineEndingBackslash() bool {
	i := p.pos + 1
	for i < len(p.data) && (p.data[i] == ' ' || p.data[i] == '\t') {
		i++
	}
	if i >= len(p.data) || (p.data[i] != '\n' && p.data[i] != '\r') {
		return false
	}
	p.pos = i
	for p.pos < len(p.data) {
		switch p.data[p.pos] {
		case ' ', '\t', '\n', '\r':
			p.pos++
		default:
			return true
		}
	}
	return true
}

func isHex(c byte) bool {
	return c >= '0' && c <= '9' || c >= 'a' && c <= 'f' || c >= 'A' && c <= 'F'
}

// escape decodes the escape sequence at the backslash at p.pos.
func (p *parser) escape(b *strings.Builder) {
	start := p.pos
	if start+1 >= len(p.data) {
		p.failAt(start, "invalid escape sequence: backslash followed by end of file")
	}
	c := p.data[start+1]
	r := simpleEscape(c)
	if r != 0 {
		b.WriteByte(r)
		p.pos += 2
		return
	}
	var n int
	var form string
	switch c {
	case 'x':
		n, form = 2, `\xHH`
	case 'u':
		n, form = 4, `\uHHHH`
	case 'U':
		n, form = 8, `\UHHHHHHHH`
	default:
		e, _ := utf8.DecodeRune(p.data[start+1:])
		if e > ' ' {
			p.failAt(start, "invalid escape sequence \\%c", e)
		}
		p.failAt(start, "invalid escape sequence: backslash followed by %s", p.describe(start+1))
	}
	var u uint32
	for i := range n {
		j := start + 2 + i
		if j >= len(p.data) || !isHex(p.data[j]) {
			p.failAt(start, "%s escape needs %d hex digits", form, n)
		}
		d, _ := strconv.ParseUint(string(p.data[j:j+1]), 16, 8)
		u = u<<4 | uint32(d)
	}
	if u > utf8.MaxRune || (u >= 0xd800 && u <= 0xdfff) {
		p.failAt(start, "%s is not a Unicode scalar value", p.data[start:start+2+n])
	}
	b.WriteRune(rune(u))
	p.pos = start + 2 + n
}

// simpleEscape maps the character after a backslash to its value, or 0.
func simpleEscape(c byte) byte {
	switch c {
	case 'b':
		return '\b'
	case 't':
		return '\t'
	case 'n':
		return '\n'
	case 'f':
		return '\f'
	case 'r':
		return '\r'
	case 'e':
		return 0x1b
	case '"', '\\':
		return c
	}
	return 0
}

func isTokenChar(c byte) bool {
	return isBare(c) || c == '+' || c == '.' || c == ':'
}

func isDigit(c byte) bool { return c >= '0' && c <= '9' }

func allDigits(s string) bool {
	for i := range len(s) {
		if !isDigit(s[i]) {
			return false
		}
	}
	return true
}

func isDateShape(s string) bool {
	return len(s) == 10 && allDigits(s[0:4]) && s[4] == '-' && allDigits(s[5:7]) && s[7] == '-' && allDigits(s[8:10])
}

// scalar parses a boolean, number or date/time into v.
func (p *parser) scalar(v *Value) {
	start := p.pos
	for p.pos < len(p.data) && isTokenChar(p.data[p.pos]) {
		p.pos++
	}
	if p.pos == start {
		p.failAt(start, "expected value, found %s", p.describe(start))
	}
	tok := string(p.data[start:p.pos])
	d := p.data
	i := p.pos
	if isDateShape(tok) && i+3 < len(d) && d[i] == ' ' && isDigit(d[i+1]) && isDigit(d[i+2]) && d[i+3] == ':' {
		p.pos++
		for p.pos < len(p.data) && isTokenChar(p.data[p.pos]) {
			p.pos++
		}
		tok = string(p.data[start:p.pos])
	}
	switch tok {
	case "true", "false":
		v.Kind, v.Bool = KindBool, tok == "true"
		return
	case "inf", "+inf":
		v.Kind, v.Float = KindFloat, math.Inf(1)
		return
	case "-inf":
		v.Kind, v.Float = KindFloat, math.Inf(-1)
		return
	case "nan", "+nan", "-nan":
		v.Kind, v.Float = KindFloat, math.NaN()
		return
	}
	if len(tok) >= 5 && allDigits(tok[:4]) && tok[4] == '-' || len(tok) >= 3 && allDigits(tok[:2]) && tok[2] == ':' {
		k, dt, ok := parseDateTime(tok)
		if !ok {
			p.failAt(start, "invalid date-time %q", tok)
		}
		v.Kind, v.Time = k, dt
		return
	}
	body := strings.TrimLeft(tok, "+-")
	if len(tok)-len(body) > 1 || body == "" || !isDigit(body[0]) {
		p.failAt(start, "invalid value %q", tok)
	}
	if len(body) >= 2 && body[0] == '0' && (body[1] == 'x' || body[1] == 'o' || body[1] == 'b') {
		base, digit := 16, isHex
		switch body[1] {
		case 'o':
			base, digit = 8, func(c byte) bool { return c >= '0' && c <= '7' }
		case 'b':
			base, digit = 2, func(c byte) bool { return c == '0' || c == '1' }
		}
		if len(body) != len(tok) || !underscored(body[2:], digit) {
			p.failAt(start, "invalid integer %q", tok)
		}
		n, err := strconv.ParseInt(strings.ReplaceAll(body[2:], "_", ""), base, 64)
		if err != nil {
			p.failAt(start, "integer %q out of range", tok)
		}
		v.Kind, v.Int = KindInteger, n
		return
	}
	if strings.ContainsAny(body, ".eE") {
		if !validFloat(body) {
			p.failAt(start, "invalid float %q", tok)
		}
		f, err := strconv.ParseFloat(strings.ReplaceAll(tok, "_", ""), 64)
		if err != nil {
			p.failAt(start, "float %q out of range", tok)
		}
		v.Kind, v.Float = KindFloat, f
		return
	}
	if !validDecimal(body) {
		p.failAt(start, "invalid integer %q", tok)
	}
	n, err := strconv.ParseInt(strings.ReplaceAll(tok, "_", ""), 10, 64)
	if err != nil {
		p.failAt(start, "integer %q out of range", tok)
	}
	v.Kind, v.Int = KindInteger, n
}

// underscored reports whether s is one or more digits with single
// underscores only between digits.
func underscored(s string, digit func(byte) bool) bool {
	if s == "" || !digit(s[0]) || !digit(s[len(s)-1]) {
		return false
	}
	for i := range len(s) {
		if s[i] == '_' {
			if !digit(s[i+1]) || !digit(s[i-1]) {
				return false
			}
			continue
		}
		if !digit(s[i]) {
			return false
		}
	}
	return true
}

// validDecimal checks an unsigned decimal integer without leading zeros.
func validDecimal(s string) bool {
	if s == "0" {
		return true
	}
	return s != "" && s[0] != '0' && underscored(s, isDigit)
}

// validFloat checks an unsigned float with a fraction and/or exponent.
func validFloat(s string) bool {
	mant, exp := s, ""
	e := strings.IndexAny(s, "eE")
	if e >= 0 {
		mant, exp = s[:e], s[e+1:]
		if exp != "" && (exp[0] == '+' || exp[0] == '-') {
			exp = exp[1:]
		}
		if !underscored(exp, isDigit) {
			return false
		}
	}
	intPart, frac, hasFrac := strings.Cut(mant, ".")
	if !validDecimal(intPart) {
		return false
	}
	if hasFrac && !underscored(frac, isDigit) {
		return false
	}
	return hasFrac || e >= 0
}

func num2(s string, i int) (int, bool) {
	if i+2 > len(s) || !isDigit(s[i]) || !isDigit(s[i+1]) {
		return 0, false
	}
	return int(s[i]-'0')*10 + int(s[i+1]-'0'), true
}

func daysIn(year, month int) int {
	switch month {
	case 2:
		if year%4 == 0 && (year%100 != 0 || year%400 == 0) {
			return 29
		}
		return 28
	case 4, 6, 9, 11:
		return 30
	}
	return 31
}

// parseDateTime parses the four date/time forms; ok is false on any
// syntax or range error.
func parseDateTime(s string) (Kind, DateTime, bool) {
	var d DateTime
	i := 0
	hasDate := len(s) >= 5 && s[4] == '-'
	if hasDate {
		if len(s) < 10 || !isDateShape(s[:10]) {
			return 0, d, false
		}
		d.Year, _ = strconv.Atoi(s[:4])
		d.Month, _ = num2(s, 5)
		d.Day, _ = num2(s, 8)
		if d.Month < 1 || d.Month > 12 || d.Day < 1 || d.Day > daysIn(d.Year, d.Month) {
			return 0, d, false
		}
		if len(s) == 10 {
			return KindDateLocal, d, true
		}
		if s[10] != 'T' && s[10] != 't' && s[10] != ' ' {
			return 0, d, false
		}
		i = 11
	}
	var ok bool
	d.Hour, ok = num2(s, i)
	if !ok || i+2 >= len(s) || s[i+2] != ':' {
		return 0, d, false
	}
	d.Minute, ok = num2(s, i+3)
	if !ok || d.Hour > 23 || d.Minute > 59 {
		return 0, d, false
	}
	i += 5
	if i < len(s) && s[i] == ':' {
		d.Second, ok = num2(s, i+1)
		if !ok || d.Second > 60 {
			return 0, d, false
		}
		i += 3
		if i < len(s) && s[i] == '.' {
			j := i + 1
			for j < len(s) && isDigit(s[j]) {
				j++
			}
			if j == i+1 {
				return 0, d, false
			}
			d.Frac = s[i+1 : min(j, i+10)]
			i = j
		}
	}
	if !hasDate {
		return KindTimeLocal, d, i == len(s)
	}
	if i == len(s) {
		return KindDatetimeLocal, d, true
	}
	switch s[i] {
	case 'Z', 'z':
		d.Zone = 'Z'
		return KindDatetime, d, i+1 == len(s)
	case '+', '-':
		d.Zone = s[i]
		h, ok1 := num2(s, i+1)
		m, ok2 := num2(s, i+4)
		if !ok1 || !ok2 || s[i+3] != ':' || i+6 != len(s) || h > 23 || m > 59 {
			return 0, d, false
		}
		d.OffsetMinutes = h*60 + m
		return KindDatetime, d, true
	}
	return 0, d, false
}
