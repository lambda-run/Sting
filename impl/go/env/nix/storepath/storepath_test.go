package storepath

import (
	"encoding/hex"
	"os"
	"strings"
	"testing"
)

const vectors = "../../../../../spec/vectors/env/nix/"

// tsv returns the records of a vector TSV file (comment lines skipped).
func tsv(t *testing.T, name string) [][]string {
	t.Helper()
	data, err := os.ReadFile(vectors + name)
	if err != nil {
		t.Fatal(err)
	}
	var rows [][]string
	for line := range strings.SplitSeq(strings.TrimSuffix(string(data), "\n"), "\n") {
		if strings.HasPrefix(line, "#") {
			continue
		}
		rows = append(rows, strings.Split(line, "\t"))
	}
	return rows
}

func TestNix32Vectors(t *testing.T) {
	rows := tsv(t, "nix32.tsv")
	if len(rows) != 15 {
		t.Fatalf("%d rows", len(rows))
	}
	for _, r := range rows {
		b, err := hex.DecodeString(r[0])
		if err != nil {
			t.Fatal(err)
		}
		got := EncodeNix32(b)
		if got != r[1] {
			t.Errorf("encode %s = %q, want %q", r[0], got, r[1])
		}
		dec, err := DecodeNix32(r[1])
		if err != nil || hex.EncodeToString(dec) != r[0] {
			t.Errorf("decode %q = %x, %v; want %s", r[1], dec, err, r[0])
		}
	}
}

func TestNix32Invalid(t *testing.T) {
	rows := tsv(t, "nix32-invalid.tsv")
	if len(rows) != 9 {
		t.Fatalf("%d rows", len(rows))
	}
	for _, r := range rows {
		_, err := DecodeNix32(r[0])
		if err == nil || err.Error() != r[1] {
			t.Errorf("decode %q: %v, want %s", r[0], err, r[1])
		}
	}
}

// Every length round-trips and every encoding length decodes.
func TestNix32RoundTrip(t *testing.T) {
	for n := range 70 {
		b := make([]byte, n)
		for i := range b {
			b[i] = byte(i*37 + n)
		}
		s := EncodeNix32(b)
		if len(s) != Nix32Len(n) {
			t.Fatalf("len %d: %d", n, len(s))
		}
		d, err := DecodeNix32(s)
		if err != nil || string(d) != string(b) {
			t.Fatalf("n=%d: %x %v", n, d, err)
		}
	}
}

func TestBaseAndSpec(t *testing.T) {
	good := []string{
		"5z2yp3ysx8476c8g5w25b0smlgkjvaq3-hello-2.12.3",
		"00000000000000000000000000000000-a",
		"00000000000000000000000000000000-.a",
		"00000000000000000000000000000000-...",
		"00000000000000000000000000000000-+-._?=Az9",
		"00000000000000000000000000000000-" + strings.Repeat("x", 211),
	}
	bad := []string{
		"",
		"5z2yp3ysx8476c8g5w25b0smlgkjvaq3",
		"5z2yp3ysx8476c8g5w25b0smlgkjvaq3-",
		"5z2yp3ysx8476c8g5w25b0smlgkjvaqe-hello",
		"5z2yp3ysx8476c8g5w25b0smlgkjvaq3_hello",
		"5Z2yp3ysx8476c8g5w25b0smlgkjvaq3-hello",
		"00000000000000000000000000000000-.",
		"00000000000000000000000000000000-..",
		"00000000000000000000000000000000-.-x",
		"00000000000000000000000000000000-..-x",
		"00000000000000000000000000000000-a/b",
		"00000000000000000000000000000000-a b",
		"00000000000000000000000000000000-" + strings.Repeat("x", 212),
	}
	for _, b := range good {
		if !ValidBase(b) {
			t.Errorf("%q rejected", b)
		}
	}
	for _, b := range bad {
		if ValidBase(b) {
			t.Errorf("%q accepted", b)
		}
	}
	specs := map[string]Spec{
		"nix:hello":        {Text: "nix:hello", Attr: "hello"},
		"nix:python3.pkgs": {Text: "nix:python3.pkgs", Attr: "python3.pkgs"},
		"nix:_a+b-c":       {Text: "nix:_a+b-c", Attr: "_a+b-c"},
		"nix:/nix/store/5z2yp3ysx8476c8g5w25b0smlgkjvaq3-hello-2.12.3": {
			Text: "nix:/nix/store/5z2yp3ysx8476c8g5w25b0smlgkjvaq3-hello-2.12.3",
			Base: "5z2yp3ysx8476c8g5w25b0smlgkjvaq3-hello-2.12.3",
		},
	}
	for in, want := range specs {
		got, ok := ParseSpec(in)
		if !ok || got != want {
			t.Errorf("%q: %+v %v", in, got, ok)
		}
	}
	for _, in := range []string{"hello", "nix:", "nix:.a", "nix:-a", "nix:a b", "nix:/nix/store/x", "nix:/nix/store/5z2yp3ysx8476c8g5w25b0smlgkjvaq3-hello/bin"} {
		_, ok := ParseSpec(in)
		if ok {
			t.Errorf("%q accepted", in)
		}
	}
}
