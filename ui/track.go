package ui

import (
	"path/filepath"
	"sort"
	"strconv"
	"strings"

	"github.com/lambda-run/Sting/types"
)

// tracker folds session events into what the status line shows: agents
// and their states, the token burn rate, sandbox change counts.
type tracker struct {
	session string
	model   string
	states  map[string]types.AgentStatus
	changes map[string]int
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
		t.changes[b.Agent] = len(b.Entries)
	case types.Applied:
		t.changes[b.Agent] = 0
	case types.ShellDone:
		t.cwd = b.Cwd
	case types.Welcome:
		t.cwd = b.Cwd
	default:
		return false
	}
	return true
}

func (t *tracker) agents() []string {
	names := make([]string, 0, len(t.states))
	for n := range t.states {
		names = append(names, n)
	}
	sort.Strings(names)
	return names
}

// rate formats tokens/s x1000 as "12.3".
func milli(v int64) string {
	return strconv.FormatInt(v/1000, 10) + "." + strconv.FormatInt(v%1000/100, 10)
}

func kilo(v int64) string {
	if v < 1000 {
		return strconv.FormatInt(v, 10)
	}
	return strconv.FormatInt(v/1000, 10) + "." + strconv.FormatInt(v%1000/100, 10) + "k"
}

func (t *tracker) status() string {
	var b strings.Builder
	b.WriteString(" sting " + t.session)
	b.WriteString(" │ " + t.model)
	var parts []string
	total := 0
	for _, n := range t.agents() {
		parts = append(parts, n+":"+string(t.states[n]))
		total += t.changes[n]
	}
	if len(parts) > 0 {
		b.WriteString(" │ " + strings.Join(parts, " "))
	}
	r := t.rate
	if r.TotalIn > 0 || r.TotalOut > 0 || r.ActiveCalls > 0 {
		b.WriteString(" │ " + milli(r.OutMilliPS) + " tok/s out, " + milli(r.InMilliPS) + " in │ Σ " + kilo(r.TotalIn) + " in " + kilo(r.TotalOut) + " out")
	}
	b.WriteString(" │ Δ " + strconv.Itoa(total) + " change")
	if total != 1 {
		b.WriteString("s")
	}
	if t.cwd != "" {
		b.WriteString(" │ " + filepath.Base(t.cwd))
	}
	return b.String()
}
