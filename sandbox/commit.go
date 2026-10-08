package sandbox

import (
	"errors"
	"fmt"
	"os"
	"path"
	"slices"
	"strconv"
	"strings"
	"syscall"
)

// RootEntry is one change of an env sandbox's root (its upper layer), as a
// layer manifest line (spec/env.md 2.4): 'd' directory, 'f' regular file,
// 'l' symbolic link, 'w' whiteout (deleted), 'o' opaque directory.
type RootEntry struct {
	Type   byte
	Mode   uint32 // permission bits (st_mode & 07777)
	Size   int64  // 'f'
	Path   string // relative to the root, slash-separated
	Target string // 'l'
}

// RootChanges walks the root's upper layer for /commit (spec/env.md 9):
// files, symlinks, whiteouts and opaque directories, leaving out the
// contents of dev/, proc/, tmp/ and var/tmp/, the paths of the identity
// layer, the mount points Sting created (the project, the host paths, the
// device nodes) and the directories Sting created only as their ancestors
// unless they hold another included entry. For each 'f' entry, open
// returns its content. Entries are sorted by path bytes. fn runs while the
// sandbox's layers are held.
func (s *Sandbox) RootChanges(fn func(e RootEntry, open func() (*os.File, error)) error) error {
	if !s.env {
		return errors.New("sandbox: not an env sandbox")
	}
	err := s.lockFDs()
	if err != nil {
		return err
	}
	defer s.fdmu.RUnlock()
	base := "/proc/self/fd/" + strconv.Itoa(s.rupper)
	w := &rootWalk{base: base, skip: map[string]bool{}, made: map[string]bool{}}
	for _, p := range []string{"dev", "proc", "tmp", "var/tmp"} {
		w.skip[p] = true
		w.markMade(p)
	}
	w.markMade("dev/shm")
	for _, p := range s.tmpl.identityPaths() {
		w.skip[p] = true
	}
	for _, p := range append([]string{s.lower}, s.tmpl.cfg.HostPaths...) {
		rel := strings.TrimPrefix(p, "/")
		w.skip[rel] = true
		w.markMade(rel)
	}
	w.markMade(strings.TrimPrefix(s.tmpl.home, "/"))
	_, err = w.dir("")
	if err != nil {
		return fmt.Errorf("sandbox: commit: %w", err)
	}
	slices.SortFunc(w.out, func(a, b RootEntry) int { return strings.Compare(a.Path, b.Path) })
	for _, e := range w.out {
		p := base + "/" + e.Path
		err = fn(e, func() (*os.File, error) { return os.OpenFile(p, os.O_RDONLY|syscall.O_NOFOLLOW, 0) })
		if err != nil {
			return err
		}
	}
	return nil
}

// identityPaths are the files the identity layer provides (spec/env.md 8.3).
func (t *Template) identityPaths() []string {
	out := []string{"etc/hosts", "etc/resolv.conf"}
	if t.cfg.Self {
		out = append(out, "etc/passwd", "etc/group")
	}
	home := strings.TrimPrefix(t.home, "/")
	for _, f := range t.cfg.HomeFiles {
		out = append(out, path.Join(home, f))
	}
	return out
}

type rootWalk struct {
	base string
	skip map[string]bool // excluded paths (with everything below them)
	made map[string]bool // directories Sting creates as ancestors
	out  []RootEntry
}

// markMade records p and its ancestors as directories Sting creates.
func (w *rootWalk) markMade(p string) {
	for p != "." && p != "" && p != "/" {
		w.made[p] = true
		p = path.Dir(p)
	}
}

// dir lists the upper directory rel and reports whether it added any
// entry below it.
func (w *rootWalk) dir(rel string) (bool, error) {
	f, err := os.Open(w.base + "/" + rel)
	if err != nil {
		return false, err
	}
	names, err := f.Readdirnames(-1)
	f.Close()
	if err != nil {
		return false, err
	}
	any := false
	for _, name := range names {
		p := name
		if rel != "" {
			p = rel + "/" + name
		}
		if w.skip[p] {
			continue
		}
		var st syscall.Stat_t
		err = syscall.Lstat(w.base+"/"+p, &st)
		if err != nil {
			return false, err
		}
		mode := st.Mode & 0o7777
		switch st.Mode & syscall.S_IFMT {
		case syscall.S_IFREG:
			w.out = append(w.out, RootEntry{Type: 'f', Mode: mode, Size: st.Size, Path: p})
			any = true
		case syscall.S_IFLNK:
			target, err := os.Readlink(w.base + "/" + p)
			if err != nil {
				return false, err
			}
			w.out = append(w.out, RootEntry{Type: 'l', Mode: 0o777, Path: p, Target: target})
			any = true
		case syscall.S_IFCHR:
			if st.Rdev == 0 {
				w.out = append(w.out, RootEntry{Type: 'w', Path: p})
				any = true
			}
		case syscall.S_IFDIR:
			opaque := isOpaque(w.base + "/" + p)
			n := len(w.out)
			sub, err := w.dir(p)
			if err != nil {
				return false, err
			}
			if !sub && w.made[p] && !opaque {
				continue
			}
			e := RootEntry{Type: 'd', Mode: mode, Path: p}
			if opaque {
				e.Type = 'o'
			}
			w.out = slices.Insert(w.out, n, e)
			any = true
		}
	}
	return any, nil
}
