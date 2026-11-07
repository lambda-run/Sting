// Package h1 is a minimal HTTP/1.1 client for the model path: one request
// per connection, TLS from crypto/tls with system roots and SNI, chunked and
// content-length bodies, every line bounded. No net/http client is involved,
// so nothing buffers, retries or pools behind the caller's back.
package h1

import (
	"bufio"
	"bytes"
	"context"
	"crypto/tls"
	"errors"
	"fmt"
	"io"
	"net"
	"net/url"
	"strconv"
	"strings"
	"time"
)

// Limits on what a server may send before the body.
const (
	MaxHeaderLine  = 16 << 10 // one status or header line
	MaxHeaderBytes = 64 << 10 // all header lines together
	MaxHeaders     = 100
	readBuf        = 32 << 10
)

// ErrLineTooLong reports a status, header or chunk-size line over the limit.
var ErrLineTooLong = errors.New("h1: line too long")

// Header is an ordered list of name/value pairs. Names from responses are
// lowercased.
type Header [][2]string

// Get returns the first value of name (case-insensitive) or "".
func (h Header) Get(name string) string {
	for _, kv := range h {
		if strings.EqualFold(kv[0], name) {
			return kv[1]
		}
	}
	return ""
}

// Request is one HTTP request. Host, Content-Length and Connection headers
// are written by Do.
type Request struct {
	Method string
	URL    string
	Header Header
	Body   []byte
}

// Response is a status line, headers and a streaming body. Close it.
type Response struct {
	Status int
	Reason string
	Header Header
	Body   io.ReadCloser
}

// ConnectError wraps failures that happened before any origin request byte
// was written; callers may retry those.
type ConnectError struct{ Err error }

func (e *ConnectError) Error() string { return "connect: " + e.Err.Error() }
func (e *ConnectError) Unwrap() error { return e.Err }

// Client dials one connection per request.
type Client struct {
	// TLS overrides the TLS configuration (tests: custom roots). ServerName
	// is always set from the URL.
	TLS *tls.Config
	// AllowHTTP permits http:// URLs (base-URL overrides and tests only).
	AllowHTTP bool
	// DialTimeout bounds TCP connect, proxy CONNECT and TLS (default 30s).
	DialTimeout time.Duration
}

// Do sends req and returns once the response headers arrived. Cancelling
// ctx at any point closes the connection, which unblocks body reads.
func (c *Client) Do(ctx context.Context, req *Request) (*Response, error) {
	u, err := url.Parse(req.URL)
	if err != nil {
		return nil, &ConnectError{err}
	}
	port := u.Port()
	switch u.Scheme {
	case "https":
		if port == "" {
			port = "443"
		}
	case "http":
		if !c.AllowHTTP {
			return nil, &ConnectError{fmt.Errorf("h1: plain http not allowed for %s", u.Host)}
		}
		if port == "" {
			port = "80"
		}
	default:
		return nil, &ConnectError{fmt.Errorf("h1: unsupported scheme %q", u.Scheme)}
	}
	host := u.Hostname()
	proxy, err := proxyForURL(u)
	if err != nil {
		return nil, &ConnectError{err}
	}
	addr := net.JoinHostPort(host, port)
	dialAddr := addr
	if proxy != nil {
		dialAddr = proxy.address()
	}
	timeout := c.DialTimeout
	if timeout == 0 {
		timeout = 30 * time.Second
	}
	dctx, cancel := context.WithTimeout(ctx, timeout)
	defer cancel()
	d := net.Dialer{KeepAlive: 30 * time.Second}
	raw, err := d.DialContext(dctx, "tcp", dialAddr)
	if err != nil {
		return nil, &ConnectError{err}
	}
	stopDial := context.AfterFunc(dctx, func() { raw.Close() })
	defer stopDial()
	deadline, _ := dctx.Deadline()
	err = raw.SetDeadline(deadline)
	if err != nil {
		raw.Close()
		return nil, &ConnectError{err}
	}
	conn := raw
	if proxy != nil && u.Scheme == "https" {
		conn, err = proxy.connect(raw, addr)
		if err != nil {
			raw.Close()
			return nil, &ConnectError{ctxErr(dctx, err)}
		}
	}
	if u.Scheme == "https" {
		cfg := &tls.Config{}
		if c.TLS != nil {
			cfg = c.TLS.Clone()
		}
		cfg.ServerName = host
		cfg.NextProtos = []string{"http/1.1"}
		tc := tls.Client(conn, cfg)
		err = tc.HandshakeContext(dctx)
		if err != nil {
			raw.Close()
			return nil, &ConnectError{ctxErr(dctx, err)}
		}
		conn = tc
	}
	stopDial()
	err = conn.SetDeadline(time.Time{})
	if err != nil {
		conn.Close()
		return nil, &ConnectError{err}
	}
	stop := context.AfterFunc(ctx, func() { conn.Close() })
	path := u.RequestURI()
	if proxy != nil && u.Scheme == "http" {
		// Absolute-form is sent only to a plain HTTP proxy. Never serialize
		// URL userinfo or fragments into the request target.
		path = u.Scheme + "://" + u.Host + path
	}
	var b bytes.Buffer
	b.Grow(256 + len(req.Body))
	b.WriteString(req.Method)
	b.WriteByte(' ')
	b.WriteString(path)
	b.WriteString(" HTTP/1.1\r\nHost: ")
	b.WriteString(u.Host)
	b.WriteString("\r\n")
	for _, kv := range req.Header {
		if strings.EqualFold(kv[0], "Proxy-Authorization") {
			continue
		}
		b.WriteString(kv[0])
		b.WriteString(": ")
		b.WriteString(kv[1])
		b.WriteString("\r\n")
	}
	if proxy != nil && u.Scheme == "http" && proxy.authorization != "" {
		b.WriteString("Proxy-Authorization: ")
		b.WriteString(proxy.authorization)
		b.WriteString("\r\n")
	}
	if req.Body != nil || req.Method == "POST" {
		b.WriteString("Content-Length: ")
		b.WriteString(strconv.Itoa(len(req.Body)))
		b.WriteString("\r\n")
	}
	b.WriteString("Connection: close\r\n\r\n")
	b.Write(req.Body)
	_, err = conn.Write(b.Bytes())
	if err != nil {
		stop()
		conn.Close()
		return nil, ctxErr(ctx, err)
	}
	br := bufio.NewReaderSize(conn, readBuf)
	resp, err := readHead(br)
	if err == nil {
		err = ctx.Err()
	}
	if err != nil {
		stop()
		conn.Close()
		return nil, ctxErr(ctx, err)
	}
	body, err := bodyReader(resp, br, req.Method)
	if err != nil {
		stop()
		conn.Close()
		return nil, err
	}
	resp.Body = &closer{r: body, c: conn, stop: stop, ctx: ctx}
	return resp, nil
}

func ctxErr(ctx context.Context, err error) error {
	if ctx.Err() != nil {
		return ctx.Err()
	}
	// A socket deadline can fire just before the context's timer callback.
	deadline, ok := ctx.Deadline()
	if ok && !time.Now().Before(deadline) {
		return context.DeadlineExceeded
	}
	return err
}

type closer struct {
	r    io.Reader
	c    net.Conn
	stop func() bool
	ctx  context.Context
}

func (c *closer) Read(p []byte) (int, error) {
	err := c.ctx.Err()
	if err != nil {
		return 0, err
	}
	n, err := c.r.Read(p)
	// TLS shutdown caused by cancellation may surface as EOF rather than
	// a socket error. It is still cancellation, not a completed response.
	if err != nil && c.ctx.Err() != nil {
		err = c.ctx.Err()
	}
	return n, err
}

func (c *closer) Close() error {
	c.stop()
	return c.c.Close()
}

// ReadLine returns one line without its trailing CRLF or LF. The slice is
// valid until the next read on br. Lines longer than max fail with
// ErrLineTooLong.
func ReadLine(br *bufio.Reader, max int) ([]byte, error) {
	line, err := br.ReadSlice('\n')
	if err == bufio.ErrBufferFull || len(line) > max+2 {
		return nil, ErrLineTooLong
	}
	if err != nil {
		if err == io.EOF && len(line) > 0 {
			return nil, io.ErrUnexpectedEOF
		}
		return nil, err
	}
	line = line[:len(line)-1]
	if len(line) > 0 && line[len(line)-1] == '\r' {
		line = line[:len(line)-1]
	}
	if len(line) > max {
		return nil, ErrLineTooLong
	}
	return line, nil
}

func readHead(br *bufio.Reader) (*Response, error) {
	for {
		line, err := ReadLine(br, MaxHeaderLine)
		if err != nil {
			return nil, fmt.Errorf("h1: status line: %w", err)
		}
		resp, err := parseStatus(line)
		if err != nil {
			return nil, err
		}
		total := 0
		for {
			hl, err := ReadLine(br, MaxHeaderLine)
			if err != nil {
				return nil, fmt.Errorf("h1: header: %w", err)
			}
			if len(hl) == 0 {
				break
			}
			total += len(hl)
			if total > MaxHeaderBytes || len(resp.Header) >= MaxHeaders {
				return nil, errors.New("h1: response headers too large")
			}
			colon := bytes.IndexByte(hl, ':')
			if colon <= 0 {
				return nil, fmt.Errorf("h1: malformed header line %q", hl)
			}
			name := strings.ToLower(string(bytes.TrimSpace(hl[:colon])))
			resp.Header = append(resp.Header, [2]string{name, string(bytes.TrimSpace(hl[colon+1:]))})
		}
		// 1xx interim responses (100 Continue, 103 Early Hints) precede the
		// real one.
		if resp.Status >= 100 && resp.Status < 200 && resp.Status != 101 {
			continue
		}
		return resp, nil
	}
}

func parseStatus(line []byte) (*Response, error) {
	s := string(line)
	if !strings.HasPrefix(s, "HTTP/1.") || len(s) < 12 || s[8] != ' ' {
		return nil, fmt.Errorf("h1: malformed status line %q", s)
	}
	code, err := strconv.Atoi(s[9:12])
	if err != nil || code < 100 || code > 999 {
		return nil, fmt.Errorf("h1: malformed status code in %q", s)
	}
	return &Response{Status: code, Reason: strings.TrimSpace(s[12:])}, nil
}

func bodyReader(resp *Response, br *bufio.Reader, method string) (io.Reader, error) {
	if method == "HEAD" || resp.Status == 204 || resp.Status == 304 {
		return bytes.NewReader(nil), nil
	}
	te := resp.Header.Get("transfer-encoding")
	if te != "" {
		if !strings.EqualFold(strings.TrimSpace(te), "chunked") {
			return nil, fmt.Errorf("h1: unsupported transfer-encoding %q", te)
		}
		return &chunked{br: br}, nil
	}
	cl := resp.Header.Get("content-length")
	if cl != "" {
		n, err := strconv.ParseInt(cl, 10, 64)
		if err != nil || n < 0 {
			return nil, fmt.Errorf("h1: bad content-length %q", cl)
		}
		return &exact{r: br, n: n}, nil
	}
	return br, nil
}

// exact reads exactly n bytes and reports a short body as an error.
type exact struct {
	r io.Reader
	n int64
}

func (e *exact) Read(p []byte) (int, error) {
	if e.n <= 0 {
		return 0, io.EOF
	}
	if int64(len(p)) > e.n {
		p = p[:e.n]
	}
	n, err := e.r.Read(p)
	e.n -= int64(n)
	if err == io.EOF && e.n > 0 {
		err = io.ErrUnexpectedEOF
	}
	return n, err
}

// chunked decodes Transfer-Encoding: chunked (RFC 9112 section 7.1).
type chunked struct {
	br   *bufio.Reader
	left int64 // bytes left in the current chunk
	err  error
}

func (c *chunked) Read(p []byte) (int, error) {
	if c.err != nil {
		return 0, c.err
	}
	for c.left == 0 {
		line, err := ReadLine(c.br, 4096)
		if err != nil {
			c.err = chunkErr(err)
			return 0, c.err
		}
		semi := bytes.IndexByte(line, ';')
		if semi >= 0 {
			line = line[:semi]
		}
		size, err := strconv.ParseInt(string(bytes.TrimSpace(line)), 16, 64)
		if err != nil || size < 0 {
			c.err = fmt.Errorf("h1: bad chunk size %q", line)
			return 0, c.err
		}
		if size == 0 {
			// Trailer section ends with an empty line.
			for {
				tl, err := ReadLine(c.br, MaxHeaderLine)
				if err != nil {
					c.err = chunkErr(err)
					return 0, c.err
				}
				if len(tl) == 0 {
					break
				}
			}
			c.err = io.EOF
			return 0, io.EOF
		}
		c.left = size
	}
	if int64(len(p)) > c.left {
		p = p[:c.left]
	}
	n, err := c.br.Read(p)
	c.left -= int64(n)
	if c.left == 0 && err == nil {
		line, lerr := ReadLine(c.br, 0)
		if lerr != nil || len(line) != 0 {
			c.err = errors.New("h1: missing CRLF after chunk")
		}
	}
	if err == io.EOF {
		err = io.ErrUnexpectedEOF
	}
	if err != nil {
		c.err = err
	}
	return n, err
}

func chunkErr(err error) error {
	if err == io.EOF {
		return io.ErrUnexpectedEOF
	}
	return err
}
