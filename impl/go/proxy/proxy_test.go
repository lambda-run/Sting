package proxy

import (
	"bufio"
	"context"
	"encoding/base64"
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
	"github.com/lambda-run/Sting/types"
)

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

func codexAccessFixture() string {
	claims := fmt.Sprintf(`{"exp":%d,"https://api.openai.com/auth":{"chatgpt_account_id":"acct"}}`, time.Now().Add(time.Hour).Unix())
	return "eyJhbGciOiJub25lIn0." + base64.RawURLEncoding.EncodeToString([]byte(claims)) + ".c2ln"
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
	t.Cleanup(func() { s.auth.Close() })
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
	s, hs := start(t, Options{Bases: llm.Bases{Anthropic: up.URL}})
	for range 4 {
		resp := post(t, hs.URL+"/v1/messages", `{"model":"m","max_tokens":5,"stream":true,"system":"be brief","messages":[]}`, "x-api-key", "client-key-must-not-leak", "anthropic-beta", "files-api-2025-04-14")
		b, _ := io.ReadAll(resp.Body)
		resp.Body.Close()
		if resp.StatusCode != 200 || string(b) != anthropicSSE {
			t.Fatalf("status %d body %q", resp.StatusCode, b)
		}
	}
	if len(seen) != 4 {
		t.Fatalf("upstream request count %d", len(seen))
	}
	for i, observed := range seen {
		fields := strings.Split(observed, "|")
		token := "tok-A"
		if i%2 != 0 {
			token = "tok-B"
		}
		if len(fields) != 3 || fields[0] != "Bearer "+token || fields[1] != "" {
			t.Fatalf("upstream credential isolation/rotation %q", seen)
		}
		for _, beta := range strings.Split(llm.OAuthBetas+",files-api-2025-04-14", ",") {
			if !strings.Contains(","+fields[2]+",", ","+beta+",") {
				t.Fatalf("required upstream beta %q missing", beta)
			}
		}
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
	s, hs := start(t, Options{Bases: llm.Bases{Anthropic: up.URL}})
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
	if u[0].Errors != 1 || u[0].Requests != 1 || u[1].Requests != 3 || u[1].Errors != 0 {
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
	_, hs := start(t, Options{Bases: llm.Bases{Anthropic: up.URL}})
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
	s, hs := start(t, Options{Bases: llm.Bases{Anthropic: up.URL}, PerAccount: 2})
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
	access := codexAccessFixture()
	os.WriteFile(filepath.Join(home, ".codex", "auth.json"), []byte(`{"tokens":{"access_token":"`+access+`","refresh_token":"r","account_id":"acct"}}`), 0o600)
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
	s, hs := start(t, Options{Token: "proxy-secret", Bases: llm.Bases{Codex: up.URL + "/backend-api/codex"}})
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
	if hdr.Get("Authorization") != "Bearer "+access || hdr.Get("Chatgpt-Account-Id") != "acct" {
		t.Fatalf("headers %v", hdr)
	}
	u := s.Usage()
	if u[0].InputTokens != 5 || u[0].CacheRead != 4 || u[0].OutputTokens != 2 {
		t.Fatalf("usage %+v", u)
	}
}

// codexEvents is a Codex backend stream: two output items finishing out of
// order, then response.completed whose output is empty.
const codexEvents = "event: response.created\ndata: {\"type\":\"response.created\",\"response\":{\"id\":\"resp_1\",\"status\":\"in_progress\"}}\n\n" +
	"event: response.output_item.done\ndata: {\"type\":\"response.output_item.done\",\"output_index\":1,\"item\":{\"id\":\"msg_1\",\"type\":\"message\",\"role\":\"assistant\",\"content\":[{\"type\":\"output_text\",\"text\":\"Hi\"}]}}\n\n" +
	"event: response.output_item.done\ndata: {\"type\":\"response.output_item.done\",\"output_index\":0,\"item\":{\"id\":\"rs_1\",\"type\":\"reasoning\",\"summary\":[]}}\n\n" +
	"event: response.completed\ndata: {\"type\":\"response.completed\",\"response\":{\"id\":\"resp_1\",\"object\":\"response\",\"status\":\"completed\",\"output\":[],\"model\":\"gpt-5.5\",\"usage\":{\"input_tokens\":9,\"output_tokens\":2,\"input_tokens_details\":{\"cached_tokens\":4}}}}\n\n"

func TestCodexNonStreamAssembly(t *testing.T) {
	home := isolate(t)
	os.MkdirAll(filepath.Join(home, ".codex"), 0o700)
	access := codexAccessFixture()
	os.WriteFile(filepath.Join(home, ".codex", "auth.json"), []byte(`{"tokens":{"access_token":"`+access+`","refresh_token":"r","account_id":"acct"}}`), 0o600)
	events := codexEvents
	var upstream map[string]any
	var accept string
	up := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		b, _ := io.ReadAll(r.Body)
		json.Unmarshal(b, &upstream)
		accept = r.Header.Get("Accept")
		w.Header().Set("Content-Type", "text/event-stream")
		io.WriteString(w, events)
	}))
	defer up.Close()
	s, hs := start(t, Options{Bases: llm.Bases{Codex: up.URL}})
	resp := post(t, hs.URL+"/v1/responses", `{"model":"gpt-5.5","input":[{"role":"user","content":"hi"}]}`, "Accept", "application/json")
	b, _ := io.ReadAll(resp.Body)
	resp.Body.Close()
	var assembled struct {
		ID     string `json:"id"`
		Object string `json:"object"`
		Status string `json:"status"`
		Model  string `json:"model"`
		Output []struct {
			ID      string `json:"id"`
			Content []struct {
				Text string `json:"text"`
			} `json:"content"`
		} `json:"output"`
	}
	err := json.Unmarshal(b, &assembled)
	if resp.StatusCode != 200 || err != nil || resp.Header.Get("Content-Type") != "application/json" ||
		assembled.ID != "resp_1" || assembled.Object != "response" || assembled.Status != "completed" ||
		assembled.Model != "gpt-5.5" || len(assembled.Output) != 2 {
		t.Fatalf("status %d type %q terminal response %s error %v", resp.StatusCode, resp.Header.Get("Content-Type"), b, err)
	}
	if assembled.Output[0].ID != "rs_1" || assembled.Output[1].ID != "msg_1" ||
		len(assembled.Output[1].Content) != 1 || assembled.Output[1].Content[0].Text != "Hi" {
		t.Fatalf("terminal-only output content/order lost: %s", b)
	}
	if upstream["stream"] != true || accept != "text/event-stream" {
		t.Fatalf("upstream body %v accept %q", upstream, accept)
	}
	u := s.Usage()[0]
	if u.InputTokens != 5 || u.CacheRead != 4 || u.OutputTokens != 2 || u.Errors != 0 {
		t.Fatalf("usage %+v", u)
	}
	waitRequests(t, s, 1)
	reqs := s.Requests(0)
	if len(reqs) != 1 || reqs[0].Stream || reqs[0].Status != 200 || reqs[0].InputTokens != 5 || reqs[0].Model != "gpt-5.5" {
		t.Fatalf("log %+v", reqs)
	}

	events = "event: response.completed\ndata: {\"type\":\"response.completed\",\"response\":{\"id\":\"terminal-only\",\"object\":\"response\",\"status\":\"completed\",\"model\":\"gpt-5.5\",\"output\":[{\"id\":\"terminal-message\",\"type\":\"message\",\"content\":[{\"type\":\"output_text\",\"text\":\"terminal content survives\"}]}],\"usage\":{\"input_tokens\":9,\"output_tokens\":2,\"input_tokens_details\":{\"cached_tokens\":4}}}}\n\n"
	resp = post(t, hs.URL+"/v1/responses", `{"model":"gpt-5.5","input":[]}`)
	b, _ = io.ReadAll(resp.Body)
	resp.Body.Close()
	var terminalOnly struct {
		Output []struct {
			ID      string `json:"id"`
			Content []struct {
				Text string `json:"text"`
			} `json:"content"`
		} `json:"output"`
	}
	err = json.Unmarshal(b, &terminalOnly)
	if resp.StatusCode != 200 || err != nil || resp.Header.Get("X-Sting-Provider") != "openai-codex" ||
		len(terminalOnly.Output) != 1 || terminalOnly.Output[0].ID != "terminal-message" ||
		len(terminalOnly.Output[0].Content) != 1 || terminalOnly.Output[0].Content[0].Text != "terminal content survives" {
		t.Fatalf("terminal output without item events lost: status %d body %s error %v", resp.StatusCode, b, err)
	}
	u = s.Usage()[0]
	if u.Provider != "openai-codex" || u.Requests != 2 || u.InputTokens != 10 || u.OutputTokens != 4 || u.CacheRead != 8 {
		t.Fatalf("terminal-only response account/usage %+v", u)
	}

	for name, ev := range map[string]string{
		"failed":   "event: response.failed\ndata: {\"type\":\"response.failed\",\"response\":{\"status\":\"failed\",\"error\":{\"code\":\"server_error\",\"message\":\"boom\"}}}\n\n",
		"error":    "event: error\ndata: {\"type\":\"error\",\"code\":\"rate_limit_exceeded\",\"message\":\"slow\"}\n\n",
		"truncate": "event: response.created\ndata: {\"type\":\"response.created\",\"response\":{}}\n\n",
	} {
		events = ev
		resp = post(t, hs.URL+"/v1/responses", `{"model":"gpt-5.5","input":[]}`)
		b, _ = io.ReadAll(resp.Body)
		resp.Body.Close()
		var e struct {
			Error map[string]string `json:"error"`
		}
		json.Unmarshal(b, &e)
		if resp.StatusCode != 502 || e.Error["message"] == "" {
			t.Fatalf("%s: status %d body %s", name, resp.StatusCode, b)
		}
	}
}

func TestNonStreamingForwardCountsJSONUsage(t *testing.T) {
	isolate(t)
	t.Setenv("ANTHROPIC_API_KEY", "sk-key")
	const msg = `{"id":"msg_1","type":"message","content":[{"type":"text","text":"hi"}],"usage":{"input_tokens":11,"cache_read_input_tokens":2,"cache_creation_input_tokens":3,"output_tokens":5}}`
	up := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		io.WriteString(w, msg)
	}))
	defer up.Close()
	s, hs := start(t, Options{Bases: llm.Bases{Anthropic: up.URL}})
	resp := post(t, hs.URL+"/v1/messages", `{"model":"claude-x","max_tokens":5,"messages":[]}`)
	b, _ := io.ReadAll(resp.Body)
	resp.Body.Close()
	if resp.StatusCode != 200 || string(b) != msg {
		t.Fatalf("status %d body %s", resp.StatusCode, b)
	}
	u := s.Usage()[0]
	if u.InputTokens != 11 || u.OutputTokens != 5 || u.CacheRead != 2 || u.CacheWrite != 3 {
		t.Fatalf("usage %+v", u)
	}
}

// waitRequests waits until the request log holds n entries. A handler logs
// its request after the response is complete, which a client can observe
// (end of a stream, or a closed body) slightly before the handler returns;
// the log is in completion order (spec/protocol.md section 7).
func waitRequests(t *testing.T, s *Server, n int) {
	t.Helper()
	deadline := time.Now().Add(5 * time.Second)
	for len(s.Requests(0)) < n {
		if time.Now().After(deadline) {
			t.Fatalf("request log has %d entries, want %d", len(s.Requests(0)), n)
		}
		time.Sleep(time.Millisecond)
	}
}

func TestUsageAndRequestsJSON(t *testing.T) {
	isolate(t)
	t.Setenv("ANTHROPIC_API_KEY", "sk-key")
	status := 200
	up := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if status != 200 {
			w.WriteHeader(status)
			io.WriteString(w, `{"type":"error","error":{"type":"invalid_request_error","message":"bad"}}`)
			return
		}
		w.Header().Set("Content-Type", "text/event-stream")
		io.WriteString(w, anthropicSSE)
	}))
	defer up.Close()
	s, hs := start(t, Options{Bases: llm.Bases{Anthropic: up.URL}})
	before := time.Now().UnixNano()
	resp := post(t, hs.URL+"/v1/messages?beta=true", `{"model":"claude-x","max_tokens":5,"stream":true,"messages":[]}`)
	io.Copy(io.Discard, resp.Body)
	resp.Body.Close()
	waitRequests(t, s, 1)
	status = 400
	resp = post(t, hs.URL+"/v1/messages", `{"model":"claude-y","max_tokens":5,"messages":[]}`)
	resp.Body.Close()
	waitRequests(t, s, 2)
	resp = post(t, hs.URL+"/v1/messages", `not json`)
	resp.Body.Close()
	waitRequests(t, s, 3)

	get := func(path string) string {
		resp, err := http.Get(hs.URL + path)
		if err != nil {
			t.Fatal(err)
		}
		defer resp.Body.Close()
		b, _ := io.ReadAll(resp.Body)
		return string(b)
	}
	got := get("/v1/usage")
	if got != `{"accounts":[{"provider":"anthropic","account":"env:ANTHROPIC_API_KEY","account_id":"","requests":2,"errors":1,"input_tokens":10,"output_tokens":7,"cache_read_tokens":4,"cache_write_tokens":0}]}` {
		t.Fatalf("usage %s", got)
	}
	var all struct {
		Requests []map[string]json.RawMessage `json:"requests"`
	}
	raw := get("/v1/requests")
	json.Unmarshal([]byte(raw), &all)
	if len(all.Requests) != 3 || !strings.HasPrefix(raw, `{"requests":[{"seq":1,"start_ns":`) {
		t.Fatalf("requests %s", raw)
	}
	keys := `"seq","start_ns","end_ns","first_byte_ns","provider","account","model","path","stream","status","input_tokens","output_tokens","cache_read_tokens","cache_write_tokens"`
	for _, k := range strings.Split(keys, ",") {
		if !strings.Contains(raw, k+":") {
			t.Fatalf("missing %s in %s", k, raw)
		}
	}
	r := s.Requests(0)
	first := r[0]
	if first.StartNS < before || first.FirstByteNS < first.StartNS || first.EndNS < first.FirstByteNS || first.Path != "/v1/messages" ||
		!first.Stream || first.Status != 200 || first.Model != "claude-x" || first.InputTokens != 10 || first.OutputTokens != 7 || first.Account != "env:ANTHROPIC_API_KEY" {
		t.Fatalf("first %+v", first)
	}
	if r[1].Status != 400 || r[1].Stream || r[1].Model != "claude-y" || r[2].Status != 400 || r[2].Account != "" || r[2].Seq != 3 {
		t.Fatalf("rest %+v", r[1:])
	}
	raw = get("/v1/requests?since=2")
	if !strings.HasPrefix(raw, `{"requests":[{"seq":3,`) || strings.Count(raw, `"seq"`) != 1 {
		t.Fatalf("since %s", raw)
	}
	if get("/v1/requests?since=3") != `{"requests":[]}` {
		t.Fatal("since=last should be empty")
	}
}

func TestRingKeepsLatest(t *testing.T) {
	r := ring{max: 3}
	for range 5 {
		r.add(RequestLog{})
	}
	got := r.since(0)
	if len(got) != 3 || got[0].Seq != 3 || got[2].Seq != 5 || len(r.since(4)) != 1 || len(r.since(5)) != 0 {
		t.Fatalf("%+v", got)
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
	m := &usageMeter{provider: auth.Anthropic, sse: true}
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

// Sting routed through its own proxy: the client holds only a placeholder
// key; the proxy swaps in its subscription credentials (spec section 7).
func TestStingThroughProxy(t *testing.T) {
	home := isolate(t)
	exp := time.Now().Add(time.Hour).UnixMilli()
	os.MkdirAll(filepath.Join(home, ".claude"), 0o700)
	os.WriteFile(filepath.Join(home, ".claude", ".credentials.json"), []byte(fmt.Sprintf(`{"claudeAiOauth":{"accessToken":"sk-ant-oat-real","refreshToken":"r","expiresAt":%d}}`, exp)), 0o600)
	os.MkdirAll(filepath.Join(home, ".codex"), 0o700)
	access := codexAccessFixture()
	os.WriteFile(filepath.Join(home, ".codex", "auth.json"), []byte(`{"tokens":{"access_token":"`+access+`","refresh_token":"r","account_id":"acct"}}`), 0o600)
	type seen struct {
		path string
		hdr  http.Header
		body map[string]any
	}
	got := make(chan seen, 2)
	up := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		b, _ := io.ReadAll(r.Body)
		var m map[string]any
		json.Unmarshal(b, &m)
		got <- seen{r.URL.Path, r.Header, m}
		w.Header().Set("Content-Type", "text/event-stream")
		if strings.HasSuffix(r.URL.Path, "/messages") {
			io.WriteString(w, anthropicSSE)
			return
		}
		io.WriteString(w, codexEvents)
	}))
	defer up.Close()
	// The proxy process sees the machine's logins and no API keys.
	proxyEnv := map[string]string{"HOME": home, "STING_AUTH_HELPER": os.Getenv("STING_AUTH_HELPER"), "STING_AUTH_STORE": filepath.Join(home, "proxy-auth.db")}
	s := New(auth.NewResolverEnv(func(k string) string { return proxyEnv[k] }), Options{Bases: llm.Bases{Anthropic: up.URL, Codex: up.URL + "/codex"}})
	defer s.auth.Close()
	hs := httptest.NewServer(s)
	defer hs.Close()

	// The Sting client sees only the proxy and placeholder keys.
	clientEnv := map[string]string{"HOME": t.TempDir(), "STING_ANTHROPIC_API_KEY": "placeholder", "STING_OPENAI_API_KEY": "placeholder"}
	c := llm.NewClient(auth.NewResolverEnv(func(k string) string { return clientEnv[k] }), llm.Bases{Anthropic: hs.URL, OpenAI: hs.URL})
	msgs := []types.Message{{Role: types.RoleUser, Parts: []types.Part{{Type: types.PartText, Text: "hi"}}}}
	turn, err := c.Stream(context.Background(), types.ModelRequest{Model: "anthropic/claude-x", System: "agent prompt", MaxTokens: 50, Messages: msgs}, nil)
	if err != nil || turn.Done.Usage.OutputTokens != 7 || turn.Done.Stop != "end_turn" {
		t.Fatalf("anthropic: %+v %v", turn.Done, err)
	}
	a := <-got
	sys, _ := a.body["system"].([]any)
	if a.hdr.Get("Authorization") != "Bearer sk-ant-oat-real" || a.hdr.Get("x-api-key") != "" || len(sys) != 2 ||
		sys[0].(map[string]any)["text"] != llm.ClaudeCodeIdentity || sys[1].(map[string]any)["text"] != "agent prompt" {
		t.Fatalf("anthropic upstream %v %v", a.hdr, a.body["system"])
	}
	waitRequests(t, s, 1)
	turn, err = c.Stream(context.Background(), types.ModelRequest{Model: "openai/gpt-5.5", System: "agent prompt", MaxTokens: 50, Messages: msgs}, nil)
	if err != nil || turn.Done.Usage.OutputTokens != 2 || turn.Done.Usage.InputTokens != 5 {
		t.Fatalf("openai: %+v %v", turn.Done, err)
	}
	o := <-got
	_, hasMax := o.body["max_output_tokens"]
	if o.path != "/codex/responses" || o.hdr.Get("Authorization") != "Bearer "+access || o.hdr.Get("Chatgpt-Account-Id") != "acct" || hasMax || o.body["store"] != false {
		t.Fatalf("openai upstream %s %v %v", o.path, o.hdr, o.body)
	}
	waitRequests(t, s, 2)
	reqs := s.Requests(0)
	if len(reqs) != 2 || reqs[0].Account != "claude-code" || reqs[1].Account != "codex" || !reqs[0].Stream || reqs[1].OutputTokens != 2 {
		t.Fatalf("log %+v", reqs)
	}
}

func TestUpstreamDeadlines(t *testing.T) {
	isolate(t)
	t.Setenv("ANTHROPIC_API_KEY", "sk-key")
	delay := make(chan time.Duration, 1)
	up := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		// net/http notices a closed connection only once the body is read.
		io.ReadAll(r.Body)
		select {
		case <-time.After(<-delay):
		case <-r.Context().Done():
			return
		}
		w.Header().Set("Content-Type", "application/json")
		io.WriteString(w, `{"id":"m","usage":{"input_tokens":1,"output_tokens":2}}`)
	}))
	defer up.Close()
	// Scaled down: headers may take far longer than the streaming header
	// deadline when the request is not streamed (the 30 s bug).
	s, hs := start(t, Options{Bases: llm.Bases{Anthropic: up.URL}, StreamHeaderTimeout: 200 * time.Millisecond, NonStreamTimeout: 3 * time.Second})
	delay <- time.Second
	resp := post(t, hs.URL+"/v1/messages", `{"model":"m","max_tokens":8192,"messages":[]}`)
	b, _ := io.ReadAll(resp.Body)
	resp.Body.Close()
	if resp.StatusCode != 200 || !strings.Contains(string(b), `"output_tokens":2`) {
		t.Fatalf("slow non-stream: %d %s", resp.StatusCode, b)
	}
	// A streamed request whose headers do not arrive in time fails fast.
	delay <- time.Second
	start := time.Now()
	resp = post(t, hs.URL+"/v1/messages", `{"model":"m","max_tokens":5,"stream":true,"messages":[]}`)
	b, _ = io.ReadAll(resp.Body)
	resp.Body.Close()
	if resp.StatusCode != 504 || time.Since(start) > 900*time.Millisecond || !strings.Contains(string(b), "200ms") {
		t.Fatalf("silent stream: %d after %v: %s", resp.StatusCode, time.Since(start), b)
	}
	// The non-stream ceiling still applies.
	delay <- 10 * time.Second
	resp = post(t, hs.URL+"/v1/messages", `{"model":"m","max_tokens":5,"messages":[]}`)
	resp.Body.Close()
	if resp.StatusCode != 504 {
		t.Fatalf("ceiling: %d", resp.StatusCode)
	}
	r := s.Requests(0)
	if r[0].Status != 200 || r[1].Status != 504 || r[2].Status != 504 || r[0].OutputTokens != 2 {
		t.Fatalf("log %+v", r)
	}
}

func TestClientDisconnectCancelsUpstream(t *testing.T) {
	isolate(t)
	t.Setenv("ANTHROPIC_API_KEY", "sk-key")
	gone := make(chan struct{})
	arrived := make(chan struct{})
	up := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		io.ReadAll(r.Body) // lets net/http detect the closed connection
		close(arrived)
		<-r.Context().Done() // never answers on its own
		close(gone)
	}))
	defer up.Close()
	_, hs := start(t, Options{Bases: llm.Bases{Anthropic: up.URL}})
	ctx, cancel := context.WithCancel(context.Background())
	req, _ := http.NewRequestWithContext(ctx, "POST", hs.URL+"/v1/messages", strings.NewReader(`{"model":"m","max_tokens":5,"messages":[]}`))
	errc := make(chan error, 1)
	go func() {
		_, err := http.DefaultClient.Do(req)
		errc <- err
	}()
	<-arrived
	cancel()
	<-errc
	select {
	case <-gone:
	case <-time.After(3 * time.Second):
		t.Fatal("upstream request still open after the client disconnected")
	}
}

func TestUsageLineBoundAndFragmentRecovery(t *testing.T) {
	prefix := `data: {"type":"message_delta","usage":{"output_tokens":999},"padding":"`
	suffix := `"}`
	atLimit := prefix + strings.Repeat("x", maxUsageLine-len(prefix)-len(suffix)) + suffix
	m := usageMeter{provider: auth.Anthropic, sse: true}
	m.Write([]byte(atLimit + "\n"))
	if m.out != 999 {
		t.Fatalf("line at bound rejected: output=%d", m.out)
	}

	oversized := []byte(atLimit + " \n")
	for _, cut := range []int{0, 1, maxUsageLine - 1, len(oversized) - 1} {
		t.Run(fmt.Sprintf("cut-%d", cut), func(t *testing.T) {
			m := usageMeter{provider: auth.Anthropic, sse: true}
			m.Write(oversized[:cut])
			m.Write(oversized[cut:])
			if m.out != 0 {
				t.Fatalf("oversized line counted: output=%d", m.out)
			}
			// Recover through a partial usage line, a split CRLF, then
			// another complete line in the same caller buffer.
			m.Write([]byte(`data: {"type":"message_delta","usage":{"output_`))
			m.Write([]byte("tokens\":7}}\r"))
			m.Write([]byte("\ndata: {\"type\":\"message_delta\",\"usage\":{\"output_tokens\":9}}\r\n"))
			if m.out != 9 {
				t.Fatalf("usage did not recover after overflow: output=%d", m.out)
			}
		})
	}
}
