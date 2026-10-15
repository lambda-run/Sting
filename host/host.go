// Package host is a Sting session independent of any terminal: the
// persistent shell and its job queue, the agents, the hooks, requests
// from the session's members and session.state. The terminal UI (package
// ui) is one client of it; `sting serve` runs a host without one.
package host

import (
	"context"
	"errors"
	"net"
	"os"
	"strconv"
	"strings"
	"syscall"
	"time"

	"github.com/lambda-run/Sting/actor"
	"github.com/lambda-run/Sting/agent"
	"github.com/lambda-run/Sting/auth"
	"github.com/lambda-run/Sting/classify"
	"github.com/lambda-run/Sting/config"
	"github.com/lambda-run/Sting/hooks"
	"github.com/lambda-run/Sting/llm"
	"github.com/lambda-run/Sting/sandbox/rt"
	"github.com/lambda-run/Sting/session"
	"github.com/lambda-run/Sting/shell"
	"github.com/lambda-run/Sting/types"
)

// DefaultAgent is the actor name of the session's default agent.
const DefaultAgent = "main"

type Options struct {
	Session   string         // session name; "" = "default", or "<pid>" if that one is live
	Principal string         // local principal; "" = "human:<user>"
	Dir       string         // project directory; "" = cwd
	Config    *config.Config // effective configuration, flags applied
	Rows      uint16         // initial PTY size; 0 = 24x80
	Cols      uint16
	Termios   *syscall.Termios // the local terminal's original modes, for the PTY

	// bash startup files (spec/protocol.md §3)
	Login     bool
	NoProfile bool
	NoRC      bool
	RCFile    string
}

// Terminal is the session owner's screen. The host calls it from its own
// goroutine; a headless host has none.
type Terminal interface {
	Passthrough(on bool)       // a shell command takes (on) or gives back the screen and keyboard
	PTY(b []byte)              // shell output
	Render(env types.Envelope) // a bus event to show
	ShellIdle()                // the shell finished and no command is queued
	StreamEnded()              // the last default-agent operation ended
	Redraw()                   // a hook ran: show a fresh prompt
	Help()                     // /help
	TakeEditorText() string    // builtin:spawn: the line editor's text, accepted ("" = none)
	DiffRequested(op types.ID) // /diff was sent as op
}

type job struct {
	cmd       string
	principal string
	hook      bool // started by a hook: its shell.done fires no event hooks
}

type Host struct {
	opts    Options
	ctx     context.Context
	cancel  context.CancelFunc
	term    Terminal
	sys     *actor.System
	sh      *shell.Shell
	env     *classify.HostEnv
	hooks   *hooks.Set
	llm     *llm.Client
	rt      *rt.Runtime // sandboxes of the session's agents (nil without sandboxes)
	model   string
	self    types.Address
	session string

	inbox chan types.Envelope
	bus   <-chan types.Envelope

	queue   []job
	running *job
	lastCmd string
	lastOut []byte

	fg       map[types.ID]bool // default-agent operations still running
	agentSeq int
	agents   []string
	states   map[string]types.AgentStatus
	changes  map[string]int // changes /apply would write, per agent

	state     types.SessionState // last session.state published
	stateSent bool

	exit int
	done bool
}

// New starts a session: the actor system, the default agent, the session
// server and the shell. t is the local terminal, nil when headless.
func New(ctx context.Context, opts Options, t Terminal) (*Host, error) {
	h := &Host{
		opts: opts, term: t, self: types.Address{Actor: session.DefaultTarget},
		fg: map[types.ID]bool{}, states: map[string]types.AgentStatus{}, changes: map[string]int{},
	}
	h.ctx, h.cancel = context.WithCancel(ctx)
	err := h.start()
	if err != nil {
		h.Close()
		return nil, err
	}
	return h, nil
}

func (h *Host) start() error {
	o := &h.opts
	if o.Dir == "" {
		wd, err := os.Getwd()
		if err != nil {
			return err
		}
		o.Dir = wd
	}
	if o.Principal == "" {
		o.Principal = "human:" + UserName()
	}
	if o.Rows == 0 || o.Cols == 0 {
		o.Rows, o.Cols = 24, 80
	}
	cfg := o.Config
	h.model = cfg.Model
	h.hooks = cfg.HookSet()
	h.session = o.Session
	if h.session == "" {
		h.session = "default"
		if Live(session.SocketPath(h.session)) {
			h.session = itoa(os.Getpid())
		}
	}
	h.sys = actor.NewSystem()
	h.inbox = make(chan types.Envelope, 256)
	h.bus, _ = h.sys.Subscribe(4096, nil)
	_, err := h.sys.Spawn(h.self.Actor, func() actor.Handler {
		return actor.HandlerFunc(func(c *actor.Context, env types.Envelope) {
			select {
			case h.inbox <- env:
			case <-c.Life.Done():
			}
		})
	}, actor.Options{})
	if err != nil {
		return err
	}
	h.llm = llm.NewClient(auth.NewResolver(), llm.Bases(cfg.Bases()))
	if cfg.Sandbox.Enabled {
		h.rt = rt.New(cfg, rt.Options{Project: o.Dir, ShellOptions: agent.ShellOptions, Warn: func(line string) { h.publish(types.Notice{Text: line + "\n"}) }})
	}
	err = h.spawnAgent(DefaultAgent)
	if err != nil {
		return err
	}
	sock := session.SocketPath(h.session)
	local := ""
	if h.term != nil {
		local = o.Principal
	}
	go func() {
		err := session.Serve(h.ctx, h.sys, sock, h.session, o.Dir, local)
		if err != nil && h.ctx.Err() == nil {
			h.publish(types.Error{Code: "session", Message: err.Error()})
		}
	}()
	// The session is reachable before the shell starts (a heavy ~/.bashrc
	// can take seconds): members who attach meanwhile wait in the inbox
	// and get session.state once the shell is up.
	h.sh, err = shell.Start(shell.Options{
		PTY: true, Dir: o.Dir, Rows: o.Rows, Cols: o.Cols, Termios: o.Termios,
		Login: o.Login, NoProfile: o.NoProfile, NoRC: o.NoRC, RCFile: o.RCFile,
	})
	if err != nil {
		return err
	}
	st := h.sh.State()
	h.env = classify.NewHostEnv(classify.State{Cwd: st.Cwd, Path: st.Path, Functions: st.Functions, Aliases: st.Aliases})
	h.publishState(true)
	if h.rt != nil {
		// The template, the env and the pool start after the first prompt
		// (spec/env.md 8.4); agents that need them wait.
		h.rt.Begin()
		go func() {
			err := h.rt.Ready()
			var envErr *rt.EnvError
			switch {
			case errors.As(err, &envErr):
				h.publish(types.Error{Code: "env", Message: err.Error()})
			case err != nil:
				h.publish(types.Error{Code: "sandbox", Message: strings.TrimPrefix(err.Error(), "sandbox: ")})
			}
		}()
	}
	return nil
}

// Close stops the agents, the session server and the shell.
func (h *Host) Close() {
	if h.sys != nil {
		h.sys.Close()
	}
	if h.llm != nil {
		h.llm.Close()
	}
	if h.rt != nil {
		h.rt.Close()
	}
	if h.sh != nil {
		h.sh.Close()
	}
	h.cancel()
}

// Run serves a headless session (`sting serve`) until it is quit, the
// shell exits or ctx ends, and returns the exit code.
func Run(ctx context.Context, opts Options) (int, error) {
	h, err := New(ctx, opts, nil)
	if err != nil {
		return 1, err
	}
	defer h.Close()
	out, doneC, exited := h.sh.Output(), h.sh.Done(), h.sh.Exited()
	for !h.done {
		select {
		case b, ok := <-out:
			if !ok {
				out = nil
				break
			}
			h.PTYOut(b)
		case st, ok := <-doneC:
			if !ok {
				doneC = nil
				break
			}
			h.ShellDone(st)
		case code := <-exited:
			h.Quit(code)
		case env, ok := <-h.bus:
			if !ok {
				h.Resubscribe()
				break
			}
			h.Event(env)
		case env := <-h.inbox:
			h.Remote(env)
		case <-ctx.Done():
			h.Quit(0)
		}
	}
	return h.exit, nil
}

func (h *Host) Shell() *shell.Shell          { return h.sh }
func (h *Host) Env() *classify.HostEnv       { return h.env }
func (h *Host) Session() string              { return h.session }
func (h *Host) Model() string                { return h.model }
func (h *Host) Bus() <-chan types.Envelope   { return h.bus }
func (h *Host) Inbox() <-chan types.Envelope { return h.inbox }
func (h *Host) Running() bool                { return h.running != nil }
func (h *Host) Streaming() bool              { return len(h.fg) > 0 }
func (h *Host) Done() bool                   { return h.done }
func (h *Host) Exit() int                    { return h.exit }
func (h *Host) Resubscribe()                 { h.bus, _ = h.sys.Subscribe(4096, nil) }

// Quit ends the session with exit code code.
func (h *Host) Quit(code int) {
	h.exit = code
	h.done = true
}

// Event handles an envelope from the bus. It reports false for the
// host's own routing and shell traffic, which it has already handled.
func (h *Host) Event(env types.Envelope) bool {
	if env.From.Actor == h.self.Actor {
		switch env.Body.(type) {
		case types.Routed, types.PTYOutput, types.ShellStart, types.ShellDone:
			return false
		}
	}
	if h.term != nil {
		h.term.Render(env)
	}
	switch b := env.Body.(type) {
	case types.OpUpdate:
		if h.fg[env.Op] && (b.State == types.OpCompleted || b.State == types.OpCancelled || b.State == types.OpRejected || b.State == types.OpUnknown) {
			delete(h.fg, env.Op)
			if !h.Streaming() && h.term != nil {
				h.term.StreamEnded()
			}
		}
	case types.Done:
		if env.From.Actor == DefaultAgent {
			h.fireEvent(hooks.EventLLMDone)
		}
	case types.AgentState:
		h.states[b.Agent] = b.State
		switch b.State {
		case types.AgentDone:
			h.fireEvent(hooks.EventAgentDone)
		case types.AgentFailed:
			h.fireEvent(hooks.EventAgentFailed)
		}
	case types.Changes:
		h.changes[b.Agent] = Applicable(b.Entries)
	case types.Applied:
		h.changes[b.Agent] = 0
	case types.Control:
		if b.Action == types.ControlQuit {
			h.Quit(0)
		}
	case types.MemberEvent:
		if b.Joined {
			h.publishState(true)
		}
	}
	return true
}

// Applicable counts the changes /apply writes: the ones not ignored.
func Applicable(entries []types.Change) int {
	n := 0
	for _, c := range entries {
		if !c.Ignored {
			n++
		}
	}
	return n
}

// Live reports whether a session socket answers.
func Live(path string) bool {
	c, err := net.DialTimeout("unix", path, 200*time.Millisecond)
	if err != nil {
		return false
	}
	c.Close()
	return true
}

// UserName is $USER, else "uid<N>".
func UserName() string {
	u := os.Getenv("USER")
	if u == "" {
		u = "uid" + itoa(os.Getuid())
	}
	return u
}

func firstNonEmpty(a, b string) string {
	if a != "" {
		return a
	}
	return b
}

func itoa(n int) string { return strconv.Itoa(n) }
