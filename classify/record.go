package classify

import (
	"bytes"
	"encoding/base64"
	"encoding/json"
	"strconv"
	"strings"
	"unicode/utf8"

	"mvdan.cc/sh/v3/syntax"
	"mvdan.cc/sh/v3/syntax/typedjson"
)

// RecordOptions selects the optional keys of an AST record
// (spec/vectors/bash/README.md).
type RecordOptions struct {
	Src       bool // lead with "src" (or "src_base64" for non-UTF-8 input)
	Recovered bool // on error, add "recovered" and "recovered_error"
}

// AppendRecord appends the AST record of src (one JSON object, no newline)
// to dst and reports whether src parsed. It is the byte-exact oracle the C
// parser port reproduces.
func AppendRecord(dst []byte, src string, opt RecordOptions) ([]byte, bool) {
	b := bytes.NewBuffer(dst)
	b.WriteByte('{')
	if opt.Src {
		if utf8.ValidString(src) {
			b.WriteString(`"src":`)
			writeJSONString(b, src)
		} else {
			b.WriteString(`"src_base64":"`)
			b.WriteString(base64.StdEncoding.EncodeToString([]byte(src)))
			b.WriteByte('"')
		}
		b.WriteByte(',')
	}
	f, err := Parse(src)
	if err == nil {
		b.WriteString(`"ok":true,"ast":`)
		writeAST(b, f)
		b.WriteByte('}')
		return b.Bytes(), true
	}
	b.WriteString(`"ok":false,`)
	writeErrorFields(b, err)
	if opt.Recovered {
		rf, rerr := ParseRecover(src)
		b.WriteString(`,"recovered":`)
		writeAST(b, rf)
		b.WriteString(`,"recovered_error":`)
		if rerr == nil {
			b.WriteString("null")
		} else {
			b.WriteByte('{')
			writeErrorFields(b, rerr)
			b.WriteByte('}')
		}
	}
	b.WriteByte('}')
	return b.Bytes(), false
}

// writeErrorFields writes "incomplete","line","col","msg" for a parse error.
func writeErrorFields(b *bytes.Buffer, err error) {
	pos, msg, incomplete := errorParts(err)
	b.WriteString(`"incomplete":`)
	b.WriteString(strconv.FormatBool(incomplete))
	b.WriteString(`,"line":`)
	b.WriteString(strconv.FormatUint(uint64(pos.Line()), 10))
	b.WriteString(`,"col":`)
	b.WriteString(strconv.FormatUint(uint64(pos.Col()), 10))
	b.WriteString(`,"msg":`)
	writeJSONString(b, msg)
}

// errorParts splits a parser error into its position, its message without
// the "line:col: " prefix, and the raw Incomplete flag.
func errorParts(err error) (syntax.Pos, string, bool) {
	switch e := err.(type) {
	case syntax.ParseError:
		return e.Pos, e.Text, e.Incomplete
	case syntax.LangError:
		e.Filename = ""
		return e.Pos, strings.TrimPrefix(e.Error(), e.Pos.String()+": "), false
	}
	return syntax.Pos{}, err.Error(), false
}

func writeAST(b *bytes.Buffer, f *syntax.File) {
	// typedjson: compact, HTML escaping off, trailing newline from
	// json.Encoder (syntax/typedjson/json.go:42-55).
	err := typedjson.Encode(b, f)
	if err != nil {
		panic("typedjson: " + err.Error()) // only fails on writer errors; bytes.Buffer has none
	}
	b.Truncate(b.Len() - 1)
}

func writeJSONString(b *bytes.Buffer, s string) {
	enc := json.NewEncoder(b)
	enc.SetEscapeHTML(false)
	err := enc.Encode(s)
	if err != nil {
		panic("json: " + err.Error()) // strings always encode
	}
	b.Truncate(b.Len() - 1)
}
