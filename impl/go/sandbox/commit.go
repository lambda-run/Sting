//go:build linux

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
	"unsafe"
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
	w := &rootWalk{root: s.rupper, skip: map[string]bool{}, made: map[string]bool{}}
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
		err = fn(e, func() (*os.File, error) { return openRegular(s.rupper, e.Path) })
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
	root int             // the upper layer's directory descriptor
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
	f, err := openBeneath(w.root, rel, syscall.O_RDONLY|syscall.O_DIRECTORY)
	if err != nil {
		return false, err
	}
	defer f.Close()
	names, err := f.Readdirnames(-1)
	if err != nil {
		return false, err
	}
	// Names are looked up below the open directory, never through a path
	// the agent can change while the walk runs.
	base := "/proc/self/fd/" + strconv.Itoa(int(f.Fd()))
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
		err = syscall.Lstat(base+"/"+name, &st)
		if err != nil {
			return false, err
		}
		mode := st.Mode & 0o7777
		switch st.Mode & syscall.S_IFMT {
		case syscall.S_IFREG:
			w.out = append(w.out, RootEntry{Type: 'f', Mode: mode, Size: st.Size, Path: p})
			any = true
		case syscall.S_IFLNK:
			target, err := os.Readlink(base + "/" + name)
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
			opaque := isOpaque(base + "/" + name)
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

const sysOpenat2 = 437 // same number on every Linux architecture

// openHow is struct open_how (openat2(2)).
type openHow struct{ flags, mode, resolve uint64 }

const (
	resolveNoMagiclinks = 0x02
	resolveNoSymlinks   = 0x04
	resolveBeneath      = 0x08
)

// openBeneath opens rel below the directory dirfd without following any
// symbolic link in any component, so a directory the agent swaps for a
// link while Sting reads its upper layer fails instead of escaping it.
func openBeneath(dirfd int, rel string, flags int) (*os.File, error) {
	if rel == "" {
		rel = "."
	}
	name, err := syscall.BytePtrFromString(rel)
	if err != nil {
		return nil, err
	}
	how := openHow{flags: uint64(flags | syscall.O_NOFOLLOW | syscall.O_CLOEXEC), resolve: resolveBeneath | resolveNoSymlinks | resolveNoMagiclinks}
	for {
		fd, _, errno := syscall.Syscall6(sysOpenat2, uintptr(dirfd), uintptr(unsafe.Pointer(name)), uintptr(unsafe.Pointer(&how)), unsafe.Sizeof(how), 0, 0)
		if errno == syscall.EINTR {
			continue
		}
		if errno != 0 {
			return nil, &os.PathError{Op: "openat2", Path: rel, Err: errno}
		}
		return os.NewFile(fd, rel), nil
	}
}

// openRegular opens the regular file rel below dirfd (openBeneath).
func openRegular(dirfd int, rel string) (*os.File, error) {
	f, err := openBeneath(dirfd, rel, syscall.O_RDONLY)
	if err != nil {
		return nil, err
	}
	var st syscall.Stat_t
	err = syscall.Fstat(int(f.Fd()), &st)
	if err == nil && st.Mode&syscall.S_IFMT != syscall.S_IFREG {
		err = &os.PathError{Op: "open", Path: rel, Err: errors.New("not a regular file")}
	}
	if err != nil {
		f.Close()
		return nil, err
	}
	return f, nil
}
