package ui

// The session host: what a session does independent of any terminal -
// routing classified lines to the PTY shell's job queue or to agents,
// requests from remote members, agent lifecycle and session.state.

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

func (a *app) publish(body types.Body) {
	a.sys.Publish(types.New(a.self, types.Address{}, "", body))
}

func (a *app) publishAs(principal string, op types.ID, body types.Body) {
	env := types.New(a.self, types.Address{}, op, body)
	env.Principal = principal
	a.sys.Publish(env)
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
