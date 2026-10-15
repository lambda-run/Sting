package ui

import (
	"encoding/json"
	"strings"
	"testing"

	"github.com/lambda-run/Sting/classify"
	"github.com/lambda-run/Sting/term"
	"github.com/lambda-run/Sting/types"
)

type sink struct{ b strings.Builder }

func (s *sink) Write(p []byte) (int, error) { return s.b.Write(p) }

func testScreen(cols int) (*screen, *sink, *term.Editor) {
	out := &sink{}
	w := term.NewWriter(out)
	ed := term.NewEditor(nil)
	scr := newScreen(w, 24, cols, ed, func() (string, string) { return "", "p $ " })
	return scr, out, ed
}

func flush(scr *screen) {
	scr.settle()
	scr.w.Flush()
}

func TestScreenText(t *testing.T) {
	scr, out, _ := testScreen(10)
	// Tabs expand, controls drop, and rows break one column before the
	// edge (9 usable cells of 10).
	scr.text("ab\ncd\te\x07f", "")
	flush(scr)
	if out.b.String() != "ab\r\ncd      e\r\nf" || scr.col != 1 || string(scr.row) != "f" {
		t.Fatalf("%q col %d row %q", out.b.String(), scr.col, scr.row)
	}
	// A wide character that does not fit goes to the next row whole.
	scr.text("1234567世", "")
	if scr.col != 2 || string(scr.row) != "世" {
		t.Fatalf("wide wrap col %d row %q", scr.col, scr.row)
	}
	// A text-default emoji keeps room for a VS16 that may arrive in the
	// next delta, so the pair is never split across rows.
	scr.text("\n12345678❤", "") // col 8 + 2 reserved > 9 usable
	scr.text("\ufe0f", "")
	if scr.col != 2 || string(scr.row) != "❤\ufe0f" {
		t.Fatalf("VS16 split: col %d row %q", scr.col, scr.row)
	}
	scr.raw([]byte("partial"))
	if scr.col != colUnknown || scr.rowOK {
		t.Fatal("raw bytes must make the row unknown")
	}
	flush(scr)
	out.b.Reset()
	scr.text("x", "")
	flush(scr)
	if out.b.String() != "\r\nx" {
		t.Fatalf("text after raw must start a row: %q", out.b.String())
	}
}

func TestEditorStepsAroundStreamLine(t *testing.T) {
	scr, out, ed := testScreen(40)
	scr.text("hello", sgrDim)
	ed.SetText("queued")
	scr.wantEd = true
	flush(scr)
	got := out.b.String()
	if !strings.HasPrefix(got, sgrDim+"hello"+sgrReset+term.SyncBegin+"\r\n") || !strings.Contains(got, "p $ queued") || !strings.HasSuffix(got, term.SyncEnd) {
		t.Fatalf("editor below partial line: %q", got)
	}
	out.b.Reset()
	scr.text(" world", "")
	flush(scr)
	got = out.b.String()
	// Erase the editor, go back up, reprint the partial row (with its
	// style) so the terminal places the cursor, continue.
	if !strings.HasPrefix(got, term.SyncBegin) || !strings.Contains(got, "\x1b[A\r\x1b[K"+sgrDim+"hello"+sgrReset+" world") {
		t.Fatalf("stream did not resume on its row: %q", got)
	}
}

// Session state can change the cwd/route while an unchanged editor is shown.
// Settling must refresh that prompt, including style-only route changes.
func TestShownEditorPromptRefresh(t *testing.T) {
	v := newVT(t, 24, 30, truthWcwidth)
	out := &sink{}
	w := term.NewWriter(out)
	ed := term.NewEditor(nil)
	ed.SetText("世界 e\u0301")
	style, prompt := sgrGreen, "a $ "
	scr := newScreen(w, 24, 30, ed, func() (string, string) { return style, prompt })
	frame := func() string {
		t.Helper()
		flush(scr)
		raw := out.b.String()
		out.b.Reset()
		v.Write([]byte(raw))
		if strings.Count(raw, term.SyncBegin) != strings.Count(raw, term.SyncEnd) {
			t.Fatalf("unbalanced prompt update: %q", raw)
		}
		return raw
	}
	scr.redraw()
	frame()
	prompt = "new ? "
	frame()
	got := strings.TrimRight(v.rowText(0), " ")
	if got != prompt+ed.Text() {
		t.Fatalf("shown prompt did not follow session state: %q", got)
	}
	x, y := v.x, v.y
	style = sgrYellow
	raw := frame()
	if !strings.Contains(raw, style) {
		t.Fatalf("style-only route change was not painted: %q", raw)
	}
	if v.x != x || v.y != y {
		t.Fatal("style-only prompt change moved the editing cursor")
	}
}

func TestShownAttachEditorSessionState(t *testing.T) {
	v := newVT(t, 24, 40, truthWcwidth)
	a := &attach{
		ed:    term.NewEditor(nil),
		env:   classify.NewHostEnv(classify.State{Cwd: "/before"}),
		track: newTracker("s", "m", "/before"),
	}
	a.ed.SetText("gg 世界")
	a.w = term.NewWriter(v)
	a.scr = newScreen(a.w, 24, 40, a.ed, a.prompt)
	a.view = &view{scr: a.scr, track: a.track}
	a.scr.redraw()
	flush(a.scr)
	got := v.rowText(0)
	if got != "before ? gg 世界" {
		t.Fatalf("unexpected initial route: %q", got)
	}
	cursor := a.ed.Cursor()
	a.event(types.New(types.Address{}, types.Address{}, "", types.SessionState{
		Model: "m", Cwd: "/after", Aliases: []string{"gg"},
	}), -1)
	flush(a.scr)
	got = v.rowText(0)
	if got != "after $ gg 世界" {
		t.Fatalf("shown editor did not follow shell state: %q", got)
	}
	if a.ed.Cursor() != cursor || a.ed.Text() != "gg 世界" {
		t.Fatal("session state changed the editing buffer or cursor")
	}
}

func TestCutAndParseMeta(t *testing.T) {
	if cut("abcdef", 6) != "abcdef" || cut("abcdefg", 6) != "abcde…" || cut("世界世界", 5) != "世界…" {
		t.Fatalf("cut: %q %q %q", cut("abcdef", 6), cut("abcdefg", 6), cut("世界世界", 5))
	}
	name, args, ok := parseMeta("  /spawn 3 fix the tests ")
	if !ok || name != "spawn" || strings.Join(args, ",") != "3,fix,the,tests" {
		t.Fatalf("%q %q %v", name, args, ok)
	}
	for _, in := range []string{"/usr/bin/ls", "/quitx", "ls /help", "/help\nmore", "/"} {
		_, _, ok := parseMeta(in)
		if ok {
			t.Fatalf("%q parsed as meta", in)
		}
	}
}

func TestViewRendering(t *testing.T) {
	scr, out, _ := testScreen(60)
	v := &view{scr: scr, track: newTracker("s1", "m", "/home/x/proj"), self: "human:me", fgAgent: "main", diffOps: map[types.ID]bool{}}
	from := func(actor string, body types.Body) types.Envelope {
		return types.New(types.Address{Actor: actor}, types.Address{}, "op1", body)
	}
	v.render(from("a1", types.Delta{Channel: types.ChannelText, Text: "background agent text"}))
	v.render(from("main", types.Delta{Channel: types.ChannelThinking, Text: "hmm"}))
	v.render(from("main", types.Delta{Channel: types.ChannelText, Text: "answer"}))
	v.render(from("main", types.ToolCall{CallID: "c", Name: "bash", Args: json.RawMessage(`{"cmd":"go test ./..."}`)}))
	v.render(from("main", types.ToolResult{CallID: "c", Name: "bash", Status: types.ToolOK, Output: "ok\nPASS\n"}))
	v.render(from("main", types.Changes{Agent: "main", Entries: []types.Change{{Path: "x", Op: types.ChangeAdd}}}))
	own := from("ui", types.Routed{Text: "ls", Route: types.RouteShell})
	own.Principal = "human:me"
	v.render(own)
	other := from("ui", types.Routed{Text: "make", Route: types.RouteShell})
	other.Principal = "human:me#2"
	v.render(other)
	asked := from("ui", types.Routed{Text: "why?", Route: types.RouteLLM})
	asked.Principal = "human:me#2"
	v.render(asked)
	flush(scr)
	got := out.b.String()
	for _, want := range []string{sgrDim + "hmm" + sgrReset, "\r\nanswer", "⏺ bash go test ./...", "  ⎿ ok, 2 lines",
		sgrDim + "human:me#2 " + sgrReset + sgrGreen + "proj $ " + sgrReset + "make" + sgrReset + "\r\n",
		sgrDim + "human:me#2 " + sgrReset + "\x1b[35m" + "proj ? " + sgrReset + "why?" + sgrReset + "\r\n"} {
		if !strings.Contains(got, want) {
			t.Errorf("missing %q in %q", want, got)
		}
	}
	for _, unwanted := range []string{"background agent text", "change(s)", "human:me "} {
		if strings.Contains(got, unwanted) {
			t.Errorf("unexpected %q in %q", unwanted, got)
		}
	}
	// Another member's /diff: its line shows, and the answer carrying the
	// line's operation is listed, ignored changes dim after the others.
	out.b.Reset()
	diff := types.New(types.Address{Actor: "ui"}, types.Address{}, "op2", types.Routed{Text: "/diff", Route: types.RouteNone, Reason: types.ReasonMeta})
	diff.Principal = "human:me#2"
	v.render(diff)
	entries := []types.Change{{Path: "x", Op: types.ChangeAdd}, {Path: "y", Op: types.ChangeDelete}}
	for i := range 12 {
		entries = append(entries, types.Change{Path: "__pycache__/m" + itoa(i) + ".pyc", Op: types.ChangeAdd, Ignored: true})
	}
	v.render(types.New(types.Address{Actor: "main"}, types.Address{}, "op2", types.Changes{Agent: "main", Entries: entries}))
	v.render(from("ui", types.Notice{Text: "main  idle  2 change(s)\n"}))
	flush(scr)
	got = out.b.String()
	for _, want := range []string{sgrBold + "proj / " + sgrReset + "/diff", "[main] 2 change(s), 12 ignored:\r\n  A x\r\n  D y\r\n",
		sgrDim + "  A __pycache__/m9.pyc" + sgrReset, sgrDim + "  … 2 more ignored" + sgrReset, "main  idle  2 change(s)\r\n"} {
		if !strings.Contains(got, want) {
			t.Errorf("missing %q in %q", want, got)
		}
	}
	if strings.Contains(got, "m10.pyc") {
		t.Errorf("more than %d ignored changes listed: %q", maxIgnoredShown, got)
	}
}

func TestTrackerSegments(t *testing.T) {
	tr := newTracker("s1", "anthropic/claude-test", "/home/x/proj")
	ev := func(actor string, b types.Body) bool {
		return tr.observe(types.New(types.Address{Actor: actor}, types.Address{}, "", b))
	}
	ev("main", types.AgentState{Agent: "main", State: types.AgentThinking})
	ev("tokens", types.TokenRate{OutMilliPS: 42500, InMilliPS: 1000, TotalIn: 12345, TotalOut: 678, ActiveCalls: 1})
	ev("main", types.Changes{Agent: "main", Entries: []types.Change{{Path: "a.py", Op: types.ChangeModify}, {Path: "__pycache__/a.pyc", Op: types.ChangeAdd, Ignored: true}, {Path: "b.py", Op: types.ChangeAdd}}})
	got := fitStatus(tr.segments(), 1000)
	if got != " sting s1 │ anthropic/claude-test │ main:thinking │ 42.5 tok/s out, 1.0 in │ Σ 12.3k in 678 out │ Δ 2 changes │ proj" {
		t.Fatalf("active status %q", got)
	}
	// The final sample after the last call keeps the totals, not a rate.
	ev("tokens", types.TokenRate{TotalIn: 12345, TotalOut: 700})
	got = fitStatus(tr.segments(), 1000)
	if got != " sting s1 │ anthropic/claude-test │ main:thinking │ Σ 12.3k in 700 out │ Δ 2 changes │ proj" {
		t.Fatalf("idle status %q", got)
	}
	// session.state carries the model and the shell's cwd.
	if !ev("ui", types.SessionState{Model: "openai/gpt-5.5", Cwd: "/tmp"}) || ev("ui", types.SessionState{Model: "openai/gpt-5.5", Cwd: "/tmp"}) {
		t.Fatal("session.state must change the status once")
	}
	got = fitStatus(tr.segments(), 1000)
	if !strings.Contains(got, "│ openai/gpt-5.5 │") || !strings.HasSuffix(got, "│ tmp") {
		t.Fatalf("status after session.state %q", got)
	}
}

// Narrowing the status drops whole segments in the spec's order (cwd,
// model, Σ, rate, Δ, agents); the session segment is only ever cut.
func TestFitStatusDropsWholeSegments(t *testing.T) {
	segs := []statusSeg{{"sting s1", 0}, {"anthropic/claude-test", 2}, {"main:thinking a1:done", 6}, {"42.5 tok/s out, 1.0 in", 4}, {"Σ 12.3k in 678 out", 3}, {"Δ 2 changes", 5}, {"proj", 1}}
	want := []string{
		" sting s1 │ anthropic/claude-test │ main:thinking a1:done │ 42.5 tok/s out, 1.0 in │ Σ 12.3k in 678 out │ Δ 2 changes │ proj",
		" sting s1 │ anthropic/claude-test │ main:thinking a1:done │ 42.5 tok/s out, 1.0 in │ Σ 12.3k in 678 out │ Δ 2 changes",
		" sting s1 │ main:thinking a1:done │ 42.5 tok/s out, 1.0 in │ Σ 12.3k in 678 out │ Δ 2 changes",
		" sting s1 │ main:thinking a1:done │ 42.5 tok/s out, 1.0 in │ Δ 2 changes",
		" sting s1 │ main:thinking a1:done │ Δ 2 changes",
		" sting s1 │ main:thinking a1:done",
		" sting s1",
	}
	for i, w := range want {
		width := term.StringWidth(w)
		got := fitStatus(segs, width)
		if got != w {
			t.Errorf("width %d: %q, want %q", width, got, w)
		}
		if i+1 < len(want) {
			got = fitStatus(segs, width-1)
			if got != want[i+1] {
				t.Errorf("width %d: %q, want %q", width-1, got, want[i+1])
			}
		}
	}
	got := fitStatus(segs, 6)
	if got != " stin…" {
		t.Errorf("width 6: %q", got)
	}
}
