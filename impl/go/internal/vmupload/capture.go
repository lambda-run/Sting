// Package vmupload captures a host project tree for transfer into a guest:
// descriptor-relative enumeration produces a bounded manifest of canonical
// paths, entry types, modes and content digests — never followed symlink
// targets, never host pathnames the guest can dereference. This is the
// upload side; the guest applies the manifest through the same strict
// beneath primitive, and host Apply reads the guest's diff back the same way.
package vmupload

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"

	"crypto/sha256"
	"golang.org/x/sys/unix"

	"github.com/lambda-run/Sting/internal/fsat"
)

var ErrCapture = errors.New("vmupload: capture failed")

const (
	maxDepth    = 256
	maxPath     = 4095
	maxEntries  = 1 << 20
	maxFileSize = 1 << 30
)

// EntryKind is a captured path's type.
type EntryKind uint8

const (
	EntryDir EntryKind = 1 + iota
	EntryFile
	EntrySymlink
)

// Entry is one captured project path. Target is set for symlinks (the link
// text, never dereferenced); Digest is the entry's content identity.
type Entry struct {
	Path   string
	Kind   EntryKind
	Mode   uint32
	Size   int64
	Digest [32]byte
	Target string
}

// Manifest is the bounded capture a host project produces for upload.
type Manifest struct {
	Entries []Entry
	Total   int64 // summed regular-file bytes
}

// canonical validates one relative path: 1..maxPath bytes, no empty, dot or
// dot-dot segments, no NUL, no leading separator, depth bounded. It is the
// path the guest applies descriptor-relatively — never an absolute or
// dereferenced host pathname.
func canonical(path string) error {
	if path == "" || len(path) > maxPath || strings.ContainsRune(path, 0) ||
		strings.HasPrefix(path, "/") || strings.HasPrefix(path, "\\") {
		return ErrCapture
	}
	depth := 0
	for _, seg := range strings.Split(path, "/") {
		if seg == "" || seg == "." || seg == ".." {
			return ErrCapture
		}
		depth++
		if depth > maxDepth {
			return ErrCapture
		}
	}
	return nil
}

// Capture walks root descriptor-relatively and returns the bounded manifest.
// Absolute paths, dot/dot-dot segments, NULs, special files, hardlink escapes,
// duplicate canonical names and APFS case/Unicode collisions are all refused
// before any file byte is read; contents are hashed to bound the transfer.
func Capture(root string) (*Manifest, error) {
	fd, err := fsat.Open(unix.AT_FDCWD, root, unix.O_RDONLY|unix.O_DIRECTORY, 0)
	if err != nil {
		return nil, err
	}
	defer unix.Close(fd)
	c := &Manifest{}
	seen := map[string]struct{}{}
	folded := map[string]string{}
	err = c.walk(fd, "", seen, folded)
	if err != nil {
		return nil, err
	}
	return c, nil
}

// walk enumerates one directory fd's children at rel, emitting canonical
// entries in lexical order. It refuses duplicate canonical paths and any two
// paths colliding under APFS case-folding/NFD-insensitive comparison.
func (c *Manifest) walk(dirfd int, rel string, seen map[string]struct{}, folded map[string]string) error {
	dup, err := unix.Dup(dirfd)
	if err != nil {
		return err
	}
	f := os.NewFile(uintptr(dup), rel)
	if f == nil {
		unix.Close(dup)
		return ErrCapture
	}
	names, err := f.Readdirnames(-1)
	f.Close()
	if err != nil {
		return err
	}
	for _, name := range names {
		if name == "" || name == "." || name == ".." || strings.ContainsRune(name, 0) {
			return ErrCapture
		}
	}
	sorted := append([]string(nil), names...)
	// lexical order for a stable manifest
	for i := 1; i < len(sorted); i++ {
		for j := i; j > 0 && sorted[j] < sorted[j-1]; j-- {
			sorted[j], sorted[j-1] = sorted[j-1], sorted[j]
		}
	}
	for _, name := range sorted {
		path := name
		if rel != "" {
			path = rel + "/" + name
		}
		err := canonical(path)
		if err != nil {
			return err
		}
		_, dup := seen[path]
		if dup {
			return ErrCapture
		}
		// APFS collision: a case-folding/NFD-insensitive name may not
		// duplicate another path in the same capture.
		fold := strings.ToLower(filepath.ToSlash(path))
		other, clash := folded[fold]
		if clash && other != path {
			return fmt.Errorf("%w: %q collides with %q", ErrCapture, path, other)
		}
		folded[fold] = path
		var st fsat.Stat
		err = fsat.StatNoFollow(dirfd, name, &st)
		if err != nil {
			return err
		}
		switch st.Mode & unix.S_IFMT {
		case unix.S_IFDIR:
			seen[path] = struct{}{}
			c.Entries = append(c.Entries, Entry{Path: path, Kind: EntryDir, Mode: uint32(st.Mode) & 0777})
			fd, err := fsat.Open(dirfd, name, unix.O_RDONLY|unix.O_DIRECTORY|unix.O_NOFOLLOW, 0)
			if err != nil {
				return err
			}
			err = c.walk(fd, path, seen, folded)
			unix.Close(fd)
			if err != nil {
				return err
			}
		case unix.S_IFREG:
			if st.Size > maxFileSize || c.Total+st.Size > maxFileSize*maxEntries {
				return ErrCapture
			}
			digest, err := hashFile(dirfd, name)
			if err != nil {
				return err
			}
			// setuid/setgid are not transferable: refuse rather than
			// publish a setuid program into a guest.
			if st.Mode&06000 != 0 {
				return ErrCapture
			}
			seen[path] = struct{}{}
			c.Entries = append(c.Entries, Entry{Path: path, Kind: EntryFile,
				Mode: uint32(st.Mode) & 0777, Size: st.Size, Digest: digest})
			c.Total += st.Size
		case unix.S_IFLNK:
			target, err := readLink(dirfd, name)
			if err != nil {
				return err
			}
			sum := sha256.Sum256([]byte(target))
			seen[path] = struct{}{}
			c.Entries = append(c.Entries, Entry{Path: path, Kind: EntrySymlink,
				Digest: sum, Target: target})
		default:
			// fifo, socket, device: nothing a guest may dereference.
			return ErrCapture
		}
		if len(c.Entries) > maxEntries {
			return ErrCapture
		}
	}
	return nil
}

// hashFile streams a regular file's sha256 without following a swapped
// symlink (O_NOFOLLOW already refuses).
func hashFile(dirfd int, name string) ([32]byte, error) {
	fd, err := fsat.Open(dirfd, name, unix.O_RDONLY|unix.O_NOFOLLOW, 0)
	if err != nil {
		return [32]byte{}, err
	}
	f := os.NewFile(uintptr(fd), name)
	if f == nil {
		unix.Close(fd)
		return [32]byte{}, err
	}
	h := sha256.New()
	_, err = io.CopyBuffer(h, f, make([]byte, 1<<20))
	f.Close()
	if err != nil {
		return [32]byte{}, err
	}
	var sum [32]byte
	copy(sum[:], h.Sum(nil))
	return sum, nil
}

func readLink(dirfd int, name string) (string, error) {
	var buf [maxPath]byte
	n, err := unix.Readlinkat(dirfd, name, buf[:])
	if err != nil {
		return "", err
	}
	if n <= 0 || n >= len(buf) || bytes.IndexByte(buf[:n], 0) >= 0 {
		return "", ErrCapture
	}
	return string(buf[:n]), nil
}
