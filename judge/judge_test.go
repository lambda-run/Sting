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
