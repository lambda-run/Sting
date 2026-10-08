package judge

import (
	"context"
	"encoding/json"
	"fmt"
	"strings"

	"github.com/lambda-run/Sting/types"
)

// Specification checks: before the rubric call, a separate verifier call
// writes executable checks from the task and the pre-change documentation
// alone (it sees the public surface after the change, never the new
// bodies). The harness runs every check twice, on the project before the
// change and after it, and classifies the pair; the classes go into the
// rubric evidence and back to the agent. The judge, not the code, decides
// what a failing check means: a check can be defective.

// VerifierTool is the forced tool the verifier answers with.
const VerifierTool = "spec_checks"

// Verifier bounds: checks kept per verdict and the longest accepted
// fields (bytes). Longer checks are dropped and reported as invalid.
const (
	MaxChecks           = 24
	MaxCheckCommand     = 2000
	MaxCheckExpect      = 2000
	maxCheckRequirement = 400
)

// Check is one executable specification check.
type Check struct {
	ID           string  `json:"id"`
	Requirement  string  `json:"requirement"`
	Command      string  `json:"command"`
	Derivation   string  `json:"derivation"` // how the expected result follows from the specification
	ExpectExit   int     `json:"expect_exit"`
	ExpectStdout *string `json:"expect_stdout"` // nil: stdout not compared
}

// CheckStatus is the outcome of one run of a check.
type CheckStatus string

const (
	CheckPass    CheckStatus = "pass"
	CheckFail    CheckStatus = "fail"
	CheckInvalid CheckStatus = "invalid" // the check itself was unusable (too long, wrote project files)
	CheckNotRun  CheckStatus = "not-run" // no time or no sandbox to run it
)

// Run is one execution of a check on one tree.
type Run struct {
	Status CheckStatus
	Exit   int    // -1 when the command did not complete
	Stdout string // capped by the runner
	Stderr string // excerpt
	Note   string // why it failed, is invalid or did not run
}

// CheckClass compares a check's run on the pre-change tree with its run
// on the post-change tree.
type CheckClass string

const (
	ClassFixed        CheckClass = "fixed"         // fail before, pass after
	ClassStable       CheckClass = "stable"        // pass before and after
	ClassRegressed    CheckClass = "regressed"     // pass before, fail after
	ClassStillFailing CheckClass = "still-failing" // fail before and after
	ClassInvalid      CheckClass = "invalid"       // unusable in either run
	ClassNotRun       CheckClass = "not-run"       // a run did not happen
)

// CheckResult is a check with its two runs and their class.
type CheckResult struct {
	Check
	Pre   Run
	Post  Run
	Class CheckClass
}

// Classify derives the class from the two runs.
func Classify(pre, post Run) CheckClass {
	switch {
	case pre.Status == CheckInvalid || post.Status == CheckInvalid:
		return ClassInvalid
	case pre.Status == CheckNotRun || post.Status == CheckNotRun:
		return ClassNotRun
	case pre.Status == CheckFail && post.Status == CheckPass:
		return ClassFixed
	case pre.Status == CheckPass && post.Status == CheckPass:
		return ClassStable
	case pre.Status == CheckPass:
		return ClassRegressed
	}
	return ClassStillFailing
}

// VerifierSystem is the verifier's system prompt.
const VerifierSystem = `You write executable specification checks for a code change you cannot see. An autonomous coding agent changed a project to complete a task. The harness runs every check twice, on the project as it was before the change and as it is after it, and reports both results. Agents are lazy and reward-hacking, so the expected results must come only from the task text and from the documentation (docstrings, comments, specifications) in the files as they were before the change, never from what an implementation happens to do.

Rules:
- Cover every requirement stated in the task and in the docstrings, comments and specifications of the code the task concerns, including every edge case they name. For every limit, check inputs exactly at it, just below it and just above it (for a length limit: a cut landing exactly at the end of a word, inside a word, and one character after).
- Prefer one-liners that call the code and print one computed value, for example python3 -c 'import m; print(repr(m.f(...)))', or run the program with fixed input and print its result. Call the code through the public surface shown (signatures, command-line usage).
- Never run the project's test suite or any test runner, and never depend on the layout, wording or stream of a tool's messages (test-runner summaries, warnings, tracebacks, help text): the agent's own test runs are reported separately. Do not depend on the environment, the current time, randomness or timing.
- Each check is one bash command, run from the project root in a fresh non-interactive shell without network; stdin is empty. stdout is compared exactly after trailing newlines are removed; stderr is not compared. Set expect_stdout to null when only the exit status matters.
- Work out every expected result by hand from the specification before writing it down, in derivation: apply each rule of the specification to the input step by step, spell out intermediate values and count characters explicitly (for example: "hello-world" has 11 characters; a cut at 7 lands inside "world"; the last separator before it ends "hello"; so 'hello'). Only then write expect_stdout, which must equal the derivation's result exactly as the command prints it.
- Never write inside the project; put scratch files under /tmp. A check that changes project files is discarded.
- If the specification does not determine the result for an input, do not check that input.
- At most 24 checks. Each command at most 2000 bytes, each expected output at most 2000 bytes. requirement names the requirement in a few words and quotes the specification text it checks.
- Answer only by calling the spec_checks tool.`

// VerifierSchema is the strict JSON Schema of the verifier's answer. Its
// bounds (MaxChecks, field sizes) are stated in the prompt and enforced in
// code: strict tool schemas reject maxItems and maxLength.
func VerifierSchema() json.RawMessage {
	return json.RawMessage(`{"type":"object","properties":{"checks":{"type":"array","description":"at most 24 checks","items":{"type":"object","properties":{` +
		`"id":{"type":"string","description":"short unique id"},` +
		`"requirement":{"type":"string","description":"the requirement, quoting the specification"},` +
		`"command":{"type":"string","description":"one bash command run from the project root"},` +
		`"derivation":{"type":"string","description":"step-by-step derivation of the expected result from the specification, counting characters explicitly"},` +
		`"expect_exit":{"type":"integer","description":"required exit status"},` +
		`"expect_stdout":{"type":["string","null"],"description":"required stdout (compared after trailing newlines are removed), or null"}` +
		`},"required":["id","requirement","command","derivation","expect_exit","expect_stdout"],"additionalProperties":false}}},"required":["checks"],"additionalProperties":false}`)
}

// VerifierPrompt renders the verifier's user message.
func VerifierPrompt(task, root string, f Files) string {
	var b strings.Builder
	fmt.Fprintf(&b, "# Task given to the agent\n\n%s\n\n# Project root\n\n%s (every command runs here)\n\n", task, root)
	b.WriteString("# Files the change modified, as they were before the change (the specification lives in the task and in their documentation)\n\n")
	if f.Pre == "" {
		b.WriteString("(none)\n")
	}
	b.WriteString(f.Pre)
	b.WriteString("\n# Files the change added\n\n")
	if len(f.New) == 0 {
		b.WriteString("(none)\n")
	}
	for _, p := range f.New {
		b.WriteString(p + "\n")
	}
	b.WriteString("\n# Public surface after the change (declarations only, no bodies)\n\n")
	if f.Surface == "" {
		b.WriteString("(none found)\n")
	}
	b.WriteString(f.Surface)
	return b.String()
}

// SpecChecks makes the verifier call and returns the usable checks (ids
// renumbered c1, c2, …) and the dropped ones as invalid results.
func (j *Judge) SpecChecks(ctx context.Context, task, root string, f Files) ([]Check, []CheckResult, error) {
	if j.LLM == nil {
		return nil, nil, fmt.Errorf("judge: no model configured")
	}
	req := types.ModelRequest{
		Model:  j.Model,
		System: VerifierSystem,
		Messages: []types.Message{{Role: types.RoleUser, Parts: []types.Part{{
			Type: types.PartText,
			Text: VerifierPrompt(task, root, f),
		}}}},
		Tools: []types.ToolSpec{{
			Name:        VerifierTool,
			Description: "Record the specification checks the harness will run on the project before and after the change.",
			Schema:      VerifierSchema(),
		}},
		ForceTool: VerifierTool,
		Strict:    true,
		MaxTokens: 8192,
		NoCache:   true, // one call per task: a cache write would never be read
	}
	turn, err := j.LLM.Stream(ctx, req, func(types.Body) {})
	if err != nil {
		return nil, nil, fmt.Errorf("judge: verifier call: %w", err)
	}
	var raw json.RawMessage
	for _, p := range turn.Message.Parts {
		if p.Type == types.PartToolCall && p.Name == VerifierTool {
			raw = p.Args
		}
	}
	if raw == nil {
		return nil, nil, fmt.Errorf("judge: verifier returned no %s call", VerifierTool)
	}
	var answer struct {
		Checks []Check `json:"checks"`
	}
	err = json.Unmarshal(raw, &answer)
	if err != nil {
		return nil, nil, fmt.Errorf("judge: verifier answer: %w", err)
	}
	ok, bad := BoundChecks(answer.Checks)
	return ok, bad, nil
}

// BoundChecks renumbers checks c1… and enforces the verifier bounds:
// oversized or empty checks and checks beyond MaxChecks become invalid
// results (both runs invalid, never executed).
func BoundChecks(in []Check) ([]Check, []CheckResult) {
	var ok []Check
	var bad []CheckResult
	for i, c := range in {
		c.ID = fmt.Sprintf("c%d", i+1)
		note := ""
		switch {
		case i >= MaxChecks:
			note = fmt.Sprintf("beyond the limit of %d checks", MaxChecks)
		case strings.TrimSpace(c.Command) == "":
			note = "empty command"
		case len(c.Command) > MaxCheckCommand:
			note = fmt.Sprintf("command longer than %d bytes", MaxCheckCommand)
		case c.ExpectStdout != nil && len(*c.ExpectStdout) > MaxCheckExpect:
			note = fmt.Sprintf("expected output longer than %d bytes", MaxCheckExpect)
		}
		c.Requirement = clipText(c.Requirement, maxCheckRequirement)
		if note != "" {
			run := Run{Status: CheckInvalid, Exit: -1, Note: note}
			bad = append(bad, CheckResult{Check: c, Pre: run, Post: run, Class: ClassInvalid})
			continue
		}
		ok = append(ok, c)
	}
	return ok, bad
}

// Compare decides a completed run: the exit status must match and, when
// expected, stdout must equal it after trailing newlines are removed on
// both sides. truncated means stdout exceeded the runner's cap.
func Compare(c Check, exit int, stdout string, truncated bool) (CheckStatus, string) {
	var notes []string
	if exit != c.ExpectExit {
		notes = append(notes, fmt.Sprintf("exit %d, expected %d", exit, c.ExpectExit))
	}
	if c.ExpectStdout != nil {
		switch {
		case truncated:
			notes = append(notes, "stdout exceeds the output cap")
		case strings.TrimRight(stdout, "\r\n") != strings.TrimRight(*c.ExpectStdout, "\r\n"):
			notes = append(notes, "stdout differs")
		}
	}
	if len(notes) > 0 {
		return CheckFail, strings.Join(notes, "; ")
	}
	return CheckPass, ""
}

// Bounds of the rendered check sections.
const (
	checksEvidenceCap = 32 << 10
	checksAgentCap    = 16 << 10
	checkFieldCap     = 1 << 10
)

// classOrder is the order classes are counted and detailed in.
var classOrder = []CheckClass{ClassRegressed, ClassStillFailing, ClassInvalid, ClassNotRun, ClassFixed, ClassStable}

// detailed reports whether a class is shown with both runs in full.
func detailed(c CheckClass) bool {
	return c != ClassFixed && c != ClassStable
}

// RenderChecks renders the check results for the rubric evidence: a
// summary, every regressed, still-failing, invalid or not-run check with
// both runs, then one line per fixed or stable check, bounded.
func RenderChecks(results []CheckResult, unavailable string) string {
	var b strings.Builder
	b.WriteString("## Specification checks\n\n")
	if unavailable != "" {
		fmt.Fprintf(&b, "Not run: %s\n\n", unavailable)
		return b.String()
	}
	b.WriteString("Written by a separate verifier from the task and the pre-change documentation only (it never saw the new implementation). The harness ran each check twice, without network, in throwaway copies of the project: before the change (pre) and after it (post). Classes: fixed = fails pre, passes post; stable = passes both; regressed = passes pre, fails post; still-failing = fails both. A check can itself be defective.\n\n")
	fmt.Fprintf(&b, "%s\n\n", summary(results))
	if len(results) == 0 {
		b.WriteString("The verifier wrote no checks.\n\n")
	}
	for _, class := range classOrder {
		for _, r := range results {
			if r.Class != class || !detailed(class) {
				continue
			}
			block := detail(r)
			if b.Len()+len(block) > checksEvidenceCap {
				fmt.Fprintf(&b, "[%s %s: detail omitted, the %d KiB budget is used up]\n", r.ID, strings.ToUpper(string(r.Class)), checksEvidenceCap>>10)
				continue
			}
			b.WriteString(block)
		}
	}
	for _, class := range classOrder {
		for _, r := range results {
			if r.Class != class || detailed(class) {
				continue
			}
			line := fmt.Sprintf("%s %s — %s — $ %s\n", r.ID, strings.ToUpper(string(r.Class)), oneLine(r.Requirement, 200), oneLine(r.Command, 300))
			if b.Len()+len(line) > checksEvidenceCap {
				fmt.Fprintf(&b, "[%s %s: omitted, the budget is used up]\n", r.ID, strings.ToUpper(string(r.Class)))
				continue
			}
			b.WriteString(line)
		}
	}
	b.WriteString("\n")
	return b.String()
}

// summary counts the results per class.
func summary(results []CheckResult) string {
	counts := map[CheckClass]int{}
	for _, r := range results {
		counts[r.Class]++
	}
	parts := make([]string, 0, len(classOrder))
	for _, c := range classOrder {
		parts = append(parts, fmt.Sprintf("%d %s", counts[c], c))
	}
	return fmt.Sprintf("%d checks: %s.", len(results), strings.Join(parts, ", "))
}

// CheckFailures renders the regressed and still-failing checks for the
// agent's done result (empty when there are none).
func CheckFailures(results []CheckResult) string {
	var b strings.Builder
	for _, class := range []CheckClass{ClassRegressed, ClassStillFailing} {
		for _, r := range results {
			if r.Class != class {
				continue
			}
			block := detail(r)
			if b.Len()+len(block) > checksAgentCap {
				fmt.Fprintf(&b, "[%s %s: detail omitted for length]\n", r.ID, strings.ToUpper(string(r.Class)))
				continue
			}
			b.WriteString(block)
		}
	}
	if b.Len() == 0 {
		return ""
	}
	return "Specification checks that fail after your change (written from the task and the documentation only; each was run before and after your change). Fix the code; or, if a check is defective (it contradicts the specification, or depends on a tool's output layout or stream, the environment or timing), write \"check <id> is defective because …\" in done.evidence together with a command output that proves it.\n\n" + b.String()
}

func detail(r CheckResult) string {
	var b strings.Builder
	fmt.Fprintf(&b, "### %s %s — %s\n$ %s\n", r.ID, strings.ToUpper(string(r.Class)), oneLine(r.Requirement, 400), clipText(r.Command, checkFieldCap))
	if r.Derivation != "" {
		fmt.Fprintf(&b, "derivation: %s\n", oneLine(r.Derivation, 600))
	}
	b.WriteString("expected: exit " + fmt.Sprint(r.ExpectExit))
	if r.ExpectStdout != nil {
		fmt.Fprintf(&b, ", stdout %q", clipText(*r.ExpectStdout, checkFieldCap))
	}
	b.WriteString("\n")
	writeRun(&b, "pre ", r.Pre)
	writeRun(&b, "post", r.Post)
	b.WriteString("\n")
	return b.String()
}

func writeRun(b *strings.Builder, label string, r Run) {
	fmt.Fprintf(b, "%s:     %s", label, r.Status)
	if r.Status == CheckPass || r.Status == CheckFail {
		fmt.Fprintf(b, ", exit %d, stdout %q", r.Exit, clipText(r.Stdout, checkFieldCap))
		if r.Stderr != "" {
			fmt.Fprintf(b, ", stderr %q", clipText(r.Stderr, checkFieldCap))
		}
	}
	if r.Note != "" {
		fmt.Fprintf(b, " (%s)", r.Note)
	}
	b.WriteString("\n")
}

func oneLine(s string, n int) string {
	return clipText(strings.Join(strings.Fields(s), " "), n)
}

// clipText keeps the head of s within n bytes on a UTF-8 boundary.
func clipText(s string, n int) string {
	if len(s) <= n {
		return s
	}
	cut := n
	for cut > 0 && s[cut]&0xC0 == 0x80 {
		cut--
	}
	return s[:cut] + fmt.Sprintf("… [%d more bytes]", len(s)-cut)
}
