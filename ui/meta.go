package ui

import (
	"os"
	"regexp"
	"strconv"
	"strings"

	"github.com/lambda-run/Sting/hooks"
	"github.com/lambda-run/Sting/llm"
	"github.com/lambda-run/Sting/types"
)

func itoa(n int) string { return strconv.Itoa(n) }

// metaNames are the Sting meta-commands (spec/protocol.md §4).
var metaNames = map[string]bool{
	"help": true, "quit": true, "agents": true, "spawn": true, "stop": true, "diff": true,
	"apply": true, "judge": true, "model": true, "login": true, "hook": true,
}

// parseMeta recognizes a line whose exact first word is a meta-command.
func parseMeta(text string) (string, []string, bool) {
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

const helpText = `Sting: valid bash runs in your shell; anything else goes to the agent.
  $ cmd         force shell          Alt-Enter   force the agent
  Ctrl-C        clear line / cancel the agent / interrupt the command
  Ctrl-D        quit (empty line)    Ctrl-R      search history
/help                       this help
/quit                       end the session
/agents                     list agents and their states
/spawn N task…              start N agents on one task, each in its own RAM sandbox
/stop [agent]               cancel an agent's running task (sandbox kept)
/diff [agent]               list an agent's sandbox changes
/apply [agent] [paths…]     write sandbox changes to disk
/judge [agent]              judge the agent's last task now
/model provider/model       set the model for new tasks
/login claude|codex         log in with a subscription account
/hook push SLOT action      push builtin:… shell:… or llm:… onto F1-F10 / alt-N / an event
/hook pop SLOT | /hook list
Hotkeys: F1-F10 and Alt-1..Alt-0 fire the top action of their slot.`

// say publishes a notice: every member's terminal shows it.
func (a *app) say(text string) {
	a.publish(types.Notice{Text: text})
}

func (a *app) fail(code, msg string) {
	a.publish(types.Error{Code: code, Message: msg})
}

func (a *app) agentArg(args []string) (string, []string) {
	if len(args) > 0 && a.hasAgent(args[0]) {
		return args[0], args[1:]
	}
	return DefaultAgent, args
}

// meta runs a meta-command entered by principal as operation op.
func (a *app) meta(name string, args []string, principal string, op types.ID) {
	switch name {
	case "help":
		if a.scr != nil {
			a.scr.block(helpText, "")
		}
	case "quit":
		a.publishAs(principal, "", types.Control{Action: types.ControlQuit})
		a.quit(0)
	case "agents":
		var b strings.Builder
		for _, n := range a.agents {
			st := a.track.states[n]
			if st == "" {
				st = types.AgentIdle
			}
			b.WriteString(n + "  " + string(st) + "  " + itoa(a.track.changes[n]) + " change(s)\n")
		}
		a.say(b.String())
	case "spawn":
		n, err := strconv.Atoi(first(args))
		if err != nil || n < 1 || n > maxSpawn || len(args) < 2 {
			a.fail("usage", "/spawn N task… (N = 1.."+itoa(maxSpawn)+")")
			return
		}
		a.spawnTask(n, strings.Join(args[1:], " "), "", principal)
	case "stop":
		ag, _ := a.agentArg(args)
		a.cancelAgent(ag)
	case "diff":
		ag, _ := a.agentArg(args)
		if a.view != nil {
			a.view.diffOps[op] = true
		}
		a.send(ag, op, principal, types.DiffRequest{Agent: ag})
	case "apply":
		ag, paths := a.agentArg(args)
		a.send(ag, op, principal, types.Apply{Agent: ag, Paths: paths})
	case "judge":
		ag, _ := a.agentArg(args)
		a.send(ag, op, principal, types.JudgeRequest{})
	case "model":
		if len(args) != 1 {
			a.say("model: " + a.model)
			return
		}
		_, _, err := llm.SplitModel(args[0])
		if err != nil {
			a.fail("model", err.Error())
			return
		}
		a.model = args[0]
		a.publishState(false)
		a.say("model: " + a.model)
	case "login":
		if len(args) != 1 || (args[0] != "claude" && args[0] != "codex") {
			a.fail("usage", "/login claude|codex")
			return
		}
		exe, err := os.Executable()
		if err != nil {
			a.fail("login", err.Error())
			return
		}
		a.runShell(shellQuote(exe)+" login "+args[0], principal, true)
	case "hook":
		a.hookCmd(args, principal)
	}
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
func (a *app) runShell(cmd, principal string, hook bool) {
	r := types.Routed{Text: cmd, Route: types.RouteShell, Reason: types.ReasonForced}
	a.publishAs(principal, "", r)
	a.dispatch(r, principal, hook)
}

func (a *app) hookCmd(args []string, principal string) {
	usage := "/hook push SLOT action | /hook pop SLOT | /hook list"
	switch first(args) {
	case "list":
		var b strings.Builder
		for _, t := range a.hooks.Targets() {
			b.WriteString(t.String() + ": " + strings.Join(hooks.Strings(a.hooks.Stack(t)), " | ") + "\n")
		}
		if b.Len() == 0 {
			b.WriteString("no hooks")
		}
		a.say(b.String())
	case "push":
		if len(args) < 3 {
			a.fail("usage", usage)
			return
		}
		t, err := hooks.ParseTarget(args[1])
		if err != nil {
			a.fail("hook", err.Error())
			return
		}
		act, err := hooks.ParseAction(strings.Join(args[2:], " "))
		if err != nil {
			a.fail("hook", err.Error())
			return
		}
		a.hooks.Push(t, act)
		a.publishAs(principal, "", types.HookStack{Slot: t.Slot, Actions: hooks.Strings(a.hooks.Stack(t))})
	case "pop":
		if len(args) != 2 {
			a.fail("usage", usage)
			return
		}
		t, err := hooks.ParseTarget(args[1])
		if err != nil {
			a.fail("hook", err.Error())
			return
		}
		_, err = a.hooks.Pop(t)
		if err != nil {
			a.fail("hook", err.Error())
			return
		}
		a.publishAs(principal, "", types.HookStack{Slot: t.Slot, Actions: hooks.Strings(a.hooks.Stack(t))})
	default:
		a.fail("usage", usage)
	}
}

func (a *app) fireSlot(slot int, trigger string) {
	act, ok := a.hooks.Top(hooks.Target{Slot: slot})
	if !ok {
		return
	}
	a.fire(slot, trigger, act)
}

func (a *app) fireEvent(event string) {
	act, ok := a.hooks.Top(hooks.Target{Event: event})
	if !ok {
		return
	}
	a.fire(0, event, act)
}

func (a *app) fire(slot int, trigger string, act hooks.Action) {
	a.publish(types.HookFire{Slot: slot, Trigger: trigger, Action: act.String()})
	p := a.opts.Principal
	switch act.Kind {
	case hooks.KindShell:
		a.runShell(act.Arg, p, true)
	case hooks.KindLLM:
		a.ask(DefaultAgent, hooks.Expand(act.Arg, a.last()), p, "")
	case hooks.KindBuiltin:
		a.builtin(act.Arg, p)
	}
	a.afterSubmit()
}

func (a *app) builtin(name, principal string) {
	switch name {
	case "help", "diff", "apply", "judge", "agents", "stop":
		a.meta(name, nil, principal, types.NewID())
	case "spawn":
		task := ""
		if a.ed != nil {
			task = strings.TrimSpace(a.ed.Text())
		}
		if task == "" {
			a.fail("usage", "builtin:spawn starts one agent on the text in the line editor; it is empty")
			return
		}
		a.ed.Accept(task)
		a.spawnTask(1, task, "", principal)
	case "last-output":
		a.say(a.last())
	}
}

var ansi = regexp.MustCompile(`\x1b(\[[0-?]*[ -/]*[@-~]|\][^\x07\x1b]*(\x07|\x1b\\)|[@-Z\\-_])`)

// last is the last command and its output, escape sequences removed,
// capped by hooks.Expand.
func (a *app) last() string {
	out := ansi.ReplaceAllString(string(a.lastOut), "")
	out = strings.ReplaceAll(out, "\r\n", "\n")
	return "$ " + a.lastCmd + "\n" + out
}
