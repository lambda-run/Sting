package store

import (
	"path/filepath"
	"sync"
	"syscall"
	"unsafe"
)

// absent returns the objects of objs missing from tier t, checked on
// Workers goroutines, in objs order.
func (s *Store) absent(t Tier, objs []Entry) []Entry {
	if s.objfd[t] < 0 {
		return objs
	}
	miss := make([]bool, len(objs))
	parallel(len(objs), func(i int) {
		miss[i] = !s.hasObject(t, objRel(objs[i].Sum, objs[i].Mode))
	})
	var out []Entry
	for i := range objs {
		if miss[i] {
			out = append(out, objs[i])
		}
	}
	return out
}

// parallel runs f(0..n-1) on up to Workers goroutines.
func parallel(n int, f func(i int)) {
	var wg sync.WaitGroup
	var mu sync.Mutex
	next := 0
	for range min(Workers, n) {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for {
				mu.Lock()
				i := next
				next++
				mu.Unlock()
				if i >= n {
					return
				}
				f(i)
			}
		}()
	}
	wg.Wait()
}

// Each scan counts every inode once. The objects/metadata phase is frozen
// before trees are walked, making their normal hardlink hits lock-free.
// Newly discovered inodes use separate shards; nothing survives the scan.
const usageShards = 32

type usageShard struct {
	mu    sync.Mutex
	seen  map[uint64]struct{}
	total int64
	_     [104]byte // keep the mutable fields on separate cache lines
}

type usageScan struct {
	frozen [usageShards]map[uint64]struct{}
	shards [usageShards]usageShard
}

func usageShardOf(ino uint64) uint64 {
	return (ino ^ ino>>32) & (usageShards - 1)
}

func (u *usageScan) known(ino uint64) bool {
	_, ok := u.frozen[usageShardOf(ino)][ino]
	return ok
}

// count inserts and charges together, after a successful stat. Failed
// stats never suppress another path to the inode.
func (u *usageScan) count(ino uint64, blocks int64) bool {
	if u.known(ino) {
		return false
	}
	s := &u.shards[usageShardOf(ino)]
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.seen == nil {
		s.seen = make(map[uint64]struct{})
	}
	_, ok := s.seen[ino]
	if !ok {
		s.seen[ino] = struct{}{}
		s.total += blocks * 512
	}
	return !ok
}

// freeze is called only after the initial phase's workers have joined.
func (u *usageScan) freeze() {
	for i := range u.shards {
		u.frozen[i] = u.shards[i].seen
		u.shards[i].seen = nil
	}
}

func (u *usageScan) bytes() int64 {
	var total int64
	for i := range u.shards {
		total += u.shards[i].total
	}
	return total
}

var direntPool = sync.Pool{New: func() any { b := make([]byte, 16<<10); return &b }}

// dir counts the entries of the open directory fd (closed on return).
func (u *usageScan) dir(fd int, buf []byte) {
	defer syscall.Close(fd)
	for {
		n, err := syscall.Getdents(fd, buf)
		if err != nil || n <= 0 {
			return
		}
		for off := 0; off < n; {
			// struct linux_dirent64: d_ino, d_off, d_reclen, d_type, d_name.
			ino := *(*uint64)(unsafe.Pointer(&buf[off]))
			reclen := int(*(*uint16)(unsafe.Pointer(&buf[off+16])))
			// The kernel's name is NUL-terminated inside this owned buffer.
			name := buf[off+19 : off+reclen]
			off += reclen
			if ino == 0 || name[0] == 0 || (name[0] == '.' && (name[1] == 0 || (name[1] == '.' && name[2] == 0))) || u.known(ino) {
				continue
			}
			var st syscall.Stat_t
			_, _, e := syscall.Syscall6(syscall.SYS_NEWFSTATAT, uintptr(fd), uintptr(unsafe.Pointer(&name[0])), uintptr(unsafe.Pointer(&st)), atSymlinkNofollw, 0, 0)
			if e != 0 || !u.count(st.Ino, st.Blocks) {
				continue
			}
			if st.Mode&syscall.S_IFMT == syscall.S_IFDIR {
				for i, c := range name {
					if c == 0 {
						name = name[:i]
						break
					}
				}
				cfd, err := syscall.Openat(fd, string(name), syscall.O_RDONLY|syscall.O_DIRECTORY|syscall.O_NOFOLLOW|syscall.O_CLOEXEC, 0)
				if err == nil {
					cb := direntPool.Get().(*[]byte)
					u.dir(cfd, *cb)
					direntPool.Put(cb)
				}
			}
		}
	}
}

// usage is U (spec/env.md section 2.8): Σ st_blocks × 512 over the RAM
// tier's files, each inode once.
func (s *Store) usage() int64 { return tierUsage(s.root[RAM]) }

// DiskUsage is Σ st_blocks × 512 over the disk tier, each inode once
// (the disk figure of /env).
func (s *Store) DiskUsage() int64 { return tierUsage(s.root[Disk]) }

// tierUsage sums st_blocks × 512 over a tier, each inode once. objects/
// is scanned first, so the hardlinks of the trees need no stat.
func tierUsage(r string) int64 {
	if r == "" {
		return 0
	}
	u := &usageScan{}
	// stat counts one path; with recurse, a directory's contents too.
	stat := func(p string, recurse bool) {
		var st syscall.Stat_t
		if syscall.Lstat(p, &st) != nil || !u.count(st.Ino, st.Blocks) {
			return
		}
		if !recurse || st.Mode&syscall.S_IFMT != syscall.S_IFDIR {
			return
		}
		fd, err := syscall.Open(p, syscall.O_RDONLY|syscall.O_DIRECTORY|syscall.O_NOFOLLOW|syscall.O_CLOEXEC, 0)
		if err == nil {
			cb := direntPool.Get().(*[]byte)
			u.dir(fd, *cb)
			direntPool.Put(cb)
		}
	}
	scan := func(dir string) {
		ns := names(dir)
		parallel(len(ns), func(i int) { stat(filepath.Join(dir, ns[i]), true) })
	}
	stat(r, false)
	stat(filepath.Join(r, "objects"), false)
	scan(filepath.Join(r, "objects"))
	stat(filepath.Join(r, "trees"), false)
	for _, n := range names(r) {
		if n != "objects" && n != "trees" {
			stat(filepath.Join(r, n), true)
		}
	}
	u.freeze()
	scan(filepath.Join(r, "trees"))
	return u.bytes()
}

// materializeManifest is Materialize for a caller holding the manifest.
func (s *Store) materializeManifest(id string, m *Manifest, t Tier) (string, error) {
	dst := s.TreePath(t, id)
	if s.Resident(t, id) {
		return dst, nil
	}
	s.Begin()
	defer s.End()
	return dst, s.materialize(m, t, dst)
}
