package ui

import (
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"
	"testing"
	"time"

	"github.com/lambda-run/Sting/sandbox/rt/rttest"
	"github.com/lambda-run/Sting/term"
)

// termWidth is the terminal width model the screen checks assume: the
// same one Sting lays text out with.
func termWidth(prev, r rune) int { return term.Width(prev, r) }

// screenOf replays everything a terminal received into a fresh emulator
// and returns scrollback plus screen rows; the last entry is the status
// row.
func screenOf(t *testing.T, log *ttyLog, rows, cols int) []string {
	t.Helper()
	log.mu.Lock()
	raw := append([]byte(nil), log.buf.Bytes()...)
	log.mu.Unlock()
	v := newVT(t, rows, cols, termWidth)
	v.Write(raw)
	return v.lines()
}

// waitScreen polls the rendered screen until ok accepts it.
func waitScreen(t *testing.T, log *ttyLog, rows, cols int, what string, ok func(lines []string) bool) []string {
	t.Helper()
	deadline := time.Now().Add(10 * time.Second)
	for {
		lines := screenOf(t, log, rows, cols)
		if ok(lines) {
			return lines
		}
		if time.Now().After(deadline) {
			t.Fatalf("screen never showed %s:\n%s", what, strings.Join(lines, "\n"))
		}
		time.Sleep(50 * time.Millisecond)
	}
}

func indexOf(lines []string, want string) int {
	for i, l := range lines {
		if l == want {
			return i
		}
	}
	return -1
}

func countContaining(lines []string, sub string) int {
	n := 0
	for _, l := range lines {
		if strings.Contains(l, sub) {
			n++
		}
	}
	return n
}

func countPrefixed(lines []string, prefix string) int {
	n := 0
	for _, l := range lines {
		if strings.HasPrefix(l, prefix) {
			n++
		}
	}
	return n
}

// followedBy reports whether line want appears and next appears after it.
func followedBy(lines []string, want, next string) bool {
	i := indexOf(lines, want)
	return i >= 0 && indexOf(lines[i+1:], next) >= 0
}

func startOnPTY(t *testing.T, bin, dir string, env []string, rows, cols uint16, args ...string) (*os.File, *ttyLog, chan error) {
	t.Helper()
	m, s := openTestPTY(t, rows, cols)
	t.Cleanup(func() { m.Close() })
	cmd := exec.Command(bin, args...)
	cmd.Dir = dir
	cmd.Env = env
	cmd.Stdin, cmd.Stdout, cmd.Stderr = s, s, s
	cmd.SysProcAttr = &syscall.SysProcAttr{Setsid: true, Setctty: true, Ctty: 0}
	err := cmd.Start()
	if err != nil {
		t.Fatal(err)
	}
	s.Close()
	t.Cleanup(func() { cmd.Process.Kill() })
	done := make(chan error, 1)
	go func() { done <- cmd.Wait() }()
	log := &ttyLog{}
	go io.Copy(log, m)
	return m, log, done
}

// TestHostAndGuestTranscript drives `sting` and `sting attach` on two PTYs
// and checks what each terminal really shows (spec/protocol.md section 3
// and 4): every line the other member submits appears once, with its
// principal, before its output; a terminal's own lines appear once; the
// guest's status bar shows the session's model; the guest's route
// indicator knows the session's aliases; the burn rate shows only while a
// call is active; the status bar fits the width.
func TestHostAndGuestTranscript(t *testing.T) {
	if testing.Short() {
		t.Skip("builds and drives the real binary")
	}
	bin := buildSting(t)
	srv := fakeAnthropic(t)
	defer srv.Close()
	project := sockDir(t)
	xdg := sockDir(t)
	env := []string{
		"HOME=" + t.TempDir(), "PATH=" + os.Getenv("PATH"), "TERM=xterm-256color", "LANG=C.UTF-8", "USER=tester",
		"XDG_RUNTIME_DIR=" + xdg, "ANTHROPIC_API_KEY=test-key",
		"STING_ANTHROPIC_BASE_URL=" + srv.URL, "STING_MODEL=anthropic/claude-test",
	}
	env = append(env, rttest.ProcessEnv(t)...)
	const rows, cols = 30, 110
	base := filepath.Base(project)
	host, hlog, hostDone := startOnPTY(t, bin, project, env, rows, cols, frontendArgs()...)
	hlog.waitFor(t, 0, base+" $ ", 10*time.Second)
	p := filepath.Join(xdg, "sting", "default.sock")
	if !waitFile(p, 5*time.Second) {
		t.Fatalf("no session socket %s; host screen:\n%s", p, tailStr(hlog.plain(), 1200))
	}
	guest, glog, guestDone := startOnPTY(t, bin, project, env, rows, cols, "attach")
	glog.waitFor(t, 0, "as human:tester#2;", 10*time.Second)

	// P2: the guest's status bar carries the session's model.
	waitScreen(t, glog, rows, cols, "the model on the guest status bar", func(l []string) bool {
		return strings.Contains(l[len(l)-1], "│ anthropic/claude-test │")
	})

	// P1: each terminal shows the other's line with its principal, before
	// its output, and its own line exactly once.
	host.Write([]byte("echo from-host\r"))
	waitScreen(t, glog, rows, cols, "the host's line on the guest", func(l []string) bool {
		return followedBy(l, "human:tester "+base+" $ echo from-host", "from-host")
	})
	// A direct owner-side route must use the shell's current directory,
	// not a stale cached session.state after cd.
	err := os.Mkdir(filepath.Join(project, "after-cd"), 0o755)
	if err != nil {
		t.Fatal(err)
	}
	host.Write([]byte("cd after-cd\r"))
	base = "after-cd"
	waitScreen(t, hlog, rows, cols, "the new cwd on the host", func(l []string) bool {
		return indexOf(l, base+" $ ") >= 0
	})
	waitScreen(t, glog, rows, cols, "the new cwd on the guest", func(l []string) bool {
		return indexOf(l, base+" $ ") >= 0
	})
	guest.Write([]byte("echo from-guest\r"))
	hs := waitScreen(t, hlog, rows, cols, "the guest's line on the host", func(l []string) bool {
		return followedBy(l, "human:tester#2 "+base+" $ echo from-guest", "from-guest")
	})
	gs := waitScreen(t, glog, rows, cols, "the guest's own output", func(l []string) bool {
		return followedBy(l, base+" $ echo from-guest", "from-guest")
	})
	n := countContaining(hs, "echo from-host")
	if n != 1 {
		t.Fatalf("host shows its own line %d times:\n%s", n, strings.Join(hs, "\n"))
	}
	n = countContaining(gs, "echo from-guest")
	if n != 1 {
		t.Fatalf("guest shows its own line %d times:\n%s", n, strings.Join(gs, "\n"))
	}
	if countPrefixed(hs, "human:tester ") != 0 || countPrefixed(gs, "human:tester#2 ") != 0 {
		t.Fatal("a terminal labelled its own line with its principal")
	}

	// Multiple Enter keys can arrive in one read before any route reply.
	// They must remain separate shell inputs, even while the first runs.
	guest.Write([]byte("$ printf 'fifo-A\\n'; sleep 0.2\r$ printf 'fifo-B\\n'\r$ printf 'fifo-C\\n'\r"))
	for _, lg := range []*ttyLog{hlog, glog} {
		lines := waitScreen(t, lg, rows, cols, "the routed FIFO burst", func(l []string) bool {
			return followedBy(l, "fifo-A", "fifo-B") && followedBy(l, "fifo-B", "fifo-C")
		})
		for _, output := range []string{"fifo-A", "fifo-B", "fifo-C"} {
			count := 0
			for _, line := range lines {
				if line == output {
					count++
				}
			}
			if count != 1 {
				t.Fatalf("routed output %q appeared %d times:\n%s", output, count, strings.Join(lines, "\n"))
			}
		}
		for _, command := range []string{"printf 'fifo-A\\n'; sleep 0.2", "printf 'fifo-B\\n'", "printf 'fifo-C\\n'"} {
			n := countContaining(lines, command)
			if n != 1 {
				t.Fatalf("submitted command %q appeared %d times:\n%s", command, n, strings.Join(lines, "\n"))
			}
		}
	}
	// Do not pre-classify queued keystrokes: a server RouteMore reply
	// must restore continuation before the rest of the same read is edited.
	guest.Write([]byte("echo 'continued\rworld'\r"))
	for _, lg := range []*ttyLog{hlog, glog} {
		waitScreen(t, lg, rows, cols, "a routed continuation burst", func(l []string) bool {
			return followedBy(l, "continued", "world")
		})
	}

	// P3: an alias defined on the host makes the guest's indicator say $.
	host.Write([]byte("alias gg='echo gg-out'\r"))
	waitScreen(t, glog, rows, cols, "the alias line on the guest", func(l []string) bool {
		return indexOf(l, "human:tester "+base+" $ alias gg='echo gg-out'") >= 0
	})
	guest.Write([]byte("gg"))
	waitScreen(t, glog, rows, cols, "the $ indicator for the alias on the guest", func(l []string) bool {
		return indexOf(l, base+" $ gg") >= 0
	})
	guest.Write([]byte("\r"))
	waitScreen(t, hlog, rows, cols, "the guest's alias run on the host", func(l []string) bool {
		return followedBy(l, "human:tester#2 "+base+" $ gg", "gg-out")
	})

	// A prose line from the guest: the host sees who asked, then the answer.
	guest.Write([]byte("what is the capital of france?\r"))
	waitScreen(t, hlog, rows, cols, "the guest's question and the answer on the host", func(l []string) bool {
		i := indexOf(l, "human:tester#2 "+base+" ? what is the capital of france?")
		return i >= 0 && indexOf(l[i:], "The capital of France is Paris (fake).") >= 0 && countContaining(l[i:], "[main] done") > 0
	})

	// P5: the burn rate shows while a call is active, and goes away after.
	host.Write([]byte("tell me a slow story please\r"))
	for _, lg := range []*ttyLog{hlog, glog} {
		waitScreen(t, lg, rows, cols, "a live burn rate", func(l []string) bool {
			return strings.Contains(l[len(l)-1], " tok/s out")
		})
	}
	host.Write([]byte("\x03"))
	for _, lg := range []*ttyLog{hlog, glog} {
		st := waitScreen(t, lg, rows, cols, "the burn rate gone after the call", func(l []string) bool {
			return countContaining(l, "[main] cancelled") > 0 && !strings.Contains(l[len(l)-1], "tok/s") && strings.Contains(l[len(l)-1], "Σ ")
		})
		// P6: the status bar never uses the last column.
		if term.StringWidth(st[len(st)-1]) > cols-1 {
			t.Fatalf("status row uses the last column: %q", st[len(st)-1])
		}
	}

	host.Write([]byte("/quit\r"))
	for name, ch := range map[string]chan error{"host": hostDone, "guest": guestDone} {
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

// waitFile waits for the session server (which runs beside the shell) to
// have bound its socket; the prompt alone does not imply it exists.
func waitFile(path string, d time.Duration) bool {
	deadline := time.Now().Add(d)
	for time.Now().Before(deadline) {
		_, err := os.Stat(path)
		if err == nil {
			return true
		}
		time.Sleep(20 * time.Millisecond)
	}
	return false
}
