// apply_manifest.go - guest-side manifest apply: reconstruct a captured
// host project tree beneath a destination root descriptor-relatively. The
// same strict beneath primitive, canonical validation and refusal rules as
// host Apply apply; file bytes arrive as a bounded reader the guest streams
// into staged, atomically-published files. Never a host pathname or a
// followed symlink target.
package vmupload

import (
	"crypto/sha256"
	"hash"
	"io"

	"golang.org/x/sys/unix"

	"github.com/lambda-run/Sting/internal/fsat"
)

// Content supplies one file's bytes for manifest apply; Size must match the
// manifest entry's recorded size.
type Content interface {
	io.ReaderAt
	Size() int64
}

// ApplyManifest reconstructs the captured tree beneath root: directories
// first, then regular files staged+fsync+rename-published, then symlinks.
// Every path is re-validated canonically and special content refuses before
// any byte writes; a content/size/digest mismatch fails the whole apply.
func ApplyManifest(root string, m *Manifest, read func(e Entry) (Content, error)) error {
	fd, err := fsat.Open(unix.AT_FDCWD, root, unix.O_RDONLY|unix.O_DIRECTORY, 0)
	if err != nil {
		return err
	}
	defer unix.Close(fd)
	// Directories first so file staging always has a parent.
	for _, e := range m.Entries {
		if e.Kind != EntryDir {
			continue
		}
		if err := canonical(e.Path); err != nil {
			return err
		}
		if err := ensureDir(fd, e.Path); err != nil {
			return err
		}
		if err := fsat.Chmod(fd, e.Path, e.Mode&0777); err != nil {
			return err
		}
	}
	for _, e := range m.Entries {
		if e.Kind != EntryFile {
			continue
		}
		if err := applyFileEntry(fd, e, read); err != nil {
			return err
		}
	}
	for _, e := range m.Entries {
		if e.Kind != EntrySymlink {
			continue
		}
		if err := canonical(e.Path); err != nil {
			return err
		}
		dir, name := splitPath(e.Path)
		if err := ensureDir(fd, dir); err != nil {
			return err
		}
		if err := fsat.Symlink(e.Target, fd, e.Path); err != nil {
			return err
		}
		_ = name
	}
	return nil
}

// applyFileEntry streams one regular file's content into a staged sibling
// and publishes it atomically; a size or digest mismatch refuses.
func applyFileEntry(dirfd int, e Entry, read func(Entry) (Content, error)) error {
	if err := canonical(e.Path); err != nil {
		return err
	}
	dir, name := splitPath(e.Path)
	if err := ensureDir(dirfd, dir); err != nil {
		return err
	}
	c, err := read(e)
	if err != nil {
		return err
	}
	if c == nil || c.Size() != e.Size {
		return ErrApply
	}
	staged := stagedPath(dir, name)
	tmp, err := fsat.Open(dirfd, staged, unix.O_WRONLY|unix.O_CREAT|unix.O_EXCL|unix.O_NOFOLLOW, 0600)
	if err != nil {
		return err
	}
	h := newDigest()
	buf := make([]byte, 1<<20)
	written := int64(0)
	for off := int64(0); off < e.Size; off += int64(len(buf)) {
		n := int64(len(buf))
		if e.Size-off < n {
			n = e.Size - off
		}
		nn, err := c.ReadAt(buf[:n], off)
		if err != nil && err != io.EOF {
			unix.Close(tmp)
			fsat.Unlink(dirfd, staged, 0)
			return err
		}
		if nn <= 0 {
			break
		}
		h.Write(buf[:nn])
		if _, err := unix.Write(tmp, buf[:nn]); err != nil {
			unix.Close(tmp)
			fsat.Unlink(dirfd, staged, 0)
			return err
		}
		written += int64(nn)
	}
	if err := unix.Fsync(tmp); err != nil {
		unix.Close(tmp)
		fsat.Unlink(dirfd, staged, 0)
		return err
	}
	sum := sumDigest(h)
	if written != e.Size || sum != e.Digest {
		unix.Close(tmp)
		fsat.Unlink(dirfd, staged, 0)
		return ErrApply
	}
	if err := unix.Fchmod(tmp, e.Mode&0777); err != nil {
		unix.Close(tmp)
		fsat.Unlink(dirfd, staged, 0)
		return err
	}
	unix.Close(tmp)
	return fsat.RenameNoReplace(dirfd, staged, dirfd, e.Path)
}

func newDigest() hash.Hash { return sha256.New() }

func sumDigest(h hash.Hash) [32]byte { var s [32]byte; copy(s[:], h.Sum(nil)); return s }
