package agent

import (
	"bytes"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/lambda-run/Sting/types"
)

// A behaviour vector (spec/vectors/behaviour/README.md).
type vector struct {
	Name   string            `json:"name"`
	Files  map[string]string `json:"files"`
	Task   string            `json:"task"`
	Script []struct {
		Tool    string          `json:"tool"`
		Args    json.RawMessage `json:"args"`
		Verdict string          `json:"verdict"`
	} `json:"script"`
	Expect struct {
		State    types.AgentStatus `json:"state"`
		Detail   string            `json:"detail"`
		Tools    [][2]string       `json:"tools"`
		Verdicts []bool            `json:"verdicts"`
		Files    map[string]string `json:"files"`
		Absent   []string          `json:"absent"`
	} `json:"expect"`
}

func TestBehaviourVectors(t *testing.T) {
	data, err := os.ReadFile("../../../spec/vectors/behaviour/agent.jsonl")
	if err != nil {
		t.Fatal(err)
	}
	for line := range bytes.Lines(data) {
		var v vector
		err := json.Unmarshal(line, &v)
		if err != nil {
			t.Fatalf("%s: %v", line, err)
		}
		t.Run(v.Name, func(t *testing.T) { runVector(t, v) })
	}
}

func runVector(t *testing.T, v vector) {
	model := &script{}
	var results []string
	for _, s := range v.Script {
		if s.Verdict != "" {
			results = append(results, s.Verdict)
			continue
		}
		model.steps = append(model.steps, tools("", call{s.Tool, string(s.Args)}))
	}
	h := start(t, model, verdicts(results...), true)
	for p, c := range v.Files {
		err := os.WriteFile(filepath.Join(h.dir, p), []byte(c), 0o644)
		if err != nil {
			t.Fatal(err)
		}
	}
	h.ask(v.Task)
	evs := h.until(terminal)
	st := finalState(evs)
	if st.State != v.Expect.State || !strings.Contains(st.Detail, v.Expect.Detail) {
		t.Errorf("final state %+v, want %s (%q)", st, v.Expect.State, v.Expect.Detail)
	}
	got := [][2]string{}
	for _, r := range of[types.ToolResult](evs) {
		got = append(got, [2]string{r.Name, string(r.Status)})
	}
	if fmt.Sprint(got) != fmt.Sprint(v.Expect.Tools) {
		t.Errorf("tool results %v, want %v", got, v.Expect.Tools)
	}
	passes := []bool{}
	for _, vd := range of[types.Verdict](evs) {
		passes = append(passes, vd.Pass)
	}
	if fmt.Sprint(passes) != fmt.Sprint(v.Expect.Verdicts) {
		t.Errorf("verdicts %v, want %v", passes, v.Expect.Verdicts)
	}
	for p, want := range v.Expect.Files {
		data, err := os.ReadFile(filepath.Join(h.dir, p))
		if err != nil || string(data) != want {
			t.Errorf("%s = %q, %v; want %q", p, data, err, want)
		}
	}
	for _, p := range v.Expect.Absent {
		_, err := os.Stat(filepath.Join(h.dir, p))
		if err == nil {
			t.Errorf("%s exists", p)
		}
	}
}
