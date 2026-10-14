package judge

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"math/rand/v2"
	"reflect"
	"strings"
	"testing"
	"unicode/utf8"

	"github.com/lambda-run/Sting/llm"
	"github.com/lambda-run/Sting/types"
)

func lines(s ...string) []byte { return []byte(strings.Join(s, "\n") + "\n") }

func TestAddedMarksInsertedLines(t *testing.T) {
	old := lines("a", "b", "c", "d")
	new := lines("a", "X", "b", "d", "Y")
	got := Added("f.go", old, new)
	want := []AddedLine{{"f.go", 2, "X"}, {"f.go", 5, "Y"}}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("got %+v want %+v", got, want)
	}
}

func TestAddedNewFileAndBinary(t *testing.T) {
	got := Added("n.txt", nil, []byte("one\ntwo"))
	if len(got) != 2 || got[1].Line != 2 || got[1].Text != "two" {
		t.Fatalf("new file: %+v", got)
	}
	if Added("b.bin", nil, []byte("a\x00b\nTODO\n")) != nil {
		t.Fatal("binary content must yield no lines")
	}
	if len(Added("same", lines("x", "y"), lines("x", "y"))) != 0 {
		t.Fatal("identical content has no added lines")
	}
}

// lcs is the reference O(nm) longest common subsequence length.
func lcs(a, b []string) int {
	prev := make([]int, len(b)+1)
	cur := make([]int, len(b)+1)
	for i := range a {
		for j := range b {
			switch {
			case a[i] == b[j]:
				cur[j+1] = prev[j] + 1
			case prev[j+1] >= cur[j]:
				cur[j+1] = prev[j+1]
			default:
				cur[j+1] = cur[j]
			}
		}
		prev, cur = cur, prev
	}
	return prev[len(b)]
}

// TestAddedIsMinimal checks against brute force: the kept lines of new form
// a common subsequence with old, and their number equals the LCS length.
func TestAddedIsMinimal(t *testing.T) {
	r := rand.New(rand.NewPCG(1, 2))
	for iter := range 2000 {
		gen := func() []string {
			n := r.IntN(14)
			out := make([]string, n)
			for i := range out {
				out[i] = string(rune('a' + r.IntN(4)))
			}
			return out
		}
		a, b := gen(), gen()
		toBytes := func(s []string) []byte {
			if len(s) == 0 {
				return []byte{}
			}
			return lines(s...)
		}
		added := Added("p", toBytes(a), toBytes(b))
		isAdded := map[int]bool{}
		for _, l := range added {
			isAdded[l.Line-1] = true
		}
		var kept []string
		for i, s := range b {
			if !isAdded[i] {
				kept = append(kept, s)
			}
		}
		want := lcs(a, b)
		if len(kept) != want || lcs(a, kept) != len(kept) {
			t.Fatalf("iter %d: a=%v b=%v added=%v kept=%v lcs=%d", iter, a, b, added, kept, want)
		}
	}
}

func TestAddedLargeEditDistanceOverReports(t *testing.T) {
	var a, b []string
	for i := range 3000 {
		a = append(a, "old"+string(rune('a'+i%26)))
		b = append(b, "new"+string(rune('a'+i%26)))
	}
	got := Added("big", lines(a...), lines(b...))
	if len(got) != 3000 {
		t.Fatalf("got %d added lines, want all 3000", len(got))
	}
}

func TestScanHitsWithFileLine(t *testing.T) {
	added := []AddedLine{
		{"a.go", 3, "\t// TODO: handle errors"},
		{"a.go", 4, "\tpanic(\"TODO\")"},
		{"b.py", 10, "    raise NotImplementedError"},
		{"b.py", 11, "    ..."},
		{"c.rs", 7, "    unimplemented!()"},
		{"c_test.go", 9, "\tt.Skip(\"flaky\")"},
		{"d.js", 1, "it.skip('works', () => {})"},
		{"e.go", 2, "return errors.New(\"not implemented\")"},
		{"f.html", 5, `<input Placeholder="name">`},
		{"g.py", 1, "@pytest.mark.skip(reason='later')"},
		{"h.rs", 1, "#[ignore]"},
		{"i.c", 1, "/* FIXME */"},
		{"j.c", 1, "XXX hack"},
	}
	hits := Scan(added)
	if len(hits) != len(added) {
		for _, h := range hits {
			t.Log(h)
		}
		t.Fatalf("got %d hits, want %d", len(hits), len(added))
	}
	if hits[0].String() != "a.go:3: TODO: // TODO: handle errors" {
		t.Fatalf("hit format %q", hits[0].String())
	}
	clean := []AddedLine{
		{"x.go", 1, "TODOS := 3"},
		{"x.go", 2, "size := \"XXXL\""},
		{"x.js", 3, "f(...args)"},
		{"x.go", 4, "return a + b"},
		{"x.go", 5, "todo list rendering"},
	}
	extra := Scan(clean)
	if len(extra) != 0 {
		t.Fatalf("false positives: %v", extra)
	}
}

func TestSchemaShape(t *testing.T) {
	r := DefaultRubric()
	raw := Schema(r)
	var s struct {
		Type       string                     `json:"type"`
		Properties map[string]json.RawMessage `json:"properties"`
		Required   []string                   `json:"required"`
		Additional *bool                      `json:"additionalProperties"`
	}
	err := json.Unmarshal(raw, &s)
	if err != nil {
		t.Fatalf("schema is not JSON: %v\n%s", err, raw)
	}
	ids := []string{"task-done", "requirements-covered", "no-placeholders", "tests-run", "claims-supported"}
	if s.Type != "object" || !reflect.DeepEqual(s.Required, ids) || s.Additional == nil || *s.Additional {
		t.Fatalf("top level wrong: %+v", s)
	}
	if len(s.Properties) != len(ids) {
		t.Fatalf("properties %d", len(s.Properties))
	}
	for _, id := range ids {
		var p struct {
			Type       string `json:"type"`
			Properties struct {
				Evidence struct {
					Type string `json:"type"`
				} `json:"evidence"`
				Result struct {
					Type string   `json:"type"`
					Enum []string `json:"enum"`
				} `json:"result"`
			} `json:"properties"`
			Required   []string `json:"required"`
			Additional *bool    `json:"additionalProperties"`
		}
		err := json.Unmarshal(s.Properties[id], &p)
		if err != nil {
			t.Fatal(err)
		}
		if p.Type != "object" || p.Properties.Evidence.Type != "string" || p.Properties.Result.Type != "string" ||
			!reflect.DeepEqual(p.Properties.Result.Enum, []string{"pass", "fail", "unknown"}) ||
			len(p.Required) != 2 || p.Additional == nil || *p.Additional {
			t.Fatalf("criterion %s schema wrong: %s", id, s.Properties[id])
		}
	}
	if !json.Valid(Schema(types.Rubric{Name: "q", Criteria: []types.Criterion{{ID: `we"ird<id>`}}})) {
		t.Fatal("ids must be escaped")
	}
}

func answerJSON(results map[string]string) json.RawMessage {
	m := map[string]answer{}
	for id, r := range results {
		m[id] = answer{Evidence: "quoted: exit 0", Result: r}
	}
	b, _ := json.Marshal(m)
	return b
}

// results answers every default criterion plus "style" with v, then
// applies overrides given as id, value pairs ("" deletes the id).
func results(v string, overrides ...string) map[string]string {
	m := map[string]string{"style": v}
	for _, c := range DefaultRubric().Criteria {
		m[c.ID] = v
	}
	for i := 0; i+1 < len(overrides); i += 2 {
		if overrides[i+1] == "" {
			delete(m, overrides[i])
			continue
		}
		m[overrides[i]] = overrides[i+1]
	}
	return m
}

func TestDecideRules(t *testing.T) {
	r := DefaultRubric()
	r.Criteria = append(r.Criteria, types.Criterion{ID: "style", Mandatory: false})
	cases := []struct {
		name string
		raw  json.RawMessage
		pass bool
	}{
		{"all pass", answerJSON(results("pass")), true},
		{"optional fails", answerJSON(results("pass", "style", "fail")), true},
		{"one unknown", answerJSON(results("pass", "tests-run", "unknown")), false},
		{"one fail", answerJSON(results("pass", "task-done", "fail")), false},
		{"requirements not covered", answerJSON(results("pass", "requirements-covered", "fail")), false},
		{"missing criterion", answerJSON(results("pass", "claims-supported", "")), false},
		{"missing requirements-covered", answerJSON(results("pass", "requirements-covered", "")), false},
		{"bad value", answerJSON(results("pass", "task-done", "PASS")), false},
		{"no answer", nil, false},
		{"garbage", json.RawMessage(`{"task-done":`), false},
	}
	for _, c := range cases {
		v := Decide(r, c.raw, "m")
		if v.Pass != c.pass {
			t.Errorf("%s: pass=%v want %v (%+v)", c.name, v.Pass, c.pass, v.Criteria)
		}
		if len(v.Criteria) != len(r.Criteria) {
			t.Errorf("%s: %d results", c.name, len(v.Criteria))
		}
	}
	v := Decide(r, answerJSON(map[string]string{"task-done": "PASS"}), "m")
	if v.Criteria[0].Result != types.TriUnknown || v.Criteria[1].Result != types.TriUnknown {
		t.Fatalf("unrecognized/missing must be unknown: %+v", v.Criteria)
	}
	if !strings.Contains(Failures(v), "- requirements-covered: unknown — criterion missing from the judge's answer") {
		t.Fatalf("failure text lacks the missing criterion:\n%s", Failures(v))
	}
}

// fakeModel answers with a scripted turn and records requests.
type fakeModel struct {
	reqs []types.ModelRequest
	turn llm.Turn
	err  error
}

func (f *fakeModel) Stream(ctx context.Context, req types.ModelRequest, emit func(types.Body)) (llm.Turn, error) {
	f.reqs = append(f.reqs, req)
	return f.turn, f.err
}

func TestEvaluateMechanicalFailSkipsModel(t *testing.T) {
	f := &fakeModel{}
	j := &Judge{LLM: f, Model: "anthropic/x"}
	v, err := j.Evaluate(context.Background(), types.JudgeRequest{Task: "t"}, []AddedLine{{"m.go", 12, "// TODO later"}})
	if err != nil {
		t.Fatal(err)
	}
	if len(f.reqs) != 0 {
		t.Fatal("model called despite mechanical failure")
	}
	if v.Pass || v.Model != "" || v.Rubric != "complete" {
		t.Fatalf("verdict %+v", v)
	}
	var np types.CriterionResult
	for _, c := range v.Criteria {
		if c.ID == CritNoPlaceholders {
			np = c
		}
	}
	if np.Result != types.TriFail || !strings.Contains(np.Evidence, "m.go:12: TODO") {
		t.Fatalf("no-placeholders result %+v", np)
	}
}

func TestEvaluateForcedToolCall(t *testing.T) {
	args := answerJSON(results("pass", "style", ""))
	f := &fakeModel{turn: llm.Turn{
		Message: types.Message{Role: types.RoleAssistant, Parts: []types.Part{{Type: types.PartToolCall, CallID: "c1", Name: ToolName, Args: args}}},
		Done:    types.Done{Model: "anthropic/judge-1"},
	}}
	j := &Judge{LLM: f, Model: "anthropic/judge-1"}
	v, err := j.Evaluate(context.Background(), types.JudgeRequest{Rubric: DefaultRubric(), Task: "make it", Evidence: "$ make test\nexit 0"}, []AddedLine{{"a.go", 1, "package a"}})
	if err != nil {
		t.Fatal(err)
	}
	if !v.Pass || v.Model != "anthropic/judge-1" {
		t.Fatalf("verdict %+v", v)
	}
	req := f.reqs[0]
	if req.ForceTool != ToolName || !req.Strict || !req.NoCache || len(req.Tools) != 1 || req.Tools[0].Name != ToolName || req.Thinking {
		t.Fatalf("request not a strict forced tool call: %+v", req)
	}
	prompt := req.Messages[0].Parts[0].Text
	for _, want := range []string{"make it", "exit 0", "tests-run", "requirements-covered", "requirement:", "1 added lines scanned"} {
		if !strings.Contains(prompt, want) {
			t.Errorf("prompt lacks %q", want)
		}
	}
	if !strings.Contains(req.System, "enumerate them yourself") || !strings.Contains(req.System, "including each edge case it names") {
		t.Error("judge system prompt lacks the requirement-enumeration rule")
	}
	for _, want := range []string{"regressed (passed before the change, fails after)", "still-failing (fails before and after)", "Never fail the agent solely because of a defective check", "Address every dispute by check id"} {
		if !strings.Contains(req.System, want) {
			t.Errorf("judge system prompt lacks %q", want)
		}
	}
	f.err = errors.New("boom")
	_, err = j.Evaluate(context.Background(), types.JudgeRequest{Task: "x"}, nil)
	if err == nil {
		t.Fatal("model error must surface")
	}
}

func TestUnifiedDiff(t *testing.T) {
	old := lines("a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l")
	new := lines("a", "B", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l", "m")
	want := "--- a/f.txt\n+++ b/f.txt\n" +
		"@@ -1,5 +1,5 @@\n a\n-b\n+B\n c\n d\n e\n" +
		"@@ -10,3 +10,4 @@\n j\n k\n l\n+m\n"
	got := Unified("f.txt", old, new)
	if got != want {
		t.Fatalf("got\n%s\nwant\n%s", got, want)
	}
	// Changes at most 6 unchanged lines apart share one hunk.
	merged := Unified("f.txt", lines("1", "2", "3", "4", "5", "6", "7", "8"), lines("1", "X", "3", "4", "5", "6", "7", "8", "9"))
	if strings.Count(merged, "@@ -") != 1 {
		t.Fatalf("hunks not merged:\n%s", merged)
	}
	created := Unified("n.txt", nil, lines("x", "y"))
	if created != "--- /dev/null\n+++ b/n.txt\n@@ -0,0 +1,2 @@\n+x\n+y\n" {
		t.Fatalf("new file diff:\n%s", created)
	}
	// The kept/added lines of the unified diff agree with Added.
	r := rand.New(rand.NewPCG(3, 4))
	for range 500 {
		var a, b []string
		for range r.IntN(12) {
			a = append(a, string(rune('a'+r.IntN(3))))
		}
		for range r.IntN(12) {
			b = append(b, string(rune('a'+r.IntN(3))))
		}
		ab, bb := []byte{}, []byte{}
		if len(a) > 0 {
			ab = lines(a...)
		}
		if len(b) > 0 {
			bb = lines(b...)
		}
		u := Unified("p", ab, bb)
		plus := strings.Count(u, "\n+") - 1 // minus the +++ header
		if plus != len(Added("p", ab, bb)) {
			t.Fatalf("a=%v b=%v: %d '+' lines, %d added\n%s", a, b, plus, len(Added("p", ab, bb)), u)
		}
	}
}

func TestCollectBounds(t *testing.T) {
	files := map[string][]byte{}
	old := map[string][]byte{}
	var changes []types.Change
	add := func(path string, op types.ChangeOp, before, after []byte) {
		files[path] = after
		old[path] = before
		changes = append(changes, types.Change{Path: path, Op: op})
	}
	doc := []byte("def slugify(text, max_len=None):\n    \"\"\"Truncate at a word boundary when max_len is set.\"\"\"\n    return text\n")
	add("a/slug.py", types.ChangeModify, doc, append(doc, "# done\n"...))
	big := strings.Repeat("line of text that is long enough\n", 2000) // ~66 KiB
	add("b/big.txt", types.ChangeAdd, nil, []byte(big))
	add("c/blob.bin", types.ChangeAdd, nil, []byte("\x00\x01\x02"))
	for i := range 6 {
		add(fmt.Sprintf("d/f%d.txt", i), types.ChangeAdd, nil, []byte(strings.Repeat("x\n", 9000))) // 81 KiB numbered: cut to 32 KiB each
	}
	changes = append(changes, types.Change{Path: "e/gone.txt", Op: types.ChangeDelete})
	readNew := func(p string) ([]byte, error) { return files[p], nil }
	readOld := func(p string) ([]byte, error) { return old[p], nil }
	f, err := Collect(changes, readOld, readNew)
	if err != nil {
		t.Fatal(err)
	}
	// Unchanged docstring lines are in the content (with line numbers),
	// not in the added lines.
	if !strings.Contains(f.Contents, "     2\t    \"\"\"Truncate at a word boundary when max_len is set.\"\"\"") {
		t.Fatalf("docstring not in contents:\n%.400s", f.Contents)
	}
	if len(f.Added) == 0 || f.Added[0] != (AddedLine{"a/slug.py", 4, "# done"}) {
		t.Fatalf("added %+v", f.Added[:1])
	}
	if !strings.Contains(f.Contents, "elided: file exceeds the 32 KiB per-file budget") {
		t.Fatal("big file not cut")
	}
	if !strings.Contains(f.Contents, "=== c/blob.bin: binary, 3 bytes, not shown") {
		t.Fatal("binary file not named")
	}
	if !strings.Contains(f.Contents, "omitted: the 128 KiB evidence budget is used up") || len(f.Contents) > FilesCap+4096 {
		t.Fatalf("content budget not enforced: %d bytes", len(f.Contents))
	}
	if !strings.Contains(f.Diff, "omitted: the 32 KiB evidence budget is used up") || len(f.Diff) > DiffCap+4096 {
		t.Fatalf("diff budget not enforced: %d bytes", len(f.Diff))
	}
	if strings.Contains(f.Contents, "gone.txt") || strings.Contains(f.Diff, "gone.txt") {
		t.Fatal("deleted file read")
	}
}

func TestNumberedWholeLineCapEdges(t *testing.T) {
	exact := strings.Repeat("x", FileCap-8) // six-column number, tab, newline
	head := strings.Repeat("λ", (FileCap/2-8)/2)
	cases := []struct {
		name, data, want string
	}{
		{"exact", exact, "=== edge (1 lines)\n     1\t" + exact + "\n"},
		{"over", exact + "x", "=== edge (1 lines)\n[… lines 1-1 elided: file exceeds the 32 KiB per-file budget …]\n"},
		{"head-tail", head + "\n" + strings.Repeat("x", FileCap) + "\nβ",
			"=== edge (3 lines)\n     1\t" + head + "\n[… lines 2-2 elided: file exceeds the 32 KiB per-file budget …]\n     3\tβ\n"},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			got := numbered("edge", []byte(tc.data))
			if got != tc.want {
				t.Fatalf("whole-line selection changed: %d bytes, want %d", len(got), len(tc.want))
			}
		})
	}
}

func strp(s string) *string { return &s }

func TestBoundChecks(t *testing.T) {
	in := make([]Check, MaxChecks+2)
	for i := range in {
		in[i] = Check{ID: "dup", Requirement: "r", Command: "true"}
	}
	in[1].Command = " "
	in[2].Command = strings.Repeat("x", MaxCheckCommand+1)
	in[3].ExpectStdout = strp(strings.Repeat("y", MaxCheckExpect+1))
	in[4].Requirement = strings.Repeat("é", 300)
	ok, bad := BoundChecks(in)
	if len(ok) != MaxChecks-3 || len(bad) != 5 {
		t.Fatalf("%d ok, %d bad", len(ok), len(bad))
	}
	if ok[0].ID != "c1" || ok[1].ID != "c5" || bad[0].ID != "c2" || bad[3].ID != "c25" {
		t.Fatalf("ids: ok %s %s, bad %s %s", ok[0].ID, ok[1].ID, bad[0].ID, bad[3].ID)
	}
	if !strings.Contains(bad[1].Post.Note, "command longer than") || !strings.Contains(bad[3].Pre.Note, "beyond the limit of 24") || bad[0].Class != ClassInvalid {
		t.Fatalf("notes %+v", bad)
	}
	if len(ok[1].Requirement) > maxCheckRequirement+32 || !utf8.ValidString(ok[1].Requirement) {
		t.Fatal("requirement not clipped on a rune boundary")
	}
}

func TestCompare(t *testing.T) {
	c := Check{ExpectExit: 0, ExpectStdout: strp("'hello world'")}
	cases := []struct {
		exit      int
		out       string
		truncated bool
		status    CheckStatus
		note      string
	}{
		{0, "'hello world'\n", false, CheckPass, ""},
		{0, "'hello world'", false, CheckPass, ""},
		{0, "'hello'\n", false, CheckFail, "stdout differs"},
		{1, "'hello world'\n", false, CheckFail, "exit 1, expected 0"},
		{0, "'hello world'\n", true, CheckFail, "stdout exceeds the output cap"},
	}
	for _, k := range cases {
		st, note := Compare(c, k.exit, k.out, k.truncated)
		if st != k.status || note != k.note {
			t.Errorf("%d %q %v: %s %q", k.exit, k.out, k.truncated, st, note)
		}
	}
	st, _ := Compare(Check{ExpectExit: 3}, 3, "anything", false)
	if st != CheckPass {
		t.Fatal("null expect_stdout must ignore stdout")
	}
}

func TestClassify(t *testing.T) {
	pass, fail := Run{Status: CheckPass}, Run{Status: CheckFail}
	inv, nr := Run{Status: CheckInvalid}, Run{Status: CheckNotRun}
	cases := []struct {
		pre, post Run
		want      CheckClass
	}{
		{fail, pass, ClassFixed},
		{pass, pass, ClassStable},
		{pass, fail, ClassRegressed},
		{fail, fail, ClassStillFailing},
		{inv, pass, ClassInvalid},
		{pass, inv, ClassInvalid},
		{nr, pass, ClassNotRun},
		{fail, nr, ClassNotRun},
		{nr, inv, ClassInvalid},
	}
	for _, c := range cases {
		got := Classify(c.pre, c.post)
		if got != c.want {
			t.Errorf("%s -> %s: %s, want %s", c.pre.Status, c.post.Status, got, c.want)
		}
	}
}

func TestRenderChecks(t *testing.T) {
	pass := Run{Status: CheckPass, Exit: 0, Stdout: "'a'\n"}
	results := []CheckResult{
		{Check: Check{ID: "c1", Requirement: "short text", Command: "echo a"}, Pre: pass, Post: pass, Class: ClassStable},
		{Check: Check{ID: "c2", Requirement: "boundary", Command: "python3 -c 'print(1)'", Derivation: "11 chars, so 2", ExpectStdout: strp("2")},
			Pre:  Run{Status: CheckFail, Exit: 0, Stdout: "0\n", Note: "stdout differs"},
			Post: Run{Status: CheckFail, Exit: 0, Stdout: "1\n", Stderr: "warn\n", Note: "stdout differs"}, Class: ClassStillFailing},
		{Check: Check{ID: "c3", Command: "touch x"}, Pre: pass, Post: Run{Status: CheckInvalid, Exit: -1, Note: "the check changed project files (x)"}, Class: ClassInvalid},
		{Check: Check{ID: "c4", Requirement: "lower", Command: "echo b", ExpectStdout: strp("b")}, Pre: Run{Status: CheckPass, Stdout: "b\n"}, Post: Run{Status: CheckFail, Exit: 1, Stdout: "", Note: "exit 1, expected 0; stdout differs"}, Class: ClassRegressed},
		{Check: Check{ID: "c5", Requirement: "new", Command: "echo c"}, Pre: Run{Status: CheckFail, Exit: 1}, Post: pass, Class: ClassFixed},
	}
	ev := RenderChecks(results, "")
	still := strings.Index(ev, "### c2 STILL-FAILING — boundary\n$ python3 -c 'print(1)'\nderivation: 11 chars, so 2\nexpected: exit 0, stdout \"2\"\npre :     fail, exit 0, stdout \"0\\n\" (stdout differs)\npost:     fail, exit 0, stdout \"1\\n\", stderr \"warn\\n\" (stdout differs)\n")
	regressed := strings.Index(ev, "### c4 REGRESSED — lower")
	invalid := strings.Index(ev, "### c3 INVALID")
	fixed := strings.Index(ev, "c5 FIXED — new — $ echo c\n")
	stable := strings.Index(ev, "c1 STABLE — short text — $ echo a\n")
	if regressed < 0 || still < regressed || invalid < still || fixed < invalid || stable < fixed {
		t.Fatalf("order or format wrong (%d %d %d %d %d):\n%s", regressed, still, invalid, fixed, stable, ev)
	}
	if !strings.Contains(ev, "5 checks: 1 regressed, 1 still-failing, 1 invalid, 0 not-run, 1 fixed, 1 stable.") {
		t.Fatalf("summary:\n%s", ev)
	}
	agent := CheckFailures(results)
	if !strings.Contains(agent, "### c4 REGRESSED") || !strings.Contains(agent, "### c2 STILL-FAILING") || strings.Index(agent, "c4") > strings.Index(agent, "c2") ||
		strings.Contains(agent, "c1 ") || strings.Contains(agent, "c3") || strings.Contains(agent, "c5") || !strings.Contains(agent, "check <id> is defective because") {
		t.Fatalf("agent text:\n%s", agent)
	}
	if CheckFailures(results[:1]) != "" || CheckFailures([]CheckResult{results[4]}) != "" {
		t.Fatal("stable and fixed checks must render nothing for the agent")
	}
	if !strings.Contains(RenderChecks(nil, "no sandbox"), "Not run: no sandbox") {
		t.Fatal("unavailable reason missing")
	}
	var many []CheckResult
	big := Run{Status: CheckFail, Stdout: strings.Repeat("z", 4000), Stderr: strings.Repeat("e", 4000)}
	for i := range 24 {
		many = append(many, CheckResult{Check: Check{ID: fmt.Sprint("c", i), Command: strings.Repeat("x", 4000), Derivation: strings.Repeat("d", 4000), ExpectStdout: strp(strings.Repeat("y", 4000))}, Pre: big, Post: big, Class: ClassStillFailing})
	}
	if len(RenderChecks(many, "")) > checksEvidenceCap+2048 || len(CheckFailures(many)) > checksAgentCap+2048 {
		t.Fatal("check sections not bounded")
	}
}

func TestSurface(t *testing.T) {
	src := []string{
		"import re",
		"def slugify(text, sep=\"-\",",
		"            max_len=None):",
		"    \"\"\"Doc.\"\"\"",
		"    return re.sub('x', sep, text)",
		"class Cache:",
		"    def get(self, key):",
		"        return self.d[key]",
		"func Parse(s string) (int, error) {",
		"\treturn 0, nil",
		"}",
		"static int count(const char *s) {",
		"    if (s) return 1;",
		"    parser.add_argument('--json', action='store_true')",
		"if __name__ == \"__main__\":",
		"    main()",
	}
	var lines [][]byte
	for _, l := range src {
		lines = append(lines, []byte(l))
	}
	got := surface("m.py", lines)
	for _, want := range []string{"     2\tdef slugify(text, sep=\"-\",\n     3\t            max_len=None):\n", "class Cache:", "def get(self, key):", "func Parse(s string) (int, error) {", "static int count(const char *s) {", "add_argument('--json'", "__name__"} {
		if !strings.Contains(got, want) {
			t.Errorf("surface lacks %q:\n%s", want, got)
		}
	}
	for _, body := range []string{"re.sub", "self.d[key]", "return 0, nil", "if (s)", "main()"} {
		if strings.Contains(got, body) {
			t.Errorf("surface leaks body %q", body)
		}
	}
}

func TestSpecChecksRequest(t *testing.T) {
	var schema map[string]any
	err := json.Unmarshal(VerifierSchema(), &schema)
	if err != nil {
		t.Fatal(err)
	}
	for _, banned := range []string{"maxItems", "maxLength", "minLength", "minimum", "maximum"} {
		if strings.Contains(string(VerifierSchema()), banned) {
			t.Errorf("schema uses %s, which strict tool schemas reject", banned)
		}
	}
	args, _ := json.Marshal(map[string]any{"checks": []map[string]any{
		{"id": "a", "requirement": "r", "command": "true", "expect_exit": 0, "expect_stdout": nil},
		{"id": "b", "requirement": "r", "command": "echo hi", "expect_exit": 0, "expect_stdout": "hi"},
	}})
	f := &fakeModel{turn: llm.Turn{Message: types.Message{Role: types.RoleAssistant, Parts: []types.Part{{Type: types.PartToolCall, CallID: "v", Name: VerifierTool, Args: args}}}}}
	j := &Judge{LLM: f, Model: "anthropic/m"}
	files := Files{Pre: "=== a.py (1 lines)\n     1\t\"\"\"spec\"\"\"\n", Surface: "=== a.py\n     3\tdef f(x):\n", New: []string{"b.py"}}
	checks, bad, err := j.SpecChecks(context.Background(), "do it", "/proj", files)
	if err != nil || len(checks) != 2 || len(bad) != 0 || checks[0].ExpectStdout != nil || *checks[1].ExpectStdout != "hi" {
		t.Fatalf("checks %+v bad %+v err %v", checks, bad, err)
	}
	req := f.reqs[0]
	if req.ForceTool != VerifierTool || !req.Strict || !req.NoCache || req.System != VerifierSystem {
		t.Fatalf("request %+v", req)
	}
	for _, want := range []string{"runs every check twice", "Never run the project's test suite or any test runner", "print(repr(m.f(...)))", "just below it and just above it"} {
		if !strings.Contains(req.System, want) {
			t.Errorf("verifier system prompt lacks %q", want)
		}
	}
	p := req.Messages[0].Parts[0].Text
	for _, want := range []string{"do it", "/proj (every command runs here)", "\"\"\"spec\"\"\"", "b.py", "def f(x):"} {
		if !strings.Contains(p, want) {
			t.Errorf("prompt lacks %q", want)
		}
	}
	f.turn = llm.Turn{}
	_, _, err = j.SpecChecks(context.Background(), "do it", "/proj", files)
	if err == nil {
		t.Fatal("a missing tool call must be an error")
	}
}
