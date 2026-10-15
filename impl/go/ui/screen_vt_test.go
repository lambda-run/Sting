package ui

import (
	"strings"
	"testing"
	"unicode"

	"github.com/lambda-run/Sting/term"
	"github.com/lambda-run/Sting/types"
)

// Two models of how real terminals lay out the characters used below.
// truthWcwidth is xterm/glibc wcwidth: every emoji 2 cells, ZWJ and VS16
// zero, a regional indicator 1. truthGrapheme is kitty/ghostty/WezTerm
// style grapheme clustering: VS16 widens a text-default emoji to 2, an
// emoji after ZWJ and the second regional indicator of a flag add nothing,
// a regional indicator is 2.
func isRI(r rune) bool { return r >= 0x1f1e6 && r <= 0x1f1ff }

func truthWcwidth(prev, r rune) int {
	switch {
	case r == 0x200d || r == 0xfe0f || r == 0xfe0e || unicode.Is(unicode.Mn, r):
		return 0
	case isRI(r):
		return 1
	case r == 0x2705 || r == 0x274c || (r >= 0x1f300 && r <= 0x1faff) || unicode.Is(unicode.Han, r) || (r >= 0xff01 && r <= 0xff60):
		return 2
	}
	return 1
}

func truthGrapheme(prev, r rune) int {
	switch {
	case r == 0xfe0f && (prev == 0x26a0 || prev == 0x2764 || prev == 0x2714):
		return 1
	case prev == 0x200d && r >= 0x1f300:
		return 0
	case isRI(r) && isRI(prev):
		return 0
	case isRI(r):
		return 2
	}
	return truthWcwidth(prev, r)
}

type step struct {
	delta  string // streamed text
	typed  string // line editor contents after this step ("" = hidden)
	status string // status line text
}

// A model answer that ends lines mid-row, wraps long lines, mixes CJK,
// emoji (presentation, VS16, ZWJ, flags), combining marks, and is
// interleaved with the user typing into the line editor below it.
var scenario = []step{
	{delta: "Hello partial"},
	{typed: "abc"},
	{delta: " world ✅ done\nsecond 世界 line that is long enough to wrap past the width ⚠️ ok\n"},
	{typed: "abcd", status: "main:thinking │ 1.0 tok/s"},
	{delta: "third: 👨‍👩‍👧 family é́ combining 🇫🇷 flag ❤️❤️❤️❤️❤️❤️❤️❤️❤️❤️❤️❤️ end\n"},
	{delta: "❤️❤️❤️❤️ partial"},
	{typed: "y"},
	{delta: " more\n"},
	{delta: "abcdefghijklmnopqrstuvwxyz0123"}, // exactly the width
	{status: "main:thinking │ 1.5 tok/s"},     // drawn while a wrap is pending
	{delta: "next\n"},
	{delta: "1234567890123456789012345678"},
	{status: "main:thinking │ 2.0 tok/s"},
	{delta: "9X then more"},
	{typed: "abcde"},
	{delta: "\n全角文字全角文字全角文字全角文字全角文字\n✅✅✅✅✅✅✅✅✅✅✅✅✅✅✅✅✅✅"},
	{typed: "x"},
	{delta: " tail"},
	{typed: "⚠️世界 a typed line long enough to need ❤️ two rows"},
	{delta: ", streaming on while the editor spans rows 世界✅"},
	{typed: "short again"},
	{delta: "\n"},
}

const (
	vtRows = 14
	vtCols = 30
)

// runScenario renders the scenario the way app does (hide editor, write,
// settle, flush) into a vt with the given terminal width model.
func runScenario(t *testing.T, width func(prev, r rune) int) (*vt, string) {
	v := newVT(t, vtRows, vtCols, width)
	w := term.NewWriter(v)
	ed := term.NewEditor(nil)
	scr := newScreen(w, vtRows, vtCols, ed, func() (string, string) { return sgrGreen, "p $ " })
	view := &view{scr: scr, track: newTracker("s", "", "/p"), fgAgent: "main", diffOps: map[types.ID]bool{}}
	frame := func() {
		scr.settle()
		w.Flush()
	}
	scr.begin()
	ed.SetText("question")
	scr.redraw()
	frame()
	scr.submitted()
	ed.Reset()
	frame()
	var text strings.Builder
	for _, s := range scenario {
		if s.delta != "" {
			view.render(types.New(types.Address{Actor: "main"}, types.Address{}, "op", types.Delta{Channel: types.ChannelText, Text: s.delta}))
			text.WriteString(s.delta)
		}
		if s.status != "" {
			scr.setStatus([]statusSeg{{text: s.status}})
		}
		if s.typed != "" {
			ed.SetText(s.typed)
			scr.redraw()
		}
		scr.wantEd = ed.Text() != ""
		frame()
		checkScreen(t, v, text.String(), ed.Text())
	}
	return v, text.String()
}

// checkScreen asserts the rendered screen holds exactly: the submitted
// prompt line, every streamed logical line in order, each split only at
// row boundaries (nothing lost, overwritten or overprinted), the line
// editor on the row right after the last stream row, and the status row.
func checkScreen(t *testing.T, v *vt, text, typed string) {
	t.Helper()
	lines := v.lines()
	status := lines[len(lines)-1]
	lines = lines[:len(lines)-1]
	start := -1
	for i, l := range lines {
		if l == "p $ question" {
			start = i + 1
		}
	}
	if start < 0 {
		t.Fatalf("submitted line lost:\n%s", v.dump())
	}
	row := start
	parts := strings.Split(text, "\n")
	for i, logical := range parts {
		if i == len(parts)-1 && logical == "" {
			break // text ended with a newline: nothing on the next row yet
		}
		if logical == "" {
			if row >= len(lines) || lines[row] != "" {
				t.Fatalf("empty stream line missing at row %d\n%s", row, v.dump())
			}
			row++
			continue
		}
		got := ""
		for len(got) < len(logical) && row < len(lines) && lines[row] != "" {
			got += lines[row]
			row++
		}
		if got != logical {
			t.Fatalf("stream line %q rendered as %q\n%s", logical, got, v.dump())
		}
	}
	edRow := row
	if typed != "" {
		want := "p $ " + typed
		got := ""
		for len(got) < len(want) && edRow < len(lines) && lines[edRow] != "" {
			got += lines[edRow]
			edRow++
		}
		if got != want {
			t.Fatalf("editor %q not right below the stream (row %d): got %q\n%s", typed, row, got, v.dump())
		}
		// The cursor sits right after the last typed character, wherever
		// the terminal itself drew it.
		y := edRow - 1 - len(v.scrollback)
		last := []rune(typed)[len([]rune(typed))-1]
		cell := ""
		for x := v.x - 1; x >= 0; x-- {
			if v.grid[y][x] != wideCont {
				cell = v.grid[y][x]
				break
			}
		}
		if v.y != y || !strings.ContainsRune(cell, last) || v.grid[y][v.x] != "" {
			t.Fatalf("cursor at row %d col %d (cell %q), want after %q on row %d\n%s", v.y, v.x, cell, last, y, v.dump())
		}
	}
	for i := edRow; i < len(lines); i++ {
		if lines[i] != "" {
			t.Fatalf("stray text on row %d: %q\n%s", i, lines[i], v.dump())
		}
	}
	if strings.TrimSpace(status) != "" && !strings.HasPrefix(status, " main:thinking") {
		t.Fatalf("status row %q\n%s", status, v.dump())
	}
}

func TestStreamAroundEditorWcwidthTerminal(t *testing.T) {
	runScenario(t, truthWcwidth)
}

func TestStreamAroundEditorGraphemeTerminal(t *testing.T) {
	runScenario(t, truthGrapheme)
}
