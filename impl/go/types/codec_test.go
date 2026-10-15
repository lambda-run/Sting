package types

import (
	"bytes"
	"encoding/json"
	"flag"
	"fmt"
	"os"
	"reflect"
	"testing"
)

var update = flag.Bool("update", false, "rewrite spec/vectors/envelopes.jsonl")

const golden = "../../../spec/vectors/envelopes.jsonl"

// samples covers every Kind and canonical optional-field states, exercising
// omitempty, base64 bytes, raw JSON, non-ASCII and HTML-sensitive characters.
func samples() []Envelope {
	from := Address{Actor: "ui", Inc: 1}
	to := Address{Actor: "shell", Inc: 2}
	op := ID("0000000000000001deadbeef")
	bodies := []Body{
		Hello{Principal: "human:ana", Client: "sting/tty", Version: "0.1.0"},
		Welcome{Session: "s1", Cwd: "/home/ana/proj", Members: []Member{{Principal: "human:ana", Client: "sting/tty"}, {Principal: "agent:a1", Client: "sting/agent"}}, Principal: "human:ana#2"},
		MemberEvent{Member: Member{Principal: "agent:a1", Client: "sting/agent"}, Joined: true},
		SessionState{Model: "anthropic/claude-haiku-4-5", Cwd: "/home/ana/proj", Path: "/usr/local/bin:/usr/bin:/bin", Functions: []string{"gco", "mkcd"}, Aliases: []string{"ll"}},
		SessionState{Model: "openai/gpt-5.5", Cwd: "/", Path: ""},
		Input{Text: "make the <tests> pass & \"exit\" 0 — ok?"},
		Input{Text: "ls -la", Force: RouteShell},
		Routed{Text: "fix it", Route: RouteLLM, Reason: ReasonUnresolved, Detail: "fix", Commands: []string{"fix"}},
		ShellRun{Cmd: "for f in *; do echo \"$f\"; done"},
		ShellStart{Cmd: "vim"},
		PTYInput{Data: []byte{0x1b, '[', 'A', 0x03}},
		PTYOutput{Data: []byte("total 0\r\n\x1b[1mbold\x1b[0m\r\n")},
		Resize{Rows: 50, Cols: 200},
		ShellDone{Status: 127, Cwd: "/tmp"},
		Ask{Text: "explain\nthis\ttab"},
		Spawn{Count: 8, Task: "make every test pass", Model: "anthropic/claude-opus-4-1"},
		AgentState{Agent: "a1", State: AgentThinking},
		Delta{Channel: ChannelThinking, Text: "héllo \u2028 line"},
		ToolCall{CallID: "toolu_01", Name: "bash", Args: json.RawMessage(`{"cmd":"go test ./..."}`)},
		ToolResult{CallID: "toolu_01", Name: "bash", Status: ToolError, Output: "FAIL\n", Truncated: true},
		Done{Model: "claude-opus-4-1", Stop: "end_turn", Usage: Usage{InputTokens: 1200, OutputTokens: 340, CacheReadTokens: 900}},
		OpUpdate{State: OpUnknown, Detail: "timeout after dispatch"},
		TokenRate{WindowMS: 1000, InMilliPS: 1250000, OutMilliPS: 98000, TotalIn: 1000000, TotalOut: 50000, ActiveCalls: 3},
		JudgeRequest{Rubric: Rubric{Name: "complete", Criteria: []Criterion{{ID: "no-stubs", Requirement: "no placeholder code", Evidence: "diff hunks", Mandatory: true}}}, Task: "t", Evidence: "e"},
		Verdict{Rubric: "complete", Pass: false, Criteria: []CriterionResult{{ID: "no-stubs", Result: TriFail, Evidence: "main.go:12 TODO"}}},
		DiffRequest{Agent: "a1"},
		Changes{Agent: "a1", Entries: []Change{{Path: "src/a.go", Op: ChangeModify, Size: 120}, {Path: "old.txt", Op: ChangeDelete}, {Path: "__pycache__/a.cpython-311.pyc", Op: ChangeAdd, Size: 260, Ignored: true}}},
		Apply{Agent: "a1", Paths: []string{"src/a.go"}},
		Applied{Agent: "a1", Count: 1, Dest: "/home/ana/proj"},
		HookFire{Slot: 3, Trigger: "F3", Action: "builtin:diff"},
		HookStack{Slot: 5, Actions: []string{"shell:make test", "llm:why did it fail"}},
		Control{Action: ControlCancel, Target: string(op)},
		Error{Code: "rate_limited", Message: "429 from provider", Retryable: true},
		Notice{Text: "main  idle  0 change(s)\na1  done  3 change(s)\n"},
		Routed{Text: "/diff a1", Route: RouteNone, Reason: ReasonMeta},
		Done{Model: "provider/model", Stop: "end_turn", UpstreamAttempts: &UpstreamAttempts{}},
		Error{Code: "upstream_error", Message: "provider failed before a completion", Retryable: true, UpstreamAttempts: &UpstreamAttempts{Generation: 2, Transport: 1, Control: 3, Failed: 1}},
	}
	out := make([]Envelope, 0, len(bodies))
	for i, b := range bodies {
		out = append(out, Envelope{
			ID:        ID(fmt.Sprintf("%024x", i+1)),
			Op:        op,
			Cause:     "",
			From:      from,
			To:        to,
			Principal: "human:ana",
			Time:      1760000000000000000 + int64(i),
			Kind:      b.Kind(),
			Body:      b,
		})
	}
	return out
}

func TestEveryKindRegistered(t *testing.T) {
	seen := map[Kind]bool{}
	for _, env := range samples() {
		seen[env.Kind] = true
	}
	for k, mk := range bodyOf {
		if mk().Kind() != k {
			t.Errorf("bodyOf[%q] builds a %q body", k, mk().Kind())
		}
		if !seen[k] {
			t.Errorf("kind %q has no sample in samples()", k)
		}
	}
}

func TestRoundTripAndGolden(t *testing.T) {
	var all bytes.Buffer
	for _, env := range samples() {
		line, err := Encode(env)
		if err != nil {
			t.Fatalf("encode %s: %v", env.Kind, err)
		}
		back, err := Decode(line)
		if err != nil {
			t.Fatalf("decode %s: %v\n%s", env.Kind, err, line)
		}
		if !reflect.DeepEqual(back, env) {
			t.Errorf("%s round trip changed the envelope:\n got %#v\nwant %#v", env.Kind, back, env)
		}
		again, err := Encode(back)
		if err != nil {
			t.Fatalf("re-encode %s: %v", env.Kind, err)
		}
		if !bytes.Equal(again, line) {
			t.Errorf("%s re-encoding is not byte-stable:\n%s%s", env.Kind, line, again)
		}
		all.Write(line)
	}
	if *update {
		err := os.WriteFile(golden, all.Bytes(), 0o644)
		if err != nil {
			t.Fatal(err)
		}
		return
	}
	want, err := os.ReadFile(golden)
	if err != nil {
		t.Fatalf("read golden (run go test ./types -update): %v", err)
	}
	if !bytes.Equal(want, all.Bytes()) {
		t.Errorf("wire encoding differs from %s; if intentional, run go test ./types -update and update the C mirror", golden)
	}
}

func TestDecodeRejects(t *testing.T) {
	cases := map[string]string{
		"unknown kind":       `{"id":"x","from":{"actor":"a"},"to":{"actor":"b"},"time":1,"kind":"nope","body":{}}`,
		"unknown body field": `{"id":"x","from":{"actor":"a"},"to":{"actor":"b"},"time":1,"kind":"input","body":{"text":"hi","extra":1}}`,
		"unknown env field":  `{"id":"x","from":{"actor":"a"},"to":{"actor":"b"},"time":1,"kind":"input","body":{"text":"hi"},"x":1}`,
	}
	for name, line := range cases {
		_, err := Decode([]byte(line))
		if err == nil {
			t.Errorf("%s: decoded without error", name)
		}
	}
}

func TestNewIDOrderedAndWellFormed(t *testing.T) {
	prev := NewID()
	for range 1000 {
		id := NewID()
		if len(id) != 24 {
			t.Fatalf("id %q has length %d", id, len(id))
		}
		if id[:16] <= prev[:16] {
			t.Fatalf("id %q not after %q", id, prev)
		}
		prev = id
	}
}
