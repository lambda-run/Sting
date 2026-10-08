package term

import (
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
	"time"
)

func typeKeys(e *Editor, s string) Event {
	var last Event
	var d Decoder
	d.Feed([]byte(s), func(k Key) { last = e.Key(k) })
	d.Timeout(func(k Key) { last = e.Key(k) })
	return last
}

func state(e *Editor) string {
	r := []rune(e.Text())
	return string(r[:e.Cursor()]) + "|" + string(r[e.Cursor():])
}

func TestEditorEditing(t *testing.T) {
	cases := []struct{ keys, want string }{
		{"hello", "hello|"},
		{"hello\x01X", "X|hello"},
		{"hello\x01\x05!", "hello!|"},
		{"abc\x02\x02Z", "aZ|bc"},
		{"abc\x01\x06Z", "aZ|bc"},
		{"abc\x7f", "ab|"},
		{"abc\x01\x04", "|bc"},
		{"abc\x1b[D\x1b[3~", "ab|"},
		{"abc\x1b[D\x1b[D\x0b", "a|"},
		{"abc\x1b[D\x15", "|c"},
		{"foo bar baz\x17", "foo bar |"},
		{"foo bar  \x17", "foo |"},
		{"foo-bar\x1bb", "foo-|bar"},
		{"foo-bar\x1bb\x1bb", "|foo-bar"},
		{"foo-bar\x01\x1bf", "foo|-bar"},
		{"foo bar\x01\x1bd", "| bar"},
		{"foo bar\x1b\x7f", "foo |"},
		{"ab\x14", "ba|"},
		{"abc\x1b[H", "|abc"},
		{"abc\x1b[H\x1b[F", "abc|"},
		{"ab\x1b[1;5D", "|ab"},
		{"x\x1b[200~a\r\nb\rc\x1b[201~", "xa\nb\nc|"},
		{"é世\x02x", "éx|世"},
	}
	for _, c := range cases {
		e := NewEditor(nil)
		typeKeys(e, c.keys)
		got := state(e)
		if got != c.want {
			t.Errorf("%q: got %q want %q", c.keys, got, c.want)
		}
	}
}

func TestEditorKillRing(t *testing.T) {
	e := NewEditor(nil)
	typeKeys(e, "one two three")
	typeKeys(e, "\x17\x17") // consecutive backward kills join: "two three"
	typeKeys(e, "\x19")
	if e.Text() != "one two three" {
		t.Fatalf("yank joined kill: %q", e.Text())
	}
	e = NewEditor(nil)
	typeKeys(e, "aaa\x15bbb\x15") // ring: [bbb, aaa]
	typeKeys(e, "\x19")           // yank bbb
	typeKeys(e, "\x1by")          // yank-pop -> aaa
	if state(e) != "aaa|" {
		t.Fatalf("yank-pop: %q", state(e))
	}
	typeKeys(e, "\x1by") // wraps back to bbb
	if state(e) != "bbb|" {
		t.Fatalf("yank-pop wrap: %q", state(e))
	}
	typeKeys(e, "x\x1by") // not right after a yank: no-op
	if state(e) != "bbbx|" {
		t.Fatalf("yank-pop after typing: %q", state(e))
	}
	e = NewEditor(nil)
	for i := range 12 {
		typeKeys(e, strconv.Itoa(i)+"\x15x") // the x breaks consecutive kills
		typeKeys(e, "\x15")
	}
	if len(e.kills) != killRingSize {
		t.Fatalf("ring size %d", len(e.kills))
	}
}

func TestEditorSubmitCancelEOF(t *testing.T) {
	e := NewEditor(nil)
	ev := typeKeys(e, "ls -la\r")
	if ev.Kind != EvSubmit || ev.Text != "ls -la" {
		t.Fatalf("%+v", ev)
	}
	ev = typeKeys(e, "\x1b\r")
	if ev.Kind != EvSubmitLLM || ev.Text != "ls -la" {
		t.Fatalf("alt-enter %+v", ev)
	}
	ev = typeKeys(e, "\x03")
	if ev.Kind != EvCancel || e.Text() != "" {
		t.Fatalf("ctrl-c %+v %q", ev, e.Text())
	}
	ev = typeKeys(e, "\x04")
	if ev.Kind != EvEOF {
		t.Fatalf("ctrl-d empty %+v", ev)
	}
	ev = typeKeys(e, "\x0c")
	if ev.Kind != EvClear {
		t.Fatalf("ctrl-l %+v", ev)
	}
	for _, k := range []string{"\x1bOP", "\x1b[21~", "\x1b3", "\x1b0"} {
		ev = typeKeys(e, k)
		if ev.Kind != EvUnhandled {
			t.Fatalf("%q should be unhandled: %+v", k, ev)
		}
	}
}

func TestEditorContinuation(t *testing.T) {
	e := NewEditor(nil)
	ev := typeKeys(e, "for i in 1 2; do\r")
	if ev.Kind != EvSubmit {
		t.Fatal(ev)
	}
	e.Newline() // classifier said "more"
	ev = typeKeys(e, "echo $i\r")
	e.Newline()
	ev = typeKeys(e, "done\r")
	if ev.Text != "for i in 1 2; do\necho $i\ndone" {
		t.Fatalf("multi-line %q", ev.Text)
	}
	// Up/Down move between lines inside the buffer before touching history.
	typeKeys(e, "\x1b[A")
	got := state(e)
	if got != "for i in 1 2; do\necho| $i\ndone" {
		t.Fatalf("up within buffer: %q", got)
	}
	typeKeys(e, "\x01")
	got = state(e)
	if got != "for i in 1 2; do\n|echo $i\ndone" {
		t.Fatalf("ctrl-a on line 2: %q", got)
	}
	typeKeys(e, "\x0b")
	if e.Text() != "for i in 1 2; do\n\ndone" {
		t.Fatalf("ctrl-k on line 2: %q", e.Text())
	}
	var out []byte
	out = e.Render(out, "", "d $ ", 80)
	if e.rows != 3 || e.curRow != 1 {
		t.Fatalf("rows %d curRow %d", e.rows, e.curRow)
	}
	if !strings.Contains(string(out), "\r\n\x1b[2m> \x1b[0m") {
		t.Fatalf("continuation prompt missing: %q", out)
	}
}

func TestEditorHistory(t *testing.T) {
	path := filepath.Join(t.TempDir(), "state", "history")
	h, err := LoadHistory(path, 1000)
	if err != nil {
		t.Fatal(err)
	}
	e := NewEditor(h)
	for _, l := range []string{"first", "second", "second", " secret", "", "multi\nline \\n"} {
		e.Accept(l)
	}
	if h.Len() != 3 {
		t.Fatalf("history len %d", h.Len())
	}
	typeKeys(e, "draft")
	typeKeys(e, "\x1b[A")
	if e.Text() != "multi\nline \\n" {
		t.Fatalf("up: %q", e.Text())
	}
	typeKeys(e, "\x1b[A") // cursor at end, last line -> but first line exists: Up moves within buffer
	typeKeys(e, "\x10")   // Ctrl-P always goes to history
	if e.Text() != "second" {
		t.Fatalf("ctrl-p: %q", e.Text())
	}
	typeKeys(e, "\x0e\x0e")
	if e.Text() != "draft" {
		t.Fatalf("back to draft: %q", e.Text())
	}
	h2, err := LoadHistory(path, 1000)
	if err != nil || h2.Len() != 3 || h2.At(2) != "multi\nline \\n" || h2.At(0) != "first" {
		t.Fatalf("reload: %v %d", err, h2.Len())
	}
	raw, _ := os.ReadFile(path)
	if strings.Count(string(raw), "\n") != 3 || !strings.Contains(string(raw), `multi\nline \\n`) {
		t.Fatalf("file format %q", raw)
	}
}

func TestHistoryCompaction(t *testing.T) {
	path := filepath.Join(t.TempDir(), "history")
	write := func(n int) {
		var b strings.Builder
		for i := range n {
			b.WriteString("cmd" + strconv.Itoa(i) + "\n")
		}
		os.WriteFile(path, []byte(b.String()), 0o600)
	}
	lines := func() int {
		raw, _ := os.ReadFile(path)
		return strings.Count(string(raw), "\n")
	}
	// Up to 2*max lines the file is left alone; memory keeps max.
	const max = 1000
	write(max + 500)
	h, err := LoadHistory(path, max)
	if err != nil || h.Len() != max || h.At(0) != "cmd500" || lines() != max+500 {
		t.Fatalf("%v %d %q %d", err, h.Len(), h.At(0), lines())
	}
	write(2*max + 1)
	h, err = LoadHistory(path, max)
	if err != nil || h.Len() != max || h.At(0) != "cmd1001" || lines() != max {
		t.Fatalf("compaction: %v %d %q %d", err, h.Len(), h.At(0), lines())
	}
	// history.size changes the bound; 0 keeps nothing and writes nothing.
	h, err = LoadHistory(path, 10)
	if err != nil || h.Len() != 10 || h.At(0) != "cmd1991" {
		t.Fatalf("size 10: %v %d", err, h.Len())
	}
	h, err = LoadHistory(path, 0)
	if err != nil || h.Len() != 0 {
		t.Fatalf("size 0: %v %d", err, h.Len())
	}
	h.Add("not kept")
	if h.Len() != 0 || lines() != 10 {
		t.Fatalf("size 0 recorded: %d %d", h.Len(), lines())
	}
}

func TestEditorSearch(t *testing.T) {
	e := NewEditor(nil)
	for _, l := range []string{"git status", "make test", "git commit -m x", "ls"} {
		e.Accept(l)
	}
	typeKeys(e, "\x12git")
	if e.Text() != "git commit -m x" || !e.Searching() || !strings.Contains(e.SearchPrompt(), "'git'") {
		t.Fatalf("search: %q %q", e.Text(), e.SearchPrompt())
	}
	typeKeys(e, "\x12")
	if e.Text() != "git status" {
		t.Fatalf("older match: %q", e.Text())
	}
	typeKeys(e, "zzz")
	if !strings.Contains(e.SearchPrompt(), "failing") {
		t.Fatalf("failing prompt: %q", e.SearchPrompt())
	}
	typeKeys(e, "\x7f\x7f\x7f")
	ev := typeKeys(e, "\r")
	if ev.Kind != EvSubmit || ev.Text != "git commit -m x" {
		t.Fatalf("enter accepts newest match again: %+v", ev)
	}
	e.Reset()
	typeKeys(e, "draft\x12make\x07")
	if e.Text() != "draft" || e.Searching() {
		t.Fatalf("ctrl-g restores: %q", e.Text())
	}
	typeKeys(e, "\x15\x12make\x05")
	if e.Searching() || e.Text() != "make test" {
		t.Fatalf("other key accepts: %q", e.Text())
	}
	typeKeys(e, "X")
	if e.Text() != "make testX" {
		t.Fatalf("key applied after accept: %q", e.Text())
	}
}

func TestEditorRenderWrap(t *testing.T) {
	e := NewEditor(nil)
	e.SetText(strings.Repeat("x", 25))
	// 9 usable columns (the last is never written): 4 + 25 = 29 -> 9+9+9+2.
	out := e.Render(nil, "", "p $ ", 10)
	if e.rows != 4 || e.curRow != 3 {
		t.Fatalf("rows %d cur %d out %q", e.rows, e.curRow, out)
	}
	// The cursor is placed by reprinting its row up to the cursor.
	if !strings.HasSuffix(string(out), "\x1b[K\rxx\x1b[0m") {
		t.Fatalf("cursor placement %q", out)
	}
	e.SetText("ab")
	e.pos = 1
	out = e.Render(nil, "", "p $ ", 10)
	// Redraw goes up from row 3, clears the three stale rows, comes back
	// up and reprints "p $ a" to land between a and b.
	if !strings.HasPrefix(string(out), "\x1b[3A\r") || strings.Count(string(out), "\r\n\x1b[K") != 3 || e.rows != 1 || !strings.HasSuffix(string(out), "\x1b[3A\rp $ a\x1b[0m") {
		t.Fatalf("shrink redraw %q", out)
	}
	e.SetText(strings.Repeat("世", 3)) // 4 + 6 = 10 > 9: the third one wraps
	out = e.Render(nil, "", "p $ ", 10)
	if e.rows != 2 || e.curRow != 1 || !strings.Contains(string(out), "p $ 世世\x1b[K\r\n世") {
		t.Fatalf("wide wrap rows %d cur %d %q", e.rows, e.curRow, out)
	}
	e.SetText("⚠️⚠️⚠️⚠️") // VS16 emoji: 2 cells each
	e.Render(nil, "", "p $ ", 10)
	if e.rows != 2 {
		t.Fatalf("VS16 emoji rows %d", e.rows)
	}
	out = e.Finish(nil)
	if string(out) != "\r\n" || e.rows != 0 {
		t.Fatalf("finish %q", out)
	}
}

func TestRuneWidth(t *testing.T) {
	for r, want := range map[rune]int{
		'a': 1, 'é': 1, '\u0301': 0, '\u200d': 0, '\u200b': 0, '\u00ad': 1, '\ufe0f': 0,
		'世': 2, 'Ａ': 2, '한': 2, '\u1161': 0, '✅': 2, '❌': 2, '⚠': 1, '❤': 1,
		'👨': 2, '🇫': 2, '…': 1, '│': 1, '\x01': 2, '⌚': 2,
	} {
		got := RuneWidth(r)
		if got != want {
			t.Errorf("RuneWidth(%U) = %d, want %d", r, got, want)
		}
	}
	for s, want := range map[string]int{"⚠️": 2, "❤️x": 3, "a\ufe0f": 1, "e\u0301": 1, "👨‍👩‍👧": 6, "🇫🇷": 4, "ok ✅": 5} {
		got := StringWidth(s)
		if got != want {
			t.Errorf("StringWidth(%q) = %d, want %d", s, got, want)
		}
	}
}

type countWriter struct {
	writes [][]byte
}

func (c *countWriter) Write(p []byte) (int, error) {
	c.writes = append(c.writes, append([]byte(nil), p...))
	return len(p), nil
}

func TestWriterFlushPolicy(t *testing.T) {
	c := &countWriter{}
	w := NewWriter(c)
	w.WriteString("a")
	w.Write([]byte("b"))
	if len(c.writes) != 0 || w.Buffered() != 2 {
		t.Fatal("wrote before flush")
	}
	start := time.Now()
	select {
	case <-w.Due():
	case <-time.After(time.Second):
		t.Fatal("deadline never fired")
	}
	el := time.Since(start)
	if el < FlushDelay-time.Millisecond || el > 100*time.Millisecond {
		t.Fatalf("deadline after %v", el)
	}
	w.Flush()
	if len(c.writes) != 1 || string(c.writes[0]) != "ab" {
		t.Fatalf("writes %q", c.writes)
	}
	// Size trigger: one write of everything once 16 KiB are buffered.
	chunk := make([]byte, 1000)
	for range 17 {
		w.Write(chunk)
	}
	if len(c.writes) != 2 || len(c.writes[1]) != 17000 {
		t.Fatalf("size flush: %d writes", len(c.writes))
	}
	// After a flush the timer is disarmed: nothing pending, nothing fires.
	select {
	case <-w.Due():
		t.Fatal("timer fired with empty buffer")
	case <-time.After(3 * FlushDelay):
	}
	// Idle flush: the owner flushes immediately.
	w.WriteString("idle")
	w.Flush()
	if len(c.writes) != 3 || string(c.writes[2]) != "idle" {
		t.Fatal("idle flush")
	}
	w.Flush()
	if len(c.writes) != 3 {
		t.Fatal("empty flush wrote")
	}
	w.Set(append(w.Bytes(), "set"...))
	w.Flush()
	if string(c.writes[3]) != "set" {
		t.Fatal("Set")
	}
}

func TestStatusAndRegion(t *testing.T) {
	out := string(DrawStatus(nil, 24, 10, "agents: 1 thinking"))
	if !strings.HasPrefix(out, SyncBegin) || !strings.HasSuffix(out, SyncEnd) || !strings.Contains(out, "\x1b[24;1H") || !strings.Contains(out, "\x1b[7magents: 1\x1b[0m") || strings.Contains(out, "thinking") {
		t.Fatalf("status %q", out)
	}
	if string(SetScrollRegion(nil, 24)) != "\n\x1b[A\x1b7\x1b[1;23r\x1b8" {
		t.Fatalf("region %q", SetScrollRegion(nil, 24))
	}
	if string(ResetScrollRegion(nil, 24)) != "\x1b7\x1b[r\x1b[24;1H\x1b[2K\x1b8" {
		t.Fatal("reset region")
	}
}
