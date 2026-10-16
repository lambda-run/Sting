// Package auth delegates credential lifecycle to the bundled sting-auth engine.
// Native adapters receive only usable access tokens; refresh tokens, leases,
// grants, imports and account rotation belong to the pinned upstream engine.
package auth

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"syscall"
	"time"
)

const (
	Anthropic       = "anthropic"
	OpenAI          = "openai"
	KindAPIKey      = "api_key"
	KindOAuth       = "oauth"
	SourceSting     = "sting"
	SourceClaude    = "claude-code"
	SourceCodex     = "codex"
	CodexOriginator = "codex_cli_rs"
)

var ErrNoCredential = errors.New("auth: no credential")

// Credential deliberately contains no refresh token. Provider identifies the
// actual credential transport (openai-codex may satisfy a legacy openai route).
type Credential struct {
	Provider       string          `json:"provider"`
	Kind           string          `json:"kind"`
	Token          string          `json:"token"`
	AccountID      string          `json:"account_id"`
	Email          string          `json:"email"`
	OrgID          string          `json:"org_id"`
	OrgName        string          `json:"org_name"`
	CredentialID   json.RawMessage `json:"credential_id"`
	Source         string          `json:"source"`
	Expires        time.Time       `json:"-"`
	ExpiresMS      int64           `json:"expires_ms"`
	AuthorizedAtMS int64           `json:"authorized_at_ms"`
}

// Expired includes the upstream engine's sixty-second refresh safety window.
func (c *Credential) Expired(now time.Time) bool {
	return c.Kind == KindOAuth && !c.Expires.IsZero() && !now.Add(time.Minute).Before(c.Expires)
}

// Resolver is safe for concurrent use. It never caches OAuth access tokens:
// every lookup consults the engine's durable cross-process refresh fencing.
type Resolver struct {
	getenv            func(string) string
	mu                sync.Mutex
	invalid           map[string]string
	gateway           *Gateway
	gatewayArgs       []string
	gatewayPerAccount int
	backend           *resolverProcess
	resolveGate       chan struct{}
}

func NewResolver() *Resolver { return NewResolverEnv(os.Getenv) }

func NewResolverEnv(getenv func(string) string) *Resolver {
	return &Resolver{getenv: getenv, invalid: make(map[string]string), resolveGate: make(chan struct{}, 1)}
}

// SetProviderBases is called by a client before the first gateway request.
// Native configuration overrides are passed explicitly to the real engine.
func (r *Resolver) SetProviderBases(anthropic, openai, codex string) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.gateway != nil {
		return
	}
	r.gatewayArgs = nil
	for _, pair := range [][2]string{{Anthropic, anthropic}, {OpenAI, openai}, {"openai-codex", codex}} {
		if pair[1] != "" {
			r.gatewayArgs = append(r.gatewayArgs, "--base", pair[0]+"="+strings.TrimRight(pair[1], "/"))
		}
	}
}

// SetGatewayPerAccount preserves the native proxy's concurrency contract at
// the engine's actual selected credential, including across gateway processes.
func (r *Resolver) SetGatewayPerAccount(limit int) {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.gatewayPerAccount = limit
}

// HelperPath finds the shipped executable, never an unrelated omp on PATH.
func (r *Resolver) HelperPath() (string, error) {
	override := r.getenv("STING_AUTH_HELPER")
	if override != "" {
		return override, nil
	}
	p, err := os.Executable()
	if err != nil {
		return "", fmt.Errorf("auth: locating bundled sting-auth: %w", err)
	}
	return filepath.Join(filepath.Dir(p), "sting-auth"), nil
}

func (r *Resolver) environment(extra ...string) []string {
	values := make(map[string]string)
	for _, entry := range os.Environ() {
		key, _, _ := strings.Cut(entry, "=")
		values[key] = r.getenv(key)
	}
	for _, key := range []string{"HOME", "XDG_CONFIG_HOME", "CLAUDE_CONFIG_DIR", "CODEX_HOME", "STING_AUTH_STORE", "STING_AUTH_CONFIG", "STING_AUTH_BROKER_URL", "STING_AUTH_BROKER_TOKEN", "STING_ANTHROPIC_TOKEN_URL", "STING_OPENAI_TOKEN_URL"} {
		values[key] = r.getenv(key)
	}
	values["STING_AUTH_IMPORT_LEGACY"] = "1"
	for _, entry := range extra {
		key, value, _ := strings.Cut(entry, "=")
		values[key] = value
	}
	out := make([]string, 0, len(values))
	for key, value := range values {
		out = append(out, key+"="+value)
	}
	return out
}

func (r *Resolver) command(ctx context.Context, args []string, extra ...string) (*exec.Cmd, error) {
	path, err := r.HelperPath()
	if err != nil {
		return nil, err
	}
	cmd := exec.CommandContext(ctx, path, args...)
	cmd.Env = r.environment(extra...)
	cmd.WaitDelay = 2 * time.Second
	cmd.Cancel = func() error { return cmd.Process.Signal(os.Interrupt) }
	return cmd, nil
}

// CLI retains exec ownership for local helpers and runs the explicit host bridge
// natively. A bridge status is returned only after restoring terminal state and
// closing its connection; no guest helper is started in bridge mode.
func (r *Resolver) CLI(args []string) int {
	if r.getenv("STING_AUTH_BRIDGE_URL") != "" || r.getenv("STING_AUTH_BRIDGE_TOKEN") != "" {
		return r.runBridge(context.Background(), args, os.Stdin, os.Stdout, os.Stderr)
	}
	path, err := r.HelperPath()
	if err == nil {
		err = syscall.Exec(path, append([]string{path}, args...), r.environment())
	}
	fmt.Fprintln(os.Stderr, "sting-auth:", err)
	return 1
}

// Run forwards lifecycle commands, preserving the engine's interactive prompts,
// device-flow registry selection, exit status and cancellation behavior.
// Explicit bridge input must be a file, nil, or a bounded in-memory reader
// exposing Len: cancellation never closes caller IO or abandons a blocked read.
func (r *Resolver) Run(ctx context.Context, args []string, in io.Reader, out, diagnostic io.Writer) int {
	if r.getenv("STING_AUTH_BRIDGE_URL") != "" || r.getenv("STING_AUTH_BRIDGE_TOKEN") != "" {
		return r.runBridge(ctx, args, in, out, diagnostic)
	}
	cmd, err := r.command(ctx, args)
	if err != nil {
		fmt.Fprintln(diagnostic, err)
		return 1
	}
	cmd.Stdin, cmd.Stdout, cmd.Stderr = in, out, diagnostic
	err = cmd.Run()
	if err == nil {
		return 0
	}
	if ctx.Err() != nil {
		return 130
	}
	var exit *exec.ExitError
	if errors.As(err, &exit) {
		return exit.ExitCode()
	}
	fmt.Fprintln(diagnostic, "sting-auth:", err)
	return 1
}

func (r *Resolver) environmentKey(provider string) (string, string) {
	var names [2]string
	switch provider {
	case Anthropic:
		names = [2]string{"STING_ANTHROPIC_API_KEY", "ANTHROPIC_API_KEY"}
	case OpenAI:
		names = [2]string{"STING_OPENAI_API_KEY", "OPENAI_API_KEY"}
	default:
		key := strings.ToUpper(strings.ReplaceAll(strings.ReplaceAll(provider, "-", "_"), ".", "_")) + "_API_KEY"
		names = [2]string{"STING_" + key, key}
	}
	for _, name := range names {
		token := strings.TrimSpace(r.getenv(name))
		if token != "" {
			return token, name
		}
	}
	return "", ""
}

func (r *Resolver) envCredential(provider string) *Credential {
	token, name := r.environmentKey(provider)
	if token == "" {
		return nil
	}
	return &Credential{Provider: provider, Kind: KindAPIKey, Token: token, Source: "env:" + name}
}

func (r *Resolver) Get(ctx context.Context, provider string) (*Credential, error) {
	if provider == "" {
		return nil, errors.New("auth: missing provider")
	}
	c := r.envCredential(provider)
	if c != nil {
		return c, nil
	}
	all, err := r.resolve(ctx, provider, false)
	if err != nil {
		return nil, err
	}
	return all[0], nil
}

func (r *Resolver) All(ctx context.Context, provider string) ([]*Credential, error) {
	if provider == "" {
		return nil, errors.New("auth: missing provider")
	}
	// An explicit runtime environment key is a provider override, not another
	// pool member. It must not start or wait for the OAuth engine.
	c := r.envCredential(provider)
	if c != nil {
		return []*Credential{c}, nil
	}
	return r.resolve(ctx, provider, true)
}

func (r *Resolver) resolve(ctx context.Context, provider string, all bool) ([]*Credential, error) {
	if provider == "" {
		return nil, errors.New("auth: missing provider")
	}
	r.mu.Lock()
	rejected := r.invalid[provider]
	r.mu.Unlock()
	data, err := r.resolveIPC(ctx, resolverRequest{
		Provider: provider, All: all, Session: r.getenv("STING_AUTH_SESSION_ID"), RejectedToken: rejected,
	})
	if err != nil {
		return nil, err
	}
	defer clear(data)
	var out []*Credential
	if all {
		err = json.Unmarshal(data, &out)
	} else {
		var credential Credential
		err = json.Unmarshal(data, &credential)
		out = []*Credential{&credential}
	}
	if err != nil {
		return nil, errors.New("auth: invalid credential result from private resolver")
	}
	for _, c := range out {
		if c == nil || c.Token == "" || c.Provider == "" {
			return nil, errors.New("auth: helper returned an unusable credential")
		}
		if c.ExpiresMS > 0 {
			c.Expires = time.UnixMilli(c.ExpiresMS)
		}
	}
	if len(out) == 0 {
		return nil, ErrNoCredential
	}
	if rejected != "" {
		r.mu.Lock()
		if r.invalid[provider] == rejected {
			delete(r.invalid, provider)
		}
		r.mu.Unlock()
	}
	return out, nil
}

func ValidProvider(provider string) bool {
	if provider == "" {
		return false
	}
	for _, ch := range provider {
		if !(ch >= 'a' && ch <= 'z' || ch >= 'A' && ch <= 'Z' || ch >= '0' && ch <= '9' || ch == '-' || ch == '_' || ch == '.') {
			return false
		}
	}
	return true
}

// InvalidateToken sends a rejected access token only through owned private IPC,
// never argv or a gateway. The engine refreshes only if its current row matches.
func (r *Resolver) InvalidateToken(provider, token string) {
	r.mu.Lock()
	r.invalid[provider] = token
	r.mu.Unlock()
}

// Close releases both private backend processes. Closing owned stdin also
// makes helpers terminate when the host exits unexpectedly.
func (r *Resolver) Close() error {
	r.mu.Lock()
	g := r.gateway
	backend := r.backend
	r.gateway = nil
	r.backend = nil
	r.mu.Unlock()
	var backendErr, gatewayErr error
	if backend != nil {
		backendErr = backend.Close()
	}
	if g != nil {
		gatewayErr = g.Close()
	}
	return errors.Join(backendErr, gatewayErr)
}
