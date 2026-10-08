package store

import (
	"errors"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"
)

// Refetch writes the objects of a package manifest into tier t again,
// fetching and verifying the package from its source (spec/env.md 2.8).
type Refetch func(s *Store, t Tier, pkg *Manifest) error

var (
	sourcesMu sync.Mutex
	sources   = map[string]Refetch{}
)

// RegisterSource registers the re-fetcher for package manifests whose
// "source" line is name ("alpine", "nix"); a later call replaces it.
func RegisterSource(name string, fn Refetch) {
	sourcesMu.Lock()
	sources[name] = fn
	sourcesMu.Unlock()
}

func source(name string) Refetch {
	sourcesMu.Lock()
	defer sourcesMu.Unlock()
	return sources[name]
}

// Use is a loaded env: its tree materialized in Tier at Path and held by
// a temp root until Release.
type Use struct {
	Env    *Env
	EnvID  string
	TreeID string
	Path   string
	Tier   Tier
	s      *Store
	root   string
	once   sync.Once
}

// Release removes the temp root (once).
func (u *Use) Release() {
	u.once.Do(func() { u.s.dropRoot(u.root) })
}

// rootPath is roots/<pid>-<starttime>-<env id> in tier t.
func (s *Store) rootPath(t Tier, envID string) string {
	return filepath.Join(s.root[t], "roots", self()+"-"+envID)
}

// takeRoot creates (or shares, within this process) a temp root.
func (s *Store) takeRoot(t Tier, envID string) (string, error) {
	p := s.rootPath(t, envID)
	s.rootsMu.Lock()
	defer s.rootsMu.Unlock()
	if s.roots[p] == 0 {
		f, err := os.OpenFile(p, os.O_WRONLY|os.O_CREATE, 0644)
		if err != nil {
			return "", err
		}
		f.Close()
	}
	s.roots[p]++
	return p, nil
}

func (s *Store) dropRoot(p string) {
	s.rootsMu.Lock()
	defer s.rootsMu.Unlock()
	s.roots[p]--
	if s.roots[p] <= 0 {
		delete(s.roots, p)
		os.Remove(p)
	}
}

// touch sets a tree's mtime to now (its LRU time).
func touch(path string) {
	now := time.Now()
	_ = os.Chtimes(path, now, now)
}

// objKey identifies an object.
type objKey struct {
	sum  [32]byte
	mode uint32
}

// objects returns the distinct objects of a manifest's f entries (and,
// for package manifests, its script objects) in entry order.
func objects(m *Manifest) []Entry {
	seen := make(map[objKey]bool, len(m.Entries))
	var out []Entry
	add := func(e Entry) {
		k := objKey{e.Sum, e.Mode}
		if !seen[k] {
			seen[k] = true
			out = append(out, e)
		}
	}
	for i := range m.Entries {
		if m.Entries[i].Type == TypeFile {
			add(m.Entries[i])
		}
	}
	for i := range m.Meta {
		f := m.Meta[i].Fields
		if m.Meta[i].Key == "script" && len(f) == 3 {
			var e Entry
			if parseSum(f[1], &e.Sum) {
				e.Type, e.Mode = TypeFile, 0755
				e.Size, _ = strconv.ParseInt(f[2], 10, 64)
				add(e)
			}
		}
	}
	return out
}

func blocks4k(n int64) int64 { return (n + 4095) / 4096 * 4096 }

// Need is Σ ⌈size/4096⌉×4096 over the tree's objects absent from the
// RAM tier (spec/env.md section 2.8).
func (s *Store) Need(m *Manifest) int64 {
	return needOf(s.absent(RAM, objects(m)))
}

func needOf(objs []Entry) int64 {
	var n int64
	for i := range objs {
		n += blocks4k(objs[i].Size)
	}
	return n
}

// Load makes env id's tree usable (spec/env.md section 2.8): the RAM
// tree when resident; else, when it fits, its missing objects copied into
// the RAM tier and the tree materialized there; else the tree
// materialized in the disk tier. The returned Use holds a temp root.
func (s *Store) Load(envID string) (*Use, error) {
	e, err := s.Env(envID)
	if err != nil {
		return nil, err
	}
	s.Begin()
	defer s.End()
	u := &Use{Env: e, EnvID: envID, TreeID: e.Tree, s: s}
	var m *Manifest
	var objs []Entry
	if s.HasRAM() {
		u.root, err = s.takeRoot(RAM, envID)
		if err != nil {
			return nil, err
		}
		if s.Resident(RAM, e.Tree) {
			return s.used(u, RAM), nil
		}
		m, err = s.TreeManifest(e.Tree)
		if err != nil {
			u.Release()
			return nil, err
		}
		objs = objects(m)
		miss := s.absent(RAM, objs)
		checked := false
		fits, err := s.makeRoom(func() int64 {
			if checked {
				miss = s.absent(RAM, objs) // eviction may have removed some
			}
			checked = true
			return needOf(miss)
		})
		if err == nil && fits {
			err = s.fill(e, envID, m, objs, miss, RAM)
			if err != nil {
				u.Release()
				return nil, err
			}
			return s.used(u, RAM), nil
		}
		u.Release()
		if err != nil {
			return nil, err
		}
		u = &Use{Env: e, EnvID: envID, TreeID: e.Tree, s: s}
	}
	u.root, err = s.takeRoot(Disk, envID)
	if err != nil {
		return nil, err
	}
	if !s.Resident(Disk, e.Tree) {
		if m == nil {
			m, err = s.TreeManifest(e.Tree)
		}
		if err == nil {
			if objs == nil {
				objs = objects(m)
			}
			err = s.fill(e, envID, m, objs, s.absent(Disk, objs), Disk)
		}
		if err != nil {
			u.Release()
			return nil, err
		}
	}
	return s.used(u, Disk), nil
}

// fill puts the objects miss of the tree into tier t and materializes it
// there, once more when an object vanished in between (the RAM eviction
// of another process runs without the exclusive lock).
func (s *Store) fill(e *Env, envID string, m *Manifest, objs, miss []Entry, t Tier) error {
	var err error
	for range 2 {
		err = s.ensureObjects(e, envID, miss, t)
		if err != nil {
			return err
		}
		_, err = s.materializeManifest(e.Tree, m, t)
		var me *missingObject
		if !errors.As(err, &me) {
			return err
		}
		miss = s.absent(t, objs)
	}
	return err
}

func (s *Store) used(u *Use, t Tier) *Use {
	u.Tier = t
	u.Path = s.TreePath(t, u.TreeID)
	touch(u.Path)
	return u
}

// ensureObjects puts the objects miss (absent from tier t) into t: copied
// from the other tier, or re-fetched from their package's source.
func (s *Store) ensureObjects(e *Env, envID string, miss []Entry, t Tier) error {
	if len(miss) == 0 {
		return nil
	}
	other := Disk
	if t == Disk {
		other = RAM
	}
	nowhere := s.absent(other, miss)
	if len(nowhere) > 0 {
		err := s.refetch(e, envID, nowhere, t)
		if err != nil {
			return err
		}
	}
	gone := make(map[objKey]bool, len(nowhere))
	for _, o := range nowhere {
		gone[objKey{o.Sum, o.Mode}] = true
	}
	copyList := make([]Entry, 0, len(miss)-len(nowhere))
	for _, o := range miss {
		if !gone[objKey{o.Sum, o.Mode}] {
			copyList = append(copyList, o)
		}
	}
	return s.copyAll(other, t, copyList)
}

// copyAll copies objects between tiers on Workers goroutines.
func (s *Store) copyAll(from, to Tier, list []Entry) error {
	if len(list) == 0 {
		return nil
	}
	var (
		wg   sync.WaitGroup
		mu   sync.Mutex
		next int
		ferr error
	)
	for range min(Workers, len(list)) {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for {
				mu.Lock()
				if next == len(list) || ferr != nil {
					mu.Unlock()
					return
				}
				o := list[next]
				next++
				mu.Unlock()
				_, _, err := s.copyObject(from, to, o.Sum, o.Mode)
				if err != nil {
					mu.Lock()
					if ferr == nil {
						ferr = err
					}
					mu.Unlock()
				}
			}
		}()
	}
	wg.Wait()
	return ferr
}

// pkgManifests returns the package manifests of an env: its own, or for
// a committed env those of its first built ancestor.
func (s *Store) pkgManifests(e *Env) ([]*Manifest, error) {
	for depth := 0; e.Committed(); depth++ {
		if depth > 1<<16 {
			return nil, errors.New("env parent chain does not end")
		}
		var err error
		e, err = s.Env(e.Parent)
		if err != nil {
			return nil, err
		}
	}
	ms := make([]*Manifest, 0, len(e.Pkgs))
	for _, p := range e.Pkgs {
		m, err := s.Manifest(p.ID)
		if err != nil {
			return nil, err
		}
		ms = append(ms, m)
	}
	return ms, nil
}

// refetch re-fetches the packages that hold the missing objects.
func (s *Store) refetch(e *Env, envID string, missing []Entry, t Tier) error {
	miss := func(o Entry) error {
		return errors.New("object " + o.Object() + " is missing (needed by env " + envID + ")")
	}
	pkgs, err := s.pkgManifests(e)
	if err != nil {
		return err
	}
	want := map[string]bool{}
	for _, o := range missing {
		want[o.Object()] = true
	}
	var todo []*Manifest
	for _, m := range pkgs {
		hit := false
		for _, o := range objects(m) {
			if want[o.Object()] {
				hit = true
				delete(want, o.Object())
			}
		}
		if hit {
			todo = append(todo, m)
		}
	}
	for _, o := range missing {
		if want[o.Object()] {
			return miss(o)
		}
	}
	for _, m := range todo {
		src := m.Get("source")
		var fn Refetch
		if len(src) == 1 {
			fn = source(src[0])
		}
		if fn == nil {
			for _, o := range objects(m) {
				_, ok := s.HasObject(o.Sum, o.Mode)
				if !ok {
					return miss(o)
				}
			}
			continue
		}
		err := fn(s, t, m)
		if err != nil {
			return err
		}
	}
	other := Disk
	if t == Disk {
		other = RAM
	}
	for _, o := range missing {
		rel := objRel(o.Sum, o.Mode)
		if s.hasObject(t, rel) {
			continue
		}
		if !s.hasObject(other, rel) {
			return miss(o)
		}
		_, _, err := s.copyObject(other, t, o.Sum, o.Mode)
		if err != nil {
			return err
		}
	}
	return nil
}

// capacity is min(env.ram_store_max, U + f_bavail × f_bsize).
func (s *Store) capacity(u int64) int64 {
	var st syscall.Statfs_t
	c := s.ramMax
	if syscall.Statfs(s.root[RAM], &st) == nil {
		c = min(c, u+int64(st.Bavail)*int64(st.Bsize))
	}
	return c
}

// RAMUsage returns U and the capacity of the RAM tier (for /env).
func (s *Store) RAMUsage() (used, capacity int64) {
	u := s.usage()
	return u, s.capacity(u)
}

// MakeRoom applies the fit rule of spec/env.md section 2.8 for need more
// bytes in the RAM tier, evicting RAM trees without a live root (least
// recently used first) and RAM objects with one link whose disk copy
// exists until it fits; it reports whether it fits.
func (s *Store) MakeRoom(need int64) (bool, error) {
	return s.makeRoom(func() int64 { return need })
}

// makeRoom is MakeRoom with the need recomputed at every check (eviction
// can remove objects a tree needs).
func (s *Store) makeRoom(needFn func() int64) (bool, error) {
	if !s.HasRAM() {
		return false, nil
	}
	s.fitMu.Lock()
	defer s.fitMu.Unlock()
	u := s.usage()
	if u+needFn() <= s.capacity(u) {
		return true, nil
	}
	held := s.heldTrees(RAM)
	type cand struct {
		id    string
		mtime int64
	}
	var cands []cand
	ents, _ := os.ReadDir(filepath.Join(s.root[RAM], "trees"))
	for _, d := range ents {
		if !d.IsDir() || !ValidID(d.Name()) || held[d.Name()] {
			continue
		}
		var st syscall.Stat_t
		if syscall.Lstat(filepath.Join(s.root[RAM], "trees", d.Name()), &st) == nil {
			cands = append(cands, cand{d.Name(), st.Mtim.Nano()})
		}
	}
	sort.Slice(cands, func(i, j int) bool { return cands[i].mtime < cands[j].mtime })
	for i := 0; ; i++ {
		if i < len(cands) {
			_, err := forceRemove(s.TreePath(RAM, cands[i].id))
			if err != nil {
				return false, err
			}
		}
		s.dropSingleObjects()
		u = s.usage()
		if u+needFn() <= s.capacity(u) {
			return true, nil
		}
		if i >= len(cands)-1 {
			return false, nil
		}
	}
}

// dropSingleObjects deletes RAM objects with st_nlink == 1 whose disk
// copy exists.
func (s *Store) dropSingleObjects() {
	dir := filepath.Join(s.root[RAM], "objects")
	subs, _ := os.ReadDir(dir)
	for _, sub := range subs {
		ents, _ := os.ReadDir(filepath.Join(dir, sub.Name()))
		for _, o := range ents {
			rel := sub.Name() + "/" + o.Name()
			var st syscall.Stat_t
			if fstatat(s.objfd[RAM], rel, &st) != nil || st.Nlink != 1 || !s.hasObject(Disk, rel) {
				continue
			}
			_ = syscall.Unlinkat(s.objfd[RAM], rel)
		}
	}
}

// liveRoots returns the env ids of a tier's live temp roots.
func (s *Store) liveRoots(t Tier) []string {
	var ids []string
	ents, _ := os.ReadDir(filepath.Join(s.root[t], "roots"))
	for _, d := range ents {
		n := d.Name()
		i := strings.LastIndexByte(n, '-')
		if i < 0 || !ValidID(n[i+1:]) || !alive(n) {
			continue
		}
		ids = append(ids, n[i+1:])
	}
	return ids
}

// heldTrees returns the trees of a tier's live roots.
func (s *Store) heldTrees(t Tier) map[string]bool {
	held := map[string]bool{}
	for _, id := range s.liveRoots(t) {
		e, err := s.Env(id)
		if err == nil {
			held[e.Tree] = true
		}
	}
	return held
}
