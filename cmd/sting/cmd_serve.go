package main

import (
	"context"
	"flag"
	"fmt"
	"os"
	"os/signal"
	"syscall"

	"github.com/lambda-run/Sting/llm"
	"github.com/lambda-run/Sting/session"
	"github.com/lambda-run/Sting/ui"
)

func init() {
	register("serve", "host a headless session (shell + agents) for `sting attach` clients", runServe)
}

func defaultModelName() string { return llm.DefaultModel }

func runServe(args []string) int {
	fs := flag.NewFlagSet("serve", flag.ContinueOnError)
	name, model, noSandbox := sessionFlags(fs)
	fs.Usage = func() {
		fmt.Fprintln(fs.Output(), "usage: sting serve [--session NAME] [--model provider/model] [--no-sandbox]")
		fmt.Fprintln(fs.Output(), "Runs the session without a terminal until SIGINT/SIGTERM, /quit or the shell exits.")
		fs.PrintDefaults()
	}
	err := fs.Parse(args)
	if err != nil {
		return 2
	}
	sess := *name
	if sess == "" {
		sess = "default"
	}
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()
	fmt.Fprintln(os.Stderr, "sting: serving session", sess, "on", session.SocketPath(sess))
	code, err := ui.Run(ctx, ui.Options{Session: sess, Model: *model, NoSandbox: *noSandbox})
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting serve:", err)
	}
	return code
}
