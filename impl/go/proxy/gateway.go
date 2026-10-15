package proxy

import (
	"bytes"
	"context"
	"encoding/json"
	"io"
	"net/http"
	"strings"
	"time"
)

// gatewayForward terminates the public proxy trust boundary, then uses the
// private capability only on the host bridge. The upstream engine owns provider
// selection, account leases, grants, affinity, usage and custom transports.
func (s *Server) gatewayForward(w http.ResponseWriter, r *http.Request, obj map[string]json.RawMessage, provider string, rec *RequestLog) {
	if obj == nil {
		body, err := io.ReadAll(http.MaxBytesReader(w, r.Body, MaxRequestBody))
		if err != nil {
			writeErr(w, http.StatusRequestEntityTooLarge, "invalid_request_error", err.Error())
			return
		}
		err = json.Unmarshal(body, &obj)
		if err != nil || obj == nil {
			writeErr(w, http.StatusBadRequest, "invalid_request_error", "body is not a JSON object")
			return
		}
	}
	json.Unmarshal(obj["model"], &rec.Model)
	json.Unmarshal(obj["stream"], &rec.Stream)
	rec.Provider = provider
	requestProvider, _, namespaced := strings.Cut(rec.Model, "/")
	if namespaced {
		rec.Provider = requestProvider
	}
	if provider != "" {
		var model string
		json.Unmarshal(obj["model"], &model)
		if !strings.Contains(model, "/") {
			obj["model"], _ = json.Marshal(provider + "/" + model)
		}
	}
	body, err := json.Marshal(obj)
	if err != nil {
		writeErr(w, http.StatusBadRequest, "invalid_request_error", err.Error())
		return
	}
	gateway, err := s.auth.Gateway(r.Context())
	if err != nil {
		writeErr(w, http.StatusServiceUnavailable, "authentication_error", err.Error())
		return
	}
	ctx := r.Context()
	wait := s.opt.StreamHeaderTimeout
	if !rec.Stream {
		var cancel context.CancelFunc
		ctx, cancel = context.WithTimeout(ctx, s.opt.NonStreamTimeout)
		defer cancel()
		wait = s.opt.NonStreamTimeout
	}
	resp, err := gateway.DoHeaders(ctx, r.Method, r.URL.Path, bytes.NewReader(body), wait)
	if err != nil {
		writeErr(w, http.StatusBadGateway, "api_error", err.Error())
		return
	}
	defer resp.Body.Close()
	for name, values := range resp.Header {
		lower := strings.ToLower(name)
		if lower == "content-type" || lower == "retry-after" || lower == "retry-after-ms" || lower == "request-id" || lower == "x-request-id" || lower == "x-sting-account" || lower == "x-sting-provider" || strings.HasPrefix(lower, "x-ratelimit-") || strings.HasPrefix(lower, "anthropic-ratelimit-") {
			for _, value := range values {
				w.Header().Add(name, value)
			}
		}
	}
	rec.Account = resp.Header.Get("X-Sting-Account")
	actualProvider := resp.Header.Get("X-Sting-Provider")
	if actualProvider != "" {
		rec.Provider = actualProvider
	}
	key := rec.Provider + "\x00" + rec.Account
	s.mu.Lock()
	acct := s.accounts[key]
	if acct == nil {
		acct = &account{provider: rec.Provider, source: rec.Account}
		s.accounts[key] = acct
		s.order[rec.Provider] = append(s.order[rec.Provider], acct)
	}
	acct.Requests++
	if resp.StatusCode >= 400 {
		acct.Errors++
	}
	s.mu.Unlock()
	wireProvider := "openai"
	if r.URL.Path == "/v1/messages" {
		wireProvider = "anthropic"
	}
	contentType := resp.Header.Get("Content-Type")
	meter := &usageMeter{provider: wireProvider, sse: strings.Contains(contentType, "text/event-stream"), ndjson: strings.Contains(contentType, "application/x-ndjson")}
	w.WriteHeader(resp.StatusCode)
	s.pipe(w, resp.Body, meter)
	s.count(acct, func(a *account) {
		a.InputTokens += meter.in
		a.OutputTokens += meter.out
		a.CacheRead += meter.cacheRead
		a.CacheWrite += meter.cacheWrite
	})
	rec.InputTokens, rec.OutputTokens, rec.CacheRead, rec.CacheWrite = meter.in, meter.out, meter.cacheRead, meter.cacheWrite
	rec.UpstreamAttempts = meter.upstreamAttempts
}

func (s *Server) loggedGateway(w http.ResponseWriter, r *http.Request) {
	rec := &RequestLog{StartNS: time.Now().UnixNano(), Path: r.URL.Path}
	lw := &logWriter{ResponseWriter: w}
	s.gatewayForward(lw, r, nil, "", rec)
	rec.EndNS = time.Now().UnixNano()
	rec.Status = lw.status
	rec.FirstByteNS = lw.first
	s.log.add(*rec)
}
