// Command sting is the Sting agent harness: an inverted terminal where valid
// bash runs and everything else goes to a model.
//
// Each subcommand lives in its own cmd_<name>.go file and registers itself
// from init(); `sting` with no subcommand starts the interactive terminal.
package main

import (
	"fmt"
	"os"
	"sort"
)

// Version is stamped at link time with -ldflags "-X main.Version=...".
var Version = "dev"

type command struct {
	summary string
	run     func(args []string) int
}

var commands = map[string]command{}

// register adds a subcommand. Duplicate names are a programming error.
func register(name, summary string, run func(args []string) int) {
	_, dup := commands[name]
	if dup {
		panic("sting: duplicate subcommand " + name)
	}
	commands[name] = command{summary: summary, run: run}
}

func main() {
	os.Exit(dispatch(os.Args[1:]))
}

func dispatch(args []string) int {
	if len(args) == 0 {
		return runDefault(nil)
	}
	switch args[0] {
	case "-h", "--help", "help":
		usage()
		return 0
	case "-V", "--version", "version":
		fmt.Println("sting", Version)
		return 0
	}
	c, ok := commands[args[0]]
	if !ok {
		return runDefault(args)
	}
	return c.run(args[1:])
}

// runDefault starts the interactive terminal, passing through any flags.
func runDefault(args []string) int {
	c, ok := commands["shell"]
	if !ok {
		fmt.Fprintln(os.Stderr, "sting: interactive terminal not built into this binary")
		return 2
	}
	return c.run(args)
}

func usage() {
	names := make([]string, 0, len(commands))
	for n := range commands {
		names = append(names, n)
	}
	sort.Strings(names)
	fmt.Println("usage: sting [command] [args]")
	fmt.Println()
	fmt.Println("With no command, sting starts the inverted terminal.")
	fmt.Println()
	for _, n := range names {
		fmt.Printf("  %-10s %s\n", n, commands[n].summary)
	}
}
