package shell

import (
	"bytes"
	"context"
	"github.com/lambda-run/Sting/sandbox"
	"os"
	"path/filepath"
	"slices"
	"strconv"
	"strings"
	"testing"
	"time"
)

func testEnv(t *testing.T) []string {
	t.Helper()
	home := t.TempDir()
	return []string{"HOME=" + home, "PATH=" + os.Getenv("PATH"), "TERM=xterm-256color", "LANG=C.UTF-8"}
}

func startPTY(t *testing.T, rows, cols uint16) *Shell {
	t.Helper()
	s, err := Start(Options{PTY: true, Env: testEnv(t), Rows: rows, Cols: cols, NoUserRC: true, Dir: t.TempDir()})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { s.Close() })
	return s
}

// run executes cmd and returns its output and final state.
func run(t *testing.T, s *Shell, cmd string) (string, State) {
	t.Helper()
	err := s.Run(cmd)
	if err != nil {
		t.Fatalf("Run(%q): %v", cmd, err)
	}
	return wait(t, s, 10*time.Second)
}

func wait(t *testing.T, s *Shell, d time.Duration) (string, State) {
	t.Helper()
	var out bytes.Buffer
	timer := time.NewTimer(d)
	defer timer.Stop()
	for {
		select {
		case b, ok := <-s.Output():
			if !ok {
				t.Fatalf("output closed; got %q", out.String())
			}
			out.Write(b)
		case st, ok := <-s.Done():
			if !ok {
				t.Fatalf("done closed; got %q", out.String())
			}
			for {
				select {
				case b := <-s.Output():
					out.Write(b)
					continue
				default:
				}
				break
			}
			return out.String(), st
		case <-timer.C:
			t.Fatalf("timeout; output so far %q", out.String())
		}
	}
}

func TestPersistentState(t *testing.T) {
	s := startPTY(t, 24, 80)
	dir := t.TempDir()
	_, st := run(t, s, "cd "+dir)
	if st.Cwd != dir || st.Status != 0 {
		t.Fatalf("cd: %+v", st)
	}
	out, _ := run(t, s, "pwd")
	if strings.TrimSpace(out) != dir {
		t.Fatalf("pwd = %q, want %q", out, dir)
	}
	run(t, s, "FOO=bar-baz")
	out, _ = run(t, s, `echo "v=$FOO"`)
	if !strings.Contains(out, "v=bar-baz") {
		t.Fatalf("var lost: %q", out)
	}
	_, st = run(t, s, "alias hi='echo aliased-ok'")
	if !slices.Contains(st.Aliases, "hi") {
		t.Fatalf("alias missing from state: %v", st.Aliases)
	}
	out, _ = run(t, s, "hi")
	if !strings.Contains(out, "aliased-ok") {
		t.Fatalf("alias not applied: %q", out)
	}
	_, st = run(t, s, "greet() { echo \"hello $1\"; }")
	if !slices.Contains(st.Functions, "greet") {
		t.Fatalf("function missing: %v", st.Functions)
	}
	out, _ = run(t, s, "greet you")
	if !strings.Contains(out, "hello you") {
		t.Fatalf("function: %q", out)
	}
	_, st = run(t, s, "false")
	if st.Status != 1 {
		t.Fatalf("status = %d", st.Status)
	}
	_, st = run(t, s, "(exit 42)")
	if st.Status != 42 || s.State().Status != 42 {
		t.Fatalf("status = %d", st.Status)
	}
	_, st = run(t, s, "export PATH=/opt/x:$PATH")
	if !strings.HasPrefix(st.Path, "/opt/x:") {
		t.Fatalf("PATH = %q", st.Path)
	}
	// A user `return` at top level leaves sting.bash's loop; it must keep serving.
	_, st = run(t, s, "return 3")
	if st.Status != 3 {
		t.Fatalf("return status = %d", st.Status)
	}
	out, _ = run(t, s, "echo still-here")
	if !strings.Contains(out, "still-here") {
		t.Fatalf("after return: %q", out)
	}
}

func TestOutputHasNoBarrier(t *testing.T) {
	s := startPTY(t, 24, 80)
	out, _ := run(t, s, "printf 'a\\nb\\n'")
	if out != "a\r\nb\r\n" {
		t.Fatalf("output %q", out)
	}
	if strings.Contains(out, "6973") {
		t.Fatalf("barrier leaked: %q", out)
	}
}

func TestSttySizeAndResize(t *testing.T) {
	s := startPTY(t, 33, 101)
	out, _ := run(t, s, "stty size")
	if strings.TrimSpace(out) != "33 101" {
		t.Fatalf("stty size = %q", out)
	}
	err := s.Resize(40, 120)
	if err != nil {
		t.Fatal(err)
	}
	out, _ = run(t, s, "stty size")
	if strings.TrimSpace(out) != "40 120" {
		t.Fatalf("after resize stty size = %q", out)
	}
}

func TestInterruptSleep(t *testing.T) {
	s := startPTY(t, 24, 80)
	err := s.Run("sleep 10")
	if err != nil {
		t.Fatal(err)
	}
	time.Sleep(300 * time.Millisecond)
	start := time.Now()
	err = s.Interrupt()
	if err != nil {
		t.Fatal(err)
	}
	_, st := wait(t, s, 3*time.Second)
	if st.Status != 130 {
		t.Fatalf("status = %d", st.Status)
	}
	if time.Since(start) > 2*time.Second {
		t.Fatalf("interrupt took %v", time.Since(start))
	}
	out, _ := run(t, s, "echo alive")
	if !strings.Contains(out, "alive") {
		t.Fatalf("shell broken after interrupt: %q", out)
	}
}

func TestCtrlCBytePassthrough(t *testing.T) {
	s := startPTY(t, 24, 80)
	err := s.Run("while true; do sleep 1; done")
	if err != nil {
		t.Fatal(err)
	}
	time.Sleep(300 * time.Millisecond)
	_, err = s.Write([]byte{3})
	if err != nil {
		t.Fatal(err)
	}
	_, st := wait(t, s, 3*time.Second)
	if st.Status == 0 {
		t.Fatalf("loop not interrupted: %+v", st)
	}
	out, _ := run(t, s, "echo alive")
	if !strings.Contains(out, "alive") {
		t.Fatalf("shell broken after ^C: %q", out)
	}
}

func TestFullScreenProgram(t *testing.T) {
	s := startPTY(t, 24, 80)
	// Alternate screen, raw keyboard input, then back: what an editor does.
	err := s.Run(`printf '\e[?1049h'; stty raw -echo; k=$(dd bs=1 count=3 2>/dev/null); stty sane; printf '\e[?1049l'; echo "got:$k"`)
	if err != nil {
		t.Fatal(err)
	}
	time.Sleep(300 * time.Millisecond)
	_, err = s.Write([]byte("q\x1b["))
	if err != nil {
		t.Fatal(err)
	}
	out, st := wait(t, s, 5*time.Second)
	if st.Status != 0 || !strings.Contains(out, "got:q\x1b[") || !strings.Contains(out, "\x1b[?1049h") {
		t.Fatalf("status %d output %q", st.Status, out)
	}
}

func TestNoFdLeakPTY(t *testing.T) {
	s := startPTY(t, 24, 80)
	out, _ := run(t, s, "ls /proc/self/fd")
	checkFds(t, out)
}

func TestNoFdLeakPipe(t *testing.T) {
	s, err := Start(Options{Env: testEnv(t), Dir: t.TempDir()})
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	res, err := s.Exec(context.Background(), "ls /proc/self/fd", 0)
	if err != nil {
		t.Fatal(err)
	}
	checkFds(t, string(res.Output))
}

// checkFds expects 0, 1, 2 and the one directory fd ls opens itself.
func checkFds(t *testing.T, out string) {
	t.Helper()
	fds := strings.Fields(out)
	if len(fds) != 4 || fds[0] != "0" || fds[1] != "1" || fds[2] != "2" {
		t.Fatalf("fds in user command: %q", out)
	}
}

func TestExecPipe(t *testing.T) {
	dir := t.TempDir()
	s, err := Start(Options{Env: testEnv(t), Dir: dir})
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	res, err := s.Exec(context.Background(), "echo out; echo err >&2; exit_code() { return 5; }; exit_code", 0)
	if err != nil {
		t.Fatal(err)
	}
	if string(res.Output) != "out\nerr\n" || res.State.Status != 5 || res.Truncated || res.Cancelled {
		t.Fatalf("result %+v %q", res, res.Output)
	}
	res, err = s.Exec(context.Background(), "echo $TERM $STING $STING_NO_USER_RC; [[ -t 0 ]] || echo notty", 0)
	if err != nil {
		t.Fatal(err)
	}
	if string(res.Output) != "dumb 1 1\nnotty\n" {
		t.Fatalf("env %q", res.Output)
	}
}

func TestExecTimeoutRestarts(t *testing.T) {
	dir := t.TempDir()
	s, err := Start(Options{Env: testEnv(t), Dir: t.TempDir()})
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	_, err = s.Exec(context.Background(), "cd "+dir+"; X=1", 0)
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithTimeout(context.Background(), 300*time.Millisecond)
	defer cancel()
	start := time.Now()
	// An odd duration, so pgrep below cannot match other processes on the host.
	res, err := s.Exec(ctx, "echo started; sleep 29.317", 0)
	if err != nil {
		t.Fatal(err)
	}
	if !res.Cancelled || !strings.Contains(string(res.Output), "started") {
		t.Fatalf("result %+v %q", res, res.Output)
	}
	el := time.Since(start)
	if el > 3*time.Second {
		t.Fatalf("timeout+restart took %v", el)
	}
	// The sleep must be gone (process group killed).
	out, err := exec(s, "pgrep -f 'sleep 29.317' || echo none")
	if err != nil || !strings.Contains(out, "none") {
		t.Fatalf("sleep survived: %q %v", out, err)
	}
	res, err = s.Exec(context.Background(), "pwd; echo \"X=$X\"", 0)
	if err != nil {
		t.Fatal(err)
	}
	if string(res.Output) != dir+"\nX=\n" {
		t.Fatalf("fresh shell not in last cwd: %q", res.Output)
	}
}

func exec(s *Shell, cmd string) (string, error) {
	res, err := s.Exec(context.Background(), cmd, 0)
	return string(res.Output), err
}

func TestExecCap(t *testing.T) {
	s, err := Start(Options{Env: testEnv(t), Dir: t.TempDir()})
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	res, err := s.Exec(context.Background(), "seq 1 100000", 1000)
	if err != nil {
		t.Fatal(err)
	}
	out := string(res.Output)
	if !res.Truncated || !strings.HasPrefix(out, "1\n2\n3\n") || !strings.HasSuffix(out, "99999\n100000\n") || !strings.Contains(out, "bytes elided") {
		t.Fatalf("cap: truncated=%v len=%d head=%q tail=%q", res.Truncated, len(out), out[:20], out[len(out)-20:])
	}
	if len(out) > 1100 {
		t.Fatalf("cap exceeded: %d", len(out))
	}
	res, err = s.Exec(context.Background(), "seq 1 10", 1000)
	if err != nil || res.Truncated || string(res.Output) != "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n" {
		t.Fatalf("small output %q %v", res.Output, err)
	}
}

func TestInterruptPipe(t *testing.T) {
	s, err := Start(Options{Env: testEnv(t), Dir: t.TempDir()})
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	go func() {
		time.Sleep(300 * time.Millisecond)
		s.Interrupt()
	}()
	res, err := s.Exec(context.Background(), "sleep 10; echo after", 0)
	if err != nil {
		t.Fatal(err)
	}
	if res.State.Status == 0 && strings.Contains(string(res.Output), "after") && res.Cancelled {
		t.Fatalf("not interrupted: %+v", res)
	}
	out, err := exec(s, "echo alive")
	if err != nil || out != "alive\n" {
		t.Fatalf("after interrupt: %q %v", out, err)
	}
}

func TestExitAndErrors(t *testing.T) {
	s := startPTY(t, 24, 80)
	if s.Run("a\x00b") != ErrNUL {
		t.Fatal("NUL accepted")
	}
	err := s.Run("sleep 1")
	if err != nil {
		t.Fatal(err)
	}
	if s.Run("echo x") != ErrRunning {
		t.Fatal("second Run accepted while running")
	}
	wait(t, s, 5*time.Second)
	err = s.Run("exit 7")
	if err != nil {
		t.Fatal(err)
	}
	select {
	case code := <-s.Exited():
		if code != 7 {
			t.Fatalf("exit code %d", code)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("no exit")
	}
	for range s.Output() {
	}
	if s.Run("echo x") != ErrExited {
		t.Fatal("Run after exit accepted")
	}
}

func TestStartupOutputAndUserRC(t *testing.T) {
	env := testEnv(t)
	home := strings.TrimPrefix(env[0], "HOME=")
	err := os.WriteFile(filepath.Join(home, ".bashrc"), []byte("echo from-bashrc\nalias rcalias='echo rc'\n"), 0o644)
	if err != nil {
		t.Fatal(err)
	}
	s, err := Start(Options{PTY: true, Env: env, Dir: home})
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	if !strings.Contains(string(s.StartupOutput()), "from-bashrc") {
		t.Fatalf("startup output %q", s.StartupOutput())
	}
	if !slices.Contains(s.State().Aliases, "rcalias") {
		t.Fatalf("bashrc alias missing: %v", s.State().Aliases)
	}
}

func TestManySequentialCommands(t *testing.T) {
	s, err := Start(Options{Env: testEnv(t), Dir: t.TempDir()})
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	for i := range 200 {
		out, err := exec(s, "echo "+strconv.Itoa(i))
		if err != nil || out != strconv.Itoa(i)+"\n" {
			t.Fatalf("iteration %d: %q %v", i, out, err)
		}
	}
}

func TestSandboxSpawner(t *testing.T) {
	err := sandbox.Supported()
	if err != nil {
		t.Skip("no RAM sandbox on this host: ", err)
	}
	dir := t.TempDir()
	sb, err := sandbox.New(dir, sandbox.Options{SizeBytes: 16 << 20})
	if err != nil {
		t.Fatal(err)
	}
	defer sb.Close()
	s, err := Start(Options{Spawner: sb, Dir: dir, Env: testEnv(t)})
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	out, err := exec(s, "ls /proc/self/fd")
	if err != nil {
		t.Fatal(err)
	}
	checkFds(t, out)
	out, err = exec(s, "echo hi > made-in-ram && cat made-in-ram")
	if err != nil || out != "hi\n" {
		t.Fatalf("%q %v", out, err)
	}
	_, err = os.Stat(filepath.Join(dir, "made-in-ram"))
	if !os.IsNotExist(err) {
		t.Fatalf("sandboxed write reached the disk: %v", err)
	}
}

func TestTypeaheadRecovered(t *testing.T) {
	s := startPTY(t, 24, 80)
	err := s.Run("sleep 0.5")
	if err != nil {
		t.Fatal(err)
	}
	time.Sleep(100 * time.Millisecond)
	s.Write([]byte("echo typed\rpart"))
	wait(t, s, 5*time.Second)
	got, err := s.TakeTypeahead()
	if err != nil || string(got) != "echo typed\npart" {
		t.Fatalf("typeahead %q %v", got, err)
	}
	got, _ = s.TakeTypeahead()
	if len(got) != 0 {
		t.Fatalf("second take %q", got)
	}
	// Terminal modes were restored: canonical input still works for programs.
	err = s.Run("read -r line; echo \"got:$line\"")
	if err != nil {
		t.Fatal(err)
	}
	time.Sleep(100 * time.Millisecond)
	s.Write([]byte("abc\r"))
	out, _ := wait(t, s, 5*time.Second)
	if !strings.Contains(out, "got:abc") {
		t.Fatalf("after drain: %q", out)
	}
}

func TestStartupModeArgvEnv(t *testing.T) {
	base := []string{"HOME=/h", "PATH=/bin", "ENV=/e", "STING_INJECT=login", "STING_RCFILE=/x", "STING_ORIG_ENV=o", "STING_UNEXPORT_HISTFILE=1"}
	cases := []struct {
		opts Options
		argv string
		add  []string // environment entries after STING_NONCE
		env  bool     // the inherited ENV survives
	}{
		{Options{PTY: true}, "bash --rcfile /proc/self/fd/5 -i", nil, true},
		{Options{PTY: true, RCFile: "rc"}, "bash --rcfile /proc/self/fd/5 -i", []string{"STING_RCFILE=rc"}, true},
		{Options{PTY: true, NoRC: true, RCFile: "rc"}, "bash --posix -i", []string{"ENV=/proc/self/fd/5", "STING_INJECT=norc", "STING_ORIG_ENV=/e", "HISTFILE=/h/.bash_history", "STING_UNEXPORT_HISTFILE=1"}, false},
		{Options{PTY: true, Login: true, NoRC: true}, "-bash --posix -i", []string{"ENV=/proc/self/fd/5", "STING_INJECT=login", "STING_ORIG_ENV=/e", "HISTFILE=/h/.bash_history", "STING_UNEXPORT_HISTFILE=1"}, false},
		{Options{PTY: true, Login: true, NoProfile: true}, "-bash --posix -i", []string{"ENV=/proc/self/fd/5", "STING_INJECT=login-noprofile", "STING_ORIG_ENV=/e", "HISTFILE=/h/.bash_history", "STING_UNEXPORT_HISTFILE=1"}, false},
		// Agent shells never read user files, whatever the options.
		{Options{Login: true, RCFile: "rc"}, "bash --rcfile /proc/self/fd/5 -i", []string{"STING_NO_USER_RC=1", "TERM=dumb"}, true},
		{Options{PTY: true, NoUserRC: true, Login: true}, "bash --rcfile /proc/self/fd/5 -i", []string{"STING_NO_USER_RC=1"}, true},
	}
	for _, c := range cases {
		c.opts.Env = base
		s := &Shell{opts: c.opts, nonce: "n"}
		argv := strings.Join(s.argv(), " ")
		env := s.env()
		want := []string{"HOME=/h", "PATH=/bin"}
		if c.env {
			want = append(want, "ENV=/e")
		}
		want = append(append(want, "STING=1", "STING_NONCE=n"), c.add...)
		if argv != c.argv || !slices.Equal(env, want) {
			t.Errorf("%+v:\nargv %q\nenv  %q\nwant %q\n     %q", c.opts, argv, env, c.argv, want)
		}
	}
	// A HISTFILE of the user's own is kept, and stays exported.
	s := &Shell{opts: Options{PTY: true, Login: true, Env: []string{"HOME=/h", "HISTFILE="}}, nonce: "n"}
	env := s.env()
	if slices.ContainsFunc(env, func(kv string) bool {
		return strings.HasPrefix(kv, "STING_UNEXPORT_HISTFILE") || kv == "HISTFILE=/h/.bash_history"
	}) {
		t.Fatalf("user HISTFILE replaced: %q", env)
	}
}

// A login shell runs ~/.bash_logout when Sting closes it, as with `exit`.
func TestLoginShellLogoutOnClose(t *testing.T) {
	home := t.TempDir()
	os.WriteFile(filepath.Join(home, ".bash_profile"), []byte("PROFVAR=bp\n"), 0o644)
	os.WriteFile(filepath.Join(home, ".bash_logout"), []byte("echo bye > \"$HOME/logout-ran\"\n"), 0o644)
	env := []string{"HOME=" + home, "PATH=" + os.Getenv("PATH"), "TERM=xterm-256color", "LANG=C.UTF-8"}
	s, err := Start(Options{PTY: true, Env: env, Rows: 24, Cols: 80, Login: true, Dir: t.TempDir()})
	if err != nil {
		t.Fatal(err)
	}
	out, _ := run(t, s, `echo "$PROFVAR $(shopt -q login_shell && echo login)"`)
	if strings.TrimSpace(out) != "bp login" {
		t.Fatalf("login shell: %q", out)
	}
	s.Close()
	b, err := os.ReadFile(filepath.Join(home, "logout-ran"))
	if err != nil || string(b) != "bye\n" {
		t.Fatalf("~/.bash_logout: %q %v", b, err)
	}
}
