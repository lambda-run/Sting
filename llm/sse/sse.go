// Package sse parses text/event-stream (WHATWG HTML "Server-sent events",
// section 9.2.6 "Interpreting an event stream"): event, data, id and retry
// fields, multi-line data joined with "\n", CRLF/LF/CR line endings, comment
// lines, a single optional space after the colon, and an optional UTF-8 BOM.
// Line and event sizes are bounded.
package sse

import (
	"bufio"
	"bytes"
	"errors"
	"io"
	"strconv"
)

// Default bounds. Anthropic and OpenAI put one JSON object per data line;
// response.completed and output_item.done repeat whole outputs, so the event
// bound is generous but finite.
const (
	DefaultMaxLine  = 4 << 20
	DefaultMaxEvent = 8 << 20
)

// ErrTooLarge reports a line or event over the configured bound.
var ErrTooLarge = errors.New("sse: line or event too large")

// Event is one dispatched event. Data and Type are valid until the next
// call to Next.
type Event struct {
	Type  string // "" means "message"
	Data  []byte
	ID    string
	Retry int // milliseconds; 0 when absent
}

// Reader yields events from a stream.
type Reader struct {
	br       *bufio.Reader
	MaxLine  int
	MaxEvent int
	line     []byte
	data     []byte
	typ      []byte
	lastID   string
	started  bool
	pendCR   bool // previous line ended in a bare CR; skip a following LF
	hasData  bool
	retry    int
	eventBuf Event
}

// NewReader wraps r with a 32 KiB read buffer.
func NewReader(r io.Reader) *Reader {
	return &Reader{br: bufio.NewReaderSize(r, 32<<10), MaxLine: DefaultMaxLine, MaxEvent: DefaultMaxEvent}
}

// readLine returns the next line without its terminator, or io.EOF.
func (r *Reader) readLine() ([]byte, error) {
	r.line = r.line[:0]
	for {
		b, err := r.br.ReadByte()
		if err != nil {
			if err == io.EOF && len(r.line) > 0 {
				// A final unterminated line is discarded by the spec
				// algorithm (only complete lines are processed).
				return nil, io.EOF
			}
			return nil, err
		}
		if r.pendCR {
			r.pendCR = false
			if b == '\n' {
				continue
			}
		}
		if b == '\n' {
			return r.line, nil
		}
		if b == '\r' {
			r.pendCR = true
			return r.line, nil
		}
		// Fast path: copy the run up to the next terminator.
		r.line = append(r.line, b)
		buf, _ := r.br.Peek(r.br.Buffered())
		i := bytes.IndexAny(buf, "\r\n")
		if i < 0 {
			i = len(buf)
		}
		r.line = append(r.line, buf[:i]...)
		r.br.Discard(i)
		if len(r.line) > r.MaxLine {
			return nil, ErrTooLarge
		}
	}
}

// Next returns the next event, io.EOF at a clean end of stream, or an error.
func (r *Reader) Next() (*Event, error) {
	r.data = r.data[:0]
	r.typ = r.typ[:0]
	r.hasData = false
	r.retry = 0
	for {
		line, err := r.readLine()
		if err != nil {
			return nil, err
		}
		if !r.started {
			r.started = true
			line = bytes.TrimPrefix(line, []byte("\xEF\xBB\xBF"))
		}
		if len(line) == 0 {
			if !r.hasData || len(r.data) == 0 {
				r.hasData = false
				r.data = r.data[:0]
				r.typ = r.typ[:0]
				r.retry = 0
				continue
			}
			ev := &r.eventBuf
			ev.Type = string(r.typ)
			ev.Data = r.data
			ev.ID = r.lastID
			ev.Retry = r.retry
			return ev, nil
		}
		if line[0] == ':' {
			continue
		}
		field := line
		var value []byte
		colon := bytes.IndexByte(line, ':')
		if colon >= 0 {
			field = line[:colon]
			value = line[colon+1:]
			if len(value) > 0 && value[0] == ' ' {
				value = value[1:]
			}
		}
		switch string(field) {
		case "event":
			r.typ = append(r.typ[:0], value...)
		case "data":
			if r.hasData {
				r.data = append(r.data, '\n')
			}
			r.data = append(r.data, value...)
			r.hasData = true
			if len(r.data) > r.MaxEvent {
				return nil, ErrTooLarge
			}
		case "id":
			if bytes.IndexByte(value, 0) < 0 {
				r.lastID = string(value)
			}
		case "retry":
			n, err := strconv.Atoi(string(value))
			if err == nil && n >= 0 {
				r.retry = n
			}
		}
	}
}
