package main

import (
	"bufio"
	"encoding/json"
	"flag"
	"fmt"
	"os"

	"github.com/lambda-run/Sting/classify"
	"github.com/lambda-run/Sting/types"
)

func init() {
	register("classify", "route input as shell or llm (spec/classify.md)", runClassify)
}

// runClassify classifies each argument, or each stdin line when there are
// none. Stdin behaves like the terminal: after a `more` result the next
// line is appended to the buffer with "\n" and the whole is classified again.
func runClassify(args []string) int {
	fs := flag.NewFlagSet("classify", flag.ContinueOnError)
	asJSON := fs.Bool("json", false, "print each result as a types.Routed JSON object")
	force := fs.String("force", "", "skip classification: shell or llm")
	fs.Usage = func() {
		fmt.Fprintln(fs.Output(), "usage: sting classify [--json] [--force shell|llm] [text ...]")
		fs.PrintDefaults()
	}
	err := fs.Parse(args)
	if err != nil {
		return 2
	}
	in := types.Input{Force: types.Route(*force)}
	if in.Force != "" && in.Force != types.RouteShell && in.Force != types.RouteLLM {
		fmt.Fprintf(os.Stderr, "sting classify: --force must be shell or llm, not %q\n", *force)
		return 2
	}
	cwd, err := os.Getwd()
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting classify:", err)
		return 2
	}
	env := classify.NewHostEnv(classify.State{Cwd: cwd, Path: os.Getenv("PATH")})
	out := bufio.NewWriter(os.Stdout)
	defer out.Flush()
	emit := func(r types.Routed) error {
		if *asJSON {
			enc := json.NewEncoder(out)
			enc.SetEscapeHTML(false)
			return enc.Encode(r)
		}
		_, werr := fmt.Fprintf(out, "%s\t%s\t%s\n", r.Route, r.Reason, r.Detail)
		return werr
	}
	if fs.NArg() > 0 {
		for _, text := range fs.Args() {
			in.Text = text
			err = emit(classify.Classify(in, env))
			if err != nil {
				fmt.Fprintln(os.Stderr, "sting classify:", err)
				return 1
			}
		}
		return 0
	}
	sc := bufio.NewScanner(os.Stdin)
	sc.Buffer(make([]byte, 64*1024), 1<<20)
	buf, more := "", false
	for sc.Scan() {
		if more {
			buf += "\n" + sc.Text()
		} else {
			buf = sc.Text()
		}
		in.Text = buf
		r := classify.Classify(in, env)
		more = r.Route == types.RouteMore
		err = emit(r)
		if err != nil {
			fmt.Fprintln(os.Stderr, "sting classify:", err)
			return 1
		}
	}
	err = sc.Err()
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting classify:", err)
		return 1
	}
	return 0
}
