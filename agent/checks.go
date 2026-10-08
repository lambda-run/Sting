package agent

import (
	"context"
	"crypto/sha256"
	"errors"
	"fmt"
	"io/fs"
	"maps"
	"sort"
	"strings"
	"time"

	"github.com/lambda-run/Sting/judge"
	"github.com/lambda-run/Sting/sandbox"
	"github.com/lambda-run/Sting/shell"
)

// Specification-check runner bounds: each check gets checkTimeout and its
// stdout is capped at checkOutputCap; all checks of one verdict share
// checksBudget.
var (
	checkTimeout   = 20 * time.Second
	checksBudget   = 120 * time.Second
	checkOutputCap = 4 << 10
	checkStderrCap = 1 << 10
)

// checkStderr is where a check's stderr goes: the throwaway sandbox's
// private /tmp, never the project.
const checkStderr = "/tmp/.sting-check.stderr"

// checkCache keeps a task's checks while the verifier's input is
// unchanged, so repeated done calls are measured against the same checks
// and the verifier is not paid for again.
type checkCache struct {
	key    string
	checks []judge.Check
	bad    []judge.CheckResult
}

// specChecks writes (or reuses) the verifier's checks and runs them
// against the agent's current result. unavailable explains why none ran.
func (a *agent) specChecks(ctx context.Context, cache *checkCache, ws *workspace, task string, files judge.Files) ([]judge.CheckResult, string, error) {
	err := sandbox.Supported()
	if err != nil {
		return nil, "a throwaway sandbox cannot be created on this host: " + err.Error(), nil
	}
	key := judge.VerifierPrompt(task, ws.dir, files)
	var checks []judge.Check
	var bad []judge.CheckResult
	if cache != nil && cache.key == key {
		checks, bad = cache.checks, cache.bad
	} else {
		checks, bad, err = a.judge.SpecChecks(ctx, task, ws.dir, files)
		if err != nil {
			return nil, "", err
		}
		if cache != nil {
			*cache = checkCache{key: key, checks: checks, bad: bad}
		}
	}
	return append(ws.runChecks(ctx, checks), bad...), "", nil
}

// runChecks runs every check in a fresh pipe shell inside a throwaway
// sandbox (no network) that shows the project as the agent left it. A
// check that changes project files is marked invalid and the throwaway
// is rebuilt, so later checks never see its writes; the agent's own
// sandbox is never touched.
func (w *workspace) runChecks(ctx context.Context, checks []judge.Check) []judge.CheckResult {
	results := make([]judge.CheckResult, len(checks))
	for i, c := range checks {
		results[i] = judge.CheckResult{Check: c, Status: judge.CheckNotRun, Exit: -1}
	}
	if len(checks) == 0 {
		return results
	}
	ctx, cancel := context.WithTimeout(ctx, checksBudget)
	defer cancel()
	tb, base, err := w.throwaway()
	if err != nil {
		for i := range results {
			results[i].Note = "throwaway sandbox: " + err.Error()
		}
		return results
	}
	defer func() { tb.Close() }()
	for i := range results {
		if ctx.Err() != nil {
			results[i].Note = fmt.Sprintf("the %s budget for all checks was used up", checksBudget)
			continue
		}
		w.runCheck(ctx, tb, &results[i])
		after, err := snapshot(tb)
		if err == nil && maps.Equal(after, base) {
			continue
		}
		results[i].Status = judge.CheckInvalid
		results[i].Note = "the check changed project files (" + changedPaths(base, after, err) + "); its result is discarded"
		tb.Close()
		tb, base, err = w.throwaway()
		if err != nil {
			for j := i + 1; j < len(results); j++ {
				results[j].Note = "throwaway sandbox: " + err.Error()
			}
			return results
		}
	}
	return results
}

// throwaway creates a sandbox over the project and replays the agent's
// changes into it; it returns the sandbox and a snapshot of its changes.
func (w *workspace) throwaway() (*sandbox.Sandbox, map[string]string, error) {
	tb, err := sandbox.New(w.dir, sandbox.Options{NoNet: true})
	if err != nil {
		return nil, nil, err
	}
	if w.sb != nil {
		dest, err := tb.Path(".")
		if err == nil {
			_, err = w.sb.Apply(nil, dest)
		}
		if err != nil {
			tb.Close()
			return nil, nil, err
		}
	}
	base, err := snapshot(tb)
	if err != nil {
		tb.Close()
		return nil, nil, err
	}
	return tb, base, nil
}

// snapshot fingerprints a sandbox's changes: op, size and, for regular
// files, a content hash per path.
func snapshot(sb *sandbox.Sandbox) (map[string]string, error) {
	changes, err := sb.Diff()
	if err != nil {
		return nil, err
	}
	root, err := sb.Root()
	if err != nil {
		return nil, err
	}
	snap := make(map[string]string, len(changes))
	for _, c := range changes {
		v := fmt.Sprintf("%s %d", c.Op, c.Size)
		data, err := regular(root, c.Path)
		if err != nil && !errors.Is(err, fs.ErrNotExist) {
			return nil, err
		}
		if data != nil {
			v += fmt.Sprintf(" %x", sha256.Sum256(data))
		}
		snap[c.Path] = v
	}
	return snap, nil
}

func changedPaths(before, after map[string]string, err error) string {
	if err != nil {
		return "could not list changes: " + err.Error()
	}
	var paths []string
	for p, v := range after {
		if before[p] != v {
			paths = append(paths, p)
		}
	}
	for p := range before {
		_, ok := after[p]
		if !ok {
			paths = append(paths, p)
		}
	}
	sort.Strings(paths)
	if len(paths) > 5 {
		paths = append(paths[:5], fmt.Sprintf("… %d more", len(paths)-5))
	}
	return strings.Join(paths, ", ")
}

// runCheck runs one check in a fresh pipe shell and records the result.
func (w *workspace) runCheck(ctx context.Context, tb *sandbox.Sandbox, r *judge.CheckResult) {
	sh, err := shell.Start(shell.Options{Spawner: tb, Dir: w.dir, NoUserRC: true, Env: append(agentEnv(), "PYTHONDONTWRITEBYTECODE=1")})
	if err != nil {
		r.Note = "check shell: " + err.Error()
		return
	}
	defer sh.Close()
	cctx, cancel := context.WithTimeout(ctx, checkTimeout)
	defer cancel()
	// A subshell, so `exit` ends the check rather than the shell; the
	// newline ends a trailing comment in the command; stderr goes to a
	// file so stdout can be compared on its own.
	res, err := sh.Exec(cctx, "( "+r.Command+"\n) 2>"+checkStderr, checkOutputCap)
	r.Stdout = string(res.Output)
	switch {
	case res.Cancelled && ctx.Err() != nil:
		r.Note = fmt.Sprintf("stopped: the %s budget for all checks was used up", checksBudget)
		return
	case res.Cancelled:
		r.Status, r.Note = judge.CheckFail, fmt.Sprintf("timed out after %s", checkTimeout)
		return
	case err != nil:
		r.Note = "check shell: " + err.Error()
		return
	}
	r.Exit = res.State.Status
	r.Status, r.Note = judge.Compare(r.Check, r.Exit, r.Stdout, res.Truncated)
	ectx, ecancel := context.WithTimeout(ctx, 5*time.Second)
	defer ecancel()
	er, err := sh.Exec(ectx, fmt.Sprintf("head -c %d %s", checkStderrCap, checkStderr), checkStderrCap+256)
	if err == nil && !er.Cancelled {
		r.Stderr = string(er.Output)
	}
}
