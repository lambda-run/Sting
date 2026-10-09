package host

import (
	"slices"
	"strings"

	"github.com/lambda-run/Sting/actor"
	"github.com/lambda-run/Sting/agent"
	"github.com/lambda-run/Sting/classify"
	"github.com/lambda-run/Sting/hooks"
	"github.com/lambda-run/Sting/shell"
	"github.com/lambda-run/Sting/types"
)

func (h *Host) publish(body types.Body) {
	h.sys.Publish(types.New(h.self, types.Address{}, "", body))
}

func (h *Host) PublishAs(principal string, op types.ID, body types.Body) {
	env := types.New(h.self, types.Address{}, op, body)
	env.Principal = principal
	// PTY output is drawn directly; the owner's input line must not wait
	// behind a bus event while its command is already running.
	_, routed := body.(types.Routed)
	if routed && h.term != nil {
		h.term.Render(env)
	}
	h.sys.Publish(env)
}

func (h *Host) Dispatch(r types.Routed, principal string, hook bool) {
	switch r.Route {
	case types.RouteShell:
		cmd := r.Text
		if r.Reason == types.ReasonForced {
			// spec/classify.md rule 1: the "$ " prefix only forces the route.
			cmd = strings.TrimPrefix(cmd, "$ ")
		}
		h.queue = append(h.queue, job{cmd: cmd, principal: principal, hook: hook})
		h.nextJob()
	case types.RouteLLM:
		h.ask(DefaultAgent, r.Text, principal, "")
	}
}

func (h *Host) nextJob() {
	if h.running != nil || len(h.queue) == 0 {
		return
	}
	j := h.queue[0]
	h.queue = h.queue[1:]
	err := h.sh.Run(j.cmd)
	if err != nil {
		h.publish(types.Error{Code: "shell", Message: err.Error()})
		return
	}
	h.running = &j
	h.lastCmd = j.cmd
	h.lastOut = h.lastOut[:0]
	h.PublishAs(j.principal, "", types.ShellStart{Cmd: j.cmd})
	if h.term != nil {
		h.term.Passthrough(true)
	}
}

func (h *Host) PTYOut(b []byte) {
	if h.term != nil {
		h.term.PTY(b)
	}
	if h.running != nil {
		h.lastOut = append(h.lastOut, b...)
		if len(h.lastOut) > 2*hooks.LastCap {
			h.lastOut = append(h.lastOut[:0], h.lastOut[len(h.lastOut)-hooks.LastCap:]...)
		}
	}
	h.publish(types.PTYOutput{Data: b})
}

func (h *Host) ShellDone(st shell.State) {
	h.env.Update(classify.State{Cwd: st.Cwd, Path: st.Path, Functions: st.Functions, Aliases: st.Aliases})
	h.publishState(false)
	j := h.running
	h.running = nil
	h.publish(types.ShellDone{Status: st.Status, Cwd: st.Cwd})
	if h.term != nil {
		h.term.Passthrough(false)
	}
	if j != nil && !j.hook {
		h.fireEvent(hooks.EventShellDone)
		if st.Status != 0 {
			h.fireEvent(hooks.EventShellFail)
		}
	}
	h.nextJob()
	if h.running == nil && h.term != nil {
		h.term.ShellIdle()
	}
}

func (h *Host) spawnAgent(name string) error {
	cfg := agent.NewConfig(h.opts.Config, name, h.opts.Dir, h.llm)
	cfg.Model = h.model
	cfg.Runtime = h.rt
	_, err := h.sys.Spawn(name, func() actor.Handler { return agent.New(cfg) }, actor.Options{Restart: true})
	if err != nil {
		return err
	}
	h.agents = append(h.agents, name)
	return nil
}

func (h *Host) hasAgent(name string) bool {
	for _, n := range h.agents {
		if n == name {
			return true
		}
	}
	return false
}

func (h *Host) send(to string, op types.ID, principal string, body types.Body) {
	env := types.New(h.self, types.Address{Actor: to}, op, body)
	env.Principal = principal
	err := h.sys.Send(env)
	if err != nil {
		h.publish(types.Error{Code: "send", Message: to + ": " + err.Error()})
	}
}

func (h *Host) ask(to, text, principal, model string) {
	if model == "" {
		model = h.model
	}
	op := types.NewID()
	if to == DefaultAgent {
		h.fg[op] = true
	}
	h.send(to, op, principal, types.Ask{Text: text, Agent: to, Model: model})
}

func (h *Host) CancelAgent(name string) {
	h.send(name, "", h.opts.Principal, types.Control{Action: types.ControlCancel, Target: name})
}

func (h *Host) spawnTask(n int, task, model, principal string) {
	for range n {
		h.agentSeq++
		name := "a" + itoa(h.agentSeq)
		for h.hasAgent(name) {
			h.agentSeq++
			name = "a" + itoa(h.agentSeq)
		}
		err := h.spawnAgent(name)
		if err != nil {
			h.publish(types.Error{Code: "spawn", Message: err.Error()})
			return
		}
		h.ask(name, task, principal, model)
	}
}

// SubmitText runs one complete line as if entered by principal.
func (h *Host) SubmitText(text, principal string) {
	name, args, ok := ParseMeta(text)
	if ok {
		h.MetaLine(text, name, args, principal, types.NewID())
		return
	}
	r := classify.Classify(types.Input{Text: text}, h.env)
	h.PublishAs(principal, "", r)
	h.Dispatch(r, principal, false)
}

// MetaLine publishes a meta-command line, so every member sees who typed
// it, and runs it as operation op.
func (h *Host) MetaLine(text, name string, args []string, principal string, op types.ID) {
	h.PublishAs(principal, op, types.Routed{Text: text, Route: types.RouteNone, Reason: types.ReasonMeta})
	h.meta(name, args, principal, op)
}

// publishState publishes session.state when it differs from the last one
// published, or always when force (a member joined and needs it).
func (h *Host) publishState(force bool) {
	st := h.sh.State()
	s := types.SessionState{Model: h.model, Cwd: st.Cwd, Path: st.Path, Functions: st.Functions, Aliases: st.Aliases}
	if !force && h.stateSent && s.Model == h.state.Model && s.Cwd == h.state.Cwd && s.Path == h.state.Path &&
		slices.Equal(s.Functions, h.state.Functions) && slices.Equal(s.Aliases, h.state.Aliases) {
		return
	}
	h.state, h.stateSent = s, true
	h.publish(s)
}

func (h *Host) Remote(env types.Envelope) {
	p := env.Principal
	if env.Op == "" {
		env.Op = env.ID // the operation is the request itself
	}
	switch b := env.Body.(type) {
	case types.Input:
		name, args, ok := ParseMeta(b.Text)
		if ok {
			h.MetaLine(b.Text, name, args, p, env.Op)
			return
		}
		r := classify.Classify(b, h.env)
		h.PublishAs(p, env.Op, r)
		h.Dispatch(r, p, false)
	case types.Ask:
		to := firstNonEmpty(b.Agent, DefaultAgent)
		if to == DefaultAgent {
			h.fg[env.Op] = true
		}
		h.forward(to, env)
	case types.Spawn:
		if b.Count < 1 || b.Count > maxSpawn || strings.TrimSpace(b.Task) == "" {
			h.publish(types.Error{Code: "spawn", Message: "spawn needs 1.." + itoa(maxSpawn) + " agents and a task"})
			return
		}
		h.spawnTask(b.Count, b.Task, b.Model, p)
	case types.DiffRequest:
		h.forward(firstNonEmpty(b.Agent, DefaultAgent), env)
	case types.Apply:
		h.forward(firstNonEmpty(b.Agent, DefaultAgent), env)
	case types.JudgeRequest:
		h.forward(DefaultAgent, env)
	case types.Control:
		h.control(b, env)
	case types.Resize:
		if h.term == nil {
			h.sh.Resize(b.Rows, b.Cols)
		}
	case types.PTYInput:
		h.publish(types.Error{Code: "denied", Message: "PTY input is reserved for the session owner's terminal (" + p + ")"})
	}
}

const maxSpawn = 16

func (h *Host) forward(to string, env types.Envelope) {
	if !h.hasAgent(to) {
		h.publish(types.Error{Code: "no_agent", Message: "no agent " + to})
		return
	}
	fwd := types.New(h.self, types.Address{Actor: to}, env.Op, env.Body)
	fwd.Principal = env.Principal
	fwd.Cause = env.ID
	err := h.sys.Send(fwd)
	if err != nil {
		h.publish(types.Error{Code: "send", Message: to + ": " + err.Error()})
	}
}

// control: cancel with no target cancels whatever is in the foreground
// (the shell command, else the default agent's task).
func (h *Host) control(b types.Control, env types.Envelope) {
	switch b.Action {
	case types.ControlQuit:
		h.Quit(0)
	case types.ControlCancel:
		switch {
		case b.Target == "shell" || (b.Target == "" && h.running != nil):
			h.sh.Interrupt()
		case b.Target == "":
			h.CancelAgent(DefaultAgent)
		case h.hasAgent(b.Target):
			h.CancelAgent(b.Target)
		default:
			h.forward(DefaultAgent, env)
		}
	case types.ControlStop:
		target := firstNonEmpty(b.Target, DefaultAgent)
		if h.hasAgent(target) {
			h.CancelAgent(target)
		}
	}
}
