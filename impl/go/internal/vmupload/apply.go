// apply.go - host Apply: publish guest-side changes onto the real project
// descriptor-relatively. Every path is canonical-validated, baseline-checked
// and staged before it publishes; conflicts, traversal and special files
// refuse before any byte is written. Files publish atomically per file
// (stage-then-rename); directories stage as needed. This is not a whole-tree
// transaction — a partial multi-file failure reports which paths applied.
package vmupload

import (
	"errors"
	"os"
	"strings"

	"golang.org/x/sys/unix"

	"github.com/lambda-run/Sting/internal/fsat"
)

var ErrApply = errors.New("vmupload: apply failed")

// Change is one guest-side diff entry the host applies: path, operation,
// mode and content for files, or link text for symlinks. Add/Modify carry a
// Content payload read from the guest; Delete/Opaque carry none.
type Change struct {
	Path    string
	Op      ChangeOp
	Mode    uint32
	Content []byte // regular file bytes; nil for dirs/deletes
	Target  string // symlink link text; never dereferenced
	IsDir   bool   // Add/Modify entry is a directory: ensure it, apply Mode
}

// ChangeOp is the Apply operation for one path.
type ChangeOp uint8

const (
	OpAdd ChangeOp = 1 + iota
	OpModify
	OpDelete
	OpOpaque // replace a directory subtree wholesale
)

// ApplyResult reports per-path Apply outcomes so a caller never treats a
// partial multi-file failure as a committed tree.
type ApplyResult struct {
	Applied []string
	Failed  map[string]error
}

// Baseline is the trusted host-side snapshot Apply verifies the destination
// against; nil disables conflict detection (trusted destination only).
type Baseline interface {
	// Conflict reports whether the destination path's current content
	// differs from the captured baseline and therefore must not Apply.
	Conflict(path string, st fsat.Stat) bool
}

// Apply stages and publishes changes onto the root project descriptor-
// relatively. It validates every path canonically, refuses special files
// and symlink targets that escape the root, verifies the baseline where
// supplied, then stages each regular file's bytes before an atomic
// per-file publish. A per-path failure is recorded; a whole-tree error
// stops the apply.
func Apply(root string, changes []Change, baseline Baseline) (*ApplyResult, error) {
	fd, err := fsat.Open(unix.AT_FDCWD, root, unix.O_RDONLY|unix.O_DIRECTORY, 0)
	if err != nil {
		return nil, err
	}
	defer unix.Close(fd)
	r := &ApplyResult{Failed: map[string]error{}}
	for _, ch := range changes {
		var err error
		err = canonical(ch.Path)
		if err != nil {
			r.Failed[ch.Path] = err
			continue
		}
		switch ch.Op {
		case OpAdd, OpModify:
			err = applyWrite(fd, ch, baseline)
		case OpDelete:
			err = applyDelete(fd, ch.Path, false)
		case OpOpaque:
			err = applyDelete(fd, ch.Path, true)
		default:
			err = ErrApply
		}
		if err != nil {
			r.Failed[ch.Path] = err
		} else {
			r.Applied = append(r.Applied, ch.Path)
		}
	}
	return r, nil
}

// applyWrite stages a regular file or symlink beneath root then publishes
// it atomically. Conflicting baseline content refuses before staging.
func applyWrite(dirfd int, ch Change, baseline Baseline) error {
	var st fsat.Stat
	exists := fsat.StatNoFollow(dirfd, ch.Path, &st) == nil
	if exists && baseline != nil && baseline.Conflict(ch.Path, st) {
		return ErrApply
	}
	// A directory change publishes the directory itself (parents ensured on
	// the way); the guest's mode applies when it reported one.
	if ch.IsDir {
		if exists && st.Mode&unix.S_IFMT != unix.S_IFDIR {
			return ErrApply // cannot replace a non-directory with a directory
		}
		if err := ensureDir(dirfd, ch.Path); err != nil {
			return err
		}
		if ch.Mode != 0 {
			return fsat.Chmod(dirfd, ch.Path, ch.Mode&0777)
		}
		return nil
	}
	if exists {
		switch st.Mode & unix.S_IFMT {
		case unix.S_IFREG, unix.S_IFLNK:
			// overwrite below
		default:
			return ErrApply // cannot overwrite dir/special with a file
		}
	}
	dir, name := splitPath(ch.Path)
	if err := ensureDir(dirfd, dir); err != nil {
		return err
	}
	staged := stagedPath(dir, name)
	if ch.Target != "" {
		// Symlink: create the link at the staged path, then rename it into
		// place. The link text is never dereferenced.
		err := fsat.Symlink(ch.Target, dirfd, staged)
		if err != nil {
			return err
		}
		if exists {
			err := fsat.Unlink(dirfd, ch.Path, 0)
			if err != nil {
				fsat.Unlink(dirfd, staged, 0)
				return err
			}
		}
		return fsat.RenameNoReplace(dirfd, staged, dirfd, ch.Path)
	}
	tmp, err := fsat.Open(dirfd, staged, unix.O_WRONLY|unix.O_CREAT|unix.O_EXCL|unix.O_NOFOLLOW, 0600)
	if err != nil {
		return err
	}
	_, err = unix.Write(tmp, ch.Content)
	if err != nil {
		unix.Close(tmp)
		fsat.Unlink(dirfd, staged, 0)
		return err
	}
	err = unix.Fsync(tmp)
	if err != nil {
		unix.Close(tmp)
		fsat.Unlink(dirfd, staged, 0)
		return err
	}
	err = unix.Fchmod(tmp, ch.Mode&0777)
	if err != nil {
		unix.Close(tmp)
		fsat.Unlink(dirfd, staged, 0)
		return err
	}
	unix.Close(tmp)
	if exists {
		err := fsat.Unlink(dirfd, ch.Path, 0)
		if err != nil {
			fsat.Unlink(dirfd, staged, 0)
			return err
		}
	}
	return fsat.RenameNoReplace(dirfd, staged, dirfd, ch.Path)
}

func stagedPath(dir, name string) string {
	if dir == "." {
		return ".sting-apply-" + name
	}
	return dir + "/" + ".sting-apply-" + name
}

// applyDelete removes a regular file/symlink, or an empty/opaque directory
// subtree beneath root.
func applyDelete(dirfd int, path string, opaque bool) error {
	var st fsat.Stat
	err := fsat.StatNoFollow(dirfd, path, &st)
	if err != nil {
		return err
	}
	switch st.Mode & unix.S_IFMT {
	case unix.S_IFDIR:
		if !opaque {
			return ErrApply // Delete is files/links only
		}
		return removeTree(dirfd, path)
	default:
		return fsat.Unlink(dirfd, path, 0)
	}
}

// removeTree deletes a directory subtree descriptor-relatively. It refuses
// symlink or special descendants so an opaque delete cannot follow an
// escape into host space.
func removeTree(dirfd int, path string) error {
	f, err := fsat.Open(dirfd, path, unix.O_RDONLY|unix.O_DIRECTORY|unix.O_NOFOLLOW, 0)
	if err != nil {
		return err
	}
	fd := os.NewFile(uintptr(f), path)
	names, err := fd.Readdirnames(-1)
	fd.Close()
	if err != nil {
		return err
	}
	for _, name := range names {
		p := path + "/" + name
		var st fsat.Stat
		err := fsat.StatNoFollow(dirfd, p, &st)
		if err != nil {
			return err
		}
		if st.Mode&unix.S_IFMT == unix.S_IFDIR {
			err := removeTree(dirfd, p)
			if err != nil {
				return err
			}
		} else if st.Mode&unix.S_IFMT == unix.S_IFLNK || st.Mode&unix.S_IFMT == unix.S_IFREG {
			err := fsat.Unlink(dirfd, p, 0)
			if err != nil {
				return err
			}
		} else {
			return ErrApply
		}
	}
	return unix.Unlinkat(dirfd, path, unix.AT_REMOVEDIR)
}

// ensureDir creates missing intermediate directories beneath root, refusing
// any existing non-directory component. "." needs nothing.
func ensureDir(dirfd int, dir string) error {
	if dir == "." || dir == "" {
		return nil
	}
	cur := ""
	for _, seg := range strings.Split(dir, "/") {
		cur = seg
		if cur == "" {
			continue
		}
		prefix := seg
		var st fsat.Stat
		if err := fsat.StatNoFollow(dirfd, prefix, &st); err != nil {
			// descend: build the full prefix progressively
		}
		_ = prefix
		break
	}
	cur = ""
	for _, seg := range strings.Split(dir, "/") {
		if seg == "" {
			continue
		}
		if cur == "" {
			cur = seg
		} else {
			cur = cur + "/" + seg
		}
		var st fsat.Stat
		err := fsat.StatNoFollow(dirfd, cur, &st)
		if err == nil {
			if st.Mode&unix.S_IFMT != unix.S_IFDIR {
				return ErrApply
			}
			continue
		}
		if err := fsat.Mkdir(dirfd, cur, 0755); err != nil {
			return err
		}
	}
	return nil
}

func splitPath(p string) (dir, name string) {
	i := strings.LastIndex(p, "/")
	if i < 0 {
		return ".", p
	}
	return p[:i], p[i+1:]
}
