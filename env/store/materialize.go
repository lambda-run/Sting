package store

import (
	"encoding/hex"
	"errors"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"syscall"
	"unsafe"
)

// Workers is the number of materialization threads (spec/env.md 2.7).
const Workers = 8

// farmWorkers is Workers; benchmarks vary it.
var farmWorkers = Workers

// TreePath is trees/<id> of a tier.
func (s *Store) TreePath(t Tier, id string) string {
	return filepath.Join(s.root[t], "trees", id)
}

// Resident reports whether tree id is materialized in tier t.
func (s *Store) Resident(t Tier, id string) bool {
	if s.root[t] == "" {
		return false
	}
	var st syscall.Stat_t
	err := syscall.Lstat(s.TreePath(t, id), &st)
	return err == nil && st.Mode&syscall.S_IFMT == syscall.S_IFDIR
}

// TreeManifest reads trees/<id>.manifest.
func (s *Store) TreeManifest(id string) (*Manifest, error) {
	if !ValidID(id) {
		return nil, errors.New("invalid tree id " + id)
	}
	b, err := os.ReadFile(filepath.Join(s.root[Disk], "trees", id+".manifest"))
	if errors.Is(err, fs.ErrNotExist) {
		return nil, errors.New("tree " + id + " is missing")
	}
	if err != nil {
		return nil, err
	}
	m, err := ParseManifest(b)
	if err == nil && m.Kind != KindTree {
		err = errors.New("not a tree manifest")
	}
	if err != nil {
		return nil, errors.New("tree " + id + ": " + err.Error())
	}
	return m, nil
}

// Materialize builds trees/<id> in tier t from the tier's objects (every
// object must be present there) and returns its path; an existing tree is
// used as is. Concurrent materializations of one tree keep the first.
func (s *Store) Materialize(id string, t Tier) (string, error) {
	if s.root[t] == "" {
		return "", errors.New("no " + t.String() + " tier")
	}
	dst := s.TreePath(t, id)
	if s.Resident(t, id) {
		return dst, nil
	}
	m, err := s.TreeManifest(id)
	if err != nil {
		return "", err
	}
	s.Begin()
	defer s.End()
	return dst, s.materialize(m, t, dst)
}

func (s *Store) materialize(m *Manifest, t Tier, dst string) error {
	tmp := s.TempPath(t, "tree")
	err := os.Mkdir(tmp, 0700)
	if err != nil {
		return err
	}
	err = Farm(m, s.objfd[t], tmp)
	if err == nil && t == Disk {
		// A disk tree is durable before it is published (spec 2.7).
		err = s.syncDisk()
	}
	if err == nil {
		err = renameNoReplace(-100, tmp, -100, dst)
		if errnoIs(err, syscall.EEXIST) {
			_, err = forceRemove(tmp)
			return err
		}
		if err != nil {
			err = &os.LinkError{Op: "rename", Old: tmp, New: dst, Err: err}
		}
	}
	if err != nil {
		forceRemove(tmp)
	}
	return err
}

// farm is one materialization: the manifest's directories with their
// children, built by Workers goroutines split by directory.
type farm struct {
	m     *Manifest
	objfd int
	dirs  []int32   // entry index per directory; dirs[0] = -1 is the root
	dirOf []int32   // directory index per entry (directories only)
	kids  [][]int32 // entry indexes per directory
	fds   []int     // open fd per directory while it is processed
	queue chan int32
	mu    sync.Mutex
	left  int
	err   error
}

// Farm creates the entries of a complete tree manifest under the existing
// directory root: directories 0700, files linkat of objects/<rel> under
// objfd (copied on EMLINK), symlinks. Each directory is worked on through
// its own fd, so once its entries exist it gets its recorded mode (the
// root 0755) without affecting work below it.
func Farm(m *Manifest, objfd int, root string) error {
	f := &farm{m: m, objfd: objfd, dirOf: make([]int32, len(m.Entries))}
	index := make(map[string]int32, len(m.Entries)/8+1)
	index[""] = 0
	f.dirs = append(f.dirs, -1)
	for i := range m.Entries {
		if m.Entries[i].Type == TypeDir {
			f.dirOf[i] = int32(len(f.dirs))
			index[m.Entries[i].Path] = int32(len(f.dirs))
			f.dirs = append(f.dirs, int32(i))
		}
	}
	f.kids = make([][]int32, len(f.dirs))
	counts := make([]int, len(f.dirs))
	for i := range m.Entries {
		d, ok := index[parent(m.Entries[i].Path)]
		if !ok {
			return errors.New("tree manifest lacks the parent directory of " + m.Entries[i].Path)
		}
		counts[d]++
	}
	// Give every directory an exact slice of one backing array. Appending
	// its children then neither allocates nor copies earlier indexes.
	kids := make([]int32, len(m.Entries))
	for d, n := range counts {
		f.kids[d] = kids[:0:n]
		kids = kids[n:]
	}
	for i := range m.Entries {
		d := index[parent(m.Entries[i].Path)]
		f.kids[d] = append(f.kids[d], int32(i))
	}
	f.fds = make([]int, len(f.dirs))
	fd, err := syscall.Open(root, syscall.O_RDONLY|syscall.O_DIRECTORY|syscall.O_CLOEXEC, 0)
	if err != nil {
		return &os.PathError{Op: "open", Path: root, Err: err}
	}
	f.fds[0] = fd
	f.queue = make(chan int32, len(f.dirs))
	f.left = 1
	f.queue <- 0
	var wg sync.WaitGroup
	for range farmWorkers {
		wg.Add(1)
		go func() {
			defer wg.Done()
			var buf [2][]byte
			buf[0], buf[1] = make([]byte, 0, 256), make([]byte, 0, 256)
			for d := range f.queue {
				f.dir(d, &buf)
			}
		}()
	}
	wg.Wait()
	return f.err
}

// missingObject is a materialization that found an object absent.
type missingObject struct{ name string }

func (e *missingObject) Error() string { return "object " + e.name + " is missing" }

func (f *farm) fail(err error) {
	f.mu.Lock()
	if f.err == nil {
		f.err = err
	}
	f.mu.Unlock()
}

func (f *farm) failed() bool {
	f.mu.Lock()
	defer f.mu.Unlock()
	return f.err != nil
}

// cpath appends s and a NUL to buf[:0]; ok is false when s holds a NUL.
func cpath(buf []byte, s string) ([]byte, bool) {
	buf = append(append(buf[:0], s...), 0)
	return buf, strings.IndexByte(s, 0) < 0
}

// atCall runs a *at system call on NUL-terminated paths without entering
// the scheduler (tmpfs and local directory operations do not block long).
func atCall(trap uintptr, a0 uintptr, p1 []byte, a2 uintptr, p3 []byte, a4 uintptr) error {
	var u3 uintptr
	if p3 != nil {
		u3 = uintptr(unsafe.Pointer(&p3[0]))
	}
	_, _, e := syscall.RawSyscall6(trap, a0, uintptr(unsafe.Pointer(&p1[0])), a2, u3, a4, 0)
	if e != 0 {
		return e
	}
	return nil
}

// dir creates the children of directory d and queues its subdirectories.
// buf holds the worker's scratch path buffers.
func (f *farm) dir(d int32, buf *[2][]byte) {
	fd := f.fds[d]
	if !f.failed() {
		for _, i := range f.kids[d] {
			e := &f.m.Entries[i]
			var ok1, ok2 bool
			buf[0], ok1 = cpath(buf[0], e.Path[strings.LastIndexByte(e.Path, '/')+1:])
			name := buf[0]
			var err error
			switch e.Type {
			case TypeDir:
				err = atCall(syscall.SYS_MKDIRAT, uintptr(fd), name, 0700, nil, 0)
				if err == nil {
					var nfd int
					r, _, errno := syscall.RawSyscall6(syscall.SYS_OPENAT, uintptr(fd), uintptr(unsafe.Pointer(&name[0])), syscall.O_RDONLY|syscall.O_DIRECTORY|syscall.O_NOFOLLOW|syscall.O_CLOEXEC, 0, 0, 0)
					nfd = int(r)
					if errno != 0 {
						err = errno
					}
					if err == nil {
						c := f.dirOf[i]
						f.fds[c] = nfd
						f.mu.Lock()
						f.left++
						f.mu.Unlock()
						f.queue <- c
					}
				}
			case TypeFile:
				b := hex.AppendEncode(buf[1][:0], e.Sum[:1])
				b = append(b, '/')
				b = hex.AppendEncode(b, e.Sum[1:])
				b = append(appendMode(append(b, '-'), e.Mode), 0)
				buf[1], ok2 = b, true
				err = atCall(syscall.SYS_LINKAT, uintptr(f.objfd), b, uintptr(fd), name, 0)
				if err == syscall.EMLINK {
					err = copyAt(f.objfd, string(b[:len(b)-1]), fd, string(name[:len(name)-1]), e.Mode)
				}
				if err == syscall.ENOENT {
					err = &missingObject{e.Object()}
				}
			case TypeSymlink:
				buf[1], ok2 = cpath(buf[1], e.Target)
				_, _, errno := syscall.RawSyscall(syscall.SYS_SYMLINKAT, uintptr(unsafe.Pointer(&buf[1][0])), uintptr(fd), uintptr(unsafe.Pointer(&name[0])))
				if errno != 0 {
					err = errno
				}
			}
			if !ok1 || (e.Type != TypeDir && !ok2) {
				err = syscall.EINVAL
			}
			if err != nil {
				_, isErrno := err.(syscall.Errno)
				if isErrno {
					err = &os.PathError{Op: "materialize", Path: e.Path, Err: err}
				}
				f.fail(err)
				break
			}
		}
	}
	mode := f.dirMode(d)
	if mode != 0700 && !f.failed() {
		_, _, errno := syscall.RawSyscall(syscall.SYS_FCHMOD, uintptr(fd), uintptr(mode), 0)
		if errno != 0 {
			path := "."
			if d != 0 {
				path = f.m.Entries[f.dirs[d]].Path
			}
			f.fail(&os.PathError{Op: "chmod", Path: path, Err: errno})
		}
	}
	syscall.Close(fd)
	f.mu.Lock()
	f.left--
	done := f.left == 0
	f.mu.Unlock()
	if done {
		close(f.queue)
	}
}

// copyAt copies object rel to (dirfd, name) with mode (the EMLINK case).
func copyAt(objfd int, rel string, dirfd int, name string, mode uint32) error {
	src, err := openRead(objfd, rel)
	if err != nil {
		return err
	}
	defer src.Close()
	dfd, err := syscall.Openat(dirfd, name, syscall.O_WRONLY|syscall.O_CREAT|syscall.O_EXCL|syscall.O_CLOEXEC, 0600)
	if err != nil {
		return err
	}
	dst := os.NewFile(uintptr(dfd), name)
	_, err = io.Copy(dst, src)
	if err == nil {
		err = syscall.Fchmod(dfd, mode)
	}
	cerr := dst.Close()
	if err == nil {
		err = cerr
	}
	return err
}

// dirMode is the mode directory d of a farm gets: its recorded mode, 0755
// for the root.
func (f *farm) dirMode(d int32) uint32 {
	if d == 0 {
		return 0755
	}
	return f.m.Entries[f.dirs[d]].Mode
}

// forceRemove removes path and everything below it, making directories
// writable first; it returns the bytes freed (st_blocks × 512 of every
// inode whose last link it removed).
func forceRemove(path string) (int64, error) {
	var st syscall.Stat_t
	err := syscall.Lstat(path, &st)
	if err == syscall.ENOENT {
		return 0, nil
	}
	if err != nil {
		return 0, &os.PathError{Op: "lstat", Path: path, Err: err}
	}
	var freed int64
	if st.Mode&syscall.S_IFMT == syscall.S_IFDIR {
		if st.Mode&0700 != 0700 {
			err = syscall.Chmod(path, 0700)
			if err != nil {
				return 0, &os.PathError{Op: "chmod", Path: path, Err: err}
			}
		}
		ents, err := os.ReadDir(path)
		if err != nil {
			return 0, err
		}
		for _, e := range ents {
			n, err := forceRemove(filepath.Join(path, e.Name()))
			freed += n
			if err != nil {
				return freed, err
			}
		}
		err = syscall.Rmdir(path)
		if err != nil {
			return freed, &os.PathError{Op: "rmdir", Path: path, Err: err}
		}
		return freed + st.Blocks*512, nil
	}
	err = syscall.Unlink(path)
	if err != nil {
		return 0, &os.PathError{Op: "unlink", Path: path, Err: err}
	}
	if st.Nlink <= 1 {
		freed = st.Blocks * 512
	}
	return freed, nil
}
