package shell

import (
	"bytes"
	"slices"
	"testing"
)

func scanAll(chunks [][]byte) (string, []int) {
	sc := newScanner("00ff00ff00ff00ff")
	var out bytes.Buffer
	var st []int
	for _, c := range chunks {
		sc.feed(c, func(b []byte) { out.Write(b) }, func(s int) { st = append(st, s) })
	}
	out.Write(sc.tail)
	return out.String(), st
}

const bar = "\x1b]6973;00ff00ff00ff00ff;"

func TestScannerSplitEverywhere(t *testing.T) {
	stream := "hello\x1b[31mred" + bar + "0\x07after" + bar + "130\x07\x1b]0;title\x07end"
	wantOut := "hello\x1b[31mredafter\x1b]0;title\x07end"
	wantSt := []int{0, 130}
	for split := range len(stream) + 1 {
		out, st := scanAll([][]byte{[]byte(stream[:split]), []byte(stream[split:])})
		if out != wantOut || !slices.Equal(st, wantSt) {
			t.Fatalf("split %d: out %q st %v", split, out, st)
		}
	}
	var bytewise [][]byte
	for i := range len(stream) {
		bytewise = append(bytewise, []byte{stream[i]})
	}
	out, st := scanAll(bytewise)
	if out != wantOut || !slices.Equal(st, wantSt) {
		t.Fatalf("bytewise: out %q st %v", out, st)
	}
}

func TestScannerRejectsLookalikes(t *testing.T) {
	cases := []string{
		"\x1b]6973;wrongnonce000000;0\x07", // other nonce
		bar + "\x07",                       // no status
		bar + "1234\x07",                   // too many digits
		bar + "1x\x07",                     // not a number
		"\x1b]697",                         // prefix cut by EOF
		"\x1b\x1b]6973;00ff00ff00ff00ff;9", // partial at EOF
	}
	for _, c := range cases {
		out, st := scanAll([][]byte{[]byte(c)})
		if out != c || len(st) != 0 {
			t.Fatalf("%q: out %q st %v", c, out, st)
		}
	}
	out, st := scanAll([][]byte{[]byte("\x1b" + bar + "7\x07")})
	if out != "\x1b" || !slices.Equal(st, []int{7}) {
		t.Fatalf("ESC before barrier: %q %v", out, st)
	}
}
