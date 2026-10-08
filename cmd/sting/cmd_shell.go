package main

import (
	"context"
	"flag"
	"fmt"
	"os"

	"github.com/lambda-run/Sting/ui"
)

func init() {
	register("shell", "the inverted terminal (default): valid bash runs, everything else goes to the agent", runShell)
}

// sessionFlags are shared by `sting`, `sting shell` and `sting serve`.
func sessionFlags(fs *flag.FlagSet) (session, model *string, noSandbox *bool) {
	session = fs.String("session", "", `session name (default "default", or the pid if that one is live)`)
	model = fs.String("model", "", "model for new agent tasks as provider/model (default $STING_MODEL or "+defaultModelName()+")")
	noSandbox = fs.Bool("no-sandbox", false, "agents write straight to the project instead of a RAM sandbox")
	return session, model, noSandbox
}

func runShell(args []string) int {
	fs := flag.NewFlagSet("sting", flag.ContinueOnError)
	session, model, noSandbox := sessionFlags(fs)
	fs.Usage = func() {
		fmt.Fprintln(fs.Output(), "usage: sting [--session NAME] [--model provider/model] [--no-sandbox]")
		fmt.Fprintln(fs.Output(), "Starts the inverted terminal and serves the session for `sting attach`.")
		fs.PrintDefaults()
	}
	err := fs.Parse(args)
	if err != nil {
		return 2
	}
	if fs.NArg() > 0 {
		fmt.Fprintf(os.Stderr, "sting: unknown command %q (sting help lists them)\n", fs.Arg(0))
		return 2
	}
	code, err := ui.Run(context.Background(), ui.Options{Session: *session, Model: *model, Terminal: true, NoSandbox: *noSandbox})
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting:", err)
	}
	return code
}
