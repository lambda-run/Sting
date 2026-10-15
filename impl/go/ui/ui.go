package ui

import (
	"context"
	"errors"
	"os"
	"os/signal"
	"path/filepath"
	"strings"
	"syscall"
	"time"

	"github.com/lambda-run/Sting/classify"
	"github.com/lambda-run/Sting/config"
	"github.com/lambda-run/Sting/host"
	"github.com/lambda-run/Sting/term"
	"github.com/lambda-run/Sting/types"
)

// DefaultAgent is the actor name of the session's default agent.
const DefaultAgent = host.DefaultAgent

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
type app struct {
	opts   Options
	ctx    context.Context
	cancel context.CancelFunc
	h      *host.Host
	track  *tracker

	// terminal side (nil when headless)
	raw  *term.Raw
	w    *term.Writer
	scr  *screen
	ed   *term.Editor
	dec  term.Decoder
	view *view
	in   chan []byte
	esc  *time.Timer

	typedPT bool     // keys went to the PTY during this command
	held    []byte   // keys typed after the command stopped reading
	typed   []string // lines typed during a stream, run after it
}

func Run(ctx context.Context, opts Options) (int, error) {
	a := &app{opts: opts}
	a.ctx, a.cancel = context.WithCancel(ctx)
	defer a.cancel()
	err := a.setup()
	if err != nil {
		a.teardown()
		return 1, err
	}
	a.loop()
	a.teardown()
	return a.h.Exit(), nil
}

func (a *app) setup() error {
	o := &a.opts
	if o.Principal == "" {
		o.Principal = "human:" + userName()
	}
	cfg := o.Config
	ho := host.Options{
		Session: o.Session, Principal: o.Principal, Dir: o.Dir, Config: cfg, Rows: 24, Cols: 80,
		Login: o.Login, NoProfile: o.NoProfile, NoRC: o.NoRC, RCFile: o.RCFile,
	}
	var hist *term.History
	var t host.Terminal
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
			ho.Rows, ho.Cols = r, c
		}
		a.raw, err = term.MakeRaw(0)
		if err != nil {
			return err
		}
		orig := a.raw.Original()
		ho.Termios = &orig
		t = a
	}
	var err error
	a.h, err = host.New(a.ctx, ho, t)
	if err != nil {
		return err
	}
	a.track = newTracker(a.h.Session(), a.h.Model(), a.h.Shell().State().Cwd)
	if !o.Terminal {
		return nil
	}
	rows, cols := ho.Rows, ho.Cols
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
	banner := a.h.Shell().StartupOutput()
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
	if a.h != nil {
		a.h.Close()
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

func live(path string) bool { return host.Live(path) }

func userName() string { return host.UserName() }

func firstNonEmpty(a, b string) string {
	if a != "" {
		return a
	}
	return b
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
	sh := a.h.Shell()
	out, doneC, exited := sh.Output(), sh.Done(), sh.Exited()
	for !a.h.Done() {
		select {
		case b, ok := <-a.in:
			if !ok {
				a.h.Quit(0)
				break
			}
			a.input(b)
		case <-escC:
			if a.dec.EscPending() {
				a.dec.Timeout(a.key)
			}
		case b, ok := <-out:
			if !ok {
				out = nil
				break
			}
			a.h.PTYOut(b)
		case st, ok := <-doneC:
			if !ok {
				doneC = nil
				break
			}
			a.h.ShellDone(st)
			a.feedHeld()
		case code := <-exited:
			a.h.Quit(code)
		case env, ok := <-a.h.Bus():
			if !ok {
				a.h.Resubscribe()
				break
			}
			if a.h.Event(env) {
				a.afterEvent()
			}
		case env := <-a.h.Inbox():
			a.h.Remote(env)
		case <-winch:
			a.resize()
		case <-due:
			a.scr.settle()
			a.w.Flush()
		case <-a.ctx.Done():
			a.h.Quit(0)
		}
		if a.w != nil && a.idle(out) {
			a.scr.settle()
			a.w.Flush()
		}
	}
}

// idle: nothing else is immediately ready, so the frame goes out now.
func (a *app) idle(out <-chan []byte) bool {
	return len(a.in) == 0 && len(out) == 0 && len(a.h.Bus()) == 0 && len(a.h.Inbox()) == 0
}

func (a *app) resize() {
	r, c, err := term.GetSize(1)
	if err != nil || r == 0 || c == 0 {
		return
	}
	a.h.Shell().Resize(r, c)
	a.scr.resize(int(r), int(c))
	if !a.h.Running() {
		a.scr.redraw()
	}
}

// ---- terminal input ----

func (a *app) input(b []byte) {
	if a.h.Running() {
		// Passthrough: every byte goes to the PTY unchanged.
		held := a.dec.Take()
		if len(held) > 0 {
			a.h.Shell().Write(held)
		}
		a.h.Shell().Write(b)
		a.typedPT = true
		return
	}
	a.dec.Feed(b, a.key)
	if a.dec.EscPending() {
		a.esc.Reset(term.EscTimeout)
	} else {
		a.esc.Stop()
	}
}

func (a *app) streaming() bool { return a.h.Streaming() }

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
	if a.h.Running() {
		// A command started while keys were being decoded: forward them.
		a.h.Shell().Write(keyBytes(k))
		a.typedPT = true
		return
	}
	slot, trig := hotkeySlot(k)
	if slot > 0 {
		a.h.FireSlot(slot, trig)
		return
	}
	if k.Code == term.KeyRune && k.Mod == term.ModCtrl && k.Rune == 'c' && a.streaming() {
		a.h.CancelAgent(DefaultAgent)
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
			a.h.Quit(0)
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
	base := filepath.Base(a.h.Shell().State().Cwd)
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
	r := classify.Classify(types.Input{Text: text}, a.h.Env())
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
		a.h.MetaLine(text, name, args, a.opts.Principal, types.NewID())
		a.afterSubmit()
		return
	}
	r := classify.Classify(types.Input{Text: text, Force: force}, a.h.Env())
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
	a.h.PublishAs(a.opts.Principal, "", r)
	a.h.Dispatch(r, a.opts.Principal, false)
	a.afterSubmit()
}

// afterSubmit shows a fresh prompt unless a command took the screen.
func (a *app) afterSubmit() {
	if a.scr != nil && !a.h.Running() && !a.h.Done() {
		a.scr.redraw()
	}
}

// afterEvent: during a stream the editor only shows once something is
// typed, so the model's output flows uninterrupted.
func (a *app) afterEvent() {
	if a.scr != nil && !a.h.Running() && !a.h.Done() {
		a.scr.wantEd = !a.streaming() || a.ed.Text() != ""
	}
}

// feedHeld gives the line editor the keys typed after the last command
// stopped reading, as with bash's own typeahead.
func (a *app) feedHeld() {
	held := a.held
	a.held = nil
	if len(held) > 0 && a.ed != nil {
		a.dec.Feed(held, a.key)
	}
}

// ---- host.Terminal ----

func (a *app) Passthrough(on bool) {
	a.scr.passthrough(on)
	if !on && a.typedPT {
		a.typedPT = false
		a.held, _ = a.h.Shell().TakeTypeahead()
	}
}

func (a *app) PTY(b []byte) { a.scr.raw(b) }

func (a *app) Render(env types.Envelope) {
	changed := a.track.observe(env)
	_, routed := env.Body.(types.Routed)
	if routed {
		// Local routes are drawn before their queued bus copy. Read cwd
		// from the shell so a pending session.state cannot leave it stale.
		cwd := a.h.Shell().State().Cwd
		if a.track.cwd != cwd {
			a.track.cwd = cwd
			changed = true
		}
	}
	if changed {
		a.scr.setStatus(a.track.segments())
	}
	a.view.render(env)
}

func (a *app) ShellIdle() {
	a.drainTyped()
	a.afterSubmit()
}

func (a *app) StreamEnded() {
	a.scr.lineStart()
	a.drainTyped()
	a.afterSubmit()
}

func (a *app) Redraw() { a.afterSubmit() }

func (a *app) Help() { a.scr.block(helpText, "") }

func (a *app) TakeEditorText() string {
	task := strings.TrimSpace(a.ed.Text())
	if task != "" {
		a.ed.Accept(task)
	}
	return task
}

func (a *app) DiffRequested(op types.ID) { a.view.diffOps[op] = true }

// drainTyped submits lines queued during a stream, until one of them
// makes the session busy again.
func (a *app) drainTyped() {
	for len(a.typed) > 0 && !a.streaming() && !a.h.Running() && !a.h.Done() {
		t := a.typed[0]
		a.typed = a.typed[1:]
		a.h.SubmitText(t, a.opts.Principal)
	}
}
