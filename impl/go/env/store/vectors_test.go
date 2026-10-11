package store

import (
	"bytes"
	"encoding/hex"
	"flag"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
)

var update = flag.Bool("update", false, "regenerate the expected files of spec/vectors/env/store from this build")

const vecDir = "../../../../spec/vectors/env/store"

// readVec parses a .in file: blocks separated by "---" lines, each
// "kind K", "meta KEY HEX…" and "entry T MODE SIZE SHA HEXPATH [HEXTARGET]"
// lines, where "=" is an empty field.
func readVec(t *testing.T, path string) []*Manifest {
	b, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	unhexField := func(s string) string {
		if s == "=" {
			return ""
		}
		v, err := hex.DecodeString(s)
		if err != nil {
			t.Fatalf("%s: bad hex %q", path, s)
		}
		return string(v)
	}
	var out []*Manifest
	for _, block := range strings.Split(string(b), "---\n") {
		m := &Manifest{}
		for _, l := range strings.Split(strings.TrimSuffix(block, "\n"), "\n") {
			f := strings.Split(l, " ")
			switch f[0] {
			case "kind":
				m.Kind = f[1]
			case "meta":
				me := Meta{Key: f[1]}
				for _, x := range f[2:] {
					me.Fields = append(me.Fields, unhexField(x))
				}
				m.Meta = append(m.Meta, me)
			case "entry":
				e := Entry{Type: f[1][0]}
				mode, ok := parseMode(f[2])
				if !ok {
					t.Fatalf("%s: bad mode in %q", path, l)
				}
				e.Mode = mode
				if f[3] != "-" {
					e.Size, _ = strconv.ParseInt(f[3], 10, 64)
					parseSum(f[4], &e.Sum)
				}
				e.Path = unhexField(f[5])
				if len(f) > 6 {
					e.Target = unhexField(f[6])
				}
				m.Entries = append(m.Entries, e)
			default:
				t.Fatalf("%s: bad line %q", path, l)
			}
		}
		out = append(out, m)
	}
	return out
}

// envFromMeta maps metadata lines onto an Env through its text.
func envFromMeta(t *testing.T, m *Manifest) *Env {
	text := appendMeta([]byte("sting-env-v1\n"), m.Meta)
	e, err := ParseEnv(text)
	if err != nil {
		t.Fatalf("env: %v\n%s", err, text)
	}
	return e
}

func checkVec(t *testing.T, path string, want []byte) {
	if *update {
		err := os.WriteFile(path, want, 0644)
		if err != nil {
			t.Fatal(err)
		}
		return
	}
	got, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(got, want) {
		t.Errorf("%s differs:\n got %q\nwant %q", path, want, got)
	}
}

func vecCases(t *testing.T, family string) []string {
	ins, err := filepath.Glob(filepath.Join(vecDir, family, "*.in"))
	if err != nil || len(ins) == 0 {
		t.Fatalf("no %s vectors", family)
	}
	return ins
}

func TestVectorManifests(t *testing.T) {
	for _, in := range vecCases(t, "manifests") {
		base := strings.TrimSuffix(in, ".in")
		ms := readVec(t, in)
		text, err := ms[0].Encode()
		if err != nil {
			t.Fatalf("%s: %v", in, err)
		}
		back, err := ParseManifest(text)
		if err != nil {
			t.Fatalf("%s: parse: %v", in, err)
		}
		again, _ := back.Encode()
		if !bytes.Equal(again, text) {
			t.Errorf("%s: parse/encode does not round-trip", in)
		}
		checkVec(t, base+".txt", text)
		checkVec(t, base+".id", []byte(ID(text)+"\n"))
	}
}

func TestVectorApply(t *testing.T) {
	for _, in := range vecCases(t, "apply") {
		base := strings.TrimSuffix(in, ".in")
		tr := NewTree()
		for _, m := range readVec(t, in) {
			_, err := m.Encode()
			if err != nil {
				t.Fatalf("%s: %v", in, err)
			}
			err = tr.Apply(m)
			if err != nil {
				t.Fatalf("%s: %v", in, err)
			}
		}
		text, err := tr.Manifest().Encode()
		if err != nil {
			t.Fatalf("%s: %v", in, err)
		}
		checkVec(t, base+".txt", text)
		checkVec(t, base+".id", []byte(ID(text)+"\n"))
	}
}

func TestVectorEnv(t *testing.T) {
	for _, in := range vecCases(t, "env") {
		base := strings.TrimSuffix(in, ".in")
		e := envFromMeta(t, readVec(t, in)[0])
		text, err := e.Encode()
		if err != nil {
			t.Fatalf("%s: %v", in, err)
		}
		checkVec(t, base+".txt", text)
		checkVec(t, base+".id", []byte(ID(text)+"\n"))
		checkVec(t, base+".key", []byte(e.BuildKey()+"\n"))
	}
}

func tsv(t *testing.T, name string) [][]string {
	b, err := os.ReadFile(filepath.Join(vecDir, name))
	if err != nil {
		t.Fatal(err)
	}
	var rows [][]string
	for _, l := range strings.Split(strings.TrimSuffix(string(b), "\n"), "\n") {
		if !strings.HasPrefix(l, "#") {
			rows = append(rows, strings.Split(l, "\t"))
		}
	}
	return rows
}

func TestVectorEsc(t *testing.T) {
	for _, r := range tsv(t, "esc.tsv") {
		in, _ := hex.DecodeString(r[0])
		want, _ := hex.DecodeString(r[1])
		got := Esc(string(in))
		if got != string(want) {
			t.Errorf("esc(%q) = %q, want %q", in, got, want)
		}
		back, ok := unesc(got)
		if !ok || back != string(in) {
			t.Errorf("unesc(%q) = %q %v", got, back, ok)
		}
	}
}

func TestVectorFmt(t *testing.T) {
	for _, r := range tsv(t, "fmtsize.tsv") {
		n, _ := strconv.ParseInt(r[0], 10, 64)
		got := FmtSize(n)
		if got != r[1] {
			t.Errorf("FmtSize(%d) = %q, want %q", n, got, r[1])
		}
	}
	for _, r := range tsv(t, "duration.tsv") {
		n, _ := strconv.ParseInt(r[0], 10, 64)
		got := FmtDuration(n)
		if got != r[1] {
			t.Errorf("FmtDuration(%d) = %q, want %q", n, got, r[1])
		}
	}
}

func TestVectorRefNames(t *testing.T) {
	for _, r := range tsv(t, "refnames.tsv") {
		err := ValidRefName(r[0])
		got := "ok"
		if err != nil {
			got = err.Error()
		}
		if got != r[1] {
			t.Errorf("ValidRefName(%q) = %q, want %q", r[0], got, r[1])
		}
	}
}

func TestVectorRAMName(t *testing.T) {
	for _, r := range tsv(t, "ramname.tsv") {
		got := RAMName(r[0])
		if got != r[1] {
			t.Errorf("RAMName(%q) = %q, want %q", r[0], got, r[1])
		}
	}
}
