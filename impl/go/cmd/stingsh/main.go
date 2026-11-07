// Command sting-sh is the guest-side shell multiplexer: it spawns the real
// child with extra pipes (fd3 = command input, fd4 = state output, fd0 =
// /dev/null) and bridges them over its own stdio, which rides the wire's
// three channel lanes. The host Spawn passes fd 3 and fd 4 live pipe ends;
// this side turns the lanes back into the matching descriptors.
//
// Wire mapping (host side):
//
//	channel 1 (send)    -> sting-sh stdin  -> child fd3 (commands)
//	channel 2 (receive) <- sting-sh stdout <- child fd1+fd2 (merged output)
//	channel 3 (receive) <- sting-sh stderr <- child fd4 (state records)
package main

import (
	"fmt"
	"io"
	"os"
	"os/exec"
	"sync"
	"syscall"
	"time"
)

func fail(msg string, err error) {
	fmt.Fprintf(os.Stderr, "sting-sh: %s: %v\n", msg, err)
	os.Exit(127)
}

func main() {
	// argv[0]=sting-sh, argv[1:]=child argv
	if len(os.Args) < 2 {
		fmt.Fprintln(os.Stderr, "sting-sh: no child argv")
		os.Exit(2)
	}
	argv := os.Args[1:]

	// Pipes for the child's extra descriptors and merged output.
	cmdR, cmdW, err := os.Pipe()
	if err != nil {
		fail("cmd pipe", err)
	}
	outR, outW, err := os.Pipe()
	if err != nil {
		fail("out pipe", err)
	}
	stateR, stateW, err := os.Pipe()
	if err != nil {
		fail("state pipe", err)
	}
	devnull, err := os.OpenFile(os.DevNull, os.O_RDONLY, 0)
	if err != nil {
		fail("devnull", err)
	}
	// rc path comes through argv (--rcfile <path>); no live fd needed.

	c := exec.Command(argv[0])
	c.Args = argv
	c.Env = os.Environ()
	c.Dir, _ = os.Getwd()
	// ExtraFiles[i] becomes fd 3+i in the child: fd3=cmdR, fd4=stateW.
	// fd0=/dev/null, fd1=fd2=outW (merged output).
	c.Stdin = devnull
	c.Stdout = outW
	c.Stderr = outW
	c.ExtraFiles = []*os.File{cmdR, stateW}
	// Setsid detaches the child into its own session so its job-control
	// groups stay contained under it.
	c.SysProcAttr = &syscall.SysProcAttr{Setsid: true}
	if err := c.Start(); err != nil {
		fail("spawn "+argv[0], err)
	}
	// Parent ends of the child pipes are no longer needed here.
	cmdR.Close()
	outW.Close()
	stateW.Close()
	devnull.Close()

	var wg sync.WaitGroup
	// our stdin (channel 1) -> child fd3 (command input)
	wg.Add(1)
	go func() {
		defer wg.Done()
		_, _ = io.Copy(cmdW, os.Stdin)
		cmdW.Close()
	}()
	// child fd1+fd2 merged output -> our stdout (channel 2)
	wg.Add(1)
	go func() {
		defer wg.Done()
		_, _ = io.Copy(os.Stdout, outR)
		outR.Close()
	}()
	// child fd4 state -> our stderr (channel 3)
	wg.Add(1)
	go func() {
		defer wg.Done()
		_, _ = io.Copy(os.Stderr, stateR)
		stateR.Close()
	}()

	werr := c.Wait()
	// Give the output pumps a moment to flush the child's last bytes.
	done := make(chan struct{})
	go func() { wg.Wait(); close(done) }()
	select {
	case <-done:
	case <-time.After(2 * time.Second):
	}
	if werr != nil {
		if ee, ok := werr.(*exec.ExitError); ok {
			if ws, ok := ee.Sys().(syscall.WaitStatus); ok {
				if ws.Signaled() {
					os.Exit(128 + int(ws.Signal()))
				}
				os.Exit(ws.ExitStatus())
			}
		}
		os.Exit(127)
	}
}

