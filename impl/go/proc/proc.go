// Package proc is the seam between things that start processes (the
// persistent shell) and places processes can run (the host, a RAM sandbox).
package proc

import (
	"errors"
	"os"
	"strings"
	"syscall"
)

// Process is a started child.
type Process interface {
	Pid() int
	Signal(sig syscall.Signal) error
	// Wait blocks until the process exits and returns its exit status
	// (128+signal when killed by a signal).
	Wait() (int, error)
}

// WaitStatuser reports the raw wait status word instead of Wait's shell
// convention: 128+signal cannot distinguish `exit 137` from `kill -9`,
// so a caller that must encode termination precisely (the exec reply)
// prefers the raw word. One-shot like Wait — pick one.
type WaitStatuser interface {
	WaitStatus() (int, error)
}

// Spec describes a process to start. Files[i] becomes fd i in the child
// (so Files[0..2] are stdin/stdout/stderr); a nil entry leaves that fd
// closed. Setsid starts a new session; Setctty additionally makes Files[0]
// its controlling terminal (PTY children). Setpgid makes the child its own
// process-group leader so Signal can reach the whole group — the shape a
// terminal's ^C has on the foreground group. Path is the program to run when
// it differs from Argv[0] (a login shell's argv[0] is "-bash"); "" runs
// Argv[0]. A Path or Argv[0] without a slash is looked up in the PATH of Env.
type Spec struct {
	Path    string
	Argv    []string
	Env     []string
	Dir     string
	Files   []*os.File
	Setsid  bool
	Setctty bool
	Setpgid bool
}

// Spawner starts a process somewhere.
type Spawner interface {
	Spawn(spec Spec) (Process, error)
}

// Host starts processes directly on this machine.
type Host struct{}

func (Host) Spawn(spec Spec) (Process, error) {
	if len(spec.Argv) == 0 {
		return nil, errors.New("proc: empty argv")
	}
	path := spec.Path
	if path == "" {
		path = spec.Argv[0]
	}
	if !strings.Contains(path, "/") {
		found, err := LookPath(path, spec.Env)
		if err != nil {
			return nil, err
		}
		path = found
	}
	attr := &os.ProcAttr{
		Dir:   spec.Dir,
		Env:   spec.Env,
		Files: spec.Files,
		Sys: &syscall.SysProcAttr{
			Setsid:  spec.Setsid,
			Setctty: spec.Setctty,
			Ctty:    0,
			Setpgid: spec.Setpgid,
		},
	}
	p, err := os.StartProcess(path, spec.Argv, attr)
	if err != nil {
		return nil, err
	}
	return &osProcess{p: p, group: spec.Setpgid}, nil
}

type osProcess struct {
	p     *os.Process
	group bool
}

func (o *osProcess) Pid() int { return o.p.Pid }

// Signal sends sig to the process — to its whole process group when the
// spec made it a group leader, matching terminal group delivery. The
// direct signal still goes to the leader: kill(-pgid) alone loses the
// reap-owner status on a pid the caller itself must wait on.
func (o *osProcess) Signal(sig syscall.Signal) error {
	if o.group {
		_ = syscall.Kill(-o.p.Pid, sig)
	}
	return o.p.Signal(sig)
}

// WaitStatus reaps the child and returns the raw wait status word.
func (o *osProcess) WaitStatus() (int, error) {
	st, err := o.p.Wait()
	if err != nil {
		return -1, err
	}
	return int(st.Sys().(syscall.WaitStatus)), nil
}

func (o *osProcess) Wait() (int, error) {
	ws, err := o.WaitStatus()
	if err != nil {
		return -1, err
	}
	return ExitStatus(syscall.WaitStatus(ws)), nil
}

// ExitStatus maps a wait status to a shell-style exit code.
func ExitStatus(ws syscall.WaitStatus) int {
	if ws.Signaled() {
		return 128 + int(ws.Signal())
	}
	return ws.ExitStatus()
}

// LookPath finds an executable named name using PATH from env (falling
// back to this process's PATH).
func LookPath(name string, env []string) (string, error) {
	path := os.Getenv("PATH")
	for _, kv := range env {
		v, ok := strings.CutPrefix(kv, "PATH=")
		if ok {
			path = v
		}
	}
	for _, dir := range strings.Split(path, ":") {
		if dir == "" {
			dir = "."
		}
		candidate := dir + "/" + name
		st, err := os.Stat(candidate)
		if err != nil || st.IsDir() || st.Mode().Perm()&0o111 == 0 {
			continue
		}
		return candidate, nil
	}
	return "", errors.New("proc: " + name + ": not found in PATH")
}
