package ui

import (
	"encoding/json"
	"strings"
	"testing"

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
	v := &view{scr: scr, self: "human:me", fgAgent: "main", diffOps: map[types.ID]bool{}}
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
	other.Principal = "human:bob"
	v.render(other)
	flush(scr)
	got := out.b.String()
	for _, want := range []string{sgrDim + "hmm" + sgrReset, "\r\nanswer", "⏺ bash go test ./...", "  ⎿ ok, 2 lines", "[human:bob] make"} {
		if !strings.Contains(got, want) {
			t.Errorf("missing %q in %q", want, got)
		}
	}
	for _, unwanted := range []string{"background agent text", "change(s)", "] ls"} {
		if strings.Contains(got, unwanted) {
			t.Errorf("unexpected %q in %q", unwanted, got)
		}
	}
	out.b.Reset()
	v.diffOps["op2"] = true
	env := types.New(types.Address{Actor: "main"}, types.Address{}, "op2", types.Changes{Agent: "main", Entries: []types.Change{{Path: "x", Op: types.ChangeAdd}, {Path: "y", Op: types.ChangeDelete}}})
	v.render(env)
	flush(scr)
	if !strings.Contains(out.b.String(), "[main] 2 change(s):") || !strings.Contains(out.b.String(), "  D y") {
		t.Fatalf("requested diff: %q", out.b.String())
	}
}

func TestTrackerStatus(t *testing.T) {
	tr := newTracker("s1", "anthropic/claude-test", "/home/x/proj")
	tr.observe(types.New(types.Address{Actor: "main"}, types.Address{}, "", types.AgentState{Agent: "main", State: types.AgentThinking}))
	tr.observe(types.New(types.Address{Actor: "main"}, types.Address{}, "", types.TokenRate{OutMilliPS: 42500, InMilliPS: 1000, TotalIn: 12345, TotalOut: 678}))
	tr.observe(types.New(types.Address{Actor: "main"}, types.Address{}, "", types.Changes{Agent: "main", Entries: make([]types.Change, 3)}))
	st := tr.status()
	for _, want := range []string{"sting s1", "main:thinking", "42.5 tok/s out", "Σ 12.3k in 678 out", "Δ 3 changes", "proj"} {
		if !strings.Contains(st, want) {
			t.Errorf("status %q lacks %q", st, want)
		}
	}
}
