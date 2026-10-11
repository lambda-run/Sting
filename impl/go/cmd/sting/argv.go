package main

import (
	"errors"
	"os"
	"strings"
	"syscall"

	"github.com/lambda-run/Sting/llm"
	"github.com/lambda-run/Sting/proc"
	"github.com/lambda-run/Sting/term"
)

// termOpts are the terminal options of spec/shell.md "Running as the
// user's shell", rule 3.
type termOpts struct {
	session     string
	model       string
	noSandbox   bool
	noNet       bool
	login       bool // -l, --login
	interactive bool // -i
	noProfile   bool
	noRC        bool
	rcFile      string // --rcfile/--init-file FILE
}

// errUsage is a command-line error: printed as "sting: <msg>", status 2.
type errUsage string

func (e errUsage) Error() string { return string(e) }

// terminalOnly reports whether a is a terminal-only option (one bash does
// not have) and whether it takes a value as the next argument.
func terminalOnly(a string) (name string, value bool) {
	switch a {
	case "--session", "--model":
		return a, true
	case "--no-sandbox", "--no-net":
		return a, false
	}
	name, _, eq := strings.Cut(a, "=")
	if eq && (name == "--session" || name == "--model") {
		return name, false
	}
	return "", false
}

// parseTerminal reads args as terminal options. bad is the first argument
// that is not one ("" when they all are); err is a usage error (a
// terminal-only option without its value).
func parseTerminal(args []string) (t termOpts, bad string, err error) {
	for i := 0; i < len(args); i++ {
		a := args[i]
		name, value := terminalOnly(a)
		if name != "" {
			v := ""
			if value {
				if i+1 >= len(args) {
					return t, "", errUsage("flag needs an argument: " + name)
				}
				i++
				v = args[i]
			} else {
				_, v, _ = strings.Cut(a, "=")
			}
			switch name {
			case "--session":
				t.session = v
			case "--model":
				t.model = v
			case "--no-sandbox":
				t.noSandbox = true
			case "--no-net":
				t.noNet = true
			}
			continue
		}
		switch a {
		case "--login":
			t.login = true
		case "--noprofile":
			t.noProfile = true
		case "--norc":
			t.noRC = true
		case "--rcfile", "--init-file":
			if i+1 >= len(args) {
				return t, a, nil
			}
			i++
			t.rcFile = args[i]
		default:
			if !liCluster(a) {
				return t, a, nil
			}
			t.login = t.login || strings.Contains(a, "l")
			t.interactive = t.interactive || strings.Contains(a, "i")
		}
	}
	return t, "", nil
}

// liCluster: a short-option cluster made only of l and i ("-l", "-li").
func liCluster(a string) bool {
	if len(a) < 2 || a[0] != '-' {
		return false
	}
	for _, c := range a[1:] {
		if c != 'l' && c != 'i' {
			return false
		}
	}
	return true
}

// firstTerminalOnly returns the first terminal-only option among bash's
// leading options in args ("" if none). Bash's options end at the first
// argument not starting with - or +, at "--", or at a lone - or +; -o, +o,
// -O and +O (one value per occurrence in a cluster), --rcfile and
// --init-file take the next argument. Arguments after the options
// (`sting script --model m`, `sting -c cmd --model`) belong to the script.
func firstTerminalOnly(args []string) string {
	for i := 0; i < len(args); i++ {
		a := args[i]
		if a == "" || a == "--" || a == "-" || a == "+" || (a[0] != '-' && a[0] != '+') {
			return ""
		}
		name, _ := terminalOnly(a)
		if name != "" {
			return name
		}
		switch {
		case a == "--rcfile" || a == "--init-file":
			i++
		case strings.HasPrefix(a, "--"):
		default:
			i += strings.Count(a[1:], "o") + strings.Count(a[1:], "O")
		}
	}
	return ""
}

// stripTerminalOnly removes terminal-only options and their values from
// an argument list made only of terminal options (rule 6: bash would
// reject them).
func stripTerminalOnly(args []string) []string {
	out := make([]string, 0, len(args))
	for i := 0; i < len(args); i++ {
		name, value := terminalOnly(args[i])
		switch {
		case name == "":
			out = append(out, args[i])
			if args[i] == "--rcfile" || args[i] == "--init-file" {
				i++
				if i < len(args) {
					out = append(out, args[i])
				}
			}
		case value:
			i++
		}
	}
	return out
}

// interactive is rule 3's test: bash's own (stdin and stderr terminals,
// or -i) plus stdout, where Sting draws.
func interactive(t termOpts) bool {
	return term.IsTerminal(0) && term.IsTerminal(1) && (term.IsTerminal(2) || t.interactive)
}

// defaultPath is where bash is looked for when PATH is unset (glibc
// execvp's default).
const defaultPath = "/bin:/usr/bin"

var errNoBash = errors.New("bash not found in PATH")

// findBash returns the first bash on PATH.
func findBash() (string, error) {
	path, ok := os.LookupEnv("PATH")
	if !ok {
		path = defaultPath
	}
	bash, err := proc.LookPath("bash", []string{"PATH=" + path})
	if err != nil {
		return "", errNoBash
	}
	return bash, nil
}

// delegate replaces Sting with bash (rule 4): every argument unchanged,
// argv[0] "-bash" for a login shell, the environment as is. It returns
// only on failure.
func delegate(login bool, args []string) int {
	bash, err := findBash()
	if err != nil {
		errorf("%v", err)
		return 127
	}
	arg0 := "bash"
	if login {
		arg0 = "-bash"
	}
	err = syscall.Exec(bash, append([]string{arg0}, args...), os.Environ())
	errorf("bash: %v", err)
	return 126
}

// checkModel validates a --model value; the error is llm's message
// without its code (`model "x" is not anthropic/<id> or openai/<id>`).
func checkModel(m string) error {
	_, _, err := llm.SplitModel(m)
	var le *llm.Error
	if errors.As(err, &le) {
		return errors.New(le.Message)
	}
	return err
}
