// Package ui is the inverted terminal: every submitted line is classified
// (spec/classify.md); valid bash runs in the persistent PTY shell with raw
// passthrough, everything else goes to the default agent, whose stream is
// written straight to the terminal (spec/protocol.md §4). The same UI is
// an actor ("ui") in an actor system that serves the session socket, so
// `sting attach` clients and agents share the session.
package ui

import (
	"encoding/json"
	"path/filepath"
	"slices"
	"strconv"
	"strings"
	"unicode/utf8"

	"github.com/lambda-run/Sting/host"
	"github.com/lambda-run/Sting/term"
	"github.com/lambda-run/Sting/types"
)

const (
	colUnknown = -1

	sgrReset  = "\x1b[0m"
	sgrDim    = "\x1b[2m"
	sgrRed    = "\x1b[31m"
	sgrGreen  = "\x1b[32m"
	sgrYellow = "\x1b[33m"
	sgrBold   = "\x1b[1m"
	pasteOn   = "\x1b[?2004h"
	pasteOff  = "\x1b[?2004l"
)

// screen draws on the real terminal through one term.Writer. It keeps
// the output cursor column so the line editor can sit below a partial
// stream line and step out of its way.
type screen struct {
	w          *term.Writer
	rows, cols int
	ed         *term.Editor
	prompt     func() (style, text string)

	edShown  bool
	edBelow  bool   // editor drawn on the row below a partial output line
	wantEd   bool   // editor should be visible when the frame settles
	edStyle  string // prompt style and text from the last render
	edPrompt string
	col      int    // cells used on the current output row (term.Width), colUnknown after raw bytes
	row      []byte // bytes of the current output row from its start, for reprinting
	rowOK    bool   // row is complete (false after raw bytes or a resize)
	prev     rune   // last rune on the row (for term.Width's VS16 rule)
	statusOn bool   // scroll region set and status row owned by us
	status   []statusSeg
	syncOpen bool
}

func newScreen(w *term.Writer, rows, cols int, ed *term.Editor, prompt func() (string, string)) *screen {
	if rows == 0 || cols == 0 {
		rows, cols = 24, 80
	}
	return &screen{w: w, rows: int(rows), cols: int(cols), ed: ed, prompt: prompt, rowOK: true}
}

func (s *screen) put(str string) { s.w.WriteString(str) }

func (s *screen) openSync() {
	if !s.syncOpen {
		s.put(term.SyncBegin)
		s.syncOpen = true
	}
}

// begin takes over the terminal for edit/stream mode: status row reserved
// below a scroll region, bracketed paste on.
func (s *screen) begin() {
	s.w.Set(term.SetScrollRegion(s.w.Bytes(), s.rows))
	s.put(pasteOn)
	s.statusOn = true
	s.drawStatus()
}

// end gives the terminal back (exit).
func (s *screen) end() {
	s.hideEditor()
	s.lineStart()
	s.w.Set(term.ResetScrollRegion(s.w.Bytes(), s.rows))
	s.put(pasteOff + sgrReset)
	s.statusOn = false
	s.settle()
}

// passthrough(true) frees the whole screen for a shell command; false
// re-reserves the status row afterwards.
func (s *screen) passthrough(on bool) {
	if on {
		s.hideEditor()
		s.wantEd = false
		s.w.Set(term.ResetScrollRegion(s.w.Bytes(), s.rows))
		s.put(pasteOff)
		s.statusOn = false
		return
	}
	s.put(sgrReset)
	s.lineStart()
	s.begin()
}

func (s *screen) drawStatus() {
	if s.statusOn {
		s.w.Set(term.DrawStatus(s.w.Bytes(), s.rows, s.cols, fitStatus(s.status, s.cols-1)))
	}
}

func (s *screen) setStatus(segs []statusSeg) {
	if slices.Equal(segs, s.status) {
		return
	}
	s.status = segs
	s.drawStatus()
}

func (s *screen) resize(rows, cols int) {
	if rows == 0 || cols == 0 {
		return
	}
	s.hideEditor()
	s.rows, s.cols = rows, cols
	// A resizing terminal may reflow the current row: never reprint it.
	s.rowOK = s.col == 0
	if s.statusOn {
		s.w.Set(term.ResetScrollRegion(s.w.Bytes(), rows))
		s.begin()
	}
}

// hideEditor removes the line editor. If it sat below a partial stream
// row, the cursor goes back up and that row is reprinted from its start,
// so the terminal itself puts the cursor after the last character: no
// column arithmetic that could disagree with how it drew wide or
// combining characters.
func (s *screen) hideEditor() {
	if !s.edShown {
		return
	}
	s.openSync()
	s.w.Set(s.ed.Erase(s.w.Bytes()))
	s.edShown = false
	if !s.edBelow {
		return
	}
	s.edBelow = false
	if s.rowOK && s.col > 0 {
		s.put("\x1b[A\r\x1b[K")
		s.w.Write(s.row)
		return
	}
	// The row's content is unknown (raw PTY bytes): continue on the
	// editor's row instead.
	s.newRow("")
}

// newRow records that the cursor is at the start of a fresh row on which
// style is active.
func (s *screen) newRow(style string) {
	s.col, s.prev, s.rowOK = 0, 0, true
	s.row = append(s.row[:0], style...)
}

func (s *screen) showEditor(style, text string) {
	s.openSync()
	if !s.edShown {
		s.edBelow = s.col != 0
		if s.edBelow {
			s.put("\r\n")
		}
	}
	s.w.Set(s.ed.Render(s.w.Bytes(), style, text, s.cols))
	s.edShown = true
	s.edStyle, s.edPrompt = style, text
}

// settle finishes a frame before the writer flushes: the editor comes back
// if it should be visible, and a synchronized update is closed.
func (s *screen) settle() {
	if s.wantEd {
		// The route/cwd can change on an event without an editing key.
		// Preserve prompt refreshes, but do not lay out an unchanged editor twice.
		style, text := s.prompt()
		if !s.edShown || style != s.edStyle || text != s.edPrompt {
			s.showEditor(style, text)
		}
	}
	if s.syncOpen {
		s.put(term.SyncEnd)
		s.syncOpen = false
	}
}

// redraw re-renders the editor in place (after a key).
func (s *screen) redraw() {
	s.wantEd = true
	s.showEditor(s.prompt())
}

// submitted moves below the edited buffer: its text stays on screen as
// the record of what was entered.
func (s *screen) submitted() {
	if s.edShown {
		s.w.Set(s.ed.Finish(s.w.Bytes()))
		s.edShown = false
		s.edBelow = false
	}
	s.newRow("")
}

func (s *screen) lineStart() {
	s.hideEditor()
	if s.col != 0 {
		s.put(sgrReset + "\r\n")
	}
	s.newRow("")
}

// raw writes PTY bytes unchanged.
func (s *screen) raw(b []byte) {
	if len(b) == 0 {
		return
	}
	s.hideEditor()
	s.w.Write(b)
	if b[len(b)-1] == '\n' {
		s.newRow("")
		return
	}
	s.col, s.rowOK = colUnknown, false
}

// maxRow bounds the bytes kept for reprinting the current row; a row with
// more (combining-mark floods) is simply not reprinted.
const maxRow = 4 << 10

// text streams model text: newlines become CRLF (the terminal is raw),
// tabs expand, other control characters are dropped. Rows are broken
// explicitly one column before the edge: the terminal never wraps on its
// own and never holds a pending wrap, so the row structure is exactly
// what we wrote even if it draws some character narrower or wider than
// term.Width says (widths err on the wide side).
func (s *screen) text(t, style string) {
	if t == "" {
		return
	}
	s.hideEditor()
	if s.col != 0 && !s.rowOK {
		s.put("\r\n")
		s.newRow("")
	}
	b := s.w.Bytes()
	b = append(b, style...)
	s.row = append(s.row, style...)
	emit := func(r rune) {
		w := term.Width(s.prev, r)
		if s.col > 0 && s.col+term.Reserve(s.prev, r) > s.cols-1 {
			b = append(b, '\r', '\n')
			s.newRow(style)
		}
		b = utf8.AppendRune(b, r)
		if s.rowOK && len(s.row) < maxRow {
			s.row = utf8.AppendRune(s.row, r)
		} else {
			s.rowOK = false
		}
		s.col += w
		s.prev = r
	}
	for _, r := range t {
		switch {
		case r == '\n':
			b = append(b, '\r', '\n')
			s.newRow(style)
		case r == '\t':
			for range 8 - s.col%8 {
				emit(' ')
			}
		case r < 0x20 || r == 0x7f || (r >= 0x80 && r < 0xa0):
		default:
			emit(r)
		}
	}
	if style != "" {
		b = append(b, sgrReset...)
		s.row = append(s.row, sgrReset...)
	}
	s.w.Set(b)
}

// line prints one full line (cut to the width, last column unused) in style.
func (s *screen) line(t, style string) {
	s.lineStart()
	t = cut(oneLine(t), s.cols-1)
	if style != "" {
		s.put(style + t + sgrReset + "\r\n")
	} else {
		s.put(t + "\r\n")
	}
	s.newRow("")
}

// block prints multi-line text, each line cut to the width.
func (s *screen) block(t, style string) {
	for _, l := range strings.Split(strings.TrimRight(t, "\n"), "\n") {
		s.line(l, style)
	}
}

func oneLine(t string) string {
	return strings.Map(func(r rune) rune {
		if r == '\n' || r == '\r' || r == '\t' {
			return ' '
		}
		if r < 0x20 || r == 0x7f {
			return -1
		}
		return r
	}, t)
}

// cut shortens t to at most n display columns, marking the cut with "…".
func cut(t string, n int) string {
	if term.StringWidth(t) <= n {
		return t
	}
	w := 0
	var prev rune
	for i, r := range t {
		rw := term.Width(prev, r)
		if w+rw > n-1 {
			return t[:i] + "…"
		}
		w += rw
		prev = r
	}
	return t
}

// ---- event rendering shared by the local terminal and `sting attach` ----

// view renders session events on a screen.
type view struct {
	scr       *screen
	track     *tracker // the session's cwd, shown in other members' lines
	self      string   // our principal: our own inputs are already on screen
	fgAgent   string   // agent whose stream is shown in full
	lastDelta types.Channel
	diffOps   map[types.ID]bool // operations of /diff lines whose changes are shown
}

func toolArgs(call types.ToolCall) string {
	var m map[string]any
	err := json.Unmarshal(call.Args, &m)
	if err == nil {
		for _, k := range []string{"cmd", "path"} {
			v, ok := m[k].(string)
			if ok {
				return v
			}
		}
	}
	return string(call.Args)
}

func countLines(s string) int {
	if s == "" {
		return 0
	}
	n := strings.Count(s, "\n")
	if !strings.HasSuffix(s, "\n") {
		n++
	}
	return n
}

// render draws one bus/socket event. It reports whether it drew anything.
func (v *view) render(env types.Envelope) {
	s := v.scr
	who := env.From.Actor
	switch b := env.Body.(type) {
	case types.Delta:
		if who != v.fgAgent {
			return
		}
		if b.Channel == types.ChannelThinking {
			s.text(b.Text, sgrDim)
		} else {
			if v.lastDelta == types.ChannelThinking {
				s.lineStart()
			}
			s.text(b.Text, "")
		}
		v.lastDelta = b.Channel
	case types.ToolCall:
		if who != v.fgAgent {
			return
		}
		v.lastDelta = ""
		s.line("⏺ "+b.Name+" "+toolArgs(b), sgrDim)
	case types.ToolResult:
		if who != v.fgAgent {
			return
		}
		detail := string(b.Status) + ", " + strconv.Itoa(countLines(b.Output)) + " lines"
		if b.Truncated {
			detail += " (truncated)"
		}
		s.line("  ⎿ "+detail, sgrDim)
	case types.Verdict:
		v.verdict(who, b)
	case types.Changes:
		if !v.diffOps[env.Op] {
			return
		}
		delete(v.diffOps, env.Op)
		v.changes(b)
	case types.Applied:
		s.line("["+b.Agent+"] applied "+strconv.Itoa(b.Count)+" change(s) to "+b.Dest, sgrGreen)
	case types.Notice:
		s.block(b.Text, "")
	case types.Error:
		s.line("error: "+b.Code+": "+b.Message, sgrRed)
	case types.AgentState:
		switch b.State {
		case types.AgentDone:
			s.line("["+b.Agent+"] done "+b.Detail, sgrGreen)
		case types.AgentFailed:
			s.line("["+b.Agent+"] failed: "+b.Detail, sgrRed)
		case types.AgentCancelled:
			s.line("["+b.Agent+"] cancelled", sgrDim)
		}
	case types.OpUpdate:
		if b.State == types.OpRejected {
			s.line("rejected: "+b.Detail, sgrRed)
		}
	case types.HookFire:
		s.line("hook "+b.Trigger+" → "+b.Action, sgrDim)
	case types.HookStack:
		s.line("hook slot "+slotName(b.Slot)+": "+strings.Join(b.Actions, " | "), sgrDim)
	case types.MemberEvent:
		verb := " left"
		if b.Joined {
			verb = " joined"
		}
		s.line("["+b.Member.Principal+verb+"]", sgrDim)
	case types.Routed:
		if b.Reason == types.ReasonMeta {
			name, _, _ := parseMeta(b.Text)
			if name == "diff" {
				v.diffOps[env.Op] = true
			}
		}
		if env.Principal == v.self || env.Principal == "" {
			return
		}
		v.memberLine(env.Principal, b)
	}
}

// routeMark is the prompt indicator of a route and its color: $ shell, ?
// llm, … more, / meta-command.
func routeMark(r types.Routed) (string, string) {
	switch {
	case r.Reason == types.ReasonMeta:
		return "/", sgrBold
	case r.Route == types.RouteLLM:
		return "?", "\x1b[35m"
	case r.Route == types.RouteMore:
		return "…", "\x1b[33m"
	}
	return "$", sgrGreen
}

// memberLine records a line another member submitted the way their prompt
// showed it: "<principal> <cwd> <indicator> <text>", the principal dim.
func (v *view) memberLine(principal string, r types.Routed) {
	s := v.scr
	mark, color := routeMark(r)
	s.lineStart()
	s.text(principal+" ", sgrDim)
	s.text(filepath.Base(v.track.cwd)+" "+mark+" ", color)
	s.text(r.Text, "")
	s.lineStart()
}

func slotName(n int) string {
	if n == 0 {
		return "event"
	}
	return "F" + strconv.Itoa(n)
}

func (v *view) verdict(who string, b types.Verdict) {
	s := v.scr
	if b.Pass {
		s.line("judge ("+who+"): PASS "+b.Rubric, sgrGreen)
		return
	}
	s.line("judge ("+who+"): FAIL "+b.Rubric, sgrRed)
	for _, c := range b.Criteria {
		if c.Result != types.TriPass {
			s.line("  "+string(c.Result)+" "+c.ID+": "+c.Evidence, sgrDim)
		}
	}
}

// maxIgnoredShown bounds the ignored changes /diff lists by name.
const maxIgnoredShown = 10

func (v *view) changes(b types.Changes) {
	s := v.scr
	if len(b.Entries) == 0 {
		s.line("["+b.Agent+"] no changes", sgrDim)
		return
	}
	kept := host.Applicable(b.Entries)
	head := "[" + b.Agent + "] " + strconv.Itoa(kept) + " change(s)"
	if kept < len(b.Entries) {
		head += ", " + strconv.Itoa(len(b.Entries)-kept) + " ignored"
	}
	s.line(head+":", "")
	marks := map[types.ChangeOp]string{types.ChangeAdd: "A", types.ChangeModify: "M", types.ChangeDelete: "D", types.ChangeOpaque: "R"}
	for _, c := range b.Entries {
		if !c.Ignored {
			s.line("  "+marks[c.Op]+" "+c.Path, "")
		}
	}
	shown := 0
	for _, c := range b.Entries {
		if !c.Ignored {
			continue
		}
		if shown == maxIgnoredShown {
			s.line("  … "+strconv.Itoa(len(b.Entries)-kept-shown)+" more ignored", sgrDim)
			break
		}
		s.line("  "+marks[c.Op]+" "+c.Path, sgrDim)
		shown++
	}
}
