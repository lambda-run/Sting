package ui

import (
	"bytes"
	"errors"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"
	"testing"
	"time"

	"github.com/lambda-run/Sting/sandbox/rt/rttest"
)

// These tests drive the real binary ($STING_BIN or a fresh build) as the
// user's shell: bash delegation (spec/shell.md "Running as the user's
// shell") and the startup files of each session kind ("Startup files").

// stingEnv is a clean environment around a temporary HOME.
func stingEnv(t *testing.T, home string, extra ...string) []string {
	env := append([]string{
		"HOME=" + home, "PATH=" + os.Getenv("PATH"), "TERM=xterm-256color", "LANG=C.UTF-8", "USER=tester",
		"XDG_RUNTIME_DIR=" + t.TempDir(), "XDG_STATE_HOME=" + t.TempDir(), "XDG_CONFIG_DIRS=" + t.TempDir(),
	}, rttest.ProcessEnv(t)...)
	return append(env, extra...)
}

// runSting runs the binary with argv[0] arg0 on pipes and returns stdout,
// stderr and the exit status.
func runSting(t *testing.T, bin, arg0 string, env []string, stdin string, args ...string) (string, string, int) {
	t.Helper()
	cmd := &exec.Cmd{Path: bin, Args: append([]string{arg0}, args...), Env: env, Dir: t.TempDir()}
	cmd.Stdin = strings.NewReader(stdin)
	var out, errb bytes.Buffer
	cmd.Stdout, cmd.Stderr = &out, &errb
	err := cmd.Run()
	code := 0
	var ee *exec.ExitError
	if errors.As(err, &ee) {
		code = ee.ExitCode()
	} else if err != nil {
		t.Fatal(err)
	}
	return out.String(), errb.String(), code
}

func TestDelegation(t *testing.T) {
	if testing.Short() {
		t.Skip("builds and drives the real binary")
	}
	bin := buildSting(t)
	home := t.TempDir()
	env := stingEnv(t, home)
	script := filepath.Join(t.TempDir(), "script.sh")
	os.WriteFile(script, []byte("echo \"script $1 $#\"\nexit 5\n"), 0o644)
	data := filepath.Join(t.TempDir(), "copy")
	cases := []struct {
		name, arg0, stdin string
		args              []string
		env               []string
		out, err          string
		prefix            bool // out is a prefix
		login             bool // /etc/profile may print anything on stderr
		code              int
	}{
		{name: "status", args: []string{"-c", "exit 7"}, code: 7},
		{name: "positional", args: []string{"-c", `echo "$0 $1"`, "x", "y"}, out: "x y\n"},
		{name: "script operand", args: []string{script, "a", "--model"}, out: "script a 2\n", code: 5},
		{name: "stdin script", stdin: "echo from-stdin\nexit 3\n", out: "from-stdin\n", code: 3},
		{name: "login on pipes", arg0: "-sting", stdin: "shopt -q login_shell && echo login-bash\n", out: "login-bash\n", login: true},
		{name: "not login", stdin: "shopt -q login_shell || echo plain-bash\n", out: "plain-bash\n"},
		{name: "-l passed to bash", args: []string{"-l", "-c", "shopt -q login_shell && echo dash-l"}, out: "dash-l\n", login: true},
		{name: "global options stripped", args: []string{"--set", "model=openai/x", "--config=/nonexistent", "-c", `echo "$# $0"`}, out: "0 bash\n"},
		{name: "ssh-like copy", args: []string{"-c", "cat > " + data}, stdin: "payload\n"},
		{name: "bash -h option", args: []string{"-h", "-c", "echo hashall"}, out: "hashall\n"},
		{name: "terminal-only before -c", args: []string{"--model", "m", "-c", "x"}, err: "sting: --model only applies to the interactive terminal\n", code: 2},
		{name: "terminal-only, no terminal", args: []string{"--no-sandbox"}, err: "sting: --no-sandbox only applies to the interactive terminal\n", code: 2},
		{name: "terminal-only after -c is $0", args: []string{"-c", `echo "$0"`, "--model"}, out: "--model\n"},
		{name: "missing value", args: []string{"--model"}, err: "sting: flag needs an argument: --model\n", code: 2},
		{name: "no bash", env: []string{"PATH=/nonexistent"}, args: []string{"-c", "true"}, err: "sting: bash not found in PATH\n", code: 127},
		{name: "version", args: []string{"--version"}, out: "sting ", prefix: true},
		{name: "help", args: []string{"help"}, out: "usage: sting ", prefix: true},
		{name: "-h alone", args: []string{"-h"}, out: "usage: sting ", prefix: true},
	}
	for _, c := range cases {
		t.Run(c.name, func(t *testing.T) {
			arg0 := c.arg0
			if arg0 == "" {
				arg0 = "sting"
			}
			e := env
			if c.env != nil {
				e = append(append([]string(nil), env...), c.env...)
			}
			out, errOut, code := runSting(t, bin, arg0, e, c.stdin, c.args...)
			outOK := out == c.out || c.prefix && strings.HasPrefix(out, c.out)
			if code != c.code || !outOK || errOut != c.err && !c.login {
				t.Fatalf("status %d stdout %q stderr %q; want %d %q %q", code, out, errOut, c.code, c.out, c.err)
			}
		})
	}
	got, _ := os.ReadFile(data)
	if string(got) != "payload\n" {
		t.Fatalf("sting -c 'cat > f' < data wrote %q", got)
	}
}

// term is the binary running on a PTY.
type termSession struct {
	t      *testing.T
	m      *os.File
	log    *ttyLog
	exited chan int
	mark   int
}

func startTerm(t *testing.T, bin, arg0 string, env []string, dir string, args ...string) *termSession {
	t.Helper()
	m, s := openTestPTY(t, 40, 200)
	t.Cleanup(func() { m.Close() })
	cmd := &exec.Cmd{Path: bin, Args: append([]string{arg0}, args...), Env: env, Dir: dir}
	cmd.Stdin, cmd.Stdout, cmd.Stderr = s, s, s
	cmd.SysProcAttr = &syscall.SysProcAttr{Setsid: true, Setctty: true, Ctty: 0}
	err := cmd.Start()
	if err != nil {
		t.Fatal(err)
	}
	s.Close()
	t.Cleanup(func() { cmd.Process.Kill() })
	ts := &termSession{t: t, m: m, log: &ttyLog{}, exited: make(chan int, 1)}
	go io.Copy(ts.log, m)
	go func() {
		err := cmd.Wait()
		var ee *exec.ExitError
		if errors.As(err, &ee) {
			ts.exited <- ee.ExitCode()
			return
		}
		ts.exited <- 0
	}()
	return ts
}

func (s *termSession) wait(want string) {
	s.t.Helper()
	s.mark = s.log.waitFor(s.t, s.mark, want, 15*time.Second)
}

func (s *termSession) typeIn(str string) {
	s.t.Helper()
	_, err := s.m.Write([]byte(str))
	if err != nil {
		s.t.Fatal(err)
	}
}

func (s *termSession) exitStatus() int {
	s.t.Helper()
	select {
	case code := <-s.exited:
		return code
	case <-time.After(15 * time.Second):
		s.t.Fatalf("sting did not exit; screen:\n%s", tailStr(s.log.plain(), 2000))
		return -1
	}
}

// probe prints what the startup files did, as one line.
const probe = `echo "R=$RCVAR P=$PROFVAR L=$(shopt -q login_shell && echo y || echo n) X=$STING_INJECT$STING_RCFILE$STING_ORIG_ENV$STING_UNEXPORT_HISTFILE E=${ENV-unset} O=$(shopt -qo posix && echo posix || echo noposix) H=$(declare -p HISTFILE)"` + "\r"

func TestStartupFilesPTY(t *testing.T) {
	if testing.Short() {
		t.Skip("builds and drives the real binary")
	}
	bin := buildSting(t)
	type tc struct {
		name    string
		arg0    string
		args    []string
		files   map[string]string // relative to HOME
		env     []string
		want    string // probe output, %H = HOME
		banner  string // printed by a startup file
		logout  string // "quit" or "exit": ~/.bash_logout must run
		rcfile  bool   // pass --rcfile <HOME>/alt.rc
		status  int
		exitCmd string
	}
	files := map[string]string{
		".bashrc":       "echo rc-loaded; RCVAR=1\n",
		".bash_profile": "echo bprof-loaded; PROFVAR=bp\n",
		".profile":      "echo dprof-loaded; PROFVAR=p\n",
		".bash_logout":  "echo ran > \"$HOME/logout-ran\"\n",
		"alt.rc":        "echo alt-loaded; RCVAR=alt\n",
	}
	without := func(names ...string) map[string]string {
		m := map[string]string{}
		for k, v := range files {
			m[k] = v
		}
		for _, n := range names {
			delete(m, n)
		}
		return m
	}
	hist := `H=declare -- HISTFILE="%H/.bash_history"`
	cases := []tc{
		{name: "interactive", arg0: "sting", files: files, banner: "rc-loaded", want: "R=1 P= L=n X= E=unset O=noposix " + hist},
		{name: "rcfile", arg0: "sting", files: files, rcfile: true, banner: "alt-loaded", want: "R=alt P= L=n X= E=unset O=noposix " + hist},
		{name: "norc", arg0: "sting", args: []string{"--norc"}, files: files, want: "R= P= L=n X= E=unset O=noposix " + hist},
		{name: "login argv0", arg0: "-sting", files: files, banner: "bprof-loaded", want: "R= P=bp L=y X= E=unset O=noposix " + hist, logout: "quit"},
		{name: "login -l profile", arg0: "sting", args: []string{"-l"}, files: without(".bash_profile"), banner: "dprof-loaded", want: "R= P=p L=y X= E=unset O=noposix " + hist, logout: "exit", status: 3},
		{name: "login keeps ENV and HISTFILE", arg0: "sting", args: []string{"--login"}, files: files, env: []string{"ENV=/x/env", "HISTFILE=/x/hist"}, banner: "bprof-loaded", want: `R= P=bp L=y X= E=/x/env O=noposix H=declare -x HISTFILE="/x/hist"`, logout: "exit"},
		{name: "login noprofile", arg0: "-sting", args: []string{"--noprofile"}, files: files, want: "R= P= L=y X= E=unset O=noposix " + hist, logout: "quit"},
	}
	for _, c := range cases {
		t.Run(c.name, func(t *testing.T) {
			t.Parallel()
			home := t.TempDir()
			for name, body := range c.files {
				os.WriteFile(filepath.Join(home, name), []byte(body), 0o644)
			}
			args := c.args
			if c.rcfile {
				args = append(args, "--rcfile", filepath.Join(home, "alt.rc"))
			}
			project := t.TempDir()
			s := startTerm(t, bin, c.arg0, stingEnv(t, home, c.env...), project, args...)
			prompt := filepath.Base(project) + " $ "
			s.wait(prompt)
			screen := s.log.plain()
			if c.banner != "" && !strings.Contains(screen, c.banner) {
				t.Fatalf("startup file output %q missing:\n%s", c.banner, screen)
			}
			for _, other := range []string{"rc-loaded", "bprof-loaded", "dprof-loaded", "alt-loaded"} {
				if other != c.banner && strings.Contains(screen, other) {
					t.Fatalf("%q read in %s:\n%s", other, c.name, screen)
				}
			}
			s.typeIn(probe)
			s.wait(strings.ReplaceAll(c.want, "%H", home) + "\r\n")
			s.wait(prompt)
			switch c.logout {
			case "quit":
				s.typeIn("/quit\r")
			default:
				s.typeIn("exit " + itoa(c.status) + "\r")
			}
			code := s.exitStatus()
			if code != c.status {
				t.Fatalf("exit status %d, want %d", code, c.status)
			}
			_, err := os.Stat(filepath.Join(home, "logout-ran"))
			if c.logout != "" && err != nil {
				t.Fatalf("~/.bash_logout did not run after %s", c.logout)
			}
			if c.logout == "" && err == nil {
				t.Fatal("~/.bash_logout ran for a non-login session")
			}
		})
	}
}

// TestTerminalFallback: when the terminal cannot start (here bash exits
// before its first prompt), sting says why and continues as bash.
func TestTerminalFallback(t *testing.T) {
	if testing.Short() {
		t.Skip("builds and drives the real binary")
	}
	bin := buildSting(t)
	home := t.TempDir()
	os.WriteFile(filepath.Join(home, ".bashrc"), []byte("if [[ -n $STING ]]; then exit 9; fi\nPS1='fallback-prompt$ '\n"), 0o644)
	s := startTerm(t, bin, "sting", stingEnv(t, home), t.TempDir(), "--model", "anthropic/x", "--no-sandbox")
	s.wait("sting: cannot start the terminal: ")
	s.wait("exited during startup")
	// --norc reaches bash; the terminal-only options do not.
	s.typeIn(`echo "fb-${STING-none}-$-"` + "\r")
	s.wait("fb-none-")
	s.typeIn("exit 4\r")
	code := s.exitStatus()
	if code != 4 {
		t.Fatalf("fallback bash status %d, want 4", code)
	}
}
