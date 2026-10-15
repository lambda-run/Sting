// Package llm streams one model turn from Anthropic (Messages API) or OpenAI
// (Responses API, including the ChatGPT-subscription Codex backend) over a
// hand-written HTTP/1.1 + SSE client (spec/protocol.md section 6).
//
// Stream emits types.Delta as text arrives and types.ToolCall only once a
// call is complete and its arguments parsed as a JSON object; partial
// argument fragments never leave the adapter. Retries happen only before the
// response started streaming.
package llm

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"strconv"
	"strings"
	"time"

	"github.com/lambda-run/Sting/auth"
	"github.com/lambda-run/Sting/llm/h1"
	"github.com/lambda-run/Sting/types"
)

// MaxToolArgs bounds one tool call's accumulated argument bytes.
const MaxToolArgs = 1 << 20

// Retry policy (spec section 6): at most maxRetries retries, exponential
// backoff from 500 ms, retry-after honored up to maxRetryWait.
const (
	maxRetries   = 3
	baseBackoff  = 500 * time.Millisecond
	maxRetryWait = 60 * time.Second
)

// Turn is one finished (or, with an error, partial) model turn.
type Turn struct {
	Message types.Message
	Done    types.Done
}

// Error codes.
const (
	CodeNetwork   = "network"     // connect / transport failure
	CodeHTTP      = "http"        // non-2xx response (Status set)
	CodeAuth      = "auth"        // no usable credential or 401/403
	CodeRateLimit = "rate_limit"  // 429
	CodeOverload  = "overloaded"  // 529 or provider overloaded_error
	CodeStream    = "stream"      // failure after streaming started
	CodeToolArgs  = "tool_args"   // tool arguments not a JSON object or too large
	CodeCancelled = "cancelled"   // ctx done
	CodeProvider  = "provider"    // provider-reported error event
	CodeBadModel  = "bad_request" // request could not be built
)

// Error is every failure Stream returns.
type Error struct {
	Code      string
	Message   string
	Status    int  // HTTP status when one was received
	Retryable bool // the agent loop may retry the whole call
	// RetryAfter is the provider's requested wait, when it sent one.
	RetryAfter       time.Duration
	UpstreamAttempts *types.UpstreamAttempts `json:"upstream_attempts,omitempty"`
}

func (e *Error) Error() string {
	if e.Status != 0 {
		return fmt.Sprintf("llm: %s (HTTP %d): %s", e.Code, e.Status, e.Message)
	}
	return fmt.Sprintf("llm: %s: %s", e.Code, e.Message)
}

// Bases are the provider base URLs (spec/config.md providers.*.base_url;
// the Codex default is codex-rs/model-provider-info/src/lib.rs:80
// CHATGPT_CODEX_BASE_URL, "/responses" appended as in
// codex-api/src/endpoint/responses.rs:139).
type Bases struct {
	Anthropic, OpenAI, Codex string
}

// Client streams model calls. Safe for concurrent use.
type Client struct {
	auth  *auth.Resolver
	http  h1.Client
	bases map[string]string
	sleep func(context.Context, time.Duration) error
}

// NewClient returns a client for the given base URLs (trailing slashes
// dropped); plain http:// is allowed only when a base URL asks for it.
func NewClient(r *auth.Resolver, b Bases) *Client {
	r.SetProviderBases(b.Anthropic, b.OpenAI, b.Codex)
	c := &Client{auth: r, bases: map[string]string{}, sleep: sleepCtx}
	for k, v := range map[string]string{"anthropic": b.Anthropic, "openai": b.OpenAI, "codex": b.Codex} {
		v = strings.TrimRight(v, "/")
		c.bases[k] = v
		if strings.HasPrefix(v, "http://") {
			c.http.AllowHTTP = true
		}
	}
	return c
}

// Close stops the private helper gateway, if this client started one.
func (c *Client) Close() error {
	return c.auth.Close()
}

func sleepCtx(ctx context.Context, d time.Duration) error {
	t := time.NewTimer(d)
	defer t.Stop()
	select {
	case <-ctx.Done():
		return ctx.Err()
	case <-t.C:
		return nil
	}
}

// SplitModel splits "provider/model".
func SplitModel(m string) (provider, model string, err error) {
	provider, model, ok := strings.Cut(m, "/")
	if !ok || provider == "" || model == "" {
		return "", "", &Error{Code: CodeBadModel, Message: fmt.Sprintf("model %q is not provider/<id>", m)}
	}
	return provider, model, nil
}

// adapter builds requests and parses streams for one provider.
type adapter interface {
	request(base string, cred *auth.Credential) (*h1.Request, error)
	parse(ctx context.Context, body io.Reader, emit func(types.Body)) (Turn, error)
}

// Stream performs one model call. On error the returned Turn holds whatever
// was received before the failure.
func (c *Client) Stream(ctx context.Context, req types.ModelRequest, emit func(types.Body)) (Turn, error) {
	provider, model, err := SplitModel(req.Model)
	if err != nil {
		return Turn{}, err
	}
	if emit == nil {
		emit = func(types.Body) {}
	}
	if provider != auth.Anthropic && provider != auth.OpenAI || c.auth.GatewayConfigured() {
		return c.gatewayStream(ctx, req, emit)
	}
	refreshed := false
	for attempt := 0; ; attempt++ {
		cred, err := c.auth.Get(ctx, provider)
		if err != nil {
			if ctx.Err() != nil {
				return Turn{}, cancelled(ctx)
			}
			return Turn{}, &Error{Code: CodeAuth, Message: err.Error()}
		}
		var ad adapter
		base := c.bases[provider]
		if provider == auth.Anthropic {
			ad = &anthropicStream{req: req, model: model}
		} else {
			if cred.Kind == auth.KindOAuth {
				base = c.bases["codex"]
			}
			ad = &openaiStream{req: req, model: model, codex: cred.Kind == auth.KindOAuth}
		}
		hreq, err := ad.request(base, cred)
		if err != nil {
			return Turn{}, err
		}
		resp, err := c.http.Do(ctx, hreq)
		if err != nil {
			if ctx.Err() != nil {
				return Turn{}, cancelled(ctx)
			}
			var ce *h1.ConnectError
			if errors.As(err, &ce) && attempt < maxRetries {
				err = c.sleep(ctx, backoff(attempt))
				if err != nil {
					return Turn{}, cancelled(ctx)
				}
				continue
			}
			return Turn{}, &Error{Code: CodeNetwork, Message: err.Error(), Retryable: errors.As(err, &ce)}
		}
		if resp.Status != 200 {
			e := httpError(resp)
			resp.Body.Close()
			if ctx.Err() != nil {
				return Turn{}, cancelled(ctx)
			}
			if resp.Status == 401 && !refreshed && cred.Kind == auth.KindOAuth {
				// spec section 7: refresh on 401, once.
				refreshed = true
				c.auth.InvalidateToken(provider, cred.Token)
				continue
			}
			if e.Retryable && attempt < maxRetries && e.RetryAfter <= maxRetryWait {
				wait := e.RetryAfter
				if wait == 0 {
					wait = backoff(attempt)
				}
				err = c.sleep(ctx, wait)
				if err != nil {
					return Turn{}, cancelled(ctx)
				}
				continue
			}
			return Turn{}, e
		}
		turn, err := ad.parse(ctx, resp.Body, emit)
		resp.Body.Close()
		actualProvider := cred.Provider
		reportedProvider := resp.Header.Get("x-sting-provider")
		if auth.ValidProvider(reportedProvider) {
			actualProvider = reportedProvider
		}
		if actualProvider != provider && actualProvider != "" {
			_, actualModel, valid := strings.Cut(turn.Done.Model, "/")
			if valid {
				turn.Done.Model = actualProvider + "/" + actualModel
			}
		}
		if err != nil && ctx.Err() != nil {
			return turn, cancelled(ctx)
		}
		return turn, err
	}
}

func cancelled(ctx context.Context) *Error {
	return &Error{Code: CodeCancelled, Message: context.Cause(ctx).Error()}
}

func backoff(attempt int) time.Duration {
	return baseBackoff << attempt
}

// httpError turns a non-200 response into an Error, reading at most 64 KiB
// of the body for the provider's message.
func httpError(resp *h1.Response) *Error {
	body, _ := io.ReadAll(io.LimitReader(resp.Body, 64<<10))
	e := &Error{Code: CodeHTTP, Status: resp.Status, Message: providerMessage(body)}
	switch {
	case resp.Status == 401 || resp.Status == 403:
		e.Code = CodeAuth
	case resp.Status == 429:
		e.Code = CodeRateLimit
		e.Retryable = true
	case resp.Status == 529:
		e.Code = CodeOverload
		e.Retryable = true
	case resp.Status >= 500:
		e.Retryable = true
	case resp.Status == 408 || resp.Status == 409:
		e.Retryable = true
	}
	e.RetryAfter = retryAfter(resp.Header)
	// Codex subscription quota: {"error":{"type":"usage_limit_reached",
	// "resets_at":<unix>}} (openai/codex codex-rs/codex-api/src/
	// api_bridge.rs:181-233). Waiting is pointless; codex-rs does not retry
	// it either (model-provider-info/src/lib.rs:455).
	if resp.Status == 429 && (strings.Contains(string(body), "usage_limit_reached") || strings.Contains(string(body), "usage_not_included") || strings.Contains(string(body), "insufficient_quota")) {
		e.Retryable = false
	}
	return e
}

// retryAfter reads retry-after-ms or retry-after (seconds or HTTP date).
func retryAfter(h h1.Header) time.Duration {
	v := h.Get("retry-after-ms")
	if v != "" {
		ms, err := strconv.ParseFloat(v, 64)
		if err == nil && ms >= 0 {
			return time.Duration(ms * float64(time.Millisecond))
		}
	}
	v = h.Get("retry-after")
	if v == "" {
		return 0
	}
	secs, err := strconv.ParseFloat(v, 64)
	if err == nil && secs >= 0 {
		return time.Duration(secs * float64(time.Second))
	}
	t, err := time.Parse(time.RFC1123, v)
	if err == nil {
		d := time.Until(t)
		if d > 0 {
			return d
		}
	}
	return 0
}

// providerMessage extracts {"error":{"message"}} / {"detail"} or returns the
// trimmed body.
func providerMessage(body []byte) string {
	var e struct {
		Error struct {
			Type    string `json:"type"`
			Code    any    `json:"code"`
			Message string `json:"message"`
		} `json:"error"`
		Detail any `json:"detail"`
	}
	err := json.Unmarshal(body, &e)
	if err == nil {
		if e.Error.Message != "" {
			if e.Error.Type != "" {
				return e.Error.Type + ": " + e.Error.Message
			}
			return e.Error.Message
		}
		if e.Error.Type != "" {
			return e.Error.Type
		}
		s, ok := e.Detail.(string)
		if ok && s != "" {
			return s
		}
	}
	s := strings.TrimSpace(string(body))
	if len(s) > 2000 {
		s = s[:2000] + "…"
	}
	return s
}

// gateArgs validates accumulated tool arguments: at most MaxToolArgs bytes
// and a JSON object. It returns the compact form.
func gateArgs(name string, args []byte) (json.RawMessage, error) {
	if len(args) > MaxToolArgs {
		return nil, &Error{Code: CodeToolArgs, Message: fmt.Sprintf("tool %s arguments exceed %d bytes", name, MaxToolArgs)}
	}
	trimmed := strings.TrimSpace(string(args))
	if trimmed == "" {
		trimmed = "{}"
	}
	if trimmed[0] != '{' || !json.Valid([]byte(trimmed)) {
		return nil, &Error{Code: CodeToolArgs, Message: fmt.Sprintf("tool %s arguments are not a JSON object", name)}
	}
	var buf bytes.Buffer
	buf.Grow(len(trimmed))
	err := json.Compact(&buf, []byte(trimmed))
	if err != nil {
		return nil, &Error{Code: CodeToolArgs, Message: err.Error()}
	}
	return buf.Bytes(), nil
}

// appendBounded appends p to dst unless the result would exceed MaxToolArgs.
func appendBounded(dst []byte, p string, name string) ([]byte, error) {
	if len(dst)+len(p) > MaxToolArgs {
		return dst, &Error{Code: CodeToolArgs, Message: fmt.Sprintf("tool %s arguments exceed %d bytes", name, MaxToolArgs)}
	}
	return append(dst, p...), nil
}

func streamErr(err error) error {
	var e *Error
	if errors.As(err, &e) {
		return e
	}
	if errors.Is(err, io.EOF) || errors.Is(err, io.ErrUnexpectedEOF) {
		return &Error{Code: CodeStream, Message: "stream ended before the turn completed"}
	}
	return &Error{Code: CodeStream, Message: err.Error()}
}

// BaseURL returns the base URL for "anthropic", "openai" or "codex".
func (c *Client) BaseURL(name string) string { return c.bases[name] }
