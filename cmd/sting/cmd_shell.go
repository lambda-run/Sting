package main

import (
	"context"
	"fmt"

	"github.com/lambda-run/Sting/config"
	"github.com/lambda-run/Sting/ui"
)

func init() {
	register("shell", "the inverted terminal (default): valid bash runs, everything else goes to the agent", runShell)
}

// startError is why the terminal could not start (rule 6).
type startError struct{ err error }

func (e startError) Error() string { return e.err.Error() }

const shellUsage = `usage: sting shell [--session NAME] [--model provider/id] [--no-sandbox] [--no-net]
                   [-l|--login] [-i] [--noprofile] [--norc] [--rcfile FILE|--init-file FILE]
Starts the inverted terminal and serves the session for ` + "`sting attach`" + `.
`

// runShell is `sting shell`: always the terminal, never bash (no rule 4).
func runShell(args []string) int {
	if len(args) == 1 && (args[0] == "-h" || args[0] == "--help") {
		fmt.Print(shellUsage)
		return 0
	}
	t, bad, err := parseTerminal(args)
	if err == nil && bad != "" {
		err = errUsage("shell: not a terminal option: " + bad)
	}
	if err != nil {
		errorf("%v", err)
		return 2
	}
	code, err := runTerminal(t)
	if err != nil {
		errorf("%v", err)
	}
	return code
}

// runTerminal loads the configuration, applies the terminal's flags and
// runs the interactive session. A startError means the terminal never
// came up (the caller may fall back to bash); any other error is a usage
// error (status 2).
func runTerminal(t termOpts) (int, error) {
	if t.noNet && t.noSandbox {
		return 2, errUsage("--no-net needs the sandbox")
	}
	if t.model != "" {
		err := checkModel(t.model)
		if err != nil {
			return 2, errUsage("--model: " + err.Error())
		}
	}
	cfg, diags, err := config.Load(globalConfig)
	if err != nil {
		return 2, errUsage(err.Error())
	}
	applySessionFlags(cfg, t.model, t.noSandbox, t.noNet)
	code, err := ui.Run(context.Background(), ui.Options{
		Session:   t.session,
		Terminal:  true,
		Config:    cfg,
		Diags:     diags,
		Login:     loginShell || t.login,
		NoProfile: t.noProfile,
		NoRC:      t.noRC,
		RCFile:    t.rcFile,
	})
	if err != nil {
		return 1, startError{err}
	}
	return code, nil
}

// applySessionFlags is the command-line layer of spec/config.md for
// `sting`, `sting shell` and `sting serve`.
func applySessionFlags(cfg *config.Config, model string, noSandbox, noNet bool) {
	if model != "" {
		cfg.Model = model
	}
	if noSandbox {
		cfg.Sandbox.Enabled = false
	}
	if noNet {
		cfg.Sandbox.Network = false
	}
}
