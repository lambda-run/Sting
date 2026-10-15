package h1

import (
	"bufio"
	"context"
	"crypto/tls"
	"crypto/x509"
	"encoding/base64"
	"errors"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"net/url"
	"strings"
	"testing"
	"time"
)

func proxyEnvironment(t *testing.T, proxy string) {
	t.Helper()
	for _, name := range []string{"HTTP_PROXY", "http_proxy", "HTTPS_PROXY", "https_proxy", "NO_PROXY", "no_proxy", "REQUEST_METHOD"} {
		t.Setenv(name, "")
	}
	t.Setenv("HTTP_PROXY", proxy)
	t.Setenv("HTTPS_PROXY", proxy)
}

func localProxy(t *testing.T, handle func(net.Conn, *bufio.Reader, *http.Request)) string {
	t.Helper()
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { ln.Close() })
	go func() {
		for {
			conn, err := ln.Accept()
			if err != nil {
				return
			}
			go func() {
				defer conn.Close()
				br := bufio.NewReader(conn)
				req, err := http.ReadRequest(br)
				if err != nil {
					t.Errorf("reading proxy request: %v", err)
					return
				}
				handle(conn, br, req)
			}()
		}
	}()
	return "http://" + ln.Addr().String()
}

func tunnelProxy(t *testing.T, upstream string, observed chan<- *http.Request) string {
	t.Helper()
	return localProxy(t, func(conn net.Conn, br *bufio.Reader, req *http.Request) {
		observed <- req
		up, err := net.Dial("tcp", upstream)
		if err != nil {
			t.Errorf("dialing local origin: %v", err)
			return
		}
		defer up.Close()
		_, err = io.WriteString(conn, "HTTP/1.1 200 Connection established\r\n\r\n")
		if err != nil {
			return
		}
		go func() {
			io.Copy(up, br)
			up.Close()
		}()
		io.Copy(conn, up)
	})
}

func TestHTTPProxyAbsoluteForm(t *testing.T) {
	originRequests := make(chan *http.Request, 1)
	origin := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		body, _ := io.ReadAll(r.Body)
		if string(body) != "prompt" {
			t.Errorf("origin body = %q", body)
		}
		originRequests <- r
		w.Header().Set("Content-Type", "text/event-stream")
		io.WriteString(w, "data: first\n\n")
		w.(http.Flusher).Flush()
		io.WriteString(w, "data: [DONE]\n\n")
	}))
	defer origin.Close()
	seen := make(chan *http.Request, 1)
	proxy := localProxy(t, func(conn net.Conn, _ *bufio.Reader, req *http.Request) {
		seen <- req.Clone(context.Background())
		up, err := net.Dial("tcp", strings.TrimPrefix(origin.URL, "http://"))
		if err != nil {
			t.Errorf("dialing origin: %v", err)
			return
		}
		defer up.Close()
		req.Header.Del("Proxy-Authorization")
		err = req.Write(up)
		if err != nil {
			t.Errorf("forwarding request: %v", err)
			return
		}
		io.Copy(conn, up)
	})
	proxyEnvironment(t, strings.Replace(proxy, "http://", "http://user:p%40ss@", 1))
	client := &Client{AllowHTTP: true}
	resp, err := client.Do(context.Background(), &Request{Method: "POST", URL: "http://model.example/v1/chat?q=a%20b", Header: Header{{"Proxy-Authorization", "must-not-pass"}}, Body: []byte("prompt")})
	if err != nil {
		t.Fatal(err)
	}
	defer resp.Body.Close()
	body, err := io.ReadAll(resp.Body)
	if err != nil || string(body) != "data: first\n\ndata: [DONE]\n\n" {
		t.Fatalf("SSE body = %q, %v", body, err)
	}
	req := <-seen
	if req.RequestURI != "http://model.example/v1/chat?q=a%20b" || req.Host != "model.example" {
		t.Fatalf("proxy target = %q, Host = %q", req.RequestURI, req.Host)
	}
	wantAuth := "Basic " + base64.StdEncoding.EncodeToString([]byte("user:p@ss"))
	if req.Header.Get("Proxy-Authorization") != wantAuth {
		t.Fatalf("proxy authentication mismatch")
	}
	r := <-originRequests
	if r.RequestURI != "/v1/chat?q=a%20b" || r.Header.Get("Proxy-Authorization") != "" {
		t.Fatalf("origin target = %q, proxy auth present = %v", r.RequestURI, r.Header.Get("Proxy-Authorization") != "")
	}
}

func TestHTTPSProxyTunnelTLS(t *testing.T) {
	originRequests := make(chan *http.Request, 1)
	origin := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		body, _ := io.ReadAll(r.Body)
		if string(body) != "prompt" {
			t.Errorf("origin body = %q", body)
		}
		originRequests <- r
		w.Header().Set("Content-Type", "text/event-stream")
		io.WriteString(w, "data: secured\n\n")
		w.(http.Flusher).Flush()
		io.WriteString(w, "data: [DONE]\n\n")
	}))
	defer origin.Close()
	seen := make(chan *http.Request, 1)
	proxy := tunnelProxy(t, strings.TrimPrefix(origin.URL, "https://"), seen)
	proxyEnvironment(t, strings.Replace(proxy, "http://", "http://alice:secret@", 1))
	roots := x509.NewCertPool()
	roots.AddCert(origin.Certificate())
	client := &Client{TLS: &tls.Config{RootCAs: roots, ServerName: "ignored.invalid"}}
	resp, err := client.Do(context.Background(), &Request{Method: "POST", URL: "https://example.com:8443/v1/chat?stream=1", Header: Header{{"Authorization", "Bearer origin-only"}, {"Proxy-Authorization", "must-not-pass"}}, Body: []byte("prompt")})
	if err != nil {
		t.Fatal(err)
	}
	defer resp.Body.Close()
	body, err := io.ReadAll(resp.Body)
	if err != nil || string(body) != "data: secured\n\ndata: [DONE]\n\n" {
		t.Fatalf("SSE body = %q, %v", body, err)
	}
	connect := <-seen
	if connect.Method != "CONNECT" || connect.RequestURI != "example.com:8443" || connect.Host != "example.com:8443" {
		t.Fatalf("CONNECT = %s %q, Host = %q", connect.Method, connect.RequestURI, connect.Host)
	}
	if connect.Header.Get("Proxy-Authorization") != "Basic "+base64.StdEncoding.EncodeToString([]byte("alice:secret")) || connect.Header.Get("Authorization") != "" {
		t.Fatal("incorrect CONNECT credential scoping")
	}
	r := <-originRequests
	if r.RequestURI != "/v1/chat?stream=1" || r.Host != "example.com:8443" || r.Header.Get("Proxy-Authorization") != "" || r.Header.Get("Authorization") != "Bearer origin-only" || r.TLS.ServerName != "example.com" {
		t.Fatal("incorrect tunneled origin target, SNI, or credential scoping")
	}
}

func TestHTTPSProxyRejectsCertificate(t *testing.T) {
	origin := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		t.Error("unverified request reached origin")
	}))
	defer origin.Close()
	for _, tc := range []struct {
		name  string
		host  string
		trust bool
	}{
		{name: "untrusted root", host: "example.com"},
		{name: "wrong hostname", host: "wrong.invalid", trust: true},
	} {
		t.Run(tc.name, func(t *testing.T) {
			seen := make(chan *http.Request, 1)
			proxyEnvironment(t, tunnelProxy(t, strings.TrimPrefix(origin.URL, "https://"), seen))
			roots := x509.NewCertPool()
			if tc.trust {
				roots.AddCert(origin.Certificate())
			}
			client := &Client{TLS: &tls.Config{RootCAs: roots}}
			_, err := client.Do(context.Background(), &Request{Method: "GET", URL: "https://" + tc.host + "/"})
			var ce *ConnectError
			if !errors.As(err, &ce) {
				t.Fatalf("expected connect error, got %v", err)
			}
			if tc.trust {
				var hostname x509.HostnameError
				if !errors.As(err, &hostname) {
					t.Fatalf("expected hostname verification failure, got %v", err)
				}
			} else {
				var authority x509.UnknownAuthorityError
				if !errors.As(err, &authority) {
					t.Fatalf("expected root verification failure, got %v", err)
				}
			}
		})
	}
}

func TestProxyConnectFailureBounds(t *testing.T) {
	for _, tc := range []struct {
		name     string
		response string
		want     error
		text     string
	}{
		{name: "authentication", response: "HTTP/1.1 407 secret-proxy-password\r\nContent-Length: 999999999\r\n\r\n", text: "407"},
		{name: "line bound", response: "HTTP/1.1 200 OK\r\nX: " + strings.Repeat("a", MaxHeaderLine+1) + "\r\n\r\n", want: ErrLineTooLong},
		{name: "header bound", response: "HTTP/1.1 200 OK\r\n" + strings.Repeat("X: y\r\n", MaxHeaders+1) + "\r\n", text: "CONNECT response"},
		{name: "malformed", response: "secret-proxy-password\r\n\r\n", text: "CONNECT response"},
	} {
		t.Run(tc.name, func(t *testing.T) {
			proxy := localProxy(t, func(conn net.Conn, _ *bufio.Reader, _ *http.Request) {
				io.WriteString(conn, tc.response)
			})
			proxyEnvironment(t, proxy)
			_, err := (&Client{}).Do(context.Background(), &Request{Method: "GET", URL: "https://example.com/"})
			var ce *ConnectError
			if !errors.As(err, &ce) || (tc.want != nil && !errors.Is(err, tc.want)) || !strings.Contains(err.Error(), tc.text) || strings.Contains(err.Error(), "secret-proxy-password") {
				t.Fatalf("unexpected CONNECT failure: %v", err)
			}
		})
	}
}

func TestProxyConnectCancellationAndTimeout(t *testing.T) {
	for _, cancelRequest := range []bool{false, true} {
		name := "timeout"
		if cancelRequest {
			name = "cancellation"
		}
		t.Run(name, func(t *testing.T) {
			entered := make(chan struct{})
			closed := make(chan struct{})
			proxy := localProxy(t, func(conn net.Conn, br *bufio.Reader, _ *http.Request) {
				close(entered)
				io.Copy(io.Discard, br)
				close(closed)
			})
			proxyEnvironment(t, proxy)
			ctx, cancel := context.WithCancel(context.Background())
			defer cancel()
			client := &Client{DialTimeout: 100 * time.Millisecond}
			want := context.DeadlineExceeded
			if cancelRequest {
				client.DialTimeout = 5 * time.Second
				want = context.Canceled
				go func() { <-entered; cancel() }()
			}
			start := time.Now()
			_, err := client.Do(ctx, &Request{Method: "GET", URL: "https://example.com/"})
			var ce *ConnectError
			if !errors.As(err, &ce) || !errors.Is(err, want) || time.Since(start) > 2*time.Second {
				t.Fatalf("CONNECT error = %v after %v", err, time.Since(start))
			}
			select {
			case <-closed:
			case <-time.After(2 * time.Second):
				t.Fatal("CONNECT socket not closed")
			}
		})
	}
}

func TestProxyEnvironmentSelection(t *testing.T) {
	for _, tc := range []struct {
		name    string
		target  string
		noProxy string
		bypass  bool
	}{
		{name: "localhost", target: "https://localhost/", bypass: true},
		{name: "loopback", target: "https://127.4.3.2/", bypass: true},
		{name: "IPv6 loopback", target: "https://[::1]/", bypass: true},
		{name: "wildcard", target: "https://example.com/", noProxy: "*", bypass: true},
		{name: "domain", target: "https://example.com/", noProxy: "example.com", bypass: true},
		{name: "subdomain", target: "https://a.example.com/", noProxy: "example.com", bypass: true},
		{name: "domain boundary", target: "https://notexample.com/", noProxy: "example.com"},
		{name: "leading dot apex", target: "https://example.com/", noProxy: ".example.com"},
		{name: "leading dot subdomain", target: "https://a.example.com/", noProxy: ".example.com", bypass: true},
		{name: "star subdomain", target: "https://a.example.com/", noProxy: "*.example.com", bypass: true},
		{name: "default port", target: "https://example.com/", noProxy: "example.com:443", bypass: true},
		{name: "port mismatch", target: "https://example.com:8443/", noProxy: "example.com:443"},
		{name: "IP", target: "https://192.0.2.3/", noProxy: "192.0.2.3", bypass: true},
		{name: "CIDR", target: "https://192.0.2.3/", noProxy: "192.0.2.0/24", bypass: true},
		{name: "IPv6 CIDR", target: "https://[2001:db8::1]/", noProxy: "2001:db8::/32", bypass: true},
		{name: "IPv6 port", target: "https://[2001:db8::1]:8443/", noProxy: "[2001:db8::1]:8443", bypass: true},
		{name: "lowercase and whitespace", target: "https://A.EXAMPLE.COM/", noProxy: " other.invalid, EXAMPLE.COM ", bypass: true},
	} {
		t.Run(tc.name, func(t *testing.T) {
			proxyEnvironment(t, "http://upper.invalid:8080")
			t.Setenv("https_proxy", "http://lower.invalid:8081")
			t.Setenv("no_proxy", tc.noProxy)
			target, err := url.Parse(tc.target)
			if err != nil {
				t.Fatal(err)
			}
			p, err := proxyForURL(target)
			if err != nil || (p == nil) != tc.bypass {
				t.Fatalf("proxy = %v, error = %v, bypass want %v", p, err, tc.bypass)
			}
			if p != nil && p.address() != "upper.invalid:8080" {
				t.Fatal("uppercase proxy did not take precedence")
			}
		})
	}
	t.Run("environment read per request", func(t *testing.T) {
		proxyEnvironment(t, "")
		t.Setenv("https_proxy", "proxy.example:8080")
		target, _ := url.Parse("https://example.com/")
		p, err := proxyForURL(target)
		if err != nil || p == nil || p.address() != "proxy.example:8080" {
			t.Fatalf("lowercase proxy = %v, %v", p, err)
		}
		t.Setenv("no_proxy", "example.com")
		p, err = proxyForURL(target)
		if err != nil || p != nil {
			t.Fatalf("changed environment ignored: %v, %v", p, err)
		}
	})
	t.Run("CGI", func(t *testing.T) {
		proxyEnvironment(t, "http://proxy.example:8080")
		t.Setenv("REQUEST_METHOD", "GET")
		target, _ := url.Parse("http://example.com/")
		_, err := proxyForURL(target)
		if err == nil || !strings.Contains(err.Error(), "CGI") {
			t.Fatalf("CGI proxy error = %v", err)
		}
		target.Scheme = "https"
		_, err = proxyForURL(target)
		if err != nil {
			t.Fatalf("CGI should permit HTTPS_PROXY: %v", err)
		}
	})
	for _, value := range []string{"http://user:secret@", "http://user:secret@proxy:bad", "http://user:secret@proxy:65536", "http://user:secret@proxy:0", "http://user:secret@proxy/path", "https://user:secret@proxy", "socks5://user:secret@proxy", "http://user:%zz@proxy"} {
		t.Run("invalid "+strings.ReplaceAll(value, "secret", "redacted"), func(t *testing.T) {
			proxyEnvironment(t, value)
			_, err := (&Client{}).Do(context.Background(), &Request{Method: "GET", URL: "https://example.com/"})
			var ce *ConnectError
			if !errors.As(err, &ce) || strings.Contains(err.Error(), "secret") || strings.Contains(err.Error(), value) {
				t.Fatalf("invalid proxy should fail safely: %v", err)
			}
		})
	}
}

func TestHTTPSProxyCancellationPhases(t *testing.T) {
	for _, phase := range []string{"TLS", "headers", "body"} {
		t.Run(phase, func(t *testing.T) {
			entered := make(chan struct{})
			ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
			defer cancel()
			client := &Client{}
			if phase == "TLS" {
				proxyEnvironment(t, localProxy(t, func(conn net.Conn, br *bufio.Reader, _ *http.Request) {
					io.WriteString(conn, "HTTP/1.1 200 Connection established\r\n\r\n")
					_, err := br.Peek(1)
					if err == nil {
						close(entered)
					}
					io.Copy(io.Discard, br)
				}))
			} else {
				origin := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
					if phase == "body" {
						w.Header().Set("Content-Type", "text/event-stream")
						io.WriteString(w, "data: first\n\n")
						w.(http.Flusher).Flush()
					}
					close(entered)
					<-r.Context().Done()
				}))
				defer origin.Close()
				roots := x509.NewCertPool()
				roots.AddCert(origin.Certificate())
				client.TLS = &tls.Config{RootCAs: roots}
				proxyEnvironment(t, tunnelProxy(t, strings.TrimPrefix(origin.URL, "https://"), make(chan *http.Request, 1)))
			}
			if phase != "body" {
				go func() {
					select {
					case <-entered:
						cancel()
					case <-ctx.Done():
					}
				}()
			}
			resp, err := client.Do(ctx, &Request{Method: "GET", URL: "https://example.com/"})
			if phase == "body" {
				if err != nil {
					t.Fatal(err)
				}
				defer resp.Body.Close()
				first := make([]byte, len("data: first\n\n"))
				_, err = io.ReadFull(resp.Body, first)
				if err != nil {
					t.Fatal(err)
				}
				cancel()
				_, err = resp.Body.Read(first)
			}
			if !errors.Is(err, context.Canceled) {
				t.Fatalf("%s cancellation = %v", phase, err)
			}
			var ce *ConnectError
			if errors.As(err, &ce) != (phase == "TLS") {
				t.Fatalf("%s retry classification = %v", phase, err)
			}
		})
	}
}

func TestProxyLoopbackBypassStaysDirect(t *testing.T) {
	proxyEnvironment(t, "http://127.0.0.1:1")
	got := make(chan string, 1)
	origin := rawServer(t, "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok", got)
	resp, err := (&Client{AllowHTTP: true}).Do(context.Background(), &Request{
		Method: "GET",
		URL:    origin + "/direct",
		Header: Header{{"Proxy-Authorization", "must-not-pass"}},
	})
	if err != nil {
		t.Fatal(err)
	}
	defer resp.Body.Close()
	body, err := io.ReadAll(resp.Body)
	if err != nil || string(body) != "ok" {
		t.Fatalf("direct body = %q, %v", body, err)
	}
	head := <-got
	if !strings.HasPrefix(head, "GET /direct HTTP/1.1\r\n") || strings.Contains(strings.ToLower(head), "proxy-authorization") {
		t.Fatal("direct request changed target form or leaked proxy credentials")
	}
}
