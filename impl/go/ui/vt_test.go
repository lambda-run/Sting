package ui

import (
	"strconv"
	"strings"
	"testing"
	"unicode/utf8"
)

// vt is a small terminal emulator for tests: enough of xterm/VTE to show
// exactly where every byte Sting writes ends up. Cells hold one base rune
// plus any zero-width runes that followed it; a wide character occupies
// its cell and a continuation cell. Autowrap uses the xterm pending-wrap
// rule: printing into the last column leaves the cursor there with a wrap
// pending; the next printable wraps first, and any cursor movement, CR, LF
// or DECRC clears the pending wrap.
type vt struct {
	t          *testing.T
	rows, cols int
	grid       [][]string
	x, y       int
	pending    bool
	top, bot   int // scroll region, 0-based inclusive
	sx, sy     int
	scrollback []string
	width      func(prev, r rune) int
	prev       rune
	buf        []byte // incomplete sequence carried between writes
}

func newVT(t *testing.T, rows, cols int, width func(prev, r rune) int) *vt {
	v := &vt{t: t, rows: rows, cols: cols, bot: rows - 1, width: width}
	v.grid = make([][]string, rows)
	for i := range v.grid {
		v.grid[i] = make([]string, cols)
	}
	return v
}

func (v *vt) Write(p []byte) (int, error) {
	v.buf = append(v.buf, p...)
	i := 0
	for i < len(v.buf) {
		n := v.step(v.buf[i:])
		if n == 0 {
			break
		}
		i += n
	}
	v.buf = append(v.buf[:0], v.buf[i:]...)
	return len(p), nil
}

// step consumes one control, escape sequence or rune; 0 = incomplete.
func (v *vt) step(b []byte) int {
	c := b[0]
	switch {
	case c == 0x1b:
		return v.esc(b)
	case c == '\r':
		v.x, v.pending = 0, false
		return 1
	case c == '\n':
		v.lf()
		return 1
	case c == '\b':
		v.x, v.pending = max(v.x-1, 0), false
		return 1
	case c < 0x20 || c == 0x7f:
		v.t.Fatalf("vt: unexpected control byte %#x", c)
	}
	if !utf8.FullRune(b) {
		return 0
	}
	r, n := utf8.DecodeRune(b)
	v.print(r)
	return n
}

func (v *vt) esc(b []byte) int {
	if len(b) < 2 {
		return 0
	}
	switch b[1] {
	case '7':
		v.sx, v.sy = v.x, v.y
		return 2
	case '8':
		v.x, v.y, v.pending = v.sx, v.sy, false
		return 2
	case ']':
		for i := 2; i < len(b); i++ {
			if b[i] == 0x07 {
				return i + 1
			}
		}
		return 0
	case '[':
	default:
		v.t.Fatalf("vt: unexpected escape %q", b[:2])
	}
	i := 2
	for i < len(b) && (b[i] < 0x40 || b[i] > 0x7e) {
		i++
	}
	if i == len(b) {
		return 0
	}
	v.csi(string(b[2:i]), b[i])
	return i + 1
}

func (v *vt) csi(params string, final byte) {
	if strings.HasPrefix(params, "?") {
		return // private modes: sync output, bracketed paste
	}
	var ps []int
	for _, f := range strings.Split(params, ";") {
		n, _ := strconv.Atoi(f)
		ps = append(ps, n)
	}
	arg := func(i, def int) int {
		if i < len(ps) && ps[i] > 0 {
			return ps[i]
		}
		return def
	}
	switch final {
	case 'm':
		return
	case 'A':
		lim := 0
		if v.y >= v.top {
			lim = v.top
		}
		v.y = max(v.y-arg(0, 1), lim)
	case 'B':
		lim := v.rows - 1
		if v.y <= v.bot {
			lim = v.bot
		}
		v.y = min(v.y+arg(0, 1), lim)
	case 'C':
		v.x = min(v.x+arg(0, 1), v.cols-1)
	case 'D':
		v.x = max(v.x-arg(0, 1), 0)
	case 'G':
		v.x = min(arg(0, 1), v.cols) - 1
	case 'H':
		v.y, v.x = min(arg(0, 1), v.rows)-1, min(arg(1, 1), v.cols)-1
	case 'K':
		from, to := v.x, v.cols
		switch arg(0, 0) {
		case 1:
			from, to = 0, v.x+1
		case 2:
			from = 0
		}
		for i := from; i < to; i++ {
			v.grid[v.y][i] = ""
		}
	case 'J':
		if arg(0, 0) == 2 {
			for y := range v.rows {
				v.grid[y] = make([]string, v.cols)
			}
		}
	case 'r':
		v.top, v.bot = arg(0, 1)-1, arg(1, v.rows)-1
		v.x, v.y = 0, 0
	default:
		v.t.Fatalf("vt: unexpected CSI %q%c", params, final)
	}
	v.pending = false
}

func (v *vt) lf() {
	v.pending = false
	if v.y == v.bot {
		if v.top == 0 {
			v.scrollback = append(v.scrollback, v.rowText(0))
		}
		copy(v.grid[v.top:v.bot], v.grid[v.top+1:v.bot+1])
		v.grid[v.bot] = make([]string, v.cols)
		return
	}
	if v.y < v.rows-1 {
		v.y++
	}
}

const wideCont = "\x00"

func (v *vt) print(r rune) {
	w := v.width(v.prev, r)
	v.prev = r
	if w == 0 {
		// Zero width: joins the previous cell (also widens it with VS16
		// semantics handled by the width model returning 1 below).
		x := v.x - 1
		if v.pending {
			x = v.x
		}
		if x >= 0 {
			for x > 0 && v.grid[v.y][x] == wideCont {
				x--
			}
			v.grid[v.y][x] += string(r)
		}
		return
	}
	if v.pending || v.x+w > v.cols {
		v.x = 0
		v.lf()
	}
	v.grid[v.y][v.x] = string(r)
	for i := 1; i < w; i++ {
		v.grid[v.y][v.x+i] = wideCont
	}
	v.x += w
	if v.x >= v.cols {
		v.x, v.pending = v.cols-1, true
	}
}

// rowText is the row's written cells in order. Never-written or erased
// cells before the last written one show as "·" (the cursor skipped
// them: text landed in the wrong column); trailing ones are dropped.
func (v *vt) rowText(y int) string {
	row := v.grid[y]
	end := len(row)
	for end > 0 && row[end-1] == "" {
		end--
	}
	var b strings.Builder
	for _, c := range row[:end] {
		switch c {
		case wideCont:
		case "":
			b.WriteString("·")
		default:
			b.WriteString(c)
		}
	}
	return b.String()
}

// lines returns the scrollback plus every screen row.
func (v *vt) lines() []string {
	out := append([]string(nil), v.scrollback...)
	for y := range v.rows {
		out = append(out, v.rowText(y))
	}
	return out
}

func (v *vt) dump() string {
	var b strings.Builder
	for i, l := range v.lines() {
		b.WriteString(strconv.Itoa(i) + "|" + l + "|\n")
	}
	return b.String()
}
