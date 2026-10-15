package main

import (
	"fmt"
	"os"

	"github.com/lambda-run/Sting/ui"
)

func init() {
	register("attach", "join a running session as a remote terminal (no PTY passthrough)", runAttach)
}

func runAttach(args []string) int {
	if len(args) > 1 || (len(args) == 1 && (args[0] == "-h" || args[0] == "--help")) {
		fmt.Println(ui.AttachUsage)
		if len(args) == 1 {
			return 0
		}
		return 2
	}
	name := ""
	if len(args) == 1 {
		name = args[0]
	}
	path, err := ui.FindSession(name)
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting:", err)
		return 1
	}
	code, err := ui.Attach(path, "", Version)
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting attach:", err)
	}
	return code
}
