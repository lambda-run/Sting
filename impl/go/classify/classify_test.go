package classify

import (
	"bufio"
	"os"
	"path"
	"strings"
	"testing"
	"time"

	"github.com/lambda-run/Sting/types"
)

// staticEnv is the fixed environment declared by the "#!" header lines of
// spec/vectors/classify.tsv.
type staticEnv struct {
	commands, aliases, functions map[string]struct{}
	paths                        map[string]bool // cleaned path -> is directory
	exec                         map[string]bool
}

func (e *staticEnv) Command(name string) CmdKind {
	k := fixedKind(name, e.aliases, e.functions)
	if k != CmdNone {
		return k
	}
	_, ok := e.commands[name]
	if ok {
		return CmdFile
	}
	return CmdNone
}

func (e *staticEnv) Executable(p string) bool { return e.exec[path.Clean(p)] }

func (e *staticEnv) Exists(p string) bool {
	exists, _ := staticFS{e}.stat(p)
	return exists
}

func (e *staticEnv) GlobMatches(pattern string) bool { return globMatches(staticFS{e}, pattern) }

type staticFS struct{ e *staticEnv }

func (f staticFS) names(dir string) []string {
	if dir == "" {
		dir = "."
	}
	dir = path.Clean(dir)
	var out []string
	for p := range f.e.paths {
		if path.Dir(p) == dir {
			out = append(out, path.Base(p))
		}
	}
	return out
}

func (f staticFS) stat(p string) (exists, isDir bool) {
	p = path.Clean(p)
	if p == "." {
		return true, true
	}
	isDir, exists = f.e.paths[p]
	return exists, isDir
}

type vector struct {
	line                         int
	input, route, reason, detail string
}

func unescape(s string) string {
	return strings.NewReplacer(`\\`, `\`, `\n`, "\n", `\t`, "\t").Replace(s)
}

func loadVectors(t testing.TB) (*staticEnv, []vector) {
	t.Helper()
	f, err := os.Open("../../../spec/vectors/classify.tsv")
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	env := &staticEnv{paths: map[string]bool{}, exec: map[string]bool{}}
	var vs []vector
	sc := bufio.NewScanner(f)
	n := 0
	for sc.Scan() {
		n++
		line := sc.Text()
		if strings.HasPrefix(line, "#!") {
			key, val, _ := strings.Cut(line[2:], "\t")
			names := strings.Fields(val)
			switch key {
			case "commands":
				env.commands = toSet(names)
			case "aliases":
				env.aliases = toSet(names)
			case "functions":
				env.functions = toSet(names)
			case "files":
				for _, p := range names {
					isDir := strings.HasSuffix(p, "/")
					isExec := strings.HasSuffix(p, "*")
					p = path.Clean(strings.TrimRight(p, "/*"))
					env.paths[p] = isDir
					env.exec[p] = isExec
				}
			default:
				t.Fatalf("line %d: unknown header %q", n, key)
			}
			continue
		}
		if strings.HasPrefix(line, "#") || line == "" {
			continue
		}
		cols := strings.Split(line, "\t")
		if len(cols) != 4 {
			t.Fatalf("line %d: %d columns", n, len(cols))
		}
		vs = append(vs, vector{n, unescape(cols[0]), cols[1], cols[2], cols[3]})
	}
	if sc.Err() != nil {
		t.Fatal(sc.Err())
	}
	return env, vs
}

func TestConformance(t *testing.T) {
	env, vs := loadVectors(t)
	if len(vs) < 80 {
		t.Fatalf("only %d vectors", len(vs))
	}
	for _, v := range vs {
		got := Classify(types.Input{Text: v.input}, env)
		ok := string(got.Route) == v.route && string(got.Reason) == v.reason &&
			(v.detail == "*" || got.Detail == v.detail)
		if !ok {
			t.Errorf("classify.tsv:%d %q = %s/%s %q, want %s/%s %q", v.line, v.input,
				got.Route, got.Reason, got.Detail, v.route, v.reason, v.detail)
		}
	}
}

func TestForce(t *testing.T) {
	env, _ := loadVectors(t)
	for _, f := range []types.Route{types.RouteShell, types.RouteLLM} {
		got := Classify(types.Input{Text: "for f in", Force: f}, env)
		if got.Route != f || got.Reason != types.ReasonForced {
			t.Errorf("force %s: %+v", f, got)
		}
	}
}

func TestCommandsAndRules(t *testing.T) {
	env, _ := loadVectors(t)
	tests := []struct {
		in       string
		route    types.Route
		reason   types.Reason
		detail   string
		commands []string
	}{
		// nesting, source order, dynamic words as source bytes
		{"echo $(git rev-parse HEAD) | sort", types.RouteShell, types.ReasonResolved, "", []string{"echo", "git", "sort"}},
		{"cat < <(ls) && \"$X\" -v", types.RouteShell, types.ReasonResolved, "", []string{"cat", "ls", `"$X"`}},
		{"diff <(ls) <(nope)", types.RouteLLM, types.ReasonUnresolved, "diff", []string{"diff", "ls", "nope"}},
		{"x=`frob`", types.RouteLLM, types.ReasonUnresolved, "frob", []string{"frob"}},
		{"local -a x; let i++; declare -A m", types.RouteShell, types.ReasonResolved, "", []string{"local", "let", "declare"}},
		{"nameref r", types.RouteLLM, types.ReasonUnresolved, "nameref", []string{"nameref"}},
		{"coproc ls; time cat; ! ls", types.RouteShell, types.ReasonResolved, "", []string{"ls", "cat", "ls"}},
		{"case x in y) ls;; esac; until false; do frob; done", types.RouteLLM, types.ReasonUnresolved, "frob", []string{"ls", "false", "frob"}},
		// function bodies are not run; names count only after the definition
		{"g() { frob; }; g", types.RouteShell, types.ReasonResolved, "", []string{"g"}},
		{"g; g() { ls; }", types.RouteLLM, types.ReasonUnresolved, "g", []string{"g"}},
		{"function h { ls; }", types.RouteShell, types.ReasonResolved, "", nil},
		// question: last word, glob, word count
		{"ls README.m?", types.RouteShell, types.ReasonResolved, "", []string{"ls"}},
		{"ls nothing.m?", types.RouteLLM, types.ReasonQuestion, "nothing.m?", []string{"ls"}},
		{"ls $(ls why?)", types.RouteShell, types.ReasonResolved, "", []string{"ls", "ls"}},
		{"ls \"why?\"", types.RouteShell, types.ReasonResolved, "", []string{"ls"}},
		// prose: redirections, quoting, existing files, flags, echo
		{"make the tests > log", types.RouteShell, types.ReasonResolved, "", []string{"make"}},
		{"make 'the' tests", types.RouteShell, types.ReasonResolved, "", []string{"make"}},
		{"make -j the", types.RouteShell, types.ReasonResolved, "", []string{"make"}},
		{"printf the end", types.RouteShell, types.ReasonResolved, "", []string{"printf"}},
		{"ls && sort The. docs", types.RouteLLM, types.ReasonProse, "The.", []string{"ls", "sort"}},
		{"export -x the", types.RouteShell, types.ReasonResolved, "", []string{"export"}},
		{"export a=1 the", types.RouteShell, types.ReasonResolved, "", []string{"export"}},
		{"X=1 make it", types.RouteLLM, types.ReasonProse, "it", []string{"make"}},
		// incomplete: commands from the recovered file
		{"ls && frob \"x", types.RouteLLM, types.ReasonUnresolved, "frob", []string{"ls", "frob"}},
		{"ls $(cat", types.RouteMore, types.ReasonIncomplete, "", []string{"ls", "cat"}},
		{"cat <<EOF\nhi", types.RouteMore, types.ReasonIncomplete, "", []string{"cat"}},
		{"say\"hi", types.RouteLLM, types.ReasonContraction, "say\"hi", nil},
		{"'hi", types.RouteMore, types.ReasonIncomplete, "", []string{"'hi"}},
		{"frob; cat <<EOF | wc\nhi", types.RouteLLM, types.ReasonUnresolved, "frob", []string{"frob", "cat", "wc"}},
		{"for f in *; do cat <<EOF\nx\n", types.RouteMore, types.ReasonIncomplete, "", []string{"cat"}},
		// "$ " prefix and comments
		{"$ frob the", types.RouteShell, types.ReasonForced, "", nil},
		{"$ echo 'x", types.RouteMore, types.ReasonIncomplete, "", nil},
		{"  # hi\n# there", types.RouteLLM, types.ReasonComment, "", nil},
		{"ls # what?", types.RouteShell, types.ReasonResolved, "", []string{"ls"}},
	}
	for _, tc := range tests {
		got := Classify(types.Input{Text: tc.in}, env)
		if got.Route != tc.route || got.Reason != tc.reason || got.Detail != tc.detail || strings.Join(got.Commands, "\x00") != strings.Join(tc.commands, "\x00") {
			t.Errorf("%q = %s/%s %q %q, want %s/%s %q %q", tc.in, got.Route, got.Reason, got.Detail, got.Commands, tc.route, tc.reason, tc.detail, tc.commands)
		}
	}
}

func TestSyntaxErrorDetail(t *testing.T) {
	env, _ := loadVectors(t)
	got := Classify(types.Input{Text: "ls )"}, env)
	want := "1:4: a command can only contain words and redirects; encountered `)`"
	if got.Detail != want {
		t.Fatalf("detail %q, want %q", got.Detail, want)
	}
}

func TestMatchPattern(t *testing.T) {
	tests := []struct {
		pat, name string
		want      bool
	}{
		{"*", "abc", true},
		{"a*c", "abbbc", true},
		{"a*c", "abbb", false},
		{"*.go", "main.go", true},
		{"?", "é", true},
		{"??", "é", false},
		{"[abc]x", "bx", true},
		{"[!abc]x", "bx", false},
		{"[^abc]x", "dx", true},
		{"[a-c]", "d", false},
		{"[]]", "]", true},
		{"[!]]", "a", true},
		{"[[:digit:]][[:upper:]]", "7Q", true},
		{"[[:digit:]]", "x", false},
		{"[", "[", true},
		{"[ab", "[ab", true},
		{`\*`, "*", true},
		{`\*`, "a", false},
		{`a\`, `a\`, true},
		{"*a*b*", "xaxxbx", true},
		{"*a*b*", "xbxxax", false},
	}
	for _, tc := range tests {
		got := matchPattern(tc.pat, tc.name)
		if got != tc.want {
			t.Errorf("matchPattern(%q, %q) = %v", tc.pat, tc.name, got)
		}
	}
}

func writeFile(t *testing.T, p string, mode os.FileMode) {
	t.Helper()
	err := os.WriteFile(p, []byte("#!/bin/sh\n"), mode)
	if err != nil {
		t.Fatal(err)
	}
}

func TestHostEnv(t *testing.T) {
	root := t.TempDir()
	bin := root + "/bin"
	work := root + "/work"
	for _, d := range []string{bin, work, work + "/sub", work + "/.hidden"} {
		err := os.Mkdir(d, 0o755)
		if err != nil {
			t.Fatal(err)
		}
	}
	writeFile(t, bin+"/tool", 0o755)
	writeFile(t, bin+"/data", 0o644)
	writeFile(t, work+"/run.sh", 0o755)
	writeFile(t, work+"/notes.txt", 0o644)
	writeFile(t, work+"/.env", 0o644)

	h := NewHostEnv(State{Cwd: work, Path: bin, Aliases: []string{"ll"}, Functions: []string{"gco"}})
	kinds := map[string]CmdKind{"tool": CmdFile, "data": CmdNone, "missing": CmdNone, "ll": CmdAlias, "gco": CmdFunction, "if": CmdKeyword, "cd": CmdBuiltin, "sub": CmdNone}
	for name, want := range kinds {
		got := h.Command(name)
		if got != want {
			t.Errorf("Command(%q) = %s, want %s", name, got, want)
		}
	}

	// A new executable appears. Between Updates the directory mtimes are
	// re-checked at most once per statInterval, so the cached miss stands;
	// Update (after every shell command) forces the re-check.
	time.Sleep(10 * time.Millisecond)
	writeFile(t, bin+"/missing", 0o755)
	h.mu.Lock()
	fresh := time.Since(h.checked) < statInterval-100*time.Millisecond
	h.mu.Unlock()
	if fresh && h.Command("missing") != CmdNone {
		t.Error("PATH directories re-stat'ed within statInterval")
	}
	h.Update(State{Cwd: work, Path: bin, Aliases: []string{"ll"}, Functions: []string{"gco"}})
	if h.Command("missing") != CmdFile {
		t.Error("cache not invalidated by PATH directory mtime after Update")
	}
	// PATH change.
	h.Update(State{Cwd: work, Path: work})
	if h.Command("tool") != CmdNone || h.Command("run.sh") != CmdFile || h.Command("ll") != CmdNone {
		t.Error("Update did not replace PATH/aliases")
	}
	// Empty PATH entry = cwd.
	h.Update(State{Cwd: work, Path: bin + ":"})
	if h.Command("run.sh") != CmdFile {
		t.Error("empty PATH entry is not the cwd")
	}
	h.Update(State{Cwd: work + "/sub", Path: bin + ":"})
	if h.Command("run.sh") != CmdNone || h.Command("tool") != CmdFile {
		t.Error("cwd change did not invalidate relative PATH lookup")
	}
	h.Update(State{Cwd: work, Path: bin + ":"})
	if h.Command("run.sh") != CmdFile {
		t.Error("returning cwd did not resolve relative PATH")
	}

	if !h.Executable("./run.sh") || !h.Executable(work+"/run.sh") || h.Executable("notes.txt") || h.Executable("sub") || h.Executable("nope") {
		t.Error("Executable")
	}
	if !h.Exists("sub") || !h.Exists(".env") || h.Exists("nope") {
		t.Error("Exists")
	}
	globs := map[string]bool{
		"*.txt": true, "*.md": false, "su?/": true, "run.s?/": false, "*env": false, ".e*": true,
		".hid*/": true, "*/": true, work + "/n?tes.txt": true, "s[a-u]b": true, "s[!u]b": false,
		"sub/*": false, "nope/x?": false,
	}
	for p, want := range globs {
		got := h.GlobMatches(p)
		if got != want {
			t.Errorf("GlobMatches(%q) = %v, want %v", p, got, want)
		}
	}

	r := Classify(types.Input{Text: "./run.sh && tool"}, NewHostEnv(State{Cwd: work, Path: bin}))
	if r.Route != types.RouteShell {
		t.Errorf("host classify: %+v", r)
	}
}

func BenchmarkVectors(b *testing.B) {
	env, vs := loadVectors(b)
	b.ResetTimer()
	for range b.N {
		for _, v := range vs {
			Classify(types.Input{Text: v.input}, env)
		}
	}
	b.ReportMetric(float64(b.Elapsed().Nanoseconds())/float64(b.N*len(vs)), "ns/vector")
}

// BenchmarkVectorsHost classifies the vectors against the real host: the
// process's PATH and a temporary cwd.
func BenchmarkVectorsHost(b *testing.B) {
	_, vs := loadVectors(b)
	env := NewHostEnv(State{Cwd: b.TempDir(), Path: os.Getenv("PATH")})
	b.ResetTimer()
	for range b.N {
		for _, v := range vs {
			Classify(types.Input{Text: v.input}, env)
		}
	}
	b.ReportMetric(float64(b.Elapsed().Nanoseconds())/float64(b.N*len(vs)), "ns/vector")
}
