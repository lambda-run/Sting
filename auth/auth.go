// Package auth resolves model-provider credentials (spec/protocol.md section
// 7). Sources, first match wins per provider:
//
//  1. STING_ANTHROPIC_API_KEY / ANTHROPIC_API_KEY, STING_OPENAI_API_KEY /
//     OPENAI_API_KEY;
//  2. Sting's own store ~/.config/sting/auth.json (0600, `sting login`);
//  3. Claude Code's ~/.claude/.credentials.json (anthropic) and the Codex
//     CLI's ~/.codex/auth.json (openai).
//
// OAuth access tokens are refreshed only when they are expired or when the
// provider rejected them (Invalidate after a 401); a still-valid token is
// never refreshed. A refreshed token is written back atomically to the file
// it came from, preserving every other field.
package auth

import (
	"context"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/lambda-run/Sting/llm/h1"
)

// Providers.
const (
	Anthropic = "anthropic"
	OpenAI    = "openai"
)

// Credential kinds.
const (
	KindAPIKey = "api_key"
	KindOAuth  = "oauth"
)

// Source names (Credential.Source); the Sting store adds "#<index>".
const (
	SourceSting  = "sting"
	SourceClaude = "claude-code"
	SourceCodex  = "codex"
)

// ErrNoCredential means no source holds a credential for the provider.
var ErrNoCredential = errors.New("auth: no credential")

// Credential is one usable token. Kind "api_key" or "oauth"; for OpenAI
// OAuth (ChatGPT subscription) AccountID is the chatgpt account id the
// Codex backend requires.
type Credential struct {
	Provider  string
	Kind      string
	Token     string
	AccountID string
	Source    string // "env:<NAME>", "sting#<i>", "claude-code", "codex"
	Expires   time.Time

	refresh string
}

// Expired reports whether an OAuth token's expiry has passed at now.
func (c *Credential) Expired(now time.Time) bool {
	return c.Kind == KindOAuth && !c.Expires.IsZero() && !now.Before(c.Expires)
}

// Resolver finds, caches and refreshes credentials. Safe for concurrent use.
type Resolver struct {
	mu      sync.Mutex
	home    string
	getenv  func(string) string
	now     func() time.Time
	http    *h1.Client
	urls    map[string]string          // provider -> token endpoint
	cache   map[string][]*Credential   // All results
	first   map[string]*Credential     // Get results
	invalid map[string]map[string]bool // provider -> rejected access tokens
}

// NewResolver uses $HOME and the environment. STING_ANTHROPIC_TOKEN_URL and
// STING_OPENAI_TOKEN_URL override the OAuth token endpoints (tests,
// gateways; http:// allowed only there).
func NewResolver() *Resolver {
	return NewResolverEnv(os.Getenv)
}

// NewResolverEnv is NewResolver with every variable, including HOME, read
// through getenv: a process that hosts both a proxy and its clients (tests)
// can give each its own credential environment.
func NewResolverEnv(getenv func(string) string) *Resolver {
	home := getenv("HOME")
	if home == "" {
		home, _ = os.UserHomeDir()
	}
	r := &Resolver{
		home:    home,
		getenv:  getenv,
		now:     time.Now,
		http:    &h1.Client{},
		urls:    map[string]string{Anthropic: anthropicTokenURL, OpenAI: openaiTokenURL},
		cache:   map[string][]*Credential{},
		first:   map[string]*Credential{},
		invalid: map[string]map[string]bool{},
	}
	for p, env := range map[string]string{Anthropic: "STING_ANTHROPIC_TOKEN_URL", OpenAI: "STING_OPENAI_TOKEN_URL"} {
		v := getenv(env)
		if v != "" {
			r.urls[p] = v
		}
	}
	return r
}

// Get returns the first-priority credential for provider ("anthropic" or
// "openai"), refreshing it first when it is expired or was invalidated.
func (r *Resolver) Get(ctx context.Context, provider string) (*Credential, error) {
	all, err := r.load(ctx, provider, true)
	if err != nil {
		return nil, err
	}
	return all[0], nil
}

// All returns every credential available for provider in priority order
// (several accounts in the Sting store, then the CLI logins). Credentials
// that fail to refresh are skipped; an error is returned only when none is
// usable.
func (r *Resolver) All(ctx context.Context, provider string) ([]*Credential, error) {
	return r.load(ctx, provider, false)
}

// Invalidate records that the provider rejected the current token(s) (HTTP
// 401). The next lookup re-reads the stores and refreshes an OAuth
// credential whose access token is still the rejected one.
func (r *Resolver) Invalidate(provider string) {
	r.mu.Lock()
	defer r.mu.Unlock()
	for _, c := range r.cache[provider] {
		r.markInvalid(provider, c.Token)
	}
	r.markInvalid(provider, r.first[provider].tokenOrEmpty())
	delete(r.cache, provider)
	delete(r.first, provider)
}

func (c *Credential) tokenOrEmpty() string {
	if c == nil {
		return ""
	}
	return c.Token
}

// InvalidateToken is Invalidate for one specific access token (proxy
// accounts).
func (r *Resolver) InvalidateToken(provider, token string) {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.markInvalid(provider, token)
	delete(r.cache, provider)
	delete(r.first, provider)
}

func (r *Resolver) markInvalid(provider, token string) {
	m := r.invalid[provider]
	if m == nil {
		m = map[string]bool{}
		r.invalid[provider] = m
	}
	m[token] = true
}

func (r *Resolver) load(ctx context.Context, provider string, firstOnly bool) ([]*Credential, error) {
	if provider != Anthropic && provider != OpenAI {
		return nil, fmt.Errorf("auth: unknown provider %q", provider)
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	cached := r.cache[provider]
	if firstOnly && r.first[provider] != nil {
		cached = []*Credential{r.first[provider]}
	}
	if len(cached) > 0 && !anyExpired(cached, r.now()) {
		return cached, nil
	}
	found, err := r.sources(provider)
	if err != nil {
		return nil, err
	}
	if len(found) == 0 {
		return nil, fmt.Errorf("%w for %s: set %s, run `sting login %s`, or log in with %s", ErrNoCredential, provider,
			map[string]string{Anthropic: "ANTHROPIC_API_KEY", OpenAI: "OPENAI_API_KEY"}[provider],
			map[string]string{Anthropic: "claude", OpenAI: "codex"}[provider],
			map[string]string{Anthropic: "Claude Code", OpenAI: "the Codex CLI"}[provider])
	}
	var out []*Credential
	var firstErr error
	for _, c := range found {
		if c.Kind == KindOAuth && (c.Expired(r.now()) || r.invalid[provider][c.Token]) {
			fresh, err := r.refreshLocked(ctx, c)
			if err != nil {
				if firstOnly {
					return nil, err
				}
				if firstErr == nil {
					firstErr = err
				}
				continue
			}
			c = fresh
		}
		out = append(out, c)
		if firstOnly {
			break
		}
	}
	if len(out) == 0 {
		return nil, firstErr
	}
	if firstOnly {
		r.first[provider] = out[0]
	} else {
		r.cache[provider] = out
	}
	return out, nil
}

func anyExpired(cs []*Credential, now time.Time) bool {
	for _, c := range cs {
		if c.Expired(now) {
			return true
		}
	}
	return false
}

// sources lists credentials in priority order without refreshing.
func (r *Resolver) sources(provider string) ([]*Credential, error) {
	var out []*Credential
	names := []string{"STING_ANTHROPIC_API_KEY", "ANTHROPIC_API_KEY"}
	if provider == OpenAI {
		names = []string{"STING_OPENAI_API_KEY", "OPENAI_API_KEY"}
	}
	for _, n := range names {
		v := strings.TrimSpace(r.getenv(n))
		if v != "" {
			out = append(out, &Credential{Provider: provider, Kind: KindAPIKey, Token: v, Source: "env:" + n})
			break
		}
	}
	st, err := r.readSting()
	if err != nil {
		return nil, err
	}
	for i, a := range st[provider] {
		c := a.credential(provider)
		c.Source = SourceSting + "#" + strconv.Itoa(i)
		out = append(out, c)
	}
	var c *Credential
	if provider == Anthropic {
		c, err = r.readClaude()
	} else {
		c, err = r.readCodex()
	}
	if err != nil {
		return nil, err
	}
	if c != nil {
		out = append(out, c)
	}
	return out, nil
}

// ---- Sting's own store ----

// StingPath is ~/.config/sting/auth.json (XDG_CONFIG_HOME respected).
func (r *Resolver) StingPath() string {
	base := r.getenv("XDG_CONFIG_HOME")
	if base == "" {
		base = filepath.Join(r.home, ".config")
	}
	return filepath.Join(base, "sting", "auth.json")
}

// account is one entry of ~/.config/sting/auth.json:
// {"anthropic":[account...],"openai":[account...]}.
type account struct {
	Kind      string `json:"kind"`
	Access    string `json:"access"`
	Refresh   string `json:"refresh,omitempty"`
	Expires   int64  `json:"expires,omitempty"` // Unix milliseconds
	AccountID string `json:"account_id,omitempty"`
	Email     string `json:"email,omitempty"`
}

func (a account) credential(provider string) *Credential {
	c := &Credential{Provider: provider, Kind: a.Kind, Token: a.Access, AccountID: a.AccountID, refresh: a.Refresh}
	if c.Kind == "" {
		c.Kind = KindOAuth
	}
	if a.Expires > 0 {
		c.Expires = time.UnixMilli(a.Expires)
	}
	return c
}

func (r *Resolver) readSting() (map[string][]account, error) {
	b, err := os.ReadFile(r.StingPath())
	if errors.Is(err, os.ErrNotExist) {
		return nil, nil
	}
	if err != nil {
		return nil, err
	}
	var st map[string][]account
	err = json.Unmarshal(b, &st)
	if err != nil {
		return nil, fmt.Errorf("auth: %s: %w", r.StingPath(), err)
	}
	return st, nil
}

// ---- Claude Code ----

// ClaudePath is $CLAUDE_CONFIG_DIR/.credentials.json or
// ~/.claude/.credentials.json (hermes-agent agent/anthropic_credentials.py:
// 337-343).
func (r *Resolver) ClaudePath() string {
	dir := strings.TrimSpace(r.getenv("CLAUDE_CONFIG_DIR"))
	if dir == "" {
		dir = filepath.Join(r.home, ".claude")
	}
	return filepath.Join(dir, ".credentials.json")
}

// claudeFile is the part of {"claudeAiOauth":{accessToken, refreshToken,
// expiresAt(ms), scopes, subscriptionType, ...}} Sting reads
// (hermes-agent agent/anthropic_credentials.py:226-235, 441-447).
type claudeFile struct {
	OAuth *struct {
		AccessToken  string `json:"accessToken"`
		RefreshToken string `json:"refreshToken"`
		ExpiresAt    int64  `json:"expiresAt"`
	} `json:"claudeAiOauth"`
}

func (r *Resolver) readClaude() (*Credential, error) {
	b, err := os.ReadFile(r.ClaudePath())
	if errors.Is(err, os.ErrNotExist) {
		return nil, nil
	}
	if err != nil {
		return nil, err
	}
	var f claudeFile
	err = json.Unmarshal(b, &f)
	if err != nil {
		return nil, fmt.Errorf("auth: %s: %w", r.ClaudePath(), err)
	}
	if f.OAuth == nil || f.OAuth.AccessToken == "" {
		return nil, nil
	}
	c := &Credential{Provider: Anthropic, Kind: KindOAuth, Token: f.OAuth.AccessToken, Source: SourceClaude, refresh: f.OAuth.RefreshToken}
	if f.OAuth.ExpiresAt > 0 {
		c.Expires = time.UnixMilli(f.OAuth.ExpiresAt)
	}
	return c, nil
}

// ---- Codex CLI ----

// CodexPath is $CODEX_HOME/auth.json or ~/.codex/auth.json
// (openai/codex codex-rs/login/src/auth/storage.rs:162-163).
func (r *Resolver) CodexPath() string {
	dir := strings.TrimSpace(r.getenv("CODEX_HOME"))
	if dir == "" {
		dir = filepath.Join(r.home, ".codex")
	}
	return filepath.Join(dir, "auth.json")
}

// codexFile mirrors AuthDotJson {OPENAI_API_KEY, tokens{id_token,
// access_token, refresh_token, account_id}, last_refresh}
// (codex-rs/login/src/auth/storage.rs:49-60, login/src/token_data.rs:11-24).
type codexFile struct {
	APIKey *string `json:"OPENAI_API_KEY"`
	Tokens *struct {
		IDToken      string `json:"id_token"`
		AccessToken  string `json:"access_token"`
		RefreshToken string `json:"refresh_token"`
		AccountID    string `json:"account_id"`
	} `json:"tokens"`
}

func (r *Resolver) readCodex() (*Credential, error) {
	b, err := os.ReadFile(r.CodexPath())
	if errors.Is(err, os.ErrNotExist) {
		return nil, nil
	}
	if err != nil {
		return nil, err
	}
	var f codexFile
	err = json.Unmarshal(b, &f)
	if err != nil {
		return nil, fmt.Errorf("auth: %s: %w", r.CodexPath(), err)
	}
	if f.Tokens != nil && f.Tokens.AccessToken != "" {
		c := &Credential{Provider: OpenAI, Kind: KindOAuth, Token: f.Tokens.AccessToken, Source: SourceCodex, refresh: f.Tokens.RefreshToken}
		c.AccountID = f.Tokens.AccountID
		claims := jwtClaims(f.Tokens.AccessToken)
		if c.AccountID == "" {
			// codex-rs/login/src/auth/manager.rs:886-891 falls back to the
			// id_token claim chatgpt_account_id.
			c.AccountID = chatgptAccountID(jwtClaims(f.Tokens.IDToken))
		}
		if c.AccountID == "" {
			c.AccountID = chatgptAccountID(claims)
		}
		c.Expires = jwtExpiry(claims)
		return c, nil
	}
	if f.APIKey != nil && *f.APIKey != "" {
		return &Credential{Provider: OpenAI, Kind: KindAPIKey, Token: *f.APIKey, Source: SourceCodex}, nil
	}
	return nil, nil
}

// jwtClaims decodes a JWT payload without verifying it (expiry and account
// id hints only; the provider verifies the token).
func jwtClaims(tok string) map[string]json.RawMessage {
	parts := strings.Split(tok, ".")
	if len(parts) != 3 {
		return nil
	}
	b, err := base64.RawURLEncoding.DecodeString(strings.TrimRight(parts[1], "="))
	if err != nil {
		return nil
	}
	var m map[string]json.RawMessage
	err = json.Unmarshal(b, &m)
	if err != nil {
		return nil
	}
	return m
}

func jwtExpiry(claims map[string]json.RawMessage) time.Time {
	var exp int64
	err := json.Unmarshal(claims["exp"], &exp)
	if err != nil || exp <= 0 {
		return time.Time{}
	}
	return time.Unix(exp, 0)
}

// chatgptAccountID reads claims["https://api.openai.com/auth"].
// chatgpt_account_id (codex-rs/login/src/token_data.rs:70-78).
func chatgptAccountID(claims map[string]json.RawMessage) string {
	var ns struct {
		ID string `json:"chatgpt_account_id"`
	}
	err := json.Unmarshal(claims["https://api.openai.com/auth"], &ns)
	if err != nil {
		return ""
	}
	return ns.ID
}
