package ui

import (
	"path/filepath"
	"slices"
	"sort"
	"strconv"
	"strings"

	"github.com/lambda-run/Sting/term"
	"github.com/lambda-run/Sting/types"
)

// tracker folds session events into what the status line shows: the
// model, agents and their states, the token burn rate, sandbox change
// counts and the shell's cwd.
type tracker struct {
	session string
	model   string
	states  map[string]types.AgentStatus
	changes map[string]int // changes /apply would write, per agent
	rate    types.TokenRate
	cwd     string
}

func newTracker(session, model, cwd string) *tracker {
	return &tracker{session: session, model: model, cwd: cwd, states: map[string]types.AgentStatus{}, changes: map[string]int{}}
}

// observe updates the tracker; it reports whether the status changed.
func (t *tracker) observe(env types.Envelope) bool {
	switch b := env.Body.(type) {
	case types.AgentState:
		if t.states[b.Agent] == b.State {
			return false
		}
		t.states[b.Agent] = b.State
	case types.TokenRate:
		t.rate = b
	case types.Changes:
		t.changes[b.Agent] = applicable(b.Entries)
	case types.Applied:
		t.changes[b.Agent] = 0
	case types.ShellDone:
		t.cwd = b.Cwd
	case types.Welcome:
		t.cwd = b.Cwd
	case types.SessionState:
		if b.Model == t.model && b.Cwd == t.cwd {
			return false
		}
		t.model, t.cwd = b.Model, b.Cwd
	default:
		return false
	}
	return true
}

// applicable counts the changes /apply writes: the ones not ignored.
func applicable(entries []types.Change) int {
	n := 0
	for _, c := range entries {
		if !c.Ignored {
			n++
		}
	}
	return n
}

func (t *tracker) agents() []string {
	names := make([]string, 0, len(t.states))
	for n := range t.states {
		names = append(names, n)
	}
	sort.Strings(names)
	return names
}

// milli formats tokens/s x1000 as "12.3".
func milli(v int64) string {
	return strconv.FormatInt(v/1000, 10) + "." + strconv.FormatInt(v%1000/100, 10)
}

func kilo(v int64) string {
	if v < 1000 {
		return strconv.FormatInt(v, 10)
	}
	return strconv.FormatInt(v/1000, 10) + "." + strconv.FormatInt(v%1000/100, 10) + "k"
}

// statusSeg is one status-line segment. When the line is too wide,
// segments go in drop order: 1 first, 0 never.
type statusSeg struct {
	text string
	drop int
}

// segments lists the status line in display order (spec/protocol.md
// section 4). The burn rate shows only while a model call is active.
func (t *tracker) segments() []statusSeg {
	segs := []statusSeg{{text: "sting " + t.session}}
	if t.model != "" {
		segs = append(segs, statusSeg{t.model, 2})
	}
	var parts []string
	total := 0
	for _, n := range t.agents() {
		parts = append(parts, n+":"+string(t.states[n]))
		total += t.changes[n]
	}
	if len(parts) > 0 {
		segs = append(segs, statusSeg{strings.Join(parts, " "), 6})
	}
	r := t.rate
	if r.ActiveCalls > 0 {
		segs = append(segs, statusSeg{milli(r.OutMilliPS) + " tok/s out, " + milli(r.InMilliPS) + " in", 4})
	}
	if r.TotalIn > 0 || r.TotalOut > 0 {
		segs = append(segs, statusSeg{"Σ " + kilo(r.TotalIn) + " in " + kilo(r.TotalOut) + " out", 3})
	}
	d := "Δ " + strconv.Itoa(total) + " change"
	if total != 1 {
		d += "s"
	}
	segs = append(segs, statusSeg{d, 5})
	if t.cwd != "" {
		segs = append(segs, statusSeg{filepath.Base(t.cwd), 1})
	}
	return segs
}

// fitStatus renders segments as " a │ b │ c" within width cells, dropping
// whole segments (lowest drop rank first) until the line fits; when only
// undroppable segments are left and they still do not fit, the line is
// cut with "…".
func fitStatus(segs []statusSeg, width int) string {
	segs = slices.Clone(segs)
	for {
		var b strings.Builder
		for i, s := range segs {
			if i > 0 {
				b.WriteString(" │")
			}
			b.WriteString(" " + s.text)
		}
		line := b.String()
		if term.StringWidth(line) <= width {
			return line
		}
		drop := -1
		for i, s := range segs {
			if s.drop > 0 && (drop < 0 || s.drop < segs[drop].drop) {
				drop = i
			}
		}
		if drop < 0 {
			return cut(line, width)
		}
		segs = slices.Delete(segs, drop, drop+1)
	}
}
