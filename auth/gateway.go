package auth

import (
	"bufio"
	"context"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/url"
	"os"
	"os/exec"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"
)

// Gateway owns one private engine subprocess. The capability never enters
// arguments, static assets, public response headers, or account/list output.
type Gateway struct {
	url       string
	token     string
	sessionID string
	cmd       *exec.Cmd
	stdin     io.WriteCloser
	done      chan struct{}
	err       error
	client    *http.Client
	closeOnce sync.Once
}

// GatewayConfigured opts every model route into an explicit host bridge. This
// is used by native ELF frontends inside the browser's Linux guest.
func (r *Resolver) GatewayConfigured() bool {
	return r.getenv("STING_AUTH_GATEWAY_URL") != ""
}
func (r *Resolver) Gateway(ctx context.Context) (*Gateway, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.gateway != nil {
		select {
		case <-r.gateway.done:
			r.gateway.stdin.Close()
			r.gateway = nil
		default:
			return r.gateway, nil
		}
	}
	endpoint := r.getenv("STING_AUTH_GATEWAY_URL")
	if endpoint != "" {
		u, err := url.Parse(endpoint)
		if err != nil {
			return nil, errors.New("auth: invalid configured gateway URL")
		}
		ip := net.ParseIP(u.Hostname())
		local := u.Hostname() == "localhost" || ip.IsLoopback() || ip.IsPrivate()
		if (u.Scheme != "https" && (u.Scheme != "http" || !local)) || u.Host == "" || u.User != nil || u.RawQuery != "" || u.Fragment != "" {
			return nil, errors.New("auth: configured gateway requires HTTPS or a private/loopback host bridge")
		}
		token := r.getenv("STING_AUTH_GATEWAY_TOKEN")
		if token == "" {
			return nil, errors.New("auth: configured gateway requires STING_AUTH_GATEWAY_TOKEN")
		}
		g := &Gateway{url: strings.TrimRight(endpoint, "/"), token: token, sessionID: r.getenv("STING_AUTH_SESSION_ID"), done: make(chan struct{}), client: gatewayClient()}
		r.gateway = g
		return g, nil
	}
	var secret [32]byte
	_, randomErr := rand.Read(secret[:])
	if randomErr != nil {
		return nil, fmt.Errorf("auth: gateway capability: %w", randomErr)
	}
	g := &Gateway{token: hex.EncodeToString(secret[:]), sessionID: r.getenv("STING_AUTH_SESSION_ID"), done: make(chan struct{})}
	args := append([]string{"serve", "--listen", "127.0.0.1:0", "--token-env", "STING_AUTH_GATEWAY_TOKEN", "--stdio-lifetime"}, r.gatewayArgs...)
	if r.gatewayPerAccount > 0 {
		args = append(args, "--per-account", strconv.Itoa(r.gatewayPerAccount))
	}
	cmd, err := r.command(context.Background(), args, "STING_AUTH_GATEWAY_TOKEN="+g.token)
	if err != nil {
		return nil, err
	}
	cmd.SysProcAttr = &syscall.SysProcAttr{Setpgid: true}
	g.cmd = cmd
	g.stdin, err = cmd.StdinPipe()
	if err != nil {
		return nil, err
	}
	stdout, err := cmd.StdoutPipe()
	if err != nil {
		g.stdin.Close()
		return nil, err
	}
	cmd.Stderr = os.Stderr
	err = cmd.Start()
	if err != nil {
		g.stdin.Close()
		stdout.Close()
		return nil, fmt.Errorf("auth: starting bundled gateway: %w", err)
	}
	go func() {
		g.err = cmd.Wait()
		close(g.done)
	}()
	ready := make(chan error, 1)
	go func() {
		reader := bufio.NewReaderSize(stdout, 64<<10)
		line, err := reader.ReadSlice('\n')
		if err != nil {
			ready <- fmt.Errorf("auth: gateway readiness: %w", err)
			return
		}
		var message struct {
			URL string `json:"url"`
		}
		err = json.Unmarshal(line, &message)
		if err != nil {
			ready <- errors.New("auth: gateway returned invalid readiness JSON")
			return
		}
		u, err := url.Parse(message.URL)
		if err != nil || u.Scheme != "http" || u.User != nil || u.RawQuery != "" || u.Fragment != "" || (u.Path != "" && u.Path != "/") || !net.ParseIP(u.Hostname()).IsLoopback() {
			ready <- errors.New("auth: gateway returned a non-loopback address")
			return
		}
		port, err := strconv.Atoi(u.Port())
		if err != nil || port < 1 || port > 65535 {
			ready <- errors.New("auth: gateway returned an invalid port")
			return
		}
		g.url = strings.TrimRight(message.URL, "/")
		ready <- nil
		io.Copy(io.Discard, reader)
	}()
	timer := time.NewTimer(60 * time.Second)
	defer timer.Stop()
	select {
	case err = <-ready:
	case <-ctx.Done():
		err = ctx.Err()
	case <-timer.C:
		err = errors.New("auth: gateway startup exceeded sixty seconds")
	case <-g.done:
		err = fmt.Errorf("auth: gateway exited before readiness: %v", g.err)
	}
	if err != nil {
		g.Close()
		return nil, err
	}
	g.client = gatewayClient()
	r.gateway = g
	return g, nil
}

func gatewayClient() *http.Client {
	transport := &http.Transport{
		Proxy:               nil,
		DialContext:         (&net.Dialer{Timeout: 15 * time.Second, KeepAlive: 30 * time.Second}).DialContext,
		MaxIdleConnsPerHost: 8,
		IdleConnTimeout:     90 * time.Second,
	}
	return &http.Client{Transport: transport, CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }}
}

// Do issues only relative routes on this private gateway. Incoming proxy
// authorization and Origin are never forwarded into its trust boundary.
func (g *Gateway) Do(ctx context.Context, method, path string, body io.Reader) (*http.Response, error) {
	return g.DoHeaders(ctx, method, path, body, 60*time.Second)
}

// DoHeaders bounds header delivery independently of streaming body lifetime.
func (g *Gateway) DoHeaders(ctx context.Context, method, path string, body io.Reader, wait time.Duration) (*http.Response, error) {
	if !strings.HasPrefix(path, "/v1/") || strings.ContainsAny(path, "\r\n?#") {
		return nil, errors.New("auth: invalid gateway route")
	}
	child, cancel := context.WithCancelCause(ctx)
	timeout := fmt.Errorf("auth: gateway sent no response headers within %s", wait)
	timer := time.AfterFunc(wait, func() { cancel(timeout) })
	req, err := http.NewRequestWithContext(child, method, g.url+path, body)
	if err != nil {
		timer.Stop()
		cancel(nil)
		return nil, err
	}
	req.Header.Set("Authorization", "Bearer "+g.token)
	req.Header.Set("Content-Type", "application/json")
	if g.sessionID != "" {
		req.Header.Set("X-Session-Id", g.sessionID)
	}
	resp, err := g.client.Do(req)
	timer.Stop()
	if err != nil {
		cancel(nil)
		return nil, err
	}
	resp.Body = &gatewayBody{ReadCloser: resp.Body, cancel: cancel}
	return resp, nil
}

type gatewayBody struct {
	io.ReadCloser
	cancel context.CancelCauseFunc
}

func (body *gatewayBody) Close() error {
	body.cancel(nil)
	return body.ReadCloser.Close()
}

func (g *Gateway) Close() error {
	g.closeOnce.Do(func() {
		if g.client != nil {
			g.client.CloseIdleConnections()
		}
		if g.cmd == nil {
			return
		}
		closeHelperProcessGroup(g.cmd, g.stdin, g.done)
	})
	return g.err
}
