package proxy

import (
	"bufio"
	"context"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"github.com/lambda-run/Sting/auth"
	"github.com/lambda-run/Sting/llm"
)

func isolate(t *testing.T) string {
	t.Helper()
	home := t.TempDir()
	t.Setenv("HOME", home)
	for _, k := range []string{"XDG_CONFIG_HOME", "CLAUDE_CONFIG_DIR", "CODEX_HOME", "ANTHROPIC_API_KEY", "STING_ANTHROPIC_API_KEY",
		"OPENAI_API_KEY", "STING_OPENAI_API_KEY", "STING_ANTHROPIC_BASE_URL", "STING_OPENAI_BASE_URL", "STING_CODEX_BASE_URL",
		"STING_ANTHROPIC_TOKEN_URL", "STING_OPENAI_TOKEN_URL"} {
		t.Setenv(k, "")
	}
	return home
}

// twoAccounts writes two unexpired Anthropic OAuth accounts to the store.
func twoAccounts(t *testing.T, home string) {
	exp := time.Now().Add(time.Hour).UnixMilli()
	p := filepath.Join(home, ".config", "sting", "auth.json")
	os.MkdirAll(filepath.Dir(p), 0o700)
	os.WriteFile(p, []byte(fmt.Sprintf(`{"anthropic":[{"kind":"oauth","access":"tok-A","refresh":"r","expires":%d},{"kind":"oauth","access":"tok-B","refresh":"r","expires":%d}]}`, exp, exp)), 0o600)
}

const anthropicSSE = "event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":10,\"cache_read_input_tokens\":4,\"output_tokens\":1}}}\n\n" +
	"event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"hi\"}}\n\n" +
	"event: message_delta\ndata: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"},\"usage\":{\"output_tokens\":7}}\n\n" +
	"event: message_stop\ndata: {\"type\":\"message_stop\"}\n\n"

func start(t *testing.T, opt Options) (*Server, *httptest.Server) {
	s := New(auth.NewResolver(), opt)
	hs := httptest.NewServer(s)
	t.Cleanup(hs.Close)
	return s, hs
}

func post(t *testing.T, url, body string, hdr ...string) *http.Response {
	req, _ := http.NewRequest("POST", url, strings.NewReader(body))
	req.Header.Set("Content-Type", "application/json")
	for i := 0; i+1 < len(hdr); i += 2 {
		req.Header.Set(hdr[i], hdr[i+1])
	}
	resp, err := http.DefaultClient.Do(req)
	if err != nil {
		t.Fatal(err)
	}
	return resp
}

func TestRoundRobinIdentityAndUsage(t *testing.T) {
	home := isolate(t)
	twoAccounts(t, home)
	var mu sync.Mutex
	var seen []string
	var bodies []map[string]json.RawMessage
	up := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		b, _ := io.ReadAll(r.Body)
		var m map[string]json.RawMessage
		json.Unmarshal(b, &m)
		mu.Lock()
		seen = append(seen, r.Header.Get("Authorization")+"|"+r.Header.Get("x-api-key")+"|"+r.Header.Get("anthropic-beta"))
		bodies = append(bodies, m)
		mu.Unlock()
		w.Header().Set("Content-Type", "text/event-stream")
		io.WriteString(w, anthropicSSE)
	}))
	defer up.Close()
	t.Setenv("STING_ANTHROPIC_BASE_URL", up.URL)
	s, hs := start(t, Options{})
	for range 4 {
		resp := post(t, hs.URL+"/v1/messages", `{"model":"m","max_tokens":5,"stream":true,"system":"be brief","messages":[]}`, "x-api-key", "client-key-must-not-leak", "anthropic-beta", "files-api-2025-04-14")
		b, _ := io.ReadAll(resp.Body)
		resp.Body.Close()
		if resp.StatusCode != 200 || string(b) != anthropicSSE {
			t.Fatalf("status %d body %q", resp.StatusCode, b)
		}
	}
	want := "Bearer tok-A||" + llm.OAuthBetas + ",files-api-2025-04-14"
	if seen[0] != want || seen[1] != strings.Replace(want, "tok-A", "tok-B", 1) || seen[2] != want {
		t.Fatalf("upstream auth %q", seen)
	}
	var sys []map[string]string
	json.Unmarshal(bodies[0]["system"], &sys)
	if len(sys) != 2 || sys[0]["text"] != llm.ClaudeCodeIdentity || sys[1]["text"] != "be brief" {
		t.Fatalf("system %s", bodies[0]["system"])
	}
	u := s.Usage()
	if len(u) != 2 || u[0].Requests != 2 || u[0].InputTokens != 20 || u[0].OutputTokens != 14 || u[0].CacheRead != 8 || u[1].Requests != 2 {
		t.Fatalf("usage %+v", u)
	}
	resp, _ := http.Get(hs.URL + "/v1/usage")
	b, _ := io.ReadAll(resp.Body)
	if !strings.Contains(string(b), `"account":"sting#0"`) || strings.Contains(string(b), "tok-A") {
		t.Fatalf("usage endpoint %s", b)
	}
}

func TestRateLimitFailoverAndBackoff(t *testing.T) {
	home := isolate(t)
	twoAccounts(t, home)
	var calls atomic.Int32
	up := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		calls.Add(1)
		if r.Header.Get("Authorization") == "Bearer tok-A" {
			w.Header().Set("retry-after", "120")
			w.WriteHeader(429)
			io.WriteString(w, `{"type":"error","error":{"type":"rate_limit_error","message":"slow"}}`)
			return
		}
		w.Header().Set("Content-Type", "text/event-stream")
		io.WriteString(w, anthropicSSE)
	}))
	defer up.Close()
	t.Setenv("STING_ANTHROPIC_BASE_URL", up.URL)
	s, hs := start(t, Options{})
	for range 3 {
		resp := post(t, hs.URL+"/v1/messages", `{"model":"m","max_tokens":5,"stream":true,"messages":[]}`)
		io.Copy(io.Discard, resp.Body)
		resp.Body.Close()
		if resp.StatusCode != 200 || resp.Header.Get("X-Sting-Account") != "sting#1" {
			t.Fatalf("status %d account %s", resp.StatusCode, resp.Header.Get("X-Sting-Account"))
		}
	}
	// A is tried once, then skipped while backing off.
	if calls.Load() != 4 {
		t.Fatalf("upstream calls %d", calls.Load())
	}
	u := s.Usage()
	if u[0].RateLimited != 1 || u[0].BackoffMS < 100_000 || u[1].Requests != 3 {
		t.Fatalf("usage %+v", u)
	}
	// With B also limited, the client gets a 429 with Retry-After.
	up.Config.Handler = http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("retry-after", "60")
		w.WriteHeader(429)
	})
	resp := post(t, hs.URL+"/v1/messages", `{"model":"m","max_tokens":5,"stream":true,"messages":[]}`)
	resp.Body.Close()
	if resp.StatusCode != 429 {
		t.Fatalf("status %d", resp.StatusCode)
	}
	resp = post(t, hs.URL+"/v1/messages", `{"model":"m","max_tokens":5,"stream":true,"messages":[]}`)
	resp.Body.Close()
	if resp.StatusCode != 429 || resp.Header.Get("Retry-After") == "" {
		t.Fatalf("status %d retry-after %q", resp.StatusCode, resp.Header.Get("Retry-After"))
	}
}

func TestUnbufferedStreaming(t *testing.T) {
	isolate(t)
	t.Setenv("ANTHROPIC_API_KEY", "sk-key")
	proceed := make(chan struct{})
	up := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Header.Get("x-api-key") != "sk-key" || r.Header.Get("Authorization") != "" {
			w.WriteHeader(500)
			return
		}
		w.Header().Set("Content-Type", "text/event-stream")
		io.WriteString(w, "event: ping\ndata: {\"type\":\"ping\"}\n\n")
		w.(http.Flusher).Flush()
		<-proceed // the rest only after the client saw the first event
		io.WriteString(w, anthropicSSE)
	}))
	defer up.Close()
	t.Setenv("STING_ANTHROPIC_BASE_URL", up.URL)
	_, hs := start(t, Options{})
	resp := post(t, hs.URL+"/v1/messages", `{"model":"m","max_tokens":5,"stream":true,"messages":[]}`)
	defer resp.Body.Close()
	br := bufio.NewReader(resp.Body)
	got := make(chan string, 1)
	go func() {
		line, _ := br.ReadString('\n')
		got <- line
	}()
	select {
	case line := <-got:
		if line != "event: ping\n" {
			t.Fatalf("first line %q", line)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("first event was buffered")
	}
	close(proceed)
	rest, _ := io.ReadAll(br)
	if !strings.HasSuffix(string(rest), anthropicSSE) {
		t.Fatalf("rest %q", rest)
	}
}

func TestPerAccountConcurrency(t *testing.T) {
	isolate(t)
	t.Setenv("ANTHROPIC_API_KEY", "sk-key")
	var active, peak atomic.Int32
	up := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		n := active.Add(1)
		for {
			p := peak.Load()
			if n <= p || peak.CompareAndSwap(p, n) {
				break
			}
		}
		time.Sleep(50 * time.Millisecond)
		active.Add(-1)
		w.Header().Set("Content-Type", "text/event-stream")
		io.WriteString(w, anthropicSSE)
	}))
	defer up.Close()
	t.Setenv("STING_ANTHROPIC_BASE_URL", up.URL)
	s, hs := start(t, Options{PerAccount: 2})
	var wg sync.WaitGroup
	for range 6 {
		wg.Add(1)
		go func() {
			defer wg.Done()
			resp := post(t, hs.URL+"/v1/messages", `{"model":"m","max_tokens":5,"stream":true,"messages":[]}`)
			io.Copy(io.Discard, resp.Body)
			resp.Body.Close()
		}()
	}
	wg.Wait()
	if peak.Load() != 2 {
		t.Fatalf("peak upstream concurrency %d, want 2", peak.Load())
	}
	if s.Usage()[0].Requests != 6 || s.Usage()[0].OutputTokens != 42 {
		t.Fatalf("usage %+v", s.Usage())
	}
}

func TestProxyTokenAndCodexRewrite(t *testing.T) {
	home := isolate(t)
	os.MkdirAll(filepath.Join(home, ".codex"), 0o700)
	os.WriteFile(filepath.Join(home, ".codex", "auth.json"), []byte(`{"tokens":{"access_token":"not-a-jwt","refresh_token":"r","account_id":"acct"}}`), 0o600)
	var body map[string]any
	var hdr http.Header
	up := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		b, _ := io.ReadAll(r.Body)
		json.Unmarshal(b, &body)
		hdr = r.Header
		w.Header().Set("Content-Type", "text/event-stream")
		io.WriteString(w, "event: response.completed\ndata: {\"type\":\"response.completed\",\"response\":{\"usage\":{\"input_tokens\":9,\"output_tokens\":2,\"input_tokens_details\":{\"cached_tokens\":4}}}}\n\n")
	}))
	defer up.Close()
	t.Setenv("STING_CODEX_BASE_URL", up.URL+"/backend-api/codex")
	s, hs := start(t, Options{Token: "proxy-secret"})
	resp := post(t, hs.URL+"/v1/responses", `{"model":"gpt-5.5","stream":true,"input":"hi"}`)
	resp.Body.Close()
	if resp.StatusCode != 401 {
		t.Fatalf("no token: %d", resp.StatusCode)
	}
	resp = post(t, hs.URL+"/v1/responses", `{"model":"gpt-5.5","stream":true,"input":"hi","max_output_tokens":9,"temperature":1}`, "Authorization", "Bearer proxy-secret")
	io.Copy(io.Discard, resp.Body)
	resp.Body.Close()
	if resp.StatusCode != 200 {
		t.Fatalf("status %d", resp.StatusCode)
	}
	_, hasMax := body["max_output_tokens"]
	_, hasTemp := body["temperature"]
	if hasMax || hasTemp || body["store"] != false || body["instructions"] == nil {
		t.Fatalf("body %v", body)
	}
	in, _ := body["input"].([]any)
	if len(in) != 1 || in[0].(map[string]any)["content"] != "hi" {
		t.Fatalf("input %v", body["input"])
	}
	if hdr.Get("Authorization") != "Bearer not-a-jwt" || hdr.Get("Chatgpt-Account-Id") != "acct" {
		t.Fatalf("headers %v", hdr)
	}
	u := s.Usage()
	if u[0].InputTokens != 5 || u[0].CacheRead != 4 || u[0].OutputTokens != 2 {
		t.Fatalf("usage %+v", u)
	}
	resp = post(t, hs.URL+"/v1/responses", `{"model":"gpt-5.5","input":"hi"}`, "x-api-key", "proxy-secret")
	resp.Body.Close()
	if resp.StatusCode != 400 {
		t.Fatalf("non-stream to codex: %d", resp.StatusCode)
	}
}

func TestServeRequiresTokenOffLoopback(t *testing.T) {
	isolate(t)
	s := New(auth.NewResolver(), Options{})
	err := Serve(context.Background(), "0.0.0.0:0", s)
	if err == nil || !strings.Contains(err.Error(), "--token") {
		t.Fatalf("err %v", err)
	}
	if !IsLoopback("127.0.0.1:1") || !IsLoopback("[::1]:1") || IsLoopback(":8787") {
		t.Fatal("IsLoopback")
	}
}

func TestUsageMeterSplitLines(t *testing.T) {
	m := &usageMeter{provider: auth.Anthropic}
	for i := range len(anthropicSSE) {
		m.Write([]byte{anthropicSSE[i]})
	}
	m.finish()
	if m.in != 10 || m.out != 7 || m.cacheRead != 4 {
		t.Fatalf("%+v", m)
	}
	j := &usageMeter{provider: auth.Anthropic}
	j.Write([]byte(`{"id":"x","usage":{"input_tokens":3,"output_tokens":2}}`))
	j.finish()
	if j.in != 3 || j.out != 2 {
		t.Fatalf("non-stream %+v", j)
	}
}
