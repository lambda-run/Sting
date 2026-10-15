package agent

import (
	"context"
	"fmt"
	"strings"
	"unicode/utf8"

	"github.com/lambda-run/Sting/judge"
	"github.com/lambda-run/Sting/types"
)

// verdict evaluates a completion claim: the mechanical scan, then, with a
// judge model, the specification checks (when enabled) and the rubric
// call. Empty fields of req default to the default rubric, the run's task
// and the evidence built from the run, the claim, the changes and the
// check results; an Evidence given in req is used as is and no checks
// run. cache (nil = no caching) keeps the verifier's checks across done
// calls of one task. A judge without a model uses the run's model.
func (a *agent) verdict(ctx context.Context, cache *checkCache, r *run, ws *workspace, args doneArgs, changes []types.Change, files judge.Files, req types.JudgeRequest) (types.Verdict, []judge.CheckResult, error) {
	if a.judge == nil {
		return judge.Mechanical(files.Added), nil, nil
	}
	j := *a.judge
	if j.Model == "" {
		j.Model = r.model
	}
	if j.Model == "" {
		j.Model = a.cfg.Model
	}
	if len(req.Rubric.Criteria) == 0 {
		req.Rubric = judge.DefaultRubric()
	}
	if req.Task == "" {
		req.Task = strings.Join(r.task, "\n\n")
	}
	var results []judge.CheckResult
	if req.Evidence == "" {
		section := ""
		// A mechanical failure ends the evaluation without any model call,
		// so the checks would be wasted.
		if a.cfg.SpecChecks && len(judge.Scan(files.Added)) == 0 {
			var unavailable string
			var err error
			results, unavailable, err = a.specChecks(ctx, &j, cache, ws, req.Task, files)
			if err != nil {
				return types.Verdict{}, nil, err
			}
			section = judge.RenderChecks(results, unavailable)
		}
		req.Evidence = evidence(r, args, changes, files, section)
	}
	v, err := j.Evaluate(ctx, req, files.Added)
	return v, results, err
}

// Evidence bounds (bytes). With the judge.Files caps (diff 32 KiB, file
// contents 128 KiB) a bundle stays under about 230 KiB.
const (
	evidenceClaim      = 8 << 10  // each of done.summary and done.evidence
	evidencePostEdit   = 16 << 10 // commands after the last edit
	evidenceCommand    = 2 << 10  // one command's output
	evidenceTranscript = 24 << 10 // the whole transcript
	evidenceEntry      = 2 << 10  // one transcript entry's output
	evidenceChanges    = 200      // change-list entries
)

// evidence renders what the judge may see, most decisive first: the
// claim, the specification-check section (checks: rendered by
// judge.RenderChecks, may be empty), the commands run after the last file
// edit with their exit statuses, the change list, the diff, the full
// post-change content of the changed text files, and the transcript of
// tool calls. Where a section is over budget the newest entries are kept
// and the cut is marked.
func evidence(r *run, d doneArgs, changes []types.Change, files judge.Files, checks string) string {
	var b strings.Builder
	fmt.Fprintf(&b, "## Completion claim (done)\n\nsummary:\n%s\n\nevidence:\n%s\n\n", clip(d.Summary, evidenceClaim), clip(d.Evidence, evidenceClaim))
	b.WriteString(checks)

	lastEdit := 0
	for _, e := range r.log {
		if (e.name == toolWrite || e.name == toolEdit) && e.status == types.ToolOK {
			lastEdit = e.seq
		}
	}
	if lastEdit == 0 {
		b.WriteString("## Commands run after the last file edit, with exit status (no write/edit tool call succeeded: every command)\n\n")
	} else {
		fmt.Fprintf(&b, "## Commands run after the last file edit (#%d), with exit status\n\n", lastEdit)
	}
	b.WriteString("Files changed through bash are not tracked separately; the transcript has the full order.\n\n")
	commands := 0
	for _, e := range r.log {
		if e.name == toolBash && e.seq > lastEdit && e.status != types.ToolDenied {
			commands++
		}
	}
	var cmds []string // newest first, only entries that will be shown
	size := 0
	for i := len(r.log) - 1; i >= 0; i-- {
		e := r.log[i]
		if e.name != toolBash || e.seq <= lastEdit || e.status == types.ToolDenied {
			continue
		}
		status := fmt.Sprintf("exit %d", e.exit)
		if e.exit < 0 {
			status = "did not complete (" + string(e.status) + ")"
		}
		text := fmt.Sprintf("#%d $ %s -> %s\n%s\n\n", e.seq, clip(e.cmd, 1024), status, clip(e.output, evidenceCommand))
		if size+len(text) > evidencePostEdit {
			break
		}
		size += len(text)
		cmds = append(cmds, text)
	}
	if commands == 0 {
		b.WriteString("(none)\n\n")
	}
	writeNewest(&b, cmds, commands-len(cmds), "commands")

	fmt.Fprintf(&b, "## Changes in the project (%d)\n\n", len(changes))
	for i, c := range changes {
		if i == evidenceChanges {
			fmt.Fprintf(&b, "… %d more\n", len(changes)-i)
			break
		}
		fmt.Fprintf(&b, "%s %s", c.Op, c.Path)
		if c.Size > 0 {
			fmt.Fprintf(&b, " (%d bytes)", c.Size)
		}
		b.WriteByte('\n')
	}

	b.WriteString("\n## Diff of changed text files (unified, 3 lines of context)\n\n")
	if files.Diff == "" {
		b.WriteString("(no text file changed)\n")
	}
	b.WriteString(files.Diff)
	b.WriteString("\n## Post-change content of changed text files (line-numbered)\n\n")
	if files.Contents == "" {
		b.WriteString("(no text file changed)\n")
	}
	b.WriteString(files.Contents)

	b.WriteString("\n## Transcript of tool calls, in order (#n numbering; later entries happened later)\n\n")
	var entries []string // newest first
	size = 0
	for i := len(r.log) - 1; i >= 0; i-- {
		e := r.log[i]
		var out string
		if e.name == toolDone && e.status != types.ToolDenied {
			// Earlier claims: only the fact of rejection, not the previous
			// judge's reasoning, so this evaluation stays independent.
			out = "(earlier claim, rejected)"
		} else {
			out = clip(e.output, evidenceEntry)
		}
		text := fmt.Sprintf("#%d %s %s -> %s\n%s\n\n", e.seq, e.name, clip(e.args, 1024), e.status, out)
		if size+len(text) > evidenceTranscript {
			break
		}
		size += len(text)
		entries = append(entries, text)
	}
	writeNewest(&b, entries, len(r.log)-len(entries), "entries")
	return b.String()
}

// writeNewest writes the selected newest-first entries in transcript
// order, preceded by a marker counting the omitted older ones. Selection
// stops at the first entry that does not fit; older smaller entries must
// not be substituted for it.
func writeNewest(b *strings.Builder, entries []string, omitted int, what string) {
	if omitted > 0 {
		fmt.Fprintf(b, "[%d older %s omitted for length]\n\n", omitted, what)
	}
	for i := len(entries) - 1; i >= 0; i-- {
		b.WriteString(entries[i])
	}
}

// clip keeps the head and tail of s within n bytes, cutting on UTF-8
// rune boundaries.
func clip(s string, n int) string {
	if len(s) <= n {
		return s
	}
	head, tail := n/2, len(s)-n/2
	for head > 0 && !utf8.RuneStart(s[head]) {
		head--
	}
	for tail < len(s) && !utf8.RuneStart(s[tail]) {
		tail++
	}
	return s[:head] + fmt.Sprintf("\n[… %d bytes elided …]\n", tail-head) + s[tail:]
}
