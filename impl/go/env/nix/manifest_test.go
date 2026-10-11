package nix

import (
	"bytes"
	"flag"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/lambda-run/Sting/env/nix/storepath"
	"github.com/lambda-run/Sting/env/store"
)

var update = flag.Bool("update", false, "rewrite spec/vectors/env/manifests/nix from the NARs of nar.tsv")

const manifestVectors = "../../../../spec/vectors/env/manifests/"

// TestManifestVectors builds the Nix package manifest of each NAR of
// nar.tsv and compares its text with manifests/nix/<base> and its id with
// manifests/nix.tsv (the C build reproduces both byte for byte).
func TestManifestVectors(t *testing.T) {
	var ids strings.Builder
	ids.WriteString("# store path base\tpackage manifest id\n")
	for _, r := range tsv(t, "nar.tsv") {
		base := r[0]
		body := fetch(t, "https://cache.nixos.org/"+r[1])
		data, err := os.ReadFile(vectors + "narinfo/" + storepath.HashPart(base) + ".narinfo")
		if err != nil {
			t.Fatal(err)
		}
		info, err := ParseNarInfo(data, base)
		if err != nil {
			t.Fatal(err)
		}
		u, err := Unpack(bytes.NewReader(body), info, hashPut)
		if err != nil {
			t.Fatal(err)
		}
		text, err := Manifest(info, u.Entries).Encode()
		if err != nil {
			t.Fatal(err)
		}
		id := store.ID(text)
		ids.WriteString(base + "\t" + id + "\n")
		file := filepath.Join(manifestVectors, "nix", base)
		if *update {
			err = os.MkdirAll(filepath.Dir(file), 0o755)
			if err == nil {
				err = os.WriteFile(file, text, 0o644)
			}
			if err != nil {
				t.Fatal(err)
			}
			continue
		}
		want, err := os.ReadFile(file)
		if err != nil {
			t.Fatal(err)
		}
		if !bytes.Equal(text, want) {
			t.Errorf("%s: manifest differs from %s", base, file)
		}
	}
	file := filepath.Join(manifestVectors, "nix.tsv")
	if *update {
		err := os.WriteFile(file, []byte(ids.String()), 0o644)
		if err != nil {
			t.Fatal(err)
		}
		return
	}
	want, err := os.ReadFile(file)
	if err != nil {
		t.Fatal(err)
	}
	if string(want) != ids.String() {
		t.Errorf("ids:\n%s\nwant\n%s", ids.String(), want)
	}
}
