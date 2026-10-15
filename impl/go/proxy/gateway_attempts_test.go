package proxy

import (
	"bytes"
	"encoding/json"
	"io"
	"net/http"
	"net/http/httptest"
	"testing"

	"github.com/lambda-run/Sting/auth"
	"github.com/lambda-run/Sting/types"
)

func TestGatewayRequestLogUsesOnlyReportedTerminalAttempts(t *testing.T) {
	for _, fixture := range []struct {
		name  string
		frame string
		want  *types.UpstreamAttempts
	}{
		{"done", "{\"type\":\"done\",\"message\":{\"role\":\"assistant\",\"parts\":[]},\"done\":{\"model\":\"actual-provider/model\",\"stop\":\"stop\",\"usage\":{},\"upstream_attempts\":{\"generation\":2,\"transport\":1,\"control\":1,\"failed\":1}}}\n", &types.UpstreamAttempts{Generation: 2, Transport: 1, Control: 1, Failed: 1}},
		{"error-without-usage", "{\"type\":\"error\",\"code\":\"upstream_error\",\"message\":\"failed\",\"upstream_attempts\":{\"generation\":6,\"transport\":2,\"control\":1,\"failed\":6}}\n", &types.UpstreamAttempts{Generation: 6, Transport: 2, Control: 1, Failed: 6}},
		{"unreported", "{\"type\":\"done\",\"message\":{\"role\":\"assistant\",\"parts\":[]},\"done\":{\"model\":\"actual-provider/model\",\"stop\":\"stop\",\"usage\":{}}}\n", nil},
	} {
		t.Run(fixture.name, func(t *testing.T) {
			gateway := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				if r.URL.Path != "/auth/v1/sting/stream" || r.Header.Get("Authorization") != "Bearer isolated-model-only-capability" {
					t.Errorf("private model bridge request identity/path mismatch")
				}
				w.Header().Set("Content-Type", "application/x-ndjson")
				w.Header().Set("X-Sting-Provider", "actual-provider")
				w.Header().Set("X-Sting-Account", "selected-account")
				// Accepted-header snapshots are not authoritative final totals.
				w.Header().Set("X-Sting-Upstream-Attempts", `{"generation":99,"transport":0,"control":0,"failed":0}`)
				io.WriteString(w, fixture.frame)
			}))
			defer gateway.Close()
			values := map[string]string{"STING_AUTH_GATEWAY_URL": gateway.URL + "/auth", "STING_AUTH_GATEWAY_TOKEN": "isolated-model-only-capability"}
			resolver := auth.NewResolverEnv(func(key string) string { return values[key] })
			defer resolver.Close()
			proxy := New(resolver, Options{})
			server := httptest.NewServer(proxy)
			defer server.Close()
			response := post(t, server.URL+"/v1/sting/stream", `{"model":"actual-provider/model","messages":[],"stream":true}`)
			body, err := io.ReadAll(response.Body)
			response.Body.Close()
			if err != nil || response.StatusCode != 200 || string(body) != fixture.frame {
				t.Fatalf("normalized body changed: status=%d err=%v body=%s", response.StatusCode, err, body)
			}
			records := proxy.Requests(0)
			if len(records) != 1 {
				t.Fatalf("request log count %d", len(records))
			}
			got := records[0].UpstreamAttempts
			if (got == nil) != (fixture.want == nil) || got != nil && *got != *fixture.want {
				t.Fatalf("terminal accounting replaced/fabricated: got=%+v want=%+v", got, fixture.want)
			}
			encoded, err := json.Marshal(records[0])
			if err != nil || bytes.Contains(encoded, []byte(`"upstream_attempts"`)) != (fixture.want != nil) {
				t.Fatalf("request log accounting presence changed: %s %v", encoded, err)
			}
		})
	}
}
