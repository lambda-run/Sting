package llm

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"io"
	"runtime"
	"strings"

	"github.com/lambda-run/Sting/auth"
	"github.com/lambda-run/Sting/llm/h1"
	"github.com/lambda-run/Sting/llm/sse"
	"github.com/lambda-run/Sting/types"
)

// Doc references are relative to /home/secemp9/Sting/reference/todo:
// docs/developers.openai.com/{responses-create,responses-streaming-events}.md,
// repos/openai__codex/codex-rs (CDX), repos/can1357__oh-my-pi/packages (OMP),
// repos/badlogic__pi-mono/packages/ai/src (PIM).

// Wire shapes for the Responses API request (responses-create.md).
type oContent struct {
	Type string `json:"type"`
	Text string `json:"text"`
}

type oSummary struct {
	Type string `json:"type"`
	Text string `json:"text"`
}

type oItem struct {
	Type      string      `json:"type"`
	Role      string      `json:"role,omitempty"`
	Content   []oContent  `json:"content,omitempty"`
	ID        string      `json:"id,omitempty"`
	CallID    string      `json:"call_id,omitempty"`
	Name      string      `json:"name,omitempty"`
	Arguments *string     `json:"arguments,omitempty"`
	Output    *string     `json:"output,omitempty"`
	Summary   *[]oSummary `json:"summary,omitempty"`
	Encrypted string      `json:"encrypted_content,omitempty"`
}

type oTool struct {
	Type        string          `json:"type"`
	Name        string          `json:"name"`
	Description string          `json:"description,omitempty"`
	Parameters  json.RawMessage `json:"parameters"`
	Strict      bool            `json:"strict"`
}

type oFormat struct {
	Type   string          `json:"type"`
	Name   string          `json:"name"`
	Schema json.RawMessage `json:"schema"`
	Strict bool            `json:"strict"`
}

type oText struct {
	Format oFormat `json:"format"`
}

type oReasoning struct {
	Effort  string `json:"effort"`
	Summary string `json:"summary"`
}

type oRequest struct {
	Model             string          `json:"model"`
	Instructions      string          `json:"instructions,omitempty"`
	Input             []oItem         `json:"input"`
	Tools             []oTool         `json:"tools,omitempty"`
	ToolChoice        json.RawMessage `json:"tool_choice,omitempty"`
	ParallelToolCalls *bool           `json:"parallel_tool_calls,omitempty"`
	Text              *oText          `json:"text,omitempty"`
	MaxOutputTokens   int             `json:"max_output_tokens,omitempty"`
	Reasoning         *oReasoning     `json:"reasoning,omitempty"`
	Include           []string        `json:"include,omitempty"`
	PromptCacheKey    string          `json:"prompt_cache_key,omitempty"`
	Store             bool            `json:"store"`
	Stream            bool            `json:"stream"`
}

type openaiStream struct {
	req   types.ModelRequest
	model string
	codex bool // ChatGPT subscription backend
	// jsonMode: ForceTool+Strict answered through text.format json_schema;
	// the output text is the tool's arguments.
	jsonMode bool
}

func (o *openaiStream) request(base string, cred *auth.Credential) (*h1.Request, error) {
	r := o.req
	body := oRequest{Model: o.model, Stream: true, Instructions: r.System}
	// store:false everywhere: stateless calls replay reasoning through
	// encrypted_content, which then must be requested via include
	// (responses-create.md:65-89). The Codex backend rejects store:true
	// (PIM api/openai-codex-responses.ts:1519; OMP ai/src/providers/
	// openai-codex/request-transformer.ts:416-417, :542-544).
	body.Include = []string{"reasoning.encrypted_content"}
	if !r.NoCache {
		body.PromptCacheKey = PromptCacheKey(r)
	}
	if o.codex {
		// The Codex backend rejects output caps (OMP request-transformer.ts:
		// 546-547; CDX codex-api/src/common.rs:279-305 has no such field) and
		// needs instructions (PIM api/openai-codex-responses.ts:553-564).
		if body.Instructions == "" {
			body.Instructions = "You are a helpful assistant."
		}
		body.ParallelToolCalls = new(bool)
		*body.ParallelToolCalls = true
	} else {
		body.MaxOutputTokens = r.MaxTokens
	}
	if r.Thinking {
		// responses-create.md:4799-4823; summary "auto" or no summary
		// events arrive (OMP request-transformer.ts:154-171).
		body.Reasoning = &oReasoning{Effort: "medium", Summary: "auto"}
	}
	for _, m := range r.Messages {
		for _, p := range m.Parts {
			it, ok := openaiItem(m.Role, p)
			if ok {
				body.Input = append(body.Input, it)
			}
		}
	}
	if r.ForceTool != "" && r.Strict {
		// spec section 10: OpenAI enforces the judge schema through
		// text.format json_schema strict (responses-create.md:4941-5007).
		for _, t := range r.Tools {
			if t.Name == r.ForceTool {
				body.Text = &oText{Format: oFormat{Type: "json_schema", Name: t.Name, Schema: t.Schema, Strict: true}}
			}
		}
		if body.Text == nil {
			return nil, &Error{Code: CodeBadModel, Message: "force_tool " + r.ForceTool + " is not among the tools"}
		}
		o.jsonMode = true
	} else {
		for _, t := range r.Tools {
			schema := t.Schema
			if len(schema) == 0 {
				schema = json.RawMessage(`{"type":"object","properties":{}}`)
			}
			body.Tools = append(body.Tools, oTool{Type: "function", Name: t.Name, Description: t.Description, Parameters: schema, Strict: r.Strict})
		}
		if r.ForceTool != "" {
			tc, _ := json.Marshal(map[string]string{"type": "function", "name": r.ForceTool}) // :5131-5141
			body.ToolChoice = tc
		} else if len(body.Tools) > 0 {
			body.ToolChoice = json.RawMessage(`"auto"`)
		}
	}
	data, err := marshalNoHTML(body)
	if err != nil {
		return nil, &Error{Code: CodeBadModel, Message: err.Error()}
	}
	hdr := h1.Header{
		{"Content-Type", "application/json"},
		{"Accept", "text/event-stream"},
	}
	hdr = append(hdr, OpenAIAuth(cred)...)
	if o.codex && body.PromptCacheKey != "" {
		// "ChatGPT derives cache affinity from the Responses session-id
		// header" (codex-rs/core/src/client.rs:595-603); codex-rs sends the
		// prompt cache key there (codex-api/src/endpoint/responses.rs:90,
		// requests/headers.rs:5-13).
		hdr = append(hdr, [2]string{"session-id", body.PromptCacheKey})
	}
	if !o.codex {
		return &h1.Request{Method: "POST", URL: base + "/v1/responses", Header: hdr, Body: data}, nil
	}
	return &h1.Request{Method: "POST", URL: base + "/responses", Header: hdr, Body: data}, nil
}

// OpenAIAuth returns the credential headers for cred. API keys get a plain
// Bearer; ChatGPT-subscription (OAuth) tokens get the Codex backend headers:
// CDX model-provider/src/bearer_auth_provider.rs:35-46 (Authorization,
// ChatGPT-Account-ID), login/src/auth/default_client.rs:42 and :152-181
// (originator codex_cli_rs, User-Agent "<originator>/<ver> (<os> <osver>;
// <arch>) <terminal>"), OpenAI-Beta responses=experimental for SSE (OMP
// ai/src/providers/openai-codex-responses.ts:4815-4899, PIM
// api/openai-codex-responses.ts:1640-1680).
func OpenAIAuth(cred *auth.Credential) h1.Header {
	hdr := h1.Header{{"Authorization", "Bearer " + cred.Token}}
	if cred.Kind != auth.KindOAuth {
		return append(hdr, [2]string{"User-Agent", "sting"})
	}
	if cred.AccountID != "" {
		hdr = append(hdr, [2]string{"ChatGPT-Account-ID", cred.AccountID})
	}
	return append(hdr,
		[2]string{"OpenAI-Beta", "responses=experimental"},
		[2]string{"originator", auth.CodexOriginator},
		[2]string{"User-Agent", auth.CodexOriginator + "/0.0.0 (" + runtime.GOOS + "; " + runtime.GOARCH + ") sting"},
	)
}

func openaiItem(role types.Role, p types.Part) (oItem, bool) {
	switch p.Type {
	case types.PartText:
		if p.Text == "" {
			return oItem{}, false
		}
		if role == types.RoleAssistant {
			return oItem{Type: "message", Role: "assistant", Content: []oContent{{Type: "output_text", Text: p.Text}}}, true // :446-489
		}
		return oItem{Type: "message", Role: "user", Content: []oContent{{Type: "input_text", Text: p.Text}}}, true // :141-145
	case types.PartThinking:
		// Only OpenAI reasoning items (id in CallID, encrypted_content in
		// Signature) can be replayed (responses-create.md:3376-3431).
		if p.CallID == "" || p.Signature == "" || p.Name == RedactedThinking {
			return oItem{}, false
		}
		sum := []oSummary{}
		if p.Text != "" {
			sum = append(sum, oSummary{Type: "summary_text", Text: p.Text})
		}
		return oItem{Type: "reasoning", ID: p.CallID, Summary: &sum, Encrypted: p.Signature}, true
	case types.PartToolCall:
		args := string(p.Args)
		if args == "" {
			args = "{}"
		}
		return oItem{Type: "function_call", CallID: p.CallID, Name: p.Name, Arguments: &args}, true // :1014-1035
	case types.PartToolResult:
		out := p.Text
		if p.Status != "" && p.Status != types.ToolOK {
			out = "[" + string(p.Status) + "] " + out
		}
		return oItem{Type: "function_call_output", CallID: p.CallID, Output: &out}, true // :1080-1210
	}
	return oItem{}, false
}

// ---- stream parsing (responses-streaming-events.md) ----

type oOutItem struct {
	Type      string `json:"type"`
	ID        string `json:"id"`
	CallID    string `json:"call_id"`
	Name      string `json:"name"`
	Arguments string `json:"arguments"`
	Content   []struct {
		Type    string `json:"type"`
		Text    string `json:"text"`
		Refusal string `json:"refusal"`
	} `json:"content"`
	Summary   []oSummary `json:"summary"`
	Encrypted string     `json:"encrypted_content"`
}

type oResponse struct {
	Model  string `json:"model"`
	Status string `json:"status"`
	Usage  *struct {
		InputTokens  int64 `json:"input_tokens"`
		OutputTokens int64 `json:"output_tokens"`
		InputDetails *struct {
			CachedTokens     int64 `json:"cached_tokens"`
			CacheWriteTokens int64 `json:"cache_write_tokens"`
		} `json:"input_tokens_details"`
	} `json:"usage"`
	Error *struct {
		Code    string `json:"code"`
		Message string `json:"message"`
	} `json:"error"`
	Incomplete *struct {
		Reason string `json:"reason"`
	} `json:"incomplete_details"`
}

type oEvent struct {
	Type     string     `json:"type"`
	ItemID   string     `json:"item_id"`
	Delta    string     `json:"delta"`
	Item     *oOutItem  `json:"item"`
	Response *oResponse `json:"response"`
	Code     string     `json:"code"`
	Message  string     `json:"message"`
}

func (o *openaiStream) parse(ctx context.Context, body io.Reader, emit func(types.Body)) (Turn, error) {
	turn := Turn{Message: types.Message{Role: types.RoleAssistant}}
	turn.Done.Model = "openai/" + o.model
	args := map[string][]byte{} // item id -> argument fragments (bounded)
	rd := sse.NewReader(body)
	var ev oEvent
	for {
		e, err := rd.Next()
		if err != nil {
			if ctx.Err() != nil {
				return turn, cancelled(ctx)
			}
			return turn, streamErr(err)
		}
		ev = oEvent{}
		err = json.Unmarshal(e.Data, &ev)
		if err != nil {
			return turn, &Error{Code: CodeStream, Message: "bad event JSON: " + err.Error()}
		}
		switch ev.Type {
		case "response.output_text.delta": // :57454-57525
			if !o.jsonMode && ev.Delta != "" {
				emit(types.Delta{Channel: types.ChannelText, Text: ev.Delta})
			}
		case "response.reasoning_summary_text.delta", "response.reasoning_text.delta": // :58151, :58249
			if ev.Delta != "" {
				emit(types.Delta{Channel: types.ChannelThinking, Text: ev.Delta})
			}
		case "response.function_call_arguments.delta": // :57700-57742
			args[ev.ItemID], err = appendBounded(args[ev.ItemID], ev.Delta, "function_call")
			if err != nil {
				return turn, err
			}
		case "response.output_item.done": // :52865
			it := ev.Item
			if it == nil {
				continue
			}
			delete(args, it.ID)
			err = o.itemDone(&turn, it, emit)
			if err != nil {
				return turn, err
			}
		case "response.completed", "response.incomplete": // :19484, :38970
			r := ev.Response
			if r != nil {
				if r.Model != "" {
					turn.Done.Model = "openai/" + r.Model
				}
				turn.Done.Stop = r.Status
				if r.Incomplete != nil && r.Incomplete.Reason != "" {
					turn.Done.Stop = r.Incomplete.Reason
				}
				if r.Usage != nil {
					// input_tokens includes cached tokens; Sting's Usage
					// keeps them apart like Anthropic does.
					u := &turn.Done.Usage
					u.InputTokens = r.Usage.InputTokens
					u.OutputTokens = r.Usage.OutputTokens
					if r.Usage.InputDetails != nil {
						u.CacheReadTokens = r.Usage.InputDetails.CachedTokens
						u.CacheWriteTokens = r.Usage.InputDetails.CacheWriteTokens
						u.InputTokens -= u.CacheReadTokens
					}
				}
			}
			return turn, nil
		case "response.failed": // :29239, :38935-38939
			e := &Error{Code: CodeProvider, Message: "response failed"}
			if ev.Response != nil && ev.Response.Error != nil {
				e.Message = ev.Response.Error.Code + ": " + ev.Response.Error.Message
			}
			return turn, e
		case "error": // :69014-69053
			return turn, &Error{Code: CodeProvider, Message: ev.Code + ": " + ev.Message}
		}
	}
}

func (o *openaiStream) itemDone(turn *Turn, it *oOutItem, emit func(types.Body)) error {
	switch it.Type {
	case "message":
		var text strings.Builder
		for _, c := range it.Content {
			text.WriteString(c.Text)
			text.WriteString(c.Refusal)
		}
		if o.jsonMode {
			a, err := gateArgs(o.req.ForceTool, []byte(text.String()))
			if err != nil {
				return err
			}
			p := types.Part{Type: types.PartToolCall, CallID: it.ID, Name: o.req.ForceTool, Args: a}
			turn.Message.Parts = append(turn.Message.Parts, p)
			emit(types.ToolCall{CallID: p.CallID, Name: p.Name, Args: a})
			return nil
		}
		if text.Len() > 0 {
			turn.Message.Parts = append(turn.Message.Parts, types.Part{Type: types.PartText, Text: text.String()})
		}
	case "function_call": // :48975-49000
		a, err := gateArgs(it.Name, []byte(it.Arguments))
		if err != nil {
			return err
		}
		turn.Message.Parts = append(turn.Message.Parts, types.Part{Type: types.PartToolCall, CallID: it.CallID, Name: it.Name, Args: a})
		emit(types.ToolCall{CallID: it.CallID, Name: it.Name, Args: a})
	case "reasoning": // :49682-49744; encrypted_content from output_item.done
		var text strings.Builder
		for i, s := range it.Summary {
			if i > 0 {
				text.WriteString("\n\n")
			}
			text.WriteString(s.Text)
		}
		turn.Message.Parts = append(turn.Message.Parts, types.Part{Type: types.PartThinking, Text: text.String(), CallID: it.ID, Signature: it.Encrypted})
	}
	return nil
}

// PromptCacheKey derives the Responses API prompt_cache_key for a
// conversation: stable across its turns, different between conversations.
// OpenAI routes requests with the same key to the same prompt cache
// (docs/developers.openai.com/prompt-caching.md:204, :216); codex-rs sends
// one key per session (codex-rs/core/src/client.rs:581-593). A
// ModelRequest carries no conversation id, so the key is computed from what
// never changes within one: SHA-256 over model, NUL, system, NUL, and the
// text of the first message's first text part, formatted as an RFC 9562
// UUIDv8 (version nibble 8, variant 10). "" when there is no message text.
func PromptCacheKey(r types.ModelRequest) string {
	first := ""
	if len(r.Messages) > 0 {
		for _, p := range r.Messages[0].Parts {
			if p.Type == types.PartText {
				first = p.Text
				break
			}
		}
	}
	if first == "" {
		return ""
	}
	h := sha256.New()
	h.Write([]byte(r.Model))
	h.Write([]byte{0})
	h.Write([]byte(r.System))
	h.Write([]byte{0})
	h.Write([]byte(first))
	var sum [sha256.Size]byte
	h.Sum(sum[:0])
	u := sum[:16]
	u[6] = u[6]&0x0f | 0x80
	u[8] = u[8]&0x3f | 0x80
	x := hex.EncodeToString(u)
	return x[0:8] + "-" + x[8:12] + "-" + x[12:16] + "-" + x[16:20] + "-" + x[20:32]
}
