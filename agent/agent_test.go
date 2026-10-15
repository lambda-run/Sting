package agent

import (
	"context"
	"encoding/json"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"
	"unicode/utf8"

	"github.com/lambda-run/Sting/actor"
	"github.com/lambda-run/Sting/config"
	"github.com/lambda-run/Sting/judge"
	"github.com/lambda-run/Sting/llm"
	"github.com/lambda-run/Sting/sandbox"
	"github.com/lambda-run/Sting/sandbox/rt/rttest"
	"github.com/lambda-run/Sting/types"
)

type call struct {
	name string
	args string
}

// script is a fake model: each Stream call runs the next step. Verifier
// requests (judge.VerifierTool) do not consume steps: they are recorded
// in vreqs and answered with checks (none by default).
type script struct {
	mu     sync.Mutex
	steps  []func(ctx context.Context, req types.ModelRequest, emit func(types.Body)) (llm.Turn, error)
	reqs   []types.ModelRequest
	checks []judge.Check
	vreqs  []types.ModelRequest
}

func (s *script) Stream(ctx context.Context, req types.ModelRequest, emit func(types.Body)) (llm.Turn, error) {
	s.mu.Lock()
	req.Messages = append([]types.Message(nil), req.Messages...)
	if req.ForceTool == judge.VerifierTool {
		s.vreqs = append(s.vreqs, req)
		checks := s.checks
		s.mu.Unlock()
		if checks == nil {
			checks = []judge.Check{}
		}
		args, _ := json.Marshal(map[string]any{"checks": checks})
		return llm.Turn{
			Message: types.Message{Role: types.RoleAssistant, Parts: []types.Part{{Type: types.PartToolCall, CallID: "v", Name: judge.VerifierTool, Args: args}}},
			Done:    types.Done{Model: req.Model, Stop: "tool_use"},
		}, nil
	}
	s.reqs = append(s.reqs, req)
	n := len(s.reqs)
	if n > len(s.steps) {
		s.mu.Unlock()
		return llm.Turn{}, fmt.Errorf("script exhausted at call %d", n)
	}
	step := s.steps[n-1]
	s.mu.Unlock()
	return step(ctx, req, emit)
}

func (s *script) verifierCalls() int {
	s.mu.Lock()
	defer s.mu.Unlock()
	return len(s.vreqs)
}

func (s *script) calls() int {
	s.mu.Lock()
	defer s.mu.Unlock()
	return len(s.reqs)
}

func (s *script) req(i int) types.ModelRequest {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.reqs[i]
}

var callSeq int

// tools returns a step answering with text and the given tool calls.
func tools(text string, calls ...call) func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error) {
	return func(ctx context.Context, req types.ModelRequest, emit func(types.Body)) (llm.Turn, error) {
		var parts []types.Part
		if text != "" {
			emit(types.Delta{Channel: types.ChannelText, Text: text})
			parts = append(parts, types.Part{Type: types.PartText, Text: text})
		}
		for _, c := range calls {
			callSeq++
			parts = append(parts, types.Part{Type: types.PartToolCall, CallID: fmt.Sprintf("call_%d", callSeq), Name: c.name, Args: json.RawMessage(c.args)})
		}
		return llm.Turn{
			Message: types.Message{Role: types.RoleAssistant, Parts: parts},
			Done:    types.Done{Model: req.Model, Stop: "tool_use", Usage: types.Usage{InputTokens: 100, OutputTokens: 20}},
		}, nil
	}
}

// verdicts is a fake judge model answering pass or fail for every
// criterion, in order.
func verdicts(results ...string) *script {
	s := &script{}
	for _, r := range results {
		s.steps = append(s.steps, func(ctx context.Context, req types.ModelRequest, emit func(types.Body)) (llm.Turn, error) {
			m := map[string]map[string]string{}
			for _, c := range judge.DefaultRubric().Criteria {
				m[c.ID] = map[string]string{"evidence": "judged " + r, "result": r}
			}
			args, _ := json.Marshal(m)
			return llm.Turn{
				Message: types.Message{Role: types.RoleAssistant, Parts: []types.Part{{Type: types.PartToolCall, CallID: "v", Name: judge.ToolName, Args: args}}},
				Done:    types.Done{Model: req.Model, Stop: "tool_use", Usage: types.Usage{InputTokens: 50, OutputTokens: 10}},
			}, nil
		})
	}
	return s
}

type harness struct {
	t      *testing.T
	sys    *actor.System
	dir    string
	events <-chan types.Envelope
	op     types.ID
}

func start(t *testing.T, model *script, j *script, noSandbox bool) *harness {
	t.Helper()
	return startWith(t, model, j, Config{NoSandbox: noSandbox})
}

// startWith spawns agent a1 over a temp dir with the default configuration
// (judge model anthropic/judge-model); cfg supplies NoSandbox and
// Sandbox.NoNet.
func startWith(t *testing.T, model *script, j *script, cfg Config) *harness {
	t.Helper()
	conf := config.Default()
	conf.Judge.Model = "anthropic/judge-model"
	rttest.Configure(t, conf)
	return startConf(t, model, j, cfg, conf)
}

// startConf is startWith over the configuration conf.
func startConf(t *testing.T, model *script, j *script, cfg Config, conf *config.Config) *harness {
	t.Helper()
	dir := t.TempDir()
	sys := actor.NewSystem()
	t.Cleanup(sys.Close)
	events, cancel := sys.Subscribe(4096, func() { t.Error("test subscriber overflowed") })
	t.Cleanup(cancel)
	full := NewConfig(conf, "a1", dir, model)
	full.Model = "anthropic/test-model"
	full.NoSandbox = cfg.NoSandbox
	full.Sandbox.NoNet = cfg.Sandbox.NoNet
	full.Judge = nil
	if j != nil {
		full.Judge = &judge.Judge{LLM: j, Model: conf.Judge.Model}
	}
	cfg = full
	_, err := sys.Spawn("a1", func() actor.Handler { return New(cfg) }, actor.Options{})
	if err != nil {
		t.Fatal(err)
	}
	return &harness{t: t, sys: sys, dir: dir, events: events}
}

func (h *harness) ask(text string) {
	h.t.Helper()
	h.op = types.NewID()
	err := h.sys.Send(types.New(types.Address{Actor: "test"}, types.Address{Actor: "a1"}, h.op, types.Ask{Text: text}))
	if err != nil {
		h.t.Fatal(err)
	}
}

// until collects events until stop returns true.
func (h *harness) until(stop func(types.Envelope) bool) []types.Envelope {
	h.t.Helper()
	var got []types.Envelope
	timeout := time.After(30 * time.Second)
	for {
		select {
		case env := <-h.events:
			got = append(got, env)
			if stop(env) {
				return got
			}
		case <-timeout:
			for _, e := range got {
				h.t.Logf("%s %+v", e.Kind, e.Body)
			}
			h.t.Fatal("timed out")
		}
	}
}

func terminal(env types.Envelope) bool {
	st, ok := env.Body.(types.AgentState)
	return ok && (st.State == types.AgentDone || st.State == types.AgentFailed || st.State == types.AgentCancelled)
}

// finalState is the last terminal agent.state in evs.
func finalState(evs []types.Envelope) types.AgentState {
	for i := len(evs) - 1; i >= 0; i-- {
		if terminal(evs[i]) {
			return evs[i].Body.(types.AgentState)
		}
	}
	return types.AgentState{}
}

// finish collects through the task's end: the terminal state, then the
// change list published with the task's op.
func (h *harness) finish() []types.Envelope {
	evs := h.until(terminal)
	return append(evs, h.until(func(env types.Envelope) bool {
		return env.Kind == types.KindChanges && env.Op == h.op
	})...)
}

func of[T types.Body](evs []types.Envelope) []T {
	var out []T
	for _, e := range evs {
		b, ok := e.Body.(T)
		if ok {
			out = append(out, b)
		}
	}
	return out
}

func TestMultiToolTurnThenJudgedDone(t *testing.T) {
	model := &script{steps: []func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error){
		tools("Creating the file.",
			call{"write", `{"path":"hello.txt","content":"hi\n"}`},
			call{"bash", `{"cmd":"cat hello.txt"}`}),
		tools("", call{"done", `{"summary":"hello.txt contains hi","evidence":"#2 cat hello.txt printed hi, exit 0"}`}),
	}}
	j := verdicts("pass")
	h := start(t, model, j, true)
	h.ask("create hello.txt containing hi and show it")
	evs := h.until(terminal)
	st := finalState(evs)
	if st.State != types.AgentDone {
		t.Fatalf("final state %+v", st)
	}
	data, err := os.ReadFile(filepath.Join(h.dir, "hello.txt"))
	if err != nil || string(data) != "hi\n" {
		t.Fatalf("hello.txt = %q, %v", data, err)
	}
	results := of[types.ToolResult](evs)
	if len(results) != 3 || results[0].Name != "write" || results[1].Name != "bash" || results[2].Name != "done" {
		t.Fatalf("results %+v", results)
	}
	if results[1].Status != types.ToolOK || !strings.Contains(results[1].Output, "hi\n") || !strings.Contains(results[1].Output, "[exit 0") {
		t.Fatalf("bash result %+v", results[1])
	}
	calls := of[types.ToolCall](evs)
	if len(calls) != 3 {
		t.Fatalf("llm.tool events %d", len(calls))
	}
	if len(of[types.Delta](evs)) != 1 || len(of[types.Done](evs)) != 2 {
		t.Fatal("missing llm.delta / llm.done events")
	}
	v := of[types.Verdict](evs)
	if len(v) != 1 || !v[0].Pass || v[0].Model != "anthropic/judge-model" {
		t.Fatalf("verdicts %+v", v)
	}
	// The second model call saw both tool results, in call order, in one
	// user message after the assistant turn.
	msgs := model.req(1).Messages
	if len(msgs) != 3 || msgs[1].Role != types.RoleAssistant || msgs[2].Role != types.RoleUser {
		t.Fatalf("conversation shape %+v", msgs)
	}
	if len(msgs[2].Parts) != 2 || msgs[2].Parts[0].Name != "write" || msgs[2].Parts[1].CallID != msgs[1].Parts[2].CallID {
		t.Fatalf("tool results %+v", msgs[2].Parts)
	}
	sys := model.req(0).System
	for _, want := range []string{"done does not end the task", "enumerate the requirements", "docstrings, comments and specifications", "requirement -> check (the command) -> result", "Never weaken, skip or delete existing tests"} {
		if !strings.Contains(sys, want) {
			t.Errorf("system prompt lacks %q", want)
		}
	}
	if len(model.req(0).Tools) != 5 {
		t.Fatal("tools missing")
	}
	// The judge saw the transcript, the commands after the last edit with
	// their exit status, the change list, the diff and the file content.
	ev := j.req(0).Messages[0].Parts[0].Text
	for _, want := range []string{
		"## Commands run after the last file edit (#1), with exit status\n\nFiles changed through bash are not tracked separately; the transcript has the full order.\n\n#2 $ cat hello.txt -> exit 0\nhi\n",
		"add hello.txt",
		"--- /dev/null\n+++ b/hello.txt\n@@ -0,0 +1 @@\n+hi\n",
		"=== hello.txt (1 lines)\n     1\thi\n",
		"#2 bash", "create hello.txt containing hi",
	} {
		if !strings.Contains(ev, want) {
			t.Errorf("judge evidence lacks %q\n%s", want, ev)
		}
	}
}

func TestInvalidArgsRejectedBeforeExecution(t *testing.T) {
	model := &script{steps: []func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error){
		tools("",
			call{"write", `{"path":"x.txt"}`},
			call{"bash", `{"cmd":"touch y.txt","extra":1}`},
			call{"bash", `{"cmd":"touch z.txt","timeout_s":99999}`},
			call{"bash", `{"cmd":"touch w.txt","timeout_s":"10"}`},
			call{"rm", `{"path":"x"}`},
			call{"edit", `{"path":"q","old":"","new":"x"}`}),
		tools("", call{"done", `{"summary":"","evidence":"none"}`}),
	}}
	h := start(t, model, nil, true)
	h.ask("try things")
	evs := h.until(func(env types.Envelope) bool {
		r, ok := env.Body.(types.ToolResult)
		return ok && r.Name == "done"
	})
	h.sys.Send(types.New(types.Address{Actor: "test"}, types.Address{Actor: "a1"}, "", types.Control{Action: types.ControlCancel}))
	h.until(terminal)
	results := of[types.ToolResult](evs)
	if len(results) != 7 {
		t.Fatalf("%d results", len(results))
	}
	want := []string{`missing required property "content"`, `unknown property "extra"`, "must be <= 1800", "must be an integer", `unknown tool "rm"`, "at least 1 characters", "at least 1 characters"}
	for i, r := range results {
		if r.Status != types.ToolDenied || !strings.Contains(r.Output, want[i]) {
			t.Errorf("result %d: %+v (want denied with %q)", i, r, want[i])
		}
	}
	if len(of[types.ToolCall](evs)) != 0 {
		t.Fatal("invalid calls must not be published as llm.tool")
	}
	for _, f := range []string{"x.txt", "y.txt", "z.txt", "w.txt"} {
		_, err := os.Stat(filepath.Join(h.dir, f))
		if err == nil {
			t.Errorf("%s exists: an invalid call executed", f)
		}
	}
}

func TestJudgeFailThenFixThenPass(t *testing.T) {
	model := &script{steps: []func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error){
		tools("", call{"write", `{"path":"a.go","content":"package a\n\n// TODO: real logic\nfunc F() int { return 1 }\n"}`}),
		tools("", call{"done", `{"summary":"F returns 1","evidence":"wrote a.go"}`}),
		tools("", call{"edit", `{"path":"a.go","old":"// TODO: real logic\n","new":"// F returns one.\n"}`}, call{"bash", `{"cmd":"grep -c TODO a.go; echo checked"}`}),
		tools("", call{"done", `{"summary":"F returns 1, no TODO","evidence":"grep found 0 TODO"}`}),
	}}
	j := verdicts("pass")
	h := start(t, model, j, true)
	h.ask("write F")
	evs := h.until(terminal)
	if finalState(evs).State != types.AgentDone {
		t.Fatalf("final %+v", finalState(evs))
	}
	v := of[types.Verdict](evs)
	if len(v) != 2 || v[0].Pass || v[0].Model != "" || !v[1].Pass {
		t.Fatalf("verdicts %+v", v)
	}
	if j.calls() != 1 {
		t.Fatalf("judge model called %d times; the mechanical failure must not reach it", j.calls())
	}
	var first types.ToolResult
	for _, r := range of[types.ToolResult](evs) {
		if r.Name == "done" {
			first = r
			break
		}
	}
	if first.Status != types.ToolError || !strings.Contains(first.Output, "a.go:3: TODO") || !strings.Contains(first.Output, "1 of 5") {
		t.Fatalf("failed verdict result %+v", first)
	}
	// The model got the failure text as the done tool result.
	parts := model.req(2).Messages[len(model.req(2).Messages)-1].Parts
	if parts[0].Name != "done" || !strings.Contains(parts[0].Text, "no-placeholders") {
		t.Fatalf("model did not receive the verdict: %+v", parts)
	}
}

func TestFiveFailedVerdictsStop(t *testing.T) {
	model := &script{}
	for range 7 {
		model.steps = append(model.steps, tools("", call{"done", `{"summary":"done","evidence":"trust me"}`}))
	}
	j := verdicts("fail", "unknown", "fail", "fail", "fail", "pass")
	h := start(t, model, j, true)
	h.ask("do the thing")
	evs := h.until(terminal)
	st := finalState(evs)
	if st.State != types.AgentFailed || !strings.Contains(st.Detail, "5 failed verdicts") {
		t.Fatalf("final %+v", st)
	}
	if model.calls() != 5 || j.calls() != 5 {
		t.Fatalf("model %d calls, judge %d calls; want 5 each", model.calls(), j.calls())
	}
	if len(of[types.Verdict](evs)) != 5 {
		t.Fatal("want 5 verdict events")
	}
}

func TestNoToolTurnsAreNudgedThenFail(t *testing.T) {
	model := &script{}
	for range 5 {
		model.steps = append(model.steps, tools("I think it is done."))
	}
	h := start(t, model, nil, true)
	h.ask("x")
	evs := h.until(terminal)
	if finalState(evs).State != types.AgentFailed || model.calls() != maxNudges+1 {
		t.Fatalf("final %+v after %d calls", finalState(evs), model.calls())
	}
	last := model.req(1).Messages
	if !strings.Contains(last[len(last)-1].Parts[0].Text, "without calling a tool") {
		t.Fatal("nudge not sent")
	}
}

func TestCancelMidTool(t *testing.T) {
	model := &script{steps: []func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error){
		tools("", call{"bash", `{"cmd":"sleep 30; echo never"}`}, call{"write", `{"path":"after.txt","content":"x"}`}),
	}}
	h := start(t, model, nil, true)
	h.ask("sleep")
	h.until(func(env types.Envelope) bool {
		st, ok := env.Body.(types.AgentState)
		return ok && st.State == types.AgentTool
	})
	time.Sleep(100 * time.Millisecond)
	began := time.Now()
	err := h.sys.Send(types.New(types.Address{Actor: "test"}, types.Address{Actor: "a1"}, "", types.Control{Action: types.ControlCancel, Target: string(h.op)}))
	if err != nil {
		t.Fatal(err)
	}
	evs := h.until(terminal)
	if time.Since(began) > 10*time.Second {
		t.Fatalf("cancel took %s", time.Since(began))
	}
	if finalState(evs).State != types.AgentCancelled {
		t.Fatalf("final %+v", finalState(evs))
	}
	res := of[types.ToolResult](evs)
	if len(res) != 2 || res[0].Status != types.ToolCancelled || strings.Contains(res[0].Output, "never") || res[1].Status != types.ToolCancelled {
		t.Fatalf("results %+v", res)
	}
	_, err = os.Stat(filepath.Join(h.dir, "after.txt"))
	if err == nil {
		t.Fatal("call after the cancelled one ran")
	}
	// After the final state: the change list, then op.state{cancelled}.
	h.until(func(env types.Envelope) bool {
		u, ok := env.Body.(types.OpUpdate)
		return ok && env.Op == h.op && u.State == types.OpCancelled
	})
}

func TestCancelMidModelCall(t *testing.T) {
	entered := make(chan struct{})
	model := &script{steps: []func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error){
		func(ctx context.Context, req types.ModelRequest, emit func(types.Body)) (llm.Turn, error) {
			emit(types.Delta{Channel: types.ChannelText, Text: "thinking about it"})
			close(entered)
			<-ctx.Done()
			return llm.Turn{}, ctx.Err()
		},
	}}
	h := start(t, model, nil, true)
	h.ask("long")
	<-entered
	err := h.sys.Send(types.New(types.Address{Actor: "test"}, types.Address{Actor: "a1"}, "", types.Control{Action: types.ControlCancel}))
	if err != nil {
		t.Fatal(err)
	}
	evs := h.until(terminal)
	if finalState(evs).State != types.AgentCancelled {
		t.Fatalf("final %+v", finalState(evs))
	}
}

func TestRetryableModelErrorRetried(t *testing.T) {
	old := retryBase
	retryBase = time.Millisecond
	defer func() { retryBase = old }()
	reportedAttempts := &types.UpstreamAttempts{Generation: 2, Transport: 1, Failed: 2}
	fail := func(ctx context.Context, req types.ModelRequest, emit func(types.Body)) (llm.Turn, error) {
		return llm.Turn{}, &llm.Error{Code: "overloaded", Message: "529", Status: 529, Retryable: true, UpstreamAttempts: reportedAttempts}
	}
	model := &script{steps: []func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error){
		fail, fail, tools("", call{"done", `{"summary":"s","evidence":"e"}`}),
	}}
	h := start(t, model, nil, true)
	h.ask("x")
	evs := h.until(terminal)
	if finalState(evs).State != types.AgentDone || model.calls() != 3 {
		t.Fatalf("final %+v after %d calls", finalState(evs), model.calls())
	}
	retryEvents := 0
	for _, event := range evs {
		reported, ok := event.Body.(types.Error)
		if ok && reported.Code == "retry" {
			retryEvents++
			if reported.UpstreamAttempts == nil || *reported.UpstreamAttempts != *reportedAttempts {
				t.Fatalf("intermediate retry lost actual attempt metadata: %+v", reported)
			}
		}
	}
	if retryEvents != 2 {
		t.Fatalf("retry event count %d", retryEvents)
	}
	hard := &script{steps: []func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error){
		func(ctx context.Context, req types.ModelRequest, emit func(types.Body)) (llm.Turn, error) {
			return llm.Turn{}, &llm.Error{Code: "invalid_request", Message: "bad", Status: 400, UpstreamAttempts: &types.UpstreamAttempts{Generation: 1, Failed: 1}}
		},
	}}
	h2 := start(t, hard, nil, true)
	h2.ask("x")
	evs = h2.until(terminal)
	if finalState(evs).State != types.AgentFailed || hard.calls() != 1 {
		t.Fatalf("non-retryable: %+v after %d calls", finalState(evs), hard.calls())
	}
	terminalErrorObserved := false
	for _, event := range evs {
		reported, ok := event.Body.(types.Error)
		if ok && reported.Code == "invalid_request" {
			terminalErrorObserved = true
			if reported.UpstreamAttempts == nil || reported.UpstreamAttempts.Generation != 1 || reported.UpstreamAttempts.Failed != 1 {
				t.Fatalf("terminal error lost actual attempt metadata: %+v", reported)
			}
		}
	}
	if !terminalErrorObserved {
		t.Fatal("terminal model error was not published")
	}
}

func TestReadAndEditTools(t *testing.T) {
	model := &script{steps: []func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error){
		tools("",
			call{"write", `{"path":"sub/f.txt","content":"one\ntwo\ntwo\nthree\n"}`},
			call{"read", `{"path":"sub/f.txt","offset":2,"limit":2}`},
			call{"edit", `{"path":"sub/f.txt","old":"two\n","new":"2\n"}`},
			call{"edit", `{"path":"sub/f.txt","old":"one\n","new":"1\n"}`},
			call{"edit", `{"path":"sub/f.txt","old":"nine","new":"9"}`},
			call{"read", `{"path":"../outside.txt"}`},
			call{"read", `{"path":"/etc/passwd"}`}),
		tools("", call{"done", `{"summary":"s","evidence":"e"}`}),
	}}
	h := start(t, model, nil, true)
	h.ask("x")
	evs := h.finish()
	r := of[types.ToolResult](evs)
	if r[1].Output != "     2\ttwo\n     3\ttwo\n[1 more lines; continue with offset 4]\n" {
		t.Errorf("read window %q", r[1].Output)
	}
	if r[2].Status != types.ToolError || !strings.Contains(r[2].Output, "occurs 2 times") {
		t.Errorf("ambiguous edit %+v", r[2])
	}
	if r[3].Status != types.ToolOK || r[4].Status != types.ToolError || !strings.Contains(r[4].Output, "not found") {
		t.Errorf("edits %+v %+v", r[3], r[4])
	}
	if r[5].Status != types.ToolError || r[6].Status != types.ToolError {
		t.Errorf("paths outside the project must fail: %+v %+v", r[5], r[6])
	}
	data, _ := os.ReadFile(filepath.Join(h.dir, "sub", "f.txt"))
	if string(data) != "1\ntwo\ntwo\nthree\n" {
		t.Fatalf("file %q", data)
	}
	ch := of[types.Changes](evs)
	if len(ch) == 0 || len(ch[len(ch)-1].Entries) != 1 || ch[len(ch)-1].Entries[0].Path != "sub/f.txt" {
		t.Fatalf("changes %+v", ch)
	}
}

func TestTokenMeterSamplesWhileActive(t *testing.T) {
	old := meterPeriod
	meterPeriod = 20 * time.Millisecond
	defer func() { meterPeriod = old }()
	slow := func(ctx context.Context, req types.ModelRequest, emit func(types.Body)) (llm.Turn, error) {
		time.Sleep(150 * time.Millisecond)
		return tools("", call{"done", `{"summary":"s","evidence":"e"}`})(ctx, req, emit)
	}
	model := &script{steps: []func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error){slow}}
	h := start(t, model, nil, true)
	h.ask("x")
	evs := h.until(terminal)
	rates := of[types.TokenRate](evs)
	active := 0
	for _, r := range rates {
		if r.ActiveCalls > 0 {
			active++
		}
	}
	last := rates[len(rates)-1]
	if active < 3 || last.TotalIn != 100 || last.TotalOut != 20 || last.ActiveCalls != 0 {
		t.Fatalf("%d active samples, last %+v", active, last)
	}
}

func TestSandboxedRunKeepsDiskUntilApply(t *testing.T) {
	err := sandbox.Supported()
	if err != nil {
		t.Skipf("sandbox unsupported here: %v", err)
	}
	model := &script{steps: []func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error){
		tools("", call{"bash", `{"cmd":"echo hi > hello.txt && cat hello.txt"}`}),
		tools("", call{"done", `{"summary":"hello.txt has hi","evidence":"cat printed hi"}`}),
	}}
	h := start(t, model, verdicts("pass"), false)
	h.ask("make hello.txt")
	evs := h.finish()
	if finalState(evs).State != types.AgentDone {
		t.Fatalf("final %+v", finalState(evs))
	}
	_, err = os.Stat(filepath.Join(h.dir, "hello.txt"))
	if err == nil {
		t.Fatal("sandboxed write reached the disk before apply")
	}
	ch := of[types.Changes](evs)
	if len(ch) == 0 || len(ch[len(ch)-1].Entries) != 1 || ch[len(ch)-1].Entries[0].Op != types.ChangeAdd {
		t.Fatalf("changes %+v", ch)
	}
	err = h.sys.Send(types.New(types.Address{Actor: "test"}, types.Address{Actor: "a1"}, "", types.Apply{Agent: "a1"}))
	if err != nil {
		t.Fatal(err)
	}
	applied := h.until(func(env types.Envelope) bool { return env.Kind == types.KindApplied || env.Kind == types.KindError })
	a, ok := applied[len(applied)-1].Body.(types.Applied)
	if !ok || a.Count != 1 {
		t.Fatalf("apply: %+v", applied[len(applied)-1])
	}
	data, err := os.ReadFile(filepath.Join(h.dir, "hello.txt"))
	if err != nil || string(data) != "hi\n" {
		t.Fatalf("after apply %q %v", data, err)
	}
}

func TestValidateSchemas(t *testing.T) {
	for _, s := range Tools() {
		_, err := compileSchema(s.Schema)
		if err != nil {
			t.Fatal(err)
		}
		if !json.Valid(s.Schema) {
			t.Fatalf("%s schema invalid JSON", s.Name)
		}
	}
	cases := map[string]string{
		`{"cmd":"ls"}`:                  "",
		`{"cmd":"ls","timeout_s":1800}`: "",
		`{"cmd":"ls","timeout_s":0}`:    ">= 1",
		`{"cmd":"ls","timeout_s":1.5}`:  "integer",
		`["ls"]`:                        "object",
		`{"cmd":"ls"} {}`:               "trailing",
		`{"cmd":null}`:                  "string",
	}
	for args, want := range cases {
		err := Validate("bash", json.RawMessage(args))
		if want == "" && err != nil || want != "" && (err == nil || !strings.Contains(err.Error(), want)) {
			t.Errorf("%s: %v (want %q)", args, err, want)
		}
	}
}

func (h *harness) control(action types.ControlAction, target string) {
	h.t.Helper()
	err := h.sys.Send(types.New(types.Address{Actor: "test"}, types.Address{Actor: "a1"}, "", types.Control{Action: action, Target: target}))
	if err != nil {
		h.t.Fatal(err)
	}
}

func pausedState(env types.Envelope) bool {
	st, ok := env.Body.(types.AgentState)
	return ok && st.State == types.AgentIdle && st.Detail == "paused"
}

func toolState(name string) func(types.Envelope) bool {
	return func(env types.Envelope) bool {
		st, ok := env.Body.(types.AgentState)
		return ok && st.State == types.AgentTool && st.Detail == name
	}
}

// quiet fails if anything but token samples is published for d.
func (h *harness) quiet(d time.Duration) {
	h.t.Helper()
	deadline := time.After(d)
	for {
		select {
		case env := <-h.events:
			if env.Kind != types.KindTokenRate {
				h.t.Fatalf("event while paused: %s %+v", env.Kind, env.Body)
			}
		case <-deadline:
			return
		}
	}
}

func TestPauseBetweenToolCallsThenResume(t *testing.T) {
	model := &script{steps: []func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error){
		tools("", call{"bash", `{"cmd":"sleep 0.3; echo one"}`}, call{"write", `{"path":"f.txt","content":"two\n"}`}),
		tools("", call{"done", `{"summary":"s","evidence":"e"}`}),
	}}
	h := start(t, model, nil, true)
	h.ask("x")
	h.until(toolState("bash"))
	h.control(types.ControlPause, "")
	evs := h.until(pausedState)
	res := of[types.ToolResult](evs)
	if len(res) != 1 || res[0].Name != "bash" || res[0].Status != types.ToolOK || !strings.Contains(res[0].Output, "one") {
		t.Fatalf("the in-flight tool must finish before the pause: %+v", res)
	}
	h.quiet(300 * time.Millisecond)
	_, err := os.Stat(filepath.Join(h.dir, "f.txt"))
	if err == nil || model.calls() != 1 {
		t.Fatalf("work started while paused (f.txt err %v, %d model calls)", err, model.calls())
	}
	h.control(types.ControlResume, string(h.op))
	evs = h.until(terminal)
	states := of[types.AgentState](evs)
	if states[0].State != types.AgentTool || states[0].Detail != "write" {
		t.Fatalf("resume must republish the real state first, got %+v", states[0])
	}
	if finalState(evs).State != types.AgentDone || model.calls() != 2 {
		t.Fatalf("final %+v after %d model calls", finalState(evs), model.calls())
	}
	data, err := os.ReadFile(filepath.Join(h.dir, "f.txt"))
	if err != nil || string(data) != "two\n" {
		t.Fatalf("f.txt %q %v", data, err)
	}
	// Same conversation: task, the two-call turn, both results.
	msgs := model.req(1).Messages
	if len(msgs) != 3 || len(msgs[2].Parts) != 2 || msgs[2].Parts[0].Name != "bash" || msgs[2].Parts[1].Name != "write" {
		t.Fatalf("conversation after resume %+v", msgs)
	}
}

func TestCancelWhilePaused(t *testing.T) {
	model := &script{steps: []func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error){
		tools("", call{"bash", `{"cmd":"sleep 0.2"}`}, call{"write", `{"path":"g.txt","content":"x"}`}),
	}}
	h := start(t, model, nil, true)
	h.ask("x")
	h.until(toolState("bash"))
	h.control(types.ControlPause, "a1")
	h.until(pausedState)
	h.control(types.ControlCancel, string(h.op))
	evs := h.until(terminal)
	if finalState(evs).State != types.AgentCancelled {
		t.Fatalf("final %+v", finalState(evs))
	}
	res := of[types.ToolResult](evs)
	if len(res) != 1 || res[0].Name != "write" || res[0].Status != types.ToolCancelled {
		t.Fatalf("results %+v", res)
	}
	_, err := os.Stat(filepath.Join(h.dir, "g.txt"))
	if err == nil {
		t.Fatal("tool ran after cancel while paused")
	}
}

func TestPausedIdleAgentHoldsNewAsk(t *testing.T) {
	model := &script{steps: []func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error){
		tools("", call{"done", `{"summary":"s","evidence":"e"}`}),
	}}
	h := start(t, model, nil, true)
	h.control(types.ControlPause, "")
	h.until(pausedState)
	h.ask("x")
	h.until(pausedState)
	h.quiet(200 * time.Millisecond)
	if model.calls() != 0 {
		t.Fatal("model called while paused")
	}
	h.control(types.ControlResume, "")
	evs := h.until(terminal)
	if finalState(evs).State != types.AgentDone || model.calls() != 1 {
		t.Fatalf("final %+v after %d calls", finalState(evs), model.calls())
	}
	// Idle again: pause then resume republishes the last real state.
	h.control(types.ControlPause, "")
	h.until(pausedState)
	h.control(types.ControlResume, "")
	evs = h.until(func(env types.Envelope) bool { return env.Kind == types.KindAgentState && !pausedState(env) })
	st := evs[len(evs)-1].Body.(types.AgentState)
	if st.State != types.AgentDone {
		t.Fatalf("resume while idle republished %+v", st)
	}
}

// netProbe opens a TCP connection to a public DNS server from the agent
// shell; exit 0 means the agent has network.
const netProbe = `{"cmd":"timeout 5 bash -c 'exec 3<>/dev/tcp/1.1.1.1/53' && echo NET_OK","timeout_s":30}`

func probeNet(t *testing.T, cfg Config) types.ToolResult {
	t.Helper()
	model := &script{steps: []func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error){
		tools("", call{"bash", netProbe}),
		tools("", call{"done", `{"summary":"s","evidence":"e"}`}),
	}}
	h := startWith(t, model, nil, cfg)
	h.ask("probe the network")
	evs := h.until(terminal)
	if finalState(evs).State != types.AgentDone {
		t.Fatalf("final %+v", finalState(evs))
	}
	if cfg.Sandbox.NoNet && !strings.Contains(model.req(0).System, "You have NO network") {
		t.Fatal("system prompt does not tell the model it has no network")
	}
	return of[types.ToolResult](evs)[0]
}

func TestNoNetAgentHasNoNetwork(t *testing.T) {
	err := sandbox.Supported()
	if err != nil {
		t.Skipf("sandbox unsupported here: %v", err)
	}
	off := probeNet(t, Config{Sandbox: sandbox.Options{NoNet: true}})
	if off.Status != types.ToolError || strings.Contains(off.Output, "NET_OK") {
		t.Fatalf("NoNet agent reached the network: %+v", off)
	}
	on := probeNet(t, Config{})
	if on.Status != types.ToolOK {
		t.Skipf("host appears offline (default sandbox probe failed): %s", on.Output)
	}
	if !strings.Contains(on.Output, "NET_OK") {
		t.Fatalf("default agent probe %+v", on)
	}
}

func TestNoNetWithoutSandboxRefused(t *testing.T) {
	model := &script{}
	h := startWith(t, model, nil, Config{Sandbox: sandbox.Options{NoNet: true}, NoSandbox: true})
	h.ask("x")
	evs := h.until(terminal)
	st := finalState(evs)
	if st.State != types.AgentFailed || !strings.Contains(st.Detail, "requires the sandbox") || model.calls() != 0 {
		t.Fatalf("final %+v after %d model calls", st, model.calls())
	}
}

// judgeAnswer is a fake judge turn: every default criterion passes except
// the ones in fails (criterion id -> evidence), which fail.
func judgeAnswer(fails map[string]string) func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error) {
	return func(ctx context.Context, req types.ModelRequest, emit func(types.Body)) (llm.Turn, error) {
		m := map[string]map[string]string{}
		for _, c := range judge.DefaultRubric().Criteria {
			m[c.ID] = map[string]string{"evidence": "proven", "result": "pass"}
			ev, failed := fails[c.ID]
			if failed {
				m[c.ID] = map[string]string{"evidence": ev, "result": "fail"}
			}
		}
		args, _ := json.Marshal(m)
		return llm.Turn{
			Message: types.Message{Role: types.RoleAssistant, Parts: []types.Part{{Type: types.PartToolCall, CallID: "v", Name: judge.ToolName, Args: args}}},
			Done:    types.Done{Model: req.Model, Stop: "tool_use"},
		}, nil
	}
}

// TestUncoveredRequirementFailsThenCovered: the judge sees a docstring the
// agent never touched (full file content, outside the diff hunk), fails
// requirements-covered with a precise reason, the agent receives exactly
// that reason, adds the check, and the second evaluation sees it.
func TestUncoveredRequirementFailsThenCovered(t *testing.T) {
	src := "def slugify(text, max_len=None):\n" +
		"    \"\"\"Return a slug. If max_len is set, truncate at a word boundary.\"\"\"\n" +
		"    words = text.split()\n" +
		"    out = []\n" +
		"    for w in words:\n" +
		"        out.append(w.lower())\n" +
		"    joined = '-'.join(out)\n" +
		"    return joined\n"
	reason := "max_len word-boundary truncation (slug.py:2) is implemented nowhere and no command exercises it"
	model := &script{steps: []func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error){
		tools("", call{"edit", `{"path":"slug.py","old":"    return joined\n","new":"    return joined.strip('-')\n"}`},
			call{"bash", `{"cmd":"echo unit tests ok"}`}),
		tools("", call{"done", `{"summary":"slugify strips dashes","evidence":"strip -> echo unit tests ok -> exit 0"}`}),
		tools("", call{"bash", `{"cmd":"echo max_len check ok"}`}),
		tools("", call{"done", `{"summary":"slugify strips dashes; max_len checked","evidence":"max_len -> echo max_len check ok -> exit 0"}`}),
	}}
	j := &script{steps: []func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error){
		judgeAnswer(map[string]string{judge.CritRequirementsCovered: reason}),
		judgeAnswer(nil),
	}}
	h := startWith(t, model, j, Config{NoSandbox: true})
	err := os.WriteFile(filepath.Join(h.dir, "slug.py"), []byte(src), 0o644)
	if err != nil {
		t.Fatal(err)
	}
	h.ask("fix slugify per its docstring")
	evs := h.until(terminal)
	if finalState(evs).State != types.AgentDone || j.calls() != 2 {
		t.Fatalf("final %+v after %d judge calls", finalState(evs), j.calls())
	}
	first := j.req(0).Messages[0].Parts[0].Text
	for _, want := range []string{
		"     2\t    \"\"\"Return a slug. If max_len is set, truncate at a word boundary.\"\"\"\n",
		"-    return joined\n+    return joined.strip('-')\n",
		"#2 $ echo unit tests ok -> exit 0\n",
	} {
		if !strings.Contains(first, want) {
			t.Errorf("first judge call lacks %q", want)
		}
	}
	var failed types.ToolResult
	for _, r := range of[types.ToolResult](evs) {
		if r.Name == "done" {
			failed = r
			break
		}
	}
	if failed.Status != types.ToolError || !strings.Contains(failed.Output, "- requirements-covered: fail — "+reason) {
		t.Fatalf("agent did not get the precise failure: %+v", failed)
	}
	second := j.req(1).Messages[0].Parts[0].Text
	for _, want := range []string{"#2 $ echo unit tests ok -> exit 0", "#4 $ echo max_len check ok -> exit 0", "#3 done", "(earlier claim, rejected)"} {
		if !strings.Contains(second, want) {
			t.Errorf("second judge call lacks %q", want)
		}
	}
	if strings.Contains(second, reason) {
		t.Error("the previous judge's reasoning leaked into the new evaluation")
	}
}

func TestEvidenceBounded(t *testing.T) {
	r := &run{task: []string{"t"}}
	huge := strings.Repeat("o", 64<<10)
	for i := range 60 {
		r.log = append(r.log, logEntry{seq: i + 1, name: toolBash, args: `{"cmd":"x"}`, cmd: "x", exit: i % 2, status: types.ToolOK, output: huge})
	}
	d := doneArgs{Summary: huge, Evidence: huge}
	files := judge.Files{Diff: strings.Repeat("d", judge.DiffCap), Contents: strings.Repeat("c", judge.FilesCap)}
	ev := evidence(r, d, nil, files, "")
	limit := 2*evidenceClaim + evidencePostEdit + evidenceTranscript + judge.DiffCap + judge.FilesCap + 8<<10
	if len(ev) > limit {
		t.Fatalf("evidence is %d bytes, bound %d", len(ev), limit)
	}
	for _, want := range []string{"older commands omitted for length", "older entries omitted for length", "#60 $ x -> exit 1", "bytes elided"} {
		if !strings.Contains(ev, want) {
			t.Errorf("evidence lacks %q", want)
		}
	}
}

func TestEvidenceNewestCommandsStayContiguous(t *testing.T) {
	r := &run{}
	for i := range 20 {
		e := logEntry{seq: i + 1, name: toolBash, cmd: "x", exit: 0, status: types.ToolOK, output: "small"}
		if i == 12 {
			e.cmd, e.output = strings.Repeat("x", 1024), strings.Repeat("λ", 1024)
		} else if i > 12 {
			e.output = strings.Repeat("λ", 1000)
		}
		r.log = append(r.log, e)
	}
	ev := evidence(r, doneArgs{}, nil, judge.Files{}, "")
	commands, _, ok := strings.Cut(ev, "## Changes in the project")
	if !ok {
		t.Fatal("missing change section")
	}
	if !strings.Contains(commands, "[13 older commands omitted for length]") ||
		!strings.Contains(commands, "#14 $") || !strings.Contains(commands, "#20 $") ||
		strings.Contains(commands, "#13 $") || strings.Contains(commands, "#1 $") {
		t.Fatal("an older small command replaced the first excluded command")
	}
	if !utf8.ValidString(ev) {
		t.Fatal("evidence cut split UTF-8")
	}
}

func TestClipKeepsUTF8(t *testing.T) {
	s := strings.Repeat("é", 100) // 200 bytes
	for n := 10; n < 60; n++ {
		c := clip(s, n)
		if !utf8.ValidString(c) || !strings.Contains(c, "bytes elided") {
			t.Fatalf("clip(%d) = %q", n, c)
		}
	}
}

// TestSpecChecksDifferential: the verifier's checks (written from the
// docstring) run before and after the change. The first, buggy change
// leaves one requirement unmet (still-failing) and breaks one that the
// original code met (regressed); the agent gets both with pre/post
// outputs, fixes the code and disputes a defective check, which stays
// still-failing and does not block a passing verdict: the judge, not the
// code, decides. The same checks are reused (one verifier call), and
// checks that write into the project are discarded without reaching the
// agent's sandbox.
func TestSpecChecksDifferential(t *testing.T) {
	err := sandbox.Supported()
	if err != nil {
		t.Skipf("sandbox unsupported here: %v", err)
	}
	_, err = exec.LookPath("python3")
	if err != nil {
		t.Skip("python3 not installed")
	}
	stub := "def cut(text, n):\n" +
		"    \"\"\"Return text cut to at most n characters at a space; a cut exactly at the end of a word keeps that word.\"\"\"\n" +
		"    return text\n"
	buggy := "    head = text[:n]\n    i = head.rfind(' ')\n    return head[:i] if i > 0 else head\n"
	fixed := "    if len(text) <= n:\n        return text\n    if text[n] == ' ':\n        return text[:n]\n    i = text[:n].rfind(' ')\n    return text[:i] if i > 0 else text[:n]\n"
	editArgs := func(old, new string) string {
		b, _ := json.Marshal(map[string]string{"path": "wrap.py", "old": old, "new": new})
		return string(b)
	}
	model := &script{steps: []func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error){
		tools("", call{"edit", editArgs("    return text\n", buggy)}),
		tools("", call{"done", `{"summary":"cut implemented","evidence":"looks right"}`}),
		tools("", call{"edit", editArgs(buggy, fixed)}),
		tools("", call{"done", `{"summary":"cut fixed","evidence":"c1 and c2 pass; check c5 is defective because print(1) can never print 2"}`}),
	}}
	expect := func(s string) *string { return &s }
	j := &script{
		steps: []func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error){
			judgeAnswer(map[string]string{judge.CritRequirementsCovered: "c1 still fails and c2 regressed"}),
			judgeAnswer(nil),
		},
		checks: []judge.Check{
			{ID: "x", Requirement: "a cut exactly at the end of a word keeps that word", Command: `python3 -c 'from wrap import cut; print(repr(cut("hello world test", 11)))'`, Derivation: "11 chars end at 'world'", ExpectStdout: expect("'hello world'")},
			{ID: "y", Requirement: "short text unchanged", Command: `python3 -c 'from wrap import cut; print(repr(cut("hello world", 20)))'`, ExpectStdout: expect("'hello world'")},
			{ID: "z", Requirement: "writes", Command: "touch inproject.txt; echo ok", ExpectStdout: expect("ok")},
			{ID: "w", Requirement: "too long", Command: "echo " + strings.Repeat("a", judge.MaxCheckCommand)},
			{ID: "d", Requirement: "defective", Command: `python3 -c 'print(1)'`, ExpectStdout: expect("2")},
		},
	}
	h := startWith(t, model, j, Config{})
	err = os.WriteFile(filepath.Join(h.dir, "wrap.py"), []byte(stub), 0o644)
	if err != nil {
		t.Fatal(err)
	}
	h.ask("implement cut per its docstring")
	evs := h.finish()
	if finalState(evs).State != types.AgentDone || j.calls() != 2 || j.verifierCalls() != 1 {
		t.Fatalf("final %+v; %d judge calls, %d verifier calls", finalState(evs), j.calls(), j.verifierCalls())
	}
	// The verifier saw the docstring and the signature, not the body.
	vp := j.vreqs[0].Messages[0].Parts[0].Text
	if !strings.Contains(vp, "a cut exactly at the end of a word keeps that word") || !strings.Contains(vp, "     1\tdef cut(text, n):") || strings.Contains(vp, "rfind") {
		t.Fatalf("verifier prompt:\n%s", vp)
	}
	if !j.vreqs[0].NoCache || !j.vreqs[0].Strict || j.vreqs[0].ForceTool != judge.VerifierTool {
		t.Fatal("verifier request is not a strict forced uncached call")
	}
	verdicts := of[types.Verdict](evs)
	if len(verdicts) != 2 || verdicts[0].Pass || !verdicts[1].Pass {
		t.Fatalf("verdicts %+v", verdicts)
	}
	var first types.ToolResult
	for _, r := range of[types.ToolResult](evs) {
		if r.Name == "done" {
			first = r
			break
		}
	}
	for _, want := range []string{
		"### c2 REGRESSED — short text unchanged",
		"pre :     pass, exit 0, stdout \"'hello world'\\n\"",
		"post:     fail, exit 0, stdout \"'hello'\\n\" (stdout differs)",
		"### c1 STILL-FAILING — a cut exactly at the end of a word keeps that word",
		"derivation: 11 chars end at 'world'",
		"pre :     fail, exit 0, stdout \"'hello world test'\\n\" (stdout differs)",
		"check <id> is defective because",
	} {
		if !strings.Contains(first.Output, want) {
			t.Errorf("first done result lacks %q:\n%s", want, first.Output)
		}
	}
	if strings.Index(first.Output, "### c2 REGRESSED") > strings.Index(first.Output, "### c1 STILL-FAILING") {
		t.Error("regressed checks must come first")
	}
	ev := j.req(0).Messages[0].Parts[0].Text
	for _, want := range []string{"## Specification checks", "5 checks: 1 regressed, 2 still-failing, 2 invalid, 0 not-run, 0 fixed, 0 stable.", "### c3 INVALID", "changed project files (inproject.txt)", "### c4 INVALID"} {
		if !strings.Contains(ev, want) {
			t.Errorf("first judge evidence lacks %q", want)
		}
	}
	ev2 := j.req(1).Messages[0].Parts[0].Text
	for _, want := range []string{"5 checks: 0 regressed, 1 still-failing, 2 invalid, 0 not-run, 1 fixed, 1 stable.", "### c5 STILL-FAILING", "c1 FIXED", "c2 STABLE", "check c5 is defective because"} {
		if !strings.Contains(ev2, want) {
			t.Errorf("second judge evidence lacks %q", want)
		}
	}
	ch := of[types.Changes](evs)
	for _, c := range ch[len(ch)-1].Entries {
		if c.Path != "wrap.py" {
			t.Errorf("unexpected change %+v: a check leaked into the agent's sandbox", c)
		}
	}
}

// wsConfig is a workspace configuration over dir in the test sandbox mode.
func wsConfig(t *testing.T, dir string, noSandbox bool) Config {
	conf := config.Default()
	rttest.Configure(t, conf)
	return Config{Name: "w", Dir: dir, NoSandbox: noSandbox, Conf: conf}
}

func TestRunChecksTimeoutsAndBudget(t *testing.T) {
	err := sandbox.Supported()
	if err != nil {
		t.Skipf("sandbox unsupported here: %v", err)
	}
	oldT, oldB := checkTimeout, checksBudget
	defer func() { checkTimeout, checksBudget = oldT, oldB }()
	ws, err := newWorkspace(wsConfig(t, t.TempDir(), true))
	if err != nil {
		t.Fatal(err)
	}
	defer ws.close()
	out := "x"
	checks := []judge.Check{
		{ID: "c1", Command: "echo x; echo err >&2", ExpectStdout: &out},
		{ID: "c2", Command: "exit 3", ExpectExit: 3},
		{ID: "c3", Command: "sleep 5"},
		{ID: "c4", Command: "echo y", ExpectStdout: &out},
	}
	// Per-check timeout: the sleeper fails, the others still run.
	checkTimeout, checksBudget = 300*time.Millisecond, time.Minute
	res := ws.runChecks(context.Background(), checks, false)
	want := []judge.CheckStatus{judge.CheckPass, judge.CheckPass, judge.CheckFail, judge.CheckFail}
	for i, r := range res {
		if r.Status != want[i] {
			t.Errorf("c%d: %+v, want %s", i+1, r, want[i])
		}
	}
	if res[0].Stderr != "err\n" || !strings.Contains(res[2].Note, "timed out") || res[3].Note != "stdout differs" {
		t.Errorf("details: %+v / %+v / %+v", res[0], res[2], res[3])
	}
	// Total budget: the sleeper is stopped by the budget and nothing
	// after it runs.
	checkTimeout, checksBudget = time.Minute, time.Second
	res = ws.runChecks(context.Background(), checks, false)
	for i, r := range res[2:] {
		if r.Status != judge.CheckNotRun || !strings.Contains(r.Note, "budget") {
			t.Errorf("c%d: %+v", i+3, r)
		}
	}
}

// TestPreTreeShowsOriginal: the pre-change tree shows the project before
// the agent's change, the post-change tree after it, with and without
// the agent's own sandbox.
func TestPreTreeShowsOriginal(t *testing.T) {
	err := sandbox.Supported()
	if err != nil {
		t.Skipf("sandbox unsupported here: %v", err)
	}
	for _, noSandbox := range []bool{false, true} {
		dir := t.TempDir()
		err = os.WriteFile(filepath.Join(dir, "f.txt"), []byte("old\n"), 0o644)
		if err != nil {
			t.Fatal(err)
		}
		ws, err := newWorkspace(wsConfig(t, dir, noSandbox))
		if err != nil {
			t.Fatal(err)
		}
		ws.write(writeArgs{Path: "f.txt", Content: "new\n"})
		ws.write(writeArgs{Path: "g.txt", Content: "added\n"})
		check := []judge.Check{{ID: "c1", Command: "cat f.txt; ls g.txt 2>/dev/null || echo no-g"}}
		pre := ws.runChecks(context.Background(), check, true)
		post := ws.runChecks(context.Background(), check, false)
		if pre[0].Stdout != "old\nno-g\n" || post[0].Stdout != "new\ng.txt\n" {
			t.Errorf("noSandbox=%v: pre %q post %q", noSandbox, pre[0].Stdout, post[0].Stdout)
		}
		ws.close()
		data, _ := os.ReadFile(filepath.Join(dir, "f.txt"))
		if noSandbox && string(data) != "new\n" {
			t.Errorf("restoring the pre-change tree touched the real file: %q", data)
		}
	}
}

// Ignored changes (here a __pycache__ file, ignored by the built-in
// tool-cache list) are listed in the change list but never reach the
// judge: not in its change list, diff, file contents or mechanical scan
// (its TODO would fail the verdict otherwise), with and without a sandbox.
// The transcript still shows the tool call that wrote it.
func TestJudgeExcludesIgnoredChanges(t *testing.T) {
	for _, noSandbox := range []bool{true, false} {
		if !noSandbox && sandbox.Supported() != nil {
			continue
		}
		model := &script{steps: []func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error){
			tools("",
				call{"write", `{"path":"pkg/m.py","content":"def f():\n    return 1\n"}`},
				call{"write", `{"path":"pkg/__pycache__/m.cpython-312.pyc","content":"TODO cached bytecode\n"}`}),
			tools("", call{"done", `{"summary":"f returns 1","evidence":"wrote pkg/m.py"}`}),
		}}
		j := verdicts("pass")
		h := startWith(t, model, j, Config{NoSandbox: noSandbox})
		h.ask("write f")
		evs := h.finish()
		if finalState(evs).State != types.AgentDone || j.calls() != 1 {
			t.Fatalf("noSandbox=%v: final %+v after %d judge calls (an ignored TODO must not fail the scan)", noSandbox, finalState(evs), j.calls())
		}
		ev := j.req(0).Messages[0].Parts[0].Text
		if !strings.Contains(ev, "\nadd pkg/m.py") || !strings.Contains(ev, "=== pkg/m.py (2 lines)") || !strings.Contains(ev, "+++ b/pkg/m.py") {
			t.Errorf("noSandbox=%v: the real change is missing from the evidence", noSandbox)
		}
		if strings.Contains(ev, "add pkg/__pycache__") || strings.Contains(ev, "=== pkg/__pycache__") || strings.Contains(ev, "+++ b/pkg/__pycache__") || strings.Contains(ev, "+TODO cached bytecode") {
			t.Errorf("noSandbox=%v: ignored change reached the judge:\n%s", noSandbox, ev)
		}
		// The change list published to members still names it, marked.
		ch := of[types.Changes](evs)
		found := false
		for _, c := range ch[len(ch)-1].Entries {
			if strings.HasSuffix(c.Path, ".pyc") {
				found = c.Ignored
			}
		}
		if !found {
			t.Errorf("noSandbox=%v: ignored change not listed as ignored: %+v", noSandbox, ch[len(ch)-1].Entries)
		}
	}
}

// A bash call that ends the shell (`exit 7`) reports the status, a fresh
// shell replaces it in the last reported cwd, and the next call works; file-tool
// path errors name the operation "open" (parity with the C build).
func TestShellExitRestartsAndErrorTexts(t *testing.T) {
	model := &script{steps: []func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error){
		tools("",
			call{"bash", `{"cmd":"mkdir -p sub && cd sub"}`},
			call{"bash", `{"cmd":"echo before; exit 7"}`},
			call{"bash", `{"cmd":"pwd; echo after"}`},
			call{"read", `{"path":"missing.py"}`}),
		tools("", call{"done", `{"summary":"s","evidence":"e"}`}),
	}}
	h := start(t, model, nil, true)
	h.ask("x")
	evs := h.until(terminal)
	r := of[types.ToolResult](evs)
	if r[1].Status != types.ToolError || r[1].Output != "before\n\n[shell exited with status 7; restarted]" {
		t.Errorf("exit result %+v", r[1])
	}
	if r[2].Status != types.ToolOK || !strings.Contains(r[2].Output, "/sub\nafter\n") {
		t.Errorf("after restart (last cwd kept) %+v", r[2])
	}
	if r[3].Output != "open missing.py: no such file or directory" {
		t.Errorf("read error %q", r[3].Output)
	}
}

func TestNewConfigMapsConfiguration(t *testing.T) {
	conf := config.Default()
	cfg := NewConfig(conf, "x", "/d", nil)
	if cfg.Judge == nil || cfg.Judge.Model != "" || !cfg.SpecChecks || cfg.MaxFailures != 5 || cfg.MaxTokens != 16384 ||
		cfg.BashTimeout != 120 || cfg.NoSandbox || cfg.Sandbox != (sandbox.Options{SizePercent: 50}) || cfg.Model != "anthropic/claude-haiku-4-5" {
		t.Fatalf("defaults %+v", cfg)
	}
	conf.Judge.Enabled, conf.Sandbox.Network, conf.Sandbox.Size = false, false, "512M"
	cfg = NewConfig(conf, "x", "/d", nil)
	if cfg.Judge != nil || cfg.Sandbox != (sandbox.Options{SizeBytes: 512 << 20, NoNet: true}) {
		t.Fatalf("judge off, no network, 512M: %+v", cfg)
	}
	conf.Sandbox.Enabled = false
	cfg = NewConfig(conf, "x", "/d", nil)
	if !cfg.NoSandbox || cfg.Sandbox != (sandbox.Options{}) {
		t.Fatalf("sandbox off: %+v", cfg)
	}
}

// TestConfigDrivesAgent runs a task under agent.max_tokens = 777,
// agent.bash_timeout = 1, judge.max_failures = 2, judge.spec_checks =
// false and judge.model = "" and checks each one changed the run.
func TestConfigDrivesAgent(t *testing.T) {
	conf := config.Default()
	rttest.Configure(t, conf)
	conf.Agent.MaxTokens, conf.Agent.BashTimeout = 777, 1
	conf.Judge.MaxFailures, conf.Judge.SpecChecks = 2, false
	model := &script{steps: []func(context.Context, types.ModelRequest, func(types.Body)) (llm.Turn, error){
		tools("", call{"bash", `{"cmd":"sleep 5; echo late"}`}),
		tools("", call{"done", `{"summary":"s","evidence":"e"}`}),
		tools("", call{"done", `{"summary":"s","evidence":"e"}`}),
		tools("", call{"done", `{"summary":"s","evidence":"e"}`}),
	}}
	j := verdicts("fail", "fail", "pass")
	h := startConf(t, model, j, Config{NoSandbox: true}, conf)
	h.ask("x")
	evs := h.until(terminal)
	st := finalState(evs)
	if st.State != types.AgentFailed || !strings.Contains(st.Detail, "2 failed verdicts") {
		t.Fatalf("final %+v", st)
	}
	req := model.req(0)
	if req.MaxTokens != 777 || !strings.Contains(req.System, "timeout_s, default 1 s, max 1800 s") {
		t.Fatalf("max_tokens %d, system prompt %q", req.MaxTokens, req.System)
	}
	res := of[types.ToolResult](evs)
	if res[0].Status != types.ToolCancelled || !strings.Contains(res[0].Output, "timed out after 1s") {
		t.Fatalf("bash result %+v", res[0])
	}
	if j.calls() != 2 || j.verifierCalls() != 0 || j.req(0).Model != "anthropic/test-model" {
		t.Fatalf("judge: %d rubric calls, %d verifier calls, model %q", j.calls(), j.verifierCalls(), j.req(0).Model)
	}
}

func TestUnsupportedKindAnswered(t *testing.T) {
	h := start(t, &script{}, nil, true)
	env := types.New(types.Address{Actor: "test"}, types.Address{Actor: "a1"}, "", types.Notice{Text: "hi"})
	err := h.sys.Send(env)
	if err != nil {
		t.Fatal(err)
	}
	evs := h.until(func(e types.Envelope) bool {
		b, ok := e.Body.(types.Error)
		return ok && b.Code == "unsupported"
	})
	got := evs[len(evs)-1]
	if got.Cause != env.ID || got.From.Actor != "a1" {
		t.Fatalf("unsupported reply %+v, want cause %s from a1", got, env.ID)
	}
}
