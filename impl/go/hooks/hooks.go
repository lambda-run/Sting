// Package hooks implements spec/protocol.md §5: ten hotkey slots (F1-F10,
// Alt-1..Alt-0), each a stack whose top action fires, plus event hooks.
// The stacks come from the [hooks] table of the configuration (package
// config builds the Set); /hook push and /hook pop change them at run time.
package hooks

import (
	"errors"
	"strconv"
	"strings"

	"github.com/lambda-run/Sting/toml"
)

// Slots is the number of hotkey slots.
const Slots = 10

// LastCap bounds the {last} expansion (spec §5: 8 KiB).
const LastCap = 8 << 10

// Event hook names (spec §5).
const (
	EventShellFail   = "shell.fail"
	EventShellDone   = "shell.done"
	EventLLMDone     = "llm.done"
	EventAgentDone   = "agent.done"
	EventAgentFailed = "agent.failed"
)

// Events lists the event hook names in their canonical order.
var Events = []string{EventShellFail, EventShellDone, EventLLMDone, EventAgentDone, EventAgentFailed}

// Builtins are the names accepted after "builtin:".
var Builtins = []string{"help", "diff", "apply", "judge", "agents", "stop", "spawn", "last-output"}

// Action kinds.
const (
	KindBuiltin = "builtin"
	KindShell   = "shell"
	KindLLM     = "llm"
)

// Action is a parsed "<kind>:<arg>" action.
type Action struct {
	Kind string
	Arg  string
}

func (a Action) String() string { return a.Kind + ":" + a.Arg }

// ParseAction validates an action string (surrounding whitespace and the
// whitespace after the colon are dropped). The error messages are the ones
// spec/config.md lists for configuration diagnostics.
func ParseAction(s string) (Action, error) {
	kind, arg, ok := strings.Cut(strings.TrimSpace(s), ":")
	arg = strings.TrimSpace(arg)
	switch {
	case ok && kind == KindBuiltin:
		for _, b := range Builtins {
			if b == arg {
				return Action{Kind: kind, Arg: arg}, nil
			}
		}
		return Action{}, errors.New("unknown builtin " + toml.Quote(arg))
	case ok && kind == KindShell && arg == "":
		return Action{}, errors.New("empty shell command")
	case ok && kind == KindLLM && arg == "":
		return Action{}, errors.New("empty prompt")
	case ok && (kind == KindShell || kind == KindLLM):
		return Action{Kind: kind, Arg: arg}, nil
	}
	return Action{}, errors.New("action must start with builtin:, shell: or llm:")
}

// Expand replaces {last} in an llm: prompt with the last command and its
// output, cut to LastCap bytes (keeping the end, where errors usually are).
func Expand(prompt, last string) string {
	if len(last) > LastCap {
		cut := len(last) - LastCap
		for cut < len(last) && last[cut]&0xc0 == 0x80 {
			cut++
		}
		last = last[cut:]
	}
	return strings.ReplaceAll(prompt, "{last}", last)
}

// Target names a stack: a slot 1..10, or an event hook (Slot 0).
type Target struct {
	Slot  int
	Event string
}

// Trigger is the canonical trigger name used in hook.fire: "F3" for slots
// fired by key (callers pass the key they saw) or the event name.
func (t Target) String() string {
	if t.Event != "" {
		return t.Event
	}
	return "F" + strconv.Itoa(t.Slot)
}

// ParseTarget accepts "F1".."F10", "alt-1".."alt-0" (alt-0 = slot 10), a
// bare slot number "1".."10" or an event hook name. Case-insensitive.
func ParseTarget(s string) (Target, error) {
	l := strings.ToLower(strings.TrimSpace(s))
	for _, e := range Events {
		if l == e {
			return Target{Event: e}, nil
		}
	}
	rest, ok := strings.CutPrefix(l, "alt-")
	if ok {
		if len(rest) == 1 && rest[0] >= '0' && rest[0] <= '9' {
			n := int(rest[0] - '0')
			if n == 0 {
				n = 10
			}
			return Target{Slot: n}, nil
		}
	} else {
		num := strings.TrimPrefix(l, "f")
		n, err := strconv.Atoi(num)
		if err == nil && n >= 1 && n <= Slots && num == strconv.Itoa(n) {
			return Target{Slot: n}, nil
		}
	}
	return Target{}, errors.New("hooks: unknown trigger " + strconv.Quote(s) + " (F1..F10, alt-1..alt-0, " + strings.Join(Events, ", ") + ")")
}

// Set holds every stack. The zero value is empty and usable.
type Set struct {
	slots  [Slots + 1][]Action // index 1..10
	events map[string][]Action
}

// Push puts a onto t's stack.
func (s *Set) Push(t Target, a Action) {
	if t.Event != "" {
		if s.events == nil {
			s.events = map[string][]Action{}
		}
		s.events[t.Event] = append(s.events[t.Event], a)
		return
	}
	s.slots[t.Slot] = append(s.slots[t.Slot], a)
}

// Pop removes and returns t's top action.
func (s *Set) Pop(t Target) (Action, error) {
	st := s.Stack(t)
	if len(st) == 0 {
		return Action{}, errors.New("hooks: " + t.String() + " is empty")
	}
	top := st[len(st)-1]
	st = st[:len(st)-1]
	if t.Event != "" {
		s.events[t.Event] = st
	} else {
		s.slots[t.Slot] = st
	}
	return top, nil
}

// Top returns the action that fires for t.
func (s *Set) Top(t Target) (Action, bool) {
	st := s.Stack(t)
	if len(st) == 0 {
		return Action{}, false
	}
	return st[len(st)-1], true
}

// Stack returns t's stack, bottom first (shared; do not modify).
func (s *Set) Stack(t Target) []Action {
	if t.Event != "" {
		return s.events[t.Event]
	}
	if t.Slot < 1 || t.Slot > Slots {
		return nil
	}
	return s.slots[t.Slot]
}

// Strings renders a stack for hook.stack.
func Strings(st []Action) []string {
	out := make([]string, len(st))
	for i, a := range st {
		out[i] = a.String()
	}
	return out
}

// Targets lists every non-empty stack: slots in order, then events.
func (s *Set) Targets() []Target {
	var ts []Target
	for i := 1; i <= Slots; i++ {
		if len(s.slots[i]) > 0 {
			ts = append(ts, Target{Slot: i})
		}
	}
	for _, e := range Events {
		if len(s.events[e]) > 0 {
			ts = append(ts, Target{Event: e})
		}
	}
	return ts
}
