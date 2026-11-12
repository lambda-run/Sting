package agent

import (
	"context"
	"crypto/sha256"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"maps"
	"os"
	"sort"
	"strings"
	"sync"
	"time"

	"github.com/lambda-run/Sting/judge"
	"github.com/lambda-run/Sting/sandbox"
	"github.com/lambda-run/Sting/shell"
)

// Specification-check runner bounds: each run of a check gets
// checkTimeout and its stdout is capped at checkOutputCap; all runs on one
// tree share checksBudget (the pre-change and post-change trees each have
// their own budget and run concurrently).
var (
	checkTimeout   = 20 * time.Second
	checksBudget   = 120 * time.Second
	checkOutputCap = 4 << 10
	checkStderrCap = 1 << 10
)

// checkStderr is where a check's stderr goes: the throwaway sandbox's
// private /tmp, never the project.
const checkStderr = "/tmp/.sting-check.stderr"

// checkCache keeps a task's checks, and their runs on the pre-change tree,
// while the verifier's input is unchanged, so repeated done calls are
// measured against the same checks and neither the verifier nor the
// pre-change runs are paid for again.
type checkCache struct {
	key    string
	checks []judge.Check
	bad    []judge.CheckResult
	pre    []judge.Run // nil until the pre-change runs completed
}

// specChecks writes (or reuses) j's verifier checks and runs each on the
// pre-change and the post-change tree. unavailable explains why none ran.
func (a *agent) specChecks(ctx context.Context, j *judge.Judge, cache *checkCache, ws *workspace, task string, files judge.Files) ([]judge.CheckResult, string, error) {
	err := sandbox.Supported()
	if err != nil {
		return nil, "a throwaway sandbox cannot be created on this host: " + err.Error(), nil
	}
	key := judge.VerifierPrompt(task, ws.dir, files)
	var c checkCache
	if cache != nil && cache.key == key {
		c = *cache
	} else {
		c.key = key
		c.checks, c.bad, err = j.SpecChecks(ctx, task, ws.dir, files)
		if err != nil {
			return nil, "", err
		}
	}
	pre := c.pre
	var wg sync.WaitGroup
	if pre == nil {
		wg.Add(1)
		go func() {
			defer wg.Done()
			pre = ws.runChecks(ctx, c.checks, true)
		}()
	}
	post := ws.runChecks(ctx, c.checks, false)
	wg.Wait()
	if cache != nil {
		c.pre = pre
		if ctx.Err() != nil {
			c.pre = nil // interrupted: run them again next time
		}
		*cache = c
	}
	results := make([]judge.CheckResult, 0, len(c.checks)+len(c.bad))
	for i, ch := range c.checks {
		results = append(results, judge.CheckResult{Check: ch, Pre: pre[i], Post: post[i], Class: judge.Classify(pre[i], post[i])})
	}
	return append(results, c.bad...), "", nil
}

// runChecks runs every check in a fresh pipe shell inside a throwaway
// sandbox (no network) showing the project before the agent's change
// (pre) or as the agent left it. A check that changes project files is
// marked invalid and the throwaway is rebuilt, so later checks never see
// its writes; the agent's own sandbox is never touched.
func (w *workspace) runChecks(ctx context.Context, checks []judge.Check, pre bool) []judge.Run {
	runs := make([]judge.Run, len(checks))
	for i := range runs {
		runs[i] = judge.Run{Status: judge.CheckNotRun, Exit: -1}
	}
	if len(checks) == 0 {
		return runs
	}
	ctx, cancel := context.WithTimeout(ctx, checksBudget)
	defer cancel()
	tb, base, err := w.throwaway(pre)
	if err != nil {
		for i := range runs {
			runs[i].Note = "throwaway sandbox: " + err.Error()
		}
		return runs
	}
	defer func() {
		if tb != nil {
			tb.Close()
		}
	}()
	for i, c := range checks {
		if ctx.Err() != nil {
			runs[i].Note = fmt.Sprintf("the %s budget for all checks was used up", checksBudget)
			continue
		}
		runs[i] = w.runCheck(ctx, tb, c)
		after, err := snapshot(tb)
		if err == nil && maps.Equal(after, base) {
			continue
		}
		runs[i] = judge.Run{Status: judge.CheckInvalid, Exit: -1, Note: "the check changed project files (" + changedPaths(base, after, err) + "); its result is discarded"}
		tb.Close()
		tb, base, err = w.throwaway(pre)
		if err != nil {
			for j := i + 1; j < len(runs); j++ {
				runs[j].Note = "throwaway sandbox: " + err.Error()
			}
			return runs
		}
	}
	return runs
}

// throwaway creates a sandbox over the project showing it before the
// agent's change (pre) or after it, and returns it with a snapshot of its
// changes. With the agent's own sandbox, the pre-change tree is the lower
// layer itself and the post-change tree has the agent's changes applied.
// Without one, the project directory already holds the agent's work: the
// pre-change tree restores the original content of the files the file
// tools changed (changes made through bash cannot be undone).
func (w *workspace) throwaway(pre bool) (*sandbox.Sandbox, map[string]string, error) {
	var tb *sandbox.Sandbox
	var err error
	if w.rt != nil {
		tb, err = w.rt.Judge(w.dir, w.sb, !pre)
	} else {
		tb, err = sandbox.New(w.dir, sandbox.Options{NoNet: true})
	}
	if err != nil {
		return nil, nil, err
	}
	switch {
	case w.sb != nil && !pre:
		err = applyRootChanges(w.sb, tb)
	case w.sb == nil && pre:
		err = w.restoreOriginals(tb)
	}
	if err != nil {
		tb.Close()
		return nil, nil, err
	}
	base, err := snapshot(tb)
	if err != nil {
		tb.Close()
		return nil, nil, err
	}
	return tb, base, nil
}

// applyRootChanges copies the agent sandbox's post-change tree into tb's
// workspace: the agent's upper layer becomes the throwaway's, so the judge
// sees the project exactly as the agent left it.
func applyRootChanges(sb, tb *sandbox.Sandbox) error {
	root, err := tb.Root()
	if err != nil {
		return err
	}
	return sb.RootChanges(func(e sandbox.RootEntry, open func() (*os.File, error)) error {
		switch e.Type {
		case 'f':
			f, oerr := open()
			if oerr != nil {
				return oerr
			}
			data, rerr := io.ReadAll(f)
			f.Close()
			os.Remove(f.Name())
			if rerr != nil {
				return rerr
			}
			return root.WriteFile(e.Path, data, fs.FileMode(e.Mode))
		case 'd':
			return root.MkdirAll(e.Path, fs.FileMode(e.Mode))
		case 'l':
			return root.Symlink(e.Target, e.Path)
		case 'w':
			return root.Remove(e.Path)
		case 'o':
			return nil // opaque dirs need no staging on a fresh sandbox
		}
		return nil
	})
}

// restoreOriginals writes the remembered original content of every file
// the file tools changed into tb (removing files they created).
func (w *workspace) restoreOriginals(tb *sandbox.Sandbox) error {
	root, err := tb.Root()
	if err != nil {
		return err
	}
	w.mu.Lock()
	defer w.mu.Unlock()
	for p, orig := range w.touched {
		if orig == nil {
			err = root.Remove(p)
			if errors.Is(err, fs.ErrNotExist) {
				err = nil
			}
		} else {
			err = root.WriteFile(p, orig, 0o644)
		}
		if err != nil {
			return fmt.Errorf("restore %s: %w", p, err)
		}
	}
	return nil
}

// snapshot fingerprints a sandbox's changes: op, size and, for regular
// files, a content hash per path. Ignored changes (tool caches a check may
// leave behind) are not project files and are left out.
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
		if c.Ignored {
			continue
		}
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

// runCheck runs one check in a fresh pipe shell and returns the run.
func (w *workspace) runCheck(ctx context.Context, tb *sandbox.Sandbox, c judge.Check) judge.Run {
	r := judge.Run{Status: judge.CheckNotRun, Exit: -1}
	opts := ShellOptions(tb)
	opts.Dir = w.dir
	opts.Env = append(opts.Env, "PYTHONDONTWRITEBYTECODE=1")
	sh, err := shell.Start(opts)
	if err != nil {
		r.Note = "check shell: " + err.Error()
		return r
	}
	defer sh.Close()
	cctx, cancel := context.WithTimeout(ctx, checkTimeout)
	defer cancel()
	// A subshell, so `exit` ends the check rather than the shell; the
	// newline ends a trailing comment in the command; stderr goes to a
	// file so stdout can be compared on its own.
	res, err := sh.Exec(cctx, "( "+c.Command+"\n) 2>"+checkStderr, checkOutputCap)
	r.Stdout = string(res.Output)
	switch {
	case res.Cancelled && ctx.Err() != nil:
		r.Note = fmt.Sprintf("stopped: the %s budget for all checks was used up", checksBudget)
		return r
	case res.Cancelled:
		r.Status, r.Note = judge.CheckFail, fmt.Sprintf("timed out after %s", checkTimeout)
		return r
	case err != nil:
		r.Note = "check shell: " + err.Error()
		return r
	}
	r.Exit = res.State.Status
	r.Status, r.Note = judge.Compare(c, r.Exit, r.Stdout, res.Truncated)
	ectx, ecancel := context.WithTimeout(ctx, 5*time.Second)
	defer ecancel()
	er, err := sh.Exec(ectx, fmt.Sprintf("head -c %d %s", checkStderrCap, checkStderr), checkStderrCap+256)
	if err == nil && !er.Cancelled {
		r.Stderr = string(er.Output)
	}
	return r
}
