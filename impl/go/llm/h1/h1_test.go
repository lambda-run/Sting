package h1

import (
	"bufio"
	"context"
	"errors"
	"io"
	"net"
	"strings"
	"testing"
	"time"
)

// rawServer answers every connection with resp (written in tiny pieces)
// after reading the request head, and records the request.
func rawServer(t *testing.T, resp string, got chan<- string) string {
	t.Helper()
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { ln.Close() })
	go func() {
		for {
			c, err := ln.Accept()
			if err != nil {
				return
			}
			go func() {
				defer c.Close()
				br := bufio.NewReader(c)
				var req strings.Builder
				for {
					line, err := br.ReadString('\n')
					req.WriteString(line)
					if err != nil || line == "\r\n" {
						break
					}
				}
				if got != nil {
					got <- req.String()
				}
				for i := 0; i < len(resp); i += 3 {
					end := min(i+3, len(resp))
					c.Write([]byte(resp[i:end]))
				}
			}()
		}
	}()
	return "http://" + ln.Addr().String()
}

func do(t *testing.T, url string) (*Response, error) {
	t.Helper()
	c := &Client{AllowHTTP: true}
	return c.Do(context.Background(), &Request{Method: "POST", URL: url + "/x?q=1", Header: Header{{"X-A", "b"}}, Body: []byte("hi")})
}

func TestChunkedAcrossBoundaries(t *testing.T) {
	got := make(chan string, 1)
	url := rawServer(t, "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nX-Y: z\r\n\r\n5;ext=1\r\nhello\r\n7\r\n, world\r\n0\r\nTrailer: v\r\n\r\n", got)
	resp, err := do(t, url)
	if err != nil {
		t.Fatal(err)
	}
	defer resp.Body.Close()
	b, err := io.ReadAll(resp.Body)
	if err != nil || string(b) != "hello, world" {
		t.Fatalf("body %q err %v", b, err)
	}
	if resp.Status != 200 || resp.Header.Get("X-y") != "z" {
		t.Fatalf("status %d headers %v", resp.Status, resp.Header)
	}
	req := <-got
	for _, want := range []string{"POST /x?q=1 HTTP/1.1\r\n", "Host: 127.0.0.1:", "X-A: b\r\n", "Content-Length: 2\r\n", "Connection: close\r\n"} {
		if !strings.Contains(req, want) {
			t.Errorf("request missing %q:\n%s", want, req)
		}
	}
}

func TestContentLengthShortBody(t *testing.T) {
	url := rawServer(t, "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nabc", nil)
	resp, err := do(t, url)
	if err != nil {
		t.Fatal(err)
	}
	defer resp.Body.Close()
	_, err = io.ReadAll(resp.Body)
	if !errors.Is(err, io.ErrUnexpectedEOF) {
		t.Fatalf("got %v, want unexpected EOF", err)
	}
}

func TestTruncatedChunk(t *testing.T) {
	url := rawServer(t, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\na\r\nabc", nil)
	resp, err := do(t, url)
	if err != nil {
		t.Fatal(err)
	}
	defer resp.Body.Close()
	_, err = io.ReadAll(resp.Body)
	if !errors.Is(err, io.ErrUnexpectedEOF) {
		t.Fatalf("got %v", err)
	}
}

func TestHeaderLineBound(t *testing.T) {
	url := rawServer(t, "HTTP/1.1 200 OK\r\nX: "+strings.Repeat("a", MaxHeaderLine+10)+"\r\n\r\n", nil)
	_, err := do(t, url)
	if !errors.Is(err, ErrLineTooLong) {
		t.Fatalf("got %v", err)
	}
}

func TestPlainHTTPRefusedByDefault(t *testing.T) {
	c := &Client{}
	_, err := c.Do(context.Background(), &Request{Method: "GET", URL: "http://127.0.0.1:1/"})
	var ce *ConnectError
	if !errors.As(err, &ce) || !strings.Contains(err.Error(), "plain http") {
		t.Fatalf("got %v", err)
	}
}

func TestCancelUnblocksBodyRead(t *testing.T) {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer ln.Close()
	go func() {
		c, err := ln.Accept()
		if err != nil {
			return
		}
		defer c.Close()
		bufio.NewReader(c).ReadString('\n')
		c.Write([]byte("HTTP/1.1 200 OK\r\n\r\npartial"))
		time.Sleep(5 * time.Second)
	}()
	ctx, cancel := context.WithCancel(context.Background())
	c := &Client{AllowHTTP: true}
	resp, err := c.Do(ctx, &Request{Method: "GET", URL: "http://" + ln.Addr().String() + "/"})
	if err != nil {
		t.Fatal(err)
	}
	defer resp.Body.Close()
	buf := make([]byte, 7)
	io.ReadFull(resp.Body, buf)
	time.AfterFunc(50*time.Millisecond, cancel)
	start := time.Now()
	_, err = resp.Body.Read(buf)
	if !errors.Is(err, context.Canceled) || time.Since(start) > 2*time.Second {
		t.Fatalf("got %v after %v", err, time.Since(start))
	}
}
