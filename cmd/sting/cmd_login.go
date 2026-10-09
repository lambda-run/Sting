package main

import (
	"context"
	"fmt"
	"os"
	"os/signal"

	"github.com/lambda-run/Sting/auth"
)

func init() {
	register("login", "log in with a Claude or ChatGPT subscription: sting login claude|codex", runLogin)
}

func runLogin(args []string) int {
	if len(args) != 1 || (args[0] != "claude" && args[0] != "codex") {
		fmt.Fprintln(os.Stderr, "usage: sting login claude|codex")
		return 2
	}
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt)
	defer stop()
	r := auth.NewResolver()
	c, err := r.Login(ctx, args[0], os.Stdin, os.Stderr)
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting login:", err)
		return 1
	}
	who := c.AccountID
	if who == "" {
		who = "account"
	}
	fmt.Fprintf(os.Stderr, "logged in to %s (%s), stored in %s as %s\n", c.Provider, who, r.StingPath(), c.Source)
	return 0
}
