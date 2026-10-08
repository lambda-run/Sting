// Package ui is the inverted terminal: every submitted line is classified
// (spec/classify.md); valid bash runs in the persistent PTY shell with raw
// passthrough, everything else goes to the default agent, whose stream is
// written straight to the terminal (spec/protocol.md §4). The same UI is
// an actor ("ui") in an actor system that serves the session socket, so
// `sting attach` clients and agents share the session.
package ui

import (
	"encoding/json"
	"strconv"
	"strings"
	"unicode/utf8"

	"github.com/lambda-run/Sting/term"
	"github.com/lambda-run/Sting/types"
)

const (
	colUnknown = -1

	sgrReset = "\x1b[0m"
	sgrDim   = "\x1b[2m"
	sgrRed   = "\x1b[31m"
	sgrGreen = "\x1b[32m"
	sgrBold  = "\x1b[1m"
	pasteOn  = "\x1b[?2004h"
	pasteOff = "\x1b[?2004l"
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
	edBelow  bool // editor drawn on the row below a partial output line
	wantEd   bool // editor should be visible when the frame settles
	col      int  // output cursor column, colUnknown after raw bytes
	statusOn bool // scroll region set and status row owned by us
	status   string
	syncOpen bool
}

func newScreen(w *term.Writer, rows, cols int, ed *term.Editor, prompt func() (string, string)) *screen {
	if rows == 0 || cols == 0 {
		rows, cols = 24, 80
	}
	return &screen{w: w, rows: int(rows), cols: int(cols), ed: ed, prompt: prompt}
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
		s.w.Set(term.DrawStatus(s.w.Bytes(), s.rows, s.cols, s.status))
	}
}

func (s *screen) setStatus(text string) {
	if text == s.status {
		return
	}
	s.status = text
	s.drawStatus()
}

func (s *screen) resize(rows, cols int) {
	if rows == 0 || cols == 0 {
		return
	}
	s.hideEditor()
	s.rows, s.cols = rows, cols
	if s.statusOn {
		s.w.Set(term.ResetScrollRegion(s.w.Bytes(), rows))
		s.begin()
	}
}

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
	if s.col > 0 && s.col < s.cols {
		s.put("\x1b[A\x1b[" + strconv.Itoa(s.col+1) + "G")
		return
	}
	s.col = 0
}

func (s *screen) showEditor() {
	s.openSync()
	if !s.edShown {
		s.edBelow = s.col != 0
		if s.edBelow {
			s.put("\r\n")
		}
	}
	style, text := s.prompt()
	s.w.Set(s.ed.Render(s.w.Bytes(), style, text, s.cols))
	s.edShown = true
}

// settle finishes a frame before the writer flushes: the editor comes back
// if it should be visible, and a synchronized update is closed.
func (s *screen) settle() {
	if s.wantEd {
		s.showEditor()
	}
	if s.syncOpen {
		s.put(term.SyncEnd)
		s.syncOpen = false
	}
}

// redraw re-renders the editor in place (after a key).
func (s *screen) redraw() {
	s.wantEd = true
	s.showEditor()
}

// submitted moves below the edited buffer: its text stays on screen as
// the record of what was entered.
func (s *screen) submitted() {
	if s.edShown {
		s.w.Set(s.ed.Finish(s.w.Bytes()))
		s.edShown = false
		s.edBelow = false
	}
	s.col = 0
}

func (s *screen) lineStart() {
	s.hideEditor()
	if s.col != 0 {
		s.put(sgrReset + "\r\n")
		s.col = 0
	}
}

// raw writes PTY bytes unchanged.
func (s *screen) raw(b []byte) {
	if len(b) == 0 {
		return
	}
	s.hideEditor()
	s.w.Write(b)
	if b[len(b)-1] == '\n' {
		s.col = 0
	} else {
		s.col = colUnknown
	}
}

// text streams model text: newlines become CRLF (the terminal is raw),
// tabs expand, other control characters are dropped.
func (s *screen) text(t, style string) {
	if t == "" {
		return
	}
	s.hideEditor()
	if s.col == colUnknown {
		s.put("\r\n")
		s.col = 0
	}
	if style != "" {
		s.put(style)
	}
	b := s.w.Bytes()
	for _, r := range t {
		switch {
		case r == '\n':
			b = append(b, '\r', '\n')
			s.col = 0
			continue
		case r == '\t':
			n := 8 - s.col%8
			for range n {
				b = append(b, ' ')
			}
			s.col += n
			continue
		case r < 0x20 || r == 0x7f || (r >= 0x80 && r < 0xa0):
			continue
		}
		w := term.RuneWidth(r)
		if s.col+w > s.cols {
			s.col = 0
		}
		b = utf8.AppendRune(b, r)
		s.col += w
	}
	s.w.Set(b)
	if style != "" {
		s.put(sgrReset)
	}
}

// line prints one full line (cut to the width) in style.
func (s *screen) line(t, style string) {
	s.lineStart()
	t = cut(oneLine(t), s.cols)
	if style != "" {
		s.put(style + t + sgrReset + "\r\n")
	} else {
		s.put(t + "\r\n")
	}
	s.col = 0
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
	total := 0
	for _, r := range t {
		total += term.RuneWidth(r)
	}
	if total <= n {
		return t
	}
	w := 0
	for i, r := range t {
		rw := term.RuneWidth(r)
		if w+rw > n-1 {
			return t[:i] + "…"
		}
		w += rw
	}
	return t
}

// ---- event rendering shared by the local terminal and `sting attach` ----

// view renders session events on a screen.
type view struct {
	scr       *screen
	self      string // our principal: our own inputs are already on screen
	fgAgent   string // agent whose stream is shown in full
	lastDelta types.Channel
	diffOps   map[types.ID]bool // sandbox.diff requests we asked to see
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
		if env.Principal == v.self || env.Principal == "" {
			return
		}
		s.line("["+env.Principal+"] "+b.Text, sgrDim)
	}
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

func (v *view) changes(b types.Changes) {
	s := v.scr
	if len(b.Entries) == 0 {
		s.line("["+b.Agent+"] no changes", sgrDim)
		return
	}
	s.line("["+b.Agent+"] "+strconv.Itoa(len(b.Entries))+" change(s):", "")
	for _, c := range b.Entries {
		mark := map[types.ChangeOp]string{types.ChangeAdd: "A", types.ChangeModify: "M", types.ChangeDelete: "D", types.ChangeOpaque: "R"}[c.Op]
		s.line("  "+mark+" "+c.Path, "")
	}
}
