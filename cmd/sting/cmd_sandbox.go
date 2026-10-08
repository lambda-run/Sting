package main

import (
	"errors"
	"flag"
	"fmt"
	"os"
	"os/signal"
	"strconv"
	"strings"
	"syscall"

	"github.com/lambda-run/Sting/proc"
	"github.com/lambda-run/Sting/sandbox"
)

// The hidden `sting __sandbox-init` entry point is handled by the sandbox
// package's init function, before main runs, so every binary linking the
// package (tests included) can start sandboxes.

func init() {
	register("sandbox", "run a command in a RAM overlay of a directory, then list (or --apply) its changes", runSandbox)
}

func runSandbox(args []string) int {
	fs := flag.NewFlagSet("sandbox", flag.ContinueOnError)
	dir := fs.String("dir", "", "directory to overlay (default: current directory)")
	size := fs.String("size", "", "tmpfs cap: bytes or a k/m/g/t suffix, 1024-based (default: 50% of MemAvailable)")
	apply := fs.Bool("apply", false, "write the changes to the directory after the command exits")
	noNet := fs.Bool("no-net", false, "no network: own network namespace (also cuts off the host's abstract Unix sockets)")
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
	opts := sandbox.Options{NoNet: *noNet}
	if *size != "" {
		opts.SizeBytes, err = parseSize(*size)
		if err != nil {
			fmt.Fprintln(os.Stderr, "sting sandbox:", err)
			return 2
		}
	}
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

// parseSize reads "1048576", "512k", "64M", "2g", "1T" (1024-based).
func parseSize(s string) (int64, error) {
	num := strings.TrimRight(s, "kKmMgGtT")
	shift := 0
	switch strings.ToLower(s[len(num):]) {
	case "":
	case "k":
		shift = 10
	case "m":
		shift = 20
	case "g":
		shift = 30
	case "t":
		shift = 40
	default:
		return 0, fmt.Errorf("bad size %q", s)
	}
	n, err := strconv.ParseInt(num, 10, 64)
	if err != nil || n <= 0 || n > (1<<62)>>shift {
		return 0, errors.New("bad size " + strconv.Quote(s))
	}
	return n << shift, nil
}
