//go:build linux

package sandbox

import (
	"cmp"
	"crypto/rand"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path"
	"path/filepath"
	"slices"
	"strconv"
	"strings"
	"syscall"

	"github.com/lambda-run/Sting/types"
)

// opaqueXattr marks a directory that hides the lower one. With userxattr
// overlayfs uses the "user.overlay." namespace instead of "trusted.overlay."
// (reference/todo/docs/git.kernel.org/Documentation__filesystems__overlayfs.rst:154-155
// and 882-885).
const opaqueXattr = "user.overlay.opaque"

// Diff lists the sandbox's changes relative to Lower, sorted by path
// (slash-separated, relative to Lower):
//   - regular files and symlinks: add (absent below) or modify;
//   - whiteouts (character device 0/0): delete;
//   - directories marked opaque: opaque, followed by their contents as add;
//   - directories absent below: add; present below with different
//     permission bits: modify;
//   - other file types (fifos, sockets, devices) are not reported.
//
// Changes the project ignores (MarkIgnored) are listed with Ignored set.
// Diff and Apply keep working after the sandbox's processes died (the
// layers live as long as the Sandbox holds them), until Close.
func (s *Sandbox) Diff() ([]types.Change, error) {
	err := s.lockFDs()
	if err != nil {
		return nil, err
	}
	defer s.fdmu.RUnlock()
	return s.diff()
}

func (s *Sandbox) diff() ([]types.Change, error) {
	var out []types.Change
	dirs := map[string]bool{}
	err := s.walk("", false, &out, dirs)
	if err != nil {
		return nil, fmt.Errorf("sandbox: diff: %w", err)
	}
	slices.SortFunc(out, func(a, b types.Change) int { return cmp.Compare(a.Path, b.Path) })
	MarkIgnored(s.lower, out, dirs)
	return out, nil
}

func (s *Sandbox) upperPath(rel string) string {
	return "/proc/self/fd/" + strconv.Itoa(s.upper) + "/" + rel
}

func (s *Sandbox) mergedPath(rel string) string {
	return "/proc/self/fd/" + strconv.Itoa(s.merged) + "/" + rel
}

// walk lists upper/rel, recording which changes are directories in dirs.
// hidden means the lower layer is hidden here (inside an opaque
// directory), so everything is new.
func (s *Sandbox) walk(rel string, hidden bool, out *[]types.Change, dirs map[string]bool) error {
	f, err := os.Open(s.upperPath(rel))
	if err != nil {
		return err
	}
	names, err := f.Readdirnames(-1)
	f.Close()
	if err != nil {
		return err
	}
	slices.Sort(names)
	for _, name := range names {
		p := path.Join(rel, name)
		if rel == "" && name == ".sting-files" {
			// Sting-internal materialized-fd staging: never a project change.
			continue
		}
		var st syscall.Stat_t
		err := syscall.Lstat(s.upperPath(p), &st)
		if err != nil {
			return err
		}
		absent := hidden
		var lowerSt fs.FileInfo
		if !hidden {
			lowerSt, err = os.Lstat(filepath.Join(s.lower, p))
			absent = err != nil
		}
		switch st.Mode & syscall.S_IFMT {
		case syscall.S_IFCHR:
			if st.Rdev == 0 && !hidden {
				*out = append(*out, types.Change{Path: p, Op: types.ChangeDelete})
			}
		case syscall.S_IFREG, syscall.S_IFLNK:
			op := types.ChangeModify
			if absent {
				op = types.ChangeAdd
			}
			*out = append(*out, types.Change{Path: p, Op: op, Size: st.Size})
		case syscall.S_IFDIR:
			opaque := !hidden && isOpaque(s.upperPath(p))
			switch {
			case opaque:
				*out = append(*out, types.Change{Path: p, Op: types.ChangeOpaque})
			case absent || !lowerSt.IsDir():
				*out = append(*out, types.Change{Path: p, Op: types.ChangeAdd})
			case uint32(st.Mode)&0o7777 != unixMode(lowerSt.Mode()):
				*out = append(*out, types.Change{Path: p, Op: types.ChangeModify})
			}
			dirs[p] = true
			err = s.walk(p, hidden || opaque, out, dirs)
			if err != nil {
				return err
			}
		}
	}
	return nil
}

func isOpaque(p string) bool {
	var buf [4]byte
	n, err := syscall.Getxattr(p, opaqueXattr, buf[:])
	return err == nil && n == 1 && buf[0] == 'y'
}

// unixMode converts permission, setuid, setgid and sticky bits back to
// their st_mode values.
func unixMode(m fs.FileMode) uint32 {
	v := uint32(m.Perm())
	if m&fs.ModeSetuid != 0 {
		v |= syscall.S_ISUID
	}
	if m&fs.ModeSetgid != 0 {
		v |= syscall.S_ISGID
	}
	if m&fs.ModeSticky != 0 {
		v |= syscall.S_ISVTX
	}
	return v
}

// Apply replays the sandbox's changes onto dest (empty = Lower) and returns
// how many changes it applied. paths selects changes at or below the given
// relative paths, ignored ones included; none selects every change that is
// not ignored. Parent directories that only exist in the sandbox are
// created as needed. Order (spec/protocol.md section 9): deletes
// deepest-first, opaque directories emptied, directories created, files
// and symlinks written to a temporary name in their directory and renamed
// into place, then directory modes set deepest-first (so a read-only
// directory does not block its own contents).
func (s *Sandbox) Apply(paths []string, dest string) (int, error) {
	if dest == "" {
		dest = s.lower
	}
	sel := make([]string, 0, len(paths))
	for _, p := range paths {
		c := filepath.ToSlash(filepath.Clean(p))
		if !filepath.IsLocal(c) {
			return 0, fmt.Errorf("sandbox: apply: path %q is not inside the sandbox", p)
		}
		sel = append(sel, c)
	}
	err := s.lockFDs()
	if err != nil {
		return 0, err
	}
	defer s.fdmu.RUnlock()
	all, err := s.diff()
	if err != nil {
		return 0, err
	}
	var changes []types.Change
	for _, c := range all {
		if selected(c.Path, sel) && (len(sel) > 0 || !c.Ignored) {
			changes = append(changes, c)
		}
	}
	for _, q := range sel {
		if !slices.ContainsFunc(changes, func(c types.Change) bool { return selected(c.Path, []string{q}) }) {
			return 0, fmt.Errorf("sandbox: apply: %s: no such change", q)
		}
	}
	a := applier{s: s, dest: dest, modes: map[string]uint32{}}
	err = a.run(changes, all)
	if err != nil {
		return a.count, fmt.Errorf("sandbox: apply: %w", err)
	}
	return a.count, nil
}

func selected(p string, sel []string) bool {
	if len(sel) == 0 {
		return true
	}
	for _, q := range sel {
		if q == "." || p == q || strings.HasPrefix(p, q+"/") {
			return true
		}
	}
	return false
}

type applier struct {
	s     *Sandbox
	dest  string
	count int
	modes map[string]uint32 // final modes of directories created or changed
}

func (a *applier) run(changes, all []types.Change) error {
	byDepthDesc := func(x, y types.Change) int {
		return cmp.Or(cmp.Compare(depth(y.Path), depth(x.Path)), cmp.Compare(x.Path, y.Path))
	}
	var deletes, opaques, dirs, files []types.Change
	for _, c := range changes {
		switch c.Op {
		case types.ChangeDelete:
			deletes = append(deletes, c)
		case types.ChangeOpaque:
			opaques = append(opaques, c)
		default:
			var st syscall.Stat_t
			err := syscall.Lstat(a.s.mergedPath(c.Path), &st)
			if err != nil {
				return err
			}
			if st.Mode&syscall.S_IFMT == syscall.S_IFDIR {
				dirs = append(dirs, c)
			} else {
				files = append(files, c)
			}
		}
	}
	slices.SortFunc(deletes, byDepthDesc)
	for _, c := range deletes {
		err := os.RemoveAll(a.target(c.Path))
		if err != nil {
			return err
		}
		a.count++
	}

	// Ancestors of selected changes that exist only in the sandbox.
	sandboxDirs := map[string]bool{}
	for _, c := range all {
		if c.Op == types.ChangeAdd || c.Op == types.ChangeOpaque {
			sandboxDirs[c.Path] = true
		}
	}
	err := a.parents(changes, sandboxDirs)
	if err != nil {
		return err
	}

	for _, c := range opaques {
		err := a.emptyDir(c.Path)
		if err != nil {
			return err
		}
		a.count++
	}
	for _, c := range dirs {
		err := a.dir(c.Path)
		if err != nil {
			return err
		}
		a.count++
	}
	for _, c := range files {
		err := a.file(c.Path)
		if err != nil {
			return err
		}
		a.count++
	}
	order := make([]string, 0, len(a.modes))
	for p := range a.modes {
		order = append(order, p)
	}
	slices.SortFunc(order, func(x, y string) int { return cmp.Or(cmp.Compare(depth(y), depth(x)), cmp.Compare(x, y)) })
	for _, p := range order {
		err := syscall.Chmod(a.target(p), a.modes[p])
		if err != nil {
			return &os.PathError{Op: "chmod", Path: a.target(p), Err: err}
		}
	}
	return nil
}

func depth(p string) int { return strings.Count(p, "/") }

func (a *applier) target(rel string) string { return filepath.Join(a.dest, filepath.FromSlash(rel)) }

// parents creates missing ancestors of the selected changes (shallowest
// first) when the sandbox has them as new or opaque directories.
func (a *applier) parents(changes []types.Change, sandboxDirs map[string]bool) error {
	need := map[string]bool{}
	for _, c := range changes {
		for d := path.Dir(c.Path); d != "."; d = path.Dir(d) {
			need[d] = true
		}
	}
	list := make([]string, 0, len(need))
	for d := range need {
		list = append(list, d)
	}
	slices.Sort(list)
	for _, d := range list {
		_, err := os.Lstat(a.target(d))
		if err == nil || !errors.Is(err, fs.ErrNotExist) || !sandboxDirs[d] {
			continue
		}
		err = a.dir(d)
		if err != nil {
			return err
		}
	}
	return nil
}

// dir makes rel a directory in dest (replacing a non-directory) and
// records its final mode.
func (a *applier) dir(rel string) error {
	var st syscall.Stat_t
	err := syscall.Stat(a.s.mergedPath(rel), &st)
	if err != nil {
		return err
	}
	t := a.target(rel)
	fi, err := os.Lstat(t)
	if err == nil && !fi.IsDir() {
		err = os.Remove(t)
		if err != nil {
			return err
		}
	}
	if err != nil || !fi.IsDir() {
		err = os.Mkdir(t, 0o700)
		if err != nil {
			return err
		}
	}
	a.modes[rel] = st.Mode & 0o7777
	return nil
}

// emptyDir makes rel an empty directory in dest.
func (a *applier) emptyDir(rel string) error {
	t := a.target(rel)
	fi, err := os.Lstat(t)
	if err == nil && fi.IsDir() {
		ents, err := os.ReadDir(t)
		if err != nil {
			return err
		}
		for _, e := range ents {
			err = os.RemoveAll(filepath.Join(t, e.Name()))
			if err != nil {
				return err
			}
		}
	}
	return a.dir(rel)
}

// file writes a regular file or symlink to a temporary name next to its
// destination and renames it into place.
func (a *applier) file(rel string) error {
	src := a.s.mergedPath(rel)
	t := a.target(rel)
	fi, err := os.Lstat(src)
	if err != nil {
		return err
	}
	tmp := filepath.Join(filepath.Dir(t), "."+filepath.Base(t)+".sting-"+randSuffix())
	switch {
	case fi.Mode()&fs.ModeSymlink != 0:
		target, err := os.Readlink(src)
		if err != nil {
			return err
		}
		err = os.Symlink(target, tmp)
		if err != nil {
			return err
		}
	case fi.Mode().IsRegular():
		err = copyFile(src, tmp, unixMode(fi.Mode()))
		if err != nil {
			os.Remove(tmp)
			return err
		}
	default:
		return fmt.Errorf("%s: unsupported file type %v", rel, fi.Mode().Type())
	}
	old, err := os.Lstat(t)
	if err == nil && old.IsDir() {
		err = os.RemoveAll(t)
		if err != nil {
			os.Remove(tmp)
			return err
		}
	}
	err = os.Rename(tmp, t)
	if err != nil {
		os.Remove(tmp)
		return err
	}
	return nil
}

func copyFile(src, dst string, mode uint32) error {
	in, err := os.Open(src)
	if err != nil {
		return err
	}
	defer in.Close()
	out, err := os.OpenFile(dst, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o600)
	if err != nil {
		return err
	}
	_, err = io.Copy(out, in)
	if err == nil {
		// Explicit chmod: the create mode is filtered by the umask.
		err = syscall.Fchmod(int(out.Fd()), mode)
	}
	if err == nil {
		err = out.Sync()
	}
	cerr := out.Close()
	if err != nil {
		return err
	}
	return cerr
}

func randSuffix() string {
	var b [6]byte
	rand.Read(b[:])
	return hex.EncodeToString(b[:])
}
