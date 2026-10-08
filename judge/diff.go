package judge

import (
	"bytes"
	"hash/maphash"

	"github.com/lambda-run/Sting/types"
)

// AddedLine is one line present in the new version of a file and absent
// from the old one (Line is 1-based in the new file).
type AddedLine struct {
	Path string
	Line int
	Text string
}

// maxEdit bounds the Myers search (edit distance after trimming the common
// prefix and suffix). Beyond it every remaining new line counts as added:
// the scan over-reports rather than misses.
const maxEdit = 1000

// maxDiffBytes bounds the files diffed line by line; larger files are
// scanned whole.
const maxDiffBytes = 8 << 20

// Added returns the lines of new that a minimal line diff from old marks
// as inserted. Binary content (a NUL byte in the first 8 KiB) yields none.
func Added(path string, old, new []byte) []AddedLine {
	if binary(new) {
		return nil
	}
	b := splitLines(new)
	if old == nil || len(old)+len(new) > maxDiffBytes {
		return collect(path, b, allIndices(len(b)))
	}
	a := splitLines(old)
	return collect(path, b, insertedLines(a, b))
}

// AddedFrom computes the added lines of every added or modified entry of
// a sandbox change list. readOld returns the lower (pre-agent) content,
// readNew the sandbox content; either returns nil data and nil error for
// entries that are not regular files, which are skipped.
func AddedFrom(changes []types.Change, readOld, readNew func(path string) ([]byte, error)) ([]AddedLine, error) {
	var out []AddedLine
	for _, c := range changes {
		if c.Op != types.ChangeAdd && c.Op != types.ChangeModify {
			continue
		}
		data, err := readNew(c.Path)
		if err != nil {
			return nil, err
		}
		if data == nil {
			continue
		}
		var old []byte
		if c.Op == types.ChangeModify {
			old, err = readOld(c.Path)
			if err != nil {
				return nil, err
			}
		}
		out = append(out, Added(c.Path, old, data)...)
	}
	return out, nil
}

func binary(data []byte) bool {
	head := data
	if len(head) > 8192 {
		head = head[:8192]
	}
	return bytes.IndexByte(head, 0) >= 0
}

func collect(path string, lines [][]byte, idx []int) []AddedLine {
	out := make([]AddedLine, 0, len(idx))
	for _, i := range idx {
		out = append(out, AddedLine{Path: path, Line: i + 1, Text: string(lines[i])})
	}
	return out
}

func allIndices(n int) []int {
	idx := make([]int, n)
	for i := range n {
		idx[i] = i
	}
	return idx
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

// insertedLines returns the indices of b's lines that are not part of a
// longest common subsequence with a (Myers, "An O(ND) Difference Algorithm
// and Its Variations", 1986: greedy forward search with one V snapshot per
// edit step, then a backtrack).
func insertedLines(a, b [][]byte) []int {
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
	if m == 0 {
		return nil
	}
	if n == 0 {
		return rangeFrom(pre, m)
	}
	ea := func(i, j int) bool { return eq(pre+i, pre+j) }

	max := n + m
	if max > maxEdit {
		max = maxEdit
	}
	off := max
	v := make([]int, 2*max+2)
	var trace [][]int
	found := -1
	for d := 0; d <= max && found < 0; d++ {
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
		return rangeFrom(pre, m)
	}

	var ins []int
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
			ins = append(ins, pre+y-1)
		}
		x, y = px, py
	}
	for i, j := 0, len(ins)-1; i < j; i, j = i+1, j-1 {
		ins[i], ins[j] = ins[j], ins[i]
	}
	return ins
}

func rangeFrom(start, n int) []int {
	idx := make([]int, n)
	for i := range n {
		idx[i] = start + i
	}
	return idx
}

func hashLines(seed maphash.Seed, lines [][]byte) []uint64 {
	h := make([]uint64, len(lines))
	for i, l := range lines {
		h[i] = maphash.Bytes(seed, l)
	}
	return h
}
