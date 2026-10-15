package main

import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/lambda-run/Sting/types"
)

func loadTrajectory(t *testing.T, path string) atifTrajectory {
	t.Helper()
	data, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	var trajectory atifTrajectory
	err = json.Unmarshal(data, &trajectory)
	if err != nil {
		t.Fatal(err)
	}
	return trajectory
}

func TestTrajectoryFidelityAndAccounting(t *testing.T) {
	rec := newTrajRecorder("anthropic/unpaid-fixture")
	rec.User("preserve full state")
	text := strings.Repeat("delta <>&\n", 10000)
	for i := 0; i < len(text); i += 10 {
		end := min(i+10, len(text))
		rec.Delta(types.Delta{Channel: types.ChannelText, Text: text[i:end]})
	}
	rec.Delta(types.Delta{Channel: types.ChannelThinking, Text: "reasoning"})
	rec.Done(types.Done{Model: "anthropic/unpaid-fixture", Stop: "tool_use", Usage: types.Usage{
		InputTokens: 100, OutputTokens: 20, CacheReadTokens: 30, CacheWriteTokens: 40,
	}})
	args := json.RawMessage(`  {"command":"printf '<>&'","nested":{"n":9007199254740993},"text":"` + strings.Repeat("x", 1000) + `"}  `)
	original := append([]byte(nil), bytes.TrimSpace(args)...)
	rec.ToolCall(types.ToolCall{CallID: "run", Name: "bash", Args: args})
	args[3] = 'X' // the recorder must own its event payload
	rec.ToolResult(types.ToolResult{CallID: "run", Name: "bash", Status: types.ToolError, Output: "full <>& output", Truncated: true})
	// Denied calls have no ToolCall event. Preserve their results without
	// inventing arguments or emitting an invalid ATIF source_call_id.
	rec.ToolResult(types.ToolResult{CallID: "denied", Name: "write", Status: types.ToolDenied, Output: "not executed"})
	rec.Rate(types.TokenRate{TotalIn: 333, TotalOut: 44})
	rec.State(types.AgentState{State: types.AgentFailed, Detail: "fixture failure"})
	dir := filepath.Join(t.TempDir(), "trace")
	path, err := rec.WriteTo(dir)
	if err != nil {
		t.Fatal(err)
	}
	trajectory := loadTrajectory(t, path)
	step := trajectory.Steps[1]
	if step.Message != text || step.Reasoning != "reasoning" || !bytes.Equal(step.ToolCalls[0].Arguments, original) {
		t.Fatal("stream or tool arguments lost fidelity")
	}
	if step.Metrics.PromptTokens != 170 || step.Metrics.CachedTokens != 30 || step.Metrics.Extra.CacheWriteTokens != 40 {
		t.Fatalf("per-step usage: %+v", step.Metrics)
	}
	results := step.Observation.Results
	if results[0].SourceCallID != "run" || results[0].Content != "full <>& output" || results[0].Extra.Status != types.ToolError || !results[0].Extra.Truncated {
		t.Fatalf("result fidelity: %+v", results[0])
	}
	if results[1].SourceCallID != "" || results[1].Extra.CallID != "denied" || results[1].Extra.Status != types.ToolDenied {
		t.Fatalf("unmatched result: %+v", results[1])
	}
	if trajectory.FinalMetrics.TotalPromptTokens != 333 || trajectory.FinalMetrics.TotalCompletionTokens != 44 || trajectory.FinalMetrics.Extra.AgentPromptTokens != 170 || !trajectory.FinalMetrics.Extra.AggregateMeterAvailable {
		t.Fatalf("aggregate usage: %+v", trajectory.FinalMetrics)
	}
	if trajectory.Extra.FinalState != types.AgentFailed || trajectory.Extra.FinalDetail != "fixture failure" {
		t.Fatalf("state: %+v", trajectory.Extra)
	}
	for _, entry := range []struct {
		path string
		mode os.FileMode
	}{{dir, 0700}, {path, 0600}} {
		info, statErr := os.Stat(entry.path)
		if statErr != nil {
			t.Fatal(statErr)
		}
		if info.Mode().Perm() != entry.mode {
			t.Fatalf("%s mode %o, want %o", entry.path, info.Mode().Perm(), entry.mode)
		}
	}
}

func TestTrajectoryPartialCancellationAndError(t *testing.T) {
	rec := newTrajRecorder("anthropic/unpaid-fixture")
	rec.User("cancel")
	rec.Delta(types.Delta{Text: "partial output"})
	rec.Delta(types.Delta{Channel: types.ChannelThinking, Text: "partial reasoning"})
	rec.Cancel()
	rec.Error(types.Error{Code: "cancelled", Message: "interrupted", Retryable: false})
	rec.State(types.AgentState{State: types.AgentCancelled, Detail: "user cancelled"})
	path, err := rec.WriteTo(filepath.Join(t.TempDir(), "trace"))
	if err != nil {
		t.Fatal(err)
	}
	trajectory := loadTrajectory(t, path)
	partial := trajectory.Steps[1]
	if partial.Message != "partial output" || partial.Reasoning != "partial reasoning" || !partial.Extra.Partial || partial.Metrics != nil || partial.LLMCallCount != nil {
		t.Fatalf("partial step: %+v", partial)
	}
	if trajectory.Steps[2].Extra.Error.Code != "cancelled" || !trajectory.Extra.CancellationRequested || trajectory.Extra.FinalState != types.AgentCancelled {
		t.Fatal("lost error or cancellation")
	}
}

func TestTrajectoryUnexpectedArgumentsRetained(t *testing.T) {
	for _, args := range [][]byte{[]byte(`[]`), []byte(`null`), nil, {0xff, '{'}} {
		rec := newTrajRecorder("anthropic/unpaid-fixture")
		rec.User("invalid event")
		rec.Done(types.Done{Model: "anthropic/unpaid-fixture"})
		rec.ToolCall(types.ToolCall{CallID: "unexpected", Name: "bash", Args: args})
		rec.ToolResult(types.ToolResult{CallID: "unexpected", Name: "bash", Status: types.ToolDenied, Output: "invalid arguments"})
		path, err := rec.WriteTo(filepath.Join(t.TempDir(), "trace"))
		if err == nil || path == "" {
			t.Fatal("expected a saved trace and fidelity error")
		}
		trajectory := loadTrajectory(t, path)
		step := trajectory.Steps[1]
		if len(step.ToolCalls) != 0 || !bytes.Equal(step.Extra.UnrepresentedCalls[0].Args, args) || step.Observation.Results[0].SourceCallID != "" {
			t.Fatal("unexpected arguments fabricated or lost")
		}
	}
}

func TestTrajectoryWriteRetryAndIdempotence(t *testing.T) {
	rec := newTrajRecorder("anthropic/unpaid-fixture")
	rec.User("retry storage")
	dir := t.TempDir()
	blocked := filepath.Join(dir, "file")
	err := os.WriteFile(blocked, []byte("existing bytes"), 0600)
	if err != nil {
		t.Fatal(err)
	}
	_, err = rec.WriteTo(blocked)
	if err == nil {
		t.Fatal("expected destination error")
	}
	path, err := rec.WriteTo(filepath.Join(dir, "valid"))
	if err != nil {
		t.Fatal(err)
	}
	again, err := rec.WriteTo(filepath.Join(dir, "unused"))
	if err != nil || path != again {
		t.Fatalf("idempotent path %q %q, error %v", path, again, err)
	}
}

func TestTrajectoryRejectsUnsafeDestination(t *testing.T) {
	root := t.TempDir()
	public := filepath.Join(root, "public")
	err := os.Mkdir(public, 0755)
	if err != nil {
		t.Fatal(err)
	}
	err = os.Chmod(public, 0755)
	if err != nil {
		t.Fatal(err)
	}
	if prepareTrajectoryDir(public) == nil {
		t.Fatal("accepted a readable destination")
	}
	link := filepath.Join(root, "link")
	err = os.Symlink(root, link)
	if err != nil {
		t.Fatal(err)
	}
	if prepareTrajectoryDir(link) == nil {
		t.Fatal("accepted a symlink destination")
	}
	if prepareTrajectoryDir(filepath.Join(root, "missing-parent", "trace")) == nil {
		t.Fatal("created an unspecified parent directory")
	}
}

func TestTrajectoryUpstreamAttempts(t *testing.T) {
	rec := newTrajRecorder("anthropic/unpaid-fixture")
	rec.User("preserve authoritative attempts")
	doneAttempts := types.UpstreamAttempts{Generation: 3, Transport: 2, Control: 1, Failed: 1}
	errorAttempts := types.UpstreamAttempts{Generation: 2, Transport: 1, Control: 1, Failed: 2}
	rec.Done(types.Done{Model: "anthropic/unpaid-fixture", UpstreamAttempts: &doneAttempts})
	rec.Error(types.Error{Code: "upstream", Message: "real failure", UpstreamAttempts: &errorAttempts})
	rec.Done(types.Done{Model: "anthropic/unpaid-fixture"})
	path, err := rec.WriteTo(filepath.Join(t.TempDir(), "trace"))
	if err != nil {
		t.Fatal(err)
	}
	trajectory := loadTrajectory(t, path)
	done := trajectory.Steps[1].Extra.UpstreamAttempts
	failed := trajectory.Steps[2].Extra.Error.UpstreamAttempts
	if done == nil || *done != doneAttempts || failed == nil || *failed != errorAttempts {
		t.Fatalf("lost authoritative summaries: done=%+v error=%+v", done, failed)
	}
	if trajectory.Steps[3].Extra.UpstreamAttempts != nil {
		t.Fatal("fabricated a summary for an event without upstream accounting")
	}
	if trajectory.Extra.UpstreamAttemptsScope != "observed_done_and_error_events_only" {
		t.Fatal("missing attempt accounting scope")
	}
}
