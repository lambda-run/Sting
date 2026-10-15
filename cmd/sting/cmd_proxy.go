package main

import (
	"context"
	"flag"
	"fmt"
	"os"
	"os/signal"
	"syscall"

	"github.com/lambda-run/Sting/auth"
	"github.com/lambda-run/Sting/llm"
	"github.com/lambda-run/Sting/proxy"
)

func init() {
	register("proxy", "serve native and upstream gateway model routes; GET /v1/usage, /v1/requests", runProxy)
}

func runProxy(args []string) int {
	conf, ok := loadConfig()
	if !ok {
		return 2
	}
	fs := flag.NewFlagSet("proxy", flag.ContinueOnError)
	listen := fs.String("listen", conf.Proxy.Listen, "listen address; non-loopback requires --token (configuration: proxy.listen)")
	token := fs.String("token", os.Getenv("STING_PROXY_TOKEN"), "require Authorization: Bearer <token> (default $STING_PROXY_TOKEN)")
	per := fs.Int("per-account", conf.Proxy.PerAccount, "concurrent upstream requests per account (configuration: proxy.per_account)")
	err := fs.Parse(args)
	if err != nil {
		return 2
	}
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()
	s := proxy.New(auth.NewResolver(), proxy.Options{Token: *token, PerAccount: *per, Bases: llm.Bases(conf.Bases())})
	fmt.Fprintf(os.Stderr, "sting proxy listening on http://%s (POST /v1/messages, /v1/responses, /v1/chat/completions, /v1/sting/stream; GET /v1/usage, /v1/requests)\n", *listen)
	err = proxy.Serve(ctx, *listen, s)
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting proxy:", err)
		return 1
	}
	return 0
}
