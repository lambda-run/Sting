package ui

import (
	"strings"
	"testing"

	"github.com/lambda-run/Sting/term"
	"github.com/lambda-run/Sting/types"
)

// statusRow renders the tracker's status line on a rows x cols screen
// through the real screen code and returns the emulator's status row and
// whether its last column was written.
func statusRow(t *testing.T, tr *tracker, rows, cols int) (string, bool) {
	t.Helper()
	v := newVT(t, rows, cols, termWidth)
	w := term.NewWriter(v)
	scr := newScreen(w, rows, cols, term.NewEditor(nil), func() (string, string) { return "", "p $ " })
	scr.status = tr.segments()
	scr.begin()
	scr.settle()
	w.Flush()
	return strings.TrimRight(v.rowText(rows-1), " "), v.grid[rows-1][cols-1] != ""
}

func busyTracker() *tracker {
	tr := newTracker("s1", "anthropic/claude-test", "/home/x/proj")
	ev := func(b types.Body) { tr.observe(types.New(types.Address{Actor: "x"}, types.Address{}, "", b)) }
	for name, st := range map[string]types.AgentStatus{"main": types.AgentThinking, "a1": types.AgentTool, "a2": types.AgentJudging, "a3": types.AgentDone, "a4": types.AgentFailed, "a5": types.AgentIdle} {
		ev(types.AgentState{Agent: name, State: st})
	}
	ev(types.Changes{Agent: "main", Entries: []types.Change{{Path: "a.go", Op: types.ChangeModify}, {Path: "b.go", Op: types.ChangeAdd}, {Path: "x.pyc", Op: types.ChangeAdd, Ignored: true}}})
	ev(types.TokenRate{OutMilliPS: 42500, InMilliPS: 1000, TotalIn: 12345, TotalOut: 678, ActiveCalls: 2})
	return tr
}

// The status row as a terminal shows it: whole segments in display order,
// dropped in the spec's order (cwd, model, Σ, rate, Δ, agents) until the
// line fits in cols-1 cells, "…" only for a single segment that still
// does not fit, the last column never written.
func TestStatusRowFitsWidth(t *testing.T) {
	const agents = "a1:tool a2:judging a3:done a4:failed a5:idle main:thinking"
	full := " sting s1 │ anthropic/claude-test │ " + agents + " │ 42.5 tok/s out, 1.0 in │ Σ 12.3k in 678 out │ Δ 2 changes │ proj"
	for _, c := range []struct {
		cols int
		want string
	}{
		{200, full},
		{162, full},
		{161, " sting s1 │ anthropic/claude-test │ " + agents + " │ 42.5 tok/s out, 1.0 in │ Σ 12.3k in 678 out │ Δ 2 changes"},
		{110, " sting s1 │ " + agents + " │ 42.5 tok/s out, 1.0 in │ Δ 2 changes"}, // exactly 109 cells
		{109, " sting s1 │ " + agents + " │ Δ 2 changes"},
		{80, " sting s1 │ " + agents},
		{40, " sting s1"},
		{8, " sting…"},
	} {
		got, last := statusRow(t, busyTracker(), 10, c.cols)
		if got != c.want || last {
			t.Errorf("cols %d: status %q (last column written: %v), want %q", c.cols, got, last, c.want)
		}
	}
	if term.StringWidth(full) != 161 {
		t.Fatalf("test assumes the full line is 161 cells, it is %d", term.StringWidth(full))
	}
}

// The burn rate is shown only while the latest sample has active calls.
func TestStatusRowRateOnlyWhileActive(t *testing.T) {
	tr := busyTracker()
	got, _ := statusRow(t, tr, 10, 200)
	if !strings.Contains(got, "42.5 tok/s out") {
		t.Fatalf("active: %q", got)
	}
	tr.observe(types.New(types.Address{Actor: "tokens"}, types.Address{}, "", types.TokenRate{OutMilliPS: 1242100, TotalIn: 20000, TotalOut: 900}))
	got, _ = statusRow(t, tr, 10, 200)
	if strings.Contains(got, "tok/s") || !strings.Contains(got, "│ Σ 20.0k in 900 out │") {
		t.Fatalf("after the last call: %q", got)
	}
}

// session.state sets the model and cwd shown by an attached terminal.
func TestStatusRowFromSessionState(t *testing.T) {
	tr := newTracker("default", "", "")
	got, _ := statusRow(t, tr, 10, 110)
	if got != " sting default │ Δ 0 changes" {
		t.Fatalf("before session.state: %q", got)
	}
	tr.observe(types.New(types.Address{Actor: "ui"}, types.Address{}, "", types.SessionState{Model: "openai/gpt-5.5", Cwd: "/srv/app", Path: "/bin"}))
	got, _ = statusRow(t, tr, 10, 110)
	if got != " sting default │ openai/gpt-5.5 │ Δ 0 changes │ app" {
		t.Fatalf("after session.state: %q", got)
	}
}
