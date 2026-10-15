package main

import (
	"fmt"
	"io"
	"os"

	"github.com/lambda-run/Sting/toml"
)

func init() {
	register("toml", "decode TOML 1.1.0 from stdin and print it as toml-test tagged JSON", runTOML)
}

// runTOML decodes stdin. Exit 0 with the tagged JSON on stdout, or exit 1
// with one "line:col: message" line on stderr. No other status is used.
func runTOML(args []string) (code int) {
	defer func() {
		r := recover()
		if r != nil {
			fmt.Fprintln(os.Stderr, "1:1: internal error:", r)
			code = 1
		}
	}()
	if len(args) > 0 {
		fmt.Fprintln(os.Stderr, "usage: sting toml < file.toml")
		return 1
	}
	src, err := io.ReadAll(os.Stdin)
	if err != nil {
		fmt.Fprintln(os.Stderr, "1:1:", err)
		return 1
	}
	doc, err := toml.Parse(src)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 1
	}
	out := append(doc.TaggedJSON(), '\n')
	_, err = os.Stdout.Write(out)
	if err != nil {
		return 1
	}
	return 0
}
