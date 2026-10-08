package judge

import (
	"context"
	"encoding/json"
	"errors"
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
	ids := []string{"task-done", "no-placeholders", "tests-run", "claims-supported"}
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

func TestDecideRules(t *testing.T) {
	r := DefaultRubric()
	r.Criteria = append(r.Criteria, types.Criterion{ID: "style", Mandatory: false})
	all := func(v string) map[string]string {
		return map[string]string{"task-done": v, "no-placeholders": v, "tests-run": v, "claims-supported": v, "style": v}
	}
	cases := []struct {
		name string
		raw  json.RawMessage
		pass bool
	}{
		{"all pass", answerJSON(all("pass")), true},
		{"optional fails", answerJSON(map[string]string{"task-done": "pass", "no-placeholders": "pass", "tests-run": "pass", "claims-supported": "pass", "style": "fail"}), true},
		{"one unknown", answerJSON(map[string]string{"task-done": "pass", "no-placeholders": "pass", "tests-run": "unknown", "claims-supported": "pass", "style": "pass"}), false},
		{"one fail", answerJSON(map[string]string{"task-done": "fail", "no-placeholders": "pass", "tests-run": "pass", "claims-supported": "pass", "style": "pass"}), false},
		{"missing criterion", answerJSON(map[string]string{"task-done": "pass", "no-placeholders": "pass", "tests-run": "pass", "style": "pass"}), false},
		{"bad value", answerJSON(map[string]string{"task-done": "PASS", "no-placeholders": "pass", "tests-run": "pass", "claims-supported": "pass", "style": "pass"}), false},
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
	args := answerJSON(map[string]string{"task-done": "pass", "no-placeholders": "pass", "tests-run": "pass", "claims-supported": "pass"})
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
	if req.ForceTool != ToolName || !req.Strict || len(req.Tools) != 1 || req.Tools[0].Name != ToolName || req.Thinking {
		t.Fatalf("request not a strict forced tool call: %+v", req)
	}
	prompt := req.Messages[0].Parts[0].Text
	for _, want := range []string{"make it", "exit 0", "tests-run", "requirement:", "1 added lines scanned"} {
		if !strings.Contains(prompt, want) {
			t.Errorf("prompt lacks %q", want)
		}
	}
	f.err = errors.New("boom")
	_, err = j.Evaluate(context.Background(), types.JudgeRequest{Task: "x"}, nil)
	if err == nil {
		t.Fatal("model error must surface")
	}
}
