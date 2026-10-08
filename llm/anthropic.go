package llm

import (
	"bytes"
	"context"
	"encoding/json"
	"io"
	"sort"
	"strconv"
	"strings"

	"github.com/lambda-run/Sting/auth"
	"github.com/lambda-run/Sting/llm/h1"
	"github.com/lambda-run/Sting/llm/sse"
	"github.com/lambda-run/Sting/types"
)

// Doc references are relative to /home/secemp9/Sting/reference/todo:
// docs/platform.claude.com/{api-messages,streaming,implement-tool-use}.md,
// repos/badlogic__pi-mono/packages/ai/src/api/anthropic-messages.ts (PIM),
// repos/can1357__oh-my-pi/packages/ai/src/providers/ (OMP).

// Exported for the proxy, which must send the same credentials shape.
const (
	AnthropicVersion = "2023-06-01" // api-messages.md:4397-4398
	// Subscription (OAuth) requests must look like Claude Code: PIM
	// anthropic-messages.ts:1015-1027 (headers), :1106-1115 (betas),
	// :1168-1182 (identity system block); version "2.1.280" PIM :96 and
	// OMP claude-code-fingerprint.ts:15, UA format OMP :35-36.
	ClaudeCodeIdentity = "You are Claude Code, Anthropic's official CLI for Claude."
	ClaudeCodeUA       = "claude-cli/2.1.280 (external, cli)"
	OAuthBetas         = "claude-code-20250219,oauth-2025-04-20"
	interleavedBeta    = "interleaved-thinking-2025-05-14"
)

// AnthropicAuth returns the credential headers for cred: x-api-key for API
// keys; Bearer plus the Claude Code identity headers and betas for OAuth.
// extraBetas (comma-separated, may be "") is merged into anthropic-beta.
func AnthropicAuth(cred *auth.Credential, extraBetas string) h1.Header {
	betas := extraBetas
	if cred.Kind != auth.KindOAuth {
		hdr := h1.Header{{"x-api-key", cred.Token}}
		if betas != "" {
			hdr = append(hdr, [2]string{"anthropic-beta", betas})
		}
		return hdr
	}
	if betas != "" {
		betas = OAuthBetas + "," + betas
	} else {
		betas = OAuthBetas
	}
	return h1.Header{
		{"Authorization", "Bearer " + cred.Token},
		{"anthropic-dangerous-direct-browser-access", "true"},
		{"User-Agent", ClaudeCodeUA},
		{"x-app", "cli"},
		{"anthropic-beta", betas},
	}
}

// Wire shapes for the Messages API request (api-messages.md).
type aBlock struct {
	Type      string          `json:"type"`
	Text      *string         `json:"text,omitempty"`
	Thinking  *string         `json:"thinking,omitempty"`
	Signature string          `json:"signature,omitempty"`
	Data      string          `json:"data,omitempty"`
	ID        string          `json:"id,omitempty"`
	Name      string          `json:"name,omitempty"`
	Input     json.RawMessage `json:"input,omitempty"`
	ToolUseID string          `json:"tool_use_id,omitempty"`
	Content   *string         `json:"content,omitempty"`
	IsError   bool            `json:"is_error,omitempty"`
	Cache     *aCache         `json:"cache_control,omitempty"`
}

type aCache struct {
	Type string `json:"type"`
}

type aMessage struct {
	Role    string   `json:"role"`
	Content []aBlock `json:"content"`
}

type aTool struct {
	Name        string          `json:"name"`
	Description string          `json:"description,omitempty"`
	InputSchema json.RawMessage `json:"input_schema"`
	Strict      bool            `json:"strict,omitempty"`
	Cache       *aCache         `json:"cache_control,omitempty"`
}

type aRequest struct {
	Model      string          `json:"model"`
	MaxTokens  int             `json:"max_tokens"`
	System     []aBlock        `json:"system,omitempty"`
	Messages   []aMessage      `json:"messages"`
	Tools      []aTool         `json:"tools,omitempty"`
	ToolChoice json.RawMessage `json:"tool_choice,omitempty"`
	Thinking   json.RawMessage `json:"thinking,omitempty"`
	Stream     bool            `json:"stream"`
}

// RedactedThinking marks a types.Part of type thinking that carries an
// Anthropic redacted_thinking block: Signature holds the opaque data, which
// must be passed back unchanged (api-messages.md:3331-3341).
const RedactedThinking = "redacted_thinking"

// noForcedTool lists models that reject tool_choice any/tool regardless of
// thinking (implement-tool-use.md:559-564); they get auto + strict tools.
var noForcedTool = []string{"claude-opus-5-5", "claude-sonnet-5-5", "claude-fable-5-1", "claude-mythos-5-1"}

// adaptiveThinking: Anthropic models from 4.6 (Haiku from 5.5) use
// thinking {type:"adaptive"} (OMP catalog/src/compat/resolve.ts:1007-1017);
// older ones use {type:"enabled", budget_tokens}.
func adaptiveThinking(model string) bool {
	rest, ok := strings.CutPrefix(model, "claude-")
	if !ok {
		return true
	}
	f := strings.Split(rest, "-")
	if len(f) < 2 {
		return true
	}
	major, err := strconv.Atoi(f[1])
	if err != nil {
		return true
	}
	minor := 0
	if len(f) > 2 && len(f[2]) <= 2 {
		minor, _ = strconv.Atoi(f[2])
	}
	rev := major*10 + minor
	if f[0] == "haiku" {
		return rev >= 55
	}
	return rev >= 46
}

func hasPrefixAny(s string, ps []string) bool {
	for _, p := range ps {
		if strings.HasPrefix(s, p) {
			return true
		}
	}
	return false
}

func strp(s string) *string { return &s }

type anthropicStream struct {
	req   types.ModelRequest
	model string
}

func (a *anthropicStream) request(base string, cred *auth.Credential) (*h1.Request, error) {
	r := a.req
	oauth := cred.Kind == auth.KindOAuth
	body := aRequest{Model: a.model, MaxTokens: r.MaxTokens, Stream: true}
	if body.MaxTokens <= 0 {
		body.MaxTokens = 4096
	}
	if oauth {
		body.System = append(body.System, aBlock{Type: "text", Text: strp(ClaudeCodeIdentity)})
	}
	if r.System != "" {
		body.System = append(body.System, aBlock{Type: "text", Text: strp(r.System)})
	}
	for _, m := range r.Messages {
		am := aMessage{Role: string(m.Role)}
		for _, p := range m.Parts {
			b, ok := anthropicBlock(p)
			if ok {
				am.Content = append(am.Content, b)
			}
		}
		if len(am.Content) == 0 {
			continue
		}
		// Consecutive same-role messages merge (the API requires
		// alternation for tool results following text, etc.).
		n := len(body.Messages)
		if n > 0 && body.Messages[n-1].Role == am.Role {
			body.Messages[n-1].Content = append(body.Messages[n-1].Content, am.Content...)
			continue
		}
		body.Messages = append(body.Messages, am)
	}
	forced := r.ForceTool != ""
	canForce := !hasPrefixAny(a.model, noForcedTool)
	for _, t := range r.Tools {
		schema := t.Schema
		if len(schema) == 0 {
			schema = json.RawMessage(`{"type":"object"}`)
		}
		body.Tools = append(body.Tools, aTool{Name: t.Name, Description: t.Description, InputSchema: schema, Strict: r.Strict})
	}
	if !r.NoCache {
		placeBreakpoints(&body)
	}
	if forced {
		if canForce {
			// api-messages.md:1358-1406: {type:"tool", name}.
			tc, _ := json.Marshal(map[string]string{"type": "tool", "name": r.ForceTool})
			body.ToolChoice = tc
		} else {
			body.ToolChoice = json.RawMessage(`{"type":"auto"}`)
			for i := range body.Tools {
				body.Tools[i].Strict = true
			}
		}
	}
	betas := ""
	if r.Thinking {
		adaptive := adaptiveThinking(a.model)
		switch {
		case adaptive:
			body.Thinking = json.RawMessage(`{"type":"adaptive"}`)
		case forced && canForce:
			// Manual thinking cannot be combined with a forced tool
			// (implement-tool-use.md:559-564); the forced tool wins.
		default:
			// budget_tokens >= 1024 and < max_tokens (api-messages.md:1320-1328).
			budget := body.MaxTokens / 2
			if budget < 1024 {
				budget = 1024
			}
			if body.MaxTokens <= budget {
				body.MaxTokens = budget + 1024
			}
			body.Thinking = json.RawMessage(`{"type":"enabled","budget_tokens":` + strconv.Itoa(budget) + `}`)
			betas = interleavedBeta
		}
	}
	data, err := marshalNoHTML(body)
	if err != nil {
		return nil, &Error{Code: CodeBadModel, Message: err.Error()}
	}
	hdr := h1.Header{
		{"Content-Type", "application/json"},
		{"anthropic-version", AnthropicVersion},
	}
	if oauth {
		hdr = append(hdr, [2]string{"Accept", "application/json"})
	} else {
		hdr = append(hdr, [2]string{"Accept", "text/event-stream"}, [2]string{"User-Agent", "sting"})
	}
	hdr = append(hdr, AnthropicAuth(cred, betas)...)
	return &h1.Request{Method: "POST", URL: base + "/v1/messages", Header: hdr, Body: data}, nil
}

func anthropicBlock(p types.Part) (aBlock, bool) {
	switch p.Type {
	case types.PartText:
		if p.Text == "" {
			return aBlock{}, false // the API rejects empty text blocks
		}
		return aBlock{Type: "text", Text: strp(p.Text)}, true
	case types.PartThinking:
		if p.Name == RedactedThinking {
			return aBlock{Type: "redacted_thinking", Data: p.Signature}, true
		}
		// Thinking without an Anthropic signature (or from OpenAI, which
		// keeps its item id in CallID) cannot be replayed.
		if p.Signature == "" || p.CallID != "" {
			return aBlock{}, false
		}
		return aBlock{Type: "thinking", Thinking: strp(p.Text), Signature: p.Signature}, true
	case types.PartToolCall:
		args := p.Args
		if len(args) == 0 {
			args = json.RawMessage("{}")
		}
		return aBlock{Type: "tool_use", ID: p.CallID, Name: p.Name, Input: args}, true
	case types.PartToolResult:
		return aBlock{Type: "tool_result", ToolUseID: p.CallID, Content: strp(p.Text), IsError: p.Status != "" && p.Status != types.ToolOK}, true
	}
	return aBlock{}, false
}

func marshalNoHTML(v any) ([]byte, error) {
	var b bytes.Buffer
	enc := json.NewEncoder(&b)
	enc.SetEscapeHTML(false)
	err := enc.Encode(v)
	if err != nil {
		return nil, err
	}
	return bytes.TrimRight(b.Bytes(), "\n"), nil
}

// ---- stream parsing (streaming.md) ----

type aUsage struct {
	InputTokens  *int64 `json:"input_tokens"`
	OutputTokens *int64 `json:"output_tokens"`
	CacheWrite   *int64 `json:"cache_creation_input_tokens"`
	CacheRead    *int64 `json:"cache_read_input_tokens"`
}

func (u *aUsage) apply(dst *types.Usage) {
	if u == nil {
		return
	}
	if u.InputTokens != nil {
		dst.InputTokens = *u.InputTokens
	}
	if u.OutputTokens != nil {
		dst.OutputTokens = *u.OutputTokens
	}
	if u.CacheWrite != nil {
		dst.CacheWriteTokens = *u.CacheWrite
	}
	if u.CacheRead != nil {
		dst.CacheReadTokens = *u.CacheRead
	}
}

type aEvent struct {
	Type    string `json:"type"`
	Index   int    `json:"index"`
	Message *struct {
		Model string  `json:"model"`
		Usage *aUsage `json:"usage"`
	} `json:"message"`
	ContentBlock *struct {
		Type      string `json:"type"`
		ID        string `json:"id"`
		Name      string `json:"name"`
		Text      string `json:"text"`
		Thinking  string `json:"thinking"`
		Signature string `json:"signature"`
		Data      string `json:"data"`
	} `json:"content_block"`
	Delta *struct {
		Type        string  `json:"type"`
		Text        string  `json:"text"`
		Thinking    string  `json:"thinking"`
		Signature   string  `json:"signature"`
		PartialJSON string  `json:"partial_json"`
		StopReason  *string `json:"stop_reason"`
	} `json:"delta"`
	Usage *aUsage `json:"usage"`
	Error *struct {
		Type    string `json:"type"`
		Message string `json:"message"`
	} `json:"error"`
}

type aBlockState struct {
	typ    string
	text   strings.Builder
	sig    string
	id     string
	name   string
	args   []byte
	part   *types.Part
	closed bool
}

func (a *anthropicStream) parse(ctx context.Context, body io.Reader, emit func(types.Body)) (Turn, error) {
	turn := Turn{Message: types.Message{Role: types.RoleAssistant}}
	turn.Done.Model = "anthropic/" + a.model
	blocks := map[int]*aBlockState{}
	// finish orders the parts by block index (index = position in the
	// final content, streaming.md:294-299).
	finish := func() {
		idx := make([]int, 0, len(blocks))
		for i := range blocks {
			idx = append(idx, i)
		}
		sort.Ints(idx)
		for _, i := range idx {
			b := blocks[i]
			if b.part != nil {
				turn.Message.Parts = append(turn.Message.Parts, *b.part)
			}
		}
		blocks = nil
	}
	rd := sse.NewReader(body)
	var ev aEvent
	for {
		e, err := rd.Next()
		if err != nil {
			finish()
			if ctx.Err() != nil {
				return turn, cancelled(ctx)
			}
			return turn, streamErr(err)
		}
		ev = aEvent{}
		err = json.Unmarshal(e.Data, &ev)
		if err != nil {
			finish()
			return turn, &Error{Code: CodeStream, Message: "bad event JSON: " + err.Error()}
		}
		switch ev.Type {
		case "message_start":
			if ev.Message != nil {
				if ev.Message.Model != "" {
					turn.Done.Model = "anthropic/" + ev.Message.Model
				}
				ev.Message.Usage.apply(&turn.Done.Usage)
			}
		case "content_block_start":
			cb := ev.ContentBlock
			if cb == nil {
				continue
			}
			b := &aBlockState{typ: cb.Type, id: cb.ID, name: cb.Name, sig: cb.Signature}
			b.text.WriteString(cb.Text)
			b.text.WriteString(cb.Thinking)
			if cb.Type == "redacted_thinking" {
				b.part = &types.Part{Type: types.PartThinking, Name: RedactedThinking, Signature: cb.Data}
			}
			blocks[ev.Index] = b
		case "content_block_delta":
			b := blocks[ev.Index]
			d := ev.Delta
			if b == nil || d == nil || b.closed {
				continue
			}
			switch d.Type {
			case "text_delta":
				b.text.WriteString(d.Text)
				emit(types.Delta{Channel: types.ChannelText, Text: d.Text})
			case "thinking_delta":
				b.text.WriteString(d.Thinking)
				if d.Thinking != "" {
					emit(types.Delta{Channel: types.ChannelThinking, Text: d.Thinking})
				}
			case "signature_delta":
				b.sig += d.Signature
			case "input_json_delta":
				// Fragments stay here until content_block_stop (spec 6).
				b.args, err = appendBounded(b.args, d.PartialJSON, b.name)
				if err != nil {
					finish()
					return turn, err
				}
			}
		case "content_block_stop":
			b := blocks[ev.Index]
			if b == nil || b.closed {
				continue
			}
			b.closed = true
			switch b.typ {
			case "text":
				b.part = &types.Part{Type: types.PartText, Text: b.text.String()}
			case "thinking":
				b.part = &types.Part{Type: types.PartThinking, Text: b.text.String(), Signature: b.sig}
			case "tool_use":
				args, err := gateArgs(b.name, b.args)
				if err != nil {
					finish()
					return turn, err
				}
				b.args = nil
				b.part = &types.Part{Type: types.PartToolCall, CallID: b.id, Name: b.name, Args: args}
				emit(types.ToolCall{CallID: b.id, Name: b.name, Args: args})
			}
		case "message_delta":
			if ev.Delta != nil && ev.Delta.StopReason != nil {
				turn.Done.Stop = *ev.Delta.StopReason
			}
			// Usage in message_delta is cumulative (streaming.md:302).
			ev.Usage.apply(&turn.Done.Usage)
		case "message_stop":
			finish()
			return turn, nil
		case "error":
			finish()
			e := &Error{Code: CodeProvider, Message: "stream error"}
			if ev.Error != nil {
				e.Message = ev.Error.Type + ": " + ev.Error.Message
				if ev.Error.Type == "overloaded_error" {
					e.Code = CodeOverload
				}
			}
			return turn, e
		}
		// ping and unknown events are ignored (streaming.md:305-320).
	}
}

// MaxBreakpoints is Anthropic's limit on cache_control markers per request
// (docs/platform.claude.com/prompt-caching.md:580).
const MaxBreakpoints = 4

// placeBreakpoints marks the request for prompt caching
// (docs/platform.claude.com/prompt-caching.md). The policy, in order, at
// most MaxBreakpoints markers, all {"type":"ephemeral"} (5-minute TTL):
//
//  1. the last tool definition: tools are first in the cache order
//     (tools -> system -> messages, :657), so tools stay cached even if
//     the system text changes;
//  2. the last system block (after the Claude Code identity block for
//     OAuth): caches tools + system;
//  3. the last user message and 4. the user message before it, each on its
//     last block that is not thinking/redacted_thinking (those cannot carry
//     cache_control, :645). The newest marker writes the whole
//     conversation; the previous one sits exactly where the previous request
//     of the same conversation wrote, so the read hits even when a turn adds
//     more than the 20-block lookback window (:553-588).
//
// This matches oh-my-pi's head anchoring (packages/ai/src/providers/
// anthropic.ts:4050-4118: last tool + last stable system block) and its two
// trailing message anchors (anthropic.ts:3851-3990); pi-mono marks the
// system blocks and the last user message (packages/ai/src/api/
// anthropic-messages.ts:1167-1190, 1483-1510, 1604-1609). Prefixes below
// the model's minimum cacheable length (512-4096 tokens, :606-615) are
// processed uncached without an error (:617), so no token counting is done
// and the markup is identical for every model. Nothing in the request
// depends on time or map order, so prefixes are byte-stable across turns.
func placeBreakpoints(body *aRequest) {
	used := 0
	mark := func() *aCache {
		used++
		return &aCache{Type: "ephemeral"}
	}
	if len(body.Tools) > 0 {
		body.Tools[len(body.Tools)-1].Cache = mark()
	}
	if len(body.System) > 0 {
		body.System[len(body.System)-1].Cache = mark()
	}
	users := 0
	for i := len(body.Messages) - 1; i >= 0 && users < 2 && used < MaxBreakpoints; i-- {
		m := &body.Messages[i]
		if m.Role != string(types.RoleUser) {
			continue
		}
		users++
		for j := len(m.Content) - 1; j >= 0; j-- {
			b := &m.Content[j]
			if b.Type == "thinking" || b.Type == "redacted_thinking" {
				continue
			}
			b.Cache = mark()
			break
		}
	}
}
