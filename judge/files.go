package judge

import (
	"fmt"
	"strings"

	"github.com/lambda-run/Sting/types"
)

// Evidence bounds for changed files: the judge reads each changed text
// file in full (line-numbered) up to FileCap, all of them up to FilesCap,
// and their unified diffs up to DiffCap. Every cut is marked.
const (
	FileCap  = 32 << 10
	FilesCap = 128 << 10
	DiffCap  = 32 << 10
)

// SurfaceCap bounds the post-change public surface shown to the verifier.
const SurfaceCap = 16 << 10

// Files is what the judge and the verifier learn from a sandbox change
// list.
type Files struct {
	Added    []AddedLine // every line added in a text file (mechanical scan)
	Diff     string      // unified diffs of changed text files, bounded by DiffCap
	Contents string      // post-change content of changed text files, bounded
	Pre      string      // pre-change content of modified text files, line-numbered, bounded by FilesCap
	Spec     string      // the same pre-change content raw (for matching quotes), bounded by FilesCap
	Surface  string      // post-change declarations of changed text files (no bodies), bounded by SurfaceCap
	New      []string    // text files the change added
}

// Collect reads every added or modified file once (readOld: content
// before the agent, readNew: content now; nil data = not a regular file,
// skipped) and builds the added lines, the diff, the content sections and
// the public surface. Files are taken in change-list order. Binary files
// are named, not shown.
func Collect(changes []types.Change, readOld, readNew func(path string) ([]byte, error)) (Files, error) {
	var f Files
	var diff, contents, pre, spec, surf strings.Builder
	for _, c := range changes {
		if c.Op != types.ChangeAdd && c.Op != types.ChangeModify {
			continue
		}
		data, err := readNew(c.Path)
		if err != nil {
			return Files{}, err
		}
		if data == nil {
			continue
		}
		if binary(data) {
			fmt.Fprintf(&contents, "=== %s: binary, %d bytes, not shown\n\n", c.Path, len(data))
			continue
		}
		var old []byte
		if c.Op == types.ChangeModify {
			old, err = readOld(c.Path)
			if err != nil {
				return Files{}, err
			}
		}
		if old == nil {
			f.New = append(f.New, c.Path)
		}
		if old != nil && !binary(old) {
			appendBounded(&pre, numbered(c.Path, old), FilesCap, c.Path, "pre-change content")
			if spec.Len()+len(old) <= FilesCap {
				spec.Write(old)
				spec.WriteByte('\n')
			}
		}
		d := diffLines(old, data)
		f.Added = append(f.Added, d.added(c.Path)...)
		appendBounded(&diff, d.unified(c.Path, old == nil), DiffCap, c.Path, "diff")
		appendBounded(&contents, numbered(c.Path, data), FilesCap, c.Path, "content")
		appendBounded(&surf, surface(c.Path, d.b), SurfaceCap, c.Path, "surface")
	}
	f.Diff, f.Contents, f.Pre, f.Spec, f.Surface = diff.String(), contents.String(), pre.String(), spec.String(), surf.String()
	return f, nil
}

// appendBounded adds s to b unless that would pass budget, in which case
// it adds a marker naming what was left out.
func appendBounded(b *strings.Builder, s string, budget int, path, what string) {
	if b.Len()+len(s) > budget {
		fmt.Fprintf(b, "[%s of %s omitted: the %d KiB evidence budget is used up]\n\n", what, path, budget>>10)
		return
	}
	b.WriteString(s)
	b.WriteByte('\n')
}

// numbered renders a file with 1-based line numbers, keeping whole lines
// from the head and the tail within FileCap and marking the cut.
func numbered(path string, data []byte) string {
	lines := splitLines(data)
	rendered := make([]string, len(lines))
	total := 0
	for i, l := range lines {
		rendered[i] = fmt.Sprintf("%6d\t%s\n", i+1, l)
		total += len(rendered[i])
	}
	var b strings.Builder
	fmt.Fprintf(&b, "=== %s (%d lines)\n", path, len(lines))
	if total <= FileCap {
		for _, r := range rendered {
			b.WriteString(r)
		}
		return b.String()
	}
	head, tail := 0, len(rendered)
	size := 0
	for head < tail && size+len(rendered[head]) <= FileCap/2 {
		size += len(rendered[head])
		head++
	}
	for tail > head && size+len(rendered[tail-1]) <= FileCap {
		size += len(rendered[tail-1])
		tail--
	}
	for _, r := range rendered[:head] {
		b.WriteString(r)
	}
	fmt.Fprintf(&b, "[… lines %d-%d elided: file exceeds the %d KiB per-file budget …]\n", head+1, tail, FileCap>>10)
	for _, r := range rendered[tail:] {
		b.WriteString(r)
	}
	return b.String()
}
