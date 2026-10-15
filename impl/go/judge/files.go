package judge

import (
	"fmt"
	"strconv"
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
	var diff, contents, pre, surf strings.Builder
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
		}
		d := diffLines(old, data)
		f.Added = append(f.Added, d.added(c.Path)...)
		appendBounded(&diff, d.unified(c.Path, old == nil), DiffCap, c.Path, "diff")
		appendBounded(&contents, numbered(c.Path, data), FilesCap, c.Path, "content")
		appendBounded(&surf, surface(c.Path, d.b), SurfaceCap, c.Path, "surface")
	}
	f.Diff, f.Contents, f.Pre, f.Surface = diff.String(), contents.String(), pre.String(), surf.String()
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
	// Count encoded line lengths without rendering the middle that will
	// be elided. Once the cap is crossed only the head/tail lengths matter.
	total := 0
	for i, l := range lines {
		total += numberedLineSize(i+1, l)
		if total > FileCap {
			break
		}
	}
	var b strings.Builder
	b.Grow(min(total, FileCap) + len(path) + 128)
	fmt.Fprintf(&b, "=== %s (%d lines)\n", path, len(lines))
	if total <= FileCap {
		for i, l := range lines {
			writeNumberedLine(&b, i+1, l)
		}
		return b.String()
	}
	head, tail := 0, len(lines)
	size := 0
	for head < tail && size+numberedLineSize(head+1, lines[head]) <= FileCap/2 {
		size += numberedLineSize(head+1, lines[head])
		head++
	}
	for tail > head && size+numberedLineSize(tail, lines[tail-1]) <= FileCap {
		size += numberedLineSize(tail, lines[tail-1])
		tail--
	}
	for i, l := range lines[:head] {
		writeNumberedLine(&b, i+1, l)
	}
	fmt.Fprintf(&b, "[… lines %d-%d elided: file exceeds the %d KiB per-file budget …]\n", head+1, tail, FileCap>>10)
	for i := tail; i < len(lines); i++ {
		writeNumberedLine(&b, i+1, lines[i])
	}
	return b.String()
}

func numberedLineSize(number int, text []byte) int {
	digits := 1
	for n := number; n >= 10; n /= 10 {
		digits++
	}
	return max(6, digits) + len(text) + 2 // tab and newline
}

func writeNumberedLine(b *strings.Builder, number int, text []byte) {
	var buf [20]byte
	digits := strconv.AppendInt(buf[:0], int64(number), 10)
	if len(digits) < 6 {
		b.WriteString("      "[:6-len(digits)])
	}
	b.Write(digits)
	b.WriteByte('\t')
	b.Write(text)
	b.WriteByte('\n')
}
