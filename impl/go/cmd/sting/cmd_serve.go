package main

import (
	"context"
	"flag"
	"fmt"
	"os"
	"os/signal"
	"syscall"

	"github.com/lambda-run/Sting/host"
	"github.com/lambda-run/Sting/session"
)

func init() {
	register("serve", "host a headless session (shell + agents) for `sting attach` clients", runServe)
}

func runServe(args []string) int {
	fs := flag.NewFlagSet("serve", flag.ContinueOnError)
	name := fs.String("session", "", `session name (default "default")`)
	model := fs.String("model", "", "model for new agent tasks as provider/model (default: the model setting)")
	noSandbox := fs.Bool("no-sandbox", false, "agents write straight to the project instead of a RAM sandbox")
	noNet := fs.Bool("no-net", false, "no network for the agents' sandboxes")
	fs.Usage = func() {
		fmt.Fprintln(fs.Output(), "usage: sting serve [--session NAME] [--model provider/model] [--no-sandbox] [--no-net]")
		fmt.Fprintln(fs.Output(), "Runs the session without a terminal until SIGINT/SIGTERM, /quit or the shell exits.")
		fs.PrintDefaults()
	}
	err := fs.Parse(args)
	if err != nil {
		return 2
	}
	if fs.NArg() > 0 {
		fs.Usage()
		return 2
	}
	if *noNet && *noSandbox {
		fmt.Fprintln(os.Stderr, "sting serve: --no-net needs the sandbox")
		return 2
	}
	if *model != "" {
		err := checkModel(*model)
		if err != nil {
			fmt.Fprintln(os.Stderr, "sting serve: --model:", err)
			return 2
		}
	}
	cfg, ok := loadConfig()
	if !ok {
		return 2
	}
	applySessionFlags(cfg, *model, *noSandbox, *noNet)
	sess := *name
	if sess == "" {
		sess = "default"
	}
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()
	fmt.Fprintln(os.Stderr, "sting: serving session", sess, "on", session.SocketPath(sess))
	code, err := host.Run(ctx, host.Options{Session: sess, Config: cfg})
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting serve:", err)
	}
	return code
}
