package main

import (
	"flag"
	"fmt"
	"os"
	"os/signal"
	"syscall"

	"github.com/lambda-run/Sting/config"
	"github.com/lambda-run/Sting/proc"
	"github.com/lambda-run/Sting/sandbox"
	"github.com/lambda-run/Sting/toml"
)

// The hidden `sting __sandbox-init` entry point is handled by the sandbox
// package's init function, before main runs, so every binary linking the
// package (tests included) can start sandboxes.

func init() {
	register("sandbox", "run a command in a RAM overlay of a directory, then list (or --apply) its changes", runSandbox)
}

func runSandbox(args []string) int {
	conf, ok := loadConfig()
	if !ok {
		return 2
	}
	fs := flag.NewFlagSet("sandbox", flag.ContinueOnError)
	dir := fs.String("dir", "", "directory to overlay (default: current directory)")
	size := fs.String("size", conf.Sandbox.Size, "tmpfs cap: N% of MemAvailable, or bytes with an optional k, M, G or T suffix, 1024-based (configuration: sandbox.size)")
	apply := fs.Bool("apply", false, "write the changes to the directory after the command exits")
	noNet := fs.Bool("no-net", false, "no network: own network namespace, which also cuts off the host's abstract Unix sockets (sandbox.network = false)")
	fs.Usage = func() {
		fmt.Fprintln(fs.Output(), "usage: sting sandbox [--dir D] [--size S] [--apply] [--no-net] -- cmd [args...]")
		fs.PrintDefaults()
	}
	err := fs.Parse(args)
	if err != nil {
		return 2
	}
	argv := fs.Args()
	if len(argv) == 0 {
		fs.Usage()
		return 2
	}
	bytes, percent, ok := config.ParseSize(*size)
	if !ok {
		fmt.Fprintf(os.Stderr, "sting sandbox: --size: %s is not a size (N%%, or bytes with an optional k, M, G or T suffix)\n", toml.Quote(*size))
		return 2
	}
	opts := sandbox.Options{SizeBytes: bytes, SizePercent: percent, NoNet: *noNet || !conf.Sandbox.Network}
	if *dir == "" {
		*dir, err = os.Getwd()
		if err != nil {
			fmt.Fprintln(os.Stderr, "sting sandbox:", err)
			return 1
		}
	}

	sb, err := sandbox.New(*dir, opts)
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting:", err)
		return 1
	}
	defer sb.Close()

	// The command shares this process group and terminal: ^C and ^\ are
	// for it, not for us.
	sigs := make(chan os.Signal, 1)
	signal.Notify(sigs, syscall.SIGINT, syscall.SIGQUIT)
	p, err := sb.Spawn(proc.Spec{
		Argv:  argv,
		Env:   os.Environ(),
		Dir:   sb.Lower(),
		Files: []*os.File{os.Stdin, os.Stdout, os.Stderr},
	})
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting:", err)
		return 127
	}
	status, err := p.Wait()
	signal.Stop(sigs)
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting:", err)
		return 1
	}

	changes, err := sb.Diff()
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting:", err)
		return 1
	}
	for _, c := range changes {
		if c.Ignored {
			fmt.Fprintf(os.Stderr, "%s %s (ignored)\n", c.Op, c.Path)
		} else {
			fmt.Fprintf(os.Stderr, "%s %s\n", c.Op, c.Path)
		}
	}
	if *apply {
		n, err := sb.Apply(nil, "")
		if err != nil {
			fmt.Fprintln(os.Stderr, "sting:", err)
			return 1
		}
		fmt.Fprintf(os.Stderr, "applied %d to %s\n", n, sb.Lower())
	}
	err = sb.Close()
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting:", err)
		return 1
	}
	return status
}
