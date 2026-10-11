package ui

import (
	"bufio"
	"bytes"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"testing"
	"time"
	"unsafe"

	"github.com/lambda-run/Sting/judge"
	"github.com/lambda-run/Sting/sandbox/rt/rttest"
)

// fakeAnthropic is a local Messages API speaking SSE: prose gets a text
// answer plus a `done` call, the verifier's forced tool call gets no
// checks, the judge's an all-pass verdict, and a prompt containing "slow"
// streams for a long time.
func fakeAnthropic(t *testing.T) *httptest.Server {
	return httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != "/v1/messages" || r.Header.Get("x-api-key") != "test-key" {
			http.Error(w, "bad request path/key", http.StatusUnauthorized)
			return
		}
		var req struct {
			Messages []struct {
				Role    string          `json:"role"`
				Content json.RawMessage `json:"content"`
			} `json:"messages"`
			Tools []struct {
				Name   string          `json:"name"`
				Schema json.RawMessage `json:"input_schema"`
			} `json:"tools"`
			ToolChoice *struct {
				Name string `json:"name"`
			} `json:"tool_choice"`
		}
		body, _ := io.ReadAll(r.Body)
		err := json.Unmarshal(body, &req)
		if err != nil {
			http.Error(w, err.Error(), 400)
			return
		}
		w.Header().Set("Content-Type", "text/event-stream")
		fl := w.(http.Flusher)
		send := func(ev string, data any) {
			b, _ := json.Marshal(data)
			fmt.Fprintf(w, "event: %s\ndata: %s\n\n", ev, b)
			fl.Flush()
		}
		send("message_start", map[string]any{"type": "message_start", "message": map[string]any{"model": "claude-test", "usage": map[string]any{"input_tokens": 12, "output_tokens": 1}}})
		idx := 0
		tool := func(name string, input any) {
			args, _ := json.Marshal(input)
			send("content_block_start", map[string]any{"type": "content_block_start", "index": idx, "content_block": map[string]any{"type": "tool_use", "id": "toolu_" + strconv.Itoa(idx), "name": name, "input": map[string]any{}}})
			send("content_block_delta", map[string]any{"type": "content_block_delta", "index": idx, "delta": map[string]any{"type": "input_json_delta", "partial_json": string(args)}})
			send("content_block_stop", map[string]any{"type": "content_block_stop", "index": idx})
			idx++
		}
		text := func(chunks ...string) {
			send("content_block_start", map[string]any{"type": "content_block_start", "index": idx, "content_block": map[string]any{"type": "text", "text": ""}})
			for _, c := range chunks {
				send("content_block_delta", map[string]any{"type": "content_block_delta", "index": idx, "delta": map[string]any{"type": "text_delta", "text": c}})
			}
			send("content_block_stop", map[string]any{"type": "content_block_stop", "index": idx})
			idx++
		}
		finish := func(stop string) {
			send("message_delta", map[string]any{"type": "message_delta", "delta": map[string]any{"stop_reason": stop}, "usage": map[string]any{"output_tokens": 20}})
			send("message_stop", map[string]any{"type": "message_stop"})
		}
		if req.ToolChoice != nil && req.ToolChoice.Name == judge.VerifierTool {
			tool(req.ToolChoice.Name, map[string]any{"checks": []any{}})
			finish("tool_use")
			return
		}
		if req.ToolChoice != nil && req.ToolChoice.Name != "" {
			// Judge: every criterion of the schema passes.
			var schema struct {
				Properties map[string]json.RawMessage `json:"properties"`
			}
			for _, tl := range req.Tools {
				if tl.Name == req.ToolChoice.Name {
					json.Unmarshal(tl.Schema, &schema)
				}
			}
			verdict := map[string]any{}
			for id := range schema.Properties {
				verdict[id] = map[string]any{"result": "pass", "evidence": "fake judge"}
			}
			tool(req.ToolChoice.Name, verdict)
			finish("tool_use")
			return
		}
		last := string(req.Messages[len(req.Messages)-1].Content)
		if strings.Contains(last, "slow") {
			send("content_block_start", map[string]any{"type": "content_block_start", "index": 0, "content_block": map[string]any{"type": "text", "text": ""}})
			for i := range 300 {
				send("content_block_delta", map[string]any{"type": "content_block_delta", "index": 0, "delta": map[string]any{"type": "text_delta", "text": "chunk" + strconv.Itoa(i) + " "}})
				select {
				case <-r.Context().Done():
					return
				case <-time.After(100 * time.Millisecond):
				}
			}
			return
		}
		if strings.Contains(last, "tool_result") {
			text("Finished.")
			finish("end_turn")
			return
		}
		text("The capital ", "of France is ", "Paris (fake).")
		tool("done", map[string]any{"summary": "Answered: Paris.", "evidence": "general knowledge"})
		finish("tool_use")
	}))
}

// pty opens a pseudo-terminal pair (test copy of shell.openPTY).
func openTestPTY(t *testing.T, rows, cols uint16) (*os.File, *os.File) {
	m, err := os.OpenFile("/dev/ptmx", os.O_RDWR|syscall.O_NOCTTY, 0)
	if err != nil {
		t.Fatal(err)
	}
	var unlock int32
	syscall.Syscall(syscall.SYS_IOCTL, m.Fd(), syscall.TIOCSPTLCK, uintptr(unsafe.Pointer(&unlock)))
	var n uint32
	syscall.Syscall(syscall.SYS_IOCTL, m.Fd(), syscall.TIOCGPTN, uintptr(unsafe.Pointer(&n)))
	s, err := os.OpenFile("/dev/pts/"+strconv.Itoa(int(n)), os.O_RDWR|syscall.O_NOCTTY, 0)
	if err != nil {
		t.Fatal(err)
	}
	ws := [4]uint16{rows, cols, 0, 0}
	syscall.Syscall(syscall.SYS_IOCTL, s.Fd(), syscall.TIOCSWINSZ, uintptr(unsafe.Pointer(&ws)))
	return m, s
}

type ttyLog struct {
	mu  sync.Mutex
	buf bytes.Buffer
}

func (l *ttyLog) Write(p []byte) (int, error) {
	l.mu.Lock()
	defer l.mu.Unlock()
	return l.buf.Write(p)
}

var ansiRe = regexp.MustCompile(`\x1b(\[[0-?]*[ -/]*[@-~]|\][^\x07]*\x07|[78=>])`)

func (l *ttyLog) plain() string {
	l.mu.Lock()
	defer l.mu.Unlock()
	return ansiRe.ReplaceAllString(l.buf.String(), "")
}

func (l *ttyLog) waitFor(t *testing.T, from int, want string, d time.Duration) int {
	t.Helper()
	deadline := time.Now().Add(d)
	for time.Now().Before(deadline) {
		p := l.plain()
		if from <= len(p) {
			i := strings.Index(p[from:], want)
			if i >= 0 {
				return from + i + len(want)
			}
		}
		time.Sleep(20 * time.Millisecond)
	}
	p := l.plain()
	t.Fatalf("timeout waiting for %q; screen since mark:\n%s", want, tailStr(p[min(from, len(p)):], 3000))
	return 0
}

func tailStr(s string, n int) string {
	if len(s) > n {
		return s[len(s)-n:]
	}
	return s
}

func rssKB(pid int, field string) int {
	f, err := os.Open("/proc/" + strconv.Itoa(pid) + "/status")
	if err != nil {
		return -1
	}
	defer f.Close()
	sc := bufio.NewScanner(f)
	for sc.Scan() {
		v, ok := strings.CutPrefix(sc.Text(), field+":")
		if ok {
			n, _ := strconv.Atoi(strings.TrimSuffix(strings.TrimSpace(v), " kB"))
			return n
		}
	}
	return -1
}

// buildSting builds this module's binary, or returns $STING_BIN: the end-
// to-end tests drive any implementation of the spec (the C build too).
func buildSting(t *testing.T) string {
	t.Helper()
	if os.Getenv("STING_BIN") != "" {
		return os.Getenv("STING_BIN")
	}
	bin := filepath.Join(t.TempDir(), "sting")
	cmd := exec.Command("go", "build", "-trimpath", "-ldflags=-s -w", "-o", bin, "../cmd/sting")
	cmd.Env = append(os.Environ(), "CGO_ENABLED=0")
	out, err := cmd.CombinedOutput()
	if err != nil {
		t.Fatalf("build: %v\n%s", err, out)
	}
	return bin
}

func TestEndToEndPTY(t *testing.T) {
	if testing.Short() {
		t.Skip("builds and drives the real binary")
	}
	bin := buildSting(t)
	srv := fakeAnthropic(t)
	defer srv.Close()
	home := t.TempDir()
	project := t.TempDir()
	os.WriteFile(filepath.Join(project, "README"), []byte("project\n"), 0o644)
	m, s := openTestPTY(t, 40, 120)
	defer m.Close()
	cmd := exec.Command(bin)
	cmd.Dir = project
	cmd.Env = []string{
		"HOME=" + home, "PATH=" + os.Getenv("PATH"), "TERM=xterm-256color", "LANG=C.UTF-8", "USER=tester",
		"XDG_RUNTIME_DIR=" + t.TempDir(), "ANTHROPIC_API_KEY=test-key",
		"STING_ANTHROPIC_BASE_URL=" + srv.URL, "STING_MODEL=anthropic/claude-test",
	}
	cmd.Env = append(cmd.Env, rttest.ProcessEnv(t)...)
	cmd.Stdin, cmd.Stdout, cmd.Stderr = s, s, s
	cmd.SysProcAttr = &syscall.SysProcAttr{Setsid: true, Setctty: true, Ctty: 0}
	err := cmd.Start()
	if err != nil {
		t.Fatal(err)
	}
	s.Close()
	log := &ttyLog{}
	go io.Copy(log, m)
	exited := make(chan error, 1)
	go func() { exited <- cmd.Wait() }()
	defer cmd.Process.Kill()
	typeIn := func(str string) {
		_, err := m.Write([]byte(str))
		if err != nil {
			t.Fatal(err)
		}
	}
	base := filepath.Base(project)
	mark := log.waitFor(t, 0, base+" $ ", 10*time.Second)

	typeIn("echo hi\r")
	mark = log.waitFor(t, mark, "hi\r\n", 5*time.Second)
	mark = log.waitFor(t, mark, base+" $ ", 5*time.Second)

	typeIn("cd /tmp && pwd\r")
	mark = log.waitFor(t, mark, "/tmp\r\n", 5*time.Second)
	mark = log.waitFor(t, mark, "tmp $ ", 5*time.Second)

	typeIn("alias greet='echo hello-from-alias'\r")
	mark = log.waitFor(t, mark, "tmp $ ", 5*time.Second)
	typeIn("greet\r")
	mark = log.waitFor(t, mark, "hello-from-alias\r\n", 5*time.Second)
	mark = log.waitFor(t, mark, "tmp $ ", 5*time.Second)

	// The route indicator follows the buffer while typing.
	typeIn("what is the capital of france?")
	mark = log.waitFor(t, mark, "tmp ? what is the capital of france?", 5*time.Second)
	time.Sleep(300 * time.Millisecond)
	idleRSS := rssKB(cmd.Process.Pid, "VmRSS")
	typeIn("\r")
	mark = log.waitFor(t, mark, "The capital of France is Paris (fake).", 10*time.Second)
	mark = log.waitFor(t, mark, "⏺ done", 10*time.Second)
	mark = log.waitFor(t, mark, "[main] done", 15*time.Second)
	mark = log.waitFor(t, mark, "tmp $ ", 5*time.Second)

	// Ctrl-C during a stream cancels the agent's operation.
	typeIn("tell me a slow story please\r")
	mark = log.waitFor(t, mark, "chunk3 ", 10*time.Second)
	streamRSS := rssKB(cmd.Process.Pid, "VmRSS")
	typeIn("\x03")
	mark = log.waitFor(t, mark, "[main] cancelled", 5*time.Second)
	mark = log.waitFor(t, mark, "tmp $ ", 5*time.Second)
	if strings.Contains(log.plain()[mark:], "chunk40 ") {
		t.Fatal("stream kept going after Ctrl-C")
	}

	// Ctrl-C on an idle line clears it; the shell still works.
	typeIn("echo never\x03")
	typeIn("echo after-cancel\r")
	mark = log.waitFor(t, mark, "after-cancel\r\n", 5*time.Second)
	mark = log.waitFor(t, mark, "tmp $ ", 5*time.Second)

	hwm := rssKB(cmd.Process.Pid, "VmHWM")
	typeIn("/quit\r")
	select {
	case err := <-exited:
		if err != nil {
			t.Fatalf("exit: %v", err)
		}
	case <-time.After(10 * time.Second):
		t.Fatal("sting did not exit after /quit")
	}
	if strings.Contains(log.plain(), "never") && strings.Contains(log.plain(), "never\r\n") {
		t.Fatal("cancelled line ran")
	}
	t.Logf("RSS idle (prompt, shell+agent actor up) = %d kB; during stream = %d kB; VmHWM = %d kB", idleRSS, streamRSS, hwm)
}

func TestServeAndAttach(t *testing.T) {
	if testing.Short() {
		t.Skip("builds and drives the real binary")
	}
	bin := buildSting(t)
	srv := fakeAnthropic(t)
	defer srv.Close()
	project := t.TempDir()
	env := []string{
		"HOME=" + t.TempDir(), "PATH=" + os.Getenv("PATH"), "TERM=xterm-256color", "LANG=C.UTF-8", "USER=tester",
		"XDG_RUNTIME_DIR=" + t.TempDir(), "ANTHROPIC_API_KEY=test-key",
		"STING_ANTHROPIC_BASE_URL=" + srv.URL, "STING_MODEL=anthropic/claude-test",
	}
	env = append(env, rttest.ProcessEnv(t)...)
	serve := exec.Command(bin, "serve", "--session", "t1")
	serve.Dir = project
	serve.Env = env
	var serveLog ttyLog
	serve.Stdout, serve.Stderr = &serveLog, &serveLog
	err := serve.Start()
	if err != nil {
		t.Fatal(err)
	}
	defer serve.Process.Kill()
	serveDone := make(chan error, 1)
	go func() { serveDone <- serve.Wait() }()
	serveLog.waitFor(t, 0, "serving session t1", 5*time.Second)
	time.Sleep(300 * time.Millisecond)

	attach := func() (*os.File, *ttyLog, chan error) {
		m, s := openTestPTY(t, 30, 100)
		t.Cleanup(func() { m.Close() })
		att := exec.Command(bin, "attach", "t1")
		att.Env = env
		att.Stdin, att.Stdout, att.Stderr = s, s, s
		att.SysProcAttr = &syscall.SysProcAttr{Setsid: true, Setctty: true, Ctty: 0}
		err := att.Start()
		if err != nil {
			t.Fatal(err)
		}
		s.Close()
		t.Cleanup(func() { att.Process.Kill() })
		done := make(chan error, 1)
		go func() { done <- att.Wait() }()
		log := &ttyLog{}
		go io.Copy(log, m)
		return m, log, done
	}
	m, log, attDone := attach()
	base := filepath.Base(project)
	mark := log.waitFor(t, 0, "attached to t1 ("+project+") as human:tester;", 5*time.Second)
	mark = log.waitFor(t, mark, base+" $ ", 5*time.Second)
	// The model comes from the session's session.state.
	log.waitFor(t, 0, "│ anthropic/claude-test │", 5*time.Second)

	// A second terminal of the same user gets its own principal, and each
	// terminal shows the lines the other one submits.
	m2, log2, att2Done := attach()
	mark2 := log2.waitFor(t, 0, "as human:tester#2; members: human:tester,", 5*time.Second)
	mark2 = log2.waitFor(t, mark2, base+" $ ", 5*time.Second)
	m.Write([]byte("echo from-attach\r"))
	mark = log.waitFor(t, mark, "from-attach\r\n", 5*time.Second)
	mark2 = log2.waitFor(t, mark2, "human:tester "+base+" $ echo from-attach\r\n", 5*time.Second)
	mark2 = log2.waitFor(t, mark2, "from-attach\r\n", 5*time.Second)
	m.Write([]byte("alias greet='echo hello-from-alias'\r"))
	mark = log.waitFor(t, mark, base+" $ ", 5*time.Second)
	// The second terminal classifies with the session's aliases.
	m2.Write([]byte("greet"))
	mark2 = log2.waitFor(t, mark2, base+" $ greet", 5*time.Second)
	m2.Write([]byte("\r"))
	mark2 = log2.waitFor(t, mark2, "hello-from-alias\r\n", 5*time.Second)
	mark = log.waitFor(t, mark, "human:tester#2 "+base+" $ greet\r\n", 5*time.Second)
	mark = log.waitFor(t, mark, "hello-from-alias\r\n", 5*time.Second)
	m2.Write([]byte("/diff\r"))
	mark2 = log2.waitFor(t, mark2, "[main] no changes", 5*time.Second)
	mark = log.waitFor(t, mark, "human:tester#2 "+base+" / /diff\r\n", 5*time.Second)
	mark = log.waitFor(t, mark, "[main] no changes", 5*time.Second)
	m2.Write([]byte("\x04"))
	select {
	case err := <-att2Done:
		if err != nil {
			t.Fatalf("second attach exit: %v", err)
		}
	case <-time.After(10 * time.Second):
		t.Fatal("second attach did not detach on Ctrl-D")
	}
	mark = log.waitFor(t, mark, "[human:tester#2 left]", 5*time.Second)

	m.Write([]byte("cd /tmp\r"))
	mark = log.waitFor(t, mark, "tmp $ ", 5*time.Second)
	m.Write([]byte("for i in 1 2\r"))
	mark = log.waitFor(t, mark, "> ", 5*time.Second) // the session said "more"
	m.Write([]byte("do echo n$i; done\r"))
	// Each line in order: under load the two lines can arrive in separate
	// PTY reads, with a status-line redraw between them.
	mark = log.waitFor(t, mark, "n1\r\n", 5*time.Second)
	mark = log.waitFor(t, mark, "n2\r\n", 5*time.Second)
	m.Write([]byte("what is the capital of france?\r"))
	mark = log.waitFor(t, mark, "Paris (fake).", 10*time.Second)
	mark = log.waitFor(t, mark, "[main] done", 15*time.Second)
	m.Write([]byte("/quit\r"))
	for name, ch := range map[string]chan error{"attach": attDone, "serve": serveDone} {
		select {
		case err := <-ch:
			if err != nil {
				t.Fatalf("%s exit: %v", name, err)
			}
		case <-time.After(10 * time.Second):
			t.Fatalf("%s did not exit after /quit", name)
		}
	}
}

// TestLiveSmoke asks a real model one tiny question through the real
// binary with this machine's credentials. Opt-in: STING_LIVE=1.
func TestLiveSmoke(t *testing.T) {
	if os.Getenv("STING_LIVE") != "1" {
		t.Skip("set STING_LIVE=1 to use real credentials")
	}
	bin := buildSting(t)
	m, s := openTestPTY(t, 40, 140)
	defer m.Close()
	cmd := exec.Command(bin)
	cmd.Dir = t.TempDir()
	cmd.Env = append(os.Environ(), "XDG_RUNTIME_DIR="+t.TempDir(), "XDG_STATE_HOME="+t.TempDir(), "TERM=xterm-256color")
	cmd.Stdin, cmd.Stdout, cmd.Stderr = s, s, s
	cmd.SysProcAttr = &syscall.SysProcAttr{Setsid: true, Setctty: true, Ctty: 0}
	err := cmd.Start()
	if err != nil {
		t.Fatal(err)
	}
	s.Close()
	defer cmd.Process.Kill()
	log := &ttyLog{}
	go io.Copy(log, m)
	mark := log.waitFor(t, 0, " $ ", 15*time.Second)
	idle := rssKB(cmd.Process.Pid, "VmRSS")
	m.Write([]byte("what is 2+2? reply with just the number, then call done\r"))
	peak := 0
	deadline := time.Now().Add(150 * time.Second)
	for time.Now().Before(deadline) {
		peak = max(peak, rssKB(cmd.Process.Pid, "VmRSS"))
		p := log.plain()
		if strings.Contains(p[mark:], "[main] done") || strings.Contains(p[mark:], "[main] failed") {
			break
		}
		time.Sleep(100 * time.Millisecond)
	}
	time.Sleep(500 * time.Millisecond)
	m.Write([]byte("/quit\r"))
	cmd.Wait()
	t.Logf("screen:\n%s", tailStr(log.plain()[mark:], 2500))
	t.Logf("RSS idle %d kB, peak sampled during the live stream %d kB", idle, peak)
}
