package alpine

import (
	"archive/tar"
	"bytes"
	"compress/gzip"
	"crypto/sha1"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"slices"
	"strconv"
	"strings"
	"testing"

	"golang.org/x/sys/unix"

	"github.com/lambda-run/Sting/env/store"
	"github.com/lambda-run/Sting/toml"
)

func TestExpandRepositories(t *testing.T) {
	m := "https://dl-cdn.alpinelinux.org/alpine"
	repos, errs, kerr := ExpandRepositories([]string{
		"main",
		"set -default rel=edge",
		"set rel=v3.24",
		"@t https://x.org/${rel}/ testing community",
		"ndx @n file:///srv/repo/APKINDEX.tar.gz",
		"v2 /local/repo/",
	}, m, "3.24", "x86_64")
	if len(errs) != 0 || kerr != nil {
		t.Fatal(errs, kerr)
	}
	want := []Repo{
		{Type: TypeV2, URL: m + "/v3.24/main"},
		{Tag: "@t", Type: TypeV2, URL: "https://x.org/v3.24/testing"},
		{Tag: "@t", Type: TypeV2, URL: "https://x.org/v3.24/community"},
		{Tag: "@n", Type: TypeNDX, URL: "file:///srv/repo/APKINDEX.tar.gz"},
		{Type: TypeV2, URL: "/local/repo"},
	}
	if len(repos) != len(want) {
		t.Fatalf("got %v", repos)
	}
	for i := range want {
		if repos[i] != want[i] {
			t.Errorf("repo %d: %+v, want %+v", i, repos[i], want[i])
		}
	}
	if repos[3].PackageURL("x86_64", "a", "1-r0") != "file:///srv/repo/a-1-r0.apk" || !repos[3].Local() {
		t.Error("ndx package url")
	}
	if repos[0].IndexURL("x86_64") != m+"/v3.24/main/x86_64/APKINDEX.tar.gz" {
		t.Error("index url")
	}
	_, errs, _ = ExpandRepositories([]string{"main", "main", "v3 https://a/b", "foo bar", "${x}", "ndx https://a/b.tar.gz c", "https://a/${nope}", "ndx https://a/P.adb"}, m, "edge", "x86_64")
	got := []string{}
	for _, e := range errs {
		got = append(got, e.Msg)
	}
	wantErrs := []string{
		`"main" is listed twice`,
		`"v3 https://a/b": v3 (Packages.adb) repositories are not supported`,
		`"foo bar" is not a repository (a name, or [v2|ndx] [@tag] url [component…], or set [-default] key=value)`,
		`"${x}": undefined variable "x"`,
		`"ndx https://a/b.tar.gz c" is not a repository (a name, or [v2|ndx] [@tag] url [component…], or set [-default] key=value)`,
		`"https://a/${nope}": undefined variable "nope"`,
		`"ndx https://a/P.adb": v3 (Packages.adb) repositories are not supported`,
	}
	if strings.Join(got, "\n") != strings.Join(wantErrs, "\n") {
		t.Errorf("errors:\n%s", strings.Join(got, "\n"))
	}
	_, _, kerr = ExpandRepositories(nil, m, "edge", "x86_64")
	if kerr == nil || kerr.Error() != "must have between 1 and 32 repositories, got 0" {
		t.Error(kerr)
	}
	if RepositoriesFile([]string{"main", "@t https://x"}, m, "edge") != m+"/edge/main\n@t https://x\n" {
		t.Error("repositories file")
	}
}

func gz(b []byte) []byte {
	var buf bytes.Buffer
	w := gzip.NewWriter(&buf)
	w.Write(b)
	w.Close()
	return buf.Bytes()
}

type tentry struct {
	name, link string
	typ        byte
	data       string
	mode       int64
	pax        map[string]string
}

// tarOf writes entries; end adds the end-of-archive blocks.
func tarOf(t *testing.T, ents []tentry, end bool) []byte {
	var buf bytes.Buffer
	w := tar.NewWriter(&buf)
	for _, e := range ents {
		h := &tar.Header{Name: e.name, Linkname: e.link, Typeflag: e.typ, Size: int64(len(e.data)), Mode: e.mode, Uname: "root", Gname: "root", Format: tar.FormatPAX, PAXRecords: e.pax}
		if e.typ != tar.TypeReg {
			h.Size = 0
		}
		err := w.WriteHeader(h)
		if err != nil {
			t.Fatal(err)
		}
		w.Write([]byte(e.data))
	}
	w.Flush()
	b := buf.Bytes()
	if end {
		b = append(b, make([]byte, 1024)...)
	}
	return b
}

// apkOf builds a 3-member package and its identity.
func apkOf(t *testing.T, control []tentry, data []tentry, datahash string) ([]byte, string) {
	dm := gz(tarOf(t, data, true))
	dh := sha256.Sum256(dm)
	if datahash == "" {
		datahash = hex.EncodeToString(dh[:])
	}
	for i := range control {
		if control[i].name == ".PKGINFO" {
			control[i].data = strings.ReplaceAll(control[i].data, "DATAHASH", datahash)
		}
	}
	cm := gz(tarOf(t, control, false))
	sm := gz(tarOf(t, []tentry{{name: ".SIGN.RSA.x.rsa.pub", typ: tar.TypeReg, data: "sig", mode: 0644}}, false))
	id := sha1.Sum(cm)
	return append(append(sm, cm...), dm...), "Q1" + base64.StdEncoding.EncodeToString(id[:])
}

func testStore(t *testing.T) *store.Store {
	t.Setenv("XDG_CACHE_HOME", t.TempDir())
	t.Setenv("XDG_RUNTIME_DIR", t.TempDir())
	t.Setenv("HOME", t.TempDir())
	st, err := store.Open(store.Options{Store: "disk"}, io.Discard)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { st.Close() })
	return st
}

func TestExtract(t *testing.T) {
	st := testStore(t)
	pkginfo := tentry{name: ".PKGINFO", typ: tar.TypeReg, mode: 0644, data: "pkgname = a\nreplaces = b\ndatahash = DATAHASH\ntriggers = /usr/lib\n"}
	post := tentry{name: ".post-install", typ: tar.TypeReg, mode: 0755, data: "#!/bin/sh\n"}
	data := []tentry{
		{name: ".hidden", typ: tar.TypeReg, mode: 0644, data: "x"},
		{name: "usr/", typ: tar.TypeDir, mode: 0755},
		{name: "usr/bin/", typ: tar.TypeDir, mode: 0755},
		{name: "usr/bin/x", typ: tar.TypeReg, mode: 04755, data: "hello", pax: map[string]string{"APK-TOOLS.checksum.SHA1": strings.Repeat("ab", 20)}},
		{name: "usr/bin/y", typ: tar.TypeLink, link: "usr/bin/x"},
		{name: "usr/bin/z", typ: tar.TypeSymlink, link: "x"},
	}
	b, id := apkOf(t, []tentry{pkginfo, post}, data, "")
	info := &PkgInfo{Name: "a", Version: "1-r0", Arch: "x86_64", Identity: id, Index: []string{"C:" + id, "P:a"}}
	man, stats, err := Extract(st, store.Disk, bytes.NewReader(b), info)
	if err != nil {
		t.Fatal(err)
	}
	if stats.Files != 2 || stats.NewObjects != 2 {
		t.Errorf("stats %+v", stats)
	}
	text, _ := man.Encode()
	s := string(text)
	hello := sha256.Sum256([]byte("hello"))
	for _, want := range []string{
		"pkginfo replaces%20=%20b\npkginfo triggers%20=%20/usr/lib\nscript post-install ",
		"tar f root root 0 0 " + strings.Repeat("ab", 20) + " usr/bin/x\ntar h root root 0 0 " + strings.Repeat("ab", 20) + " usr/bin/y\n",
		"f 4755 5 " + hex.EncodeToString(hello[:]) + " usr/bin/y\n",
		"l 0777 - - usr/bin/z x\n",
	} {
		if !strings.Contains(s, want) {
			t.Errorf("manifest lacks %q:\n%s", want, s)
		}
	}
	if strings.Contains(s, ".hidden") {
		t.Error("top-level dot file kept")
	}
	cases := []struct {
		control []tentry
		data    []tentry
		dh      string
		mutate  func([]byte) []byte
		want    string
	}{
		{[]tentry{pkginfo}, data, strings.Repeat("0", 64), nil, "datahash mismatch"},
		{[]tentry{{name: ".PKGINFO", typ: tar.TypeReg, data: "pkgname = a\n"}}, data, "", nil, "corrupt package (no datahash)"},
		{[]tentry{pkginfo, {name: ".INSTALL", typ: tar.TypeReg, data: "x"}}, data, "", nil, "corrupt package (.INSTALL is not supported)"},
		{[]tentry{pkginfo}, []tentry{{name: "a/../b", typ: tar.TypeReg, data: "x"}}, "", nil, "corrupt package (a/../b: invalid path)"},
		{[]tentry{pkginfo}, []tentry{{name: "a", typ: tar.TypeLink, link: "nope"}}, "", nil, "corrupt package (a: hardlink to a missing entry)"},
		{[]tentry{pkginfo}, data, "", func(b []byte) []byte { return append(b, gz([]byte("x"))...) }, "corrupt package (expected 3 gzip members, found 4)"},
		{[]tentry{pkginfo}, data, "", func(b []byte) []byte { return b[:len(b)-3] }, "corrupt package (gzip: unexpected end of input)"},
	}
	for i, c := range cases {
		b, id := apkOf(t, c.control, c.data, c.dh)
		if c.mutate != nil {
			b = c.mutate(b)
		}
		info := &PkgInfo{Name: "a", Version: "1", Arch: "x86_64", Identity: id}
		_, _, err := Extract(st, store.Disk, bytes.NewReader(b), info)
		if err == nil || err.Error() != c.want {
			t.Errorf("case %d: %v, want %s", i, err, c.want)
		}
	}
	info.Identity = "Q1" + base64.StdEncoding.EncodeToString(make([]byte, 20))
	_, _, err = Extract(st, store.Disk, bytes.NewReader(b), info)
	if err == nil || err.Error() != "identity mismatch" {
		t.Errorf("identity: %v", err)
	}
}

func TestVerifyIndexErrors(t *testing.T) {
	keys, err := Keys("x86_64")
	if err != nil || len(keys) != 3 {
		t.Fatal(err, len(keys))
	}
	sig := gz(tarOf(t, []tentry{{name: ".SIGN.RSA.alpine-devel@lists.alpinelinux.org-6165ee59.rsa.pub", typ: tar.TypeReg, data: "bad"}}, false))
	untrusted := gz(tarOf(t, []tentry{{name: ".SIGN.RSA.other.rsa.pub", typ: tar.TypeReg, data: "bad"}}, false))
	idx := gz(tarOf(t, []tentry{{name: "DESCRIPTION", typ: tar.TypeReg, data: "d"}, {name: "APKINDEX", typ: tar.TypeReg, data: "P:a\n"}}, true))
	noidx := gz(tarOf(t, []tentry{{name: "DESCRIPTION", typ: tar.TypeReg, data: "d"}}, true))
	dot := gz(tarOf(t, []tentry{{name: ".x", typ: tar.TypeReg, data: "d"}}, true))
	cases := []struct {
		in   []byte
		want string
	}{
		{sig, "corrupt index (expected 2 gzip members, found 1)"},
		{slices.Concat(sig, idx, idx), "corrupt index (expected 2 gzip members, found 3)"},
		{slices.Concat(sig, noidx), "corrupt index (no APKINDEX)"},
		{slices.Concat(sig, dot), "corrupt index (dot entry in index)"},
		{slices.Concat(untrusted, idx), "no signature by a trusted key"},
		{slices.Concat(sig, idx), "signature does not verify"},
		{nil, "corrupt index (gzip: unexpected end of input)"},
		{[]byte("junk"), "corrupt index (gzip: corrupt input)"},
	}
	for i, c := range cases {
		_, err := VerifyIndex(bytes.NewReader(c.in), keys)
		if err == nil || err.Error() != c.want {
			t.Errorf("case %d: %v, want %s", i, err, c.want)
		}
	}
}

func TestStoredGzip(t *testing.T) {
	for _, n := range []int{0, 1, 65535, 65536, 200000} {
		data := bytes.Repeat([]byte{'a'}, n)
		g := storedGzip(data)
		if !bytes.HasPrefix(g, []byte{0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 3}) {
			t.Fatal("header")
		}
		r, err := gzip.NewReader(bytes.NewReader(g))
		if err != nil {
			t.Fatal(err)
		}
		out, err := io.ReadAll(r)
		if err != nil || !bytes.Equal(out, data) {
			t.Fatalf("n=%d: %v", n, err)
		}
	}
	if hex.EncodeToString(storedGzip(nil)) != "1f8b08000000000000030100"+"00ffff"+"0000000000000000" {
		t.Errorf("empty: %x", storedGzip(nil))
	}
}

func TestFnmatch(t *testing.T) {
	cases := []struct {
		pat, s string
		ok     bool
	}{
		{"/usr/lib/python3*", "/usr/lib/python3.14", true},
		{"/usr/share/*", "/usr/share/a/b", false},
		{"/lib/modules/*", "/lib/modules/6.1", true},
		{"/etc/[a-c]*", "/etc/bash", true},
		{"/etc/[!a-c]*", "/etc/bash", false},
		{"/a?c", "/a/c", false},
		{"/usr/bin", "/usr/bin", true},
	}
	for _, c := range cases {
		if fnmatch(c.pat, c.s) != c.ok {
			t.Errorf("fnmatch(%q, %q) != %v", c.pat, c.s, c.ok)
		}
	}
}

func TestTarHeader(t *testing.T) {
	b := tarWriteEntry(nil, "p-1.X1"+strings.Repeat("0", 40)+".post-install", 0755, 1700000000, []byte("#!/bin/sh\n"))
	b = tarEnd(b)
	r := tar.NewReader(bytes.NewReader(b))
	h, err := r.Next()
	if err != nil || h.Name != "p-1.X1"+strings.Repeat("0", 40)+".post-install" || h.Mode != 0755 || h.Uname != "root" || h.ModTime.Unix() != 1700000000 {
		t.Fatalf("%v %+v", err, h)
	}
	long := strings.Repeat("n", 120)
	b = tarEnd(tarWriteEntry(nil, long, 0755, 1, []byte("x")))
	h, err = tar.NewReader(bytes.NewReader(b)).Next()
	if err != nil || h.Name != long {
		t.Fatalf("long name: %v %q", err, h.Name)
	}
}

func TestWorld(t *testing.T) {
	w, err := World([]string{"a", "b>1", "a"}, []string{"nix:hello", "b>1"})
	if err != nil || strings.Join(w, " ") != "a b>1 nix:hello bash" {
		t.Fatal(w, err)
	}
	w, _ = World([]string{"bash@edge"}, nil)
	if strings.Join(w, " ") != "bash@edge" {
		t.Fatal(w)
	}
	_, err = World([]string{"a b"}, nil)
	if err == nil || err.Error() != `"a b" is not a package (name[@tag][op version], nix:<attribute> or nix:/nix/store/<hash>-<name>)` {
		t.Fatal(err)
	}
}

func TestWorldInvalid(t *testing.T) {
	for _, s := range []string{"", "nix:", "nix:/nix/store/x", "a b"} {
		_, err := World([]string{"a", s}, nil)
		want := toml.Quote(s) + ` is not a package (name[@tag][op version], nix:<attribute> or nix:/nix/store/<hash>-<name>)`
		if err == nil || err.Error() != want {
			t.Errorf("%q: %v", s, err)
		}
	}
	w, err := World([]string{"nix:hello", "!bash"}, nil)
	if err != nil || strings.Join(w, " ") != "nix:hello !bash" {
		t.Errorf("%v %v", w, err)
	}
}

func TestTooManyRedirects(t *testing.T) {
	n := 0
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		hops, _ := strconv.Atoi(r.URL.Query().Get("n"))
		limit, _ := strconv.Atoi(r.URL.Query().Get("limit"))
		n++
		if hops < limit {
			http.Redirect(w, r, fmt.Sprintf("/?n=%d&limit=%d", hops+1, limit), http.StatusFound)
			return
		}
		w.Write([]byte("ok"))
	}))
	defer srv.Close()
	body, err := fetch(srv.URL + "/?n=0&limit=10")
	if err != nil {
		t.Fatalf("10 redirects: %v", err)
	}
	body.Close()
	_, err = fetch(srv.URL + "/?n=0&limit=11")
	if err == nil || requestError(err) != "too many redirects" {
		t.Fatalf("11 redirects: %v", err)
	}
}

func TestParseMeta(t *testing.T) {
	sum := strings.Repeat("a", 64)
	m, ok := parseMeta([]byte("url u\netag \"x\"\nsha256 " + sum + "\nfetched 5\nfetched 7\nother z\n"))
	if !ok || m.fetched != 7 || m.etag != `"x"` || m.url != "u" {
		t.Errorf("%+v %v", m, ok)
	}
	for _, bad := range []string{"sha256 " + sum + "\nfetched 5\nfetched x\n", "sha256 " + sum + "\nfetched -5\n", "sha256 abc\nfetched 5\n", "fetched 5\n"} {
		_, ok := parseMeta([]byte(bad))
		if ok {
			t.Errorf("accepted %q", bad)
		}
	}
	meta := indexMeta{url: "u", sha256: sum, fetched: 9}
	if string(meta.encode()) != "url u\nsha256 "+sum+"\nfetched 9\n" {
		t.Errorf("%q", meta.encode())
	}
}

func TestDBOrder(t *testing.T) {
	in := &installer{}
	for _, n := range []string{"zlib", "Abc", "abc", "B", "a"} {
		p := ParseRecord([]string{"C:Q1" + base64.StdEncoding.EncodeToString(make([]byte, 20)), "P:" + n, "V:1"})
		in.pkgs = append(in.pkgs, &instPkg{pkg: p})
	}
	var got []string
	for _, p := range in.dbOrder() {
		got = append(got, p.pkg.Name.Name)
	}
	if strings.Join(got, " ") != "a Abc abc B zlib" {
		t.Errorf("%v", got)
	}
}

func TestLongScriptName(t *testing.T) {
	long := strings.Repeat("n", 120)
	b := tarWriteEntry(nil, long, 0755, 1234, []byte("x"))
	if b[156] != 'L' {
		t.Fatalf("no L header")
	}
	if string(b[100:108]) != "0000755\x00" || string(b[136:148]) != "000000002322" {
		t.Errorf("L header mode %q mtime %q", b[100:108], b[136:148])
	}
}

func TestLayerBelowOpaque(t *testing.T) {
	st := testStore(t)
	upper := t.TempDir()
	err := os.MkdirAll(filepath.Join(upper, "etc/sub"), 0755)
	if err != nil {
		t.Fatal(err)
	}
	os.WriteFile(filepath.Join(upper, "etc/a"), []byte("same"), 0644)
	os.WriteFile(filepath.Join(upper, "keep"), []byte("same"), 0644)
	err = unix.Setxattr(filepath.Join(upper, "etc"), "user.overlay.opaque", []byte("y"), 0)
	if err != nil {
		t.Skipf("user xattrs: %v", err)
	}
	in := &installer{st: st, tier: store.Disk, union: store.NewTree(), upper: upper}
	same := sha256.Sum256([]byte("same"))
	for _, e := range []store.Entry{
		{Type: store.TypeDir, Mode: 0755, Path: "etc"},
		{Type: store.TypeDir, Mode: 0755, Path: "etc/sub"},
		{Type: store.TypeFile, Mode: 0644, Size: 4, Sum: same, Path: "etc/a"},
		{Type: store.TypeFile, Mode: 0644, Size: 4, Sum: same, Path: "etc/b"},
		{Type: store.TypeFile, Mode: 0644, Size: 4, Sum: same, Path: "keep"},
	} {
		in.union.Set(e)
	}
	layer, err := in.layerEntries()
	if err != nil {
		t.Fatal(err)
	}
	var got []string
	for p, e := range layer {
		got = append(got, string(e.Type)+" "+p)
	}
	slices.Sort(got)
	if strings.Join(got, ",") != "d etc/sub,f etc/a,o etc" {
		t.Errorf("layer %v", got)
	}
}
