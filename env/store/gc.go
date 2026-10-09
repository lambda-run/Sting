package store

import (
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"syscall"
	"time"
)

// lockExclusive takes every tier's lock exclusively (gc). It holds lockMu
// so no publish of this process can start meanwhile.
func (s *Store) lockExclusive() func() {
	s.lockMu.Lock()
	for _, f := range s.lockf {
		if f != nil {
			_ = retryEINTR(func() error { return syscall.Flock(int(f.Fd()), syscall.LOCK_EX) })
		}
	}
	return func() {
		for _, f := range s.lockf {
			if f != nil {
				_ = syscall.Flock(int(f.Fd()), syscall.LOCK_UN)
			}
		}
		s.lockMu.Unlock()
	}
}

// marks is the reachable set of gc.
type marks struct {
	envs      map[string]bool
	manifests map[string]bool // package/layer manifests and tree ids
	objects   map[string]bool // objects/ relative names
}

// gcError is a mark-phase failure: gc deletes nothing.
func gcError(path, msg string) error { return errors.New("gc: " + path + ": " + msg) }

// sysText is the system error text of err (errno text when there is one).
func sysText(err error) string {
	var errno syscall.Errno
	if errors.As(err, &errno) {
		return errno.Error()
	}
	return err.Error()
}

// readMark reads a file gc marks from: absent (ENOENT) gives nil, nil;
// any other failure is a gc error.
func readMark(path string) ([]byte, error) {
	b, err := os.ReadFile(path)
	if errors.Is(err, fs.ErrNotExist) {
		return nil, nil
	}
	if err != nil {
		return nil, gcError(path, sysText(err))
	}
	return b, nil
}

// listMark lists a directory gc marks from (sorted); absent gives none.
func listMark(dir string) ([]string, error) {
	f, err := os.Open(dir)
	if errors.Is(err, fs.ErrNotExist) {
		return nil, nil
	}
	if err != nil {
		return nil, gcError(dir, sysText(err))
	}
	ns, err := f.Readdirnames(-1)
	f.Close()
	if err != nil {
		return nil, gcError(dir, sysText(err))
	}
	sort.Strings(ns)
	return ns, nil
}

// mark computes the reachable set (spec/env.md 2.10). Absent files mark
// nothing; a file or directory that exists but cannot be read, or a ref,
// env text or manifest that does not parse, is an error, so that gc never
// sweeps what an unreadable text references.
func (s *Store) mark() (*marks, error) {
	mk := &marks{envs: map[string]bool{}, manifests: map[string]bool{}, objects: map[string]bool{}}
	var roots []string
	refsDir := filepath.Join(s.root[Disk], "refs")
	ns, err := listMark(refsDir)
	if err != nil {
		return nil, err
	}
	for _, name := range ns {
		if ValidRefName(name) != nil {
			continue
		}
		p := filepath.Join(refsDir, name)
		b, err := readMark(p)
		if err != nil {
			return nil, err
		}
		if b != nil {
			id, ok := strings.CutSuffix(string(b), "\n")
			if !ok || !ValidID(id) {
				return nil, gcError(p, "corrupt ref")
			}
			roots = append(roots, id)
		}
		lb, err := readMark(p + ".log")
		if err != nil {
			return nil, err
		}
		gs := parseLog(lb)
		distinct := map[int]bool{}
		for _, g := range gs {
			distinct[g.N] = true
		}
		var sorted []int
		for n := range distinct {
			sorted = append(sorted, n)
		}
		sort.Sort(sort.Reverse(sort.IntSlice(sorted)))
		keep := map[int]bool{}
		for i := 0; i < len(sorted) && i < s.opts.Keep; i++ {
			keep[sorted[i]] = true
		}
		for _, g := range gs {
			if keep[g.N] {
				roots = append(roots, g.EnvID)
			}
		}
	}
	rootDirs := []string{filepath.Join(s.root[Disk], "roots")}
	rootDirs = append(rootDirs, s.ramRootDirs()...)
	for _, d := range rootDirs {
		_, err := listMark(d)
		if err != nil {
			return nil, err
		}
		for _, r := range rootsIn(d) {
			if r.Tree != "" {
				err := s.markManifest(mk, r.Tree, true)
				if err != nil {
					return nil, err
				}
			} else {
				roots = append(roots, r.Env)
			}
		}
	}
	for _, id := range roots {
		err := s.markEnv(mk, id)
		if err != nil {
			return nil, err
		}
	}
	return mk, nil
}

func (s *Store) markEnv(mk *marks, id string) error {
	for id != "" && !mk.envs[id] {
		mk.envs[id] = true
		p := filepath.Join(s.root[Disk], "envs", id)
		b, err := readMark(p)
		if err != nil || b == nil {
			return err
		}
		e, err := ParseEnv(b)
		if err != nil {
			return gcError(p, "corrupt env object")
		}
		for _, pk := range e.Pkgs {
			err := s.markManifest(mk, pk.ID, false)
			if err != nil {
				return err
			}
		}
		err = s.markManifest(mk, e.Layer, false)
		if err != nil {
			return err
		}
		err = s.markManifest(mk, e.Tree, true)
		if err != nil {
			return err
		}
		id = e.Parent
	}
	return nil
}

func (s *Store) markManifest(mk *marks, id string, tree bool) error {
	if mk.manifests[id] {
		return nil
	}
	mk.manifests[id] = true
	p := filepath.Join(s.root[Disk], "pkgs", id)
	if tree {
		p = filepath.Join(s.root[Disk], "trees", id+".manifest")
	}
	b, err := readMark(p)
	if err != nil || b == nil {
		return err
	}
	m, err := ParseManifest(b)
	if err != nil || (m.Kind == KindTree) != tree {
		return gcError(p, "corrupt manifest")
	}
	for _, o := range objects(m) {
		mk.objects[objRel(o.Sum, o.Mode)] = true
	}
	return nil
}

// gcCount is one tier's line of `sting env gc`.
type gcCount struct {
	envs, manifests, trees, objects int
	freed                           int64
}

func (c *gcCount) rm(path string) bool {
	n, err := forceRemove(path)
	c.freed += n
	return err == nil
}

// GC is `sting env gc` (spec/env.md section 2.10): it marks from the refs
// (current env and env.keep generations) and live roots, sweeps both
// tiers and prints one line per tier on w.
func (s *Store) GC(w io.Writer) error {
	unlock := s.lockExclusive()
	defer unlock()
	mk, err := s.mark()
	if err != nil {
		return err
	}
	var counts [2]gcCount
	d := s.root[Disk]
	c := &counts[Disk]
	removedEnvs := map[string]bool{}
	for _, n := range names(filepath.Join(d, "envs")) {
		if !mk.envs[n] && c.rm(filepath.Join(d, "envs", n)) {
			c.envs++
			removedEnvs[n] = true
		}
	}
	for _, n := range names(filepath.Join(d, "pkgs")) {
		if !mk.manifests[n] && c.rm(filepath.Join(d, "pkgs", n)) {
			c.manifests++
		}
	}
	for _, n := range names(filepath.Join(d, "keys")) {
		p := filepath.Join(d, "keys", n)
		b, err := os.ReadFile(p)
		id := strings.TrimSuffix(string(b), "\n")
		live := mk.manifests[id]
		switch {
		case strings.HasPrefix(n, "build-"):
			live = mk.envs[id]
		case strings.HasPrefix(n, "resolve-"):
			// Names sort build- before resolve-: the build keys are swept.
			_, serr := os.Lstat(filepath.Join(d, "keys", "build-"+id))
			live = serr == nil
		}
		if err == nil && !live {
			c.rm(p)
		}
	}
	for _, n := range names(filepath.Join(d, "logs")) {
		id, ok := strings.CutSuffix(n, ".log")
		if ok && !mk.envs[id] {
			c.rm(filepath.Join(d, "logs", n))
		}
	}
	s.sweepCache(c, filepath.Join(d, "cache"), time.Now().Add(-time.Duration(s.opts.IndexTTL)*time.Second))
	for t := Disk; t <= RAM; t++ {
		r := s.root[t]
		if r == "" {
			continue
		}
		c := &counts[t]
		for _, n := range names(filepath.Join(r, "trees")) {
			id, isManifest := strings.CutSuffix(n, ".manifest")
			if mk.manifests[id] {
				continue
			}
			if c.rm(filepath.Join(r, "trees", n)) {
				if isManifest {
					c.manifests++
				} else {
					c.trees++
				}
			}
		}
		for _, sub := range names(filepath.Join(r, "objects")) {
			for _, n := range names(filepath.Join(r, "objects", sub)) {
				if !mk.objects[sub+"/"+n] && c.rm(filepath.Join(r, "objects", sub, n)) {
					c.objects++
				}
			}
		}
		for _, n := range names(filepath.Join(r, "roots")) {
			if !alive(n) {
				c.rm(filepath.Join(r, "roots", n))
			}
		}
		for _, n := range names(filepath.Join(r, "tmp")) {
			if !alive(n) {
				c.rm(filepath.Join(r, "tmp", n))
			}
		}
	}
	for t := Disk; t <= RAM; t++ {
		if s.root[t] == "" {
			continue
		}
		c := counts[t]
		_, err := fmt.Fprintf(w, "%s: removed %d envs, %d manifests, %d trees, %d objects, %s freed\n", t, c.envs, c.manifests, c.trees, c.objects, FmtSize(c.freed))
		if err != nil {
			return err
		}
	}
	return nil
}

// sweepCache removes cache/ files last modified before cutoff.
func (s *Store) sweepCache(c *gcCount, dir string, cutoff time.Time) {
	ents, _ := os.ReadDir(dir)
	for _, e := range ents {
		p := filepath.Join(dir, e.Name())
		if e.IsDir() {
			s.sweepCache(c, p, cutoff)
			continue
		}
		fi, err := e.Info()
		if err == nil && fi.ModTime().Before(cutoff) {
			c.rm(p)
		}
	}
}

// names lists a directory's entry names sorted ("" entries on errors).
func names(dir string) []string {
	f, err := os.Open(dir)
	if err != nil {
		return nil
	}
	defer f.Close()
	ns, _ := f.Readdirnames(-1)
	sort.Strings(ns)
	return ns
}
