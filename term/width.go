package term

import (
	"sort"
	"unicode"
)

//go:generate go run gen_width.go

type rng struct{ lo, hi rune }

func inTable(t []rng, r rune) bool {
	i := sort.Search(len(t), func(i int) bool { return t[i].hi >= r })
	return i < len(t) && t[i].lo <= r
}

// RuneWidth is the number of cells r takes on its own, wcwidth(3) style
// with Unicode 9+ emoji widths (tables generated from the Unicode
// Character Database by gen_width.go):
//
//   - 2 for East Asian Wide/Fullwidth, Emoji_Presentation and regional
//     indicators, and for control characters (the editor draws them ^X);
//   - 0 for nonspacing and enclosing marks (incl. variation selectors),
//     format characters (ZWJ, ZWNJ, ZWSP…; not U+00AD) and Hangul medial
//     vowels and final consonants;
//   - 1 otherwise, East Asian Ambiguous included.
//
// Where terminals disagree (regional indicators, emoji sequences) the
// count is the widest any of them draws, so layout that trusts it never
// overflows a row: overestimates only end a row early.
func RuneWidth(r rune) int {
	switch {
	case r < 0x20 || r == 0x7f:
		return 2
	case r < 0x300:
		return 1
	case r >= 0x1160 && r <= 0x11ff, r >= 0xd7b0 && r <= 0xd7ff:
		return 0
	case unicode.In(r, unicode.Mn, unicode.Me) || (r != 0xad && unicode.Is(unicode.Cf, r)):
		return 0
	case inTable(wideTable, r):
		return 2
	}
	return 1
}

// Width is the number of cells r adds after prev: RuneWidth(r), except
// that U+FE0F after a text-default emoji (❤ ⚠ ✔ …) adds 1, because it
// selects the 2-cell emoji presentation in terminals that honour it.
func Width(prev, r rune) int {
	if r == 0xfe0f && inTable(textEmojiTable, prev) {
		return 1
	}
	return RuneWidth(r)
}

// Reserve is the cells to keep free on a row before placing r: its width
// after prev, or 2 for a text-default emoji, whose VS16 may still follow
// (possibly in a later chunk) and must stay on the same row. Runes that
// only modify the previous cell (marks, VS16) need no room: they never
// start a new row.
func Reserve(prev, r rune) int {
	if RuneWidth(r) == 0 {
		return 0
	}
	if inTable(textEmojiTable, r) {
		return 2
	}
	return Width(prev, r)
}

// StringWidth is the cells s takes, by Width.
func StringWidth(s string) int {
	n := 0
	var prev rune
	for _, r := range s {
		n += Width(prev, r)
		prev = r
	}
	return n
}
