package nix

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

const vectors = "../../../../spec/vectors/env/nix/"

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

// narinfoBase returns the StorePath base of a narinfo file.
func narinfoBase(t *testing.T, data []byte) string {
	t.Helper()
	for l := range strings.SplitSeq(string(data), "\n") {
		v, ok := strings.CutPrefix(l, "StorePath: /nix/store/")
		if ok {
			return v
		}
	}
	t.Fatal("no StorePath")
	return ""
}

func TestFingerprintVectors(t *testing.T) {
	rows := tsv(t, "fingerprints.tsv")
	if len(rows) != 9 {
		t.Fatalf("%d rows", len(rows))
	}
	for _, r := range rows {
		data, err := os.ReadFile(vectors + r[0])
		if err != nil {
			t.Fatal(err)
		}
		n, err := ParseNarInfo(data, narinfoBase(t, data))
		if err != nil {
			t.Fatalf("%s: %v", r[0], err)
		}
		fp := n.Fingerprint()
		if fp != r[2] {
			t.Errorf("%s: fingerprint\n%s\nwant\n%s", r[0], fp, r[2])
		}
		keys, ok := ParseKeys(strings.Split(r[1], " "))
		if !ok {
			t.Fatalf("%s: keys %q", r[0], r[1])
		}
		got := n.Verify(keys)
		if (got && r[3] != "true") || (!got && r[3] != "false") {
			t.Errorf("%s: verified %v, want %s", r[0], got, r[3])
		}
	}
}

func TestNarInfoFields(t *testing.T) {
	files, err := filepath.Glob(vectors + "narinfo/*.narinfo")
	if err != nil || len(files) != 6 {
		t.Fatalf("%v %v", files, err)
	}
	data, err := os.ReadFile(vectors + "narinfo/5z2yp3ysx8476c8g5w25b0smlgkjvaq3.narinfo")
	if err != nil {
		t.Fatal(err)
	}
	n, err := ParseNarInfo(data, "5z2yp3ysx8476c8g5w25b0smlgkjvaq3-hello-2.12.3")
	if err != nil {
		t.Fatal(err)
	}
	if n.URL != "nar/1k684wya73qd387kbf1pdpzb986qalk7c7jbnh6ib5846i6q18yc.nar.zst" || n.Compression != "zstd" ||
		!n.HasFileSize || n.FileSize != 76021 || !n.HasFileHash || n.NarSize != 279592 ||
		len(n.References) != 2 || n.References[1] != "h4wfwic161kxrr74jlzla5lsm28hgary-glibc-2.44-25" || len(n.Sigs) != 1 {
		t.Errorf("%+v", n)
	}
	_, err = ParseNarInfo(data, "5z2yp3ysx8476c8g5w25b0smlgkjvaq3-hello-2.12.4")
	if err == nil || err.Error() != "StorePath is /nix/store/5z2yp3ysx8476c8g5w25b0smlgkjvaq3-hello-2.12.3" {
		t.Errorf("mismatch: %v", err)
	}
	// libgcc has no References line: none.
	data, err = os.ReadFile(vectors + "narinfo/g60m3aky9f59wgy1gi0y06xwmbw19d6m.narinfo")
	if err != nil {
		t.Fatal(err)
	}
	n, err = ParseNarInfo(data, "g60m3aky9f59wgy1gi0y06xwmbw19d6m-xgcc-16.2.0-libgcc")
	if err != nil || len(n.References) != 0 {
		t.Errorf("%+v %v", n, err)
	}
}

func TestNarInfoErrors(t *testing.T) {
	const base = "5z2yp3ysx8476c8g5w25b0smlgkjvaq3-hello-2.12.3"
	const h = "sha256:1k684wya73qd387kbf1pdpzb986qalk7c7jbnh6ib5846i6q18yc"
	ok := "StorePath: /nix/store/" + base + "\nURL: nar/x\nNarHash: " + h + "\nNarSize: 5\n"
	cases := []struct{ text, want string }{
		{ok + "Foo\n", "expecting ': ' at line 5"},
		{ok + "\n", "expecting ': ' at line 5"},
		{ok + "Foo: x", `expecting '\n' at line 5`},
		{"FileHash: sha256:abc\n" + ok, "bad hash at line 1"},
		{"NarHash: md5:" + h[7:] + "\n" + ok, "bad hash at line 1"},
		{"FileSize: -1\n" + ok, "invalid FileSize at line 1"},
		{"FileSize: \n" + ok, "invalid FileSize at line 1"},
		{ok + "NarSize: 18446744073709551616\n", "invalid NarSize at line 5"},
		{ok + "NarSize: +5\n", "invalid NarSize at line 5"},
		{ok + "References: " + base + "\nReferences: " + base + "\n", "extra References at line 6"},
		{ok + "References: x\n", "bad reference at line 5"},
		{ok + "Sig: nocolon\n", "bad signature at line 5"},
		{ok + "Sig: :AAAA\n", "bad signature at line 5"},
		{ok + "Sig: k:AA\n", "bad signature at line 5"},
		{ok + "Sig: k:AAA\r\n", "bad signature at line 5"},
		{"URL: x\nNarHash: " + h + "\nNarSize: 5\n", "StorePath missing"},
		{"StorePath: /nix/store/" + base + "\nURL: x\nNarSize: 5\n", "NarHash missing"},
		{"StorePath: /nix/store/" + base + "\nURL: \nNarHash: " + h + "\nNarSize: 5\n", "URL missing"},
		{"StorePath: /nix/store/" + base + "\nURL: x\nNarHash: " + h + "\n", "NarSize missing or zero"},
		{ok + "NarSize: 0\n", "NarSize missing or zero"},
		{"StorePath: /nix/store/" + base + "x\nURL: x\nNarHash: " + h + "\nNarSize: 5\n", "StorePath is /nix/store/" + base + "x"},
	}
	for _, c := range cases {
		_, err := ParseNarInfo([]byte(c.text), base)
		if err == nil || err.Error() != c.want {
			t.Errorf("%q: %v, want %s", c.text, err, c.want)
		}
	}
	// Accepted: empty References (twice), empty Compression, unknown keys,
	// a value with ": " in it.
	n, err := ParseNarInfo([]byte(ok+"References: \nReferences: \nCompression: \nX-Y: a: b\nSig: k:AAAA\n"), base)
	if err != nil || n.Compression != "bzip2" || len(n.References) != 0 || len(n.Sigs) != 1 {
		t.Errorf("%+v %v", n, err)
	}
}

func TestParseKeys(t *testing.T) {
	_, ok := ParseKeys([]string{"cache.nixos.org-1:6NCHdD59X431o0gWypbMrAURkbJ16ZPMQFGspcDShjY="})
	if !ok {
		t.Error("default key rejected")
	}
	for _, k := range []string{"", ":6NCHdD59X431o0gWypbMrAURkbJ16ZPMQFGspcDShjY=", "a:AAAA", "a:6NCHdD59X431o0gWypbMrAURkbJ16ZPMQFGspcDShjY"} {
		_, ok = ParseKeys([]string{k})
		if ok {
			t.Errorf("%q accepted", k)
		}
	}
}
