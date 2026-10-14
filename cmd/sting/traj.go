package main

// ATIF-v1.7 trajectory recording for `sting ask` (docs.harborframework.com/
// agents/atif, harbor rfcs/0001-trajectory-format.md): one JSON document
// holding the run's messages, reasoning, tool calls at full argument
// fidelity, tool observations and token metrics, written to
// DIR/trajectory.json when --trajectory DIR is given. Recording is passive:
// it only watches the event stream the transcript already prints and never
// touches the model calls, the judge or apply, so the graded state (the
// applied repo plus hidden-test-verifiable output) is unchanged.

import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"time"

	"github.com/lambda-run/Sting/types"
)

const atifSchema = "ATIF-v1.7"

type atifTrajectory struct {
	SchemaVersion string           `json:"schema_version"`
	SessionID     string           `json:"session_id"`
	Agent         atifAgent        `json:"agent"`
	Steps         []*atifStep      `json:"steps"`
	FinalMetrics  atifFinalMetrics `json:"final_metrics"`
}

type atifAgent struct {
	Name      string `json:"name"`
	Version   string `json:"version"`
	ModelName string `json:"model_name,omitempty"`
}

// atifStep is one interaction turn: a user message, a complete agent turn
// (one LLM inference: message, reasoning, its tool calls and their
// observation results, per-turn metrics) or a system event (an error the
// transcript prints as "! code: message").
type atifStep struct {
	StepID       int              `json:"step_id"`
	Timestamp    string           `json:"timestamp,omitempty"`
	Source       string           `json:"source"`
	Message      string           `json:"message"`
	ModelName    string           `json:"model_name,omitempty"`
	Reasoning    string           `json:"reasoning_content,omitempty"`
	ToolCalls    []atifToolCall   `json:"tool_calls,omitempty"`
	Observation  *atifObservation `json:"observation,omitempty"`
	Metrics      *atifMetrics     `json:"metrics,omitempty"`
	LLMCallCount *int             `json:"llm_call_count,omitempty"`
}

type atifToolCall struct {
	ToolCallID   string          `json:"tool_call_id"`
	FunctionName string          `json:"function_name"`
	Arguments    json.RawMessage `json:"arguments"` // the full compact JSON object, never clipped
}

type atifObservation struct {
	Results []atifResult `json:"results"`
}

type atifResult struct {
	SourceCallID string `json:"source_call_id"`
	Content      string `json:"content"` // the tool's full output
}

type atifMetrics struct {
	PromptTokens     int64             `json:"prompt_tokens"`
	CompletionTokens int64             `json:"completion_tokens"`
	CachedTokens     int64             `json:"cached_tokens,omitempty"` // cache-read hits, a subset of prompt_tokens
	Extra            *atifMetricsExtra `json:"extra,omitempty"`
}

type atifMetricsExtra struct {
	CacheWriteTokens int64 `json:"cache_write_tokens,omitempty"`
}

type atifFinalMetrics struct {
	TotalPromptTokens     int64             `json:"total_prompt_tokens"`
	TotalCompletionTokens int64             `json:"total_completion_tokens"`
	TotalCachedTokens     int64             `json:"total_cached_tokens,omitempty"`
	TotalSteps            int               `json:"total_steps"`
	Extra                 *atifMetricsExtra `json:"extra,omitempty"`
}

// trajRecorder folds the ask event stream into ATIF steps. A model turn
// arrives as Delta events (text and thinking interleaved), then Done, and
// only then the turn's executed calls, each ToolCall followed by its
// ToolResult (agent.runTools runs after the stream). A retryable model
// error is emitted before any output streamed; a fatal one may cut a turn
// short, leaving a step with partial message and no metrics.
type trajRecorder struct {
	traj     atifTrajectory
	open     *atifStep // the streaming turn; appended to Steps when it closes
	toolStep *atifStep // the last Done-closed step, where tool calls attach
	written  bool
}

func newTrajRecorder(model string) *trajRecorder {
	return &trajRecorder{traj: atifTrajectory{
		SchemaVersion: atifSchema,
		SessionID:     string(types.NewID()),
		Agent:         atifAgent{Name: "sting", Version: Version, ModelName: model},
	}}
}

// User records the task as the first step.
func (t *trajRecorder) User(task string) {
	t.add(&atifStep{StepID: len(t.traj.Steps) + 1, Timestamp: atifNow(), Source: "user", Message: task})
}

// Delta streams one turn: text builds the message, thinking the reasoning.
func (t *trajRecorder) Delta(d types.Delta) {
	if t.open == nil {
		t.open = &atifStep{StepID: len(t.traj.Steps) + 1, Timestamp: atifNow(), Source: "agent"}
	}
	if d.Channel == types.ChannelThinking {
		t.open.Reasoning += d.Text
		return
	}
	t.open.Message += d.Text
}

// Done closes the streaming turn with its model and token usage.
func (t *trajRecorder) Done(d types.Done) {
	if t.open == nil {
		t.open = &atifStep{StepID: len(t.traj.Steps) + 1, Timestamp: atifNow(), Source: "agent"}
	}
	t.open.ModelName = d.Model
	one := 1
	t.open.LLMCallCount = &one
	t.open.Metrics = &atifMetrics{
		PromptTokens:     d.Usage.InputTokens,
		CompletionTokens: d.Usage.OutputTokens,
		CachedTokens:     d.Usage.CacheReadTokens,
	}
	if d.Usage.CacheWriteTokens != 0 {
		t.open.Metrics.Extra = &atifMetricsExtra{CacheWriteTokens: d.Usage.CacheWriteTokens}
	}
	t.closeOpen()
}

// ToolCall records one validated call of the last closed turn at full
// argument fidelity (the transcript clips to 200 bytes; the trajectory
// must not).
func (t *trajRecorder) ToolCall(c types.ToolCall) {
	s := t.target()
	args := c.Args
	if len(args) == 0 || args[0] != '{' { // the schema requires an object
		args = json.RawMessage("{}")
	}
	s.ToolCalls = append(s.ToolCalls, atifToolCall{ToolCallID: c.CallID, FunctionName: c.Name, Arguments: args})
}

// ToolResult records one tool's full output, matched to its call by id.
func (t *trajRecorder) ToolResult(r types.ToolResult) {
	s := t.target()
	if s.Observation == nil {
		s.Observation = &atifObservation{}
	}
	s.Observation.Results = append(s.Observation.Results, atifResult{SourceCallID: r.CallID, Content: r.Output})
}

// Error records a stream error as a system step; a turn it cut short is
// kept as its own partial agent step.
func (t *trajRecorder) Error(e types.Error) {
	if t.open != nil {
		t.closeOpen()
	}
	t.add(&atifStep{StepID: len(t.traj.Steps) + 1, Timestamp: atifNow(), Source: "system",
		Message: "error " + e.Code + ": " + e.Message})
}

// WriteTo finalizes the trajectory and writes it to dir/trajectory.json,
// returning the path. It is no-op after the first call.
func (t *trajRecorder) WriteTo(dir string) (string, error) {
	if t.written {
		return "", nil
	}
	t.written = true
	if t.open != nil { // a turn cut short by cancellation or failure
		t.closeOpen()
	}
	var final atifFinalMetrics
	for _, s := range t.traj.Steps {
		if s.Metrics != nil {
			final.TotalPromptTokens += s.Metrics.PromptTokens
			final.TotalCompletionTokens += s.Metrics.CompletionTokens
			final.TotalCachedTokens += s.Metrics.CachedTokens
			if s.Metrics.Extra != nil && final.Extra == nil {
				final.Extra = &atifMetricsExtra{}
			}
			if s.Metrics.Extra != nil {
				final.Extra.CacheWriteTokens += s.Metrics.Extra.CacheWriteTokens
			}
		}
	}
	final.TotalSteps = len(t.traj.Steps)
	t.traj.FinalMetrics = final

	// The buffer encoder keeps tool arguments byte-identical (no HTML
	// escaping), like the actor wire codec.
	var buf bytes.Buffer
	enc := json.NewEncoder(&buf)
	enc.SetEscapeHTML(false)
	enc.SetIndent("", "  ")
	if err := enc.Encode(&t.traj); err != nil {
		return "", err
	}
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return "", err
	}
	path := filepath.Join(dir, "trajectory.json")
	if err := os.WriteFile(path, buf.Bytes(), 0o644); err != nil {
		return "", err
	}
	return path, nil
}

func (t *trajRecorder) add(s *atifStep) {
	t.traj.Steps = append(t.traj.Steps, s)
}

func (t *trajRecorder) closeOpen() {
	t.add(t.open)
	t.toolStep = t.open
	t.open = nil
}

// target is the step a tool call or result belongs to: the streaming turn
// while it is open, else the last Done-closed turn.
func (t *trajRecorder) target() *atifStep {
	if t.open != nil {
		return t.open
	}
	if t.toolStep != nil {
		return t.toolStep
	}
	t.open = &atifStep{StepID: len(t.traj.Steps) + 1, Timestamp: atifNow(), Source: "agent"}
	return t.open
}

func atifNow() string {
	return time.Now().UTC().Format(time.RFC3339)
}
