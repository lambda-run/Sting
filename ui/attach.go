package ui

import (
	"errors"
	"io"
	"os"
	"os/signal"
	"path/filepath"
	"sort"
	"strings"
	"syscall"
	"time"

	"github.com/lambda-run/Sting/classify"
	"github.com/lambda-run/Sting/session"
	"github.com/lambda-run/Sting/term"
	"github.com/lambda-run/Sting/types"
)

// AttachUsage documents what a remote terminal can and cannot do.
const AttachUsage = `usage: sting attach [session]

Joins a running session (sting or sting serve) as another member: you see
every event (shell output, agent streams, verdicts) and your lines are
classified and run by the session exactly like the owner's.
Without a session name: "default", else the only live session.

Limits: the keyboard is never passed through to the session's PTY (spec
§3: only the owner's terminal gets passthrough), so full-screen or
interactive programs started from here cannot be driven from here; Ctrl-C
interrupts the running command or cancels the agent instead. Ctrl-D on an
empty line detaches; /quit ends the whole session.`

// FindSession resolves a session name to its socket path.
func FindSession(name string) (string, error) {
	if name != "" {
		return session.SocketPath(name), nil
	}
	p := session.SocketPath("default")
	if live(p) {
		return p, nil
	}
	matches, _ := filepath.Glob(filepath.Join(filepath.Dir(p), "*.sock"))
	var alive []string
	for _, m := range matches {
		if live(m) {
			alive = append(alive, m)
		}
	}
	sort.Strings(alive)
	switch len(alive) {
	case 0:
		return "", errors.New("attach: no live session in " + filepath.Dir(p))
	case 1:
		return alive[0], nil
	}
	names := make([]string, len(alive))
	for i, m := range alive {
		names[i] = strings.TrimSuffix(filepath.Base(m), ".sock")
	}
	return "", errors.New("attach: several sessions, name one: " + strings.Join(names, " "))
}

type attach struct {
	cl      *session.Client
	self    string
	raw     *term.Raw
	w       *term.Writer
	scr     *screen
	ed      *term.Editor
	view    *view
	dec     term.Decoder
	env     *classify.HostEnv
	track   *tracker
	pending string     // submitted text waiting for its route
	held    []term.Key // remainder of one bounded input read, until its route arrives
	heldAt  int
	busy    bool // a shell command is running in the session
}

// Attach runs the remote terminal until detach or session end.
func Attach(path, principal, version string) (int, error) {
	if !term.IsTerminal(0) || !term.IsTerminal(1) {
		return 2, errors.New("attach: stdin and stdout must be a terminal")
	}
	if principal == "" {
		principal = "human:" + userName()
	}
	cl, welcome, err := session.Dial(path, types.Hello{Principal: principal, Client: "sting/attach", Version: version})
	if err != nil {
		return 1, err
	}
	defer cl.Close()
	rows, cols, _ := term.GetSize(1)
	raw, err := term.MakeRaw(0)
	if err != nil {
		return 1, err
	}
	defer raw.Restore()
	if welcome.Principal != "" {
		principal = welcome.Principal
	}
	t := &attach{cl: cl, self: principal, raw: raw}
	// The session's own classifier state arrives in session.state right
	// after the join; until then classify with this process's PATH.
	t.env = classify.NewHostEnv(classify.State{Cwd: welcome.Cwd, Path: os.Getenv("PATH")})
	t.track = newTracker(welcome.Session, "", welcome.Cwd)
	t.ed = term.NewEditor(nil)
	t.w = term.NewWriter(os.Stdout)
	t.scr = newScreen(t.w, int(rows), int(cols), t.ed, t.prompt)
	t.view = &view{scr: t.scr, track: t.track, self: principal, fgAgent: DefaultAgent, diffOps: map[types.ID]bool{}}
	raw.OnRestore(func() {
		os.Stdout.WriteString(string(term.ResetScrollRegion(nil, t.scr.rows)) + pasteOff + sgrReset + "\r\n")
	})
	t.scr.status = t.track.segments()
	t.scr.begin()
	names := make([]string, len(welcome.Members))
	for i, m := range welcome.Members {
		names[i] = m.Principal
	}
	t.scr.line("attached to "+welcome.Session+" ("+welcome.Cwd+") as "+principal+"; members: "+strings.Join(names, ", "), sgrDim)
	t.scr.redraw()
	t.scr.settle()
	t.w.Flush()
	return t.loop(), nil
}

func (t *attach) prompt() (string, string) {
	base := filepath.Base(t.track.cwd)
	if t.busy {
		return sgrDim, base + " ⋯ "
	}
	_, _, ok := parseMeta(t.ed.Text())
	if ok {
		return sgrBold, base + " / "
	}
	switch classify.Classify(types.Input{Text: t.ed.Text()}, t.env).Route {
	case types.RouteLLM:
		return "\x1b[35m", base + " ? "
	case types.RouteMore:
		return "\x1b[33m", base + " … "
	}
	return sgrGreen, base + " $ "
}

func (t *attach) loop() int {
	defer t.raw.Recover()
	in := make(chan []byte, 8)
	go func() {
		defer t.raw.Recover()
		buf := make([]byte, 4096)
		for {
			n, err := os.Stdin.Read(buf)
			if n > 0 {
				in <- append([]byte(nil), buf[:n]...)
			}
			if err != nil {
				close(in)
				return
			}
		}
	}()
	events := make(chan types.Envelope, 256)
	recvErr := make(chan error, 1)
	go func() {
		for {
			env, err := t.cl.Recv()
			if err != nil {
				var bad *session.BadLineError
				if errors.As(err, &bad) {
					continue
				}
				recvErr <- err
				return
			}
			events <- env
		}
	}()
	winch := make(chan os.Signal, 1)
	signal.Notify(winch, syscall.SIGWINCH)
	defer signal.Stop(winch)
	esc := time.NewTimer(time.Hour)
	esc.Stop()
	code := -1
	for code < 0 {
		input := in
		if t.pending != "" {
			input = nil // backpressure until the session decides submit versus continuation
		}
		select {
		case b, ok := <-input:
			if !ok {
				code = 0
				break
			}
			t.dec.Feed(b, func(k term.Key) { code = t.key(k, code) })
			if t.dec.EscPending() {
				esc.Reset(term.EscTimeout)
			} else {
				esc.Stop()
			}
		case <-esc.C:
			if t.dec.EscPending() {
				t.dec.Timeout(func(k term.Key) { code = t.key(k, code) })
			}
		case env := <-events:
			code = t.event(env, code)
		case err := <-recvErr:
			msg := "session ended"
			if err != io.EOF {
				msg += ": " + err.Error()
			}
			t.scr.line(msg, sgrDim)
			code = 0
		case <-winch:
			r, c, err := term.GetSize(1)
			if err == nil {
				t.scr.resize(int(r), int(c))
				t.scr.redraw()
			}
		case <-t.w.Due():
		}
		if (input == nil || len(in) == 0) && len(events) == 0 || code >= 0 {
			if code >= 0 {
				t.scr.wantEd = false
				t.scr.end()
			}
			t.scr.settle()
			t.w.Flush()
		}
	}
	return code
}

func (t *attach) send(body types.Body) bool {
	err := t.cl.Send(types.New(types.Address{Actor: t.self}, types.Address{}, "", body))
	if err != nil {
		t.scr.line("send: "+err.Error(), sgrRed)
		return false
	}
	return true
}

func (t *attach) key(k term.Key, code int) int {
	if code >= 0 {
		return code
	}
	if t.pending != "" {
		t.held = append(t.held, k)
		return code
	}
	if k.Code == term.KeyRune && k.Mod == term.ModCtrl && k.Rune == 'c' && t.ed.Text() == "" {
		t.send(types.Control{Action: types.ControlCancel})
		t.scr.redraw()
		return code
	}
	ev := t.ed.Key(k)
	switch ev.Kind {
	case term.EvNone, term.EvCancel:
		t.scr.redraw()
	case term.EvSubmit, term.EvSubmitLLM:
		force := types.Route("")
		if ev.Kind == term.EvSubmitLLM {
			force = types.RouteLLM
		}
		if strings.TrimSpace(ev.Text) == "" {
			t.scr.submitted()
			t.ed.Reset()
			t.scr.redraw()
			return code
		}
		_, _, meta := parseMeta(ev.Text)
		if meta && strings.TrimSpace(ev.Text) == "/help" {
			t.scr.submitted()
			t.ed.Accept(ev.Text)
			t.scr.block(helpText, "")
			t.scr.redraw()
			return code
		}
		if !t.send(types.Input{Text: ev.Text, Force: force}) {
			return code
		}
		if meta {
			t.scr.submitted()
			t.ed.Accept(ev.Text)
			t.scr.redraw()
			return code
		}
		t.pending = ev.Text
	case term.EvEOF:
		t.scr.submitted()
		return 0
	case term.EvClear:
		t.scr.hideEditor()
		t.ed.Forget()
		t.scr.put("\x1b[H\x1b[2J")
		t.scr.col = 0
		t.scr.begin()
		t.scr.redraw()
	}
	return code
}

func (t *attach) resumeKeys(code int) int {
	for t.heldAt < len(t.held) && t.pending == "" && code < 0 {
		k := t.held[t.heldAt]
		t.held[t.heldAt] = term.Key{}
		t.heldAt++
		code = t.key(k, code)
	}
	if t.heldAt == len(t.held) {
		t.held, t.heldAt = t.held[:0], 0
	}
	return code
}

func (t *attach) event(env types.Envelope, code int) int {
	if t.track.observe(env) {
		t.scr.setStatus(t.track.segments())
	}
	switch b := env.Body.(type) {
	case types.Routed:
		if env.Principal == t.self && t.pending != "" && b.Text == t.pending {
			t.pending = ""
			if b.Route == types.RouteMore {
				t.ed.Newline()
			} else {
				// Earlier events in the same batch may have hidden the editor.
				// Restore the pending line before recording and clearing it.
				if !t.scr.edShown {
					t.scr.showEditor(t.prompt())
				}
				t.scr.submitted()
				t.ed.Accept(b.Text)
			}
			t.scr.redraw()
			code = t.resumeKeys(code)
		}
	case types.ShellStart:
		t.busy = true
		t.scr.lineStart()
	case types.PTYOutput:
		t.scr.raw(b.Data)
	case types.ShellDone:
		t.busy = false
		t.scr.put(sgrReset)
		t.scr.lineStart()
	case types.SessionState:
		t.env.Update(classify.State{Cwd: b.Cwd, Path: b.Path, Functions: b.Functions, Aliases: b.Aliases})
	case types.Control:
		if b.Action == types.ControlQuit {
			t.scr.line("session ended by "+env.Principal, sgrDim)
			return 0
		}
	}
	t.view.render(env)
	t.scr.wantEd = true
	return code
}
