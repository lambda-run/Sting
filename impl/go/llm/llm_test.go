package llm

import (
	"context"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"reflect"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"github.com/lambda-run/Sting/auth"
	"github.com/lambda-run/Sting/types"
)

// isolate gives the test an empty HOME and no credential environment.
func isolate(t *testing.T) string {
	t.Helper()
	home := t.TempDir()
	t.Setenv("HOME", home)
	t.Setenv("STING_AUTH_STORE", filepath.Join(home, "auth.db"))
	for _, k := range []string{"XDG_CONFIG_HOME", "CLAUDE_CONFIG_DIR", "CODEX_HOME", "ANTHROPIC_API_KEY", "STING_ANTHROPIC_API_KEY",
		"OPENAI_API_KEY", "STING_OPENAI_API_KEY", "STING_ANTHROPIC_TOKEN_URL", "STING_OPENAI_TOKEN_URL", "STING_AUTH_CONFIG", "STING_AUTH_GATEWAY_URL", "STING_AUTH_GATEWAY_TOKEN", "STING_AUTH_BROKER_URL", "STING_AUTH_BROKER_TOKEN"} {
		t.Setenv(k, "")
	}
	helper, err := filepath.Abs("../bin/sting-auth")
	if err != nil {
		t.Fatal(err)
	}
	_, err = os.Stat(helper)
	if err != nil {
		t.Fatalf("build bundled engine first: make auth-helper: %v", err)
	}
	t.Setenv("STING_AUTH_HELPER", helper)
	return home
}

// sseServer serves the given SSE body, written in pieces of chunk bytes
// with a flush after each, so events straddle read boundaries.
func sseServer(t *testing.T, chunk int, body string, check func(r *http.Request, body []byte)) *httptest.Server {
	t.Helper()
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		b, _ := io.ReadAll(r.Body)
		if check != nil {
			check(r, b)
		}
		w.Header().Set("Content-Type", "text/event-stream")
		w.WriteHeader(200)
		for i := 0; i < len(body); i += chunk {
			w.Write([]byte(body[i:min(i+chunk, len(body))]))
			w.(http.Flusher).Flush()
		}
	}))
	t.Cleanup(srv.Close)
	return srv
}

func ev(typ, data string) string { return "event: " + typ + "\ndata: " + data + "\n\n" }

func anthropicFixture(args string) string {
	return ev("message_start", `{"type":"message_start","message":{"id":"m1","model":"claude-test-1","usage":{"input_tokens":12,"cache_read_input_tokens":5,"cache_creation_input_tokens":3,"output_tokens":1}}}`) +
		ev("content_block_start", `{"type":"content_block_start","index":0,"content_block":{"type":"thinking","thinking":"","signature":""}}`) +
		ev("content_block_delta", `{"type":"content_block_delta","index":0,"delta":{"type":"thinking_delta","thinking":"Let me "}}`) +
		ev("content_block_delta", `{"type":"content_block_delta","index":0,"delta":{"type":"thinking_delta","thinking":"think."}}`) +
		ev("content_block_delta", `{"type":"content_block_delta","index":0,"delta":{"type":"signature_delta","signature":"SIG=="}}`) +
		ev("content_block_stop", `{"type":"content_block_stop","index":0}`) +
		": keepalive comment\n\n" +
		ev("ping", `{"type":"ping"}`) +
		ev("content_block_start", `{"type":"content_block_start","index":1,"content_block":{"type":"text","text":""}}`) +
		ev("content_block_delta", `{"type":"content_block_delta","index":1,"delta":{"type":"text_delta","text":"Héllo, "}}`) +
		ev("content_block_delta", `{"type":"content_block_delta","index":1,"delta":{"type":"text_delta","text":"wörld"}}`) +
		ev("content_block_stop", `{"type":"content_block_stop","index":1}`) +
		ev("content_block_start", `{"type":"content_block_start","index":2,"content_block":{"type":"tool_use","id":"tu_1","name":"bash","input":{}}}`) +
		ev("content_block_delta", `{"type":"content_block_delta","index":2,"delta":{"type":"input_json_delta","partial_json":""}}`) +
		pieces(args) +
		ev("content_block_stop", `{"type":"content_block_stop","index":2}`) +
		ev("message_delta", `{"type":"message_delta","delta":{"stop_reason":"tool_use","stop_sequence":null},"usage":{"output_tokens":42}}`) +
		ev("message_stop", `{"type":"message_stop"}`)
}

// pieces splits tool args into several input_json_delta events.
func pieces(args string) string {
	var b strings.Builder
	for i := 0; i < len(args); i += 4 {
		frag, _ := json.Marshal(args[i:min(i+4, len(args))])
		b.WriteString(ev("content_block_delta", `{"type":"content_block_delta","index":2,"delta":{"type":"input_json_delta","partial_json":`+string(frag)+`}}`))
	}
	return b.String()
}

func newClient(t *testing.T, b Bases) *Client {
	t.Helper()
	c := NewClient(auth.NewResolver(), b)
	t.Cleanup(func() { c.Close() })
	return c
}

func TestAnthropicStreamChunkBoundaries(t *testing.T) {
	for _, chunk := range []int{1, 7, 4096} {
		t.Run(fmt.Sprint(chunk), func(t *testing.T) {
			isolate(t)
			t.Setenv("ANTHROPIC_API_KEY", "sk-test")
			var gotReq map[string]any
			srv := sseServer(t, chunk, anthropicFixture(`{"cmd": "ls -la", "timeout_s": 5}`), func(r *http.Request, b []byte) {
				if r.URL.Path != "/v1/messages" || r.Header.Get("x-api-key") != "sk-test" || r.Header.Get("anthropic-version") != AnthropicVersion {
					t.Errorf("bad request %s %v", r.URL.Path, r.Header)
				}
				json.Unmarshal(b, &gotReq)
			})
			var got []types.Body
			turn, err := newClient(t, Bases{Anthropic: srv.URL}).Stream(context.Background(), types.ModelRequest{
				Model: "anthropic/claude-test-1", System: "sys", MaxTokens: 100,
				Messages: []types.Message{{Role: types.RoleUser, Parts: []types.Part{{Type: types.PartText, Text: "hi"}}}},
			}, func(b types.Body) { got = append(got, b) })
			if err != nil {
				t.Fatal(err)
			}
			var text, thinking strings.Builder
			var calls []types.ToolCall
			for _, b := range got {
				switch v := b.(type) {
				case types.Delta:
					if len(calls) > 0 {
						t.Fatal("delta after tool call")
					}
					if v.Channel == types.ChannelText {
						text.WriteString(v.Text)
					} else {
						thinking.WriteString(v.Text)
					}
				case types.ToolCall:
					calls = append(calls, v)
				}
			}
			if text.String() != "Héllo, wörld" || thinking.String() != "Let me think." {
				t.Fatalf("text %q thinking %q", text.String(), thinking.String())
			}
			if len(calls) != 1 || calls[0].CallID != "tu_1" || calls[0].Name != "bash" || string(calls[0].Args) != `{"cmd":"ls -la","timeout_s":5}` {
				t.Fatalf("calls %+v", calls)
			}
			want := []types.Part{
				{Type: types.PartThinking, Text: "Let me think.", Signature: "SIG=="},
				{Type: types.PartText, Text: "Héllo, wörld"},
				{Type: types.PartToolCall, CallID: "tu_1", Name: "bash", Args: json.RawMessage(`{"cmd":"ls -la","timeout_s":5}`)},
			}
			if fmt.Sprint(turn.Message.Parts) != fmt.Sprint(want) {
				t.Fatalf("parts %+v", turn.Message.Parts)
			}
			wantDone := types.Done{Model: "anthropic/claude-test-1", Stop: "tool_use", Usage: types.Usage{InputTokens: 12, OutputTokens: 42, CacheReadTokens: 5, CacheWriteTokens: 3}}
			if turn.Done != wantDone {
				t.Fatalf("done %+v", turn.Done)
			}
			if gotReq["stream"] != true || gotReq["max_tokens"].(float64) != 100 {
				t.Fatalf("request %v", gotReq)
			}
		})
	}
}

func TestAnthropicThinkingRoundTrip(t *testing.T) {
	isolate(t)
	t.Setenv("ANTHROPIC_API_KEY", "sk-test")
	var body []byte
	srv := sseServer(t, 4096, ev("message_stop", `{"type":"message_stop"}`), func(r *http.Request, b []byte) { body = b })
	prev := types.Message{Role: types.RoleAssistant, Parts: []types.Part{
		{Type: types.PartThinking, Text: "Let me think.", Signature: "SIG=="},
		{Type: types.PartThinking, Name: RedactedThinking, Signature: "OPAQUE"},
		{Type: types.PartThinking, Text: "openai reasoning", CallID: "rs_1", Signature: "enc"},
		{Type: types.PartToolCall, CallID: "tu_1", Name: "bash", Args: json.RawMessage(`{"cmd":"ls"}`)},
	}}
	_, err := newClient(t, Bases{Anthropic: srv.URL}).Stream(context.Background(), types.ModelRequest{
		Model: "anthropic/claude-sonnet-4-5", MaxTokens: 8000, Thinking: true,
		Messages: []types.Message{
			{Role: types.RoleUser, Parts: []types.Part{{Type: types.PartText, Text: "go"}}},
			prev,
			{Role: types.RoleUser, Parts: []types.Part{{Type: types.PartToolResult, CallID: "tu_1", Name: "bash", Status: types.ToolError, Text: "exit 1"}}},
		},
	}, nil)
	if err != nil {
		t.Fatal(err)
	}
	var req struct {
		Messages []struct {
			Role    string           `json:"role"`
			Content []map[string]any `json:"content"`
		} `json:"messages"`
		Thinking map[string]any `json:"thinking"`
	}
	json.Unmarshal(body, &req)
	a := req.Messages[1].Content
	if len(a) != 3 || a[0]["type"] != "thinking" || a[0]["signature"] != "SIG==" || a[0]["thinking"] != "Let me think." ||
		a[1]["type"] != "redacted_thinking" || a[1]["data"] != "OPAQUE" || a[2]["type"] != "tool_use" {
		t.Fatalf("assistant content %v", a)
	}
	r := req.Messages[2].Content[0]
	if r["type"] != "tool_result" || r["tool_use_id"] != "tu_1" || r["is_error"] != true {
		t.Fatalf("tool result %v", r)
	}
	// claude-sonnet-4-5 predates adaptive thinking: budget form, < max_tokens.
	if req.Thinking["type"] != "enabled" || req.Thinking["budget_tokens"].(float64) != 4000 {
		t.Fatalf("thinking %v", req.Thinking)
	}
}

func TestToolGating(t *testing.T) {
	cases := map[string]string{
		"invalid json": `{"cmd": "ls"`,
		"not object":   `["ls"]`,
		"too large":    `{"a":"` + strings.Repeat("x", MaxToolArgs) + `"}`,
	}
	for name, args := range cases {
		t.Run(name, func(t *testing.T) {
			isolate(t)
			t.Setenv("ANTHROPIC_API_KEY", "sk-test")
			body := anthropicFixture("")
			// replace the (empty) args with the case's fragments
			body = strings.Replace(body, ev("content_block_stop", `{"type":"content_block_stop","index":2}`), bigPieces(args)+ev("content_block_stop", `{"type":"content_block_stop","index":2}`), 1)
			srv := sseServer(t, 4096, body, nil)
			var calls int
			turn, err := newClient(t, Bases{Anthropic: srv.URL}).Stream(context.Background(), types.ModelRequest{Model: "anthropic/x", MaxTokens: 10,
				Messages: []types.Message{{Role: types.RoleUser, Parts: []types.Part{{Type: types.PartText, Text: "hi"}}}}},
				func(b types.Body) {
					_, ok := b.(types.ToolCall)
					if ok {
						calls++
					}
				})
			var e *Error
			if !errors.As(err, &e) || e.Code != CodeToolArgs || e.Retryable {
				t.Fatalf("err %v", err)
			}
			if calls != 0 {
				t.Fatal("a tool call surfaced")
			}
			for _, p := range turn.Message.Parts {
				if p.Type == types.PartToolCall {
					t.Fatal("partial tool call recorded in turn")
				}
			}
			if len(turn.Message.Parts) != 2 {
				t.Fatalf("partial turn should keep thinking+text, got %+v", turn.Message.Parts)
			}
		})
	}
}

func bigPieces(args string) string {
	var b strings.Builder
	for i := 0; i < len(args); i += 64 << 10 {
		frag, _ := json.Marshal(args[i:min(i+64<<10, len(args))])
		b.WriteString(ev("content_block_delta", `{"type":"content_block_delta","index":2,"delta":{"type":"input_json_delta","partial_json":`+string(frag)+`}}`))
	}
	return b.String()
}

func TestRetry429BeforeStream(t *testing.T) {
	isolate(t)
	t.Setenv("ANTHROPIC_API_KEY", "sk-test")
	var n atomic.Int32
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch n.Add(1) {
		case 1:
			w.Header().Set("Retry-After", "2")
			w.WriteHeader(429)
			io.WriteString(w, `{"type":"error","error":{"type":"rate_limit_error","message":"slow down"}}`)
		case 2:
			w.WriteHeader(529)
			io.WriteString(w, `{"type":"error","error":{"type":"overloaded_error","message":"busy"}}`)
		default:
			w.Header().Set("Content-Type", "text/event-stream")
			io.WriteString(w, ev("content_block_start", `{"type":"content_block_start","index":0,"content_block":{"type":"text","text":""}}`)+
				ev("content_block_delta", `{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"ok"}}`)+
				ev("content_block_stop", `{"type":"content_block_stop","index":0}`)+ev("message_stop", `{"type":"message_stop"}`))
		}
	}))
	defer srv.Close()
	c := newClient(t, Bases{Anthropic: srv.URL})
	var waits []time.Duration
	c.sleep = func(ctx context.Context, d time.Duration) error { waits = append(waits, d); return nil }
	turn, err := c.Stream(context.Background(), types.ModelRequest{Model: "anthropic/x", MaxTokens: 10}, nil)
	if err != nil {
		t.Fatal(err)
	}
	if n.Load() != 3 || len(waits) != 2 || waits[0] != 2*time.Second || waits[1] != 1*time.Second {
		t.Fatalf("requests %d waits %v", n.Load(), waits)
	}
	if len(turn.Message.Parts) != 1 || turn.Message.Parts[0].Text != "ok" {
		t.Fatalf("turn %+v", turn)
	}
}

func TestRetryGivesUpWithTypedError(t *testing.T) {
	isolate(t)
	t.Setenv("ANTHROPIC_API_KEY", "sk-test")
	var n atomic.Int32
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		n.Add(1)
		w.WriteHeader(503)
		io.WriteString(w, `{"error":{"type":"api_error","message":"down"}}`)
	}))
	defer srv.Close()
	c := newClient(t, Bases{Anthropic: srv.URL})
	c.sleep = func(context.Context, time.Duration) error { return nil }
	_, err := c.Stream(context.Background(), types.ModelRequest{Model: "anthropic/x", MaxTokens: 10}, nil)
	var e *Error
	if !errors.As(err, &e) || e.Status != 503 || !e.Retryable || e.Message != "api_error: down" || n.Load() != 4 {
		t.Fatalf("err %#v requests %d", err, n.Load())
	}
	// 400 is final immediately.
	n.Store(0)
	srv.Config.Handler = http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		n.Add(1)
		w.WriteHeader(400)
		io.WriteString(w, `{"error":{"type":"invalid_request_error","message":"bad"}}`)
	})
	_, err = c.Stream(context.Background(), types.ModelRequest{Model: "anthropic/x", MaxTokens: 10}, nil)
	if !errors.As(err, &e) || e.Status != 400 || e.Retryable || n.Load() != 1 {
		t.Fatalf("err %v requests %d", err, n.Load())
	}
}

func TestMidStreamErrorNotRetried(t *testing.T) {
	isolate(t)
	t.Setenv("ANTHROPIC_API_KEY", "sk-test")
	var n atomic.Int32
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		n.Add(1)
		w.Header().Set("Content-Type", "text/event-stream")
		io.WriteString(w, ev("content_block_start", `{"type":"content_block_start","index":0,"content_block":{"type":"text","text":""}}`)+
			ev("content_block_delta", `{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"partial"}}`))
		// connection drops without message_stop
	}))
	defer srv.Close()
	c := newClient(t, Bases{Anthropic: srv.URL})
	c.sleep = func(context.Context, time.Duration) error { t.Fatal("slept"); return nil }
	turn, err := c.Stream(context.Background(), types.ModelRequest{Model: "anthropic/x", MaxTokens: 10}, nil)
	var e *Error
	if !errors.As(err, &e) || e.Code != CodeStream || e.Retryable || n.Load() != 1 {
		t.Fatalf("err %v requests %d", err, n.Load())
	}
	if len(turn.Message.Parts) != 0 {
		// the text block never closed; nothing complete to record
		t.Fatalf("parts %+v", turn.Message.Parts)
	}

	// An in-stream error event is reported, not retried.
	srv.Config.Handler = http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		n.Add(1)
		w.Header().Set("Content-Type", "text/event-stream")
		io.WriteString(w, ev("error", `{"type":"error","error":{"type":"overloaded_error","message":"Overloaded"}}`))
	})
	n.Store(0)
	_, err = c.Stream(context.Background(), types.ModelRequest{Model: "anthropic/x", MaxTokens: 10}, nil)
	if !errors.As(err, &e) || e.Code != CodeOverload || e.Retryable || n.Load() != 1 {
		t.Fatalf("err %v requests %d", err, n.Load())
	}
}

func TestCancellationMidStream(t *testing.T) {
	isolate(t)
	t.Setenv("ANTHROPIC_API_KEY", "sk-test")
	release := make(chan struct{})
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/event-stream")
		io.WriteString(w, ev("content_block_start", `{"type":"content_block_start","index":0,"content_block":{"type":"text","text":""}}`)+
			ev("content_block_delta", `{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"a"}}`))
		w.(http.Flusher).Flush()
		select {
		case <-release:
		case <-r.Context().Done():
		}
	}))
	defer srv.Close()
	defer close(release)
	ctx, cancel := context.WithCancel(context.Background())
	start := time.Now()
	_, err := newClient(t, Bases{Anthropic: srv.URL}).Stream(ctx, types.ModelRequest{Model: "anthropic/x", MaxTokens: 10}, func(b types.Body) { cancel() })
	var e *Error
	if !errors.As(err, &e) || e.Code != CodeCancelled || time.Since(start) > 3*time.Second {
		t.Fatalf("err %v after %v", err, time.Since(start))
	}
}

func TestAnthropicOAuthShapeAnd401Refresh(t *testing.T) {
	home := isolate(t)
	var refreshes atomic.Int32
	tokSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		refreshes.Add(1)
		io.WriteString(w, `{"access_token":"sk-ant-oat-new","refresh_token":"rt-2","expires_in":3600}`)
	}))
	defer tokSrv.Close()
	t.Setenv("STING_ANTHROPIC_TOKEN_URL", tokSrv.URL)
	os.MkdirAll(filepath.Join(home, ".claude"), 0o700)
	exp := time.Now().Add(time.Hour).UnixMilli()
	os.WriteFile(filepath.Join(home, ".claude", ".credentials.json"), []byte(fmt.Sprintf(`{"claudeAiOauth":{"accessToken":"sk-ant-oat-old","refreshToken":"rt-1","expiresAt":%d,"scopes":["user:inference"]}}`, exp)), 0o600)
	var mu sync.Mutex
	var tokens []string
	var sys []map[string]any
	var hdr http.Header
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		b, _ := io.ReadAll(r.Body)
		mu.Lock()
		tokens = append(tokens, r.Header.Get("Authorization"))
		mu.Unlock()
		if r.Header.Get("Authorization") == "Bearer sk-ant-oat-old" {
			w.WriteHeader(401)
			return
		}
		var req struct {
			System []map[string]any `json:"system"`
		}
		json.Unmarshal(b, &req)
		sys = req.System
		hdr = r.Header
		w.Header().Set("Content-Type", "text/event-stream")
		io.WriteString(w, ev("message_stop", `{"type":"message_stop"}`))
	}))
	defer srv.Close()
	_, err := newClient(t, Bases{Anthropic: srv.URL}).Stream(context.Background(), types.ModelRequest{Model: "anthropic/x", System: "mine", MaxTokens: 10}, nil)
	if err != nil {
		t.Fatal(err)
	}
	if fmt.Sprint(tokens) != "[Bearer sk-ant-oat-old Bearer sk-ant-oat-new]" || refreshes.Load() != 1 {
		t.Fatalf("tokens %v refreshes %d", tokens, refreshes.Load())
	}
	if len(sys) != 2 || sys[0]["text"] != ClaudeCodeIdentity || sys[1]["text"] != "mine" {
		t.Fatalf("system %v", sys)
	}
	if hdr.Get("anthropic-beta") != OAuthBetas || hdr.Get("x-app") != "cli" || hdr.Get("x-api-key") != "" || !strings.HasPrefix(hdr.Get("User-Agent"), "claude-cli/") {
		t.Fatalf("headers %v", hdr)
	}
}

func fakeJWT(claims string) string {
	enc := base64.RawURLEncoding.EncodeToString
	return enc([]byte(`{"alg":"none"}`)) + "." + enc([]byte(claims)) + "." + enc([]byte("sig"))
}

func openaiFixture() string {
	return ev("response.created", `{"type":"response.created","response":{"id":"r1","status":"in_progress"}}`) +
		ev("response.output_item.added", `{"type":"response.output_item.added","output_index":0,"item":{"id":"rs_1","type":"reasoning","summary":[]}}`) +
		ev("response.reasoning_summary_text.delta", `{"type":"response.reasoning_summary_text.delta","item_id":"rs_1","delta":"Plan."}`) +
		ev("response.output_item.done", `{"type":"response.output_item.done","output_index":0,"item":{"id":"rs_1","type":"reasoning","summary":[{"type":"summary_text","text":"Plan."}],"encrypted_content":"ENC"}}`) +
		ev("response.output_text.delta", `{"type":"response.output_text.delta","item_id":"msg_1","delta":"Hi "}`) +
		ev("response.output_text.delta", `{"type":"response.output_text.delta","item_id":"msg_1","delta":"there"}`) +
		ev("response.output_item.done", `{"type":"response.output_item.done","output_index":1,"item":{"id":"msg_1","type":"message","role":"assistant","content":[{"type":"output_text","text":"Hi there"}]}}`) +
		ev("response.output_item.added", `{"type":"response.output_item.added","output_index":2,"item":{"id":"fc_1","type":"function_call","call_id":"call_1","name":"read","arguments":""}}`) +
		ev("response.function_call_arguments.delta", `{"type":"response.function_call_arguments.delta","item_id":"fc_1","delta":"{\"path\":"}`) +
		ev("response.function_call_arguments.delta", `{"type":"response.function_call_arguments.delta","item_id":"fc_1","delta":"\"a.go\"}"}`) +
		ev("response.function_call_arguments.done", `{"type":"response.function_call_arguments.done","item_id":"fc_1","arguments":"{\"path\":\"a.go\"}"}`) +
		ev("response.output_item.done", `{"type":"response.output_item.done","output_index":2,"item":{"id":"fc_1","type":"function_call","call_id":"call_1","name":"read","arguments":"{\"path\": \"a.go\"}"}}`) +
		ev("response.completed", `{"type":"response.completed","response":{"id":"r1","model":"gpt-test","status":"completed","usage":{"input_tokens":100,"output_tokens":20,"input_tokens_details":{"cached_tokens":60}}}}`)
}

func TestOpenAIStream(t *testing.T) {
	for _, chunk := range []int{1, 13, 4096} {
		t.Run(fmt.Sprint(chunk), func(t *testing.T) {
			isolate(t)
			t.Setenv("OPENAI_API_KEY", "sk-oai")
			var req map[string]any
			srv := sseServer(t, chunk, openaiFixture(), func(r *http.Request, b []byte) {
				if r.URL.Path != "/v1/responses" || r.Header.Get("Authorization") != "Bearer sk-oai" || r.Header.Get("ChatGPT-Account-ID") != "" {
					t.Errorf("bad request %s %v", r.URL.Path, r.Header)
				}
				json.Unmarshal(b, &req)
			})
			var got []types.Body
			turn, err := newClient(t, Bases{OpenAI: srv.URL}).Stream(context.Background(), types.ModelRequest{
				Model: "openai/gpt-test", System: "sys", MaxTokens: 50, Thinking: true,
				Tools: []types.ToolSpec{{Name: "read", Description: "r", Schema: json.RawMessage(`{"type":"object"}`)}},
				Messages: []types.Message{
					{Role: types.RoleUser, Parts: []types.Part{{Type: types.PartText, Text: "q"}}},
					{Role: types.RoleAssistant, Parts: []types.Part{{Type: types.PartThinking, Text: "old", CallID: "rs_0", Signature: "ENC0"}, {Type: types.PartThinking, Text: "anthropic", Signature: "S"}, {Type: types.PartToolCall, CallID: "call_0", Name: "read", Args: json.RawMessage(`{}`)}}},
					{Role: types.RoleUser, Parts: []types.Part{{Type: types.PartToolResult, CallID: "call_0", Name: "read", Status: types.ToolOK, Text: "data"}}},
				},
			}, func(b types.Body) { got = append(got, b) })
			if err != nil {
				t.Fatal(err)
			}
			want := []types.Body{
				types.Delta{Channel: types.ChannelThinking, Text: "Plan."},
				types.Delta{Channel: types.ChannelText, Text: "Hi "},
				types.Delta{Channel: types.ChannelText, Text: "there"},
				types.ToolCall{CallID: "call_1", Name: "read", Args: json.RawMessage(`{"path":"a.go"}`)},
			}
			if !reflect.DeepEqual(got, want) {
				t.Fatalf("emitted %v", got)
			}
			if len(turn.Message.Parts) != 3 || turn.Message.Parts[0].Signature != "ENC" || turn.Message.Parts[0].CallID != "rs_1" ||
				turn.Message.Parts[1].Text != "Hi there" || string(turn.Message.Parts[2].Args) != `{"path":"a.go"}` {
				t.Fatalf("parts %+v", turn.Message.Parts)
			}
			wantDone := types.Done{Model: "openai/gpt-test", Stop: "completed", Usage: types.Usage{InputTokens: 40, OutputTokens: 20, CacheReadTokens: 60}}
			if turn.Done != wantDone {
				t.Fatalf("done %+v", turn.Done)
			}
			if req["instructions"] != "sys" || req["store"] != false || req["max_output_tokens"].(float64) != 50 || req["tool_choice"] != "auto" {
				t.Fatalf("request %v", req)
			}
			in := req["input"].([]any)
			kinds := []string{}
			for _, it := range in {
				kinds = append(kinds, it.(map[string]any)["type"].(string))
			}
			if strings.Join(kinds, ",") != "message,reasoning,function_call,function_call_output" {
				t.Fatalf("input kinds %v", kinds)
			}
			if in[1].(map[string]any)["encrypted_content"] != "ENC0" || in[1].(map[string]any)["id"] != "rs_0" {
				t.Fatalf("reasoning replay %v", in[1])
			}
		})
	}
}

func TestOpenAIFailureAndBadArgs(t *testing.T) {
	isolate(t)
	t.Setenv("OPENAI_API_KEY", "sk-oai")
	srv := sseServer(t, 4096, ev("response.failed", `{"type":"response.failed","response":{"status":"failed","error":{"code":"server_error","message":"boom"}}}`), nil)
	_, err := newClient(t, Bases{OpenAI: srv.URL}).Stream(context.Background(), types.ModelRequest{Model: "openai/m", MaxTokens: 5}, nil)
	var e *Error
	if !errors.As(err, &e) || e.Code != CodeProvider || e.Message != "server_error: boom" || e.Retryable {
		t.Fatalf("err %v", err)
	}
	srv2 := sseServer(t, 4096, ev("response.output_item.done", `{"type":"response.output_item.done","item":{"id":"fc","type":"function_call","call_id":"c","name":"read","arguments":"{\"path\":"}}`), nil)
	var calls int
	_, err = newClient(t, Bases{OpenAI: srv2.URL}).Stream(context.Background(), types.ModelRequest{Model: "openai/m", MaxTokens: 5}, func(b types.Body) { calls++ })
	if !errors.As(err, &e) || e.Code != CodeToolArgs || calls != 0 {
		t.Fatalf("err %v calls %d", err, calls)
	}
}

func TestOpenAIForcedStrictJSON(t *testing.T) {
	isolate(t)
	t.Setenv("OPENAI_API_KEY", "sk-oai")
	var req map[string]any
	srv := sseServer(t, 5, ev("response.output_text.delta", `{"type":"response.output_text.delta","delta":"{\"ok\":"}`)+
		ev("response.output_item.done", `{"type":"response.output_item.done","item":{"id":"msg_9","type":"message","content":[{"type":"output_text","text":"{\"ok\": true}"}]}}`)+
		ev("response.completed", `{"type":"response.completed","response":{"status":"completed"}}`), func(r *http.Request, b []byte) { json.Unmarshal(b, &req) })
	var got []types.Body
	schema := `{"type":"object","properties":{"ok":{"type":"boolean"}},"required":["ok"],"additionalProperties":false}`
	turn, err := newClient(t, Bases{OpenAI: srv.URL}).Stream(context.Background(), types.ModelRequest{Model: "openai/m", MaxTokens: 5, ForceTool: "verdict", Strict: true,
		Tools: []types.ToolSpec{{Name: "verdict", Schema: json.RawMessage(schema)}}}, func(b types.Body) { got = append(got, b) })
	if err != nil {
		t.Fatal(err)
	}
	if len(got) != 1 || fmt.Sprint(got[0]) != fmt.Sprint(types.ToolCall{CallID: "msg_9", Name: "verdict", Args: json.RawMessage(`{"ok":true}`)}) {
		t.Fatalf("emitted %v", got)
	}
	if turn.Message.Parts[0].Type != types.PartToolCall {
		t.Fatalf("parts %+v", turn.Message.Parts)
	}
	f := req["text"].(map[string]any)["format"].(map[string]any)
	if f["type"] != "json_schema" || f["strict"] != true || f["name"] != "verdict" || req["tools"] != nil {
		t.Fatalf("request %v", req)
	}
}

func TestCodexBackendShape(t *testing.T) {
	home := isolate(t)
	os.MkdirAll(filepath.Join(home, ".codex"), 0o700)
	access := fakeJWT(fmt.Sprintf(`{"exp":%d,"https://api.openai.com/auth":{"chatgpt_account_id":"acct-from-jwt"}}`, time.Now().Add(time.Hour).Unix()))
	os.WriteFile(filepath.Join(home, ".codex", "auth.json"), []byte(`{"OPENAI_API_KEY":null,"tokens":{"id_token":"x","access_token":"`+access+`","refresh_token":"r","account_id":"acct-1"}}`), 0o600)
	var req map[string]any
	var hdr http.Header
	var path string
	srv := sseServer(t, 4096, ev("response.completed", `{"type":"response.completed","response":{"status":"completed","usage":{"input_tokens":3,"output_tokens":1}}}`), func(r *http.Request, b []byte) {
		json.Unmarshal(b, &req)
		hdr = r.Header
		path = r.URL.Path
	})
	turn, err := newClient(t, Bases{Codex: srv.URL + "/backend-api/codex"}).Stream(context.Background(), types.ModelRequest{Model: "openai/gpt-5.5", MaxTokens: 50,
		Messages: []types.Message{{Role: types.RoleUser, Parts: []types.Part{{Type: types.PartText, Text: "q"}}}}}, nil)
	if err != nil {
		t.Fatal(err)
	}
	if path != "/backend-api/codex/responses" || hdr.Get("Authorization") != "Bearer "+access || hdr.Get("Chatgpt-Account-Id") != "acct-1" ||
		hdr.Get("originator") != "codex_cli_rs" || hdr.Get("OpenAI-Beta") != "responses=experimental" || hdr.Get("Accept") != "text/event-stream" {
		t.Fatalf("path %s headers %v", path, hdr)
	}
	_, hasMax := req["max_output_tokens"]
	if hasMax || req["store"] != false || req["stream"] != true || req["instructions"] == "" || req["include"] == nil {
		t.Fatalf("body %v", req)
	}
	if turn.Done.Usage.InputTokens != 3 || turn.Done.Model != "openai-codex/gpt-5.5" {
		t.Fatalf("done %+v", turn.Done)
	}
}

func TestCodexUsageLimitNotRetried(t *testing.T) {
	isolate(t)
	t.Setenv("OPENAI_API_KEY", "sk")
	var n atomic.Int32
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		n.Add(1)
		w.WriteHeader(429)
		io.WriteString(w, `{"error":{"type":"usage_limit_reached","message":"limit","resets_at":1}}`)
	}))
	defer srv.Close()
	_, err := newClient(t, Bases{OpenAI: srv.URL}).Stream(context.Background(), types.ModelRequest{Model: "openai/m", MaxTokens: 5}, nil)
	var e *Error
	if !errors.As(err, &e) || e.Code != CodeRateLimit || e.Retryable || n.Load() != 1 {
		t.Fatalf("err %v requests %d", err, n.Load())
	}
}

func TestAdaptiveThinkingRule(t *testing.T) {
	for m, want := range map[string]bool{
		"claude-haiku-4-5": false, "claude-haiku-4-5-20251001": false, "claude-sonnet-4-5": false, "claude-opus-4-5": false,
		"claude-sonnet-4-6": true, "claude-opus-4-8": true, "claude-opus-5": true, "claude-haiku-5-5": true, "claude-haiku-5": false,
	} {
		if adaptiveThinking(m) != want {
			t.Errorf("%s: got %v", m, !want)
		}
	}
}
