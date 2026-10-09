// Package shell runs one long-lived bash per spec/shell.md: commands go in
// on fd 3 (NUL-terminated), a barrier OSC marks the end of each command's
// output on the PTY (or stdout pipe), and a state record (status, cwd,
// PATH, functions, aliases) arrives on fd 4. A command is done when both
// its barrier and its state record have arrived.
package shell

import (
	"bufio"
	"context"
	"crypto/rand"
	"encoding/hex"
	"errors"
	"io"
	"os"
	"os/user"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"
	"unicode/utf8"
	"unsafe"

	"github.com/lambda-run/Sting/proc"
	"github.com/lambda-run/Sting/spec"
)

// State is the shell's state after a command (the fd 4 record).
type State struct {
	Status    int
	Cwd       string
	Path      string
	Functions []string
	Aliases   []string
}

// Options configures a shell. PTY selects the interactive form (PTY on
// fds 0-2, job control); otherwise stdin is /dev/null and stdout+stderr
// share one pipe, with STING_NO_USER_RC=1 and TERM=dumb (agent shells).
// Login, NoProfile, NoRC and RCFile select the user's startup files
// (spec/shell.md "Startup files"); they apply to PTY shells without
// NoUserRC only.
type Options struct {
	PTY       bool
	Spawner   proc.Spawner // nil = proc.Host{}
	Dir       string
	Env       []string // nil = os.Environ()
	Rows      uint16
	Cols      uint16
	Termios   *syscall.Termios // PTY modes; nil = the kernel's defaults for a new PTY
	NoUserRC  bool             // skip ~/.bashrc in PTY mode too
	Login     bool             // login session: argv[0] "-bash", /etc/profile and ~/.bash_profile etc.
	NoProfile bool             // login session without the profile files (--noprofile)
	NoRC      bool             // non-login session without ~/.bashrc (--norc)
	RCFile    string           // --rcfile/--init-file FILE, read instead of ~/.bashrc
	// Bash is the bash executed ("" = "bash" looked up in the PATH of
	// Env): an absolute path such as the env's /bin/bash in an env
	// sandbox (spec/env.md 8.2), then also argv[0] of a non-login shell.
	Bash string
}

// Result is the outcome of Exec.
type Result struct {
	Output    []byte
	Truncated bool
	State     State
	Cancelled bool
}

const (
	startupTimeout = 30 * time.Second
	killGrace      = 2 * time.Second // SIGTERM -> SIGKILL (spec/shell.md, "Agent shells")
	drainGrace     = 200 * time.Millisecond
	maxStateRecord = 8 << 20
	maxStartupOut  = 64 << 10
	readBuf        = 32 << 10
	// DefaultLimit caps Exec output when limit <= 0 (spec/protocol.md §8).
	DefaultLimit = 64 << 10
)

var (
	ErrRunning = errors.New("shell: a command is already running")
	ErrExited  = errors.New("shell: exited")
	ErrNUL     = errors.New("shell: command contains a NUL byte")
)

// Shell is a running persistent bash. Output, Done and Exited stay the
// same across the restarts Exec performs after a cancellation.
type Shell struct {
	opts    Options
	spawner proc.Spawner
	nonce   string

	closing   chan struct{} // closed by Close: output nobody will read is dropped
	closeOnce sync.Once

	out    chan []byte
	done   chan State
	exited chan int

	doneMu  sync.Mutex // orders pairing + delivery of Done
	mu      sync.Mutex
	state   State
	running bool
	ended   bool
	cur     *incarnation
	startup []byte

	execMu sync.Mutex
}

// incarnation is one bash process; Exec replaces it after a timeout.
type incarnation struct {
	p      proc.Process
	io     *os.File // PTY master or the stdout+stderr pipe
	cmdW   *os.File
	stateR *os.File

	quit     chan struct{} // closed when the incarnation is torn down
	waited   chan struct{} // closed when the process has been reaped
	outDone  chan struct{} // output reader returned
	gone     chan struct{} // fully torn down
	paired   chan struct{} // pulsed on every completed barrier+state pair
	startup  chan State    // the startup pair
	status   int
	killed   bool // torn down on purpose: do not end the Shell
	started  bool // startup pair seen (guarded by Shell.mu)
	barriers int
	states   []State
	closeIO  sync.Once
	pts      string // PTY slave path ("" for pipe shells)
}

// cloexecInherited marks every descriptor this process inherited (fd >= 3
// without FD_CLOEXEC) close-on-exec, once. Go opens everything CLOEXEC, but
// descriptors leaked into sting by its parent would otherwise reach every
// user command through the spawned bash.
var cloexecOnce sync.Once

func cloexecInherited() {
	cloexecOnce.Do(func() {
		d, err := os.Open("/proc/self/fd")
		if err != nil {
			return
		}
		names, _ := d.Readdirnames(-1)
		d.Close()
		for _, n := range names {
			fd, err := strconv.Atoi(n)
			if err != nil || fd < 3 {
				continue
			}
			flags, _, e := syscall.Syscall(syscall.SYS_FCNTL, uintptr(fd), syscall.F_GETFD, 0)
			if e == 0 && flags&syscall.FD_CLOEXEC == 0 {
				syscall.Syscall(syscall.SYS_FCNTL, uintptr(fd), syscall.F_SETFD, flags|syscall.FD_CLOEXEC)
			}
		}
	})
}

// Start launches bash and returns once its startup barrier and state have
// arrived.
func Start(opts Options) (*Shell, error) {
	cloexecInherited()
	s := &Shell{
		opts:    opts,
		spawner: opts.Spawner,
		out:     make(chan []byte, 64),
		done:    make(chan State, 1),
		exited:  make(chan int, 1),
		closing: make(chan struct{}),
	}
	if s.spawner == nil {
		s.spawner = proc.Host{}
	}
	var nb [8]byte
	_, err := rand.Read(nb[:])
	if err != nil {
		return nil, err
	}
	s.nonce = hex.EncodeToString(nb[:])
	inc, err := s.launch(opts.Dir)
	if err != nil {
		return nil, err
	}
	s.mu.Lock()
	s.cur = inc
	s.mu.Unlock()
	return s, nil
}

// launch starts one bash and waits for its startup report.
func (s *Shell) launch(dir string) (*incarnation, error) {
	rc, err := writeRC()
	if err != nil {
		return nil, err
	}
	// Bash has read the whole rcfile before its startup barrier; our
	// copy is only needed until the spawn has duplicated it.
	defer rc.Close()
	inc, err := s.spawn(dir, rc)
	if err != nil {
		return nil, err
	}
	timer := time.NewTimer(startupTimeout)
	defer timer.Stop()
	select {
	case st := <-inc.startup:
		s.mu.Lock()
		s.state = st
		s.mu.Unlock()
		return inc, nil
	case <-inc.gone:
		return nil, errors.New("shell: bash exited during startup (status " + strconv.Itoa(inc.status) + "): " + strings.TrimSpace(string(s.StartupOutput())))
	case <-timer.C:
		s.teardown(inc)
		return nil, errors.New("shell: no startup barrier from bash within " + startupTimeout.String() + ": " + strings.TrimSpace(string(s.StartupOutput())))
	}
}

// rcFd is where bash finds sting.bash: `--rcfile /proc/self/fd/5` works on
// the host and inside a sandbox's namespaces alike, and the rc's first
// line closes fd 5 so it never reaches a user command (spec/shell.md).
const (
	rcFd   = 5
	rcPath = "/proc/self/fd/5"
)

// writeRC returns sting.bash in a memfd (close-on-exec here; the spawn
// dup2s it to fd 5), or in an already unlinked 0600 temp file where
// memfd_create is unavailable.
func writeRC() (*os.File, error) {
	if sysMemfdCreate != 0 {
		name := []byte("sting.bash\x00")
		const mfdCloexec = 1
		fd, _, e := syscall.Syscall(uintptr(sysMemfdCreate), uintptr(unsafe.Pointer(&name[0])), mfdCloexec, 0)
		if e == 0 {
			f := os.NewFile(fd, "sting.bash")
			_, err := io.WriteString(f, spec.StingBash)
			if err != nil {
				f.Close()
				return nil, err
			}
			return f, nil
		}
	}
	f, err := os.CreateTemp("", "sting-rc-*")
	if err != nil {
		return nil, err
	}
	os.Remove(f.Name())
	_, err = io.WriteString(f, spec.StingBash)
	if err != nil {
		f.Close()
		return nil, err
	}
	return f, nil
}

// The STING_INJECT values of spec/shell.md "Startup files"; "" is the
// --rcfile form.
const (
	injectNone           = ""
	injectNoRC           = "norc"
	injectLogin          = "login"
	injectLoginNoProfile = "login-noprofile"
)

// inject returns how bash reads its startup files: user shells in login
// sessions and with --norc run in posix mode with sting.bash as $ENV.
func (s *Shell) inject() string {
	if !s.opts.PTY || s.opts.NoUserRC {
		return injectNone
	}
	switch {
	case s.opts.Login && s.opts.NoProfile:
		return injectLoginNoProfile
	case s.opts.Login:
		return injectLogin
	case s.opts.NoRC:
		return injectNoRC
	}
	return injectNone
}

// argv returns bash's argument vector for the startup mode.
func (s *Shell) argv() []string {
	switch s.inject() {
	case injectLogin, injectLoginNoProfile:
		return []string{"-bash", "--posix", "-i"}
	case injectNoRC:
		return []string{"bash", "--posix", "-i"}
	}
	return []string{"bash", "--rcfile", rcPath, "-i"}
}

func (s *Shell) env() []string {
	base := s.opts.Env
	if base == nil {
		base = os.Environ()
	}
	drop := map[string]bool{
		"STING": true, "STING_NONCE": true, "STING_NO_USER_RC": true,
		"STING_INJECT": true, "STING_RCFILE": true, "STING_ORIG_ENV": true, "STING_UNEXPORT_HISTFILE": true,
	}
	if !s.opts.PTY {
		drop["TERM"] = true
	}
	inject := s.inject()
	if inject != injectNone {
		drop["ENV"] = true
	}
	env := make([]string, 0, len(base)+8)
	var origEnv, home string
	hasEnv, hasHistfile := false, false
	for _, kv := range base {
		k, v, _ := strings.Cut(kv, "=")
		switch k {
		case "ENV":
			origEnv, hasEnv = v, true
		case "HISTFILE":
			hasHistfile = true
		case "HOME":
			home = v
		}
		if !drop[k] {
			env = append(env, kv)
		}
	}
	env = append(env, "STING=1", "STING_NONCE="+s.nonce)
	if !s.opts.PTY || s.opts.NoUserRC {
		env = append(env, "STING_NO_USER_RC=1")
	}
	if !s.opts.PTY {
		env = append(env, "TERM=dumb")
	}
	if inject == injectNone {
		if s.opts.PTY && !s.opts.NoUserRC && s.opts.RCFile != "" {
			env = append(env, "STING_RCFILE="+s.opts.RCFile)
		}
		return env
	}
	// Posix mode reads only $ENV; sting.bash restores ENV and HISTFILE.
	env = append(env, "ENV="+rcPath, "STING_INJECT="+inject)
	if hasEnv {
		env = append(env, "STING_ORIG_ENV="+origEnv)
	}
	if !hasHistfile {
		if home == "" {
			u, err := user.Current()
			if err == nil {
				home = u.HomeDir
			}
		}
		env = append(env, "HISTFILE="+home+"/.bash_history", "STING_UNEXPORT_HISTFILE=1")
	}
	return env
}

func (s *Shell) spawn(dir string, rc *os.File) (*incarnation, error) {
	cmdR, cmdW, err := os.Pipe()
	if err != nil {
		return nil, err
	}
	stateR, stateW, err := os.Pipe()
	if err != nil {
		cmdR.Close()
		cmdW.Close()
		return nil, err
	}
	var parentIO, childIO, devnull *os.File
	files := make([]*os.File, rcFd+1)
	var pts string
	if s.opts.PTY {
		parentIO, childIO, err = openPTY()
		if err == nil {
			err = s.prepareSlave(childIO)
		}
		files[0], files[1], files[2] = childIO, childIO, childIO
		if childIO != nil {
			pts = childIO.Name()
		}
	} else {
		devnull, err = os.Open(os.DevNull)
		if err == nil {
			parentIO, childIO, err = os.Pipe()
		}
		files[0], files[1], files[2] = devnull, childIO, childIO
	}
	files[3], files[4], files[rcFd] = cmdR, stateW, rc
	closeChild := func() {
		for _, f := range []*os.File{cmdR, stateW, childIO, devnull} {
			if f != nil {
				f.Close()
			}
		}
	}
	if err != nil {
		closeChild()
		for _, f := range []*os.File{cmdW, stateR, parentIO} {
			if f != nil {
				f.Close()
			}
		}
		return nil, err
	}
	argv := s.argv()
	path := ""
	switch {
	case s.opts.Bash != "" && argv[0] == "bash":
		argv[0] = s.opts.Bash
	case s.opts.Bash != "":
		path = s.opts.Bash // login: argv[0] is "-bash"
	case argv[0] != "bash":
		path = "bash" // login: argv[0] is "-bash"
	}
	p, err := s.spawner.Spawn(proc.Spec{
		Path:    path,
		Argv:    argv,
		Env:     s.env(),
		Dir:     dir,
		Files:   files,
		Setsid:  true,
		Setctty: s.opts.PTY,
	})
	closeChild()
	if err != nil {
		cmdW.Close()
		stateR.Close()
		parentIO.Close()
		return nil, err
	}
	inc := &incarnation{
		p:       p,
		io:      parentIO,
		pts:     pts,
		cmdW:    cmdW,
		stateR:  stateR,
		quit:    make(chan struct{}),
		waited:  make(chan struct{}),
		outDone: make(chan struct{}),
		gone:    make(chan struct{}),
		paired:  make(chan struct{}, 1),
		startup: make(chan State, 1),
	}
	stateEOF := make(chan struct{})
	go func() {
		st, _ := p.Wait()
		inc.status = st
		close(inc.waited)
	}()
	go s.readOutput(inc)
	go s.readState(inc, stateEOF)
	go s.supervise(inc, stateEOF)
	return inc, nil
}

func (s *Shell) prepareSlave(slave *os.File) error {
	fd := int(slave.Fd())
	if s.opts.Termios != nil {
		t := *s.opts.Termios
		_, _, e := syscall.Syscall(syscall.SYS_IOCTL, uintptr(fd), syscall.TCSETS, uintptr(unsafe.Pointer(&t)))
		if e != 0 {
			return e
		}
	}
	if s.opts.Rows > 0 && s.opts.Cols > 0 {
		return setWinsize(slave, s.opts.Rows, s.opts.Cols)
	}
	return nil
}

// readOutput forwards PTY/pipe bytes with barriers stripped.
func (s *Shell) readOutput(inc *incarnation) {
	defer close(inc.outDone)
	sc := newScanner(s.nonce)
	buf := make([]byte, readBuf)
	emit := func(b []byte) {
		if len(b) == 0 {
			return
		}
		s.mu.Lock()
		started, running := inc.started, s.running
		if !started {
			room := maxStartupOut - len(s.startup)
			if room > 0 {
				s.startup = append(s.startup, b[:min(room, len(b))]...)
			}
		}
		s.mu.Unlock()
		if !started {
			return
		}
		chunk := append([]byte(nil), b...)
		if !s.opts.PTY && !running {
			// Agent shells: output from background jobs between commands
			// must never block them; drop it when nobody can want it.
			select {
			case s.out <- chunk:
			default:
			}
			return
		}
		select {
		case s.out <- chunk:
		case <-inc.quit:
		case <-s.closing:
		}
	}
	barrier := func(status int) { s.pair(inc, true, State{}) }
	for {
		n, err := inc.io.Read(buf)
		if n > 0 {
			sc.feed(buf[:n], emit, barrier)
		}
		if err != nil {
			// The partial-barrier tail at EOF was never a barrier.
			emit(sc.tail)
			return
		}
	}
}

// readState parses NUL-terminated state records from fd 4.
func (s *Shell) readState(inc *incarnation, eof chan struct{}) {
	defer close(eof)
	r := bufio.NewReaderSize(inc.stateR, 4096)
	var rec []byte
	for {
		chunk, err := r.ReadSlice(0)
		if err == bufio.ErrBufferFull {
			rec = append(rec, chunk...)
			if len(rec) > maxStateRecord {
				return
			}
			continue
		}
		if err != nil {
			return
		}
		rec = append(rec, chunk[:len(chunk)-1]...)
		s.pair(inc, false, parseState(rec))
		rec = rec[:0]
	}
}

func parseState(rec []byte) State {
	f := strings.SplitN(string(rec), "\x1f", 5)
	for len(f) < 5 {
		f = append(f, "")
	}
	st, _ := strconv.Atoi(f[0])
	return State{Status: st, Cwd: f[1], Path: f[2], Functions: splitRS(f[3]), Aliases: splitRS(f[4])}
}

func splitRS(s string) []string {
	if s == "" {
		return nil
	}
	return strings.Split(s, "\x1e")
}

// pair records a barrier or a state record and delivers Done for every
// completed pair. The first pair is the startup report.
func (s *Shell) pair(inc *incarnation, barrier bool, st State) {
	s.doneMu.Lock()
	defer s.doneMu.Unlock()
	s.mu.Lock()
	if barrier {
		inc.barriers++
	} else {
		inc.states = append(inc.states, st)
	}
	var ready []State
	for inc.barriers > 0 && len(inc.states) > 0 {
		inc.barriers--
		next := inc.states[0]
		inc.states = inc.states[1:]
		if !inc.started {
			inc.started = true
			inc.startup <- next
			continue
		}
		s.state = next
		s.running = false
		ready = append(ready, next)
	}
	s.mu.Unlock()
	for _, r := range ready {
		select {
		case inc.paired <- struct{}{}:
		default:
		}
		select {
		case s.done <- r:
		case <-inc.quit:
		}
	}
}

// supervise ends an incarnation: bash closing fd 4 means it is gone.
func (s *Shell) supervise(inc *incarnation, stateEOF chan struct{}) {
	<-stateEOF
	select {
	case <-inc.waited:
	case <-time.After(killGrace):
		signalGroup(inc.p, syscall.SIGKILL)
		<-inc.waited
	}
	// Background jobs may still hold the PTY slave open; give the reader a
	// moment to drain what bash wrote last, then cut it off.
	select {
	case <-inc.outDone:
	case <-time.After(drainGrace):
	}
	s.closeFiles(inc)
	<-inc.outDone
	if !inc.killed {
		s.finish(inc)
	}
	close(inc.gone)
}

func (s *Shell) closeFiles(inc *incarnation) {
	inc.closeIO.Do(func() {
		inc.io.Close()
		inc.cmdW.Close()
		inc.stateR.Close()
	})
}

func (s *Shell) finish(inc *incarnation) {
	s.mu.Lock()
	if s.ended || s.cur != inc {
		s.mu.Unlock()
		return
	}
	s.ended = true
	s.running = false
	s.mu.Unlock()
	s.doneMu.Lock()
	close(s.out)
	close(s.done)
	s.doneMu.Unlock()
	s.exited <- inc.status
	close(s.exited)
}

func signalGroup(p proc.Process, sig syscall.Signal) {
	syscall.Kill(-p.Pid(), sig)
	p.Signal(sig)
}

// teardown kills an incarnation on purpose (SIGTERM to its process group,
// SIGKILL after killGrace or as soon as the running command has reported)
// and waits until its readers are gone.
func (s *Shell) teardown(inc *incarnation) {
	s.mu.Lock()
	inc.killed = true
	s.mu.Unlock()
	close(inc.quit)
	signalGroup(inc.p, syscall.SIGTERM)
	timer := time.NewTimer(killGrace)
	select {
	case <-inc.waited:
	case <-inc.paired:
	case <-timer.C:
	}
	timer.Stop()
	signalGroup(inc.p, syscall.SIGKILL)
	s.closeFiles(inc)
	<-inc.gone
}

// State returns the state after the last finished command.
func (s *Shell) State() State {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.state
}

// StartupOutput returns what bash printed before its startup barrier
// (e.g. ~/.bashrc messages), capped at 64 KiB.
func (s *Shell) StartupOutput() []byte {
	s.mu.Lock()
	defer s.mu.Unlock()
	return append([]byte(nil), s.startup...)
}

// Run sends one command. Its output arrives on Output and its completion
// on Done; all of a command's output is queued on Output before its Done
// is sent. The caller must keep reading Output.
func (s *Shell) Run(cmd string) error {
	if strings.IndexByte(cmd, 0) >= 0 {
		return ErrNUL
	}
	s.mu.Lock()
	if s.ended {
		s.mu.Unlock()
		return ErrExited
	}
	if s.running {
		s.mu.Unlock()
		return ErrRunning
	}
	s.running = true
	inc := s.cur
	s.mu.Unlock()
	_, err := inc.cmdW.Write(append([]byte(cmd), 0))
	if err != nil {
		s.mu.Lock()
		s.running = false
		s.mu.Unlock()
		return err
	}
	return nil
}

// Running reports whether a command is in flight.
func (s *Shell) Running() bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.running
}

// Output carries the shell's output with barriers stripped; it is closed
// when the shell exits.
func (s *Shell) Output() <-chan []byte { return s.out }

// Done delivers one State per finished command; closed at exit.
func (s *Shell) Done() <-chan State { return s.done }

// Exited delivers bash's exit status once, after Output and Done closed.
func (s *Shell) Exited() <-chan int { return s.exited }

func (s *Shell) current() *incarnation {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.cur
}

// Write sends raw bytes to the PTY (passthrough input).
func (s *Shell) Write(p []byte) (int, error) {
	if !s.opts.PTY {
		return 0, errors.New("shell: no PTY")
	}
	return s.current().io.Write(p)
}

// Resize sets the PTY window size; the kernel signals SIGWINCH.
func (s *Shell) Resize(rows, cols uint16) error {
	if !s.opts.PTY {
		return errors.New("shell: no PTY")
	}
	s.mu.Lock()
	s.opts.Rows, s.opts.Cols = rows, cols
	s.mu.Unlock()
	return setWinsize(s.current().io, rows, cols)
}

// Interrupt sends SIGINT to the running command: the PTY's foreground
// process group, or (pipe shells) every process in bash's group but bash.
func (s *Shell) Interrupt() error {
	inc := s.current()
	if s.opts.PTY {
		pg, err := foregroundPgrp(inc.io)
		if err != nil {
			return err
		}
		if pg == inc.p.Pid() {
			// bash itself is in the foreground: nothing is running a job.
			return nil
		}
		return syscall.Kill(-pg, syscall.SIGINT)
	}
	return interruptChildren(inc.p.Pid())
}

// interruptChildren signals every process whose process group is bash's,
// except bash. Without job control (no tty) bash keeps children in its
// own group, and a SIGINT to bash itself would unwind sting.bash's loop.
func interruptChildren(pgid int) error {
	d, err := os.Open("/proc")
	if err != nil {
		return err
	}
	names, err := d.Readdirnames(-1)
	d.Close()
	if err != nil {
		return err
	}
	for _, n := range names {
		pid, err := strconv.Atoi(n)
		if err != nil || pid == pgid {
			continue
		}
		b, err := os.ReadFile("/proc/" + n + "/stat")
		if err != nil {
			continue
		}
		// pid (comm) state ppid pgrp ...; comm may contain spaces and ')'.
		i := strings.LastIndexByte(string(b), ')')
		if i < 0 {

			continue
		}
		f := strings.Fields(string(b[i+1:]))
		if len(f) < 3 {
			continue
		}
		pg, _ := strconv.Atoi(f[2])
		if pg == pgid {
			syscall.Kill(pid, syscall.SIGINT)
		}
	}
	return nil
}

// Exec runs cmd and collects its output (agent use). Output beyond limit
// keeps the head and the tail and marks the elided middle. When ctx ends
// first the shell is killed and replaced by a fresh one in the last known
// cwd, and the result is Cancelled.
func (s *Shell) Exec(ctx context.Context, cmd string, limit int) (Result, error) {
	s.execMu.Lock()
	defer s.execMu.Unlock()
	for drained := false; !drained; {
		select {
		case _, ok := <-s.out:
			drained = !ok
		default:
			drained = true
		}
	}
	err := s.Run(cmd)
	if err != nil {
		return Result{}, err
	}
	c := newCapture(limit)
	for {
		select {
		case b, ok := <-s.out:
			if !ok {
				out, tr := c.bytes()
				return Result{Output: out, Truncated: tr, State: s.State()}, ErrExited
			}
			c.add(b)
		case st, ok := <-s.done:
			if !ok {
				out, tr := c.bytes()
				return Result{Output: out, Truncated: tr, State: s.State()}, ErrExited
			}
			for more := true; more; {
				select {
				case b, ok := <-s.out:
					if ok {
						c.add(b)
					} else {
						more = false
					}
				default:
					more = false
				}
			}
			out, tr := c.bytes()
			return Result{Output: out, Truncated: tr, State: st}, nil
		case <-ctx.Done():
			err := s.restart()
			out, tr := c.bytes()
			return Result{Output: out, Truncated: tr, State: s.State(), Cancelled: true}, err
		}
	}
}

// restart replaces the current bash with a fresh one in the last cwd.
func (s *Shell) restart() error {
	s.mu.Lock()
	old := s.cur
	dir := s.state.Cwd
	s.mu.Unlock()
	s.teardown(old)
	st, err := os.Stat(dir)
	if err != nil || !st.IsDir() {
		dir = s.opts.Dir
	}
	inc, err := s.launch(dir)
	s.mu.Lock()
	s.running = false
	if err != nil {
		s.mu.Unlock()
		s.endWith(old.status)
		return err
	}
	s.cur = inc
	s.mu.Unlock()
	return nil
}

// endWith ends the Shell when a replacement bash could not start.
func (s *Shell) endWith(status int) {
	s.mu.Lock()
	if s.ended {
		s.mu.Unlock()
		return
	}
	s.ended = true
	s.mu.Unlock()
	s.doneMu.Lock()
	close(s.out)
	close(s.done)
	s.doneMu.Unlock()
	s.exited <- status
	close(s.exited)
}

// Close ends the shell. An idle shell gets EOF on the command pipe, so
// sting.bash exits as with `exit` (a login bash runs ~/.bash_logout);
// a shell still running a command, or one that has not exited after the
// grace period, gets a PTY hangup as when a terminal closes; SIGKILL
// follows after another grace period.
func (s *Shell) Close() error {
	s.mu.Lock()
	inc := s.cur
	ended, running := s.ended, s.running
	s.mu.Unlock()
	if ended {
		return nil
	}
	s.closeOnce.Do(func() { close(s.closing) })
	inc.cmdW.Close()
	if s.opts.PTY {
		if !running && waitGone(inc, killGrace) {
			return nil
		}
		syscall.Kill(-inc.p.Pid(), syscall.SIGHUP)
	}
	if waitGone(inc, killGrace) {
		return nil
	}
	signalGroup(inc.p, syscall.SIGKILL)
	s.closeFiles(inc)
	<-inc.gone
	return nil
}

// waitGone reports whether the incarnation is fully gone within d.
func waitGone(inc *incarnation, d time.Duration) bool {
	timer := time.NewTimer(d)
	defer timer.Stop()
	select {
	case <-inc.gone:
		return true
	case <-timer.C:
		return false
	}
}

// capture keeps the first and last limit/2 bytes of a stream.
type capture struct {
	limit int
	head  []byte
	tail  []byte // ring of cap limit-limit/2
	start int    // ring start when full
	total int
}

func newCapture(limit int) *capture {
	if limit <= 0 {
		limit = DefaultLimit
	}
	return &capture{limit: limit}
}

func (c *capture) add(b []byte) {
	c.total += len(b)
	hcap := c.limit / 2
	if len(c.head) < hcap {
		n := min(hcap-len(c.head), len(b))
		c.head = append(c.head, b[:n]...)
		b = b[n:]
	}
	tcap := c.limit - hcap
	for len(b) > 0 {
		if len(c.tail) < tcap {
			n := min(tcap-len(c.tail), len(b))
			c.tail = append(c.tail, b[:n]...)
			b = b[n:]
			continue
		}
		if len(b) >= tcap {
			c.tail = append(c.tail[:0], b[len(b)-tcap:]...)
			c.start = 0
			return
		}
		for _, x := range b {
			c.tail[c.start] = x
			c.start = (c.start + 1) % tcap
		}
		return
	}
}

func (c *capture) bytes() ([]byte, bool) {
	tail := append(append([]byte(nil), c.tail[c.start:]...), c.tail[:c.start]...)
	if c.total <= c.limit {
		return append(c.head, tail...), false
	}
	head := cutRuneEnd(c.head)
	for len(tail) > 0 && !utf8.RuneStart(tail[0]) {
		tail = tail[1:]
	}
	elided := c.total - len(head) - len(tail)
	out := make([]byte, 0, len(head)+len(tail)+48)
	out = append(out, head...)
	out = append(out, "\n[… "+strconv.Itoa(elided)+" bytes elided …]\n"...)
	out = append(out, tail...)
	return out, true
}

// cutRuneEnd drops a trailing incomplete UTF-8 sequence.
func cutRuneEnd(b []byte) []byte {
	for i := len(b) - 1; i >= 0 && i >= len(b)-utf8.UTFMax; i-- {
		if utf8.RuneStart(b[i]) {
			if utf8.FullRune(b[i:]) {
				return b
			}
			return b[:i]
		}
	}
	return b
}
