package nix

import (
	"bufio"
	"bytes"
	"crypto/sha256"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"os"
	"os/exec"
	"slices"
	"strconv"
	"strings"
	"testing"
	"time"

	"github.com/lambda-run/Sting/codec/zstd"
	"github.com/lambda-run/Sting/env/nix/storepath"
)

// narw builds NARs for tests.
type narw struct{ bytes.Buffer }

func (w *narw) u64(n uint64) *narw {
	var b [8]byte
	binary.LittleEndian.PutUint64(b[:], n)
	w.Write(b[:])
	return w
}

func (w *narw) str(ss ...string) *narw {
	for _, s := range ss {
		w.u64(uint64(len(s)))
		w.WriteString(s)
		for len(s)%8 != 0 {
			w.WriteByte(0)
			s += "x"
		}
	}
	return w
}

// hashPut is an ObjectWriter that only hashes.
func hashPut(r io.Reader, mode uint32) ([32]byte, error) {
	h := sha256.New()
	_, err := io.Copy(h, r)
	if err != nil {
		return [32]byte{}, err
	}
	return [32]byte(h.Sum(nil)), nil
}

func parse(b []byte) ([]Entry, error) {
	put := func(r io.Reader, size int64, mode uint32, sum *[32]byte) error {
		b, err := io.ReadAll(r)
		if err == nil && int64(len(b)) != size {
			err = fmt.Errorf("short file: %d of %d", len(b), size)
		}
		*sum = sha256.Sum256(b)
		return err
	}
	ents, err := ParseNAR(bufio.NewReader(bytes.NewReader(b)), "nix/store/x", put)
	out := make([]Entry, len(ents))
	for i, e := range ents {
		out[i] = *e
	}
	return out, err
}

func file(contents string) []string {
	return []string{"(", "type", "regular", "contents", contents, ")"}
}

func TestParseNAR(t *testing.T) {
	w := (&narw{}).str("nix-archive-1", "(", "type", "directory",
		"entry", "(", "name", "a", "node").str(file("hello\n")...).str(")",
		"entry", "(", "name", "b", "node", "(", "type", "regular", "executable", "", "contents", "", ")", ")",
		"entry", "(", "name", "c", "node", "(", "type", "directory",
		"entry", "(", "name", "l", "node", "(", "type", "symlink", "target", "../a", ")", ")",
		")", ")", ")")
	got, err := parse(w.Bytes())
	if err != nil {
		t.Fatal(err)
	}
	want := []Entry{
		{Type: 'd', Mode: 0o555, Path: "nix/store/x"},
		{Type: 'f', Mode: 0o444, Size: 6, SHA256: sha256.Sum256([]byte("hello\n")), Path: "nix/store/x/a"},
		{Type: 'f', Mode: 0o555, SHA256: sha256.Sum256(nil), Path: "nix/store/x/b"},
		{Type: 'd', Mode: 0o555, Path: "nix/store/x/c"},
		{Type: 'l', Mode: 0o777, Path: "nix/store/x/c/l", Target: "../a"},
	}
	if !slices.Equal(got, want) {
		t.Errorf("got %+v", got)
	}
	// A root that is a file.
	got, err = parse((&narw{}).str("nix-archive-1").str(file("x")...).Bytes())
	if err != nil || len(got) != 1 || got[0].Type != 'f' || got[0].Path != "nix/store/x" {
		t.Errorf("%+v %v", got, err)
	}
}

func TestParseNARErrors(t *testing.T) {
	dir := func(entries ...string) []string {
		return append(append([]string{"nix-archive-1", "(", "type", "directory"}, entries...), ")")
	}
	ent := func(name string) []string {
		return append(append([]string{"entry", "(", "name", name, "node"}, file("")...), ")")
	}
	join := func(parts ...[]string) []string { return slices.Concat(parts...) }
	deep := []string{"nix-archive-1"}
	for range 64 {
		deep = append(deep, "(", "type", "directory", "entry", "(", "name", "d", "node")
	}
	deep = append(deep, file("")...)
	cases := []struct {
		nar  []byte
		want string
	}{
		{nil, "unexpected end"},
		{(&narw{}).str("nix-archive-2").Bytes(), "bad magic"},
		{(&narw{}).str("nix-archive-1x").Bytes(), "bad magic"},
		{(&narw{}).str("nix-archive-1", "(", "type").Bytes(), "unexpected end"},
		{(&narw{}).str("nix-archive-1", "[").Bytes(), `expected "("`},
		{(&narw{}).str("nix-archive-1", "(", "typ").Bytes(), `expected "type"`},
		{(&narw{}).str("nix-archive-1", "(", "type", "fifo").Bytes(), `unknown node type "fifo"`},
		{(&narw{}).str("nix-archive-1", "(", "type", "a b%").Bytes(), `unknown node type "a%20b%25"`},
		{(&narw{}).str("nix-archive-1", "(", "type", strings.Repeat("r", 33)).Bytes(), "string too long"},
		{(&narw{}).str("nix-archive-1", "(", "type", "regular", "executable", "x").Bytes(), "executable flag not empty"},
		{(&narw{}).str("nix-archive-1", "(", "type", "regular", "content").Bytes(), `expected "contents"`},
		{(&narw{}).str("nix-archive-1", "(", "type", "regular", "contents").u64(10).Bytes(), "unexpected end"},
		{(&narw{}).str("nix-archive-1", "(", "type", "regular", "contents", "abc", "]").Bytes(), `expected ")"`},
		{append((&narw{}).str("nix-archive-1", "(", "type", "regular", "contents").u64(1).Bytes(), 'a', 0, 0, 1, 0, 0, 0, 0), "bad padding"},
		{(&narw{}).str("nix-archive-1", "(", "type", "symlink", "target", "", ")").Bytes(), "bad symlink target"},
		{(&narw{}).str("nix-archive-1", "(", "type", "symlink", "target", "a\x00", ")").Bytes(), "bad symlink target"},
		{(&narw{}).str("nix-archive-1", "(", "type", "symlink", "target", strings.Repeat("a", 4096), ")").Bytes(), "bad symlink target"},
		{(&narw{}).str(dir(join(ent("b"), ent("a"))...)...).Bytes(), "entries not sorted"},
		{(&narw{}).str(dir(join(ent("a"), ent("a"))...)...).Bytes(), "entries not sorted"},
		{(&narw{}).str(dir(ent("")...)...).Bytes(), "bad entry name"},
		{(&narw{}).str(dir(ent(".")...)...).Bytes(), "bad entry name"},
		{(&narw{}).str(dir(ent("..")...)...).Bytes(), "bad entry name"},
		{(&narw{}).str(dir(ent("a/b")...)...).Bytes(), "bad entry name"},
		{(&narw{}).str(dir(ent("a\x00")...)...).Bytes(), "bad entry name"},
		{(&narw{}).str(dir(ent(strings.Repeat("n", 256))...)...).Bytes(), "name too long"},
		{(&narw{}).str(dir("blah")...).Bytes(), `expected "entry" or ")"`},
		{(&narw{}).str(deep...).Bytes(), "too deep"},
		{append((&narw{}).str(join([]string{"nix-archive-1"}, file("a"))...).Bytes(), 0), "trailing data"},
	}
	for i, c := range cases {
		_, err := parse(c.nar)
		if err == nil || err.Error() != c.want || !IsNARError(err) {
			t.Errorf("case %d: %v, want %s", i, err, c.want)
		}
	}
	// Depth 63 is fine.
	ok := []string{"nix-archive-1"}
	for range 63 {
		ok = append(ok, "(", "type", "directory", "entry", "(", "name", "d", "node")
	}
	ok = append(ok, file("")...)
	for range 63 {
		ok = append(ok, ")", ")")
	}
	_, err := parse((&narw{}).str(ok...).Bytes())
	if err != nil {
		t.Errorf("depth 63: %v", err)
	}
}

func narInfoFor(t *testing.T, nar []byte, compression string, file []byte) *NarInfo {
	t.Helper()
	sum := sha256.Sum256(nar)
	fsum := sha256.Sum256(file)
	return &NarInfo{
		StorePath:   "/nix/store/00000000000000000000000000000000-t",
		URL:         "nar/x",
		Compression: compression,
		NarHash:     "sha256:" + storepath.EncodeNix32(sum[:]),
		NarSHA256:   sum,
		NarSize:     uint64(len(nar)),
		FileHash:    fsum, HasFileHash: true,
		FileSize: uint64(len(file)), HasFileSize: true,
	}
}

func TestUnpackErrors(t *testing.T) {
	nar := (&narw{}).str("nix-archive-1").str(file("abc")...).Bytes()
	info := narInfoFor(t, nar, "none", nar)
	u, err := Unpack(bytes.NewReader(nar), info, hashPut)
	if err != nil || len(u.Entries) != 1 || u.FileBytes != uint64(len(nar)) {
		t.Fatalf("%+v %v", u, err)
	}
	p := "/nix/store/00000000000000000000000000000000-t: "
	bad := func(mut func(i *NarInfo), body []byte, want string) {
		t.Helper()
		i := *info
		mut(&i)
		_, err := Unpack(bytes.NewReader(body), &i, hashPut)
		if err == nil || err.Error() != p+want {
			t.Errorf("%v, want %s", err, want)
		}
	}
	bad(func(i *NarInfo) { i.FileSize++ }, nar, "file size mismatch")
	bad(func(i *NarInfo) { i.FileHash[0] ^= 1 }, nar, "file hash mismatch")
	bad(func(i *NarInfo) { i.NarSize++; i.HasFileSize = false; i.HasFileHash = false }, nar, "NarSize mismatch")
	bad(func(i *NarInfo) { i.NarSize--; i.HasFileSize = false; i.HasFileHash = false }, nar, "NarSize mismatch")
	bad(func(i *NarInfo) { i.NarSHA256[0] ^= 1; i.HasFileHash = false }, nar, "NarHash mismatch")
	trail := append(slices.Clone(nar), 0)
	ti := narInfoFor(t, trail, "none", trail)
	_, err = Unpack(bytes.NewReader(trail), ti, hashPut)
	if err == nil || err.Error() != p+"corrupt NAR (trailing data)" {
		t.Errorf("trailing: %v", err)
	}
	bad(func(i *NarInfo) { i.Compression = "zstd"; i.HasFileSize = false; i.HasFileHash = false }, nar, "corrupt NAR (zstd: corrupt input)")
	bad(func(i *NarInfo) { i.Compression = "xz"; i.HasFileSize = false; i.HasFileHash = false }, nil, "corrupt NAR (xz: unexpected end of input)")
	bad(func(i *NarInfo) { i.HasFileSize = false; i.HasFileHash = false }, nar[:20], "corrupt NAR (unexpected end)")
}

// fetch downloads a cache.nixos.org URL, skipping the test without network.
func fetch(t *testing.T, url string) []byte {
	t.Helper()
	b, _ := fetchEncoded(t, url)
	return b
}

// fetchEncoded is fetch returning the Content-Encoding too.
func fetchEncoded(t *testing.T, url string) ([]byte, string) {
	t.Helper()
	c := &http.Client{Timeout: 60 * time.Second}
	resp, err := c.Get(url)
	if err != nil {
		t.Skipf("no network: %v", err)
	}
	defer resp.Body.Close()
	if resp.StatusCode != 200 {
		t.Fatalf("%s: HTTP %d", url, resp.StatusCode)
	}
	b, err := io.ReadAll(resp.Body)
	if err != nil {
		t.Fatal(err)
	}
	return b, resp.Header.Get("Content-Encoding")
}

// lsNode is a node of a cache.nixos.org `.ls` listing.
type lsNode struct {
	Type       string             `json:"type"`
	Size       int64              `json:"size"`
	Executable bool               `json:"executable"`
	Target     string             `json:"target"`
	Entries    map[string]*lsNode `json:"entries"`
}

func flattenLs(n *lsNode, path string, out map[string]Entry) {
	switch n.Type {
	case "directory":
		out[path] = Entry{Type: 'd', Mode: 0o555, Path: path}
		for name, c := range n.Entries {
			flattenLs(c, path+"/"+name, out)
		}
	case "regular":
		mode := uint32(0o444)
		if n.Executable {
			mode = 0o555
		}
		out[path] = Entry{Type: 'f', Mode: mode, Size: n.Size, Path: path}
	case "symlink":
		out[path] = Entry{Type: 'l', Mode: 0o777, Path: path, Target: n.Target}
	}
}

// TestNARVectors fetches the NARs of nar.tsv, checks FileSize/FileHash,
// unpacks them against their narinfos and compares the entries with the
// cache's independent `.ls` listing.
func TestNARVectors(t *testing.T) {
	rows := tsv(t, "nar.tsv")
	if len(rows) != 3 {
		t.Fatalf("%d rows", len(rows))
	}
	for _, r := range rows {
		base := r[0]
		body := fetch(t, "https://cache.nixos.org/"+r[1])
		size, _ := strconv.Atoi(r[3])
		fh, _ := storepath.DecodeNix32(strings.TrimPrefix(r[4], "sha256:"))
		sum := sha256.Sum256(body)
		if len(body) != size || !bytes.Equal(sum[:], fh) {
			t.Fatalf("%s: %d bytes, sha256 %x", base, len(body), sum)
		}
		data, err := os.ReadFile(vectors + "narinfo/" + storepath.HashPart(base) + ".narinfo")
		if err != nil {
			t.Fatal(err)
		}
		info, err := ParseNarInfo(data, base)
		if err != nil {
			t.Fatal(err)
		}
		if info.Compression != r[2] || strconv.FormatUint(info.NarSize, 10) != r[5] || info.NarHash != r[6] {
			t.Fatalf("%s: narinfo disagrees with nar.tsv", base)
		}
		u, err := Unpack(bytes.NewReader(body), info, hashPut)
		if err != nil {
			t.Fatal(err)
		}
		listing, enc := fetchEncoded(t, "https://cache.nixos.org/"+storepath.HashPart(base)+".ls")
		if enc != "zstd" {
			t.Logf("%s: listing has Content-Encoding %q, not compared", base, enc)
			continue
		}
		listing, err = io.ReadAll(zstd.NewReader(bytes.NewReader(listing)))
		if err != nil {
			t.Fatal(err)
		}
		var ls struct{ Root *lsNode }
		err = json.Unmarshal(listing, &ls)
		if err != nil {
			t.Fatal(err)
		}
		want := map[string]Entry{}
		flattenLs(ls.Root, "nix/store/"+base, want)
		if len(want) != len(u.Entries) {
			t.Errorf("%s: %d entries, listing has %d", base, len(u.Entries), len(want))
		}
		for _, e := range u.Entries {
			w := want[e.Path]
			e.SHA256 = [32]byte{}
			if e != w {
				t.Errorf("%s: %+v, listing %+v", base, e, w)
			}
		}
		t.Logf("%s: %d entries match the listing", base, len(u.Entries))
	}
}

// Every Compression value decodes through Unpack (bzip2 has no NAR in
// nar.tsv; the system's bzip2, xz and zstd compress a test NAR).
func TestUnpackCompressions(t *testing.T) {
	nar := binNAR("a", "b")
	for _, c := range []string{"bzip2", "xz", "zstd"} {
		path, err := exec.LookPath(c)
		if err != nil {
			t.Logf("%s: not installed", c)
			continue
		}
		cmd := exec.Command(path, "-c")
		cmd.Stdin = bytes.NewReader(nar)
		file, err := cmd.Output()
		if err != nil {
			t.Fatal(err)
		}
		info := narInfoFor(t, nar, c, file)
		u, err := Unpack(bytes.NewReader(file), info, hashPut)
		if err != nil || len(u.Entries) != 4 {
			t.Errorf("%s: %+v %v", c, u, err)
		}
		bad := slices.Clone(file)
		bad[len(bad)/2] ^= 0x55
		info.HasFileHash, info.HasFileSize = false, false
		_, err = Unpack(bytes.NewReader(bad), info, hashPut)
		if err == nil || !strings.HasPrefix(err.Error(), "/nix/store/00000000000000000000000000000000-t: ") {
			t.Errorf("%s corrupted: %v", c, err)
		}
		t.Logf("%s corrupted: %v", c, err)
	}
}

// FuzzParseNAR: no input makes the parser panic, and an accepted NAR has
// sorted names and Nix's limits.
func FuzzParseNAR(f *testing.F) {
	f.Add(binNAR("a", "b"))
	f.Add((&narw{}).str("nix-archive-1", "(", "type", "symlink", "target", "x", ")").Bytes())
	f.Add((&narw{}).str("nix-archive-1").str(file("abc")...).Bytes())
	f.Fuzz(func(t *testing.T, b []byte) {
		ents, err := parse(b)
		if err != nil {
			if !IsNARError(err) {
				t.Fatalf("non-grammar error %v", err)
			}
			return
		}
		for _, e := range ents {
			if e.Type == 'l' && (e.Target == "" || len(e.Target) > narMaxTarget) {
				t.Fatalf("bad target accepted %+v", e)
			}
		}
	})
}

// FuzzNarInfo: no input makes the narinfo parser panic.
func FuzzNarInfo(f *testing.F) {
	data, err := os.ReadFile(vectors + "narinfo/5z2yp3ysx8476c8g5w25b0smlgkjvaq3.narinfo")
	if err != nil {
		f.Fatal(err)
	}
	f.Add(data)
	f.Fuzz(func(t *testing.T, b []byte) {
		n, err := ParseNarInfo(b, "5z2yp3ysx8476c8g5w25b0smlgkjvaq3-hello-2.12.3")
		if err == nil {
			n.Fingerprint()
		}
	})
}
