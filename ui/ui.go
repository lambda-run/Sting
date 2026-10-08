package ui

import (
	"context"
	"errors"
	"net"
	"os"
	"os/signal"
	"path/filepath"
	"slices"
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
	"github.com/lambda-run/Sting/session"
	"github.com/lambda-run/Sting/shell"
	"github.com/lambda-run/Sting/term"
	"github.com/lambda-run/Sting/types"
)

// DefaultAgent is the actor name of the session's default agent.
const DefaultAgent = "main"

// Options configures a session.
type Options struct {
	Session     string         // session name; "" = "default", or "<pid>" if that one is live
	Principal   string         // local principal, "human:<user>"
	Dir         string         // project directory; "" = cwd
	Terminal    bool           // false = headless (`sting serve`)
	Config      *config.Config // effective configuration, flags applied
	Diags       []config.Diag  // configuration problems, shown above the first prompt
	HistoryPath string         // "" = term.HistoryPath()
	// The user's startup files (spec/shell.md "Startup files").
	Login     bool
	NoProfile bool
	NoRC      bool
	RCFile    string
}

// job is a shell command waiting for or holding the PTY shell.
type job struct {
	cmd       string
	principal string
	hook      bool // started by a hook: its shell.done fires no event hooks
}

type app struct {
	opts    Options
	ctx     context.Context
	cancel  context.CancelFunc
	sys     *actor.System
	sh      *shell.Shell
	env     *classify.HostEnv
	hooks   *hooks.Set
	llm     *llm.Client
	model   string
	self    types.Address
	track   *tracker
	session string

	// terminal side (nil when headless)
	raw  *term.Raw
	w    *term.Writer
	scr  *screen
	ed   *term.Editor
	dec  term.Decoder
	view *view
	in   chan []byte
	esc  *time.Timer

	inbox chan types.Envelope
	bus   <-chan types.Envelope

	queue   []job
	running *job
	lastCmd string
	lastOut []byte
	typedPT bool // keys went to the PTY during this command

	fg       map[types.ID]bool // default-agent operations still running
	typed    []string          // lines typed during a stream, run after it
	agentSeq int
	agents   []string

	state     types.SessionState // last session.state published
	stateSent bool

	exit int
	done bool
}

// Run hosts a session until /quit, Ctrl-D, the shell exiting or ctx
// ending, and returns the exit status (bash's when the shell exited).
func Run(ctx context.Context, opts Options) (int, error) {
	a := &app{opts: opts, fg: map[types.ID]bool{}, self: types.Address{Actor: "ui"}}
	a.ctx, a.cancel = context.WithCancel(ctx)
	defer a.cancel()
	err := a.setup()
	if err != nil {
		a.teardown()
		return 1, err
	}
	a.loop()
	a.teardown()
	return a.exit, nil
}

func (a *app) setup() error {
	o := &a.opts
	if o.Dir == "" {
		wd, err := os.Getwd()
		if err != nil {
			return err
		}
		o.Dir = wd
	}
	if o.Principal == "" {
		o.Principal = "human:" + userName()
	}
	cfg := o.Config
	a.model = cfg.Model
	a.hooks = cfg.HookSet()
	a.session = o.Session
	if a.session == "" {
		a.session = "default"
		if live(session.SocketPath(a.session)) {
			a.session = itoa(os.Getpid())
		}
	}
	a.track = newTracker(a.session, a.model, o.Dir)

	rows, cols := uint16(24), uint16(80)
	var termios *syscall.Termios
	var hist *term.History
	if o.Terminal {
		if !term.IsTerminal(0) || !term.IsTerminal(1) {
			return errors.New("ui: stdin and stdout must be a terminal (use `sting serve` for a headless session)")
		}
		var err error
		hist, err = term.LoadHistory(firstNonEmpty(o.HistoryPath, term.HistoryPath()), cfg.History.Size)
		if err != nil {
			return err
		}
		r, c, err := term.GetSize(1)
		if err == nil && r > 0 && c > 0 {
			rows, cols = r, c
		}
		a.raw, err = term.MakeRaw(0)
		if err != nil {
			return err
		}
		orig := a.raw.Original()
		termios = &orig
	}
	a.sys = actor.NewSystem()
	a.inbox = make(chan types.Envelope, 256)
	a.bus, _ = a.sys.Subscribe(4096, nil)
	_, err := a.sys.Spawn("ui", func() actor.Handler {
		return actor.HandlerFunc(func(c *actor.Context, env types.Envelope) {
			select {
			case a.inbox <- env:
			case <-c.Life.Done():
			}
		})
	}, actor.Options{})
	if err != nil {
		return err
	}
	a.llm = llm.NewClient(auth.NewResolver(), llm.Bases(cfg.Bases()))
	err = a.spawnAgent(DefaultAgent)
	if err != nil {
		return err
	}
	sock := session.SocketPath(a.session)
	local := ""
	if o.Terminal {
		local = o.Principal
	}
	go func() {
		err := session.Serve(a.ctx, a.sys, sock, a.session, o.Dir, local)
		if err != nil && a.ctx.Err() == nil {
			a.publish(types.Error{Code: "session", Message: err.Error()})
		}
	}()
	// The session is reachable before the shell starts (a heavy ~/.bashrc
	// can take seconds): members who attach meanwhile wait in the inbox
	// and get session.state once the shell is up.
	a.sh, err = shell.Start(shell.Options{
		PTY: true, Dir: o.Dir, Rows: rows, Cols: cols, Termios: termios,
		Login: o.Login, NoProfile: o.NoProfile, NoRC: o.NoRC, RCFile: o.RCFile,
	})
	if err != nil {
		return err
	}
	st := a.sh.State()
	a.env = classify.NewHostEnv(classify.State{Cwd: st.Cwd, Path: st.Path, Functions: st.Functions, Aliases: st.Aliases})
	a.track.cwd = st.Cwd
	a.publishState(true)

	if o.Terminal {
		a.ed = term.NewEditor(hist)
		a.w = term.NewWriter(os.Stdout)
		a.scr = newScreen(a.w, int(rows), int(cols), a.ed, a.prompt)
		a.view = &view{scr: a.scr, track: a.track, self: o.Principal, fgAgent: DefaultAgent, diffOps: map[types.ID]bool{}}
		a.raw.OnRestore(func() {
			os.Stdout.WriteString(string(term.ResetScrollRegion(nil, a.scr.rows)) + pasteOff + sgrReset + "\r\n")
		})
		a.esc = time.NewTimer(time.Hour)
		a.esc.Stop()
		a.in = make(chan []byte, 8)
		go a.readInput()
		banner := a.sh.StartupOutput()
		if len(banner) > 0 {
			a.scr.raw(banner)
		}
		for _, d := range o.Diags {
			style := sgrYellow
			if d.Severity == config.Error {
				style = sgrRed
			}
			a.scr.text(d.String()+"\n", style)
		}
		a.scr.status = a.track.segments()
		a.scr.begin()
		a.scr.redraw()
		a.scr.settle()
		a.w.Flush()
	}
	return nil
}

func (a *app) teardown() {
	if a.scr != nil {
		a.scr.end()
		a.w.Flush()
	}
	if a.raw != nil {
		a.raw.Restore()
	}
	if a.sys != nil {
		a.sys.Close()
	}
	if a.sh != nil {
		a.sh.Close()
	}
}

func (a *app) readInput() {
	defer a.raw.Recover()
	buf := make([]byte, 4096)
	for {
		n, err := os.Stdin.Read(buf)
		if n > 0 {
			select {
			case a.in <- append([]byte(nil), buf[:n]...):
			case <-a.ctx.Done():
				return
			}
		}
		if err != nil {
			close(a.in)
			return
		}
	}
}

// live reports whether a session socket answers.
func live(path string) bool {
	c, err := net.DialTimeout("unix", path, 200*time.Millisecond)
	if err != nil {
		return false
	}
	c.Close()
	return true
}

func userName() string {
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

func (a *app) publish(body types.Body) {
	a.sys.Publish(types.New(a.self, types.Address{}, "", body))
}

func (a *app) publishAs(principal string, op types.ID, body types.Body) {
	env := types.New(a.self, types.Address{}, op, body)
	env.Principal = principal
	a.sys.Publish(env)
}

// ---- the loop ----

func (a *app) loop() {
	defer func() {
		if a.raw != nil {
			a.raw.Recover()
		}
	}()
	winch := make(chan os.Signal, 1)
	if a.scr != nil {
		signal.Notify(winch, syscall.SIGWINCH)
		defer signal.Stop(winch)
	}
	var due <-chan time.Time
	var escC <-chan time.Time
	if a.w != nil {
		due = a.w.Due()
		escC = a.esc.C
	}
	out, doneC, exited := a.sh.Output(), a.sh.Done(), a.sh.Exited()
	for !a.done {
		select {
		case b, ok := <-a.in:
			if !ok {
				a.quit(0)
				break
			}
			a.input(b)
		case <-escC:
			a.dec.Timeout(a.key)
		case b, ok := <-out:
			if !ok {
				out = nil
				break
			}
			a.ptyOut(b)
		case st, ok := <-doneC:
			if !ok {
				doneC = nil
				break
			}
			a.shellDone(st)
		case code := <-exited:
			a.quit(code)
		case env, ok := <-a.bus:
			if !ok {
				a.bus, _ = a.sys.Subscribe(4096, nil)
				break
			}
			a.event(env)
		case env := <-a.inbox:
			a.remote(env)
		case <-winch:
			a.resize()
		case <-due:
			a.scr.settle()
			a.w.Flush()
		case <-a.ctx.Done():
			a.quit(0)
		}
		if a.w != nil && a.idle(out) {
			a.scr.settle()
			a.w.Flush()
		}
	}
}

// idle: nothing else is immediately ready, so the frame goes out now.
func (a *app) idle(out <-chan []byte) bool {
	return len(a.in) == 0 && len(out) == 0 && len(a.bus) == 0 && len(a.inbox) == 0
}

func (a *app) quit(code int) {
	a.exit = code
	a.done = true
}

func (a *app) resize() {
	r, c, err := term.GetSize(1)
	if err != nil || r == 0 || c == 0 {
		return
	}
	a.sh.Resize(r, c)
	a.scr.resize(int(r), int(c))
	if a.running == nil {
		a.scr.redraw()
	}
}

// ---- terminal input ----

func (a *app) input(b []byte) {
	if a.running != nil {
		// Passthrough: every byte goes to the PTY unchanged.
		held := a.dec.Take()
		if len(held) > 0 {
			a.sh.Write(held)
		}
		a.sh.Write(b)
		a.typedPT = true
		return
	}
	a.dec.Feed(b, a.key)
	if a.dec.Pending() {
		a.esc.Reset(term.EscTimeout)
	}
}

func (a *app) streaming() bool { return len(a.fg) > 0 }

func hotkeySlot(k term.Key) (int, string) {
	if k.Code >= term.KeyF1 && k.Code <= term.KeyF10 && k.Mod == 0 {
		n := int(k.Code-term.KeyF1) + 1
		return n, "F" + itoa(n)
	}
	if k.Code == term.KeyRune && k.Mod == term.ModAlt && k.Rune >= '0' && k.Rune <= '9' {
		n := int(k.Rune - '0')
		if n == 0 {
			n = 10
		}
		return n, "alt-" + string(k.Rune)
	}
	return 0, ""
}

func (a *app) key(k term.Key) {
	if a.running != nil {
		// A command started while keys were being decoded: forward them.
		a.sh.Write(keyBytes(k))
		a.typedPT = true
		return
	}
	slot, trig := hotkeySlot(k)
	if slot > 0 {
		a.fireSlot(slot, trig)
		return
	}
	if k.Code == term.KeyRune && k.Mod == term.ModCtrl && k.Rune == 'c' && a.streaming() {
		a.cancelAgent(DefaultAgent)
		return
	}
	ev := a.ed.Key(k)
	switch ev.Kind {
	case term.EvNone, term.EvCancel:
		a.scr.redraw()
	case term.EvSubmit:
		a.submitLocal(ev.Text, "")
	case term.EvSubmitLLM:
		a.submitLocal(ev.Text, types.RouteLLM)
	case term.EvEOF:
		if !a.streaming() {
			a.scr.submitted()
			a.quit(0)
		}
	case term.EvClear:
		a.scr.hideEditor()
		a.ed.Forget()
		a.scr.put("\x1b[H\x1b[2J")
		a.scr.col = 0
		a.scr.begin()
		a.scr.redraw()
	}
}

// keyBytes re-encodes a decoded key for the PTY (only reached for keys
// decoded just before a command took the keyboard).
func keyBytes(k term.Key) []byte {
	switch k.Code {
	case term.KeyRune:
		if k.Mod&term.ModCtrl != 0 && k.Rune >= 'a' && k.Rune <= 'z' {
			return []byte{byte(k.Rune - 'a' + 1)}
		}
		b := []byte(string(k.Rune))
		if k.Mod&term.ModAlt != 0 {
			b = append([]byte{0x1b}, b...)
		}
		return b
	case term.KeyEnter:
		return []byte{'\r'}
	case term.KeyTab:
		return []byte{'\t'}
	case term.KeyBackspace:
		return []byte{0x7f}
	case term.KeyEsc:
		return []byte{0x1b}
	case term.KeyPaste:
		return []byte(k.Text)
	}
	return nil
}

func (a *app) prompt() (string, string) {
	base := filepath.Base(a.sh.State().Cwd)
	ind, color := a.indicator(a.ed.Text())
	return color, base + " " + ind + " "
}

// indicator is the route the buffer would take: $ shell (and empty), ?
// llm, … more, / meta-command.
func (a *app) indicator(text string) (string, string) {
	if a.streaming() {
		return "⋯", sgrDim
	}
	_, _, ok := parseMeta(text)
	if ok {
		return "/", sgrBold
	}
	r := classify.Classify(types.Input{Text: text}, a.env)
	switch r.Route {
	case types.RouteLLM:
		return "?", "\x1b[35m"
	case types.RouteMore:
		return "…", "\x1b[33m"
	}
	return "$", sgrGreen
}

// submitLocal handles Enter in the line editor.
func (a *app) submitLocal(text string, force types.Route) {
	if a.streaming() {
		if strings.TrimSpace(text) == "" {
			a.scr.redraw()
			return
		}
		a.scr.submitted()
		a.ed.Accept(text)
		a.typed = append(a.typed, text)
		a.scr.line("queued: "+text, sgrDim)
		a.scr.redraw()
		return
	}
	name, args, ok := parseMeta(text)
	if ok {
		a.scr.submitted()
		a.ed.Accept(text)
		a.metaLine(text, name, args, a.opts.Principal, types.NewID())
		a.afterSubmit()
		return
	}
	r := classify.Classify(types.Input{Text: text, Force: force}, a.env)
	switch r.Route {
	case types.RouteMore:
		a.ed.Newline()
		a.scr.redraw()
		return
	case types.RouteNone:
		a.scr.submitted()
		a.ed.Reset()
		a.scr.redraw()
		return
	}
	a.scr.submitted()
	a.ed.Accept(text)
	a.publishAs(a.opts.Principal, "", r)
	a.dispatch(r, a.opts.Principal, false)
	a.afterSubmit()
}

// afterSubmit shows a fresh prompt unless a command took the screen.
func (a *app) afterSubmit() {
	if a.scr != nil && a.running == nil && !a.done {
		a.scr.redraw()
	}
}

func (a *app) dispatch(r types.Routed, principal string, hook bool) {
	switch r.Route {
	case types.RouteShell:
		cmd := r.Text
		if r.Reason == types.ReasonForced {
			// spec/classify.md rule 1: the "$ " prefix only forces the route.
			cmd = strings.TrimPrefix(cmd, "$ ")
		}
		a.queue = append(a.queue, job{cmd: cmd, principal: principal, hook: hook})
		a.nextJob()
	case types.RouteLLM:
		a.ask(DefaultAgent, r.Text, principal, "")
	}
}

// ---- shell ----

func (a *app) nextJob() {
	if a.running != nil || len(a.queue) == 0 {
		return
	}
	j := a.queue[0]
	a.queue = a.queue[1:]
	err := a.sh.Run(j.cmd)
	if err != nil {
		a.publish(types.Error{Code: "shell", Message: err.Error()})
		return
	}
	a.running = &j
	a.lastCmd = j.cmd
	a.lastOut = a.lastOut[:0]
	a.publishAs(j.principal, "", types.ShellStart{Cmd: j.cmd})
	if a.scr != nil {
		a.scr.passthrough(true)
	}
}

func (a *app) ptyOut(b []byte) {
	if a.scr != nil {
		a.scr.raw(b)
	}
	if a.running != nil {
		a.lastOut = append(a.lastOut, b...)
		if len(a.lastOut) > 2*hooks.LastCap {
			a.lastOut = append(a.lastOut[:0], a.lastOut[len(a.lastOut)-hooks.LastCap:]...)
		}
	}
	a.publish(types.PTYOutput{Data: b})
}

func (a *app) shellDone(st shell.State) {
	a.env.Update(classify.State{Cwd: st.Cwd, Path: st.Path, Functions: st.Functions, Aliases: st.Aliases})
	a.publishState(false)
	j := a.running
	a.running = nil
	a.publish(types.ShellDone{Status: st.Status, Cwd: st.Cwd})
	if a.scr != nil {
		a.scr.passthrough(false)
	}
	if a.typedPT {
		// Keys typed after the command stopped reading belong to the
		// line editor, as with bash's own typeahead.
		a.typedPT = false
		ahead, _ := a.sh.TakeTypeahead()
		if len(ahead) > 0 && a.ed != nil {
			defer a.dec.Feed(ahead, a.key)
		}
	}
	if j != nil && !j.hook {
		a.fireEvent(hooks.EventShellDone)
		if st.Status != 0 {
			a.fireEvent(hooks.EventShellFail)
		}
	}
	a.nextJob()
	if a.running == nil {
		a.drainTyped()
		a.afterSubmit()
	}
}

// ---- agents ----

func (a *app) spawnAgent(name string) error {
	cfg := agent.NewConfig(a.opts.Config, name, a.opts.Dir, a.llm)
	cfg.Model = a.model
	_, err := a.sys.Spawn(name, func() actor.Handler { return agent.New(cfg) }, actor.Options{Restart: true})
	if err != nil {
		return err
	}
	a.agents = append(a.agents, name)
	return nil
}

func (a *app) hasAgent(name string) bool {
	for _, n := range a.agents {
		if n == name {
			return true
		}
	}
	return false
}

func (a *app) send(to string, op types.ID, principal string, body types.Body) {
	env := types.New(a.self, types.Address{Actor: to}, op, body)
	env.Principal = principal
	err := a.sys.Send(env)
	if err != nil {
		a.publish(types.Error{Code: "send", Message: to + ": " + err.Error()})
	}
}

func (a *app) ask(to, text, principal, model string) {
	if model == "" {
		model = a.model
	}
	op := types.NewID()
	if to == DefaultAgent {
		a.fg[op] = true
	}
	a.send(to, op, principal, types.Ask{Text: text, Agent: to, Model: model})
}

func (a *app) cancelAgent(name string) {
	a.send(name, "", a.opts.Principal, types.Control{Action: types.ControlCancel, Target: name})
}

func (a *app) spawnTask(n int, task, model, principal string) {
	for range n {
		a.agentSeq++
		name := "a" + itoa(a.agentSeq)
		for a.hasAgent(name) {
			a.agentSeq++
			name = "a" + itoa(a.agentSeq)
		}
		err := a.spawnAgent(name)
		if err != nil {
			a.publish(types.Error{Code: "spawn", Message: err.Error()})
			return
		}
		a.ask(name, task, principal, model)
	}
}

// event handles everything published on the bus.
func (a *app) event(env types.Envelope) {
	if env.From.Actor == "ui" {
		switch env.Body.(type) {
		case types.PTYOutput, types.ShellStart, types.ShellDone:
			return
		}
	}
	if a.track.observe(env) && a.scr != nil {
		a.scr.setStatus(a.track.segments())
	}
	if a.view != nil {
		a.view.render(env)
	}
	switch b := env.Body.(type) {
	case types.OpUpdate:
		if a.fg[env.Op] && (b.State == types.OpCompleted || b.State == types.OpCancelled || b.State == types.OpRejected || b.State == types.OpUnknown) {
			delete(a.fg, env.Op)
			if !a.streaming() {
				if a.scr != nil {
					a.scr.lineStart()
				}
				a.drainTyped()
				a.afterSubmit()
			}
		}
	case types.Done:
		if env.From.Actor == DefaultAgent {
			a.fireEvent(hooks.EventLLMDone)
		}
	case types.AgentState:
		switch b.State {
		case types.AgentDone:
			a.fireEvent(hooks.EventAgentDone)
		case types.AgentFailed:
			a.fireEvent(hooks.EventAgentFailed)
		}
	case types.Control:
		if b.Action == types.ControlQuit {
			a.quit(0)
		}
	case types.MemberEvent:
		if b.Joined {
			a.publishState(true)
		}
	}
	if a.scr != nil && a.running == nil && !a.done {
		// During a stream the editor only shows once something is typed,
		// so the model's output flows uninterrupted.
		a.scr.wantEd = !a.streaming() || a.ed.Text() != ""
	}
}

// drainTyped submits lines queued during a stream, until one of them
// makes the session busy again.
func (a *app) drainTyped() {
	for len(a.typed) > 0 && !a.streaming() && a.running == nil && !a.done {
		t := a.typed[0]
		a.typed = a.typed[1:]
		a.submitText(t, a.opts.Principal)
	}
}

// submitText runs one complete line as if entered by principal.
func (a *app) submitText(text, principal string) {
	name, args, ok := parseMeta(text)
	if ok {
		a.metaLine(text, name, args, principal, types.NewID())
		return
	}
	r := classify.Classify(types.Input{Text: text}, a.env)
	a.publishAs(principal, "", r)
	a.dispatch(r, principal, false)
}

// metaLine publishes a meta-command line, so every member sees who typed
// it, and runs it as operation op.
func (a *app) metaLine(text, name string, args []string, principal string, op types.ID) {
	a.publishAs(principal, op, types.Routed{Text: text, Route: types.RouteNone, Reason: types.ReasonMeta})
	a.meta(name, args, principal, op)
}

// publishState publishes session.state when it differs from the last one
// published, or always when force (a member joined and needs it).
func (a *app) publishState(force bool) {
	st := a.sh.State()
	s := types.SessionState{Model: a.model, Cwd: st.Cwd, Path: st.Path, Functions: st.Functions, Aliases: st.Aliases}
	if !force && a.stateSent && s.Model == a.state.Model && s.Cwd == a.state.Cwd && s.Path == a.state.Path &&
		slices.Equal(s.Functions, a.state.Functions) && slices.Equal(s.Aliases, a.state.Aliases) {
		return
	}
	a.state, a.stateSent = s, true
	a.publish(s)
}

// ---- remote members (and agents) via the "ui" actor ----

func (a *app) remote(env types.Envelope) {
	p := env.Principal
	if env.Op == "" {
		env.Op = env.ID // the operation is the request itself
	}
	switch b := env.Body.(type) {
	case types.Input:
		name, args, ok := parseMeta(b.Text)
		if ok {
			a.metaLine(b.Text, name, args, p, env.Op)
			return
		}
		r := classify.Classify(b, a.env)
		a.publishAs(p, env.Op, r)
		a.dispatch(r, p, false)
	case types.Ask:
		to := firstNonEmpty(b.Agent, DefaultAgent)
		if to == DefaultAgent {
			a.fg[env.Op] = true
		}
		a.forward(to, env)
	case types.Spawn:
		if b.Count < 1 || b.Count > maxSpawn || strings.TrimSpace(b.Task) == "" {
			a.publish(types.Error{Code: "spawn", Message: "spawn needs 1.." + itoa(maxSpawn) + " agents and a task"})
			return
		}
		a.spawnTask(b.Count, b.Task, b.Model, p)
	case types.DiffRequest:
		a.forward(firstNonEmpty(b.Agent, DefaultAgent), env)
	case types.Apply:
		a.forward(firstNonEmpty(b.Agent, DefaultAgent), env)
	case types.JudgeRequest:
		a.forward(DefaultAgent, env)
	case types.Control:
		a.control(b, env)
	case types.Resize:
		if a.scr == nil {
			a.sh.Resize(b.Rows, b.Cols)
		}
	case types.PTYInput:
		a.publish(types.Error{Code: "denied", Message: "PTY input is reserved for the session owner's terminal (" + p + ")"})
	}
}

const maxSpawn = 16

func (a *app) forward(to string, env types.Envelope) {
	if !a.hasAgent(to) {
		a.publish(types.Error{Code: "no_agent", Message: "no agent " + to})
		return
	}
	fwd := types.New(a.self, types.Address{Actor: to}, env.Op, env.Body)
	fwd.Principal = env.Principal
	fwd.Cause = env.ID
	err := a.sys.Send(fwd)
	if err != nil {
		a.publish(types.Error{Code: "send", Message: to + ": " + err.Error()})
	}
}

// control: cancel with no target cancels whatever is in the foreground
// (the shell command, else the default agent's task).
func (a *app) control(b types.Control, env types.Envelope) {
	switch b.Action {
	case types.ControlQuit:
		a.quit(0)
	case types.ControlCancel:
		switch {
		case b.Target == "shell" || (b.Target == "" && a.running != nil):
			a.sh.Interrupt()
		case b.Target == "":
			a.cancelAgent(DefaultAgent)
		case a.hasAgent(b.Target):
			a.cancelAgent(b.Target)
		default:
			a.forward(DefaultAgent, env)
		}
	case types.ControlStop:
		target := firstNonEmpty(b.Target, DefaultAgent)
		if a.hasAgent(target) {
			a.cancelAgent(target)
		}
	}
}
