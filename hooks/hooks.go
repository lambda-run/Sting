// Package hooks implements spec/protocol.md §5: ten hotkey slots (F1-F10,
// Alt-1..Alt-0), each a stack whose top action fires, plus event hooks,
// configured from ~/.config/sting/hooks.
package hooks

import (
	"bufio"
	"errors"
	"io"
	"os"
	"path/filepath"
	"strconv"
	"strings"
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

var events = []string{EventShellFail, EventShellDone, EventLLMDone, EventAgentDone, EventAgentFailed}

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

// ParseAction validates an action string.
func ParseAction(s string) (Action, error) {
	kind, arg, ok := strings.Cut(strings.TrimSpace(s), ":")
	if !ok {
		return Action{}, errors.New("hooks: action " + strconv.Quote(s) + " needs builtin:, shell: or llm:")
	}
	arg = strings.TrimSpace(arg)
	switch kind {
	case KindBuiltin:
		for _, b := range Builtins {
			if b == arg {
				return Action{Kind: kind, Arg: arg}, nil
			}
		}
		return Action{}, errors.New("hooks: unknown builtin " + strconv.Quote(arg) + " (have " + strings.Join(Builtins, " ") + ")")
	case KindShell, KindLLM:
		if arg == "" {
			return Action{}, errors.New("hooks: empty " + kind + " action")
		}
		return Action{Kind: kind, Arg: arg}, nil
	}
	return Action{}, errors.New("hooks: unknown action kind " + strconv.Quote(kind))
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
	for _, e := range events {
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
	return Target{}, errors.New("hooks: unknown trigger " + strconv.Quote(s) + " (F1..F10, alt-1..alt-0, " + strings.Join(events, ", ") + ")")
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
	for _, e := range events {
		if len(s.events[e]) > 0 {
			ts = append(ts, Target{Event: e})
		}
	}
	return ts
}

// DefaultExplain is F6's default action: explain the last command.
const DefaultExplain = "llm:Explain what happened in the last command and its output, and how to fix any problem:\n{last}"

// Defaults is the configuration used when no hooks file exists (spec §5).
func Defaults() *Set {
	s := &Set{}
	for _, d := range []struct {
		slot   int
		action string
	}{
		{1, "builtin:help"}, {2, "builtin:diff"}, {3, "builtin:apply"}, {4, "builtin:judge"},
		{5, "builtin:agents"}, {6, DefaultExplain}, {10, "builtin:stop"},
	} {
		a, err := ParseAction(d.action)
		if err != nil {
			panic(err)
		}
		s.Push(Target{Slot: d.slot}, a)
	}
	return s
}

// Parse reads "<trigger> = <action>" lines (# comments, blank lines
// ignored); lines push onto their stack in file order.
func Parse(r io.Reader) (*Set, error) {
	s := &Set{}
	sc := bufio.NewScanner(r)
	sc.Buffer(make([]byte, 4096), 64<<10)
	line := 0
	for sc.Scan() {
		line++
		text := strings.TrimSpace(sc.Text())
		if text == "" || text[0] == '#' {
			continue
		}
		trig, act, ok := strings.Cut(text, "=")
		if !ok {
			return nil, errors.New("hooks: line " + strconv.Itoa(line) + ": want <trigger> = <action>")
		}
		t, err := ParseTarget(trig)
		if err != nil {
			return nil, errors.New("line " + strconv.Itoa(line) + ": " + err.Error())
		}
		a, err := ParseAction(act)
		if err != nil {
			return nil, errors.New("line " + strconv.Itoa(line) + ": " + err.Error())
		}
		s.Push(t, a)
	}
	err := sc.Err()
	if err != nil {
		return nil, err
	}
	return s, nil
}

// DefaultPath is ~/.config/sting/hooks (spec §5).
func DefaultPath() string {
	home, _ := os.UserHomeDir()
	return filepath.Join(home, ".config", "sting", "hooks")
}

// Load reads path, or returns Defaults when it does not exist.
func Load(path string) (*Set, error) {
	f, err := os.Open(path)
	if errors.Is(err, os.ErrNotExist) {
		return Defaults(), nil
	}
	if err != nil {
		return nil, err
	}
	defer f.Close()
	return Parse(f)
}
