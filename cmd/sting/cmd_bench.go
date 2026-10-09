package main

import (
	"bufio"
	"context"
	"flag"
	"fmt"
	"os"
	"os/signal"
	"strings"

	"github.com/lambda-run/Sting/bench"
)

func init() {
	register("bench", "measure footprint and throughput (JSON lines {name, value, unit, conditions})", runBench)
}

func runBench(args []string) int {
	fs := flag.NewFlagSet("bench", flag.ContinueOnError)
	asJSON := fs.Bool("json", true, "JSON lines (default); --json=false prints a table")
	only := fs.String("only", "", "comma-separated measurement names: "+strings.Join(bench.Names, ","))
	spec := fs.String("spec", "", "spec directory holding vectors/ (default: find spec/vectors upward from the cwd)")
	err := fs.Parse(args)
	if err != nil {
		return 2
	}
	opt := bench.Options{SpecDir: *spec}
	if *only != "" {
		opt.Only = map[string]bool{}
		known := map[string]bool{}
		for _, n := range bench.Names {
			known[n] = true
		}
		for _, n := range strings.Split(*only, ",") {
			n = strings.TrimSpace(n)
			if !known[n] {
				fmt.Fprintf(os.Stderr, "sting bench: unknown measurement %q (have %s)\n", n, strings.Join(bench.Names, ","))
				return 2
			}
			opt.Only[n] = true
		}
	}
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt)
	defer stop()
	out := bufio.NewWriter(os.Stdout)
	defer out.Flush()
	err = bench.Run(ctx, opt, func(r bench.Result) {
		if *asJSON {
			bench.WriteJSON(out, r)
		} else {
			fmt.Fprintf(out, "%-22s %14.1f %s\n", r.Name, r.Value, r.Unit)
		}
		out.Flush()
	})
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting bench:", err)
		return 1
	}
	return 0
}
