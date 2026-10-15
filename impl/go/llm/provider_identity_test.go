package llm

import (
	"context"
	"io"
	"net/http"
	"net/http/httptest"
	"testing"

	"github.com/lambda-run/Sting/types"
)

func TestNativeWireReportsGatewayProviderIdentity(t *testing.T) {
	isolate(t)
	t.Setenv("OPENAI_API_KEY", "placeholder-capability")
	for _, fixture := range []struct{ header, provider string }{
		{"openai-codex", "openai-codex"},
		{"actual-provider-with-long-name", "actual-provider-with-long-name"},
		{"invalid/provider", "openai"},
	} {
		t.Run(fixture.header, func(t *testing.T) {
			server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				w.Header().Set("X-Sting-Provider", fixture.header)
				w.Header().Set("Content-Type", "text/event-stream")
				io.WriteString(w, ev("response.completed", `{"type":"response.completed","response":{"status":"completed","usage":{"input_tokens":1,"output_tokens":1}}}`))
			}))
			defer server.Close()
			client := newClient(t, Bases{OpenAI: server.URL})
			turn, err := client.Stream(context.Background(), types.ModelRequest{Model: "openai/wire-model", MaxTokens: 8}, nil)
			if err != nil || turn.Done.Model != fixture.provider+"/wire-model" {
				t.Fatalf("wire transport disguised actual model identity: done=%+v err=%v", turn.Done, err)
			}
		})
	}
}
