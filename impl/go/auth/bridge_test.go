package auth

import (
	"bufio"
	"bytes"
	"context"
	"crypto/sha1"
	"encoding/base64"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"strconv"
	"strings"
	"syscall"
	"testing"
	"time"
	"unsafe"

	"github.com/lambda-run/Sting/term"
)

const fixtureCapability = "isolated-native-bridge-capability"

func fixtureFrame(w io.Writer, opcode byte, final bool, payload []byte) error {
	first := opcode
	if final {
		first |= 128
	}
	header := []byte{first, byte(len(payload))}
	if len(payload) >= 126 {
		header = []byte{first, 126, byte(len(payload) >> 8), byte(len(payload))}
	}
	{
		err := bridgeWrite(w, header)
		if err != nil {
			return err
		}
	}
	return bridgeWrite(w, payload)
}

func fixtureClientFrame(r io.Reader) (byte, []byte, error) {
	var h [2]byte
	{
		_, err := io.ReadFull(r, h[:])
		if err != nil {
			return 0, nil, err
		}
	}
	if h[1]&128 == 0 {
		return 0, nil, fmt.Errorf("client did not mask frame")
	}
	n := int(h[1] & 127)
	if n == 126 {
		var length [2]byte
		{
			_, err := io.ReadFull(r, length[:])
			if err != nil {
				return 0, nil, err
			}
		}
		n = int(binary.BigEndian.Uint16(length[:]))
	}
	if n > 65535 || n == 127 {
		return 0, nil, fmt.Errorf("fixture frame exceeds bound")
	}
	var mask [4]byte
	{
		_, err := io.ReadFull(r, mask[:])
		if err != nil {
			return 0, nil, err
		}
	}
	payload := make([]byte, n)
	{
		_, err := io.ReadFull(r, payload)
		if err != nil {
			return 0, nil, err
		}
	}
	for i := range payload {
		payload[i] ^= mask[i%4]
	}
	return h[0] & 15, payload, nil
}

func fixtureBridge(t *testing.T, callback func(net.Conn, *bufio.ReadWriter) error) (string, <-chan error) {
	t.Helper()
	done := make(chan error, 1)
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Header.Get("Authorization") != "Bearer "+fixtureCapability {
			http.Error(w, "capability rejected", 401)
			done <- fmt.Errorf("missing bearer capability")
			return
		}
		conn, rw, err := w.(http.Hijacker).Hijack()
		if err != nil {
			done <- err
			return
		}
		defer conn.Close()
		conn.SetDeadline(time.Now().Add(5 * time.Second))
		digest := sha1.Sum([]byte(r.Header.Get("Sec-WebSocket-Key") + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"))
		fmt.Fprintf(rw, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: keep-alive, Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n", base64.StdEncoding.EncodeToString(digest[:]))
		{
			err := rw.Flush()
			if err != nil {
				done <- err
				return
			}
		}
		done <- callback(conn, rw)
	}))
	t.Cleanup(server.Close)
	return "ws" + strings.TrimPrefix(server.URL, "http") + "/auth/terminal", done
}

func fixtureResolver(endpoint string) *Resolver {
	return NewResolverEnv(func(key string) string {
		switch key {
		case "STING_AUTH_BRIDGE_URL":
			return endpoint
		case "STING_AUTH_BRIDGE_TOKEN":
			return fixtureCapability
		case "STING_AUTH_HELPER":
			return "/must-not-launch-a-helper"
		}
		return ""
	})
}

func TestBridgeSemanticBoundary(t *testing.T) {
	for _, args := range [][]string{{"providers", "--json"}, {"login", "fake-provider", "--headless"}, {"logout", "fake-provider", "--account", "fake-account"}, {"accounts"}, {"usage"}, {"check", "fake-provider"}} {
		{
			_, err := bridgeArguments(args)
			if err != nil {
				t.Errorf("rejected semantic args %q: %v", args, err)
			}
		}
	}
	for _, args := range [][]string{{}, {"resolve", "fake-provider"}, {"resolve-server"}, {"serve"}, {"providers", "--base", "http://localhost"}, {"login"}, {"logout", "fake-provider", "--all", "--account", "id"}, {"providers", "--json", "--json"}, {"logout", "fake-provider", "--account", "../id"}, {"logout", "fake-provider", "--account", "bad\nvalue"}, {"check", "-bad"}} {
		{
			_, err := bridgeArguments(args)
			if err == nil {
				t.Errorf("accepted nonsemantic args %q", args)
			}
		}
	}
}

func TestBridgeFragmentationControlAndOwnership(t *testing.T) {
	endpoint, done := fixtureBridge(t, func(conn net.Conn, rw *bufio.ReadWriter) error {
		op, data, err := fixtureClientFrame(rw)
		if err != nil {
			return err
		}
		var start struct {
			Type       string
			Argv       []string
			Cols, Rows int
		}
		{
			err := json.Unmarshal(data, &start)
			if err != nil {
				return err
			}
		}
		if op != 1 || start.Type != "start" || strings.Join(start.Argv, " ") != "providers --json" || start.Cols != 80 || start.Rows != 24 {
			return fmt.Errorf("invalid start: %s", data)
		}
		output := []byte(`{"type":"stdout","data":"aG9zdC1vdXRwdXQK"}`)
		{
			err := fixtureFrame(conn, 1, false, output[:12])
			if err != nil {
				return err
			}
		}
		{
			err := fixtureFrame(conn, 9, true, []byte("ping"))
			if err != nil {
				return err
			}
		}
		op, pong, err := fixtureClientFrame(rw)
		if err != nil {
			return err
		}
		if op != 10 || string(pong) != "ping" {
			return fmt.Errorf("invalid pong")
		}
		{
			err := fixtureFrame(conn, 0, true, output[12:])
			if err != nil {
				return err
			}
		}
		{
			err := fixtureFrame(conn, 1, true, []byte(`{"type":"exit","code":7}`))
			if err != nil {
				return err
			}
		}
		var b [1]byte
		_, err = conn.Read(b[:])
		if err != io.EOF {
			return fmt.Errorf("connection retained after exit: %v", err)
		}
		return nil
	})
	input, writer, err := os.Pipe()
	if err != nil {
		t.Fatal(err)
	}
	defer input.Close()
	defer writer.Close()
	var output, diagnostic bytes.Buffer
	status := fixtureResolver(endpoint).Run(context.Background(), []string{"providers", "--json"}, input, &output, &diagnostic)
	if status != 7 || output.String() != "host-output\n" || diagnostic.Len() != 0 {
		t.Fatalf("status=%d output=%q diagnostic=%q", status, output.String(), diagnostic.String())
	}
	{
		_, err := writer.Write([]byte("still-owned-by-caller"))
		if err != nil {
			t.Fatalf("client closed caller input: %v", err)
		}
	}
	{
		err := <-done
		if err != nil {
			t.Fatal(err)
		}
	}
}

func TestBridgeCancellationWhileUpgrading(t *testing.T) {
	accepted := make(chan struct{})
	closed := make(chan error, 1)
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		conn, _, err := w.(http.Hijacker).Hijack()
		if err != nil {
			closed <- err
			return
		}
		defer conn.Close()
		close(accepted)
		conn.SetReadDeadline(time.Now().Add(5 * time.Second))
		var b [1]byte
		_, err = conn.Read(b[:])
		closed <- err
	}))
	defer server.Close()
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	status := make(chan int, 1)
	var diagnostic bytes.Buffer
	go func() {
		status <- fixtureResolver("ws"+strings.TrimPrefix(server.URL, "http")).Run(ctx, []string{"providers"}, nil, io.Discard, &diagnostic)
	}()
	<-accepted
	cancel()
	{
		code := <-status
		if code != 130 {
			t.Fatalf("cancel status=%d diagnostic=%s", code, diagnostic.String())
		}
	}
	{
		err := <-closed
		if err != io.EOF {
			t.Fatalf("socket retained after cancellation: %v", err)
		}
	}
}

func TestBridgeRejectsUntrustedTLS(t *testing.T) {
	server := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { t.Error("untrusted TLS reached authenticated HTTP") }))
	defer server.Close()
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	{
		socket, err := dialBridge(ctx, "wss"+strings.TrimPrefix(server.URL, "https"), fixtureCapability)
		if err == nil {
			socket.Close()
			t.Fatal("accepted an untrusted certificate")
		}
	}
}

func TestBridgeRejectsFramesAndPrematureEOF(t *testing.T) {
	for _, frame := range [][]byte{{0x81, 0x80}, {0x82, 0}, {0x80, 0}, {0x09, 0}, {0x81, 127, 0, 0, 0, 0, 0, 0x20, 0, 0}} {
		conn, peer := net.Pipe()
		socket := &bridgeSocket{Conn: conn, reader: bufio.NewReader(conn)}
		go func(data []byte) { bridgeWrite(peer, data); peer.Close() }(frame)
		{
			_, err := socket.message()
			if err == nil {
				t.Errorf("accepted invalid frame %x", frame)
			}
		}
		conn.Close()
	}
	endpoint, done := fixtureBridge(t, func(conn net.Conn, rw *bufio.ReadWriter) error { _, _, err := fixtureClientFrame(rw); return err })
	var output, diagnostic bytes.Buffer
	{
		code := fixtureResolver(endpoint).Run(context.Background(), []string{"providers"}, nil, &output, &diagnostic)
		if code != 1 || diagnostic.Len() == 0 {
			t.Fatalf("premature EOF reported success: %d %s", code, diagnostic.String())
		}
	}
	{
		err := <-done
		if err != nil {
			t.Fatal(err)
		}
	}
}

func TestBridgeRawCtrlCDimensionsAndRestore(t *testing.T) {
	master, err := os.OpenFile("/dev/ptmx", os.O_RDWR|syscall.O_NOCTTY, 0)
	if err != nil {
		t.Skip("no PTY:", err)
	}
	defer master.Close()
	var unlock int32
	{
		_, _, errno := syscall.Syscall(syscall.SYS_IOCTL, master.Fd(), syscall.TIOCSPTLCK, uintptr(unsafe.Pointer(&unlock)))
		if errno != 0 {
			t.Fatal(errno)
		}
	}
	var number uint32
	{
		_, _, errno := syscall.Syscall(syscall.SYS_IOCTL, master.Fd(), syscall.TIOCGPTN, uintptr(unsafe.Pointer(&number)))
		if errno != 0 {
			t.Fatal(errno)
		}
	}
	slave, err := os.OpenFile("/dev/pts/"+strconv.Itoa(int(number)), os.O_RDWR|syscall.O_NOCTTY, 0)
	if err != nil {
		t.Fatal(err)
	}
	defer slave.Close()
	original, err := term.GetTermios(int(slave.Fd()))
	if err != nil {
		t.Fatal(err)
	}
	{
		err := term.SetSize(int(slave.Fd()), 33, 101)
		if err != nil {
			t.Fatal(err)
		}
	}
	endpoint, done := fixtureBridge(t, func(conn net.Conn, rw *bufio.ReadWriter) error {
		_, data, err := fixtureClientFrame(rw)
		if err != nil {
			return err
		}
		var start struct{ Cols, Rows int }
		{
			err := json.Unmarshal(data, &start)
			if err != nil {
				return err
			}
		}
		if start.Cols != 101 || start.Rows != 33 {
			return fmt.Errorf("terminal dimensions lost: %s", data)
		}
		_, data, err = fixtureClientFrame(rw)
		if err != nil {
			return err
		}
		var input struct{ Type, Data string }
		{
			err := json.Unmarshal(data, &input)
			if err != nil {
				return err
			}
		}
		if input.Type != "stdin" || input.Data != "Aw==" {
			return fmt.Errorf("raw Ctrl-C not forwarded: %s", data)
		}
		return fixtureFrame(conn, 1, true, []byte(`{"type":"exit","code":130}`))
	})
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	status := make(chan int, 1)
	var diagnostic bytes.Buffer
	go func() {
		status <- fixtureResolver(endpoint).Run(ctx, []string{"login", "fake-provider"}, slave, slave, &diagnostic)
	}()
	for {
		state, err := term.GetTermios(int(slave.Fd()))
		if err != nil {
			t.Fatal(err)
		}
		if state.Lflag&(syscall.ICANON|syscall.ECHO|syscall.ISIG) == 0 {
			break
		}
		select {
		case <-ctx.Done():
			t.Fatal("bridge never acquired raw terminal")
		case <-time.After(time.Millisecond):
		}
	}
	{
		_, err := master.Write([]byte{3})
		if err != nil {
			t.Fatal(err)
		}
	}
	{
		code := <-status
		if code != 130 {
			t.Fatalf("status=%d diagnostic=%s", code, diagnostic.String())
		}
	}
	restored, err := term.GetTermios(int(slave.Fd()))
	if err != nil {
		t.Fatal(err)
	}
	if *restored != *original {
		t.Fatalf("terminal state not restored: before=%+v after=%+v", original, restored)
	}
	{
		err := <-done
		if err != nil {
			t.Fatal(err)
		}
	}
}
