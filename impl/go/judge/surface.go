package judge

import (
	"bytes"
	"fmt"
	"regexp"
	"strings"
)

// declPrefixes start a declaration line in common languages (after
// leading whitespace).
var declPrefixes = []string{
	"def ", "async def ", "class ", // Python
	"func ",                                                                      // Go
	"fn ", "pub fn ", "pub(crate) fn ", "pub struct ", "pub enum ", "pub trait ", // Rust
	"struct ", "enum ", "trait ", "interface ", "type ",
	"function ", "async function ", "export ", "module.exports", "exports.", // JavaScript/TypeScript
	"public ", "protected ", // Java, C#, PHP
	"sub ", // Perl
}

// cliMarkers are lines that define a command-line interface.
var cliMarkers = []string{"add_argument(", "add_parser(", "add_subparsers(", "flag.", "__name__ == \"__main__\"", "__name__ == '__main__'", "process.argv", "sys.argv", "getopt"}

// cDecl matches an unindented C-style function definition or prototype
// ("int f(", "static char *g(") and shell functions ("name() {").
var cDecl = regexp.MustCompile(`^[A-Za-z_][A-Za-z0-9_ \t\*]*[ \t\*]?[A-Za-z_][A-Za-z0-9_]*[ \t]*\(`)

// surface lists the declaration and CLI-definition lines of a file with
// their line numbers: enough to call the code, none of its bodies.
// Multi-line signatures continue until their brackets balance (at most
// 12 lines).
func surface(path string, lines [][]byte) string {
	var b strings.Builder
	for i := 0; i < len(lines); i++ {
		if !declaration(lines[i]) {
			continue
		}
		depth := 0
		for j := i; j < len(lines) && j < i+12; j++ {
			fmt.Fprintf(&b, "%6d\t%s\n", j+1, lines[j])
			depth += bytes.Count(lines[j], []byte("(")) + bytes.Count(lines[j], []byte("[")) -
				bytes.Count(lines[j], []byte(")")) - bytes.Count(lines[j], []byte("]"))
			if depth <= 0 {
				i = j
				break
			}
		}
		i = docstring(&b, lines, i)
	}
	if b.Len() == 0 {
		return ""
	}
	return "=== " + path + "\n" + b.String()
}

// docstring keeps the Python docstring block right after a def/class line:
// a """…""" / '''…''' / "…" / '…' literal is specification the verifier needs,
// not an implementation body. Returns the last docstring line index.
func docstring(b *strings.Builder, lines [][]byte, i int) int {
	j := i + 1
	if j >= len(lines) || len(bytes.TrimSpace(lines[j])) == 0 {
		return i
	}
	t := bytes.TrimSpace(lines[j])
	var q []byte
	for _, c := range [][]byte{[]byte(`"""`), []byte(`'''`), []byte(`"`), []byte(`'`)} {
		if bytes.HasPrefix(t, c) {
			q = c
			break
		}
	}
	if q == nil {
		return i
	}
	// A single-line string closes on the same line; a triple-quoted block can
	// also close on the same line when the quote appears twice.
	if bytes.Count(t, q) >= 2 || (len(q) == 1 && bytes.HasSuffix(t, q) && len(t) > len(q)) {
		fmt.Fprintf(b, "%6d\t%s\n", j+1, lines[j])
		return j
	}
	for k := j; k < len(lines) && k < j+12; k++ {
		fmt.Fprintf(b, "%6d\t%s\n", k+1, lines[k])
		if bytes.Contains(bytes.TrimSpace(lines[k]), q) && k > j {
			return k
		}
	}
	return i
}

func declaration(line []byte) bool {
	t := string(bytes.TrimLeft(line, " \t"))
	for _, p := range declPrefixes {
		if strings.HasPrefix(t, p) {
			return true
		}
	}
	for _, m := range cliMarkers {
		if strings.Contains(t, m) {
			return true
		}
	}
	s := string(line)
	if strings.HasPrefix(s, " ") || strings.HasPrefix(s, "\t") {
		return false
	}
	for _, kw := range []string{"if", "for", "while", "switch", "return", "else"} {
		if strings.HasPrefix(s, kw+" ") || strings.HasPrefix(s, kw+"(") {
			return false
		}
	}
	return cDecl.MatchString(s)
}
