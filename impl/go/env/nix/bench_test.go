package nix

import (
	"bytes"
	"context"
	"io"
	"io/fs"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/lambda-run/Sting/codec/zstd"
	"github.com/lambda-run/Sting/env/store"
)

// removeTree removes a directory holding Nix trees, whose directories are
// read-only (0555).
func removeTree(t *testing.T, dir string) {
	filepath.WalkDir(dir, func(p string, d fs.DirEntry, err error) error {
		if err == nil && d.IsDir() {
			os.Chmod(p, 0o700)
		}
		return nil
	})
	err := os.RemoveAll(dir)
	if err != nil {
		t.Error(err)
	}
}

// TestLiveClosure resolves and fetches a real closure from
// cache.nixos.org into a store on /dev/shm and reports throughput. It runs
// only with STING_NIX_LIVE set to a space-separated world, e.g.
// STING_NIX_LIVE="nix:hello nix:ripgrep", then materializes the tree of
// the Nix packages and the profile and runs the commands of STING_NIX_RUN
// (separated by ";") chrooted into it in a user namespace.
func TestLiveClosure(t *testing.T) {
	world := os.Getenv("STING_NIX_LIVE")
	if world == "" {
		t.Skip("STING_NIX_LIVE not set")
	}
	dir, err := os.MkdirTemp("/dev/shm", "sting-nix-live-")
	if err != nil {
		t.Fatal(err)
	}
	defer removeTree(t, dir)
	t.Setenv("HOME", dir)
	t.Setenv("XDG_CACHE_HOME", dir+"/cache")
	t.Setenv("XDG_RUNTIME_DIR", dir+"/run")
	keys := []string{"cache.nixos.org-1:6NCHdD59X431o0gWypbMrAURkbJ16ZPMQFGspcDShjY="}
	st, err := store.Open(store.Options{Store: "disk", Keep: 5, IndexTTL: 3600, NixCache: "https://cache.nixos.org", NixKeys: keys}, os.Stderr)
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	src, err := NewSource(st, Config{Cache: "https://cache.nixos.org", Keys: keys, Arch: "x86_64", TTL: time.Hour}, nil, func(m string) { t.Log(m) })
	if err != nil {
		t.Fatal(err)
	}
	ctx := context.Background()
	t0 := time.Now()
	cl, err := src.Resolve(ctx, strings.Fields(world))
	if err != nil {
		t.Fatal(err)
	}
	t1 := time.Now()
	nar := cl.Need()
	res, err := cl.Fetch(ctx, store.Disk)
	if err != nil {
		t.Fatal(err)
	}
	t2 := time.Now()
	t.Logf("resolve %v: %d paths; fetch+decode+verify+extract %v: %d downloaded, %s compressed, %s NAR; %.1f MB/s NAR, %.1f MB/s compressed",
		t1.Sub(t0), cl.Paths(), t2.Sub(t1), res.Downloaded, store.FmtSize(res.Bytes), store.FmtSize(nar),
		float64(nar)/t2.Sub(t1).Seconds()/1e6, float64(res.Bytes)/t2.Sub(t1).Seconds()/1e6)
	for _, e := range res.Profile {
		t.Logf("profile %c %s %s", e.Type, e.Path, e.Target)
	}

	// The tree of the Nix packages plus the profile, materialized and run
	// in a chroot inside a user namespace.
	tree := store.NewTree()
	for _, p := range res.Pkgs {
		m, err := st.Manifest(p.ID)
		if err != nil {
			t.Fatal(err)
		}
		err = tree.Apply(m)
		if err != nil {
			t.Fatal(err)
		}
	}
	for _, e := range res.Profile {
		tree.Set(e)
	}
	id, err := st.PutManifest(tree.Manifest())
	if err != nil {
		t.Fatal(err)
	}
	t3 := time.Now()
	root, err := st.Materialize(id, store.Disk)
	if err != nil {
		t.Fatal(err)
	}
	t.Logf("tree %s: %d entries, materialized in %v at %s", id, tree.Len(), time.Since(t3), root)
	// STING_NIX_RUN: commands separated by ";" run in the tree.
	for cmd := range strings.SplitSeq(os.Getenv("STING_NIX_RUN"), ";") {
		args := strings.Fields(cmd)
		if len(args) == 0 {
			continue
		}
		out, err := exec.Command("unshare", append([]string{"-r", "chroot", root}, args...)...).CombinedOutput()
		t.Logf("$ %s\n%s(err %v)", strings.Join(args, " "), out, err)
	}
}

// TestLiveUnpackSpeed downloads one NAR (STING_NIX_NAR = base of a
// zstd-compressed path) into memory, then times zstd decoding alone and
// the whole Unpack (decode, NarHash, parse, object hashing and writes to
// a /dev/shm store).
func TestLiveUnpackSpeed(t *testing.T) {
	base := os.Getenv("STING_NIX_NAR")
	if base == "" {
		t.Skip("STING_NIX_NAR not set")
	}
	dir, err := os.MkdirTemp("/dev/shm", "sting-nix-speed-")
	if err != nil {
		t.Fatal(err)
	}
	defer removeTree(t, dir)
	t.Setenv("HOME", dir)
	t.Setenv("XDG_CACHE_HOME", dir+"/cache")
	t.Setenv("XDG_RUNTIME_DIR", dir+"/run")
	keys := []string{"cache.nixos.org-1:6NCHdD59X431o0gWypbMrAURkbJ16ZPMQFGspcDShjY="}
	st, err := store.Open(store.Options{Store: "disk", Keep: 5, IndexTTL: 3600, NixCache: "https://cache.nixos.org", NixKeys: keys}, os.Stderr)
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	src, err := NewSource(st, Config{Cache: "https://cache.nixos.org", Keys: keys, Arch: "x86_64", TTL: time.Hour}, nil, func(string) {})
	if err != nil {
		t.Fatal(err)
	}
	ctx := context.Background()
	info, err := src.narinfo(ctx, base)
	if err != nil {
		t.Fatal(err)
	}
	t0 := time.Now()
	body, err := src.getAll(ctx, "https://cache.nixos.org/"+info.URL, "")
	if err != nil {
		t.Fatal(err)
	}
	dl := time.Since(t0)
	best := func(f func() error) time.Duration {
		var b time.Duration
		for i := range 5 {
			s := time.Now()
			err := f()
			if err != nil {
				t.Fatal(err)
			}
			d := time.Since(s)
			if i == 0 || d < b {
				b = d
			}
		}
		return b
	}
	dec := best(func() error {
		_, err := io.Copy(io.Discard, zstd.NewReader(bytes.NewReader(body)))
		return err
	})
	put := func(r io.Reader, mode uint32) ([32]byte, error) {
		o, err := st.PutObject(store.Disk, r, mode)
		return o.Sum, err
	}
	var files int
	full := best(func() error {
		u, err := Unpack(bytes.NewReader(body), info, put)
		if err == nil {
			files = len(u.Entries)
		}
		return err
	})
	discard := func(r io.Reader, mode uint32) ([32]byte, error) {
		_, err := io.Copy(io.Discard, r)
		return [32]byte{}, err
	}
	bare := best(func() error {
		_, err := Unpack(bytes.NewReader(body), info, discard)
		return err
	})
	hashed := best(func() error {
		_, err := Unpack(bytes.NewReader(body), info, hashPut)
		return err
	})
	mb := float64(info.NarSize) / 1e6
	t.Logf("Unpack without object writes: %v = %.0f MB/s; with object hashing only: %v = %.0f MB/s", bare, mb/bare.Seconds(), hashed, mb/hashed.Seconds())
	t.Logf("%s: %s compressed (download %v), %s NAR, %d entries", base, store.FmtSize(int64(len(body))), dl, store.FmtSize(int64(info.NarSize)), files)
	t.Logf("zstd decode only: %v = %.0f MB/s; Unpack (decode+NarHash+FileHash+parse+objects): %v = %.0f MB/s", dec, mb/dec.Seconds(), full, mb/full.Seconds())
}
