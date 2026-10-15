package host

import (
	"os"
	"regexp"
	"strconv"
	"strings"

	"github.com/lambda-run/Sting/hooks"
	"github.com/lambda-run/Sting/llm"
	"github.com/lambda-run/Sting/toml"
	"github.com/lambda-run/Sting/types"
)

// metaNames are the Sting meta-commands (spec/protocol.md §4).
var metaNames = map[string]bool{
	"help": true, "quit": true, "agents": true, "spawn": true, "stop": true, "diff": true,
	"apply": true, "judge": true, "model": true, "login": true, "hook": true,
	"env": true, "commit": true, "logout": true, "providers": true, "accounts": true, "usage": true, "check": true,
}

// ParseMeta recognizes a line whose exact first word is a meta-command.
func ParseMeta(text string) (string, []string, bool) {
	t := strings.TrimSpace(text)
	if !strings.HasPrefix(t, "/") || strings.Contains(t, "\n") {
		return "", nil, false
	}
	f := strings.Fields(t[1:])
	if len(f) == 0 || !metaNames[f[0]] {
		return "", nil, false
	}
	return f[0], f[1:], true
}

// say publishes a notice: every member's terminal shows it.
func (h *Host) say(text string) {
	h.publish(types.Notice{Text: text})
}

func (h *Host) fail(code, msg string) {
	h.publish(types.Error{Code: code, Message: msg})
}

func (h *Host) agentArg(args []string) (string, []string) {
	if len(args) > 0 && h.hasAgent(args[0]) {
		return args[0], args[1:]
	}
	return DefaultAgent, args
}

// meta runs a meta-command entered by principal as operation op.
func (h *Host) meta(name string, args []string, principal string, op types.ID) {
	switch name {
	case "help":
		if h.term != nil {
			h.term.Help()
		}
	case "quit":
		h.PublishAs(principal, "", types.Control{Action: types.ControlQuit})
		h.Quit(0)
	case "agents":
		var b strings.Builder
		for _, n := range h.agents {
			st := h.states[n]
			if st == "" {
				st = types.AgentIdle
			}
			b.WriteString(n + "  " + string(st) + "  " + itoa(h.changes[n]) + " change(s)\n")
		}
		h.say(b.String())
	case "spawn":
		n, err := strconv.Atoi(first(args))
		if err != nil || n < 1 || n > maxSpawn || len(args) < 2 {
			h.fail("usage", "/spawn N task… (N = 1.."+itoa(maxSpawn)+")")
			return
		}
		h.spawnTask(n, strings.Join(args[1:], " "), "", principal)
	case "stop":
		ag, _ := h.agentArg(args)
		h.CancelAgent(ag)
	case "diff":
		ag, _ := h.agentArg(args)
		if h.term != nil {
			h.term.DiffRequested(op)
		}
		h.send(ag, op, principal, types.DiffRequest{Agent: ag})
	case "apply":
		ag, paths := h.agentArg(args)
		h.send(ag, op, principal, types.Apply{Agent: ag, Paths: paths})
	case "judge":
		ag, _ := h.agentArg(args)
		h.send(ag, op, principal, types.JudgeRequest{})
	case "model":
		if len(args) != 1 {
			h.say("model: " + h.model)
			return
		}
		_, _, err := llm.SplitModel(args[0])
		if err != nil {
			h.fail("model", err.Error())
			return
		}
		h.model = args[0]
		h.publishState(false)
		h.say("model: " + h.model)
	case "login", "logout", "providers", "accounts", "usage", "check":
		exe, err := os.Executable()
		if err != nil {
			h.fail(name, err.Error())
			return
		}
		command := shellQuote(exe) + " " + name
		for _, arg := range args {
			command += " " + shellQuote(arg)
		}
		h.runShell(command, principal, true)
	case "hook":
		h.hookCmd(args, principal)
	case "env":
		if h.rt == nil {
			h.PublishAs(principal, op, types.Notice{Text: "env: none (sandbox.enabled = false)\npool: off\n"})
			return
		}
		h.PublishAs(principal, op, types.Notice{Text: h.rt.Status()})
	case "commit":
		h.commit(args, principal, op)
	}
}

// commit runs /commit AGENT [NAME] (spec/env.md section 9) in the
// background: hashing the agent's root changes takes a while.
func (h *Host) commit(args []string, principal string, op types.ID) {
	if len(args) < 1 || len(args) > 2 {
		h.PublishAs(principal, op, types.Error{Code: "usage", Message: "/commit AGENT [NAME]"})
		return
	}
	ag, name := args[0], ""
	if len(args) == 2 {
		name = args[1]
	}
	if !h.hasAgent(ag) {
		h.PublishAs(principal, op, types.Error{Code: "commit", Message: "/commit: no agent " + toml.Quote(ag)})
		return
	}
	if h.rt == nil {
		h.PublishAs(principal, op, types.Error{Code: "commit", Message: "/commit: sandboxes are disabled (sandbox.enabled = false)"})
		return
	}
	if !h.rt.IsEnv() {
		h.PublishAs(principal, op, types.Error{Code: "commit", Message: "/commit: " + ag + " does not run in an environment (sandbox.root = \"host\")"})
		return
	}
	sb := h.rt.Lookup(ag)
	if sb == nil {
		h.PublishAs(principal, op, types.Error{Code: "commit", Message: "/commit: " + ag + " has no sandbox yet"})
		return
	}
	go func() {
		notice, err := h.rt.Commit(sb, ag, name)
		if err != nil {
			h.PublishAs(principal, op, types.Error{Code: "commit", Message: err.Error()})
			return
		}
		h.PublishAs(principal, op, types.Notice{Text: notice + "\n"})
	}()
}

func first(args []string) string {
	if len(args) == 0 {
		return ""
	}
	return args[0]
}

var shellSafe = regexp.MustCompile(`^[A-Za-z0-9_./:@%+=-]+$`)

func shellQuote(s string) string {
	if shellSafe.MatchString(s) {
		return s
	}
	return "'" + strings.ReplaceAll(s, "'", `'\''`) + "'"
}

// runShell queues a command as if typed with the "$ " prefix.
func (h *Host) runShell(cmd, principal string, hook bool) {
	r := types.Routed{Text: cmd, Route: types.RouteShell, Reason: types.ReasonForced}
	h.PublishAs(principal, "", r)
	h.Dispatch(r, principal, hook)
}

func (h *Host) hookCmd(args []string, principal string) {
	usage := "/hook push SLOT action | /hook pop SLOT | /hook list"
	switch first(args) {
	case "list":
		var b strings.Builder
		for _, t := range h.hooks.Targets() {
			b.WriteString(t.String() + ": " + strings.Join(hooks.Strings(h.hooks.Stack(t)), " | ") + "\n")
		}
		if b.Len() == 0 {
			b.WriteString("no hooks")
		}
		h.say(b.String())
	case "push":
		if len(args) < 3 {
			h.fail("usage", usage)
			return
		}
		t, err := hooks.ParseTarget(args[1])
		if err != nil {
			h.fail("hook", err.Error())
			return
		}
		act, err := hooks.ParseAction(strings.Join(args[2:], " "))
		if err != nil {
			h.fail("hook", err.Error())
			return
		}
		h.hooks.Push(t, act)
		h.PublishAs(principal, "", types.HookStack{Slot: t.Slot, Actions: hooks.Strings(h.hooks.Stack(t))})
	case "pop":
		if len(args) != 2 {
			h.fail("usage", usage)
			return
		}
		t, err := hooks.ParseTarget(args[1])
		if err != nil {
			h.fail("hook", err.Error())
			return
		}
		_, err = h.hooks.Pop(t)
		if err != nil {
			h.fail("hook", err.Error())
			return
		}
		h.PublishAs(principal, "", types.HookStack{Slot: t.Slot, Actions: hooks.Strings(h.hooks.Stack(t))})
	default:
		h.fail("usage", usage)
	}
}

func (h *Host) FireSlot(slot int, trigger string) {
	act, ok := h.hooks.Top(hooks.Target{Slot: slot})
	if !ok {
		return
	}
	h.fire(slot, trigger, act)
}

func (h *Host) fireEvent(event string) {
	act, ok := h.hooks.Top(hooks.Target{Event: event})
	if !ok {
		return
	}
	h.fire(0, event, act)
}

func (h *Host) fire(slot int, trigger string, act hooks.Action) {
	h.publish(types.HookFire{Slot: slot, Trigger: trigger, Action: act.String()})
	p := h.opts.Principal
	switch act.Kind {
	case hooks.KindShell:
		h.runShell(act.Arg, p, true)
	case hooks.KindLLM:
		h.ask(DefaultAgent, hooks.Expand(act.Arg, h.last()), p, "")
	case hooks.KindBuiltin:
		h.builtin(act.Arg, p)
	}
	if h.term != nil {
		h.term.Redraw()
	}
}

func (h *Host) builtin(name, principal string) {
	switch name {
	case "help", "diff", "apply", "judge", "agents", "stop":
		h.meta(name, nil, principal, types.NewID())
	case "spawn":
		task := ""
		if h.term != nil {
			task = h.term.TakeEditorText()
		}
		if task == "" {
			h.fail("usage", "builtin:spawn starts one agent on the text in the line editor; it is empty")
			return
		}
		h.spawnTask(1, task, "", principal)
	case "last-output":
		h.say(h.last())
	}
}

var ansi = regexp.MustCompile(`\x1b(\[[0-?]*[ -/]*[@-~]|\][^\x07\x1b]*(\x07|\x1b\\)|[@-Z\\-_])`)

// last is the last command and its output, escape sequences removed,
// capped by hooks.Expand.
func (h *Host) last() string {
	out := ansi.ReplaceAllString(string(h.lastOut), "")
	out = strings.ReplaceAll(out, "\r\n", "\n")
	return "$ " + h.lastCmd + "\n" + out
}
