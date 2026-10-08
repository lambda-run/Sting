package llm

import (
	"bytes"
	"encoding/json"
	"flag"
	"os"
	"path/filepath"
	"regexp"
	"testing"

	"github.com/lambda-run/Sting/auth"
	"github.com/lambda-run/Sting/types"
)

var update = flag.Bool("update", false, "rewrite llm/testdata golden request bodies")

var cacheTools = []types.ToolSpec{
	{Name: "bash", Description: "Run a command.", Schema: json.RawMessage(`{"type":"object","properties":{"cmd":{"type":"string"}},"required":["cmd"]}`)},
	{Name: "done", Description: "Claim completion.", Schema: json.RawMessage(`{"type":"object","properties":{"summary":{"type":"string"}},"required":["summary"]}`)},
}

// conversation returns the request for agent turn n (1-based): the task,
// then n-1 rounds of thinking + tool call and tool result.
func conversation(model string, n int) types.ModelRequest {
	msgs := []types.Message{{Role: types.RoleUser, Parts: []types.Part{{Type: types.PartText, Text: "Fix calc.py so add returns the sum."}}}}
	for i := range n - 1 {
		id := "call_" + string(rune('a'+i))
		msgs = append(msgs,
			types.Message{Role: types.RoleAssistant, Parts: []types.Part{
				{Type: types.PartThinking, Text: "Look first.", Signature: "SIG" + id},
				{Type: types.PartText, Text: "Checking."},
				{Type: types.PartToolCall, CallID: id, Name: "bash", Args: json.RawMessage(`{"cmd":"cat calc.py"}`)},
			}},
			types.Message{Role: types.RoleUser, Parts: []types.Part{{Type: types.PartToolResult, CallID: id, Name: "bash", Status: types.ToolOK, Text: "def add(a, b):\n    return a - b\n"}}},
		)
	}
	return types.ModelRequest{Model: model, System: "You are Sting's agent.", Messages: msgs, Tools: cacheTools, MaxTokens: 4096}
}

func anthropicBody(t *testing.T, req types.ModelRequest, kind string) []byte {
	t.Helper()
	_, model, _ := SplitModel(req.Model)
	a := &anthropicStream{req: req, model: model}
	hr, err := a.request("https://api.anthropic.com", &auth.Credential{Provider: auth.Anthropic, Kind: kind, Token: "tok"})
	if err != nil {
		t.Fatal(err)
	}
	return hr.Body
}

func golden(t *testing.T, name string, got []byte) {
	t.Helper()
	// Stored as the exact wire bytes plus a trailing newline.
	ind := bytes.NewBuffer(append(append([]byte(nil), got...), '\n'))
	path := filepath.Join("testdata", name)
	if *update {
		os.MkdirAll("testdata", 0o755)
		err := os.WriteFile(path, ind.Bytes(), 0o644)
		if err != nil {
			t.Fatal(err)
		}
	}
	want, err := os.ReadFile(path)
	if err != nil {
		t.Fatalf("%v (run go test ./llm -run Golden -update)", err)
	}
	if !bytes.Equal(ind.Bytes(), want) {
		t.Fatalf("%s differs from golden:\n%s", name, ind.Bytes())
	}
}

// The exact request bodies, byte for byte, including every cache_control
// marker; the C implementation compares against the same files.
func TestGoldenCacheBodies(t *testing.T) {
	golden(t, "anthropic_apikey_turn1.json", anthropicBody(t, conversation("anthropic/claude-haiku-4-5", 1), auth.KindAPIKey))
	golden(t, "anthropic_apikey_turn3.json", anthropicBody(t, conversation("anthropic/claude-haiku-4-5", 3), auth.KindAPIKey))
	golden(t, "anthropic_oauth_turn2.json", anthropicBody(t, conversation("anthropic/claude-haiku-4-5", 2), auth.KindOAuth))
	nc := conversation("anthropic/claude-haiku-4-5", 2)
	nc.NoCache = true
	ncBody := anthropicBody(t, nc, auth.KindOAuth)
	if bytes.Contains(ncBody, []byte("cache_control")) {
		t.Fatalf("NoCache body has markers: %s", ncBody)
	}
	golden(t, "anthropic_oauth_nocache_turn2.json", ncBody)
	for _, codex := range []bool{false, true} {
		req := conversation("openai/gpt-5.5", 2)
		req.Messages[1].Parts[0].CallID = "rs_1" // an OpenAI reasoning item
		o := &openaiStream{req: req, model: "gpt-5.5", codex: codex}
		kind, name := auth.KindAPIKey, "openai_apikey_turn2.json"
		if codex {
			kind, name = auth.KindOAuth, "codex_turn2.json"
		}
		hr, err := o.request("https://example.invalid", &auth.Credential{Provider: auth.OpenAI, Kind: kind, Token: "tok", AccountID: "acct"})
		if err != nil {
			t.Fatal(err)
		}
		golden(t, name, hr.Body)
		if codex && hr.Header.Get("session-id") != PromptCacheKey(req) {
			t.Fatalf("codex session-id %q", hr.Header.Get("session-id"))
		}
		if !codex && hr.Header.Get("session-id") != "" {
			t.Fatal("session-id sent to api.openai.com")
		}
		req.NoCache = true
		o = &openaiStream{req: req, model: "gpt-5.5", codex: codex}
		hr, err = o.request("https://example.invalid", &auth.Credential{Provider: auth.OpenAI, Kind: kind, Token: "tok", AccountID: "acct"})
		if err != nil {
			t.Fatal(err)
		}
		if bytes.Contains(hr.Body, []byte("prompt_cache_key")) || hr.Header.Get("session-id") != "" {
			t.Fatalf("NoCache request carries cache routing: %s %v", hr.Body, hr.Header)
		}
	}
}

var cacheMarker = regexp.MustCompile(`,"cache_control":\{"type":"ephemeral"\}`)

// Consecutive turns of one conversation: with the markers removed, turn
// n's tools, system and messages are a byte prefix of turn n+1's, and the
// markers never exceed the limit.
func TestCachePrefixStable(t *testing.T) {
	for _, kind := range []string{auth.KindAPIKey, auth.KindOAuth} {
		var prev map[string]json.RawMessage
		for n := 1; n <= 12; n++ {
			body := anthropicBody(t, conversation("anthropic/claude-sonnet-4-6", n), kind)
			c := len(cacheMarker.FindAll(body, -1))
			if c != min(MaxBreakpoints, 2+n) {
				t.Fatalf("%s turn %d: %d breakpoints: %s", kind, n, c, body)
			}
			var cur map[string]json.RawMessage
			json.Unmarshal(cacheMarker.ReplaceAll(body, nil), &cur)
			if prev != nil {
				if !bytes.Equal(prev["tools"], cur["tools"]) || !bytes.Equal(prev["system"], cur["system"]) {
					t.Fatalf("%s turn %d: head changed", kind, n)
				}
				p := bytes.TrimSuffix(prev["messages"], []byte("]"))
				if !bytes.HasPrefix(cur["messages"], p) {
					t.Fatalf("%s turn %d: messages are not an extension of turn %d", kind, n, n-1)
				}
			}
			prev = cur
		}
	}
	a := PromptCacheKey(conversation("openai/gpt-5.5", 1))
	if a == "" || a != PromptCacheKey(conversation("openai/gpt-5.5", 7)) {
		t.Fatalf("prompt_cache_key not stable across turns: %q", a)
	}
	other := conversation("openai/gpt-5.5", 1)
	other.Messages[0].Parts[0].Text = "another task"
	if PromptCacheKey(other) == a || !regexp.MustCompile(`^[0-9a-f]{8}-[0-9a-f]{4}-8[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$`).MatchString(a) {
		t.Fatalf("key %q", a)
	}
}
