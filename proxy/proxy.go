// Package proxy exposes Sting's credential routing to other programs
// (spec/protocol.md section 7): POST /v1/messages (Anthropic-compatible)
// and POST /v1/responses (OpenAI-compatible) are forwarded with injected
// credentials and streamed back unbuffered; GET /v1/usage reports running
// token totals per account. Several accounts per provider are used
// round-robin with a per-account concurrency limit and 429 backoff.
package proxy

import (
	"bytes"
	"context"
	"crypto/subtle"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/lambda-run/Sting/auth"
	"github.com/lambda-run/Sting/llm"
	"github.com/lambda-run/Sting/llm/h1"
)

// Limits.
const (
	MaxRequestBody  = 32 << 20 // client request bodies
	maxUsageLine    = 8 << 20  // longest SSE line inspected for usage
	defaultBackoff  = 30 * time.Second
	waitForSlot     = 2 * time.Minute
	maxErrorBody    = 1 << 20
	upstreamTimeout = 30 * time.Second // connect + response headers
)

// Options configure a Server.
type Options struct {
	// Token, when set, is required as "Authorization: Bearer <token>" or
	// "x-api-key: <token>" on every request.
	Token string
	// PerAccount bounds concurrent upstream requests per account
	// (default 4).
	PerAccount int
}

// Server is the proxy's http.Handler.
type Server struct {
	auth   *auth.Resolver
	bases  func(string) string
	client h1.Client
	opt    Options

	mu       sync.Mutex
	accounts map[string]*account // key: provider + "\x00" + source
	order    map[string][]*account
	next     map[string]int
	changed  chan struct{} // closed and replaced when a slot frees
}

// account is one credential's routing state and usage totals.
type account struct {
	provider string
	source   string
	id       string
	cred     *auth.Credential
	active   int
	until    time.Time // 429 backoff end

	Requests     int64
	Errors       int64
	RateLimited  int64
	InputTokens  int64
	OutputTokens int64
	CacheRead    int64
	CacheWrite   int64
}

// New builds a proxy over r. Upstream base URLs honor the same
// STING_*_BASE_URL overrides as the llm client.
func New(r *auth.Resolver, opt Options) *Server {
	if opt.PerAccount <= 0 {
		opt.PerAccount = 4
	}
	lc := llm.NewClient(r)
	s := &Server{auth: r, bases: lc.BaseURL, opt: opt,
		accounts: map[string]*account{}, order: map[string][]*account{}, next: map[string]int{}, changed: make(chan struct{})}
	for _, n := range []string{"anthropic", "openai", "codex"} {
		if strings.HasPrefix(s.bases(n), "http://") {
			s.client.AllowHTTP = true
		}
	}
	return s
}

// ServeHTTP routes the three endpoints.
func (s *Server) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	if s.opt.Token != "" && !s.authorized(r) {
		writeErr(w, http.StatusUnauthorized, "authentication_error", "missing or wrong proxy token")
		return
	}
	switch {
	case r.URL.Path == "/v1/messages" && r.Method == http.MethodPost:
		s.forward(w, r, auth.Anthropic)
	case r.URL.Path == "/v1/responses" && r.Method == http.MethodPost:
		s.forward(w, r, auth.OpenAI)
	case r.URL.Path == "/v1/usage" && r.Method == http.MethodGet:
		s.usage(w)
	default:
		writeErr(w, http.StatusNotFound, "not_found_error", "unknown endpoint "+r.Method+" "+r.URL.Path)
	}
}

func (s *Server) authorized(r *http.Request) bool {
	got := strings.TrimPrefix(r.Header.Get("Authorization"), "Bearer ")
	if got == "" {
		got = r.Header.Get("x-api-key")
	}
	return subtle.ConstantTimeCompare([]byte(got), []byte(s.opt.Token)) == 1
}

func writeErr(w http.ResponseWriter, status int, typ, msg string) {
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(status)
	b, _ := json.Marshal(map[string]any{"type": "error", "error": map[string]string{"type": typ, "message": msg}})
	w.Write(b)
}

// refresh syncs the account table with the resolver's current credentials.
func (s *Server) refresh(ctx context.Context, provider string) error {
	creds, err := s.auth.All(ctx, provider)
	if err != nil {
		return err
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	var order []*account
	for _, c := range creds {
		key := provider + "\x00" + c.Source
		a := s.accounts[key]
		if a == nil {
			a = &account{provider: provider, source: c.Source}
			s.accounts[key] = a
		}
		a.cred = c
		a.id = c.AccountID
		order = append(order, a)
	}
	s.order[provider] = order
	return nil
}

// acquire picks the next account round-robin that is not backing off and
// has a free slot, waiting for a slot when all are busy. It returns
// (nil, wait) when every account is backing off.
func (s *Server) acquire(ctx context.Context, provider string, skip map[*account]bool) (*account, time.Duration, error) {
	deadline := time.NewTimer(waitForSlot)
	defer deadline.Stop()
	for {
		s.mu.Lock()
		order := s.order[provider]
		now := time.Now()
		var soonest time.Duration = -1
		busy := false
		for i := range len(order) {
			idx := (s.next[provider] + i) % len(order)
			a := order[idx]
			if skip[a] {
				continue
			}
			if now.Before(a.until) {
				d := a.until.Sub(now)
				if soonest < 0 || d < soonest {
					soonest = d
				}
				continue
			}
			if a.active >= s.opt.PerAccount {
				busy = true
				continue
			}
			a.active++
			a.Requests++
			s.next[provider] = (idx + 1) % len(order)
			s.mu.Unlock()
			return a, 0, nil
		}
		changed := s.changed
		s.mu.Unlock()
		if !busy {
			if soonest < 0 {
				return nil, 0, errors.New("no usable account")
			}
			return nil, soonest, nil
		}
		select {
		case <-ctx.Done():
			return nil, 0, ctx.Err()
		case <-deadline.C:
			return nil, 0, errors.New("timed out waiting for a free account slot")
		case <-changed:
		}
	}
}

func (s *Server) release(a *account) {
	s.mu.Lock()
	a.active--
	close(s.changed)
	s.changed = make(chan struct{})
	s.mu.Unlock()
}

func (s *Server) forward(w http.ResponseWriter, r *http.Request, provider string) {
	body, err := io.ReadAll(http.MaxBytesReader(w, r.Body, MaxRequestBody))
	if err != nil {
		writeErr(w, http.StatusRequestEntityTooLarge, "invalid_request_error", err.Error())
		return
	}
	var obj map[string]json.RawMessage
	err = json.Unmarshal(body, &obj)
	if err != nil {
		writeErr(w, http.StatusBadRequest, "invalid_request_error", "body is not a JSON object")
		return
	}
	ctx := r.Context()
	err = s.refresh(ctx, provider)
	if err != nil {
		writeErr(w, http.StatusServiceUnavailable, "authentication_error", err.Error())
		return
	}
	skip := map[*account]bool{}
	reauthed := map[*account]bool{}
	for {
		a, wait, err := s.acquire(ctx, provider, skip)
		if err != nil {
			writeErr(w, http.StatusServiceUnavailable, "overloaded_error", err.Error())
			return
		}
		if a == nil {
			w.Header().Set("Retry-After", strconv.Itoa(int(wait.Seconds())+1))
			writeErr(w, http.StatusTooManyRequests, "rate_limit_error", "every account is rate limited")
			return
		}
		s.mu.Lock()
		cred := a.cred
		s.mu.Unlock()
		done, retry := s.try(w, r, provider, a, cred, obj)
		s.release(a)
		if done {
			return
		}
		switch retry {
		case retryRefresh:
			if reauthed[a] {
				skip[a] = true
				continue
			}
			reauthed[a] = true
			s.auth.InvalidateToken(provider, cred.Token)
			err = s.refresh(ctx, provider)
			if err != nil {
				writeErr(w, http.StatusServiceUnavailable, "authentication_error", err.Error())
				return
			}
		case retryOther:
			skip[a] = true
		}
	}
}

type retryKind int

const (
	retryNone    retryKind = iota
	retryRefresh           // 401 from upstream: refresh this account once
	retryOther             // 429: try another account
)

// try sends one upstream request with a's credentials. done reports that a
// response (success or final error) was written to w.
func (s *Server) try(w http.ResponseWriter, r *http.Request, provider string, a *account, cred *auth.Credential, obj map[string]json.RawMessage) (bool, retryKind) {
	ureq, err := s.upstreamRequest(r, provider, cred, obj)
	if err != nil {
		writeErr(w, http.StatusBadRequest, "invalid_request_error", err.Error())
		return true, retryNone
	}
	ctx, cancelHead := context.WithCancel(r.Context())
	defer cancelHead()
	headTimer := time.AfterFunc(upstreamTimeout, cancelHead)
	resp, err := s.client.Do(ctx, ureq)
	headTimer.Stop()
	if err != nil {
		s.count(a, func(a *account) { a.Errors++ })
		writeErr(w, http.StatusBadGateway, "api_error", "upstream: "+err.Error())
		return true, retryNone
	}
	defer resp.Body.Close()
	switch {
	case resp.Status == 401 && cred.Kind == auth.KindOAuth:
		io.Copy(io.Discard, io.LimitReader(resp.Body, maxErrorBody))
		return false, retryRefresh
	case resp.Status == 429:
		d := retryAfter(resp.Header)
		if d <= 0 {
			d = defaultBackoff
		}
		s.count(a, func(a *account) {
			a.RateLimited++
			a.until = time.Now().Add(d)
		})
		s.mu.Lock()
		others := 0
		for _, o := range s.order[provider] {
			if o != a && time.Now().After(o.until) {
				others++
			}
		}
		s.mu.Unlock()
		if others > 0 {
			io.Copy(io.Discard, io.LimitReader(resp.Body, maxErrorBody))
			return false, retryOther
		}
	}
	if resp.Status/100 != 2 {
		s.count(a, func(a *account) { a.Errors++ })
	}
	h := w.Header()
	for _, kv := range resp.Header {
		switch kv[0] {
		case "content-type", "retry-after", "retry-after-ms", "request-id", "x-request-id", "openai-processing-ms":
			h.Add(kv[0], kv[1])
		default:
			if strings.HasPrefix(kv[0], "anthropic-ratelimit-") || strings.HasPrefix(kv[0], "x-ratelimit-") || strings.HasPrefix(kv[0], "x-codex-") {
				h.Add(kv[0], kv[1])
			}
		}
	}
	h.Set("X-Sting-Account", a.source)
	w.WriteHeader(resp.Status)
	meter := &usageMeter{provider: provider}
	s.pipe(w, resp.Body, meter)
	s.count(a, func(a *account) {
		a.InputTokens += meter.in
		a.OutputTokens += meter.out
		a.CacheRead += meter.cacheRead
		a.CacheWrite += meter.cacheWrite
	})
	return true, retryNone
}

func (s *Server) count(a *account, fn func(*account)) {
	s.mu.Lock()
	fn(a)
	s.mu.Unlock()
}

// pipe copies body to w, flushing after every read so events reach the
// client as soon as the upstream sent them, and feeds the meter.
func (s *Server) pipe(w http.ResponseWriter, body io.Reader, m *usageMeter) {
	fl, _ := w.(http.Flusher)
	buf := make([]byte, 32<<10)
	for {
		n, err := body.Read(buf)
		if n > 0 {
			m.Write(buf[:n])
			_, werr := w.Write(buf[:n])
			if werr != nil {
				return
			}
			if fl != nil {
				fl.Flush()
			}
		}
		if err != nil {
			m.finish()
			return
		}
	}
}

// upstreamRequest rewrites the client's request for the provider and
// credential: client auth headers are dropped and replaced, Anthropic
// subscription requests get the Claude Code identity system block, Codex
// requests get the backend's body constraints.
func (s *Server) upstreamRequest(r *http.Request, provider string, cred *auth.Credential, obj map[string]json.RawMessage) (*h1.Request, error) {
	hdr := h1.Header{{"Content-Type", "application/json"}}
	accept := r.Header.Get("Accept")
	if accept != "" {
		hdr = append(hdr, [2]string{"Accept", accept})
	}
	body := obj
	var url string
	if provider == auth.Anthropic {
		version := r.Header.Get("anthropic-version")
		if version == "" {
			version = llm.AnthropicVersion
		}
		hdr = append(hdr, [2]string{"anthropic-version", version})
		hdr = append(hdr, llm.AnthropicAuth(cred, r.Header.Get("anthropic-beta"))...)
		if cred.Kind == auth.KindOAuth {
			sys, err := withIdentity(obj["system"])
			if err != nil {
				return nil, err
			}
			body = clone(obj)
			body["system"] = sys
		}
		url = s.bases("anthropic") + "/v1/messages"
	} else {
		hdr = append(hdr, llm.OpenAIAuth(cred)...)
		url = s.bases("openai") + "/v1/responses"
		if cred.Kind == auth.KindOAuth {
			var stream bool
			json.Unmarshal(obj["stream"], &stream)
			if !stream {
				return nil, errors.New("the ChatGPT subscription backend only streams; send \"stream\": true")
			}
			// Body constraints of the Codex backend: store false, no output
			// cap or sampling parameters, instructions present (OMP
			// ai/src/providers/openai-codex/request-transformer.ts:416-417,
			// :546-547; openai-codex-responses.ts:1560-1567; PIM
			// api/openai-codex-responses.ts:553-564, :1519).
			body = clone(obj)
			body["store"] = json.RawMessage("false")
			delete(body, "max_output_tokens")
			delete(body, "temperature")
			delete(body, "top_p")
			// The backend answers {"detail":"Input must be a list"} to the
			// string shorthand the public API accepts (observed live); wrap
			// it as one user message.
			var text string
			if json.Unmarshal(obj["input"], &text) == nil {
				msg, _ := json.Marshal([]map[string]string{{"role": "user", "content": text}})
				body["input"] = msg
			}
			_, ok := body["instructions"]
			if !ok {
				body["instructions"] = json.RawMessage(`"You are a helpful assistant."`)
			}
			url = s.bases("codex") + "/responses"
		}
	}
	data, err := json.Marshal(body)
	if err != nil {
		return nil, err
	}
	return &h1.Request{Method: "POST", URL: url, Header: hdr, Body: data}, nil
}

func clone(m map[string]json.RawMessage) map[string]json.RawMessage {
	out := make(map[string]json.RawMessage, len(m)+1)
	for k, v := range m {
		out[k] = v
	}
	return out
}

// withIdentity prepends the Claude Code identity block to a Messages API
// "system" value (string or block array), unless it is already first.
func withIdentity(raw json.RawMessage) (json.RawMessage, error) {
	id := map[string]string{"type": "text", "text": llm.ClaudeCodeIdentity}
	var blocks []json.RawMessage
	idb, _ := json.Marshal(id)
	blocks = append(blocks, idb)
	trimmed := bytes.TrimSpace(raw)
	switch {
	case len(trimmed) == 0 || string(trimmed) == "null":
	case trimmed[0] == '"':
		var s string
		err := json.Unmarshal(trimmed, &s)
		if err != nil {
			return nil, err
		}
		if s != "" {
			b, _ := json.Marshal(map[string]string{"type": "text", "text": s})
			blocks = append(blocks, b)
		}
	case trimmed[0] == '[':
		var in []json.RawMessage
		err := json.Unmarshal(trimmed, &in)
		if err != nil {
			return nil, err
		}
		if len(in) > 0 {
			var first struct {
				Text string `json:"text"`
			}
			json.Unmarshal(in[0], &first)
			if first.Text == llm.ClaudeCodeIdentity {
				return raw, nil
			}
		}
		blocks = append(blocks, in...)
	default:
		return nil, errors.New("system must be a string or an array of blocks")
	}
	return json.Marshal(blocks)
}

func retryAfter(h h1.Header) time.Duration {
	v := h.Get("retry-after-ms")
	ms, err := strconv.ParseFloat(v, 64)
	if v != "" && err == nil && ms > 0 {
		return time.Duration(ms * float64(time.Millisecond))
	}
	v = h.Get("retry-after")
	secs, err := strconv.ParseFloat(v, 64)
	if v != "" && err == nil && secs > 0 {
		return time.Duration(secs * float64(time.Second))
	}
	return 0
}

// AccountUsage is one row of GET /v1/usage.
type AccountUsage struct {
	Provider     string `json:"provider"`
	Account      string `json:"account"`
	AccountID    string `json:"account_id,omitempty"`
	Active       int    `json:"active"`
	Requests     int64  `json:"requests"`
	Errors       int64  `json:"errors"`
	RateLimited  int64  `json:"rate_limited"`
	BackoffMS    int64  `json:"backoff_ms,omitempty"`
	InputTokens  int64  `json:"input_tokens"`
	OutputTokens int64  `json:"output_tokens"`
	CacheRead    int64  `json:"cache_read_tokens"`
	CacheWrite   int64  `json:"cache_write_tokens"`
}

// Usage returns the running totals, ordered by provider then account.
func (s *Server) Usage() []AccountUsage {
	s.mu.Lock()
	defer s.mu.Unlock()
	now := time.Now()
	var out []AccountUsage
	for _, p := range []string{auth.Anthropic, auth.OpenAI} {
		for _, a := range s.order[p] {
			u := AccountUsage{Provider: a.provider, Account: a.source, AccountID: a.id, Active: a.active,
				Requests: a.Requests, Errors: a.Errors, RateLimited: a.RateLimited,
				InputTokens: a.InputTokens, OutputTokens: a.OutputTokens, CacheRead: a.CacheRead, CacheWrite: a.CacheWrite}
			if now.Before(a.until) {
				u.BackoffMS = a.until.Sub(now).Milliseconds()
			}
			out = append(out, u)
		}
	}
	return out
}

func (s *Server) usage(w http.ResponseWriter) {
	w.Header().Set("Content-Type", "application/json")
	b, _ := json.Marshal(map[string]any{"accounts": s.Usage()})
	w.Write(b)
}

// IsLoopback reports whether a listen address binds only loopback.
func IsLoopback(addr string) bool {
	host, _, err := net.SplitHostPort(addr)
	if err != nil {
		return false
	}
	if host == "localhost" {
		return true
	}
	ip := net.ParseIP(host)
	return ip != nil && ip.IsLoopback()
}

// Serve listens on addr until ctx is done. A non-loopback addr requires a
// token.
func Serve(ctx context.Context, addr string, s *Server) error {
	if !IsLoopback(addr) && s.opt.Token == "" {
		return fmt.Errorf("proxy: %s is not loopback; --token is required", addr)
	}
	ln, err := net.Listen("tcp", addr)
	if err != nil {
		return err
	}
	return ServeListener(ctx, ln, s)
}

// ServeListener serves on ln until ctx is done.
func ServeListener(ctx context.Context, ln net.Listener, s *Server) error {
	hs := &http.Server{Handler: s, ReadHeaderTimeout: 30 * time.Second}
	go func() {
		<-ctx.Done()
		sctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer cancel()
		hs.Shutdown(sctx)
	}()
	err := hs.Serve(ln)
	if errors.Is(err, http.ErrServerClosed) {
		return nil
	}
	return err
}
