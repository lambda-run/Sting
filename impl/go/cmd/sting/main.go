// Command sting is the Sting agent harness: an inverted terminal where valid
// bash runs and everything else goes to a model.
//
// Each subcommand lives in its own cmd_<name>.go file and registers itself
// from init(). Arguments follow spec/shell.md "Running as the user's
// shell": global options, then a subcommand, else terminal options when
// there is a terminal, else sting is exactly bash.
package main

import (
	"errors"
	"fmt"
	"os"
	"sort"
	"strings"

	"github.com/lambda-run/Sting/config"
)

// Version is stamped at link time with -ldflags "-X main.Version=...".
var Version = "dev"

type command struct {
	summary string
	run     func(args []string) int
}

var commands = map[string]command{}

// register adds a subcommand. Duplicate names are a programming error.
func register(name, summary string, run func(args []string) int) {
	_, dup := commands[name]
	if dup {
		panic("sting: duplicate subcommand " + name)
	}
	commands[name] = command{summary: summary, run: run}
}

// loginShell: sting's argv[0] starts with "-", as login, sshd and tmux
// start a login shell.
var loginShell bool

func main() {
	os.Exit(dispatch(os.Args[0], os.Args[1:]))
}

func dispatch(arg0 string, args []string) int {
	loginShell = strings.HasPrefix(arg0, "-")
	o, rest, err := config.SplitGlobal(args)
	if err != nil {
		errorf("%v", err)
		return 2
	}
	globalConfig = o
	if len(rest) > 0 {
		switch rest[0] {
		case "help":
			usage()
			return 0
		case "version":
			fmt.Println("sting", Version)
			return 0
		}
		c, ok := commands[rest[0]]
		if ok {
			return c.run(rest[1:])
		}
	}
	if len(rest) == 1 {
		switch rest[0] {
		case "-h", "--help":
			usage()
			return 0
		case "-V", "--version":
			fmt.Println("sting", Version)
			return 0
		}
	}
	t, bad, err := parseTerminal(rest)
	if err != nil {
		errorf("%v", err)
		return 2
	}
	if bad == "" && interactive(t) {
		code, err := runTerminal(t)
		var start startError
		if errors.As(err, &start) {
			errorf("cannot start the terminal: %v", start.err)
			return delegate(loginShell, stripTerminalOnly(rest))
		}
		if err != nil {
			errorf("%v", err)
		}
		return code
	}
	name := firstTerminalOnly(rest)
	if name != "" {
		errorf("%s only applies to the interactive terminal", name)
		return 2
	}
	return delegate(loginShell, rest)
}

func errorf(format string, a ...any) {
	fmt.Fprintf(os.Stderr, "sting: "+format+"\n", a...)
}

func usage() {
	names := make([]string, 0, len(commands)+2)
	summaries := map[string]string{"help": "print this help", "version": "print the version"}
	for n, c := range commands {
		// Commands named __* are internal entry points, not listed.
		if strings.HasPrefix(n, "__") {
			continue
		}
		summaries[n] = c.summary
	}
	for n := range summaries {
		names = append(names, n)
	}
	sort.Strings(names)
	fmt.Print(`usage: sting [--config FILE] [--set KEY=VALUE]... [terminal options]
       sting [--config FILE] [--set KEY=VALUE]... command [args]
       sting [bash options] [-c command | script] [args]

On a terminal, sting starts the inverted terminal: valid bash runs,
everything else goes to the agent. Otherwise it runs bash with the same
arguments, so it can be the login shell.

terminal options:
  --session NAME  --model provider/id  --no-sandbox  --no-net
  -l, --login  -i  --noprofile  --norc  --rcfile FILE  --init-file FILE

commands:
`)
	for _, n := range names {
		fmt.Printf("  %-10s %s\n", n, summaries[n])
	}
}
