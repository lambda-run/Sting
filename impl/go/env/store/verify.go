package store

import (
	"bytes"
	"crypto/sha256"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"syscall"
)

// problem is one line of `sting env verify`.
type problem struct {
	rel, msg string
}

// Verify is `sting env verify` (spec/env.md section 9): it re-hashes
// every object and text, checks references and materialized trees, prints
// one line per problem (per tier, sorted by relative path) and the
// summary line, and returns the number of problems.
func (s *Store) Verify(w io.Writer) (int, error) {
	s.Begin()
	defer s.End()
	var nObjects, nManifests, nTrees, nProblems int
	exists := func(rel string) bool { return s.hasObject(Disk, rel) || s.hasObject(RAM, rel) }
	for t := Disk; t <= RAM; t++ {
		r := s.root[t]
		if r == "" {
			continue
		}
		var ps []problem
		objs, objProblems := s.verifyObjects(t)
		nObjects += objs
		ps = append(ps, objProblems...)
		if t == Disk {
			for _, dir := range []string{"envs", "pkgs", "trees"} {
				for _, n := range names(filepath.Join(r, dir)) {
					id, isManifest := strings.CutSuffix(n, ".manifest")
					if dir == "trees" && !isManifest {
						continue
					}
					rel := dir + "/" + n
					b, err := os.ReadFile(filepath.Join(r, rel))
					nManifests++
					if err != nil || ID(b) != id {
						ps = append(ps, problem{rel, "text does not match its id"})
					}
					if dir == "envs" || err != nil {
						continue
					}
					m, err := ParseManifest(b)
					if err != nil {
						continue
					}
					for _, o := range objects(m) {
						if !exists(objRel(o.Sum, o.Mode)) {
							ps = append(ps, problem{rel, "missing object " + o.Object()})
						}
					}
				}
			}
		}
		for _, n := range names(filepath.Join(r, "trees")) {
			if strings.HasSuffix(n, ".manifest") {
				continue
			}
			nTrees++
			_, err := os.Lstat(filepath.Join(s.root[Disk], "trees", n+".manifest"))
			if errors.Is(err, fs.ErrNotExist) {
				ps = append(ps, problem{"trees/" + n, "no manifest"})
				continue
			}
			for _, p := range s.verifyTree(t, n) {
				ps = append(ps, problem{"trees/" + n, "differs from its manifest at " + Esc(p)})
			}
		}
		sort.SliceStable(ps, func(i, j int) bool { return ps[i].rel < ps[j].rel })
		for _, p := range ps {
			_, err := fmt.Fprintf(w, "%s: %s: %s\n", t, p.rel, p.msg)
			if err != nil {
				return 0, err
			}
		}
		nProblems += len(ps)
	}
	_, err := fmt.Fprintf(w, "checked %d objects, %d manifests, %d trees: %d problems\n", nObjects, nManifests, nTrees, nProblems)
	return nProblems, err
}

// parseObjectName splits "<62 hex>-<MODE>" under "<2 hex>/".
func parseObjectName(sub, n string) (sum [32]byte, mode uint32, ok bool) {
	h, m, cut := strings.Cut(n, "-")
	if !cut || len(sub) != 2 {
		return sum, 0, false
	}
	mode, ok = parseMode(m)
	if !ok || !parseSum(sub+h, &sum) {
		return sum, 0, false
	}
	return sum, mode, true
}

// verifyObjects re-hashes a tier's objects on Workers goroutines.
func (s *Store) verifyObjects(t Tier) (int, []problem) {
	var rels []string
	dir := filepath.Join(s.root[t], "objects")
	for _, sub := range names(dir) {
		for _, n := range names(filepath.Join(dir, sub)) {
			rels = append(rels, sub+"/"+n)
		}
	}
	results := make([]string, len(rels))
	var wg sync.WaitGroup
	var mu sync.Mutex
	next := 0
	for range Workers {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for {
				mu.Lock()
				i := next
				next++
				mu.Unlock()
				if i >= len(rels) {
					return
				}
				results[i] = checkObject(filepath.Join(dir, rels[i]), rels[i])
			}
		}()
	}
	wg.Wait()
	var ps []problem
	for i, r := range results {
		if r != "" {
			ps = append(ps, problem{"objects/" + rels[i], r})
		}
	}
	return len(rels), ps
}

func checkObject(path, rel string) string {
	sub, n, _ := strings.Cut(rel, "/")
	sum, mode, ok := parseObjectName(sub, n)
	if !ok {
		return "content does not match its id"
	}
	got, st, err := hashFile(path)
	if err != nil || got != sum {
		return "content does not match its id"
	}
	if uint32(st.Mode)&07777 != mode {
		return "mode does not match its name"
	}
	return ""
}

// hashFile returns the SHA-256 and lstat of a regular file.
func hashFile(path string) ([32]byte, syscall.Stat_t, error) {
	var sum [32]byte
	var st syscall.Stat_t
	f, err := openRead(-100, path)
	if err != nil {
		return sum, st, err
	}
	defer f.Close()
	err = syscall.Fstat(int(f.Fd()), &st)
	if err != nil {
		return sum, st, err
	}
	if st.Mode&syscall.S_IFMT != syscall.S_IFREG {
		return sum, st, syscall.EINVAL
	}
	h := sha256.New()
	_, err = io.Copy(h, f)
	h.Sum(sum[:0])
	return sum, st, err
}

// verifyTree returns the paths where trees/<id> of tier t differs from
// its manifest, sorted by bytes. Directories whose recorded mode denies
// the owner reading are checked through lookups of their manifest
// children; entries the owner cannot look up at all are not checked
// (verify changes nothing in a tree).
func (s *Store) verifyTree(t Tier, id string) []string {
	root := filepath.Join(s.root[t], "trees", id)
	var want []Entry
	m, err := s.TreeManifest(id)
	if err == nil {
		want = m.Entries
	}
	have := map[string]syscall.Stat_t{}
	unknown := map[string]bool{} // entries the owner cannot stat
	listed := map[string]bool{}  // directories whose listing succeeded
	var bad []string
	var walk func(rel string)
	stat := func(p string) {
		var st syscall.Stat_t
		err := syscall.Lstat(filepath.Join(root, p), &st)
		switch {
		case err == nil:
			have[p] = st
			if st.Mode&syscall.S_IFMT == syscall.S_IFDIR {
				walk(p)
			}
		case err == syscall.EACCES:
			unknown[p] = true
		}
	}
	walk = func(rel string) {
		f, err := os.Open(filepath.Join(root, rel))
		if err != nil {
			return
		}
		ns, err := f.Readdirnames(-1)
		f.Close()
		if err != nil {
			return
		}
		listed[rel] = true
		for _, n := range ns {
			p := n
			if rel != "" {
				p = rel + "/" + n
			}
			stat(p)
		}
	}
	walk("")
	seen := make(map[string]bool, len(want))
	for i := range want {
		e := &want[i]
		seen[e.Path] = true
		_, ok := have[e.Path]
		if !ok && !unknown[e.Path] && !listed[parent(e.Path)] {
			stat(e.Path)
		}
		if unknown[e.Path] {
			continue
		}
		st, ok := have[e.Path]
		if !ok || !s.entryMatches(t, root, e, &st) {
			bad = append(bad, e.Path)
		}
	}
	for p := range have {
		if !seen[p] {
			bad = append(bad, p)
		}
	}
	for p := range unknown {
		if !seen[p] {
			bad = append(bad, p)
		}
	}
	sort.Strings(bad)
	out := bad[:0]
	for i, p := range bad {
		if i == 0 || p != bad[i-1] {
			out = append(out, p)
		}
	}
	return out
}

func (s *Store) entryMatches(t Tier, root string, e *Entry, st *syscall.Stat_t) bool {
	path := filepath.Join(root, e.Path)
	switch e.Type {
	case TypeDir:
		return st.Mode&syscall.S_IFMT == syscall.S_IFDIR && uint32(st.Mode)&07777 == e.Mode
	case TypeSymlink:
		if st.Mode&syscall.S_IFMT != syscall.S_IFLNK {
			return false
		}
		target, err := os.Readlink(path)
		return err == nil && target == e.Target
	case TypeFile:
		if st.Mode&syscall.S_IFMT != syscall.S_IFREG || uint32(st.Mode)&07777 != e.Mode || st.Size != e.Size {
			return false
		}
		var ost syscall.Stat_t
		if fstatat(s.objfd[t], objRel(e.Sum, e.Mode), &ost) == nil && ost.Dev == st.Dev && ost.Ino == st.Ino {
			return true
		}
		sum, _, err := hashFile(path)
		return err == nil && bytes.Equal(sum[:], e.Sum[:])
	}
	return false
}
