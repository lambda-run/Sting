package auth

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/url"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"time"

	"github.com/lambda-run/Sting/llm/h1"
)

// OAuth constants. Every value is copied from the cloned reference sources
// under /home/secemp9/Sting/reference/todo/repos (paths relative to it).
const (
	// can1357__oh-my-pi/packages/catalog/src/compat/rules/auth/anthropic.kdl:8
	// (base64 of this id) and NousResearch__hermes-agent/agent/
	// anthropic_credentials.py:36.
	AnthropicClientID = "9d1c250a-e61b-44d9-88ed-5944d1962f5e"
	// anthropic.kdl:9.
	anthropicAuthorizeURL = "https://claude.ai/oauth/authorize"
	// anthropic.kdl:19 and :36 (code exchange and refresh).
	anthropicTokenURL = "https://api.anthropic.com/v1/oauth/token"
	// anthropic.kdl:18 (callback port=54545 path="/callback").
	anthropicRedirectURI  = "http://localhost:54545/callback"
	anthropicCallbackPort = 54545
	// anthropic.kdl:13-14.
	anthropicScopes = "org:create_api_key user:profile user:inference user:sessions:claude_code user:mcp_servers user:file_upload"
	// Refresh headers, anthropic.kdl:39-40, with claudeCodeSdkVersion
	// "0.112.1" from oh-my-pi packages/ai/src/providers/
	// claude-code-fingerprint.ts:17.
	anthropicRefreshBeta = "oauth-2025-04-20"
	anthropicRefreshUA   = "anthropic-sdk-typescript/0.112.1 userOAuthProvider"

	// openai__codex/codex-rs/login/src/auth/manager.rs:1717 (CLIENT_ID) and
	// oh-my-pi .../rules/auth/openai-codex.kdl:5.
	OpenAIClientID = "app_EMoamEEZ73f0CkXaXp7hrann"
	// codex-rs/login/src/server.rs:586-618 builds {issuer}/oauth/authorize.
	openaiAuthorizeURL = "https://auth.openai.com/oauth/authorize"
	// codex-rs/login/src/auth/manager.rs:212 (REFRESH_TOKEN_URL).
	openaiTokenURL = "https://auth.openai.com/oauth/token"
	// openai-codex.kdl:13: OpenAI allowlists exactly this redirect URI.
	openaiRedirectURI  = "http://localhost:1455/auth/callback"
	openaiCallbackPort = 1455
	// codex-rs/login/src/server.rs:609.
	openaiScopes = "openid profile email offline_access api.connectors.read api.connectors.invoke"
	// codex-rs/login/src/auth/default_client.rs:42 (DEFAULT_ORIGINATOR).
	CodexOriginator = "codex_cli_rs"
)

// tokenResponse is the union of the Anthropic (anthropic.kdl:22-30) and
// OpenAI (codex-rs/login/src/auth/manager.rs:1711-1716) token responses.
type tokenResponse struct {
	AccessToken  string `json:"access_token"`
	RefreshToken string `json:"refresh_token"`
	IDToken      string `json:"id_token"`
	ExpiresIn    int64  `json:"expires_in"`
	Account      *struct {
		UUID  string `json:"uuid"`
		Email string `json:"email_address"`
	} `json:"account"`
}

// TokenError is a non-2xx answer from a token endpoint. The body is never
// included (it may echo secrets); only the OAuth error code is.
type TokenError struct {
	Status int
	Code   string
}

func (e *TokenError) Error() string {
	if e.Code != "" {
		return fmt.Sprintf("auth: token endpoint returned %d (%s)", e.Status, e.Code)
	}
	return fmt.Sprintf("auth: token endpoint returned %d", e.Status)
}

// postToken sends a token request and decodes the response.
func (r *Resolver) postToken(ctx context.Context, endpoint string, hdr h1.Header, body []byte) (*tokenResponse, error) {
	client := *r.http
	client.AllowHTTP = strings.HasPrefix(endpoint, "http://")
	ctx, cancel := context.WithTimeout(ctx, 30*time.Second)
	defer cancel()
	resp, err := client.Do(ctx, &h1.Request{Method: "POST", URL: endpoint, Header: hdr, Body: body})
	if err != nil {
		return nil, fmt.Errorf("auth: token request: %w", err)
	}
	defer resp.Body.Close()
	data, err := io.ReadAll(io.LimitReader(resp.Body, 1<<20))
	if err != nil {
		return nil, fmt.Errorf("auth: token response: %w", err)
	}
	if resp.Status/100 != 2 {
		var e struct {
			Error any `json:"error"`
		}
		json.Unmarshal(data, &e)
		code := ""
		switch v := e.Error.(type) {
		case string:
			code = v
		case map[string]any:
			code, _ = v["type"].(string)
			c, ok := v["code"].(string)
			if ok {
				code = c
			}
		}
		return nil, &TokenError{Status: resp.Status, Code: code}
	}
	var tr tokenResponse
	err = json.Unmarshal(data, &tr)
	if err != nil || tr.AccessToken == "" {
		return nil, errors.New("auth: token endpoint returned no access_token")
	}
	return &tr, nil
}

func jsonBody(kv ...string) []byte {
	var b bytes.Buffer
	b.WriteByte('{')
	for i := 0; i < len(kv); i += 2 {
		if i > 0 {
			b.WriteByte(',')
		}
		k, _ := json.Marshal(kv[i])
		v, _ := json.Marshal(kv[i+1])
		b.Write(k)
		b.WriteByte(':')
		b.Write(v)
	}
	b.WriteByte('}')
	return b.Bytes()
}

// refreshLocked exchanges c's refresh token and writes the result back to
// c's source. r.mu is held.
func (r *Resolver) refreshLocked(ctx context.Context, c *Credential) (*Credential, error) {
	if c.refresh == "" {
		return nil, fmt.Errorf("auth: %s token from %s is expired and has no refresh token; log in again", c.Provider, c.Source)
	}
	var tr *tokenResponse
	var err error
	switch c.Provider {
	case Anthropic:
		// Body: oh-my-pi packages/ai/src/registry/engine/refresh.ts:63-84
		// (grant_type, client_id, refresh_token; JSON per anthropic.kdl:36).
		tr, err = r.postToken(ctx, r.urls[Anthropic], h1.Header{
			{"Content-Type", "application/json"},
			{"Accept", "application/json"},
			{"anthropic-beta", anthropicRefreshBeta},
			{"User-Agent", anthropicRefreshUA},
		}, jsonBody("grant_type", "refresh_token", "client_id", AnthropicClientID, "refresh_token", c.refresh))
	default:
		// codex-rs/login/src/oauth/client.rs:76-89 and auth/manager.rs:
		// 1627-1640: JSON (TokenEncoding::Json) of a BTreeMap, so keys sort.
		tr, err = r.postToken(ctx, r.urls[OpenAI], h1.Header{
			{"Content-Type", "application/json"},
			{"Accept", "application/json"},
		}, jsonBody("client_id", OpenAIClientID, "grant_type", "refresh_token", "refresh_token", c.refresh))
	}
	if err != nil {
		return nil, fmt.Errorf("refresh %s credential from %s: %w", c.Provider, c.Source, err)
	}
	now := r.now()
	fresh := *c
	fresh.Token = tr.AccessToken
	if tr.RefreshToken != "" {
		fresh.refresh = tr.RefreshToken
	}
	fresh.Expires = time.Time{}
	if tr.ExpiresIn > 0 {
		fresh.Expires = now.Add(time.Duration(tr.ExpiresIn) * time.Second)
	}
	if c.Provider == OpenAI {
		exp := jwtExpiry(jwtClaims(tr.AccessToken))
		if !exp.IsZero() {
			fresh.Expires = exp
		}
		id := chatgptAccountID(jwtClaims(tr.IDToken))
		if id != "" && fresh.AccountID == "" {
			fresh.AccountID = id
		}
	}
	err = r.writeBack(c, &fresh, tr, now)
	if err != nil {
		return nil, err
	}
	delete(r.invalid[c.Provider], c.Token)
	return &fresh, nil
}

// writeBack persists a refreshed token to the store c came from.
func (r *Resolver) writeBack(old, fresh *Credential, tr *tokenResponse, now time.Time) error {
	switch {
	case old.Source == SourceClaude:
		return patchJSON(r.ClaudePath(), func(root map[string]json.RawMessage) error {
			return patchObject(root, "claudeAiOauth", func(o map[string]json.RawMessage) error {
				set(o, "accessToken", fresh.Token)
				set(o, "refreshToken", fresh.refresh)
				if !fresh.Expires.IsZero() {
					// expiresAt is epoch milliseconds
					// (hermes-agent agent/anthropic_credentials.py:441-447).
					set(o, "expiresAt", fresh.Expires.UnixMilli())
				}
				return nil
			})
		})
	case old.Source == SourceCodex:
		// codex-rs/login/src/auth/manager.rs:1600-1623 (persist_tokens):
		// replace the tokens that came back, stamp last_refresh.
		return patchJSON(r.CodexPath(), func(root map[string]json.RawMessage) error {
			err := patchObject(root, "tokens", func(o map[string]json.RawMessage) error {
				if tr.IDToken != "" {
					set(o, "id_token", tr.IDToken)
				}
				set(o, "access_token", fresh.Token)
				set(o, "refresh_token", fresh.refresh)
				return nil
			})
			if err != nil {
				return err
			}
			set(root, "last_refresh", now.UTC().Format(time.RFC3339Nano))
			return nil
		})
	case strings.HasPrefix(old.Source, SourceSting+"#"):
		idx, err := strconv.Atoi(strings.TrimPrefix(old.Source, SourceSting+"#"))
		if err != nil {
			return err
		}
		return patchJSON(r.StingPath(), func(root map[string]json.RawMessage) error {
			var list []map[string]json.RawMessage
			err := json.Unmarshal(root[old.Provider], &list)
			if err != nil || idx >= len(list) {
				return fmt.Errorf("auth: %s changed while refreshing", r.StingPath())
			}
			set(list[idx], "access", fresh.Token)
			set(list[idx], "refresh", fresh.refresh)
			if !fresh.Expires.IsZero() {
				set(list[idx], "expires", fresh.Expires.UnixMilli())
			}
			set(root, old.Provider, list)
			return nil
		})
	}
	return fmt.Errorf("auth: cannot write back to source %q", old.Source)
}

func set(o map[string]json.RawMessage, key string, v any) {
	b, err := marshalNoEscape(v)
	if err != nil {
		panic(err) // strings, ints and decoded JSON always marshal
	}
	o[key] = b
}

func patchObject(root map[string]json.RawMessage, key string, fn func(map[string]json.RawMessage) error) error {
	o := map[string]json.RawMessage{}
	raw, ok := root[key]
	if ok && string(raw) != "null" {
		err := json.Unmarshal(raw, &o)
		if err != nil {
			return fmt.Errorf("auth: field %s: %w", key, err)
		}
	}
	err := fn(o)
	if err != nil {
		return err
	}
	set(root, key, o)
	return nil
}

func marshalNoEscape(v any) ([]byte, error) {
	var b bytes.Buffer
	enc := json.NewEncoder(&b)
	enc.SetEscapeHTML(false)
	err := enc.Encode(v)
	if err != nil {
		return nil, err
	}
	return bytes.TrimRight(b.Bytes(), "\n"), nil
}

// patchJSON rewrites the JSON object in path through fn, keeping every
// field fn does not touch, and replaces the file atomically (temp file in
// the same directory, same mode, fsync, rename). Indented files stay
// indented.
func patchJSON(path string, fn func(map[string]json.RawMessage) error) error {
	data, err := os.ReadFile(path)
	if err != nil {
		return err
	}
	st, err := os.Stat(path)
	if err != nil {
		return err
	}
	root := map[string]json.RawMessage{}
	err = json.Unmarshal(data, &root)
	if err != nil {
		return fmt.Errorf("auth: %s: %w", path, err)
	}
	err = fn(root)
	if err != nil {
		return err
	}
	out, err := marshalNoEscape(root)
	if err != nil {
		return err
	}
	if bytes.Contains(data, []byte("\n ")) {
		var ind bytes.Buffer
		err = json.Indent(&ind, out, "", "  ")
		if err != nil {
			return err
		}
		out = ind.Bytes()
	}
	if bytes.HasSuffix(data, []byte("\n")) {
		out = append(out, '\n')
	}
	return writeAtomic(path, out, st.Mode().Perm())
}

func writeAtomic(path string, data []byte, mode os.FileMode) error {
	dir := filepath.Dir(path)
	f, err := os.CreateTemp(dir, "."+filepath.Base(path)+".*.tmp")
	if err != nil {
		return err
	}
	tmp := f.Name()
	ok := false
	defer func() {
		if !ok {
			os.Remove(tmp)
		}
	}()
	err = f.Chmod(mode)
	if err == nil {
		_, err = f.Write(data)
	}
	if err == nil {
		err = f.Sync()
	}
	cerr := f.Close()
	if err == nil {
		err = cerr
	}
	if err != nil {
		return err
	}
	err = os.Rename(tmp, path)
	if err != nil {
		return err
	}
	ok = true
	d, err := os.Open(dir)
	if err == nil {
		d.Sync()
		d.Close()
	}
	return nil
}

// formBody encodes pairs in the given order (application/x-www-form-urlencoded).
func formBody(kv ...string) []byte {
	var b strings.Builder
	for i := 0; i < len(kv); i += 2 {
		if i > 0 {
			b.WriteByte('&')
		}
		b.WriteString(url.QueryEscape(kv[i]))
		b.WriteByte('=')
		b.WriteString(url.QueryEscape(kv[i+1]))
	}
	return []byte(b.String())
}
