package main

// Passive ATIF-v1.7 recording of the ask event stream. The event stream does
// not expose judge/verifier conversations or unfinished provider tool arguments;
// the document explicitly records those limitations rather than inventing them.

import (
	"bytes"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"syscall"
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
	Notes         string           `json:"notes"`
	Extra         atifRunExtra     `json:"extra"`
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
	Extra        *atifStepExtra   `json:"extra,omitempty"`
}

type atifRunExtra struct {
	FinalState            types.AgentStatus `json:"final_state,omitempty"`
	FinalDetail           string            `json:"final_detail,omitempty"`
	CancellationRequested bool              `json:"cancellation_requested,omitempty"`
	Verdicts              []types.Verdict   `json:"verdicts,omitempty"`
	UpstreamAttemptsScope string            `json:"upstream_attempts_scope"`
	Omissions             []string          `json:"omissions"`
}

type atifToolCall struct {
	ToolCallID   string          `json:"tool_call_id"`
	FunctionName string          `json:"function_name"`
	Arguments    json.RawMessage `json:"arguments"` // the full compact JSON object, never clipped
}

type atifStepExtra struct {
	Partial            bool                    `json:"partial,omitempty"`
	StopReason         string                  `json:"stop_reason,omitempty"`
	UnrepresentedCalls []atifUnrepresentedCall `json:"unrepresented_calls,omitempty"`
	Error              *types.Error            `json:"error,omitempty"`
	UpstreamAttempts   *types.UpstreamAttempts `json:"upstream_attempts,omitempty"`
}

// []byte is encoded as base64, preserving even malformed UTF-8 event bytes.
type atifUnrepresentedCall struct {
	CallID string `json:"call_id"`
	Name   string `json:"name"`
	Args   []byte `json:"arguments_base64"`
}

type atifObservation struct {
	Results []atifResult `json:"results"`
}

type atifResult struct {
	SourceCallID string          `json:"source_call_id,omitempty"`
	Content      string          `json:"content"`
	Extra        atifResultExtra `json:"extra"`
}

type atifResultExtra struct {
	CallID    string           `json:"call_id"`
	Name      string           `json:"name"`
	Status    types.ToolStatus `json:"status"`
	Truncated bool             `json:"truncated"`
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
	TotalPromptTokens     int64           `json:"total_prompt_tokens"`
	TotalCompletionTokens int64           `json:"total_completion_tokens"`
	TotalSteps            int             `json:"total_steps"`
	Extra                 *atifFinalExtra `json:"extra"`
}

type atifFinalExtra struct {
	AgentPromptTokens       int64 `json:"completed_agent_prompt_tokens"`
	AgentCompletionTokens   int64 `json:"completed_agent_completion_tokens"`
	AgentCachedTokens       int64 `json:"completed_agent_cache_read_tokens"`
	AgentCacheWriteTokens   int64 `json:"completed_agent_cache_write_tokens"`
	AggregateMeterAvailable bool  `json:"aggregate_meter_available"`
}

// trajRecorder folds the ask event stream into ATIF steps. A model turn
// arrives as Delta events (text and thinking interleaved), then Done, and
// only then the turn's executed calls, each ToolCall followed by its
// ToolResult (agent.runTools runs after the stream). A retryable model
// error is emitted before any output streamed; a fatal one may cut a turn
// short, leaving a step with partial message and no metrics.
type trajRecorder struct {
	traj        atifTrajectory
	open        *atifStep // the streaming turn; appended to Steps when it closes
	toolStep    *atifStep // the last Done-closed step, where tool calls attach
	written     string
	text        strings.Builder
	thinking    strings.Builder
	rate        *types.TokenRate
	fidelityErr error
}

func newTrajRecorder(model string) *trajRecorder {
	return &trajRecorder{traj: atifTrajectory{
		SchemaVersion: atifSchema,
		SessionID:     string(types.NewID()),
		Agent:         atifAgent{Name: "sting", Version: Version, ModelName: model},
		Extra: atifRunExtra{UpstreamAttemptsScope: "observed_done_and_error_events_only", Omissions: []string{
			"system_prompt", "tool_definitions", "judge_verifier_conversations",
			"judge_verifier_tool_calls_and_results", "partial_provider_tool_arguments",
			"aggregate_cache_counts", "cost_usd", "token_ids", "judge_verifier_upstream_attempts",
		}},
		Notes: "Steps contain CLI-visible agent inference and executed tool events. Judge/verifier conversations, their tool arguments/results, and unfinished provider tool arguments are not exposed by this event source. Final token totals include agent, judge and verifier when the aggregate meter is available; otherwise they cover completed agent calls only. Per-step metrics and final_metrics.extra.completed_agent_* cover only completed agent calls. Prompt totals include cache reads and writes. Aggregate cache counts and costs are unknown and omitted. Provider usage for interrupted calls may be unavailable.",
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
		t.thinking.WriteString(d.Text)
		return
	}
	t.text.WriteString(d.Text)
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
		PromptTokens:     d.Usage.InputTokens + d.Usage.CacheReadTokens + d.Usage.CacheWriteTokens,
		CompletionTokens: d.Usage.OutputTokens,
		CachedTokens:     d.Usage.CacheReadTokens,
	}
	if d.Usage.CacheWriteTokens != 0 {
		t.open.Metrics.Extra = &atifMetricsExtra{CacheWriteTokens: d.Usage.CacheWriteTokens}
	}
	if t.open.Extra == nil {
		t.open.Extra = &atifStepExtra{}
	}
	t.open.Extra.StopReason = d.Stop
	t.open.Extra.UpstreamAttempts = d.UpstreamAttempts
	t.closeOpen()
}

// ToolCall records one validated call of the last closed turn at full
// argument fidelity (the transcript clips to 200 bytes; the trajectory
// must not).
func (t *trajRecorder) ToolCall(c types.ToolCall) {
	s := t.target()
	args := bytes.TrimSpace(c.Args)
	if !json.Valid(args) || len(args) == 0 || args[0] != '{' {
		if s.Extra == nil {
			s.Extra = &atifStepExtra{}
		}
		s.Extra.UnrepresentedCalls = append(s.Extra.UnrepresentedCalls, atifUnrepresentedCall{
			CallID: c.CallID, Name: c.Name, Args: append([]byte(nil), c.Args...),
		})
		t.fidelityErr = fmt.Errorf("tool call %q arguments are not a JSON object; original bytes retained in step extra", c.CallID)
		return
	}
	args = append(json.RawMessage(nil), args...)
	s.ToolCalls = append(s.ToolCalls, atifToolCall{ToolCallID: c.CallID, FunctionName: c.Name, Arguments: args})
}

// ToolResult records one tool's full output, matched to its call by id.
func (t *trajRecorder) ToolResult(r types.ToolResult) {
	s := t.target()
	if s.Observation == nil {
		s.Observation = &atifObservation{}
	}
	result := atifResult{Content: r.Output, Extra: atifResultExtra{
		CallID: r.CallID, Name: r.Name, Status: r.Status, Truncated: r.Truncated,
	}}
	for _, call := range s.ToolCalls {
		if call.ToolCallID == r.CallID {
			result.SourceCallID = r.CallID
			break
		}
	}
	s.Observation.Results = append(s.Observation.Results, result)
}

// Error records a stream error as a system step; a turn it cut short is
// kept as its own partial agent step.
func (t *trajRecorder) Error(e types.Error) {
	if t.open != nil {
		t.markPartial()
		t.closeOpen()
	}
	t.add(&atifStep{StepID: len(t.traj.Steps) + 1, Timestamp: atifNow(), Source: "system",
		Message: "error " + e.Code + ": " + e.Message, Extra: &atifStepExtra{Error: &e}})
}

func (t *trajRecorder) State(s types.AgentState) {
	t.traj.Extra.FinalState = s.State
	t.traj.Extra.FinalDetail = s.Detail
}

func (t *trajRecorder) Rate(r types.TokenRate) {
	t.rate = &r
}

func (t *trajRecorder) Verdict(v types.Verdict) {
	t.traj.Extra.Verdicts = append(t.traj.Extra.Verdicts, v)
}

func (t *trajRecorder) Cancel() {
	t.traj.Extra.CancellationRequested = true
}

func (t *trajRecorder) markPartial() {
	if t.open.Extra == nil {
		t.open.Extra = &atifStepExtra{}
	}
	t.open.Extra.Partial = true
}

// WriteTo finalizes the trajectory and writes it to dir/trajectory.json,
// returning the path. It is no-op after the first call.
func (t *trajRecorder) WriteTo(dir string) (string, error) {
	if t.written != "" {
		return t.written, t.fidelityErr
	}
	if t.open != nil {
		t.markPartial()
		t.closeOpen()
	}
	var final atifFinalMetrics
	final.Extra = &atifFinalExtra{AggregateMeterAvailable: t.rate != nil}
	for _, s := range t.traj.Steps {
		if s.Metrics != nil {
			final.TotalPromptTokens += s.Metrics.PromptTokens
			final.TotalCompletionTokens += s.Metrics.CompletionTokens
			final.Extra.AgentCachedTokens += s.Metrics.CachedTokens
			if s.Metrics.Extra != nil {
				final.Extra.AgentCacheWriteTokens += s.Metrics.Extra.CacheWriteTokens
			}
		}
	}
	final.Extra.AgentPromptTokens = final.TotalPromptTokens
	final.Extra.AgentCompletionTokens = final.TotalCompletionTokens
	if t.rate != nil {
		final.TotalPromptTokens = t.rate.TotalIn
		final.TotalCompletionTokens = t.rate.TotalOut
	}
	final.TotalSteps = len(t.traj.Steps)
	t.traj.FinalMetrics = final

	err := prepareTrajectoryDir(dir)
	if err != nil {
		return "", err
	}
	path := filepath.Join(dir, "trajectory.json")
	file, err := os.CreateTemp(dir, ".trajectory-*")
	if err != nil {
		return "", err
	}
	temp := file.Name()
	defer os.Remove(temp)
	enc := json.NewEncoder(file)
	enc.SetEscapeHTML(false)
	err = enc.Encode(&t.traj)
	if err != nil {
		file.Close()
		return "", err
	}
	err = file.Sync()
	if err != nil {
		file.Close()
		return "", err
	}
	err = file.Close()
	if err != nil {
		return "", err
	}
	err = os.Rename(temp, path)
	if err != nil {
		return "", err
	}
	t.written = path
	return path, t.fidelityErr
}

// The final directory is private and owned by this user. Its parent must
// already exist; never follow a destination symlink or chmod another object.
func prepareTrajectoryDir(dir string) error {
	err := os.Mkdir(dir, 0o700)
	if err != nil && !os.IsExist(err) {
		return err
	}
	info, err := os.Lstat(dir)
	if err != nil {
		return err
	}
	stat, ok := info.Sys().(*syscall.Stat_t)
	if !info.IsDir() || !ok || stat.Uid != uint32(os.Geteuid()) || info.Mode().Perm() != 0o700 {
		return fmt.Errorf("trajectory directory must be owned by current user with mode 0700: %s", dir)
	}
	return nil
}

func (t *trajRecorder) add(s *atifStep) {
	t.traj.Steps = append(t.traj.Steps, s)
}

func (t *trajRecorder) closeOpen() {
	t.open.Message = t.text.String()
	t.open.Reasoning = t.thinking.String()
	t.text.Reset()
	t.thinking.Reset()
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
