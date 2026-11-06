//go:build darwin

package sandbox

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"time"
)

// guestRoot is a Root over the sandbox's guest workspace: every op is an
// exec over the wire, so writes reach the guest's upper layer and the host
// lower stays untouched until Apply.
type guestRoot struct {
	s    *Sandbox
	path string // ws-relative subroot ("" = ws root)
}

// ws converts a root-relative name into the guest workspace path.
func (r *guestRoot) ws(name string) (string, error) {
	clean := filepath.ToSlash(filepath.Clean("/" + name))
	rel := filepath.Join(r.path, clean)
	p := r.s.wsPath() + "/" + rel
	if p != r.s.wsPath() && !strings.HasPrefix(p, r.s.wsPath()+"/") {
		return "", errors.New("sandbox: path escapes the root")
	}
	return p, nil
}

func (r *guestRoot) Name() string { return r.s.wsPath() + "/" + r.path }
func (r *guestRoot) Close() error { return nil }

// run runs a guest command with optional stdin and returns stdout bytes.
func (r *guestRoot) run(stdin []byte, argv ...string) ([]byte, error) {
	return r.s.guestExec(argv, stdin)
}

// stat parses `stat -c` output into a FileInfo.
type fileInfo struct {
	name  string
	size  int64
	mode  fs.FileMode
	mtime time.Time
}

func (fi fileInfo) Name() string       { return fi.name }
func (fi fileInfo) Size() int64        { return fi.size }
func (fi fileInfo) Mode() fs.FileMode  { return fi.mode }
func (fi fileInfo) ModTime() time.Time { return fi.mtime }
func (fi fileInfo) IsDir() bool        { return fi.mode.IsDir() }
func (fi fileInfo) Sys() any           { return nil }

func (r *guestRoot) stat(name string, deref bool) (fs.FileInfo, error) {
	p, err := r.ws(name)
	if err != nil {
		return nil, err
	}
	// busybox stat: %s size %f mode-hex %Y mtime %F type %N name
	argv := []string{"stat"}
	if deref {
		argv = append(argv, "-L")
	}
	argv = append(argv, "-c", "%s %f %Y %F %N", p)
	out, err := r.run(nil, argv...)
	if err != nil {
		return nil, &fs.PathError{Op: "stat", Path: name, Err: fs.ErrNotExist}
	}
	f := strings.Fields(string(out))
	if len(f) < 5 {
		return nil, &fs.PathError{Op: "stat", Path: name, Err: fs.ErrNotExist}
	}
	size, _ := strconv.ParseInt(f[0], 10, 64)
	raw, _ := strconv.ParseUint(f[1], 16, 32)
	mtime, _ := strconv.ParseInt(f[2], 10, 64)
	mode := fs.FileMode(raw & 0o7777)
	switch f[3] {
	case "directory":
		mode |= fs.ModeDir
	case "symbolic link":
		mode |= fs.ModeSymlink
	case "socket":
		mode |= fs.ModeSocket
	case "fifo":
		mode |= fs.ModeNamedPipe
	}
	return fileInfo{name: filepath.Base(p), size: size, mode: mode,
		mtime: time.Unix(mtime, 0)}, nil
}

func (r *guestRoot) Stat(name string) (fs.FileInfo, error)  { return r.stat(name, true) }
func (r *guestRoot) Lstat(name string) (fs.FileInfo, error) { return r.stat(name, false) }

// guestFile is an fs.File over fetched bytes; reads only.
type guestFile struct {
	io.Reader
	info fs.FileInfo
}

func (f *guestFile) Stat() (fs.FileInfo, error) { return f.info, nil }
func (f *guestFile) Close() error               { return nil }

func (r *guestRoot) ReadFile(name string) ([]byte, error) {
	p, err := r.ws(name)
	if err != nil {
		return nil, err
	}
	out, err := r.run(nil, "cat", p)
	if err != nil {
		return nil, &fs.PathError{Op: "open", Path: name, Err: fs.ErrNotExist}
	}
	return out, nil
}

func (r *guestRoot) Open(name string) (fs.File, error) {
	data, err := r.ReadFile(name)
	if err != nil {
		return nil, err
	}
	fi, _ := r.stat(name, true)
	return &guestFile{Reader: bytes.NewReader(data), info: fi}, nil
}

func (r *guestRoot) OpenFile(name string, flag int, perm fs.FileMode) (fs.File, error) {
	if flag&(os.O_WRONLY|os.O_RDWR|os.O_APPEND|os.O_CREATE|os.O_TRUNC) != 0 {
		return nil, errors.New("sandbox: OpenFile write mode unsupported on the guest root")
	}
	return r.Open(name)
}

func (r *guestRoot) WriteFile(name string, data []byte, perm fs.FileMode) error {
	p, err := r.ws(name)
	if err != nil {
		return err
	}
	if _, err := r.run(nil, "mkdir", "-p", filepath.Dir(p)); err != nil {
		return err
	}
	if _, err := r.run(data, "sh", "-c", "cat > "+shellQ(p)); err != nil {
		return err
	}
	_, err = r.run(nil, "chmod", fmt.Sprintf("%o", perm&0o777), p)
	return err
}

func (r *guestRoot) Mkdir(path string, perm fs.FileMode) error {
	p, err := r.ws(path)
	if err != nil {
		return err
	}
	_, err = r.run(nil, "mkdir", p)
	if err == nil {
		_, err = r.run(nil, "chmod", fmt.Sprintf("%o", perm&0o777), p)
	}
	return err
}

func (r *guestRoot) MkdirAll(path string, perm fs.FileMode) error {
	p, err := r.ws(path)
	if err != nil {
		return err
	}
	_, err = r.run(nil, "mkdir", "-p", p)
	return err
}

func (r *guestRoot) Remove(name string) error {
	p, err := r.ws(name)
	if err != nil {
		return err
	}
	_, err = r.run(nil, "rm", "-f", p)
	return err
}

func (r *guestRoot) RemoveAll(path string) error {
	p, err := r.ws(path)
	if err != nil {
		return err
	}
	_, err = r.run(nil, "rm", "-rf", p)
	return err
}

func (r *guestRoot) Rename(oldname, newname string) error {
	o, err := r.ws(oldname)
	if err != nil {
		return err
	}
	n, err := r.ws(newname)
	if err != nil {
		return err
	}
	_, err = r.run(nil, "mv", o, n)
	return err
}

func (r *guestRoot) Chmod(name string, mode fs.FileMode) error {
	p, err := r.ws(name)
	if err != nil {
		return err
	}
	_, err = r.run(nil, "chmod", fmt.Sprintf("%o", mode&0o777), p)
	return err
}

func (r *guestRoot) Symlink(oldname, newname string) error {
	n, err := r.ws(newname)
	if err != nil {
		return err
	}
	_, err = r.run(nil, "ln", "-sf", oldname, n)
	return err
}

func (r *guestRoot) Link(oldname, newname string) error {
	o, err := r.ws(oldname)
	if err != nil {
		return err
	}
	n, err := r.ws(newname)
	if err != nil {
		return err
	}
	_, err = r.run(nil, "ln", o, n)
	return err
}

func (r *guestRoot) Readlink(name string) (string, error) {
	p, err := r.ws(name)
	if err != nil {
		return "", err
	}
	out, err := r.run(nil, "readlink", p)
	if err != nil {
		return "", err
	}
	return strings.TrimSpace(string(out)), nil
}

func (r *guestRoot) OpenRoot(name string) (Root, error) {
	st, err := r.stat(name, true)
	if err != nil {
		return nil, err
	}
	if !st.IsDir() {
		return nil, &fs.PathError{Op: "openroot", Path: name, Err: errors.New("not a directory")}
	}
	return &guestRoot{s: r.s, path: filepath.Join(r.path, filepath.Clean(name))}, nil
}

func (r *guestRoot) FS() fs.FS { return guestFS{r} }

// guestFS adapts guestRoot to fs.FS for Open/ReadDir/ReadFile helpers.
type guestFS struct{ r *guestRoot }

func (g guestFS) Open(name string) (fs.File, error) {
	if name == "." {
		return &guestDir{r: g.r, name: "."}, nil
	}
	st, err := g.r.stat(name, true)
	if err != nil {
		return nil, err
	}
	if st.IsDir() {
		return &guestDir{r: g.r, name: name}, nil
	}
	return g.r.Open(name)
}

// guestDir is a directory fs.File whose ReadDir lists the guest's entries.
type guestDir struct {
	r    *guestRoot
	name string
	seen bool
	list []fs.DirEntry
}

func (d *guestDir) Stat() (fs.FileInfo, error) { return d.r.stat(d.name, true) }
func (d *guestDir) Read([]byte) (int, error)   { return 0, errors.New("is a directory") }
func (d *guestDir) Close() error               { return nil }

func (d *guestDir) ReadDir(n int) ([]fs.DirEntry, error) {
	if !d.seen {
		d.seen = true
		out, err := d.r.run(nil, "ls", "-A", d.name)
		if err != nil {
			return nil, err
		}
		for _, l := range strings.Split(strings.TrimSpace(string(out)), "\n") {
			if l == "" {
				continue
			}
			st, _ := d.r.stat(filepath.Join(d.name, l), false)
			d.list = append(d.list, fs.FileInfoToDirEntry(st))
		}
		sort.Slice(d.list, func(i, j int) bool { return d.list[i].Name() < d.list[j].Name() })
	}
	if n <= 0 {
		l := d.list
		d.list = nil
		return l, nil
	}
	if len(d.list) == 0 {
		return nil, io.EOF
	}
	k := min(n, len(d.list))
	out := d.list[:k]
	d.list = d.list[k:]
	return out, nil
}

// Root returns the sandbox's project-rooted file view over the guest
// workspace: writes reach the guest upper, never the host lower.
func (s *Sandbox) Root() (Root, error) {
	return &guestRoot{s: s}, nil
}
