package agent

import (
	"bufio"
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"path"
	"path/filepath"
	"strings"
	"time"

	"github.com/lambda-run/Sting/shell"
	"github.com/lambda-run/Sting/types"
)

// OutputCap bounds every tool result (spec/protocol.md §8: 64 KiB, head and
// tail kept, middle elided and marked).
const OutputCap = 64 << 10

const defaultLines = 2000

const (
	toolBash  = "bash"
	toolRead  = "read"
	toolWrite = "write"
	toolEdit  = "edit"
	toolDone  = "done"
)

var toolSpecs = []types.ToolSpec{
	{
		Name: toolBash,
		Description: "Run a command in your persistent bash shell (cwd, variables and functions persist between calls). " +
			"stdin is /dev/null; stdout and stderr are merged; output is capped at 64 KiB (head and tail kept). " +
			"Use it to inspect, build, test and verify. The call fails with status cancelled after timeout_s and the shell is restarted.",
		Schema: json.RawMessage(`{"type":"object","properties":{` +
			`"cmd":{"type":"string","minLength":1,"description":"bash command line"},` +
			`"timeout_s":{"type":"integer","minimum":1,"maximum":1800,"description":"seconds before the command is killed (default: the timeout the system prompt states)"}` +
			`},"required":["cmd"],"additionalProperties":false}`),
	},
	{
		Name:        toolRead,
		Description: "Read a text file with line numbers (cat -n style). Paths are relative to the project root or absolute inside it.",
		Schema: json.RawMessage(`{"type":"object","properties":{` +
			`"path":{"type":"string","minLength":1},` +
			`"offset":{"type":"integer","minimum":1,"description":"first line to show, 1-based (default 1)"},` +
			`"limit":{"type":"integer","minimum":1,"maximum":100000,"description":"number of lines (default 2000)"}` +
			`},"required":["path"],"additionalProperties":false}`),
	},
	{
		Name:        toolWrite,
		Description: "Create or overwrite a file with exactly content (parent directories are created). Prefer edit for changes to existing files.",
		Schema: json.RawMessage(`{"type":"object","properties":{` +
			`"path":{"type":"string","minLength":1},` +
			`"content":{"type":"string"}` +
			`},"required":["path","content"],"additionalProperties":false}`),
	},
	{
		Name:        toolEdit,
		Description: "Replace exactly one occurrence of old with new in a file. Zero or several occurrences is an error: include enough surrounding lines in old to make it unique.",
		Schema: json.RawMessage(`{"type":"object","properties":{` +
			`"path":{"type":"string","minLength":1},` +
			`"old":{"type":"string","minLength":1},` +
			`"new":{"type":"string"}` +
			`},"required":["path","old","new"],"additionalProperties":false}`),
	},
	{
		Name: toolDone,
		Description: "Claim the task is complete. This does not end the task: an independent judge checks your diff for placeholders, enumerates the requirements " +
			"of the task and of the docstrings/comments of the code you touched, and checks each requirement and claim against the evidence. A failed verdict comes back as this tool's result; fix every listed problem and call done again.",
		Schema: json.RawMessage(`{"type":"object","properties":{` +
			`"summary":{"type":"string","minLength":1,"description":"what was done, as checkable claims"},` +
			`"evidence":{"type":"string","minLength":1,"description":"one line per requirement (from the task and from the docstrings/comments of the touched code): requirement -> check command -> result (exit status/output); then the build/tests run after your last edit with their exit statuses; then, for any defective verifier check, \"check <id> is defective because …\" with the command output that proves it"}` +
			`},"required":["summary","evidence"],"additionalProperties":false}`),
	},
}

// compiled holds each tool's validator, built once.
var compiled = func() map[string]*schema {
	m := make(map[string]*schema, len(toolSpecs))
	for _, t := range toolSpecs {
		s, err := compileSchema(t.Schema)
		if err != nil {
			panic("agent: tool " + t.Name + ": " + err.Error())
		}
		m[t.Name] = s
	}
	return m
}()

// Tools returns the tools offered to agent models.
func Tools() []types.ToolSpec {
	return append([]types.ToolSpec(nil), toolSpecs...)
}

// Validate checks a tool call's arguments against its schema.
func Validate(name string, args json.RawMessage) error {
	s := compiled[name]
	if s == nil {
		return fmt.Errorf("unknown tool %q (available: bash, read, write, edit, done)", name)
	}
	return s.validate(args)
}

type bashArgs struct {
	Cmd      string `json:"cmd"`
	TimeoutS int    `json:"timeout_s"`
}

type readArgs struct {
	Path   string `json:"path"`
	Offset int    `json:"offset"`
	Limit  int    `json:"limit"`
}

type writeArgs struct {
	Path    string `json:"path"`
	Content string `json:"content"`
}

type editArgs struct {
	Path string `json:"path"`
	Old  string `json:"old"`
	New  string `json:"new"`
}

type doneArgs struct {
	Summary  string `json:"summary"`
	Evidence string `json:"evidence"`
}

// capOutput keeps the head and tail of out within OutputCap and marks the
// elided middle.
func capOutput(out []byte) (string, bool) {
	if len(out) <= OutputCap {
		return string(out), false
	}
	half := OutputCap / 2
	elided := len(out) - 2*half
	return fmt.Sprintf("%s\n[… %d bytes elided …]\n%s", out[:half], elided, out[len(out)-half:]), true
}

// relPath maps a tool path (relative to the project, or absolute inside
// it) to a slash-separated path relative to the project root.
func (w *workspace) relPath(p string) (string, error) {
	if filepath.IsAbs(p) {
		r, err := filepath.Rel(w.dir, filepath.Clean(p))
		if err != nil || r == ".." || strings.HasPrefix(r, "../") {
			return "", fmt.Errorf("path %s is outside the project %s", p, w.dir)
		}
		p = r
	}
	p = path.Clean(filepath.ToSlash(p))
	if p == ".." || strings.HasPrefix(p, "../") {
		return "", fmt.Errorf("path %s escapes the project root", p)
	}
	return p, nil
}

// bash runs one command, with timeout seconds when the call gives no
// timeout_s, and returns its result and exit status (-1 when the command
// did not complete).
func (w *workspace) bash(ctx context.Context, a bashArgs, timeout int) (types.ToolResult, int) {
	if a.TimeoutS != 0 {
		timeout = a.TimeoutS
	}
	tctx, cancel := context.WithTimeout(ctx, time.Duration(timeout)*time.Second)
	defer cancel()
	res, err := w.sh.Exec(tctx, a.Cmd, OutputCap)
	out := string(res.Output)
	switch {
	case res.Cancelled && ctx.Err() != nil:
		return types.ToolResult{Status: types.ToolCancelled, Output: out + "\n[cancelled by the user; shell restarted]", Truncated: res.Truncated}, -1
	case res.Cancelled:
		return types.ToolResult{Status: types.ToolCancelled, Output: out + fmt.Sprintf("\n[timed out after %ds; shell restarted in %s]", timeout, res.State.Cwd), Truncated: res.Truncated}, -1
	case errors.Is(err, shell.ErrExited):
		return types.ToolResult{Status: types.ToolError, Output: out + w.restartShell(res.State.Cwd), Truncated: res.Truncated}, -1
	case err != nil:
		return types.ToolResult{Status: types.ToolError, Output: out + "\n[shell error: " + err.Error() + "]", Truncated: res.Truncated}, -1
	}
	status := types.ToolOK
	if res.State.Status != 0 {
		status = types.ToolError
	}
	return types.ToolResult{Status: status, Output: out + fmt.Sprintf("\n[exit %d, cwd %s]", res.State.Status, res.State.Cwd), Truncated: res.Truncated}, res.State.Status
}

func (w *workspace) read(a readArgs) types.ToolResult {
	rel, err := w.relPath(a.Path)
	if err != nil {
		return errResult(err)
	}
	f, err := w.root.Open(rel)
	if err != nil {
		return errResult(err)
	}
	defer f.Close()
	offset, limit := a.Offset, a.Limit
	if offset == 0 {
		offset = 1
	}
	if limit == 0 {
		limit = defaultLines
	}
	last := offset - 1 + limit // last line of the window
	// Stream the file: only window lines are kept, and the window stops at
	// OutputCap with a pointer to where reading can continue.
	br := bufio.NewReaderSize(f, 64<<10)
	var out bytes.Buffer
	lineNo, atStart, capped := 0, true, 0
	for {
		chunk, err := br.ReadSlice('\n')
		if len(chunk) > 0 {
			if atStart {
				lineNo++
			}
			inWindow := lineNo >= offset && lineNo <= last && capped == 0
			if inWindow && out.Len() >= OutputCap {
				capped, inWindow = lineNo, false
				out.WriteString("[…]\n")
			}
			if inWindow && atStart {
				fmt.Fprintf(&out, "%6d\t", lineNo)
			}
			if inWindow {
				out.Write(chunk)
			}
			atStart = chunk[len(chunk)-1] == '\n'
		}
		if errors.Is(err, bufio.ErrBufferFull) {
			continue
		}
		if err == io.EOF {
			break
		}
		if err != nil {
			return errResult(err)
		}
	}
	if !atStart && lineNo >= offset && lineNo <= last && capped == 0 {
		out.WriteByte('\n')
	}
	switch {
	case lineNo == 0:
		out.WriteString("[empty file]\n")
	case offset > lineNo:
		return errResult(fmt.Errorf("offset %d is past the end (%d lines)", offset, lineNo))
	case capped > 0:
		fmt.Fprintf(&out, "[output cap of %d bytes reached; %d lines remain, continue with offset %d]\n", OutputCap, lineNo-capped+1, capped)
	case last < lineNo:
		fmt.Fprintf(&out, "[%d more lines; continue with offset %d]\n", lineNo-last, last+1)
	}
	return types.ToolResult{Status: types.ToolOK, Output: out.String(), Truncated: capped > 0}
}

func (w *workspace) write(a writeArgs) types.ToolResult {
	rel, err := w.relPath(a.Path)
	if err != nil {
		return errResult(err)
	}
	if rel == "." {
		return errResult(errors.New("path names the project root, not a file"))
	}
	w.remember(rel)
	dir := path.Dir(rel)
	if dir != "." {
		err = w.root.MkdirAll(dir, 0o755)
		if err != nil {
			return errResult(err)
		}
	}
	mode := fs.FileMode(0o644)
	st, err := w.root.Stat(rel)
	if err == nil {
		mode = st.Mode().Perm()
	}
	existed := err == nil
	err = w.root.WriteFile(rel, []byte(a.Content), mode)
	if err != nil {
		return errResult(err)
	}
	verb := "created"
	if existed {
		verb = "overwrote"
	}
	return types.ToolResult{Status: types.ToolOK, Output: fmt.Sprintf("%s %s (%d bytes, %d lines)", verb, rel, len(a.Content), lineCount(a.Content))}
}

func (w *workspace) edit(a editArgs) types.ToolResult {
	rel, err := w.relPath(a.Path)
	if err != nil {
		return errResult(err)
	}
	data, err := w.root.ReadFile(rel)
	if err != nil {
		return errResult(err)
	}
	n := strings.Count(string(data), a.Old)
	switch {
	case n == 0:
		return errResult(fmt.Errorf("old text not found in %s (it must match exactly, including whitespace)", rel))
	case n > 1:
		return errResult(fmt.Errorf("old text occurs %d times in %s; include more context so it matches exactly once", n, rel))
	}
	st, err := w.root.Stat(rel)
	if err != nil {
		return errResult(err)
	}
	w.remember(rel)
	updated := strings.Replace(string(data), a.Old, a.New, 1)
	err = w.root.WriteFile(rel, []byte(updated), st.Mode().Perm())
	if err != nil {
		return errResult(err)
	}
	line := strings.Count(string(data[:strings.Index(string(data), a.Old)]), "\n") + 1
	return types.ToolResult{Status: types.ToolOK, Output: fmt.Sprintf("edited %s at line %d (-%d +%d lines)", rel, line, lineCount(a.Old), lineCount(a.New))}
}

func lineCount(s string) int {
	if s == "" {
		return 0
	}
	n := strings.Count(s, "\n")
	if !strings.HasSuffix(s, "\n") {
		n++
	}
	return n
}

// errResult reports a file-tool failure. Path errors name the operation
// the way the C build does: os.Root reports "openat", C reports "open".
func errResult(err error) types.ToolResult {
	var pe *fs.PathError
	if errors.As(err, &pe) && pe.Op == "openat" {
		err = &fs.PathError{Op: "open", Path: pe.Path, Err: pe.Err}
	}
	return types.ToolResult{Status: types.ToolError, Output: err.Error()}
}

// restartShell replaces an agent shell whose bash exited (the model ran
// `exit`) with a fresh one in its last cwd (the project root when that is
// gone) and returns the note for the tool result.
func (w *workspace) restartShell(cwd string) string {
	status := -1
	select {
	case st, ok := <-w.sh.Exited():
		if ok {
			status = st
		}
	case <-time.After(2 * time.Second):
	}
	w.sh.Close()
	opts := w.shellOpts
	if cwd != "" {
		opts.Dir = cwd
	}
	sh, err := shell.Start(opts)
	if err != nil && opts.Dir != w.shellOpts.Dir {
		sh, err = shell.Start(w.shellOpts)
	}
	if err != nil {
		return fmt.Sprintf("\n[shell exited with status %d; restart failed: %v]", status, err)
	}
	w.sh = sh
	return fmt.Sprintf("\n[shell exited with status %d; restarted]", status)
}
