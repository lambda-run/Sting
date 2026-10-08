package judge

import (
	"fmt"
	"strings"
)

// Hit is one mechanical finding on an added line.
type Hit struct {
	Line    AddedLine
	Pattern string
}

func (h Hit) String() string {
	text := strings.TrimSpace(h.Line.Text)
	if len(text) > 120 {
		text = text[:120] + "…"
	}
	return fmt.Sprintf("%s:%d: %s: %s", h.Line.Path, h.Line.Line, h.Pattern, text)
}

// Word markers match case-sensitively at identifier boundaries, so
// "TODOS" or "XXXL" do not count but "// TODO:" and "XXX" do.
var wordMarkers = []string{"TODO", "FIXME", "XXX"}

// Substrings matched case-insensitively.
var foldMarkers = []string{"placeholder", "not implemented"}

// Literal markers (spec/protocol.md §10.1) and skipped/ignored tests in
// the common frameworks (Go, pytest/unittest, Rust, JS test runners,
// JUnit).
var literalMarkers = []string{
	"unimplemented!",
	"NotImplementedError",
	`panic("TODO`,
	"pass  # TODO",
	"t.Skip(", "t.Skipf(", "t.SkipNow(", "b.Skip(",
	"@pytest.mark.skip", "pytest.skip(", "@unittest.skip", "self.skipTest(",
	"#[ignore]",
	"it.skip(", "test.skip(", "describe.skip(", "xit(", "xdescribe(", "it.todo(", "test.todo(",
	"@Ignore", "@Disabled",
}

// Scan applies the mechanical placeholder checks to every added line.
func Scan(lines []AddedLine) []Hit {
	var hits []Hit
	for _, l := range lines {
		p := match(l.Text)
		if p != "" {
			hits = append(hits, Hit{Line: l, Pattern: p})
		}
	}
	return hits
}

// match returns the first marker found in line, or "".
func match(line string) string {
	for _, w := range wordMarkers {
		if hasWord(line, w) {
			return w
		}
	}
	for _, m := range literalMarkers {
		if strings.Contains(line, m) {
			return m
		}
	}
	lower := strings.ToLower(line)
	for _, m := range foldMarkers {
		if strings.Contains(lower, m) {
			return m
		}
	}
	trimmed := strings.TrimSpace(line)
	if trimmed == "..." || trimmed == "...;" {
		return "... statement"
	}
	return ""
}

func hasWord(s, w string) bool {
	for i := 0; ; {
		j := strings.Index(s[i:], w)
		if j < 0 {
			return false
		}
		start, end := i+j, i+j+len(w)
		if (start == 0 || !identByte(s[start-1])) && (end == len(s) || !identByte(s[end])) {
			return true
		}
		i = start + 1
	}
}

func identByte(c byte) bool {
	return c == '_' || c >= '0' && c <= '9' || c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z'
}
