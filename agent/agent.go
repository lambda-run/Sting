// Package agent is Sting's coding agent (spec/protocol.md §8): an actor
// that owns a conversation, a RAM sandbox over the project, a persistent
// agent shell inside it, and a model. It loops model turn → validated tool
// calls → results until the model calls done and the independent judge
// passes the claim; failed verdicts go back to the model as the tool
// result, and five of them end the task as failed.
package agent

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"time"
	"unicode/utf8"

	"github.com/lambda-run/Sting/actor"
	"github.com/lambda-run/Sting/config"
	"github.com/lambda-run/Sting/judge"
	"github.com/lambda-run/Sting/llm"
	"github.com/lambda-run/Sting/sandbox"
	"github.com/lambda-run/Sting/shell"
	"github.com/lambda-run/Sting/types"
)

// Config configures one agent; NewConfig fills it from the configuration.
// LLM is required; Judge nil means `done` is checked mechanically only
// (verdict rubric "mechanical").
type Config struct {
	Name        string
	Model       string // default model; Ask.Model overrides per task
	Dir         string // project directory
	LLM         judge.Streamer
	Judge       *judge.Judge // Model "" = the task's model
	SpecChecks  bool         // run the verifier's specification checks before the rubric call
	MaxFailures int          // failed verdicts that end a task as failed
	MaxTokens   int          // output tokens per model call
	BashTimeout int          // the bash tool's timeout_s when a call gives none
	NoSandbox   bool         // run directly on Dir (writes hit the disk)
	// Sandbox sizes the RAM sandbox; NoNet (no network, own network
	// namespace) needs the sandbox.
	Sandbox sandbox.Options
}

// NewConfig returns the configuration of an agent named name working on
// dir with client, from c (spec/config.md: model, agent.*, judge.*,
// sandbox.*).
func NewConfig(c *config.Config, name, dir string, client judge.Streamer) Config {
	cfg := Config{
		Name: name, Model: c.Model, Dir: dir, LLM: client,
		SpecChecks: c.Judge.SpecChecks, MaxFailures: c.Judge.MaxFailures,
		MaxTokens: c.Agent.MaxTokens, BashTimeout: c.Agent.BashTimeout,
		NoSandbox: !c.Sandbox.Enabled,
	}
	if c.Judge.Enabled {
		cfg.Judge = &judge.Judge{LLM: client, Model: c.Judge.Model}
	}
	if c.Sandbox.Enabled {
		bytes, percent, _ := config.ParseSize(c.Sandbox.Size) // validated by config.Load
		cfg.Sandbox = sandbox.Options{SizeBytes: bytes, SizePercent: percent, NoNet: !c.Sandbox.Network}
	}
	return cfg
}

const (
	maxNudges   = 3 // consecutive tool-less turns tolerated
	maxRetries  = 3 // retryable model errors per call
	maxScanFile = 16 << 20
)

var retryBase = 500 * time.Millisecond

// secretEnv names harness credentials that are not passed to agent shells.
var secretEnv = []string{"STING_ANTHROPIC_API_KEY", "ANTHROPIC_API_KEY", "STING_OPENAI_API_KEY", "OPENAI_API_KEY"}

// New returns the agent's actor handler. Each incarnation gets a fresh
// handler; its sandbox and shell are created on the first task and
// destroyed when the incarnation ends.
func New(cfg Config) actor.Handler {
	return &agent{cfg: cfg}
}

type agent struct {
	cfg Config

	sys   *actor.System
	self  types.Address
	name  string
	llm   judge.Streamer
	judge *judge.Judge

	mu      sync.Mutex
	conv    []types.Message // touched only by the running task's goroutine
	cur     *run
	last    *run // the most recent finished task (immutable once set)
	pending []queued
	ws      *workspace
	closed  bool
	life    context.Context
	paused  bool
	resumed chan struct{}    // closed by resume; non-nil while paused
	shown   types.AgentState // last real (non-pause) state published
}

type queued struct {
	op   types.ID
	text string
}

// run is one task: an Ask and everything merged into it.
type run struct {
	op       types.ID
	model    string
	cancel   context.CancelFunc
	task     []string
	merged   []types.ID
	log      []logEntry
	failures int
	claim    doneArgs   // the latest done call
	checks   checkCache // the verifier's checks for this task
}

type logEntry struct {
	seq    int
	name   string
	args   string
	cmd    string // bash only
	exit   int    // bash exit status; -1 when it did not complete or not bash
	status types.ToolStatus
	output string
}

func (a *agent) Receive(c *actor.Context, env types.Envelope) {
	if a.sys == nil {
		a.bind(c)
	}
	op := env.Op
	if op == "" {
		op = env.ID
	}
	switch b := env.Body.(type) {
	case types.Ask:
		a.ask(op, b)
	case types.Control:
		a.control(b)
	case types.DiffRequest:
		a.publishChanges(op)
	case types.Apply:
		a.apply(op, b)
	case types.JudgeRequest:
		a.judgeOnDemand(op, b)
	default:
		c.Unsupported(env)
	}
}

// judgeOnDemand evaluates the last finished task as it stands now
// (`/judge`): the request's rubric, task and evidence when given, else the
// default rubric, the task's own text and the evidence done would build
// from its transcript, its latest claim and the current diff. It refuses
// while a task runs (its transcript is still moving).
func (a *agent) judgeOnDemand(op types.ID, req types.JudgeRequest) {
	a.mu.Lock()
	busy, paused, last, ws := a.cur != nil, a.paused, a.last, a.ws
	a.mu.Unlock()
	switch {
	case busy:
		a.emit(op, types.Error{Code: "busy", Message: a.name + " is running a task; cancel it or wait before judging", Retryable: true})
		return
	case paused:
		a.emit(op, types.Error{Code: "paused", Message: a.name + " is paused; resume it before judging", Retryable: true})
		return
	case ws == nil || (last == nil && req.Task == ""):
		a.emit(op, types.Error{Code: "nothing_to_judge", Message: a.name + " has not worked on a task yet"})
		return
	}
	if last == nil {
		last = &run{}
	}
	go func() {
		changes, files, err := ws.changes()
		if err != nil {
			a.emit(op, types.Error{Code: "sandbox", Message: err.Error()})
			return
		}
		v, _, err := a.verdict(a.life, nil, last, ws, last.claim, changes, files, req)
		if err != nil {
			a.emit(op, types.Error{Code: "judge", Message: err.Error()})
			return
		}
		a.emit(op, v)
	}()
}

func (a *agent) bind(c *actor.Context) {
	a.sys, a.self, a.life = c.Sys, c.Self, c.Life
	a.name = a.cfg.Name
	if a.name == "" {
		a.name = c.Self.Actor
	}
	m := meterFor(c.Sys)
	if a.cfg.LLM != nil {
		a.llm = metered{inner: a.cfg.LLM, m: m}
	}
	if a.cfg.Judge != nil {
		j := *a.cfg.Judge
		if j.LLM != nil {
			j.LLM = metered{inner: j.LLM, m: m}
		}
		a.judge = &j
	}
	context.AfterFunc(c.Life, a.cleanup)
}

func (a *agent) emit(op types.ID, body types.Body) {
	a.sys.Publish(types.New(a.self, types.Address{}, op, body))
}

func (a *agent) state(op types.ID, st types.AgentStatus, detail string) {
	s := types.AgentState{Agent: a.name, State: st, Detail: detail}
	a.mu.Lock()
	a.shown = s
	a.mu.Unlock()
	a.emit(op, s)
}

// gate is passed before anything new starts (workspace, model call, tool,
// judge). While the agent is paused it publishes agent.state{idle,
// "paused"} and waits for resume or cancellation; the caller then
// publishes the real state of what it starts.
func (a *agent) gate(ctx context.Context, op types.ID) error {
	a.mu.Lock()
	ch := a.resumed
	a.mu.Unlock()
	if ch == nil {
		return ctx.Err()
	}
	a.emit(op, types.AgentState{Agent: a.name, State: types.AgentIdle, Detail: "paused"})
	select {
	case <-ch:
		return ctx.Err()
	case <-ctx.Done():
		return ctx.Err()
	}
}

// targets reports whether a control target names this agent or its
// running task. Called with a.mu held.
func (a *agent) targets(target string) bool {
	return target == "" || target == a.name || (a.cur != nil && types.ID(target) == a.cur.op)
}

func (a *agent) ask(op types.ID, b types.Ask) {
	a.mu.Lock()
	if a.closed {
		a.mu.Unlock()
		a.emit(op, types.OpUpdate{State: types.OpRejected, Detail: "agent stopped"})
		return
	}
	if a.cur != nil {
		a.pending = append(a.pending, queued{op: op, text: b.Text})
		a.mu.Unlock()
		a.emit(op, types.OpUpdate{State: types.OpAccepted, Detail: "queued: delivered to the running task at its next turn"})
		return
	}
	model := b.Model
	if model == "" {
		model = a.cfg.Model
	}
	if model == "" || a.llm == nil {
		a.mu.Unlock()
		a.emit(op, types.Error{Code: "no_model", Message: "no model configured for agent " + a.name})
		a.emit(op, types.OpUpdate{State: types.OpRejected, Detail: "no model"})
		return
	}
	r := &run{op: op, model: model}
	ctx, cancel := context.WithCancel(context.Background())
	r.cancel = cancel
	a.cur = r
	a.mu.Unlock()
	a.emit(op, types.OpUpdate{State: types.OpAccepted})
	go a.loop(ctx, r, b.Text)
}

// control handles cancel, pause and resume aimed at this agent (Target
// empty or its name) or its running task (Target = the task's op). Cancel
// cancels the model call or tool in flight; pause and resume gate what
// starts next. Stop needs nothing here: the runtime ends the incarnation
// and cleanup tears everything down.
func (a *agent) control(b types.Control) {
	switch b.Action {
	case types.ControlCancel:
		a.cancel(b.Target)
	case types.ControlPause:
		a.pause(b.Target)
	case types.ControlResume:
		a.resume(b.Target)
	}
}

func (a *agent) cancel(target string) {
	a.mu.Lock()
	r := a.cur
	match := r != nil && a.targets(target)
	var dropped []queued
	if match {
		dropped, a.pending = a.pending, nil
	}
	a.mu.Unlock()
	if !match {
		return
	}
	r.cancel()
	for _, q := range dropped {
		a.emit(q.op, types.OpUpdate{State: types.OpCancelled, Detail: "cancelled with " + string(r.op)})
	}
}

// pause lets the model call or tool in flight finish and starts nothing
// new until resume. An idle agent is quiescent at once; a running task
// reports the pause when it reaches its next gate.
func (a *agent) pause(target string) {
	a.mu.Lock()
	if a.paused || !a.targets(target) {
		a.mu.Unlock()
		return
	}
	a.paused, a.resumed = true, make(chan struct{})
	idle := a.cur == nil
	a.mu.Unlock()
	if idle {
		a.emit("", types.AgentState{Agent: a.name, State: types.AgentIdle, Detail: "paused"})
	}
}

// resume releases a paused task exactly where it stopped (its gate
// republishes the real state) or, when idle, republishes the last state.
func (a *agent) resume(target string) {
	a.mu.Lock()
	if !a.paused || !a.targets(target) {
		a.mu.Unlock()
		return
	}
	close(a.resumed)
	a.paused, a.resumed = false, nil
	idle, shown := a.cur == nil, a.shown
	a.mu.Unlock()
	if idle {
		if shown.Agent == "" {
			shown = types.AgentState{Agent: a.name, State: types.AgentIdle}
		}
		a.emit("", shown)
	}
}

// cleanup runs when the incarnation ends (stop, restart, system close).
func (a *agent) cleanup() {
	a.mu.Lock()
	a.closed = true
	r, ws := a.cur, a.ws
	a.ws = nil
	a.mu.Unlock()
	if r != nil {
		r.cancel()
	}
	if ws != nil {
		ws.close()
	}
}

func (a *agent) loop(ctx context.Context, r *run, text string) {
	st, detail := a.drive(ctx, r, text)
	r.cancel()
	a.state(r.op, st, detail)
	a.publishChanges(r.op)
	opst := types.OpCompleted
	if st == types.AgentCancelled {
		opst = types.OpCancelled
	}
	for _, op := range append([]types.ID{r.op}, r.merged...) {
		a.emit(op, types.OpUpdate{State: opst, Detail: string(st)})
	}
	a.mu.Lock()
	a.cur, a.last = nil, r
	next := a.pending
	a.pending = nil
	closed, paused := a.closed, a.paused
	a.mu.Unlock()
	if paused && !closed && len(next) == 0 {
		a.emit(r.op, types.AgentState{Agent: a.name, State: types.AgentIdle, Detail: "paused"})
	}
	if len(next) == 0 || closed {
		return
	}
	texts := make([]string, len(next))
	for i, q := range next {
		texts[i] = q.text
	}
	a.ask(next[0].op, types.Ask{Text: strings.Join(texts, "\n\n"), Model: r.model})
}

// drive runs the task to an end state.
func (a *agent) drive(ctx context.Context, r *run, text string) (types.AgentStatus, string) {
	a.emit(r.op, types.OpUpdate{State: types.OpRunning})
	if a.gate(ctx, r.op) != nil {
		return types.AgentCancelled, ""
	}
	a.state(r.op, types.AgentThinking, "")
	ws, err := a.workspace()
	if err != nil {
		a.emit(r.op, types.Error{Code: "workspace", Message: err.Error()})
		return types.AgentFailed, err.Error()
	}
	r.task = append(r.task, text)
	a.appendUser(types.Part{Type: types.PartText, Text: text})
	nudges := 0
	for {
		if ctx.Err() != nil {
			return types.AgentCancelled, ""
		}
		a.injectPending(r)
		if a.gate(ctx, r.op) != nil {
			return types.AgentCancelled, ""
		}
		a.state(r.op, types.AgentThinking, "")
		turn, err := a.call(ctx, r, ws)
		if ctx.Err() != nil {
			return types.AgentCancelled, ""
		}
		if err != nil {
			a.emit(r.op, errorBody(err))
			return types.AgentFailed, "model call: " + err.Error()
		}
		a.emit(r.op, turn.Done)
		if len(turn.Message.Parts) > 0 {
			turn.Message.Role = types.RoleAssistant
			a.conv = append(a.conv, turn.Message)
		}
		var calls []types.Part
		for _, p := range turn.Message.Parts {
			if p.Type == types.PartToolCall {
				calls = append(calls, p)
			}
		}
		if len(calls) == 0 {
			nudges++
			if nudges > maxNudges {
				return types.AgentFailed, fmt.Sprintf("model ended %d consecutive turns without calling a tool", nudges)
			}
			a.appendUser(types.Part{Type: types.PartText, Text: nudge})
			continue
		}
		nudges = 0
		parts, end, detail := a.runTools(ctx, r, ws, calls)
		a.appendUser(parts...)
		if end != "" {
			return end, detail
		}
	}
}

// appendUser adds parts to the conversation, merging into a trailing user
// message so roles keep alternating.
func (a *agent) appendUser(parts ...types.Part) {
	n := len(a.conv)
	if n > 0 && a.conv[n-1].Role == types.RoleUser {
		a.conv[n-1].Parts = append(a.conv[n-1].Parts, parts...)
		return
	}
	a.conv = append(a.conv, types.Message{Role: types.RoleUser, Parts: parts})
}

// injectPending merges asks that arrived while the task ran.
func (a *agent) injectPending(r *run) {
	a.mu.Lock()
	q := a.pending
	a.pending = nil
	a.mu.Unlock()
	for _, p := range q {
		r.task = append(r.task, p.text)
		r.merged = append(r.merged, p.op)
		a.appendUser(types.Part{Type: types.PartText, Text: p.text})
		a.emit(p.op, types.OpUpdate{State: types.OpRunning, Detail: "merged into " + string(r.op)})
	}
}

func errorBody(err error) types.Error {
	var le *llm.Error
	if errors.As(err, &le) {
		return types.Error{Code: le.Code, Message: le.Message, Retryable: le.Retryable}
	}
	return types.Error{Code: "model", Message: err.Error()}
}

// call makes one model call, retrying errors the adapter marks retryable
// (they only occur before any output streamed) with exponential backoff.
func (a *agent) call(ctx context.Context, r *run, ws *workspace) (llm.Turn, error) {
	req := types.ModelRequest{
		Model:     r.model,
		System:    systemPrompt(ws.dir, ws.sb != nil, a.cfg.Sandbox.NoNet, a.cfg.BashTimeout),
		Messages:  a.conv,
		Tools:     Tools(),
		MaxTokens: a.cfg.MaxTokens,
	}
	emit := func(b types.Body) {
		d, ok := b.(types.Delta)
		if ok {
			a.emit(r.op, d)
		}
	}
	for attempt := 0; ; attempt++ {
		turn, err := a.llm.Stream(ctx, req, emit)
		if err == nil {
			return turn, nil
		}
		var le *llm.Error
		if !errors.As(err, &le) || !le.Retryable || attempt >= maxRetries || ctx.Err() != nil {
			return turn, err
		}
		delay := max(retryBase<<attempt, le.RetryAfter)
		a.emit(r.op, types.Error{Code: "retry", Message: fmt.Sprintf("%v; retry %d/%d in %s", err, attempt+1, maxRetries, delay), Retryable: true})
		select {
		case <-time.After(delay):
		case <-ctx.Done():
			return turn, ctx.Err()
		}
	}
}

// runTools executes one turn's tool calls in order. Arguments are
// validated against the tool schema first; invalid calls are denied
// without any effect. It returns the result parts (one per call) and, when
// the task ended, its final state.
func (a *agent) runTools(ctx context.Context, r *run, ws *workspace, calls []types.Part) ([]types.Part, types.AgentStatus, string) {
	parts := make([]types.Part, 0, len(calls))
	var end types.AgentStatus
	var detail string
	for _, call := range calls {
		var out outcome
		res := &out.res
		out.exit = -1
		switch {
		case ctx.Err() != nil:
			*res = types.ToolResult{Status: types.ToolCancelled, Output: "not run: the task was cancelled"}
		case end != "":
			*res = types.ToolResult{Status: types.ToolDenied, Output: "not run: the task already ended (" + string(end) + ")"}
		default:
			err := Validate(call.Name, call.Args)
			if err != nil {
				*res = types.ToolResult{Status: types.ToolDenied, Output: "invalid arguments, nothing was executed: " + err.Error()}
				break
			}
			if a.gate(ctx, r.op) != nil {
				*res = types.ToolResult{Status: types.ToolCancelled, Output: "not run: the task was cancelled while paused"}
				break
			}
			a.emit(r.op, types.ToolCall{CallID: call.CallID, Name: call.Name, Args: call.Args})
			a.state(r.op, types.AgentTool, call.Name)
			out = a.exec(ctx, r, ws, call)
			end, detail = out.end, out.detail
		}
		res.CallID, res.Name = call.CallID, call.Name
		a.emit(r.op, *res)
		r.log = append(r.log, logEntry{seq: len(r.log) + 1, name: call.Name, args: string(call.Args), cmd: out.cmd, exit: out.exit, status: res.Status, output: res.Output})
		parts = append(parts, types.Part{Type: types.PartToolResult, CallID: call.CallID, Name: call.Name, Status: res.Status, Text: res.Output})
	}
	if end == "" && ctx.Err() != nil {
		end = types.AgentCancelled
	}
	return parts, end, detail
}

// outcome is one executed tool call: its result, for bash the command
// and exit status (-1 when it did not complete), and whether it ended the
// task.
type outcome struct {
	res    types.ToolResult
	cmd    string
	exit   int
	end    types.AgentStatus
	detail string
}

func (a *agent) exec(ctx context.Context, r *run, ws *workspace, call types.Part) outcome {
	switch call.Name {
	case toolBash:
		var args bashArgs
		json.Unmarshal(call.Args, &args)
		res, exit := ws.bash(ctx, args, a.cfg.BashTimeout)
		return outcome{res: res, cmd: args.Cmd, exit: exit}
	case toolRead:
		var args readArgs
		json.Unmarshal(call.Args, &args)
		return outcome{res: ws.read(args), exit: -1}
	case toolWrite:
		var args writeArgs
		json.Unmarshal(call.Args, &args)
		return outcome{res: ws.write(args), exit: -1}
	case toolEdit:
		var args editArgs
		json.Unmarshal(call.Args, &args)
		return outcome{res: ws.edit(args), exit: -1}
	}
	var args doneArgs
	json.Unmarshal(call.Args, &args)
	res, end, detail := a.done(ctx, r, ws, args)
	return outcome{res: res, exit: -1, end: end, detail: detail}
}

// done runs the completion gate.
func (a *agent) done(ctx context.Context, r *run, ws *workspace, args doneArgs) (types.ToolResult, types.AgentStatus, string) {
	a.state(r.op, types.AgentJudging, "")
	r.claim = args
	changes, files, err := ws.changes()
	var v types.Verdict
	var checks []judge.CheckResult
	if err == nil {
		v, checks, err = a.verdict(ctx, &r.checks, r, ws, args, changes, files, types.JudgeRequest{})
	}
	if ctx.Err() != nil {
		return types.ToolResult{Status: types.ToolCancelled, Output: "cancelled while judging"}, types.AgentCancelled, ""
	}
	r.failures++
	if err != nil {
		out := fmt.Sprintf("the judge could not evaluate the claim (%v); this counts as failed verdict %d of %d. Call done again once the work is complete.", err, r.failures, a.cfg.MaxFailures)
		a.emit(r.op, types.Error{Code: "judge", Message: err.Error()})
		if r.failures >= a.cfg.MaxFailures {
			return types.ToolResult{Status: types.ToolError, Output: out}, types.AgentFailed, "judge errors"
		}
		return types.ToolResult{Status: types.ToolError, Output: out}, "", ""
	}
	a.emit(r.op, v)
	if v.Pass {
		r.failures--
		return types.ToolResult{Status: types.ToolOK, Output: "verdict: pass (rubric " + v.Rubric + ")"}, types.AgentDone, "verdict passed"
	}
	out := fmt.Sprintf("verdict: FAIL (%d of %d failed verdicts allowed). The task is not complete. Fix every item below, re-run the build/tests after your last edit, and call done again with the new evidence:\n%s",
		r.failures, a.cfg.MaxFailures, judge.Failures(v))
	failed := judge.CheckFailures(checks)
	if failed != "" {
		out += "\n" + failed
	}
	if r.failures >= a.cfg.MaxFailures {
		return types.ToolResult{Status: types.ToolError, Output: out}, types.AgentFailed, fmt.Sprintf("%d failed verdicts", r.failures)
	}
	return types.ToolResult{Status: types.ToolError, Output: out}, "", ""
}

// verdict evaluates a completion claim: the mechanical scan, then, with a
// judge model, the specification checks (when enabled) and the rubric
// call. Empty fields of req default to the default rubric, the run's task
// and the evidence built from the run, the claim, the changes and the
// check results; an Evidence given in req is used as is and no checks
// run. cache (nil = no caching) keeps the verifier's checks across done
// calls of one task. A judge without a model uses the run's model.
func (a *agent) verdict(ctx context.Context, cache *checkCache, r *run, ws *workspace, args doneArgs, changes []types.Change, files judge.Files, req types.JudgeRequest) (types.Verdict, []judge.CheckResult, error) {
	if a.judge == nil {
		return judge.Mechanical(files.Added), nil, nil
	}
	j := *a.judge
	if j.Model == "" {
		j.Model = r.model
	}
	if j.Model == "" {
		j.Model = a.cfg.Model
	}
	if len(req.Rubric.Criteria) == 0 {
		req.Rubric = judge.DefaultRubric()
	}
	if req.Task == "" {
		req.Task = strings.Join(r.task, "\n\n")
	}
	var results []judge.CheckResult
	if req.Evidence == "" {
		section := ""
		// A mechanical failure ends the evaluation without any model call,
		// so the checks would be wasted.
		if a.cfg.SpecChecks && len(judge.Scan(files.Added)) == 0 {
			var unavailable string
			var err error
			results, unavailable, err = a.specChecks(ctx, &j, cache, ws, req.Task, files)
			if err != nil {
				return types.Verdict{}, nil, err
			}
			section = judge.RenderChecks(results, unavailable)
		}
		req.Evidence = evidence(r, args, changes, files, section)
	}
	v, err := j.Evaluate(ctx, req, files.Added)
	return v, results, err
}

// Evidence bounds (bytes). With the judge.Files caps (diff 32 KiB, file
// contents 128 KiB) a bundle stays under about 230 KiB.
const (
	evidenceClaim      = 8 << 10  // each of done.summary and done.evidence
	evidencePostEdit   = 16 << 10 // commands after the last edit
	evidenceCommand    = 2 << 10  // one command's output
	evidenceTranscript = 24 << 10 // the whole transcript
	evidenceEntry      = 2 << 10  // one transcript entry's output
	evidenceChanges    = 200      // change-list entries
)

// evidence renders what the judge may see, most decisive first: the
// claim, the specification-check section (checks: rendered by
// judge.RenderChecks, may be empty), the commands run after the last file
// edit with their exit statuses, the change list, the diff, the full
// post-change content of the changed text files, and the transcript of
// tool calls. Where a section is over budget the newest entries are kept
// and the cut is marked.
func evidence(r *run, d doneArgs, changes []types.Change, files judge.Files, checks string) string {
	var b strings.Builder
	fmt.Fprintf(&b, "## Completion claim (done)\n\nsummary:\n%s\n\nevidence:\n%s\n\n", clip(d.Summary, evidenceClaim), clip(d.Evidence, evidenceClaim))
	b.WriteString(checks)

	lastEdit := 0
	for _, e := range r.log {
		if (e.name == toolWrite || e.name == toolEdit) && e.status == types.ToolOK {
			lastEdit = e.seq
		}
	}
	if lastEdit == 0 {
		b.WriteString("## Commands run after the last file edit, with exit status (no write/edit tool call succeeded: every command)\n\n")
	} else {
		fmt.Fprintf(&b, "## Commands run after the last file edit (#%d), with exit status\n\n", lastEdit)
	}
	b.WriteString("Files changed through bash are not tracked separately; the transcript has the full order.\n\n")
	var cmds []string
	for _, e := range r.log {
		if e.name != toolBash || e.seq <= lastEdit || e.status == types.ToolDenied {
			continue
		}
		status := fmt.Sprintf("exit %d", e.exit)
		if e.exit < 0 {
			status = "did not complete (" + string(e.status) + ")"
		}
		cmds = append(cmds, fmt.Sprintf("#%d $ %s -> %s\n%s\n\n", e.seq, clip(e.cmd, 1024), status, clip(e.output, evidenceCommand)))
	}
	if len(cmds) == 0 {
		b.WriteString("(none)\n\n")
	}
	writeNewest(&b, cmds, evidencePostEdit, "commands")

	fmt.Fprintf(&b, "## Changes in the project (%d)\n\n", len(changes))
	for i, c := range changes {
		if i == evidenceChanges {
			fmt.Fprintf(&b, "… %d more\n", len(changes)-i)
			break
		}
		fmt.Fprintf(&b, "%s %s", c.Op, c.Path)
		if c.Size > 0 {
			fmt.Fprintf(&b, " (%d bytes)", c.Size)
		}
		b.WriteByte('\n')
	}

	b.WriteString("\n## Diff of changed text files (unified, 3 lines of context)\n\n")
	if files.Diff == "" {
		b.WriteString("(no text file changed)\n")
	}
	b.WriteString(files.Diff)
	b.WriteString("\n## Post-change content of changed text files (line-numbered)\n\n")
	if files.Contents == "" {
		b.WriteString("(no text file changed)\n")
	}
	b.WriteString(files.Contents)

	b.WriteString("\n## Transcript of tool calls, in order (#n numbering; later entries happened later)\n\n")
	entries := make([]string, 0, len(r.log))
	for _, e := range r.log {
		out := clip(e.output, evidenceEntry)
		if e.name == toolDone && e.status != types.ToolDenied {
			// Earlier claims: only the fact of rejection, not the previous
			// judge's reasoning, so this evaluation stays independent.
			out = "(earlier claim, rejected)"
		}
		entries = append(entries, fmt.Sprintf("#%d %s %s -> %s\n%s\n\n", e.seq, e.name, clip(e.args, 1024), e.status, out))
	}
	writeNewest(&b, entries, evidenceTranscript, "entries")
	return b.String()
}

// writeNewest writes the newest entries that fit budget, in order,
// preceded by a marker counting the omitted older ones.
func writeNewest(b *strings.Builder, entries []string, budget int, what string) {
	first, size := len(entries), 0
	for first > 0 && size+len(entries[first-1]) <= budget {
		first--
		size += len(entries[first])
	}
	if first > 0 {
		fmt.Fprintf(b, "[%d older %s omitted for length]\n\n", first, what)
	}
	for _, e := range entries[first:] {
		b.WriteString(e)
	}
}

// clip keeps the head and tail of s within n bytes, cutting on UTF-8
// rune boundaries.
func clip(s string, n int) string {
	if len(s) <= n {
		return s
	}
	head, tail := n/2, len(s)-n/2
	for head > 0 && !utf8.RuneStart(s[head]) {
		head--
	}
	for tail < len(s) && !utf8.RuneStart(s[tail]) {
		tail++
	}
	return s[:head] + fmt.Sprintf("\n[… %d bytes elided …]\n", tail-head) + s[tail:]
}

func (a *agent) publishChanges(op types.ID) {
	a.mu.Lock()
	ws := a.ws
	a.mu.Unlock()
	var entries []types.Change
	if ws != nil {
		var err error
		entries, err = ws.diff()
		if err != nil {
			a.emit(op, types.Error{Code: "sandbox", Message: err.Error()})
			return
		}
	}
	a.emit(op, types.Changes{Agent: a.name, Entries: entries})
}

func (a *agent) apply(op types.ID, b types.Apply) {
	a.mu.Lock()
	ws := a.ws
	a.mu.Unlock()
	switch {
	case a.cfg.NoSandbox:
		a.emit(op, types.Error{Code: "no_sandbox", Message: a.name + " runs without a sandbox: its changes are already on disk"})
		return
	case ws == nil:
		a.emit(op, types.Applied{Agent: a.name, Count: 0, Dest: b.Dest})
		return
	}
	n, err := ws.sb.Apply(b.Paths, b.Dest)
	if err != nil {
		a.emit(op, types.Error{Code: "apply", Message: err.Error()})
		return
	}
	dest := b.Dest
	if dest == "" {
		dest = ws.sb.Lower()
	}
	a.emit(op, types.Applied{Agent: a.name, Count: n, Dest: dest})
}

// workspace returns the agent's sandbox+shell, creating them on first use.
func (a *agent) workspace() (*workspace, error) {
	a.mu.Lock()
	ws := a.ws
	a.mu.Unlock()
	if ws != nil {
		return ws, nil
	}
	ws, err := newWorkspace(a.cfg.Dir, a.cfg.NoSandbox, a.cfg.Sandbox)
	if err != nil {
		return nil, err
	}
	a.mu.Lock()
	if a.closed {
		a.mu.Unlock()
		ws.close()
		return nil, errors.New("agent stopped")
	}
	a.ws = ws
	a.mu.Unlock()
	return ws, nil
}

// workspace is where tools act: a sandbox (or the real directory), a
// root confining file tools to the project, and the agent shell.
type workspace struct {
	sb        *sandbox.Sandbox // nil without a sandbox
	sh        *shell.Shell
	shellOpts shell.Options // how sh was started (restarts reuse it)
	root      *os.Root
	dir       string

	mu      sync.Mutex
	touched map[string][]byte // no sandbox: original content of files the file tools changed (nil = absent)
}

func newWorkspace(dir string, noSandbox bool, sbOpts sandbox.Options) (*workspace, error) {
	if noSandbox && sbOpts.NoNet {
		return nil, errors.New("no network requires the sandbox: NoNet and NoSandbox cannot be combined")
	}
	if dir == "" {
		dir = "."
	}
	abs, err := filepath.Abs(dir)
	if err != nil {
		return nil, err
	}
	ws := &workspace{dir: abs}
	opts := shell.Options{Dir: abs, NoUserRC: true, Env: agentEnv()}
	if noSandbox {
		ws.root, err = os.OpenRoot(abs)
		if err != nil {
			return nil, err
		}
		ws.touched = map[string][]byte{}
	} else {
		ws.sb, err = sandbox.New(abs, sbOpts)
		if err != nil {
			return nil, err
		}
		ws.dir = ws.sb.Lower()
		ws.root, err = ws.sb.Root()
		if err != nil {
			ws.sb.Close()
			return nil, err
		}
		opts.Spawner = ws.sb
		opts.Dir = ws.dir
	}
	ws.shellOpts = opts
	ws.sh, err = shell.Start(opts)
	if err != nil {
		ws.close()
		return nil, fmt.Errorf("agent shell: %w", err)
	}
	return ws, nil
}

// agentEnv is the environment minus the harness's own API keys.
func agentEnv() []string {
	env := os.Environ()
	out := env[:0:0]
	for _, kv := range env {
		k, _, _ := strings.Cut(kv, "=")
		secret := false
		for _, s := range secretEnv {
			if k == s {
				secret = true
			}
		}
		if !secret {
			out = append(out, kv)
		}
	}
	return out
}

func (w *workspace) close() {
	if w.sh != nil {
		w.sh.Close()
	}
	if w.sb != nil {
		w.sb.Close() // owns root
		return
	}
	if w.root != nil {
		w.root.Close()
	}
}

// remember records a file's original content before a file tool first
// changes it (only needed without a sandbox, where nothing else can tell
// what changed).
func (w *workspace) remember(rel string) {
	if w.touched == nil {
		return
	}
	w.mu.Lock()
	defer w.mu.Unlock()
	_, seen := w.touched[rel]
	if seen {
		return
	}
	data, err := readLimited(w.root, rel)
	if err != nil {
		data = nil
	}
	w.touched[rel] = data
}

// diff lists changes: the sandbox's upper layer, or (without a sandbox)
// the files the file tools changed; both with ignored changes marked.
func (w *workspace) diff() ([]types.Change, error) {
	if w.sb != nil {
		return w.sb.Diff()
	}
	w.mu.Lock()
	defer w.mu.Unlock()
	paths := make([]string, 0, len(w.touched))
	for p := range w.touched {
		paths = append(paths, p)
	}
	sort.Strings(paths)
	var out []types.Change
	for _, p := range paths {
		orig := w.touched[p]
		now, err := readLimited(w.root, p)
		switch {
		case err != nil && orig != nil:
			out = append(out, types.Change{Path: p, Op: types.ChangeDelete})
		case err != nil:
		case orig == nil:
			out = append(out, types.Change{Path: p, Op: types.ChangeAdd, Size: int64(len(now))})
		case string(orig) != string(now):
			out = append(out, types.Change{Path: p, Op: types.ChangeModify, Size: int64(len(now))})
		}
	}
	sandbox.MarkIgnored(w.dir, out, nil)
	return out, nil
}

// changes returns the change list the judge sees (ignored changes left
// out) and what it sees of it (added lines, diff, post-change contents).
func (w *workspace) changes() ([]types.Change, judge.Files, error) {
	all, err := w.diff()
	if err != nil {
		return nil, judge.Files{}, err
	}
	var ch []types.Change
	for _, c := range all {
		if !c.Ignored {
			ch = append(ch, c)
		}
	}
	readNew := func(p string) ([]byte, error) { return regular(w.root, p) }
	readOld := func(p string) ([]byte, error) {
		w.mu.Lock()
		defer w.mu.Unlock()
		return w.touched[p], nil
	}
	if w.sb != nil {
		lower, err := os.OpenRoot(w.dir)
		if err != nil {
			return nil, judge.Files{}, err
		}
		defer lower.Close()
		readOld = func(p string) ([]byte, error) { return regular(lower, p) }
	}
	files, err := judge.Collect(ch, readOld, readNew)
	return ch, files, err
}

// regular reads up to maxScanFile bytes of a regular file; other types and
// missing files yield nil.
func regular(root *os.Root, p string) ([]byte, error) {
	st, err := root.Lstat(p)
	if errors.Is(err, fs.ErrNotExist) {
		return nil, nil
	}
	if err != nil {
		return nil, err
	}
	if !st.Mode().IsRegular() {
		return nil, nil
	}
	return readLimited(root, p)
}

func readLimited(root *os.Root, p string) ([]byte, error) {
	f, err := root.Open(p)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	data, err := io.ReadAll(bufio.NewReader(io.LimitReader(f, maxScanFile)))
	if err != nil {
		return nil, err
	}
	if data == nil {
		data = []byte{}
	}
	return data, nil
}
