package llm

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/lambda-run/Sting/auth"
	"github.com/lambda-run/Sting/types"
)

func TestGatewayProtocolPreservesActualIdentity(t *testing.T) {
	stream := `{"type":"delta","channel":"thinking","text":"reason"}
{"type":"tool","call_id":"c1","name":"read","args":{"path":"a"}}
{"type":"done","message":{"role":"assistant","parts":[{"type":"thinking","text":"reason","signature":"opaque-proof"},{"type":"tool_call","call_id":"c1","name":"read","args":{"path":"a"}}]},"done":{"model":"custom-provider-with-long-name/organization/model","stop":"toolUse","usage":{"input_tokens":7,"output_tokens":3}}}
`
	var events []types.Body
	turn, err := parseGateway(context.Background(), strings.NewReader(stream), func(body types.Body) { events = append(events, body) })
	if err != nil || len(events) != 2 || turn.Done.Model != "custom-provider-with-long-name/organization/model" || turn.Message.Parts[0].Signature != "opaque-proof" || turn.Done.Usage.InputTokens != 7 {
		t.Fatalf("identity/signature/event loss: turn=%+v events=%v err=%v", turn, events, err)
	}
}

func TestGatewayRejectsUnsafeToolsAndIncompleteStream(t *testing.T) {
	cases := []string{
		`{"type":"tool","call_id":"x","name":"run","args":[]}` + "\n",
		`{"type":"tool","call_id":"x","name":"run","args":{"x":"` + strings.Repeat("x", MaxToolArgs) + `"}}` + "\n",
		`{"type":"delta","channel":"text","text":"partial"}` + "\n",
	}
	for _, input := range cases {
		emittedTools := 0
		turn, err := parseGateway(context.Background(), strings.NewReader(input), func(body types.Body) {
			_, tool := body.(types.ToolCall)
			if tool {
				emittedTools++
			}
		})
		if err == nil || emittedTools != 0 {
			t.Fatalf("unsafe or incomplete stream accepted: tools=%d err=%v", emittedTools, err)
		}
		if strings.Contains(input, "partial") && (len(turn.Message.Parts) != 1 || turn.Message.Parts[0].Text != "partial") {
			t.Fatalf("partial response lost: %+v", turn)
		}
	}
}

func TestGatewayConfiguredBridgeCancels(t *testing.T) {
	requestStarted := make(chan struct{})
	requestEnded := make(chan struct{})
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != "/auth/v1/sting/stream" || r.Header.Get("Authorization") != "Bearer fixture-capability" || r.Header.Get("Origin") != "" {
			t.Errorf("bridge request path/identity: %s", r.URL.Path)
		}
		io.Copy(io.Discard, r.Body)
		close(requestStarted)
		<-r.Context().Done()
		close(requestEnded)
	}))
	defer server.Close()
	values := map[string]string{"STING_AUTH_GATEWAY_URL": server.URL + "/auth", "STING_AUTH_GATEWAY_TOKEN": "fixture-capability"}
	resolver := auth.NewResolverEnv(func(key string) string { return values[key] })
	client := NewClient(resolver, Bases{})
	defer client.Close()
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	done := make(chan error, 1)
	go func() {
		_, err := client.Stream(ctx, types.ModelRequest{Model: "anthropic/test", MaxTokens: 8}, nil)
		done <- err
	}()
	select {
	case <-requestStarted:
	case <-ctx.Done():
		t.Fatal("bridge request did not start before deadline")
	}
	cancel()
	var err error
	select {
	case err = <-done:
	case <-time.After(5 * time.Second):
		t.Fatal("bridge cancellation did not complete")
	}
	var modelError *Error
	if !errors.As(err, &modelError) || modelError.Code != CodeCancelled {
		t.Fatalf("cancellation not propagated: %v", err)
	}
	select {
	case <-requestEnded:
	case <-time.After(5 * time.Second):
		t.Fatal("gateway did not cancel its upstream request")
	}
}

// This uses the real bundled engine and real upstream OpenAI-compatible
// transport, with only the remote model endpoint replaced by a local fixture.
func TestBundledGatewayCustomProviderRoundTrip(t *testing.T) {
	home := t.TempDir()
	helper, err := filepath.Abs("../bin/sting-auth")
	if err != nil {
		t.Fatal(err)
	}
	_, err = os.Stat(helper)
	if err != nil {
		t.Fatalf("build bundled helper first: make auth-helper: %v", err)
	}
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != "/v1/chat/completions" || r.Header.Get("Authorization") != "Bearer fixture-key" {
			t.Errorf("actual upstream transport mismatch: path=%s", r.URL.Path)
		}
		var request map[string]any
		decodeErr := json.NewDecoder(r.Body).Decode(&request)
		if decodeErr != nil || request["model"] != "fixture-model" {
			t.Errorf("wire model mismatch: %v %v", request["model"], decodeErr)
		}
		w.Header().Set("Content-Type", "text/event-stream")
		fmt.Fprint(w, "data: {\"id\":\"fixture\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":{\"role\":\"assistant\",\"content\":\"hello from real gateway\"},\"finish_reason\":null}]}\n\n")
		fmt.Fprint(w, "data: {\"id\":\"fixture\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}],\"usage\":{\"prompt_tokens\":4,\"completion_tokens\":5,\"total_tokens\":9}}\n\ndata: [DONE]\n\n")
	}))
	defer server.Close()
	provider := "fixture-provider-with-long-name"
	config, err := json.Marshal(map[string]any{
		"models":      []map[string]any{{"provider": provider, "id": "fixture-model", "api": "openai-completions", "baseUrl": server.URL + "/v1", "maxTokens": 4096, "contextWindow": 128000}},
		"runtimeKeys": map[string]string{provider: "fixture-key"},
	})
	if err != nil {
		t.Fatal(err)
	}
	configPath := filepath.Join(home, "engine.json")
	err = os.WriteFile(configPath, config, 0o600)
	if err != nil {
		t.Fatal(err)
	}
	values := map[string]string{"HOME": home, "STING_AUTH_HELPER": helper, "STING_AUTH_STORE": filepath.Join(home, "auth.db"), "STING_AUTH_CONFIG": configPath}
	resolver := auth.NewResolverEnv(func(key string) string { return values[key] })
	client := NewClient(resolver, Bases{})
	defer client.Close()
	var text strings.Builder
	ctx, cancel := context.WithTimeout(context.Background(), 90*time.Second)
	defer cancel()
	turn, err := client.Stream(ctx, types.ModelRequest{Model: provider + "/fixture-model", MaxTokens: 32, Messages: []types.Message{{Role: types.RoleUser, Parts: []types.Part{{Type: types.PartText, Text: "test"}}}}}, func(body types.Body) {
		delta, ok := body.(types.Delta)
		if ok {
			text.WriteString(delta.Text)
		}
	})
	if err != nil || text.String() != "hello from real gateway" || turn.Done.Model != provider+"/fixture-model" {
		t.Fatalf("real helper round trip: text=%q done=%+v err=%v", text.String(), turn.Done, err)
	}
}
