package store

import (
	"bytes"
	"errors"
	"io/fs"
	"os"
	"path/filepath"
	"syscall"
)

// diskFile is the RAM tier's record of its disk tier (spec/env.md 2.1).
const diskFile = "disk"

// writeDiskFile records the disk tier's absolute path in a RAM tier that
// lacks it (a new tier, or one created before the rule); an existing
// file is never rewritten.
func (s *Store) writeDiskFile() error {
	r := s.root[RAM]
	p := filepath.Join(r, diskFile)
	_, err := os.Lstat(p)
	if !errors.Is(err, fs.ErrNotExist) {
		return err
	}
	tmp := s.TempPath(RAM, "")
	err = os.WriteFile(tmp, []byte(s.root[Disk]+"\n"), 0644)
	if err == nil {
		err = renameNoReplace(atCwd, tmp, atCwd, p)
		if errnoIs(err, syscall.EEXIST) {
			err = nil // a concurrent opener wrote it
		}
	}
	if err != nil {
		os.Remove(tmp)
		return &os.PathError{Op: "write", Path: p, Err: err}
	}
	return nil
}

// isRAMName reports whether n is exactly 16 lowercase hex digits.
func isRAMName(n string) bool {
	return len(n) == 16 && isHex(n)
}

// sweepSiblings removes the sibling RAM tiers of this store's RAM tier
// (other 16-hex directories in the same parent) whose disk tier is gone:
// their `disk` file is missing, malformed or names a path that stat
// cannot find. A sibling with a live root, or whose lock is held, is
// kept. Every problem skips that sibling silently.
func (s *Store) sweepSiblings() {
	own := s.root[RAM]
	parentDir := filepath.Dir(own)
	for _, n := range names(parentDir) {
		sib := filepath.Join(parentDir, n)
		if sib == own || !isRAMName(n) {
			continue
		}
		var st syscall.Stat_t
		if syscall.Lstat(sib, &st) != nil || st.Mode&syscall.S_IFMT != syscall.S_IFDIR {
			continue
		}
		if diskTierExists(sib) || hasLiveRoot(sib) {
			continue
		}
		removeUnlocked(sib)
	}
}

// diskTierExists reports whether a RAM tier's `disk` file is one
// absolute path followed by `\n` and that path exists (symlinks followed).
func diskTierExists(ram string) bool {
	b, err := os.ReadFile(filepath.Join(ram, diskFile))
	if err != nil {
		return false
	}
	path, ok := bytes.CutSuffix(b, []byte{'\n'})
	if !ok || len(path) == 0 || path[0] != '/' {
		return false
	}
	_, err = os.Stat(string(path))
	return err == nil
}

// hasLiveRoot reports whether any roots/ entry of a RAM tier is live
// (2.9); an unreadable roots/ other than a missing one counts as live, so
// the tier is kept.
func hasLiveRoot(ram string) bool {
	f, err := os.Open(filepath.Join(ram, "roots"))
	if errors.Is(err, fs.ErrNotExist) {
		return false
	}
	if err != nil {
		return true
	}
	ns, err := f.Readdirnames(-1)
	f.Close()
	if err != nil {
		return true
	}
	for _, n := range ns {
		if alive(n) {
			return true
		}
	}
	return false
}

// removeUnlocked removes a RAM tier while holding its lock exclusively,
// unless the lock is held (a missing lock file counts as free; any other
// open failure keeps the tier).
func removeUnlocked(ram string) {
	f, err := os.OpenFile(filepath.Join(ram, "lock"), os.O_RDWR, 0)
	switch {
	case errors.Is(err, fs.ErrNotExist):
	case err != nil:
		return
	default:
		defer f.Close()
		err = syscall.Flock(int(f.Fd()), syscall.LOCK_EX|syscall.LOCK_NB)
		if err != nil {
			return
		}
	}
	_, _ = forceRemove(ram)
}
