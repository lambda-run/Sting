package auth

import (
	"bufio"
	"context"
	"crypto/sha256"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"sync/atomic"
	"testing"
	"time"
)

func isolate(t *testing.T) string {
	t.Helper()
	home := t.TempDir()
	t.Setenv("HOME", home)
	for _, k := range []string{"XDG_CONFIG_HOME", "CLAUDE_CONFIG_DIR", "CODEX_HOME", "ANTHROPIC_API_KEY", "STING_ANTHROPIC_API_KEY",
		"OPENAI_API_KEY", "STING_OPENAI_API_KEY", "STING_ANTHROPIC_TOKEN_URL", "STING_OPENAI_TOKEN_URL"} {
		t.Setenv(k, "")
	}
	return home
}

func writeFile(t *testing.T, path, data string) {
	t.Helper()
	os.MkdirAll(filepath.Dir(path), 0o700)
	err := os.WriteFile(path, []byte(data), 0o600)
	if err != nil {
		t.Fatal(err)
	}
}

func claudeJSON(access string, expires time.Time) string {
	return fmt.Sprintf(`{"claudeAiOauth":{"accessToken":%q,"refreshToken":"rt-old","expiresAt":%d,"scopes":["user:inference","user:profile"],"subscriptionType":"max","rateLimitTier":"tier"},"otherTopLevel":{"keep":true}}`, access, expires.UnixMilli())
}

func fakeJWT(claims string) string {
	enc := base64.RawURLEncoding.EncodeToString
	return enc([]byte(`{"alg":"none"}`)) + "." + enc([]byte(claims)) + "." + enc([]byte("sig"))
}

func TestSourcePriority(t *testing.T) {
	home := isolate(t)
	ctx := context.Background()
	writeFile(t, filepath.Join(home, ".claude", ".credentials.json"), claudeJSON("cc-token", time.Now().Add(time.Hour)))
	r := NewResolver()
	c, err := r.Get(ctx, Anthropic)
	if err != nil || c.Source != SourceClaude || c.Token != "cc-token" || c.Kind != KindOAuth {
		t.Fatalf("claude: %+v %v", c, err)
	}
	writeFile(t, filepath.Join(home, ".config", "sting", "auth.json"), `{"anthropic":[{"kind":"oauth","access":"st-1","refresh":"r","expires":`+fmt.Sprint(time.Now().Add(time.Hour).UnixMilli())+`},{"kind":"api_key","access":"st-key"}]}`)
	r = NewResolver()
	c, _ = r.Get(ctx, Anthropic)
	if c.Source != "sting#0" || c.Token != "st-1" {
		t.Fatalf("sting store: %+v", c)
	}
	all, err := r.All(ctx, Anthropic)
	if err != nil || len(all) != 3 || all[1].Kind != KindAPIKey || all[2].Source != SourceClaude {
		t.Fatalf("all: %+v %v", all, err)
	}
	t.Setenv("ANTHROPIC_API_KEY", "env-key")
	r = NewResolver()
	c, _ = r.Get(ctx, Anthropic)
	if c.Source != "env:ANTHROPIC_API_KEY" || c.Kind != KindAPIKey {
		t.Fatalf("env: %+v", c)
	}
	t.Setenv("STING_ANTHROPIC_API_KEY", "sting-env")
	c, _ = NewResolver().Get(ctx, Anthropic)
	if c.Token != "sting-env" {
		t.Fatalf("STING_ env should win: %+v", c)
	}
	_, err = NewResolver().Get(ctx, OpenAI)
	if !errors.Is(err, ErrNoCredential) {
		t.Fatalf("openai: %v", err)
	}
}

func TestCodexSource(t *testing.T) {
	home := isolate(t)
	exp := time.Now().Add(2 * time.Hour).Truncate(time.Second)
	access := fakeJWT(fmt.Sprintf(`{"exp":%d,"https://api.openai.com/auth":{"chatgpt_account_id":"from-access"}}`, exp.Unix()))
	id := fakeJWT(`{"https://api.openai.com/auth":{"chatgpt_account_id":"from-id"}}`)
	writeFile(t, filepath.Join(home, ".codex", "auth.json"), `{"OPENAI_API_KEY":null,"tokens":{"id_token":"`+id+`","access_token":"`+access+`","refresh_token":"r"}}`)
	c, err := NewResolver().Get(context.Background(), OpenAI)
	if err != nil || c.Source != SourceCodex || c.AccountID != "from-id" || !c.Expires.Equal(exp) {
		t.Fatalf("%+v %v", c, err)
	}
	writeFile(t, filepath.Join(home, ".codex", "auth.json"), `{"OPENAI_API_KEY":"sk-codex","tokens":null}`)
	c, _ = NewResolver().Get(context.Background(), OpenAI)
	if c.Kind != KindAPIKey || c.Token != "sk-codex" {
		t.Fatalf("api key in codex file: %+v", c)
	}
}

type tokenServer struct {
	*httptest.Server
	n      atomic.Int32
	bodies chan string
	hdrs   chan http.Header
}

func newTokenServer(t *testing.T, status int, resp string) *tokenServer {
	ts := &tokenServer{bodies: make(chan string, 10), hdrs: make(chan http.Header, 10)}
	ts.Server = httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		ts.n.Add(1)
		b, _ := io.ReadAll(r.Body)
		ts.bodies <- string(b)
		ts.hdrs <- r.Header
		w.WriteHeader(status)
		io.WriteString(w, resp)
	}))
	t.Cleanup(ts.Close)
	return ts
}

func TestValidTokenNeverRefreshed(t *testing.T) {
	home := isolate(t)
	ts := newTokenServer(t, 200, `{"access_token":"new"}`)
	t.Setenv("STING_ANTHROPIC_TOKEN_URL", ts.URL)
	writeFile(t, filepath.Join(home, ".claude", ".credentials.json"), claudeJSON("valid", time.Now().Add(time.Minute)))
	r := NewResolver()
	for range 3 {
		c, err := r.Get(context.Background(), Anthropic)
		if err != nil || c.Token != "valid" {
			t.Fatalf("%+v %v", c, err)
		}
	}
	if ts.n.Load() != 0 {
		t.Fatal("refreshed a valid token")
	}
}

func TestExpiredClaudeRefreshWriteBack(t *testing.T) {
	home := isolate(t)
	ts := newTokenServer(t, 200, `{"access_token":"fresh","refresh_token":"rt-new","expires_in":28800,"token_type":"Bearer"}`)
	t.Setenv("STING_ANTHROPIC_TOKEN_URL", ts.URL)
	path := filepath.Join(home, ".claude", ".credentials.json")
	writeFile(t, path, claudeJSON("stale", time.Now().Add(-time.Second)))
	os.Chmod(path, 0o640)
	r := NewResolver()
	now := time.Now()
	r.now = func() time.Time { return now }
	c, err := r.Get(context.Background(), Anthropic)
	if err != nil || c.Token != "fresh" || !c.Expires.Equal(now.Add(8*time.Hour)) {
		t.Fatalf("%+v %v", c, err)
	}
	var body map[string]string
	json.Unmarshal([]byte(<-ts.bodies), &body)
	if body["grant_type"] != "refresh_token" || body["refresh_token"] != "rt-old" || body["client_id"] != AnthropicClientID || len(body) != 3 {
		t.Fatalf("refresh body %v", body)
	}
	h := <-ts.hdrs
	if h.Get("anthropic-beta") != "oauth-2025-04-20" || !strings.HasPrefix(h.Get("User-Agent"), "anthropic-sdk-typescript/") {
		t.Fatalf("refresh headers %v", h)
	}
	data, _ := os.ReadFile(path)
	var f map[string]map[string]any
	json.Unmarshal(data, &f)
	o := f["claudeAiOauth"]
	if o["accessToken"] != "fresh" || o["refreshToken"] != "rt-new" || int64(o["expiresAt"].(float64)) != now.Add(8*time.Hour).UnixMilli() ||
		o["subscriptionType"] != "max" || o["rateLimitTier"] != "tier" || len(o["scopes"].([]any)) != 2 || f["otherTopLevel"]["keep"] != true {
		t.Fatalf("write-back lost fields: %s", data)
	}
	st, _ := os.Stat(path)
	if st.Mode().Perm() != 0o640 {
		t.Fatalf("mode %v", st.Mode())
	}
	left, _ := filepath.Glob(filepath.Join(home, ".claude", ".*.tmp"))
	if len(left) != 0 {
		t.Fatalf("temp files left: %v", left)
	}
	// Cached afterwards: no second refresh.
	r.Get(context.Background(), Anthropic)
	if ts.n.Load() != 1 {
		t.Fatalf("refreshes %d", ts.n.Load())
	}
}

func TestCodexRefreshWriteBack(t *testing.T) {
	home := isolate(t)
	newAccess := fakeJWT(fmt.Sprintf(`{"exp":%d}`, time.Now().Add(10*24*time.Hour).Unix()))
	ts := newTokenServer(t, 200, `{"access_token":"`+newAccess+`","refresh_token":"r2","id_token":"newid"}`)
	t.Setenv("STING_OPENAI_TOKEN_URL", ts.URL)
	old := fakeJWT(fmt.Sprintf(`{"exp":%d}`, time.Now().Add(-time.Minute).Unix()))
	path := filepath.Join(home, ".codex", "auth.json")
	writeFile(t, path, "{\n  \"OPENAI_API_KEY\": null,\n  \"tokens\": {\n    \"id_token\": \"oldid\",\n    \"access_token\": \""+old+"\",\n    \"refresh_token\": \"r1\",\n    \"account_id\": \"acct\"\n  },\n  \"last_refresh\": \"2020-01-01T00:00:00Z\",\n  \"agent_identity\": {\"x\": 1}\n}\n")
	c, err := NewResolver().Get(context.Background(), OpenAI)
	if err != nil || c.Token != newAccess || c.AccountID != "acct" {
		t.Fatalf("%+v %v", c, err)
	}
	body := <-ts.bodies
	if body != `{"client_id":"app_EMoamEEZ73f0CkXaXp7hrann","grant_type":"refresh_token","refresh_token":"r1"}` {
		t.Fatalf("body %s", body)
	}
	data, _ := os.ReadFile(path)
	var f struct {
		Key    *string           `json:"OPENAI_API_KEY"`
		Tokens map[string]string `json:"tokens"`
		Last   string            `json:"last_refresh"`
		Agent  map[string]int    `json:"agent_identity"`
	}
	json.Unmarshal(data, &f)
	if f.Tokens["access_token"] != newAccess || f.Tokens["refresh_token"] != "r2" || f.Tokens["id_token"] != "newid" || f.Tokens["account_id"] != "acct" ||
		f.Last == "2020-01-01T00:00:00Z" || f.Agent["x"] != 1 || !strings.Contains(string(data), "\n  ") {
		t.Fatalf("write-back: %s", data)
	}
}

func TestRefreshFailureAndInvalidate(t *testing.T) {
	home := isolate(t)
	ts := newTokenServer(t, 400, `{"error":"invalid_grant","error_description":"Refresh token expired"}`)
	t.Setenv("STING_ANTHROPIC_TOKEN_URL", ts.URL)
	writeFile(t, filepath.Join(home, ".claude", ".credentials.json"), claudeJSON("stale", time.Now().Add(-time.Hour)))
	_, err := NewResolver().Get(context.Background(), Anthropic)
	var te *TokenError
	if !errors.As(err, &te) || te.Status != 400 || te.Code != "invalid_grant" {
		t.Fatalf("err %v", err)
	}
	// Invalidate forces a refresh of a not-yet-expired token the provider
	// rejected (401).
	ok := newTokenServer(t, 200, `{"access_token":"after401","expires_in":60}`)
	t.Setenv("STING_ANTHROPIC_TOKEN_URL", ok.URL)
	writeFile(t, filepath.Join(home, ".claude", ".credentials.json"), claudeJSON("rejected", time.Now().Add(time.Hour)))
	r := NewResolver()
	c, _ := r.Get(context.Background(), Anthropic)
	if c.Token != "rejected" || ok.n.Load() != 0 {
		t.Fatal("refreshed early")
	}
	r.Invalidate(Anthropic)
	c, err = r.Get(context.Background(), Anthropic)
	if err != nil || c.Token != "after401" || ok.n.Load() != 1 {
		t.Fatalf("%+v %v", c, err)
	}
}

func TestStingStoreRefresh(t *testing.T) {
	home := isolate(t)
	ts := newTokenServer(t, 200, `{"access_token":"a2","expires_in":100}`)
	t.Setenv("STING_ANTHROPIC_TOKEN_URL", ts.URL)
	path := filepath.Join(home, ".config", "sting", "auth.json")
	writeFile(t, path, `{"anthropic":[{"kind":"oauth","access":"a1","refresh":"keep-me","expires":1,"email":"e@x","extra":"y"}],"openai":[{"kind":"api_key","access":"k"}]}`)
	c, err := NewResolver().Get(context.Background(), Anthropic)
	if err != nil || c.Token != "a2" {
		t.Fatalf("%+v %v", c, err)
	}
	data, _ := os.ReadFile(path)
	if !strings.Contains(string(data), `"refresh":"keep-me"`) || !strings.Contains(string(data), `"extra":"y"`) || !strings.Contains(string(data), `"access":"k"`) || !strings.Contains(string(data), `"access":"a2"`) {
		t.Fatalf("store: %s", data)
	}
}

func TestLoginPKCE(t *testing.T) {
	for _, prov := range []string{"claude", "codex"} {
		t.Run(prov, func(t *testing.T) {
			home := isolate(t)
			idTok := fakeJWT(`{"email":"me@x","https://api.openai.com/auth":{"chatgpt_account_id":"acct-9"}}`)
			ts := newTokenServer(t, 200, `{"access_token":"acc","refresh_token":"ref","expires_in":3600,"id_token":"`+idTok+`","account":{"uuid":"u-1","email_address":"me@x"}}`)
			t.Setenv("STING_ANTHROPIC_TOKEN_URL", ts.URL)
			t.Setenv("STING_OPENAI_TOKEN_URL", ts.URL)
			pr, pw := io.Pipe()
			inR, inW := io.Pipe()
			done := make(chan error, 1)
			var cred *Credential
			go func() {
				c, err := NewResolver().Login(context.Background(), prov, inR, pw)
				cred = c
				done <- err
			}()
			sc := bufio.NewScanner(pr)
			var authURL string
			for sc.Scan() {
				line := strings.TrimSpace(sc.Text())
				if strings.HasPrefix(line, "https://") {
					authURL = line
					break
				}
			}
			go io.Copy(io.Discard, pr)
			u, _ := url.Parse(authURL)
			q := u.Query()
			fmt.Fprintf(inW, "%s#%s\n", "the-code", q.Get("state"))
			err := <-done
			if err != nil {
				t.Fatal(err)
			}
			if q.Get("code_challenge_method") != "S256" || q.Get("response_type") != "code" || q.Get("state") == "" {
				t.Fatalf("authorize url %s", authURL)
			}
			body := <-ts.bodies
			var verifier string
			if prov == "claude" {
				var b map[string]string
				json.Unmarshal([]byte(body), &b)
				verifier = b["code_verifier"]
				if u.Host != "claude.ai" || q.Get("code") != "true" || q.Get("client_id") != AnthropicClientID ||
					b["grant_type"] != "authorization_code" || b["code"] != "the-code" || b["state"] != q.Get("state") || b["redirect_uri"] != anthropicRedirectURI {
					t.Fatalf("url %s body %v", authURL, b)
				}
			} else {
				f, _ := url.ParseQuery(body)
				verifier = f.Get("code_verifier")
				if u.Host != "auth.openai.com" || q.Get("originator") != "codex_cli_rs" || q.Get("codex_cli_simplified_flow") != "true" ||
					f.Get("grant_type") != "authorization_code" || f.Get("code") != "the-code" || f.Get("client_id") != OpenAIClientID {
					t.Fatalf("url %s body %v", authURL, f)
				}
			}
			sum := sha256.Sum256([]byte(verifier))
			if base64.RawURLEncoding.EncodeToString(sum[:]) != q.Get("code_challenge") {
				t.Fatal("verifier does not match challenge")
			}
			path := filepath.Join(home, ".config", "sting", "auth.json")
			st, err := os.Stat(path)
			if err != nil || st.Mode().Perm() != 0o600 {
				t.Fatalf("store %v %v", st, err)
			}
			c, err := NewResolver().Get(context.Background(), map[string]string{"claude": Anthropic, "codex": OpenAI}[prov])
			if err != nil || c.Token != "acc" || c.Source != "sting#0" || cred.Token != "acc" {
				t.Fatalf("%+v %v", c, err)
			}
			if prov == "codex" && c.AccountID != "acct-9" || prov == "claude" && c.AccountID != "u-1" {
				t.Fatalf("account id %q", c.AccountID)
			}
		})
	}
}

func TestLoginStateMismatch(t *testing.T) {
	isolate(t)
	ts := newTokenServer(t, 200, `{"access_token":"acc"}`)
	t.Setenv("STING_ANTHROPIC_TOKEN_URL", ts.URL)
	_, err := NewResolver().Login(context.Background(), "claude", strings.NewReader("code#wrong-state\n"), io.Discard)
	if err == nil || !strings.Contains(err.Error(), "state mismatch") || ts.n.Load() != 0 {
		t.Fatalf("err %v exchanges %d", err, ts.n.Load())
	}
}
