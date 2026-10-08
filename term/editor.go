package term

import (
	"strconv"
	"strings"
	"unicode"
	"unicode/utf8"
)

// EventKind is what a key did to the editor.
type EventKind uint8

const (
	EvNone      EventKind = iota // buffer or cursor changed (redraw)
	EvSubmit                     // Enter: Text is the whole buffer
	EvSubmitLLM                  // Alt-Enter: submit with Force llm
	EvCancel                     // Ctrl-C: buffer cleared
	EvEOF                        // Ctrl-D on an empty buffer
	EvClear                      // Ctrl-L: clear the screen
	EvUnhandled                  // not an editing key (hotkeys etc.)
)

// Event is the result of Editor.Key.
type Event struct {
	Kind EventKind
	Text string
}

const killRingSize = 8

// Editor is Sting's line editor (spec/protocol.md §4): emacs keys, history
// with Ctrl-R search, a kill ring and a multi-line buffer. It does not
// classify: the caller submits, and on route "more" calls Newline to keep
// the buffer and continue on a "> " line.
type Editor struct {
	buf  []rune
	pos  int
	hist *History

	hidx  int    // history browse index; hist.Len() = the live line
	saved []rune // live line while browsing

	kills    [][]rune
	lastKill int // 0 none, 1 forward kill, -1 backward kill (append direction)
	yankAt   int // start of the last yank (for Alt-Y), -1 when last key was no yank
	yankIdx  int

	search *search

	// display state of the last Render
	rows      int   // rows drawn
	curRow    int   // cursor row relative to the first row
	rowStarts []int // byte offset of each rendered row in Render's output (reused)
}

type search struct {
	query []rune
	match int // history index of the current match, -1 none
	fail  bool
	orig  []rune
	opos  int
}

// memoryHistory is how many entries a nil History keeps (`sting attach`,
// which has no history file).
const memoryHistory = 1000

// NewEditor returns an editor using h (nil = in-memory history).
func NewEditor(h *History) *Editor {
	if h == nil {
		h = &History{max: memoryHistory}
	}
	return &Editor{hist: h, hidx: h.Len(), yankAt: -1}
}

// Text returns the buffer.
func (e *Editor) Text() string { return string(e.buf) }

// Cursor returns the cursor position in runes.
func (e *Editor) Cursor() int { return e.pos }

// Searching reports whether Ctrl-R search is active.
func (e *Editor) Searching() bool { return e.search != nil }

// History returns the editor's history.
func (e *Editor) History() *History { return e.hist }

// SetText replaces the buffer and puts the cursor at its end.
func (e *Editor) SetText(s string) {
	e.buf = []rune(s)
	e.pos = len(e.buf)
}

// Newline inserts a line break at the end (route "more").
func (e *Editor) Newline() {
	e.pos = len(e.buf)
	e.insert([]rune{'\n'})
}

// Accept records the submitted text in history and clears the buffer.
func (e *Editor) Accept(text string) error {
	err := e.hist.Add(text)
	e.Reset()
	return err
}

// Reset clears the buffer and leaves history browsing.
func (e *Editor) Reset() {
	e.buf = e.buf[:0]
	e.pos = 0
	e.hidx = e.hist.Len()
	e.saved = nil
	e.search = nil
	e.lastKill = 0
	e.yankAt = -1
}

// Key applies one key.
func (e *Editor) Key(k Key) Event {
	if e.search != nil {
		ev, done := e.searchKey(k)
		if done {
			return ev
		}
	}
	kill := e.lastKill
	e.lastKill = 0
	yank := e.yankAt
	e.yankAt = -1
	if k.Code == KeyRune && k.Mod == 0 {
		e.insert([]rune{k.Rune})
		return Event{}
	}
	if k.Code == KeyRune && k.Mod == ModCtrl {
		switch k.Rune {
		case 'a':
			e.pos = e.lineStart(e.pos)
		case 'e':
			e.pos = e.lineEnd(e.pos)
		case 'b':
			e.pos = max(e.pos-1, 0)
		case 'f':
			e.pos = min(e.pos+1, len(e.buf))
		case 'd':
			if len(e.buf) == 0 {
				return Event{Kind: EvEOF}
			}
			e.deleteRange(e.pos, min(e.pos+1, len(e.buf)))
		case 'k':
			end := e.lineEnd(e.pos)
			if end == e.pos && end < len(e.buf) {
				end++ // at a line end Ctrl-K joins the next line
			}
			e.killRange(e.pos, end, kill, 1)
		case 'u':
			e.killRange(e.lineStart(e.pos), e.pos, kill, -1)
		case 'w':
			e.killRange(e.wordStart(e.pos, unicode.IsSpace), e.pos, kill, -1)
		case 'y':
			e.yank()
		case 'c':
			e.Reset()
			return Event{Kind: EvCancel}
		case 'l':
			return Event{Kind: EvClear}
		case 'p':
			e.histMove(-1)
		case 'n':
			e.histMove(1)
		case 'r':
			e.search = &search{match: -1, orig: append([]rune(nil), e.buf...), opos: e.pos}
		case 't':
			e.transpose()
		default:
			return Event{Kind: EvUnhandled}
		}
		return Event{}
	}
	if k.Code == KeyRune && k.Mod == ModAlt {
		switch k.Rune {
		case 'b':
			e.pos = e.wordStart(e.pos, notWord)
		case 'f':
			e.pos = e.wordEnd(e.pos)
		case 'd':
			e.killRange(e.pos, e.wordEnd(e.pos), kill, 1)
		case 'y':
			if yank < 0 || len(e.kills) == 0 {
				return Event{}
			}
			e.yankPop(yank)
		default:
			return Event{Kind: EvUnhandled}
		}
		return Event{}
	}
	switch k.Code {
	case KeyEnter:
		if k.Mod&ModAlt != 0 {
			return Event{Kind: EvSubmitLLM, Text: e.Text()}
		}
		return Event{Kind: EvSubmit, Text: e.Text()}
	case KeyBackspace:
		if k.Mod&ModAlt != 0 {
			e.killRange(e.wordStart(e.pos, notWord), e.pos, kill, -1)
			return Event{}
		}
		e.deleteRange(max(e.pos-1, 0), e.pos)
	case KeyDelete:
		e.deleteRange(e.pos, min(e.pos+1, len(e.buf)))
	case KeyLeft:
		if k.Mod&(ModCtrl|ModAlt) != 0 {
			e.pos = e.wordStart(e.pos, notWord)
		} else {
			e.pos = max(e.pos-1, 0)
		}
	case KeyRight:
		if k.Mod&(ModCtrl|ModAlt) != 0 {
			e.pos = e.wordEnd(e.pos)
		} else {
			e.pos = min(e.pos+1, len(e.buf))
		}
	case KeyHome:
		e.pos = e.lineStart(e.pos)
	case KeyEnd:
		e.pos = e.lineEnd(e.pos)
	case KeyUp:
		if e.lineStart(e.pos) > 0 {
			e.vertical(-1)
		} else {
			e.histMove(-1)
		}
	case KeyDown:
		if e.lineEnd(e.pos) < len(e.buf) {
			e.vertical(1)
		} else {
			e.histMove(1)
		}
	case KeyPaste:
		e.insert([]rune(normalizePaste(k.Text)))
	default:
		return Event{Kind: EvUnhandled}
	}
	return Event{}
}

func normalizePaste(s string) string {
	s = strings.ReplaceAll(s, "\r\n", "\n")
	return strings.ReplaceAll(s, "\r", "\n")
}

// notWord: word characters are ASCII letters/digits and any non-ASCII rune.
func notWord(r rune) bool {
	return r < utf8.RuneSelf && !unicode.IsLetter(r) && !unicode.IsDigit(r)
}

func (e *Editor) insert(rs []rune) {
	if e.pos == len(e.buf) {
		e.buf = append(e.buf, rs...)
	} else {
		tail := append([]rune(nil), e.buf[e.pos:]...)
		e.buf = append(append(e.buf[:e.pos], rs...), tail...)
	}
	e.pos += len(rs)
}

func (e *Editor) deleteRange(a, b int) {
	if a >= b {
		return
	}
	e.buf = append(e.buf[:a], e.buf[b:]...)
	e.pos = a
}

func (e *Editor) lineStart(p int) int {
	for p > 0 && e.buf[p-1] != '\n' {
		p--
	}
	return p
}

func (e *Editor) lineEnd(p int) int {
	for p < len(e.buf) && e.buf[p] != '\n' {
		p++
	}
	return p
}

// wordStart moves left over separators then over a word (sep defines
// separators: whitespace for Ctrl-W, non-alphanumerics for Alt-B).
func (e *Editor) wordStart(p int, sep func(rune) bool) int {
	for p > 0 && sep(e.buf[p-1]) {
		p--
	}
	for p > 0 && !sep(e.buf[p-1]) {
		p--
	}
	return p
}

func (e *Editor) wordEnd(p int) int {
	for p < len(e.buf) && notWord(e.buf[p]) {
		p++
	}
	for p < len(e.buf) && !notWord(e.buf[p]) {
		p++
	}
	return p
}

func (e *Editor) vertical(dir int) {
	col := e.pos - e.lineStart(e.pos)
	var start int
	if dir < 0 {
		start = e.lineStart(e.lineStart(e.pos) - 1)
	} else {
		start = e.lineEnd(e.pos) + 1
	}
	e.pos = min(start+col, e.lineEnd(start))
}

func (e *Editor) transpose() {
	if e.pos == 0 || len(e.buf) < 2 {
		return
	}
	if e.pos == len(e.buf) {
		e.pos--
	}
	e.buf[e.pos-1], e.buf[e.pos] = e.buf[e.pos], e.buf[e.pos-1]
	e.pos++
}

// killRange removes [a,b) into the kill ring; consecutive kills extend the
// newest entry (appended for forward kills, prepended for backward ones).
func (e *Editor) killRange(a, b, prev, dir int) {
	if a >= b {
		e.lastKill = dir
		return
	}
	text := append([]rune(nil), e.buf[a:b]...)
	switch {
	case prev != 0 && len(e.kills) > 0 && dir > 0:
		e.kills[0] = append(e.kills[0], text...)
	case prev != 0 && len(e.kills) > 0:
		e.kills[0] = append(text, e.kills[0]...)
	default:
		e.kills = append([][]rune{text}, e.kills...)
		if len(e.kills) > killRingSize {
			e.kills = e.kills[:killRingSize]
		}
	}
	e.deleteRange(a, b)
	e.lastKill = dir
}

func (e *Editor) yank() {
	if len(e.kills) == 0 {
		return
	}
	e.yankAt = e.pos
	e.yankIdx = 0
	e.insert(e.kills[0])
}

func (e *Editor) yankPop(at int) {
	prev := e.kills[e.yankIdx]
	e.deleteRange(at, at+len(prev))
	e.yankIdx = (e.yankIdx + 1) % len(e.kills)
	e.insert(e.kills[e.yankIdx])
	e.yankAt = at
}

func (e *Editor) histMove(dir int) {
	n := e.hist.Len()
	next := e.hidx + dir
	if next < 0 || next > n {
		return
	}
	if e.hidx == n {
		e.saved = append([]rune(nil), e.buf...)
	}
	e.hidx = next
	if next == n {
		e.buf = append(e.buf[:0], e.saved...)
	} else {
		e.buf = []rune(e.hist.At(next))
	}
	e.pos = len(e.buf)
}

// searchKey handles a key during Ctrl-R. done=false means the search was
// accepted and the key must be applied normally.
func (e *Editor) searchKey(k Key) (Event, bool) {
	s := e.search
	switch {
	case k.Code == KeyRune && k.Mod == 0:
		s.query = append(s.query, k.Rune)
		e.find(s.match, true)
		return Event{}, true
	case k.Code == KeyBackspace:
		if len(s.query) > 0 {
			s.query = s.query[:len(s.query)-1]
		}
		s.match = -1
		e.find(-1, true)
		return Event{}, true
	case k.Code == KeyRune && k.Mod == ModCtrl && k.Rune == 'r':
		e.find(s.match, false)
		return Event{}, true
	case k.Code == KeyRune && k.Mod == ModCtrl && k.Rune == 'g':
		e.buf = s.orig
		e.pos = s.opos
		e.search = nil
		return Event{}, true
	case k.Code == KeyRune && k.Mod == ModCtrl && k.Rune == 'c':
		e.Reset()
		return Event{Kind: EvCancel}, true
	case k.Code == KeyEnter && k.Mod == 0:
		e.search = nil
		return Event{Kind: EvSubmit, Text: e.Text()}, true
	}
	e.search = nil
	return Event{}, false
}

// find searches history backwards for the query, starting at from
// (inclusive when same is set; -1 = newest).
func (e *Editor) find(from int, same bool) {
	s := e.search
	q := string(s.query)
	start := e.hist.Len() - 1
	if from >= 0 {
		start = from
		if !same {
			start--
		}
	}
	cur := ""
	if !same && s.match >= 0 {
		cur = e.hist.At(s.match)
	}
	for i := start; i >= 0; i-- {
		h := e.hist.At(i)
		j := strings.Index(h, q)
		if j >= 0 && (same || h != cur) {
			s.match = i
			s.fail = false
			e.buf = []rune(h)
			e.pos = len([]rune(h[:j]))
			e.hidx = i
			return
		}
	}
	s.fail = q != ""
	if q == "" {
		e.buf = append(e.buf[:0], s.orig...)
		e.pos = s.opos
	}
}

// SearchPrompt is the prompt shown while Ctrl-R is active.
func (e *Editor) SearchPrompt() string {
	if e.search == nil {
		return ""
	}
	fail := ""
	if e.search.fail {
		fail = "failing "
	}
	return "(" + fail + "reverse-i-search)'" + string(e.search.query) + "': "
}

// ---- rendering ----

// ContPrompt prefixes continuation lines of a multi-line buffer
// (spec/classify.md "Continuation").
const ContPrompt = "> "

// Render appends the escape sequences that redraw the prompt and buffer
// in place to out. promptStyle/prompt are the SGR prefix and the visible
// text of the first-line prompt; cols is the terminal width.
//
// Rows are broken explicitly and the last column is never written, so the
// terminal never wraps on its own and the row count is exact even where
// its character widths differ from ours. The cursor is placed by
// reprinting its row up to the cursor, so the terminal computes the
// column itself.
func (e *Editor) Render(out []byte, promptStyle, prompt string, cols int) []byte {
	if cols < 2 {
		cols = 80
	}
	if e.search != nil {
		promptStyle, prompt = "", e.SearchPrompt()
	}
	out = e.toStart(out)
	e.rowStarts = append(e.rowStarts[:0], len(out))
	row, col := 0, 0
	var prev rune
	style := ""
	crow, curOff := -1, 0
	atCursor := false
	newRow := func() {
		out = append(out, "\x1b[K\r\n"...)
		row++
		col = 0
		prev = 0
		e.rowStarts = append(e.rowStarts, len(out))
	}
	put := func(r rune) {
		w := Width(prev, r)
		if col > 0 && col+Reserve(prev, r) > cols-1 {
			newRow()
			out = append(out, style...)
		}
		if atCursor {
			crow, curOff, atCursor = row, len(out), false
		}
		if r < 0x20 || r == 0x7f {
			out = append(out, '^', byte(r)^0x40)
		} else {
			out = appendRune(out, r)
		}
		col += w
		prev = r
	}
	style = promptStyle
	out = append(out, style...)
	for _, r := range prompt {
		put(r)
	}
	if style != "" {
		out = append(out, "\x1b[0m"...)
	}
	style = ""
	for i, r := range e.buf {
		atCursor = i == e.pos
		if r == '\n' {
			if atCursor {
				crow, curOff, atCursor = row, len(out), false
			}
			newRow()
			style = "\x1b[2m"
			out = append(out, style...)
			for _, p := range ContPrompt {
				put(p)
			}
			out = append(out, "\x1b[0m"...)
			style = ""
			continue
		}
		put(r)
	}
	if crow < 0 {
		crow, curOff = row, len(out)
	}
	out = append(out, "\x1b[K"...)
	// Clear rows left over from a taller previous render.
	for i := row + 1; i < e.rows; i++ {
		out = append(out, "\r\n\x1b[K"...)
	}
	end := max(row, e.rows-1)
	out = cursorUp(out, end-crow)
	out = append(out, '\r')
	out = append(out, out[e.rowStarts[crow]:curOff]...)
	out = append(out, "\x1b[0m"...)
	e.rows = row + 1
	e.curRow = crow
	return out
}

// toStart moves the cursor to column 0 of the first rendered row.
func (e *Editor) toStart(out []byte) []byte {
	out = cursorUp(out, e.curRow)
	return append(out, '\r')
}

// Erase removes the rendered prompt and buffer from the screen, leaving
// the cursor where the prompt started (for printing output above it).
func (e *Editor) Erase(out []byte) []byte {
	if e.rows == 0 {
		return out
	}
	out = e.toStart(out)
	out = append(out, "\x1b[K"...)
	for i := 1; i < e.rows; i++ {
		out = append(out, "\r\n\x1b[K"...)
	}
	out = cursorUp(out, e.rows-1)
	e.rows, e.curRow = 0, 0
	return out
}

// Finish moves below the rendered buffer and forgets it, so the next
// Render starts a fresh prompt (after a submit).
func (e *Editor) Finish(out []byte) []byte {
	if e.rows == 0 {
		return out
	}
	for i := e.curRow; i < e.rows-1; i++ {
		out = append(out, "\r\n"...)
	}
	out = append(out, "\r\n"...)
	e.rows, e.curRow = 0, 0
	return out
}

// Forget drops the display state without drawing (the screen was cleared
// or overwritten by someone else).
func (e *Editor) Forget() { e.rows, e.curRow = 0, 0 }

func cursorUp(out []byte, n int) []byte {
	if n <= 0 {
		return out
	}
	out = append(out, "\x1b["...)
	out = strconv.AppendInt(out, int64(n), 10)
	return append(out, 'A')
}

func appendRune(out []byte, r rune) []byte { return utf8.AppendRune(out, r) }
