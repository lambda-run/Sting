package llm

import (
	"context"
	"encoding/json"
	"os"
	"testing"
	"time"

	"github.com/lambda-run/Sting/auth"
	"github.com/lambda-run/Sting/types"
)

// TestLiveToolRoundTrip runs against the real providers with the machine's
// credentials; it only runs when STING_LIVE_MODELS lists models
// (comma-separated), e.g. STING_LIVE_MODELS=anthropic/claude-haiku-4-5.
func TestLiveToolRoundTrip(t *testing.T) {
	models := os.Getenv("STING_LIVE_MODELS")
	if models == "" {
		t.Skip("set STING_LIVE_MODELS to run live provider calls")
	}
	c := NewClient(auth.NewResolver(), Bases{Anthropic: "https://api.anthropic.com", OpenAI: "https://api.openai.com", Codex: "https://chatgpt.com/backend-api/codex"})
	tool := types.ToolSpec{Name: "add", Description: "Add two integers.", Schema: json.RawMessage(`{"type":"object","properties":{"a":{"type":"integer"},"b":{"type":"integer"}},"required":["a","b"],"additionalProperties":false}`)}
	for _, m := range splitComma(models) {
		t.Run(m, func(t *testing.T) {
			ctx, cancel := context.WithTimeout(context.Background(), 90*time.Second)
			defer cancel()
			req := types.ModelRequest{Model: m, System: "Use the add tool for arithmetic.", MaxTokens: 4000, Thinking: true, Tools: []types.ToolSpec{tool},
				Messages: []types.Message{{Role: types.RoleUser, Parts: []types.Part{{Type: types.PartText, Text: "What is 1234+4321? Use the tool."}}}}}
			var deltas, calls int
			turn, err := c.Stream(ctx, req, func(b types.Body) {
				switch b.(type) {
				case types.Delta:
					deltas++
				case types.ToolCall:
					calls++
				}
			})
			if err != nil {
				t.Fatal(err)
			}
			t.Logf("turn 1: stop=%s usage=%+v parts=%d deltas=%d calls=%d", turn.Done.Stop, turn.Done.Usage, len(turn.Message.Parts), deltas, calls)
			var call *types.Part
			for i, p := range turn.Message.Parts {
				t.Logf("  part %s name=%s sig=%d args=%s", p.Type, p.Name, len(p.Signature), p.Args)
				if p.Type == types.PartToolCall {
					call = &turn.Message.Parts[i]
				}
			}
			if call == nil {
				t.Fatal("no tool call")
			}
			req.Messages = append(req.Messages, turn.Message, types.Message{Role: types.RoleUser, Parts: []types.Part{{Type: types.PartToolResult, CallID: call.CallID, Name: call.Name, Status: types.ToolOK, Text: "5555"}}})
			turn, err = c.Stream(ctx, req, nil)
			if err != nil {
				t.Fatal(err)
			}
			t.Logf("turn 2: stop=%s usage=%+v text=%q", turn.Done.Stop, turn.Done.Usage, lastText(turn.Message))

			// Forced, strict tool output (the judge's shape).
			jreq := types.ModelRequest{Model: m, MaxTokens: 1000, ForceTool: "add", Strict: true, Tools: []types.ToolSpec{tool},
				Messages: []types.Message{{Role: types.RoleUser, Parts: []types.Part{{Type: types.PartText, Text: "Pick two numbers to add."}}}}}
			turn, err = c.Stream(ctx, jreq, nil)
			if err != nil {
				t.Fatal(err)
			}
			if len(turn.Message.Parts) == 0 || turn.Message.Parts[len(turn.Message.Parts)-1].Type != types.PartToolCall {
				t.Fatalf("forced tool: %+v", turn.Message.Parts)
			}
			t.Logf("forced: %s", turn.Message.Parts[len(turn.Message.Parts)-1].Args)
		})
	}
}

func lastText(m types.Message) string {
	s := ""
	for _, p := range m.Parts {
		if p.Type == types.PartText {
			s = p.Text
		}
	}
	return s
}

func splitComma(s string) []string {
	var out []string
	start := 0
	for i := range len(s) + 1 {
		if i == len(s) || s[i] == ',' {
			if i > start {
				out = append(out, s[start:i])
			}
			start = i + 1
		}
	}
	return out
}
