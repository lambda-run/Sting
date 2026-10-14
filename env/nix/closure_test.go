package nix

import (
	"context"
	"crypto/ed25519"
	"crypto/sha256"
	"encoding/base64"
	"errors"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"slices"
	"strconv"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/lambda-run/Sting/env/nix/storepath"
	"github.com/lambda-run/Sting/env/store"
)

// fakeCache is a binary cache and Hydra served by httptest, signing its
// narinfos with its own key.
type fakeCache struct {
	t      *testing.T
	srv    *httptest.Server
	priv   ed25519.PrivateKey
	pub    string
	mu     sync.Mutex
	files  map[string][]byte // path → body
	status map[string]int    // path → status override
	hits   map[string]int
}

func newFakeCache(t *testing.T) *fakeCache {
	pub, priv, err := ed25519.GenerateKey(nil)
	if err != nil {
		t.Fatal(err)
	}
	f := &fakeCache{
		t: t, priv: priv,
		pub:    "test-1:" + base64.StdEncoding.EncodeToString(pub),
		files:  map[string][]byte{"/nix-cache-info": []byte("StoreDir: /nix/store\nWantMassQuery: 1\nPriority: 40\n")},
		status: map[string]int{}, hits: map[string]int{},
	}
	f.srv = httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		f.mu.Lock()
		f.hits[r.URL.Path]++
		body, ok := f.files[r.URL.Path]
		st := f.status[r.URL.Path]
		f.mu.Unlock()
		if strings.HasSuffix(r.URL.Path, "/latest-finished") && st == 0 {
			if r.Header.Get("Accept") != "application/json" {
				w.WriteHeader(500)
				return
			}
			// Hydra redirects trunk to unstable, then to the build.
			http.Redirect(w, r, strings.Replace(r.URL.Path, "/trunk/", "/unstable/", 1)+"x", http.StatusFound)
			return
		}
		if strings.HasSuffix(r.URL.Path, "/latest-finishedx") {
			body, ok = f.files[strings.Replace(strings.TrimSuffix(r.URL.Path, "x"), "/unstable/", "/trunk/", 1)]
		}
		if st != 0 {
			w.WriteHeader(st)
			return
		}
		if !ok {
			w.WriteHeader(404)
			return
		}
		w.Write(body)
	}))
	t.Cleanup(f.srv.Close)
	return f
}

// addPath publishes a store path with a NAR built from nar and the given
// references; mut may change the narinfo before signing.
func (f *fakeCache) addPath(base string, nar []byte, refs []string, mut func(*NarInfo)) {
	sum := sha256.Sum256(nar)
	info := &NarInfo{
		StorePath: "/nix/store/" + base, URL: "nar/" + base + ".nar", Compression: "none",
		NarHash: "sha256:" + storepath.EncodeNix32(sum[:]), NarSize: uint64(len(nar)),
		References: slices.Sorted(slices.Values(refs)),
	}
	if mut != nil {
		mut(info)
	}
	sig := ed25519.Sign(f.priv, []byte(info.Fingerprint()))
	text := "StorePath: " + info.StorePath + "\nURL: " + info.URL + "\nCompression: " + info.Compression +
		"\nNarHash: " + info.NarHash + "\nNarSize: " + strconv.FormatUint(info.NarSize, 10) +
		"\nReferences: " + strings.Join(refs, " ") +
		"\nSig: test-1:" + base64.StdEncoding.EncodeToString(sig) + "\n"
	f.mu.Lock()
	f.files["/"+storepath.HashPart(base)+".narinfo"] = []byte(text)
	f.files["/"+info.URL] = nar
	f.mu.Unlock()
}

func (f *fakeCache) setHydra(attr, base string) {
	f.mu.Lock()
	defer f.mu.Unlock()
	f.files["/job/nixpkgs/trunk/"+attr+".x86_64-linux/latest-finished"] = []byte(`{"id":1,"buildoutputs":{"out":{"path":"/nix/store/` + base + `"}}}`)
}

func (f *fakeCache) requests() int {
	f.mu.Lock()
	defer f.mu.Unlock()
	n := 0
	for _, v := range f.hits {
		n += v
	}
	return n
}

// openStore opens a disk-only store under a temporary HOME.
func openStore(t *testing.T, cache string, keys []string, ttl int) *store.Store {
	t.Helper()
	home := t.TempDir()
	t.Setenv("HOME", home)
	t.Setenv("XDG_CACHE_HOME", filepath.Join(home, ".cache"))
	t.Setenv("XDG_RUNTIME_DIR", filepath.Join(home, "run"))
	st, err := store.Open(store.Options{Store: "disk", Keep: 5, IndexTTL: ttl, NixCache: cache, NixKeys: keys}, io.Discard)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { st.Close() })
	return st
}

func (f *fakeCache) source(t *testing.T, st *store.Store, warn func(string)) *Source {
	t.Helper()
	if warn == nil {
		warn = func(m string) { t.Errorf("unexpected warning %s", m) }
	}
	s, err := NewSource(st, Config{Cache: f.srv.URL, Keys: []string{f.pub}, Arch: "x86_64", TTL: time.Hour}, nil, warn)
	if err != nil {
		t.Fatal(err)
	}
	s.hydraURL = f.srv.URL + "/job/nixpkgs/trunk/"
	return s
}

const (
	baseA = "5z2yp3ysx8476c8g5w25b0smlgkjvaq3-hello-2.12.3"
	baseB = "h4wfwic161kxrr74jlzla5lsm28hgary-glibc-2.44-25"
	baseC = "g60m3aky9f59wgy1gi0y06xwmbw19d6m-xgcc-16.2.0-libgcc"
)

func binNAR(names ...string) []byte {
	parts := []string{"nix-archive-1", "(", "type", "directory", "entry", "(", "name", "bin", "node", "(", "type", "directory"}
	for _, n := range names {
		parts = append(parts, "entry", "(", "name", n, "node", "(", "type", "regular", "executable", "", "contents", n+"\n", ")", ")")
	}
	parts = append(parts, ")", ")", ")")
	return (&narw{}).str(parts...).Bytes()
}

func TestResolveFetch(t *testing.T) {
	f := newFakeCache(t)
	f.addPath(baseA, binNAR("hello", "x"), []string{baseA, baseB}, nil)
	f.addPath(baseB, binNAR("ldd", "x", "y"), []string{baseC}, nil)
	f.addPath(baseC, (&narw{}).str("nix-archive-1").str(file("lib")...).Bytes(), nil, nil)
	f.setHydra("hello", baseA)
	st := openStore(t, f.srv.URL, []string{f.pub}, 3600)
	s := f.source(t, st, nil)
	ctx := context.Background()
	world := []string{"alpine-base", "nix:hello", "bash", "nix:/nix/store/" + baseB}
	cl, err := s.Resolve(ctx, world)
	if err != nil {
		t.Fatal(err)
	}
	_, known := cl.Known()
	if cl.Paths() != 3 || known || cl.Need() == 0 {
		t.Fatalf("paths %d known %v need %d", cl.Paths(), known, cl.Need())
	}
	res, err := cl.Fetch(ctx, store.Disk)
	if err != nil {
		t.Fatal(err)
	}
	if res.Downloaded != 3 || len(res.Pkgs) != 3 || res.Pkgs[0].Label != "/nix/store/"+baseA || res.Pkgs[2].Label != "/nix/store/"+baseB {
		t.Fatalf("%+v", res)
	}
	if !strings.HasPrefix(res.Detail(), "3 paths, 3 downloaded, ") {
		t.Errorf("detail %q", res.Detail())
	}
	var prof []string
	for _, e := range res.Profile {
		prof = append(prof, string(e.Type)+" "+e.Path+" "+e.Target)
	}
	want := []string{
		"d nix/profile ", "d nix/profile/bin ",
		"l nix/profile/bin/hello /nix/store/" + baseA + "/bin/hello",
		"l nix/profile/bin/x /nix/store/" + baseA + "/bin/x",
		"l nix/profile/bin/ldd /nix/store/" + baseB + "/bin/ldd",
		"l nix/profile/bin/y /nix/store/" + baseB + "/bin/y",
	}
	if !slices.Equal(prof, want) {
		t.Errorf("profile\n%q\nwant\n%q", prof, want)
	}
	m, err := st.Manifest(res.Pkgs[0].ID)
	if err != nil {
		t.Fatal(err)
	}
	refs := m.Get("reference")
	if m.Get("source")[0] != "nix" || m.Get("path")[0] != "/nix/store/"+baseA || len(refs) != 1 {
		t.Errorf("manifest meta %+v", m.Meta)
	}

	// Second resolve: every key exists and Hydra is fresh: no request.
	before := f.requests()
	s2 := f.source(t, st, nil)
	cl, err = s2.Resolve(ctx, world)
	if err != nil {
		t.Fatal(err)
	}
	pkgs, known := cl.Known()
	if !known || !slices.Equal(pkgs, res.Pkgs) || cl.Need() != 0 {
		t.Errorf("known %v %+v", known, pkgs)
	}
	res2, err := cl.Fetch(ctx, store.Disk)
	if err != nil || res2.Downloaded != 0 || !slices.Equal(res2.Profile, res.Profile) {
		t.Errorf("%+v %v", res2, err)
	}
	if f.requests() != before {
		t.Errorf("%d requests on a cached resolve", f.requests()-before)
	}
}

func TestResolveErrors(t *testing.T) {
	ctx := context.Background()
	check := func(f *fakeCache, world []string, want string) {
		t.Helper()
		st := openStore(t, f.srv.URL, []string{f.pub}, 3600)
		s := f.source(t, st, nil)
		cl, err := s.Resolve(ctx, world)
		if err == nil {
			_, err = cl.Fetch(ctx, store.Disk)
		}
		want = strings.ReplaceAll(want, "<cache>", f.srv.URL)
		if err == nil || err.Error() != want {
			t.Errorf("%v: %v\nwant %s", world, err, want)
		}
	}
	f := newFakeCache(t)
	check(f, []string{"nix:nope"}, "nix:nope: no finished Hydra build of nixpkgs/trunk/nope.x86_64-linux")
	f.files["/job/nixpkgs/trunk/noout.x86_64-linux/latest-finished"] = []byte(`{"buildoutputs":{}}`)
	check(f, []string{"nix:noout"}, "nix:noout: no finished Hydra build of nixpkgs/trunk/noout.x86_64-linux")
	check(f, []string{"nix:a b"}, `"nix:a b" is not a package (name[@tag][op version], nix:<attribute> or nix:/nix/store/<hash>-<name>)`)
	check(f, []string{"nix:/nix/store/" + baseA}, "/nix/store/"+baseA+": no narinfo in <cache>")

	f.addPath(baseA, binNAR("hello"), []string{baseB}, nil)
	f.addPath(baseB, binNAR("b"), nil, func(i *NarInfo) { i.Compression = "lz4" })
	check(f, []string{"nix:/nix/store/" + baseA}, "/nix/store/"+baseB+`: unsupported compression "lz4"`)
	f.addPath(baseB, binNAR("b"), nil, func(i *NarInfo) { i.NarSize++ })
	check(f, []string{"nix:/nix/store/" + baseA}, "/nix/store/"+baseB+": NarSize mismatch")
	f.addPath(baseB, binNAR("b"), nil, nil)
	f.files["/"+storepath.HashPart(baseB)+".narinfo"] = []byte(strings.Replace(string(f.files["/"+storepath.HashPart(baseB)+".narinfo"]), "Sig: test-1:", "Sig: test-2:", 1))
	check(f, []string{"nix:/nix/store/" + baseA}, "/nix/store/"+baseB+": no valid signature from a trusted key")
	f.files["/"+storepath.HashPart(baseB)+".narinfo"] = []byte("StorePath: /nix/store/" + baseB + "\n")
	check(f, []string{"nix:/nix/store/" + baseA}, "/nix/store/"+baseB+": corrupt narinfo (NarHash missing)")
	f.addPath(baseB, binNAR("b"), nil, nil)
	f.status["/nar/"+baseB+".nar"] = 503
	check(f, []string{"nix:/nix/store/" + baseA}, "<cache>/nar/"+baseB+".nar: HTTP 503")
	delete(f.status, "/nar/"+baseB+".nar")
	f.files["/nix-cache-info"] = []byte("StoreDir: /gnu/store\n")
	check(f, []string{"nix:/nix/store/" + baseA}, `<cache>: StoreDir is "/gnu/store", not /nix/store`)
}

// A stale Hydra answer is used, with a warning, when Hydra fails.
func TestHydraStale(t *testing.T) {
	ctx := context.Background()
	f := newFakeCache(t)
	f.addPath(baseC, (&narw{}).str("nix-archive-1").str(file("lib")...).Bytes(), nil, nil)
	f.setHydra("gcc", baseC)
	st := openStore(t, f.srv.URL, []string{f.pub}, 3600)
	s := f.source(t, st, nil)
	_, err := s.Resolve(ctx, []string{"nix:gcc"})
	if err != nil {
		t.Fatal(err)
	}
	p, fresh := s.FreshHydra("gcc")
	if !fresh || p != "/nix/store/"+baseC {
		t.Errorf("FreshHydra: %q %v", p, fresh)
	}
	meta := filepath.Join(st.CacheDir(), "hydra/gcc.x86_64-linux.json.meta")
	err = os.WriteFile(meta, []byte("fetched "+strconv.FormatInt(time.Now().Add(-3*time.Hour-time.Minute).Unix(), 10)+"\n"), 0o600)
	if err != nil {
		t.Fatal(err)
	}
	_, fresh = s.FreshHydra("gcc")
	if fresh {
		t.Error("FreshHydra: a 3h old answer is fresh")
	}
	_, fresh = s.FreshHydra("nope")
	if fresh {
		t.Error("FreshHydra: no answer is fresh")
	}
	f.status["/job/nixpkgs/trunk/gcc.x86_64-linux/latest-finished"] = 502
	var warned []string
	s = f.source(t, st, func(m string) { warned = append(warned, m) })
	cl, err := s.Resolve(ctx, []string{"nix:gcc"})
	if err != nil || cl.Paths() != 1 {
		t.Fatal(err)
	}
	want := f.srv.URL + "/job/nixpkgs/trunk/gcc.x86_64-linux/latest-finished: HTTP 502; using the answer fetched 3h ago"
	if len(warned) != 1 || warned[0] != want {
		t.Errorf("%q", warned)
	}
}

func TestHydraRefreshOutputAndConfig(t *testing.T) {
	f := newFakeCache(t)
	f.addPath(baseC, binNAR("libgcc"), nil, nil)
	f.addPath(baseA, binNAR("hello"), []string{baseB}, nil)
	f.addPath(baseB, binNAR("libc"), nil, nil)
	f.setHydra("hello", baseC)
	st := openStore(t, f.srv.URL, []string{f.pub}, 3600)
	source := func(ttl time.Duration, keys []string) *Source {
		t.Helper()
		s, err := NewSource(st, Config{Cache: f.srv.URL, Keys: keys, Arch: "x86_64", TTL: ttl}, nil, func(msg string) {
			t.Errorf("unexpected fallback: %s", msg)
		})
		if err != nil {
			t.Fatal(err)
		}
		s.hydraURL = f.srv.URL + "/job/nixpkgs/trunk/"
		return s
	}
	ctx := context.Background()
	world := []string{"nix:hello"}
	s := source(time.Hour, []string{f.pub})
	cl, err := s.Resolve(ctx, world)
	if err != nil || cl.Paths() != 1 {
		t.Fatalf("initial resolve: %v", err)
	}

	f.setHydra("hello", baseA)
	before := f.requests()
	cl, err = source(time.Hour, []string{f.pub}).Resolve(ctx, world)
	if err != nil || cl.Paths() != 1 || f.requests() != before {
		t.Fatalf("fresh answer was not reused: %v", err)
	}
	s = source(0, []string{f.pub})
	cl, err = s.Resolve(ctx, world)
	if err != nil || cl.Paths() != 2 {
		t.Fatalf("expired answer did not switch to the new closure: %v", err)
	}
	_, fresh := s.FreshHydra("hello")
	if fresh {
		t.Fatal("zero TTL reported a fresh answer")
	}
	s = source(time.Hour, []string{f.pub})
	path, fresh := s.FreshHydra("hello")
	if !fresh || path != "/nix/store/"+baseA {
		t.Fatalf("refreshed answer: %q, fresh=%v", path, fresh)
	}
	before = f.requests()
	_, err = source(time.Hour, nil).Resolve(ctx, world)
	if err == nil {
		t.Fatal("cached narinfo ignored the changed trusted keys")
	}
	if f.requests() != before {
		t.Fatal("checking cached signatures made a request")
	}
	canceled, cancel := context.WithCancel(ctx)
	cancel()
	_, err = source(0, []string{f.pub}).Resolve(canceled, world)
	if !errors.Is(err, context.Canceled) {
		t.Fatalf("canceled refresh used its old answer: %v", err)
	}
}

func TestAge(t *testing.T) {
	for d, want := range map[time.Duration]string{0: "0s", 59 * time.Second: "59s", time.Minute: "1m", 119 * time.Minute: "1h", 49 * time.Hour: "2d"} {
		if Age(d) != want {
			t.Errorf("%v: %s", d, Age(d))
		}
	}
}

// Hydra lookups follow up to 10 redirects (section 4.1).
func TestRedirectLimit(t *testing.T) {
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		n, _ := strconv.Atoi(strings.TrimPrefix(r.URL.Path, "/r/"))
		if n == 0 {
			w.Write([]byte("ok"))
			return
		}
		http.Redirect(w, r, "/r/"+strconv.Itoa(n-1), http.StatusFound)
	}))
	defer srv.Close()
	for _, client := range []*http.Client{nil, {}} {
		st := openStore(t, srv.URL, nil, 3600)
		s, err := NewSource(st, Config{Cache: srv.URL, Arch: "x86_64", TTL: time.Hour}, client, nil)
		if err != nil {
			t.Fatal(err)
		}
		b, err := s.getAll(context.Background(), srv.URL+"/r/10", "")
		if err != nil || string(b) != "ok" {
			t.Errorf("10 redirects: %q %v", b, err)
		}
		_, err = s.getAll(context.Background(), srv.URL+"/r/11", "")
		if err == nil || errText(err) != "too many redirects" {
			t.Errorf("11 redirects: %v", err)
		}
	}
}
