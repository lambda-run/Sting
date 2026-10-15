package h1

import (
	"bufio"
	"encoding/base64"
	"errors"
	"fmt"
	"io"
	"net"
	"net/url"
	"os"
	"strconv"
	"strings"
)

// Read the environment for each request, rather than net/http's process-wide
// cached ProxyFromEnvironment state. This also respects Env-local changes.
func proxyForURL(target *url.URL) (*httpProxy, error) {
	key := "HTTPS_PROXY"
	if target.Scheme == "http" {
		key = "HTTP_PROXY"
	}
	value := proxyEnv(key)
	if value == "" {
		return nil, nil
	}
	if key == "HTTP_PROXY" && os.Getenv("REQUEST_METHOD") != "" {
		return nil, errors.New("h1: refusing HTTP_PROXY in a CGI environment")
	}
	p, err := parseProxy(value)
	if err != nil {
		return nil, err
	}
	if bypassProxy(target, proxyEnv("NO_PROXY")) {
		return nil, nil
	}
	return p, nil
}

func proxyEnv(key string) string {
	value := os.Getenv(key)
	if value != "" {
		return value
	}
	return os.Getenv(strings.ToLower(key))
}

type httpProxy struct {
	host          string
	port          string
	authorization string
}

func parseProxy(value string) (*httpProxy, error) {
	if !strings.Contains(value, "://") {
		value = "http://" + value
	}
	u, err := url.Parse(value)
	if err != nil {
		// url.Parse errors include the input, which can contain credentials.
		return nil, errors.New("h1: malformed proxy URL")
	}
	if u.Scheme != "http" {
		return nil, errors.New("h1: unsupported proxy scheme (only http is supported)")
	}
	if u.Hostname() == "" || strings.ContainsAny(u.Host, " \t\r\n") || (u.Path != "" && u.Path != "/") || u.RawQuery != "" || u.ForceQuery || u.Fragment != "" {
		return nil, errors.New("h1: malformed proxy URL")
	}
	if strings.Count(u.Host, ":") > 1 && !strings.HasPrefix(u.Host, "[") {
		return nil, errors.New("h1: malformed proxy host")
	}
	port := u.Port()
	if port == "" {
		if strings.HasSuffix(u.Host, ":") {
			return nil, errors.New("h1: malformed proxy port")
		}
		port = "80"
	}
	n, err := strconv.Atoi(port)
	if err != nil || n < 1 || n > 65535 {
		return nil, errors.New("h1: malformed proxy port")
	}
	p := &httpProxy{host: u.Hostname(), port: port}
	if u.User != nil {
		password, _ := u.User.Password()
		p.authorization = "Basic " + base64.StdEncoding.EncodeToString([]byte(u.User.Username()+":"+password))
	}
	return p, nil
}

func (p *httpProxy) address() string { return net.JoinHostPort(p.host, p.port) }

func bypassProxy(target *url.URL, noProxy string) bool {
	host := strings.ToLower(target.Hostname())
	ip := net.ParseIP(host)
	if host == "localhost" || (ip != nil && ip.IsLoopback()) {
		return true
	}
	port := target.Port()
	if port == "" {
		port = "443"
		if target.Scheme == "http" {
			port = "80"
		}
	}
	for _, entry := range strings.Split(noProxy, ",") {
		entry = strings.ToLower(strings.TrimSpace(entry))
		if entry == "" {
			continue
		}
		if entry == "*" {
			return true
		}
		_, network, err := net.ParseCIDR(entry)
		if err == nil {
			if ip != nil && network.Contains(ip) {
				return true
			}
			continue
		}
		pattern := entry
		h, p, err := net.SplitHostPort(entry)
		if err == nil {
			if p != port {
				continue
			}
			pattern = h
		} else if strings.HasPrefix(entry, "[") && strings.HasSuffix(entry, "]") {
			pattern = entry[1 : len(entry)-1]
		}
		address := net.ParseIP(pattern)
		if address != nil {
			if ip != nil && ip.Equal(address) {
				return true
			}
			continue
		}
		if ip != nil {
			continue
		}
		if strings.HasPrefix(pattern, "*.") {
			pattern = pattern[1:]
		}
		if strings.HasPrefix(pattern, ".") {
			if strings.HasSuffix(host, pattern) {
				return true
			}
		} else if host == pattern || strings.HasSuffix(host, "."+pattern) {
			return true
		}
	}
	return false
}

// proxyHeadError keeps untrusted proxy response lines out of diagnostics,
// while retaining error identity (bounds, deadlines and cancellation).
type proxyHeadError struct{ err error }

func (e *proxyHeadError) Error() string { return "h1: reading proxy CONNECT response" }
func (e *proxyHeadError) Unwrap() error { return e.err }

type bufferedConn struct {
	net.Conn
	r *bufio.Reader
}

func (c *bufferedConn) Read(p []byte) (int, error) { return c.r.Read(p) }

func (p *httpProxy) connect(conn net.Conn, authority string) (net.Conn, error) {
	var b strings.Builder
	b.WriteString("CONNECT ")
	b.WriteString(authority)
	b.WriteString(" HTTP/1.1\r\nHost: ")
	b.WriteString(authority)
	b.WriteString("\r\n")
	if p.authorization != "" {
		b.WriteString("Proxy-Authorization: ")
		b.WriteString(p.authorization)
		b.WriteString("\r\n")
	}
	b.WriteString("\r\n")
	_, err := io.WriteString(conn, b.String())
	if err != nil {
		return nil, err
	}
	br := bufio.NewReaderSize(conn, readBuf)
	resp, err := readHead(br)
	if err != nil {
		return nil, &proxyHeadError{err}
	}
	if resp.Status < 200 || resp.Status >= 300 {
		return nil, fmt.Errorf("h1: proxy CONNECT returned HTTP %d", resp.Status)
	}
	if br.Buffered() != 0 {
		return &bufferedConn{Conn: conn, r: br}, nil
	}
	return conn, nil
}
