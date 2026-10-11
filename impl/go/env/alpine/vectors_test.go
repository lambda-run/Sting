package alpine

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/lambda-run/Sting/env/store"
)

// The manifest vector family (spec/vectors/env/README.md "manifests"):
// package manifests and ids of the pinned .apk files of apk/packages.tsv,
// and an env built from them with env.scripts = false. STING_GEN_VECTORS=1
// writes the files; otherwise the test compares against them. The .apk
// files are fetched by URL (the test is skipped without network).

const vecDir = "../../../../spec/vectors/env"

type vecPkg struct {
	arch, url, sum, identity string
}

func readPackagesTSV(t *testing.T) []vecPkg {
	b, err := os.ReadFile(filepath.Join(vecDir, "apk/packages.tsv"))
	if err != nil {
		t.Fatal(err)
	}
	var out []vecPkg
	for _, l := range strings.Split(strings.TrimSpace(string(b)), "\n") {
		if strings.HasPrefix(l, "#") {
			continue
		}
		f := strings.Split(l, "\t")
		out = append(out, vecPkg{arch: f[0], url: f[1], sum: f[3], identity: f[5]})
	}
	return out
}

func fetchURL(t *testing.T, u string) []byte {
	resp, err := http.Get(u)
	if err != nil {
		t.Skipf("network: %v", err)
	}
	defer resp.Body.Close()
	if resp.StatusCode != 200 {
		t.Skipf("%s: HTTP %d", u, resp.StatusCode)
	}
	b, err := io.ReadAll(resp.Body)
	if err != nil {
		t.Skipf("network: %v", err)
	}
	return b
}

// vecFile compares (or, generating, writes) one vector file.
func vecFile(t *testing.T, gen bool, rel string, data []byte) {
	p := filepath.Join(vecDir, "manifests/apk", rel)
	if gen {
		err := os.MkdirAll(filepath.Dir(p), 0755)
		if err == nil {
			err = os.WriteFile(p, data, 0644)
		}
		if err != nil {
			t.Fatal(err)
		}
		return
	}
	want, err := os.ReadFile(p)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(want, data) {
		t.Errorf("%s differs from the vector", rel)
	}
}

// indexRecord returns the record lines of the package with C: identity,
// from the vector file (or, generating, from the live index).
func indexRecord(t *testing.T, gen bool, p vecPkg, label string) []string {
	rel := p.arch + "/" + label + ".index"
	if !gen {
		b, err := os.ReadFile(filepath.Join(vecDir, "manifests/apk", rel))
		if err != nil {
			t.Fatal(err)
		}
		return strings.Split(strings.TrimSuffix(string(b), "\n"), "\n")
	}
	keys, err := Keys(p.arch)
	if err != nil {
		t.Fatal(err)
	}
	idx := fetchURL(t, "https://dl-cdn.alpinelinux.org/alpine/v3.24/main/"+p.arch+"/APKINDEX.tar.gz")
	text, err := VerifyIndex(bytes.NewReader(idx), keys)
	if err != nil {
		t.Fatal(err)
	}
	for _, rec := range strings.Split(string(text), "\n\n") {
		lines := strings.Split(strings.Trim(rec, "\n"), "\n")
		for _, l := range lines {
			if l == "C:"+p.identity {
				vecFile(t, gen, rel, []byte(strings.Join(lines, "\n")+"\n"))
				return lines
			}
		}
	}
	t.Fatalf("%s: not in the live index", label)
	return nil
}

func TestManifestVectors(t *testing.T) {
	gen := os.Getenv("STING_GEN_VECTORS") == "1"
	t.Setenv("XDG_CACHE_HOME", t.TempDir())
	t.Setenv("XDG_RUNTIME_DIR", t.TempDir())
	t.Setenv("HOME", t.TempDir())
	st, err := store.Open(store.Options{Store: "disk"}, io.Discard)
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	var tsv strings.Builder
	tsv.WriteString("# arch\tlabel\tmanifest id\n")
	recs := map[string][]string{}
	ids := map[string]string{}
	var x86 []string
	for _, p := range readPackagesTSV(t) {
		file := p.url[strings.LastIndexByte(p.url, '/')+1:]
		label := strings.TrimSuffix(file, ".apk")
		body := fetchURL(t, p.url)
		s := sha256.Sum256(body)
		if hex.EncodeToString(s[:]) != p.sum {
			t.Fatalf("%s: SHA-256 differs from packages.tsv", p.url)
		}
		lines := indexRecord(t, gen, p, label)
		rec := ParseRecord(lines)
		if rec == nil {
			t.Fatalf("%s: bad record", label)
		}
		info := &PkgInfo{Name: rec.Name.Name, Version: rec.Version, Arch: rec.Arch, Identity: p.identity, Index: lines}
		man, _, err := Extract(st, store.Disk, bytes.NewReader(body), info)
		if err != nil {
			t.Fatalf("%s: %v", label, err)
		}
		text, err := man.Encode()
		if err != nil {
			t.Fatal(err)
		}
		id, err := st.PutManifest(man)
		if err != nil {
			t.Fatal(err)
		}
		vecFile(t, gen, p.arch+"/"+label, text)
		fmt.Fprintf(&tsv, "%s\t%s\t%s\n", p.arch, label, id)
		if p.arch == "x86_64" {
			recs[label] = lines
			ids[label] = id
			x86 = append(x86, label)
		}
	}
	vecFile(t, gen, "packages.tsv", []byte(tsv.String()))

	// An env with env.scripts = false over the x86_64 fixtures whose
	// dependencies they satisfy.
	world := []string{"alpine-baselayout-data", "alpine-keys", "ca-certificates-bundle", "musl"}
	opts := Options{Arch: "x86_64", Alpine: "3.24", Mirror: "https://dl-cdn.alpinelinux.org/alpine", Repositories: []string{"main"}, Packages: world}
	envText, repos, err := envInputs(opts, world)
	if err != nil {
		t.Fatal(err)
	}
	var index strings.Builder
	for _, l := range x86 {
		index.WriteString(strings.Join(recs[l], "\n") + "\n\n")
	}
	db := NewDatabase("x86_64")
	db.AddRepository(repos[0].URL, "", true)
	err = db.LoadRepositoryIndex(0, index.String())
	if err != nil {
		t.Fatal(err)
	}
	db.FinishOpen()
	res := db.InstallWorld(world)
	if !res.OK {
		t.Fatalf("solver: %v %v", res.Stdout, res.Stderr)
	}
	var pkgIDs []string
	for _, c := range res.Changes {
		pkgIDs = append(pkgIDs, ids[c.NewPkg.String()])
	}
	a, err := assemble(st, store.Disk, db, opts, res, pkgIDs, nil, nil, envText, io.Discard)
	if err != nil {
		t.Fatal(err)
	}
	envBytes, err := a.env.Encode()
	if err != nil {
		t.Fatal(err)
	}
	treeText, err := a.tree.Encode()
	if err != nil {
		t.Fatal(err)
	}
	layer, err := st.Manifest(a.env.Layer)
	if err != nil {
		t.Fatal(err)
	}
	layerText, err := layer.Encode()
	if err != nil {
		t.Fatal(err)
	}
	vecFile(t, gen, "env-scripts-false/env", envBytes)
	vecFile(t, gen, "env-scripts-false/layer", layerText)
	vecFile(t, gen, "env-scripts-false/tree", treeText)
	vecFile(t, gen, "env-scripts-false/ids", []byte(fmt.Sprintf("env %s\nbuild-key %s\nlayer %s\ntree %s\n", a.envID, a.env.BuildKey(), a.env.Layer, a.env.Tree)))
	tr, err := store.TreeFromManifest(a.tree)
	if err != nil {
		t.Fatal(err)
	}
	for _, f := range []string{"lib/apk/db/installed", "lib/apk/db/scripts.tar.gz", "lib/apk/db/triggers", "etc/apk/world"} {
		e, ok := tr.Get(f)
		if !ok {
			t.Fatalf("%s missing", f)
		}
		b, err := os.ReadFile(st.ObjectPath(store.Disk, e.Sum, e.Mode))
		if err != nil {
			t.Fatal(err)
		}
		vecFile(t, gen, "env-scripts-false/"+filepath.Base(f), b)
	}
}
