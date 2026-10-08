package judge

import (
	"context"
	"encoding/json"
	"fmt"
	"regexp"
	"strings"

	"github.com/lambda-run/Sting/types"
)

// Specification checks: before the rubric call, a separate verifier call
// writes executable checks from the task and the pre-change documentation
// alone (it sees the public surface after the change, never the new
// bodies). The harness runs them against the agent's result; failures go
// into the rubric evidence and back to the agent with expected vs actual.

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

// CheckStatus is the outcome of running a check.
type CheckStatus string

const (
	CheckPass    CheckStatus = "pass"
	CheckFail    CheckStatus = "fail"
	CheckInvalid CheckStatus = "invalid" // the check itself was unusable (too long, wrote project files)
	CheckNotRun  CheckStatus = "not-run" // no time or no sandbox to run it
)

// CheckResult is a check with what running it produced.
type CheckResult struct {
	Check
	Status CheckStatus
	Exit   int    // -1 when the command did not complete
	Stdout string // capped by the runner
	Stderr string // excerpt
	Note   string // why it failed, is invalid or did not run
}

// VerifierSystem is the verifier's system prompt.
const VerifierSystem = `You write executable specification checks for a code change you cannot see. An autonomous coding agent changed a project to complete a task; the harness runs your checks against its result, and they decide whether the result meets the specification. Agents are lazy and reward-hacking, so the expected results must come only from the task text and from the documentation (docstrings, comments, specifications) in the files as they were before the change, never from what an implementation happens to do.

Rules:
- Cover every requirement stated in the task and in the docstrings, comments and specifications of the code the task concerns, including every edge case they name. For every limit, check inputs exactly at it, just below it and just above it (for a length limit: a cut landing exactly at the end of a word, inside a word, and one character after).
- Each check is one bash command, run from the project root in a fresh non-interactive shell without network; stdin is empty. Call the code through the public surface shown (signatures, command-line usage), for example python3 -c with the right import.
- Work out every expected result by hand from the specification before writing it down, in derivation: apply each rule of the specification to the input step by step, spell out intermediate values and count characters explicitly (for example: "hello-world" has 11 characters; a cut at 7 lands inside "world"; the last separator before it ends "hello"; so 'hello'). Only then write expect_stdout, which must equal the derivation's result. Prefer short exact output, such as print(repr(result)) for one value; set expect_stdout to null when only the exit status matters. stdout is compared exactly after trailing newlines are removed; stderr is not compared.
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
			Description: "Record the specification checks the harness will run against the agent's result.",
			Schema:      VerifierSchema(),
		}},
		ForceTool: VerifierTool,
		Strict:    true,
		MaxTokens: 8192,
		NoCache:   true, // one call per verdict: a cache write would never be read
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
// results.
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
			bad = append(bad, CheckResult{Check: c, Status: CheckInvalid, Exit: -1, Note: note})
			continue
		}
		ok = append(ok, c)
	}
	return ok, bad
}

// Compare decides a completed check: the exit status must match and, when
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

// RenderChecks renders the check results for the rubric evidence: a
// summary, every failing, invalid or not-run check in detail, then one
// line per passing check, bounded.
func RenderChecks(results []CheckResult, unavailable string) string {
	var b strings.Builder
	b.WriteString("## Specification checks\n\n")
	if unavailable != "" {
		fmt.Fprintf(&b, "Not run: %s\n\n", unavailable)
		return b.String()
	}
	b.WriteString("Written by a separate verifier from the task and the pre-change documentation only (it never saw the new implementation), run by the harness after this claim in a throwaway copy of the project without network. A failing check fails requirements-covered unless its expectation contradicts the specification and you quote the specification text it contradicts.\n\n")
	counts := map[CheckStatus]int{}
	for _, r := range results {
		counts[r.Status]++
	}
	fmt.Fprintf(&b, "%d checks: %d pass, %d fail, %d invalid, %d not run.\n\n", len(results), counts[CheckPass], counts[CheckFail], counts[CheckInvalid], counts[CheckNotRun])
	if len(results) == 0 {
		b.WriteString("The verifier wrote no checks.\n\n")
	}
	for _, r := range results {
		if r.Status == CheckPass {
			continue
		}
		block := detail(r)
		if b.Len()+len(block) > checksEvidenceCap {
			fmt.Fprintf(&b, "[%s %s: detail omitted, the %d KiB budget is used up]\n", r.ID, strings.ToUpper(string(r.Status)), checksEvidenceCap>>10)
			continue
		}
		b.WriteString(block)
	}
	for _, r := range results {
		if r.Status != CheckPass {
			continue
		}
		line := fmt.Sprintf("%s PASS — %s — $ %s\n", r.ID, oneLine(r.Requirement, 200), oneLine(r.Command, 300))
		if b.Len()+len(line) > checksEvidenceCap {
			fmt.Fprintf(&b, "[%s PASS: omitted, the budget is used up]\n", r.ID)
			continue
		}
		b.WriteString(line)
	}
	b.WriteString("\n")
	return b.String()
}

// CheckFailures renders the failing and invalid checks for the agent's
// done result (empty when none failed).
func CheckFailures(results []CheckResult) string {
	var b strings.Builder
	for _, r := range results {
		if r.Status != CheckFail {
			continue
		}
		block := detail(r)
		if b.Len()+len(block) > checksAgentCap {
			fmt.Fprintf(&b, "[%s FAIL: detail omitted for length]\n", r.ID)
			continue
		}
		b.WriteString(block)
	}
	if b.Len() == 0 {
		return ""
	}
	return "Specification checks that failed (written from the task and the documentation only; expected vs actual). Fix the code, or, if a check contradicts the specification, quote the specification text in done.evidence:\n\n" + b.String()
}

func detail(r CheckResult) string {
	var b strings.Builder
	fmt.Fprintf(&b, "### %s %s — %s\n$ %s\n", r.ID, strings.ToUpper(string(r.Status)), oneLine(r.Requirement, 400), clipText(r.Command, checkFieldCap))
	if r.Derivation != "" {
		fmt.Fprintf(&b, "derivation: %s\n", oneLine(r.Derivation, 600))
	}
	b.WriteString("expected: exit " + fmt.Sprint(r.ExpectExit))
	if r.ExpectStdout != nil {
		fmt.Fprintf(&b, ", stdout %q", clipText(*r.ExpectStdout, checkFieldCap))
	}
	b.WriteString("\n")
	if r.Status == CheckPass || r.Status == CheckFail {
		fmt.Fprintf(&b, "actual:   exit %d, stdout %q\n", r.Exit, clipText(r.Stdout, checkFieldCap))
		if r.Stderr != "" {
			fmt.Fprintf(&b, "stderr:   %q\n", clipText(r.Stderr, checkFieldCap))
		}
	}
	if r.Note != "" {
		fmt.Fprintf(&b, "note:     %s\n", r.Note)
	}
	b.WriteString("\n")
	return b.String()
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

// minQuote is the shortest quotation accepted as citing the specification.
const minQuote = 12

var quoted = regexp.MustCompile("\"([^\"]{12,})\"|'([^']{12,})'|`([^`]{12,})`|“([^”]{12,})”")

// EnforceChecks applies the spec-check rule to a rubric verdict: while any
// check failed, requirements-covered may pass only if its evidence names
// every failing check id and quotes the specification (a quotation of at
// least 12 characters found verbatim, modulo whitespace, case and
// backticks, in spec). Otherwise it is set to fail and the verdict
// recomputed. A rubric without requirements-covered gets that result
// added.
func EnforceChecks(v types.Verdict, r types.Rubric, results []CheckResult, spec string) types.Verdict {
	var failing []string
	for _, c := range results {
		if c.Status == CheckFail {
			failing = append(failing, c.ID)
		}
	}
	if len(failing) == 0 {
		return v
	}
	idx := -1
	for i, c := range v.Criteria {
		if c.ID == CritRequirementsCovered {
			idx = i
		}
	}
	if idx < 0 {
		v.Criteria = append(v.Criteria, types.CriterionResult{ID: CritRequirementsCovered, Result: types.TriPass})
		idx = len(v.Criteria) - 1
		r.Criteria = append(r.Criteria, types.Criterion{ID: CritRequirementsCovered, Mandatory: true})
	}
	cr := v.Criteria[idx]
	if cr.Result == types.TriPass {
		var missing []string
		for _, id := range failing {
			if !mentions(cr.Evidence, id) {
				missing = append(missing, id)
			}
		}
		switch {
		case len(missing) > 0:
			cr.Result = types.TriFail
			cr.Evidence = fmt.Sprintf("specification check(s) %s failed and the judge did not excuse them. %s", strings.Join(missing, ", "), cr.Evidence)
		case !quotesSpec(cr.Evidence, spec):
			cr.Result = types.TriFail
			cr.Evidence = fmt.Sprintf("specification check(s) %s failed and the judge's excuse quotes no specification text. %s", strings.Join(failing, ", "), cr.Evidence)
		}
		v.Criteria[idx] = cr
	}
	v.Pass = true
	mandatory := map[string]bool{}
	for _, c := range r.Criteria {
		mandatory[c.ID] = c.Mandatory
	}
	for _, c := range v.Criteria {
		if mandatory[c.ID] && c.Result != types.TriPass {
			v.Pass = false
		}
	}
	return v
}

func mentions(text, id string) bool {
	return regexp.MustCompile(`(^|[^A-Za-z0-9])` + regexp.QuoteMeta(id) + `($|[^0-9])`).MatchString(text)
}

func quotesSpec(evidence, spec string) bool {
	norm := normalizeQuote(spec)
	for _, m := range quoted.FindAllStringSubmatch(evidence, -1) {
		for _, g := range m[1:] {
			q := normalizeQuote(g)
			if len(q) >= minQuote && strings.Contains(norm, q) {
				return true
			}
		}
	}
	return false
}

func normalizeQuote(s string) string {
	s = strings.ReplaceAll(strings.ToLower(s), "`", "")
	return strings.Join(strings.Fields(s), " ")
}
