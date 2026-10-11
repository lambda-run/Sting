package main

import (
	"flag"
	"fmt"
	"io"
	"os"

	"github.com/lambda-run/Sting/classify"
)

func init() {
	register("ast", "print the Bash AST record of a file (spec/vectors/bash/README.md)", runAST)
}

// runAST prints the AST record of one input (a file, or stdin for "-" or
// no argument): exit 0 if it parsed, 1 on a parse error (the record is
// still printed), 2 on usage or I/O errors.
func runAST(args []string) int {
	fs := flag.NewFlagSet("ast", flag.ContinueOnError)
	recovered := fs.Bool("recover", false, "on error, add the RecoverErrors(16) file and its error")
	fs.Usage = func() {
		fmt.Fprintln(fs.Output(), "usage: sting ast [--recover] [file|-]")
		fs.PrintDefaults()
	}
	err := fs.Parse(args)
	if err != nil {
		return 2
	}
	if fs.NArg() > 1 {
		fs.Usage()
		return 2
	}
	var src []byte
	name := fs.Arg(0)
	if name == "" || name == "-" {
		src, err = io.ReadAll(os.Stdin)
	} else {
		src, err = os.ReadFile(name)
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting ast:", err)
		return 2
	}
	line, ok := classify.AppendRecord(nil, string(src), classify.RecordOptions{Recovered: *recovered})
	line = append(line, '\n')
	_, err = os.Stdout.Write(line)
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting ast:", err)
		return 2
	}
	if !ok {
		return 1
	}
	return 0
}
