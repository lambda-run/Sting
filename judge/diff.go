package judge

import (
	"bytes"
	"fmt"
	"hash/maphash"
	"strings"
)

// AddedLine is one line present in the new version of a file and absent
// from the old one (Line is 1-based in the new file).
type AddedLine struct {
	Path string
	Line int
	Text string
}

// maxEdit bounds the Myers search (edit distance after trimming the common
// prefix and suffix). Beyond it the whole differing middle counts as
// replaced: the scan over-reports rather than misses.
const maxEdit = 1000

// maxDiffBytes bounds the files diffed line by line; larger files count as
// entirely replaced.
const maxDiffBytes = 8 << 20

// diffContext is the number of unchanged lines around each hunk.
const diffContext = 3

// lineDiff is a line-level edit script: del[i] marks old line i removed,
// ins[j] marks new line j inserted; the unmarked lines of both sides pair
// up in order (a longest common subsequence).
type lineDiff struct {
	a, b     [][]byte
	del, ins []bool
}

// diffLines diffs old against new. A nil old means the file is new.
func diffLines(old, new []byte) lineDiff {
	d := lineDiff{a: splitLines(old), b: splitLines(new)}
	d.del = make([]bool, len(d.a))
	d.ins = make([]bool, len(d.b))
	if len(old)+len(new) > maxDiffBytes {
		markAll(d.del, 0, len(d.a))
		markAll(d.ins, 0, len(d.b))
		return d
	}
	myers(d.a, d.b, d.del, d.ins)
	return d
}

// Added returns the lines of new that a minimal line diff from old marks
// as inserted. Binary content (a NUL byte in the first 8 KiB) yields none.
func Added(path string, old, new []byte) []AddedLine {
	if binary(new) {
		return nil
	}
	return diffLines(old, new).added(path)
}

func (d lineDiff) added(path string) []AddedLine {
	var out []AddedLine
	for j, in := range d.ins {
		if in {
			out = append(out, AddedLine{Path: path, Line: j + 1, Text: string(d.b[j])})
		}
	}
	return out
}

// Unified renders old -> new as a unified diff with three lines of
// context ("--- /dev/null" for a new file).
func Unified(path string, old, new []byte) string {
	return diffLines(old, new).unified(path, old == nil)
}

type diffLine struct {
	op   byte // ' ', '-', '+'
	a, b int  // 0-based line numbers before the line (old and new side)
	text []byte
}

func (d lineDiff) unified(path string, created bool) string {
	var lines []diffLine
	i, j := 0, 0
	for i < len(d.a) || j < len(d.b) {
		switch {
		case i < len(d.a) && d.del[i]:
			lines = append(lines, diffLine{'-', i, j, d.a[i]})
			i++
		case j < len(d.b) && d.ins[j]:
			lines = append(lines, diffLine{'+', i, j, d.b[j]})
			j++
		default:
			lines = append(lines, diffLine{' ', i, j, d.a[i]})
			i++
			j++
		}
	}
	var out strings.Builder
	from := "a/" + path
	if created {
		from = "/dev/null"
	}
	fmt.Fprintf(&out, "--- %s\n+++ b/%s\n", from, path)
	for k := 0; k < len(lines); {
		if lines[k].op == ' ' {
			k++
			continue
		}
		start := max(k-diffContext, 0)
		end := k // one past the last changed line of the hunk
		for e := k; e < len(lines) && e < end+2*diffContext+1; e++ {
			if lines[e].op != ' ' {
				end = e + 1
			}
		}
		stop := min(end+diffContext, len(lines))
		oldN, newN := 0, 0
		for _, l := range lines[start:stop] {
			if l.op != '+' {
				oldN++
			}
			if l.op != '-' {
				newN++
			}
		}
		fmt.Fprintf(&out, "@@ -%s +%s @@\n", hunkRange(lines[start].a, oldN), hunkRange(lines[start].b, newN))
		for _, l := range lines[start:stop] {
			out.WriteByte(l.op)
			out.Write(l.text)
			out.WriteByte('\n')
		}
		k = stop
	}
	return out.String()
}

// hunkRange formats a unified-diff range: start is the 0-based line before
// which the hunk begins; an empty range names the line before it.
func hunkRange(start, n int) string {
	if n == 0 {
		return fmt.Sprintf("%d,0", start)
	}
	if n == 1 {
		return fmt.Sprintf("%d", start+1)
	}
	return fmt.Sprintf("%d,%d", start+1, n)
}

func binary(data []byte) bool {
	head := data
	if len(head) > 8192 {
		head = head[:8192]
	}
	return bytes.IndexByte(head, 0) >= 0
}

// splitLines splits on '\n'; a trailing newline does not start a new line.
func splitLines(data []byte) [][]byte {
	if len(data) == 0 {
		return nil
	}
	lines := bytes.Split(data, []byte{'\n'})
	if len(lines[len(lines)-1]) == 0 {
		lines = lines[:len(lines)-1]
	}
	return lines
}

func markAll(marks []bool, from, to int) {
	for i := from; i < to; i++ {
		marks[i] = true
	}
}

// myers marks in del/ins the lines of a and b outside a longest common
// subsequence (Myers, "An O(ND) Difference Algorithm and Its Variations",
// 1986: greedy forward search with one V snapshot per edit step, then a
// backtrack).
func myers(a, b [][]byte, del, ins []bool) {
	seed := maphash.MakeSeed()
	ha := hashLines(seed, a)
	hb := hashLines(seed, b)
	eq := func(i, j int) bool { return ha[i] == hb[j] && bytes.Equal(a[i], b[j]) }

	pre := 0
	for pre < len(a) && pre < len(b) && eq(pre, pre) {
		pre++
	}
	suf := 0
	for suf < len(a)-pre && suf < len(b)-pre && eq(len(a)-1-suf, len(b)-1-suf) {
		suf++
	}
	n, m := len(a)-pre-suf, len(b)-pre-suf
	if n == 0 || m == 0 {
		markAll(del, pre, pre+n)
		markAll(ins, pre, pre+m)
		return
	}
	ea := func(i, j int) bool { return eq(pre+i, pre+j) }

	limit := min(n+m, maxEdit)
	off := limit
	v := make([]int, 2*limit+2)
	var trace [][]int
	found := -1
	for d := 0; d <= limit && found < 0; d++ {
		snap := make([]int, 2*d+1)
		copy(snap, v[off-d:off+d+1])
		trace = append(trace, snap)
		for k := -d; k <= d; k += 2 {
			var x int
			if k == -d || (k != d && v[off+k-1] < v[off+k+1]) {
				x = v[off+k+1]
			} else {
				x = v[off+k-1] + 1
			}
			y := x - k
			for x < n && y < m && ea(x, y) {
				x++
				y++
			}
			v[off+k] = x
			if x >= n && y >= m {
				found = d
				break
			}
		}
	}
	if found < 0 {
		markAll(del, pre, pre+n)
		markAll(ins, pre, pre+m)
		return
	}
	x, y := n, m
	for d := found; d > 0; d-- {
		prev := trace[d] // V after step d-1: snapshot of k in [-d, d] at index k+d
		k := x - y
		at := func(k int) int { return prev[k+d] }
		var pk int
		if k == -d || (k != d && at(k-1) < at(k+1)) {
			pk = k + 1 // came down: insertion of b[y-1]
		} else {
			pk = k - 1 // came right: deletion of a[x-1]
		}
		px := at(pk)
		py := px - pk
		for x > px && y > py {
			x--
			y--
		}
		if pk == k+1 {
			ins[pre+y-1] = true
		} else {
			del[pre+x-1] = true
		}
		x, y = px, py
	}
}

func hashLines(seed maphash.Seed, lines [][]byte) []uint64 {
	h := make([]uint64, len(lines))
	for i, l := range lines {
		h[i] = maphash.Bytes(seed, l)
	}
	return h
}
