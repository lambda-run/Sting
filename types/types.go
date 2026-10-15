// Package types is the one file to read when debugging Sting.
//
// Every message that crosses an actor, process or client boundary is an
// Envelope whose Body is one of the payload structs below. Nothing else is
// sent anywhere. The C implementation mirrors this file field-for-field in
// include/sting/types.h; both must round-trip spec/vectors/envelopes.jsonl
// byte-for-byte (see spec/protocol.md for the JSON encoding rules).
//
// Wire format: JSON Lines, one Envelope per line, fields in declaration
// order, no floats.
package types

import "encoding/json"

// ID identifies a message or an operation: 24 lowercase hex characters,
// 16 of Unix nanoseconds followed by 8 random. Time-ordered, never reused.
type ID string

// Address names an actor and the incarnation the sender believes is alive.
// A message whose Inc does not match the live incarnation is stale and is
// rejected instead of delivered (no completion may target a restarted
// actor). Inc 0 means "whatever incarnation is current".
type Address struct {
	Actor string `json:"actor"`
	Inc   uint64 `json:"inc,omitempty"`
}

// Envelope is the only thing that moves between actors, processes and
// clients.
type Envelope struct {
	ID        ID      `json:"id"`                  // unique message id
	Op        ID      `json:"op,omitempty"`        // logical operation this message belongs to
	Cause     ID      `json:"cause,omitempty"`     // message that caused this one
	From      Address `json:"from"`                // authenticated sender
	To        Address `json:"to"`                  // recipient; empty Actor = session broadcast
	Principal string  `json:"principal,omitempty"` // "human:<name>" or "agent:<name>" on whose behalf
	Time      int64   `json:"time"`                // Unix nanoseconds at creation
	Kind      Kind    `json:"kind"`                // selects the Body type (see bodyOf)
	Body      Body    `json:"body"`
}

// Body is implemented by every payload struct.
type Body interface{ Kind() Kind }

// Kind discriminates Envelope.Body.
type Kind string

const (
	KindHello      Kind = "hello"         // client -> session: identify
	KindWelcome    Kind = "welcome"       // session -> client: accepted
	KindMember     Kind = "member"        // session -> all: someone joined or left
	KindSession    Kind = "session.state" // session -> all: model and shell state every terminal renders
	KindInput      Kind = "input"         // any principal submits a line
	KindRoute      Kind = "route"         // classifier decision for an input
	KindShellRun   Kind = "shell.run"     // run a command in the interactive shell
	KindShellStart Kind = "shell.start"   // shell accepted the command; PTY now owns the keyboard
	KindPTYInput   Kind = "pty.in"        // raw bytes for the shell's PTY
	KindPTYOutput  Kind = "pty.out"       // raw bytes the shell's PTY produced
	KindResize     Kind = "pty.resize"    // terminal size changed
	KindShellDone  Kind = "shell.done"    // command finished
	KindAsk        Kind = "agent.ask"     // send text to an agent
	KindSpawn      Kind = "agent.spawn"   // start N agents on one task
	KindAgentState Kind = "agent.state"   // agent lifecycle change
	KindDelta      Kind = "llm.delta"     // streamed model text
	KindToolCall   Kind = "llm.tool"      // complete, validated tool request
	KindToolResult Kind = "tool.result"   // tool outcome fed back to the model
	KindDone       Kind = "llm.done"      // model turn finished, with usage
	KindOpState    Kind = "op.state"      // operation lifecycle milestone
	KindTokenRate  Kind = "tokens"        // periodic burn-rate sample
	KindJudgeReq   Kind = "judge.req"     // evaluate a completion claim
	KindVerdict    Kind = "judge.verdict"
	KindDiff       Kind = "sandbox.diff"    // list an agent's uncommitted changes
	KindChanges    Kind = "sandbox.changes" // the change list
	KindApply      Kind = "sandbox.apply"   // dump sandbox changes to disk
	KindApplied    Kind = "sandbox.applied"
	KindHookFire   Kind = "hook.fire"  // a hook ran
	KindHookStack  Kind = "hook.stack" // a hotkey slot's stack changed
	KindControl    Kind = "control"    // control lane: never dropped, never queued behind work
	KindError      Kind = "error"
	KindNotice     Kind = "notice" // session -> all: informational output of a meta-command
)

// ---- session / multiplayer ----

// Member is one participant in a session.
type Member struct {
	Principal string `json:"principal"` // "human:<name>" or "agent:<name>"
	Client    string `json:"client"`    // free-form client description
}

type Hello struct {
	Principal string `json:"principal"`
	Client    string `json:"client"`
	Version   string `json:"version"`
	Token     string `json:"token,omitempty"` // session secret for non-local transports
}

type Welcome struct {
	Session   string   `json:"session"`
	Cwd       string   `json:"cwd"`
	Members   []Member `json:"members"`
	Principal string   `json:"principal"` // the principal assigned to this connection, unique in the session
}

type MemberEvent struct {
	Member Member `json:"member"`
	Joined bool   `json:"joined"`
}

// SessionState is the session-wide state every member's terminal renders:
// the status bar's model and the route indicator's classifier environment.
// The session sends it to each member right after Welcome and broadcasts it
// whenever any field changes.
type SessionState struct {
	Model     string   `json:"model"` // default model for new tasks
	Cwd       string   `json:"cwd"`   // the interactive shell's cwd
	Path      string   `json:"path"`  // the interactive shell's $PATH
	Functions []string `json:"functions,omitempty"`
	Aliases   []string `json:"aliases,omitempty"`
}

// ---- input routing (the inverted terminal) ----

// Route is where an input line goes.
type Route string

const (
	RouteShell Route = "shell" // valid bash whose commands resolve: run it
	RouteLLM   Route = "llm"   // everything else: send to the model
	RouteMore  Route = "more"  // incomplete shell construct: read another line
	RouteNone  Route = "none"  // blank input
)

// Reason explains a Route. See spec/classify.md for the exact rules.
type Reason string

const (
	ReasonForced      Reason = "forced"       // "$ " prefix or explicit Force
	ReasonEmpty       Reason = "empty"        // only whitespace
	ReasonComment     Reason = "comment"      // only comments: prose by construction
	ReasonSyntax      Reason = "syntax_error" // the bash parser rejected it
	ReasonIncomplete  Reason = "incomplete"   // open quote/heredoc/compound whose commands resolve
	ReasonContraction Reason = "contraction"  // unclosed ' inside a word (it's, don't)
	ReasonUnresolved  Reason = "unresolved"   // a command word is not a builtin/keyword/alias/function/executable
	ReasonProse       Reason = "prose"        // resolved command with English function-word arguments
	ReasonQuestion    Reason = "question"     // last word ends in '?' and matches no file
	ReasonResolved    Reason = "resolved"     // every command word resolved
	ReasonMeta        Reason = "meta"         // a meta-command line, published by the UI; classify never returns it
)

type Input struct {
	Text  string `json:"text"`
	Force Route  `json:"force,omitempty"` // "" = classify; "shell" or "llm" = skip classification
}

type Routed struct {
	Text     string   `json:"text"`
	Route    Route    `json:"route"`
	Reason   Reason   `json:"reason"`
	Detail   string   `json:"detail,omitempty"`   // offending word or parser message
	Commands []string `json:"commands,omitempty"` // command words found, in source order
}

// ---- interactive shell ----

type ShellRun struct {
	Cmd string `json:"cmd"`
}

type ShellStart struct {
	Cmd string `json:"cmd"`
}

type PTYInput struct {
	Data []byte `json:"data"` // base64 on the wire
}

type PTYOutput struct {
	Data []byte `json:"data"` // base64 on the wire
}

type Resize struct {
	Rows uint16 `json:"rows"`
	Cols uint16 `json:"cols"`
}

type ShellDone struct {
	Status int    `json:"status"` // $? of the command
	Cwd    string `json:"cwd"`    // shell's cwd afterwards
}

// ---- agents and models ----

type Ask struct {
	Text  string `json:"text"`
	Agent string `json:"agent,omitempty"` // target agent; "" = the session's default agent
	Model string `json:"model,omitempty"` // "provider/model"; "" = configured default
}

type Spawn struct {
	Count int    `json:"count"`
	Task  string `json:"task"`
	Model string `json:"model,omitempty"`
}

// AgentStatus is an agent's coarse lifecycle state.
type AgentStatus string

const (
	AgentIdle      AgentStatus = "idle"
	AgentThinking  AgentStatus = "thinking" // model stream open
	AgentTool      AgentStatus = "tool"     // executing a tool call
	AgentJudging   AgentStatus = "judging"  // completion claim under evaluation
	AgentDone      AgentStatus = "done"     // judge passed
	AgentFailed    AgentStatus = "failed"
	AgentCancelled AgentStatus = "cancelled"
)

type AgentState struct {
	Agent  string      `json:"agent"`
	State  AgentStatus `json:"state"`
	Detail string      `json:"detail,omitempty"`
}

// Channel separates visible text from reasoning in a model stream.
type Channel string

const (
	ChannelText     Channel = "text"
	ChannelThinking Channel = "thinking"
)

type Delta struct {
	Channel Channel `json:"channel"`
	Text    string  `json:"text"`
}

// ToolCall is emitted only after the provider marked the call complete, the
// arguments parsed as JSON and validated against the tool schema. Partial
// argument fragments are never visible outside the provider adapter and can
// never execute.
type ToolCall struct {
	CallID string          `json:"call_id"`
	Name   string          `json:"name"`
	Args   json.RawMessage `json:"args"` // compact JSON object
}

// ToolStatus is the outcome of one tool execution.
type ToolStatus string

const (
	ToolOK        ToolStatus = "ok"
	ToolError     ToolStatus = "error"     // ran, failed
	ToolDenied    ToolStatus = "denied"    // refused before any effect
	ToolCancelled ToolStatus = "cancelled" // stopped; effect state unknown
)

type ToolResult struct {
	CallID    string     `json:"call_id"`
	Name      string     `json:"name"`
	Status    ToolStatus `json:"status"`
	Output    string     `json:"output"`
	Truncated bool       `json:"truncated,omitempty"`
}

// Usage is provider-confirmed token accounting for one model turn.
type Usage struct {
	InputTokens      int64 `json:"input_tokens"`
	OutputTokens     int64 `json:"output_tokens"`
	CacheReadTokens  int64 `json:"cache_read_tokens,omitempty"`
	CacheWriteTokens int64 `json:"cache_write_tokens,omitempty"`
}

// UpstreamAttempts is optional backend-reported attempt accounting. Class
// labels and values come from the backend; failed may overlap the other counts.
// It is not a cost estimate. An absent object means unreported, never one call.
type UpstreamAttempts struct {
	Generation int64 `json:"generation"`
	Transport  int64 `json:"transport"`
	Control    int64 `json:"control"`
	Failed     int64 `json:"failed"`
}

type Done struct {
	Model            string            `json:"model"`
	Stop             string            `json:"stop"` // provider stop reason, verbatim
	Usage            Usage             `json:"usage"`
	UpstreamAttempts *UpstreamAttempts `json:"upstream_attempts,omitempty"`
}

// OpState is a milestone of an operation. Received, accepted, running and
// completed are different facts; a timeout is Unknown, never a failure.
type OpState string

const (
	OpReceived  OpState = "received"
	OpAccepted  OpState = "accepted"
	OpRunning   OpState = "running"
	OpCompleted OpState = "completed"
	OpRejected  OpState = "rejected"
	OpCancelled OpState = "cancelled"
	OpUnknown   OpState = "unknown"
)

type OpUpdate struct {
	State  OpState `json:"state"`
	Detail string  `json:"detail,omitempty"`
}

// TokenRate is a burn-rate sample over the last WindowMS milliseconds.
// Rates are tokens per second x1000 so the wire carries no floats.
type TokenRate struct {
	WindowMS    int64 `json:"window_ms"`
	InMilliPS   int64 `json:"in_milli_ps"`
	OutMilliPS  int64 `json:"out_milli_ps"`
	TotalIn     int64 `json:"total_in"`
	TotalOut    int64 `json:"total_out"`
	ActiveCalls int   `json:"active_calls"`
}

// ---- model conversation (provider-neutral; not envelope bodies) ----

// Role is who authored a conversation message.
type Role string

const (
	RoleUser      Role = "user"
	RoleAssistant Role = "assistant"
)

// PartType discriminates Part.
type PartType string

const (
	PartText       PartType = "text"
	PartThinking   PartType = "thinking"    // model reasoning; Signature carries the provider's opaque proof
	PartToolCall   PartType = "tool_call"   // assistant asked for a tool (CallID, Name, Args)
	PartToolResult PartType = "tool_result" // user-side answer to a tool call (CallID, Name, Status, Text)
)

// Part is one piece of a conversation message.
type Part struct {
	Type      PartType        `json:"type"`
	Text      string          `json:"text,omitempty"`
	CallID    string          `json:"call_id,omitempty"`
	Name      string          `json:"name,omitempty"`
	Args      json.RawMessage `json:"args,omitempty"`
	Status    ToolStatus      `json:"status,omitempty"`
	Signature string          `json:"signature,omitempty"`
}

type Message struct {
	Role  Role   `json:"role"`
	Parts []Part `json:"parts"`
}

// ToolSpec offers one tool to the model; Schema is a JSON Schema object.
type ToolSpec struct {
	Name        string          `json:"name"`
	Description string          `json:"description"`
	Schema      json.RawMessage `json:"schema"`
}

// ModelRequest is one model call. ForceTool makes the model answer only by
// calling that tool (the judge's typed-constraint output); Strict asks the
// provider to enforce the tool schema exactly. NoCache sends no prompt-cache
// markers or cache keys: for one-shot calls such as the judge, whose prefix
// is never reused, a cache write would cost more than it saves.
type ModelRequest struct {
	Model     string     `json:"model"` // "provider/<id>"; the nonempty ID is preserved literally
	System    string     `json:"system"`
	Messages  []Message  `json:"messages"`
	Tools     []ToolSpec `json:"tools,omitempty"`
	ForceTool string     `json:"force_tool,omitempty"`
	Strict    bool       `json:"strict,omitempty"`
	MaxTokens int        `json:"max_tokens"`
	Thinking  bool       `json:"thinking,omitempty"`
	NoCache   bool       `json:"no_cache,omitempty"`
}

// ---- judge (typed constrained prompts) ----

// Criterion is one typed constraint a completion claim must satisfy.
type Criterion struct {
	ID          string `json:"id"`
	Requirement string `json:"requirement"` // what must be true
	Evidence    string `json:"evidence"`    // what counts as proof
	Mandatory   bool   `json:"mandatory"`   // a fail or unknown here fails the verdict
}

type Rubric struct {
	Name     string      `json:"name"`
	Criteria []Criterion `json:"criteria"`
}

type JudgeRequest struct {
	Rubric   Rubric `json:"rubric"`
	Task     string `json:"task"`     // the task as given to the agent
	Evidence string `json:"evidence"` // transcript excerpt, diff, test output
}

// Tri is a criterion result. Unknown is not pass: "not run" never counts as
// "passed".
type Tri string

const (
	TriPass    Tri = "pass"
	TriFail    Tri = "fail"
	TriUnknown Tri = "unknown"
)

type CriterionResult struct {
	ID       string `json:"id"`
	Result   Tri    `json:"result"`
	Evidence string `json:"evidence"` // quoted proof or the reason it is missing
}

type Verdict struct {
	Rubric   string            `json:"rubric"`
	Pass     bool              `json:"pass"`
	Criteria []CriterionResult `json:"criteria"`
	Model    string            `json:"model,omitempty"` // "" when only mechanical checks ran
}

// ---- RAM sandbox ----

// ChangeOp is how an overlay upper-layer entry differs from the lower layer.
type ChangeOp string

const (
	ChangeAdd    ChangeOp = "add"
	ChangeModify ChangeOp = "modify"
	ChangeDelete ChangeOp = "delete"
	ChangeOpaque ChangeOp = "opaque" // directory replaced wholesale
)

type Change struct {
	Path    string   `json:"path"` // relative to the sandbox root
	Op      ChangeOp `json:"op"`
	Size    int64    `json:"size,omitempty"`
	Ignored bool     `json:"ignored,omitempty"` // matches the project's ignore rules: listed, not applied unless named
}

type DiffRequest struct {
	Agent string `json:"agent"`
}

type Changes struct {
	Agent   string   `json:"agent"`
	Entries []Change `json:"entries"`
}

// Apply dumps sandbox changes to disk. Empty Paths = everything; empty Dest =
// the sandbox's lower directory.
type Apply struct {
	Agent string   `json:"agent"`
	Paths []string `json:"paths,omitempty"`
	Dest  string   `json:"dest,omitempty"`
}

type Applied struct {
	Agent string `json:"agent"`
	Count int    `json:"count"`
	Dest  string `json:"dest"`
}

// ---- hooks and hotkeys ----

type HookFire struct {
	Slot    int    `json:"slot"`    // 1..10 for hotkey slots, 0 for event hooks
	Trigger string `json:"trigger"` // "F3", "alt-3", "shell.fail", ...
	Action  string `json:"action"`  // "builtin:diff", "shell:make test", "llm:explain"
}

type HookStack struct {
	Slot    int      `json:"slot"`
	Actions []string `json:"actions"` // bottom first; the last one fires
}

// ---- control lane ----

// ControlAction is delivered on the reserved control lane: it is never
// rejected for a full mailbox and never waits behind ordinary work.
type ControlAction string

const (
	ControlCancel ControlAction = "cancel" // cancel one operation (Target = op id)
	ControlStop   ControlAction = "stop"   // stop an actor and its operations (Target = actor)
	ControlPause  ControlAction = "pause"
	ControlResume ControlAction = "resume"
	ControlQuit   ControlAction = "quit" // end the session
)

type Control struct {
	Action ControlAction `json:"action"`
	Target string        `json:"target,omitempty"`
}

type Error struct {
	Code             string            `json:"code"`
	Message          string            `json:"message"`
	Retryable        bool              `json:"retryable,omitempty"`
	UpstreamAttempts *UpstreamAttempts `json:"upstream_attempts,omitempty"`
}

// Notice is informational text a meta-command printed (`/agents`,
// `/model`, `/hook list`); every terminal shows it.
type Notice struct {
	Text string `json:"text"`
}

func (Hello) Kind() Kind        { return KindHello }
func (Welcome) Kind() Kind      { return KindWelcome }
func (MemberEvent) Kind() Kind  { return KindMember }
func (SessionState) Kind() Kind { return KindSession }
func (Input) Kind() Kind        { return KindInput }
func (Routed) Kind() Kind       { return KindRoute }
func (ShellRun) Kind() Kind     { return KindShellRun }
func (ShellStart) Kind() Kind   { return KindShellStart }
func (PTYInput) Kind() Kind     { return KindPTYInput }
func (PTYOutput) Kind() Kind    { return KindPTYOutput }
func (Resize) Kind() Kind       { return KindResize }
func (ShellDone) Kind() Kind    { return KindShellDone }
func (Ask) Kind() Kind          { return KindAsk }
func (Spawn) Kind() Kind        { return KindSpawn }
func (AgentState) Kind() Kind   { return KindAgentState }
func (Delta) Kind() Kind        { return KindDelta }
func (ToolCall) Kind() Kind     { return KindToolCall }
func (ToolResult) Kind() Kind   { return KindToolResult }
func (Done) Kind() Kind         { return KindDone }
func (OpUpdate) Kind() Kind     { return KindOpState }
func (TokenRate) Kind() Kind    { return KindTokenRate }
func (JudgeRequest) Kind() Kind { return KindJudgeReq }
func (Verdict) Kind() Kind      { return KindVerdict }
func (DiffRequest) Kind() Kind  { return KindDiff }
func (Changes) Kind() Kind      { return KindChanges }
func (Apply) Kind() Kind        { return KindApply }
func (Applied) Kind() Kind      { return KindApplied }
func (HookFire) Kind() Kind     { return KindHookFire }
func (HookStack) Kind() Kind    { return KindHookStack }
func (Control) Kind() Kind      { return KindControl }
func (Error) Kind() Kind        { return KindError }
func (Notice) Kind() Kind       { return KindNotice }

// bodyOf maps a Kind to a fresh payload for decoding. Every Kind above has
// exactly one entry; codec_test.go enforces it.
var bodyOf = map[Kind]func() Body{
	KindHello:      func() Body { return &Hello{} },
	KindWelcome:    func() Body { return &Welcome{} },
	KindMember:     func() Body { return &MemberEvent{} },
	KindSession:    func() Body { return &SessionState{} },
	KindInput:      func() Body { return &Input{} },
	KindRoute:      func() Body { return &Routed{} },
	KindShellRun:   func() Body { return &ShellRun{} },
	KindShellStart: func() Body { return &ShellStart{} },
	KindPTYInput:   func() Body { return &PTYInput{} },
	KindPTYOutput:  func() Body { return &PTYOutput{} },
	KindResize:     func() Body { return &Resize{} },
	KindShellDone:  func() Body { return &ShellDone{} },
	KindAsk:        func() Body { return &Ask{} },
	KindSpawn:      func() Body { return &Spawn{} },
	KindAgentState: func() Body { return &AgentState{} },
	KindDelta:      func() Body { return &Delta{} },
	KindToolCall:   func() Body { return &ToolCall{} },
	KindToolResult: func() Body { return &ToolResult{} },
	KindDone:       func() Body { return &Done{} },
	KindOpState:    func() Body { return &OpUpdate{} },
	KindTokenRate:  func() Body { return &TokenRate{} },
	KindJudgeReq:   func() Body { return &JudgeRequest{} },
	KindVerdict:    func() Body { return &Verdict{} },
	KindDiff:       func() Body { return &DiffRequest{} },
	KindChanges:    func() Body { return &Changes{} },
	KindApply:      func() Body { return &Apply{} },
	KindApplied:    func() Body { return &Applied{} },
	KindHookFire:   func() Body { return &HookFire{} },
	KindHookStack:  func() Body { return &HookStack{} },
	KindControl:    func() Body { return &Control{} },
	KindError:      func() Body { return &Error{} },
	KindNotice:     func() Body { return &Notice{} },
}
