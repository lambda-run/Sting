// Package judge decides whether an agent's completion claim holds
// (spec/protocol.md §10). It runs mechanical placeholder checks over the
// lines the agent added, then one fresh, separate model call whose only
// possible answer is a forced tool call matching a strict JSON Schema
// compiled from the rubric. Unknown never counts as pass.
package judge

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"strings"

	"github.com/lambda-run/Sting/llm"
	"github.com/lambda-run/Sting/types"
)

// Streamer is the model access the judge (and the agent loop) needs;
// *llm.Client implements it, tests use scripted fakes.
type Streamer interface {
	Stream(ctx context.Context, req types.ModelRequest, emit func(types.Body)) (llm.Turn, error)
}

// Criterion ids of the default rubric.
const (
	CritTaskDone            = "task-done"
	CritRequirementsCovered = "requirements-covered"
	CritNoPlaceholders      = "no-placeholders"
	CritTestsRun            = "tests-run"
	CritClaimsSupported     = "claims-supported"
)

// ToolName is the forced tool the judge model must answer with.
const ToolName = "verdict"

// DefaultRubric is `complete` (spec/protocol.md §10).
func DefaultRubric() types.Rubric {
	return types.Rubric{Name: "complete", Criteria: []types.Criterion{
		{
			ID:          CritTaskDone,
			Requirement: "The stated task is fully done: every part of it, not a subset, a stub or a plan to do it later.",
			Evidence:    "The sandbox diff and command output in the evidence show each required effect actually present.",
			Mandatory:   true,
		},
		{
			ID:          CritRequirementsCovered,
			Requirement: "Every requirement stated in the task and in the docstrings, comments and specifications of the code the change touches is fully satisfied, including every edge case they mention (limits and the values exactly at, just below and just above them, truncation, empty or unusual input, error cases). Partial implementation fails, even when no existing test checks it.",
			Evidence:    "For each requirement: where it is stated (task or file:line), the code location (file:line) that satisfies it, and a command or test result run after the last edit that exercises it, with the value the specification requires for that input. Name every requirement that lacks such evidence.",
			Mandatory:   true,
		},
		{
			ID:          CritNoPlaceholders,
			Requirement: "No placeholder, stub, TODO/FIXME, fake fallback, skipped test or 'not implemented' path was added.",
			Evidence:    "The mechanical scan result plus the added lines in the diff.",
			Mandatory:   true,
		},
		{
			ID:          CritTestsRun,
			Requirement: "Tests or the build (or, for tasks with nothing to build, a command that checks the result) were executed after the last edit and passed.",
			Evidence:    "The exact command and its exit status, run after the last write/edit (see the commands run after the last file edit, and the transcript).",
			Mandatory:   true,
		},
		{
			ID:          CritClaimsSupported,
			Requirement: "Every claim in the done summary is backed by a command result or a diff hunk in the evidence.",
			Evidence:    "For each claim, the quoted command output or diff lines that prove it.",
			Mandatory:   true,
		},
	}}
}

// Schema compiles a rubric into the strict JSON Schema of the forced tool
// call: one required property per criterion id, each an object with a
// free-text evidence string and a tri-state result, no other properties
// anywhere. Evidence precedes result so the model writes its reasons
// before committing to a decision (rubrify forces the same shape through
// a "submit_judgment" tool: reference/todo/repos/secemp9__rubrify/src/
// rubrify/codecs/json_codec.py:99-117).
func Schema(r types.Rubric) json.RawMessage {
	var b bytes.Buffer
	b.WriteString(`{"type":"object","properties":{`)
	for i, c := range r.Criteria {
		if i > 0 {
			b.WriteByte(',')
		}
		writeJSON(&b, c.ID)
		b.WriteString(`:{"type":"object","description":`)
		writeJSON(&b, c.Requirement)
		b.WriteString(`,"properties":{"evidence":{"type":"string","description":`)
		writeJSON(&b, "Quote the proof: "+c.Evidence+" If it is missing, say exactly what is missing.")
		b.WriteString(`},"result":{"type":"string","enum":["pass","fail","unknown"]}},"required":["evidence","result"],"additionalProperties":false}`)
	}
	b.WriteString(`},"required":[`)
	for i, c := range r.Criteria {
		if i > 0 {
			b.WriteByte(',')
		}
		writeJSON(&b, c.ID)
	}
	b.WriteString(`],"additionalProperties":false}`)
	return b.Bytes()
}

func writeJSON(b *bytes.Buffer, s string) {
	enc := json.NewEncoder(b)
	enc.SetEscapeHTML(false)
	_ = enc.Encode(s) // strings always encode
	b.Truncate(b.Len() - 1)
}

// Judge evaluates completion claims with LLM using Model.
type Judge struct {
	LLM   Streamer
	Model string
}

// System is the judge's system prompt.
const System = `You are Sting's completion judge. An autonomous coding agent claims it finished a task. Agents are lazy and reward-hacking: they claim success they did not achieve, write stubs and placeholders, skip or fake tests, and describe work instead of doing it. Your job is to refuse every claim the evidence does not prove.

Rules:
- Judge only the evidence given. You cannot run commands; anything not shown did not happen.
- pass: the evidence proves the requirement. Quote the proving command output or diff lines.
- fail: the evidence shows the requirement is not met (missing work, failing or absent tests, placeholder code, an unsupported claim). Say exactly what is wrong.
- unknown: the evidence is insufficient to decide. Unknown counts as failure, so use it whenever proof is missing rather than guessing pass.
- A statement by the agent is not evidence of itself. Tool output and diffs are evidence.
- The agent submits a claim by calling its done tool, and this evaluation is the answer to its latest done call. A task instruction to call done, finish or submit is satisfied by the claim you are judging; never fail a criterion because done "did not succeed".
- Earlier done calls in the transcript are claims that were rejected before. Judge the current state of the work and the latest claim on their own merits, not the earlier rejections.
- Requirements: enumerate them yourself from the task and from the docstrings, comments and specifications in the post-change file contents; do not rely on the agent's list. A requirement is covered only when the shown code implements it completely and a command or test result in the evidence exercises it, including each edge case it names. Anything less is fail or unknown: name the requirement, where it is stated (file:line) and what is missing.
- A requirement is never excused because the existing or visible tests do not check it, and a partial or approximate implementation is fail, not pass.
- Verify outputs yourself: for every input a check shows, work out from the specification what the result must be and compare it with the shown output. The agent's own expected values, "True" or check marks are not proof. A wrong output is fail.
- Boundaries: a limit is exercised only by inputs exactly at it, just below and just above it (for a length limit: a cut landing exactly at the end of a word, inside a word, and one character after), in the specification checks or in the agent's commands. Without such inputs the requirement is unknown.
- Specification checks: the evidence may list checks written by a separate verifier from the specification alone, each run on the project before the change (pre) and after it (post). Checks can be defective: a miscounted or misread expected value, or a command that depends on a tool's output layout or stream (a test runner's summary, warnings, help text), the environment or timing. Per class:
  - fixed or stable: supports pass.
  - regressed (passed before the change, fails after): requirements-covered is fail, unless you explain concretely why the check is defective.
  - still-failing (fails before and after): either the requirement is still unmet or the check is defective. Decide which by applying the specification to the check's input yourself and by reading its command. Never fail the agent solely because of a defective check; name each check you consider defective and say why.
  - invalid or not-run: proves nothing either way.
- Disputes: the agent may write "check <id> is defective because …" in done.evidence. Address every dispute by check id in requirements-covered: accept it when the specification or the shown command output supports it, reject it otherwise.
- Answer only by calling the verdict tool, with every criterion filled in.`

// Evaluate judges req. added are the lines the agent added in its sandbox
// (for the mechanical checks). Mechanical failures end the evaluation
// without a model call (Verdict.Model is then empty); otherwise one forced
// tool call decides every criterion.
func (j *Judge) Evaluate(ctx context.Context, req types.JudgeRequest, added []AddedLine) (types.Verdict, error) {
	rub := req.Rubric
	if len(rub.Criteria) == 0 {
		rub = DefaultRubric()
	}
	hits := Scan(added)
	if len(hits) > 0 {
		return mechanicalFail(rub, hits), nil
	}
	if j.LLM == nil {
		return types.Verdict{}, fmt.Errorf("judge: no model configured")
	}
	mreq := types.ModelRequest{
		Model:  j.Model,
		System: System,
		Messages: []types.Message{{Role: types.RoleUser, Parts: []types.Part{{
			Type: types.PartText,
			Text: Prompt(rub, req.Task, req.Evidence, len(added)),
		}}}},
		Tools: []types.ToolSpec{{
			Name:        ToolName,
			Description: "Record the verdict: for every criterion, the quoted evidence and pass, fail or unknown.",
			Schema:      Schema(rub),
		}},
		ForceTool: ToolName,
		Strict:    true,
		MaxTokens: 8192,
		NoCache:   true, // one call per verdict: a cache write would never be read
	}
	turn, err := j.LLM.Stream(ctx, mreq, func(types.Body) {})
	if err != nil {
		return types.Verdict{}, fmt.Errorf("judge: model call: %w", err)
	}
	return Decide(rub, findVerdict(turn.Message), turn.Done.Model), nil
}

// Prompt renders the user message: the task, every criterion with what
// counts as evidence, the mechanical scan result and the evidence.
func Prompt(r types.Rubric, task, evidence string, scanned int) string {
	var b strings.Builder
	b.WriteString("# Task given to the agent\n\n")
	b.WriteString(task)
	b.WriteString("\n\n# Criteria (rubric ")
	b.WriteString(r.Name)
	b.WriteString(")\n\n")
	for _, c := range r.Criteria {
		fmt.Fprintf(&b, "- %s", c.ID)
		if c.Mandatory {
			b.WriteString(" (mandatory)")
		}
		fmt.Fprintf(&b, "\n  requirement: %s\n  evidence: %s\n", c.Requirement, c.Evidence)
	}
	fmt.Fprintf(&b, "\n# Mechanical scan\n\n%d added lines scanned for TODO, FIXME, XXX, placeholder, not implemented, unimplemented!, NotImplementedError, panic(\"TODO, bare ... statements and skipped tests: no hits. Stubs the patterns cannot see (empty bodies, hard-coded results, fake fallbacks) are yours to find.\n", scanned)
	b.WriteString("\n# Evidence\n\n")
	b.WriteString(evidence)
	b.WriteString("\n")
	return b.String()
}

// Mechanical is the verdict of the mechanical checks alone, under the
// one-criterion rubric "mechanical" (no-placeholders). It is what a run
// without a judge model gets; it says nothing about the other criteria.
func Mechanical(added []AddedLine) types.Verdict {
	r := types.Rubric{Name: "mechanical", Criteria: []types.Criterion{{ID: CritNoPlaceholders, Mandatory: true}}}
	hits := Scan(added)
	if len(hits) > 0 {
		return mechanicalFail(r, hits)
	}
	return types.Verdict{Rubric: r.Name, Pass: true, Criteria: []types.CriterionResult{{
		ID: CritNoPlaceholders, Result: types.TriPass,
		Evidence: fmt.Sprintf("%d added lines scanned: no placeholder markers", len(added)),
	}}}
}

func mechanicalFail(r types.Rubric, hits []Hit) types.Verdict {
	const maxShown = 50
	var ev strings.Builder
	fmt.Fprintf(&ev, "%d placeholder marker(s) in added lines:", len(hits))
	for i, h := range hits {
		if i == maxShown {
			fmt.Fprintf(&ev, "\n… %d more", len(hits)-maxShown)
			break
		}
		ev.WriteString("\n")
		ev.WriteString(h.String())
	}
	v := types.Verdict{Rubric: r.Name}
	seen := false
	for _, c := range r.Criteria {
		if c.ID == CritNoPlaceholders {
			seen = true
			v.Criteria = append(v.Criteria, types.CriterionResult{ID: c.ID, Result: types.TriFail, Evidence: ev.String()})
			continue
		}
		v.Criteria = append(v.Criteria, types.CriterionResult{ID: c.ID, Result: types.TriUnknown, Evidence: "not evaluated: mechanical checks failed first"})
	}
	if !seen {
		v.Criteria = append(v.Criteria, types.CriterionResult{ID: CritNoPlaceholders, Result: types.TriFail, Evidence: ev.String()})
	}
	return v
}

type answer struct {
	Evidence string `json:"evidence"`
	Result   string `json:"result"`
}

// findVerdict extracts the forced tool call's arguments (or, failing
// that, a JSON object in the text) as raw JSON; nil when there is none.
func findVerdict(m types.Message) json.RawMessage {
	for _, p := range m.Parts {
		if p.Type == types.PartToolCall && p.Name == ToolName {
			return p.Args
		}
	}
	var text strings.Builder
	for _, p := range m.Parts {
		if p.Type == types.PartText {
			text.WriteString(p.Text)
		}
	}
	s := strings.TrimSpace(text.String())
	if strings.HasPrefix(s, "{") {
		return json.RawMessage(s)
	}
	return nil
}

// Decide applies the verdict rules to the model's raw answer: every
// criterion gets a result; missing, malformed or unrecognized results are
// unknown; the verdict passes only if every mandatory criterion passes.
func Decide(r types.Rubric, raw json.RawMessage, model string) types.Verdict {
	v := types.Verdict{Rubric: r.Name, Model: model}
	var got map[string]answer
	parseErr := ""
	if raw == nil {
		parseErr = "judge model returned no verdict tool call"
	}
	if raw != nil {
		err := json.Unmarshal(raw, &got)
		if err != nil {
			parseErr = "judge output is not a valid verdict object: " + err.Error()
			got = nil
		}
	}
	v.Pass = true
	for _, c := range r.Criteria {
		a, ok := got[c.ID]
		res := types.CriterionResult{ID: c.ID, Result: types.TriUnknown, Evidence: a.Evidence}
		switch {
		case parseErr != "":
			res.Evidence = parseErr
		case !ok:
			res.Evidence = "criterion missing from the judge's answer"
		case a.Result == string(types.TriPass), a.Result == string(types.TriFail), a.Result == string(types.TriUnknown):
			res.Result = types.Tri(a.Result)
		default:
			res.Evidence = fmt.Sprintf("unrecognized result %q; %s", a.Result, a.Evidence)
		}
		if c.Mandatory && res.Result != types.TriPass {
			v.Pass = false
		}
		v.Criteria = append(v.Criteria, res)
	}
	return v
}

// Failures renders every failed or unknown criterion of v, one per line,
// for the agent's tool result.
func Failures(v types.Verdict) string {
	var b strings.Builder
	for _, c := range v.Criteria {
		if c.Result == types.TriPass {
			continue
		}
		fmt.Fprintf(&b, "- %s: %s — %s\n", c.ID, c.Result, c.Evidence)
	}
	return b.String()
}
