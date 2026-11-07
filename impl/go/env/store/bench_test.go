package store

import (
	"io/fs"
	"os"
	"path/filepath"
	"strconv"
	"syscall"
	"testing"
	"time"
)

// benchRoot is a merged root of the python3 closure (33 Alpine packages)
// prepared on this host; the benchmark is skipped without it. Override with
// STING_BENCH_ROOT.
func benchRoot() string {
	r := os.Getenv("STING_BENCH_ROOT")
	if r == "" {
		r = "/dev/shm/envbench2/merged0"
	}
	return r
}

// importTree stores every directory, regular file and symlink under dir
// as objects in tier t and returns the tree manifest.
func importTree(b *testing.B, s *Store, t Tier, dir string) *Manifest {
	tr := NewTree()
	err := filepath.WalkDir(dir, func(p string, d fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		rel, _ := filepath.Rel(dir, p)
		if rel == "." {
			return nil
		}
		var st syscall.Stat_t
		err = syscall.Lstat(p, &st)
		if err != nil {
			return err
		}
		mode := uint32(st.Mode) & 07777
		switch st.Mode & syscall.S_IFMT {
		case syscall.S_IFDIR:
			tr.Set(Entry{Type: TypeDir, Mode: mode, Path: rel})
		case syscall.S_IFLNK:
			target, err := os.Readlink(p)
			if err != nil {
				return err
			}
			tr.Set(Entry{Type: TypeSymlink, Mode: 0777, Path: rel, Target: target})
		case syscall.S_IFREG:
			f, err := openRead(-100, p)
			if err != nil {
				return err
			}
			o, err := s.PutObject(t, f, mode)
			f.Close()
			if err != nil {
				return err
			}
			tr.Set(Entry{Type: TypeFile, Mode: mode, Size: o.Size, Sum: o.Sum, Path: rel})
		}
		return nil
	})
	if err != nil {
		b.Fatal(err)
	}
	return tr.Manifest()
}

// BenchmarkMaterialize materializes the python3 closure's tree in the RAM
// tier (linkat per file, modes deepest first, rename into trees/<id>)
// with the spec's 8 workers and, for comparison, 1; best-ms is the fastest
// iteration (the C prototype measured 4.3 ms best on this host).
func BenchmarkMaterialize(b *testing.B) {
	root := benchRoot()
	_, err := os.Stat(root)
	if err != nil {
		b.Skip(root + " is missing")
	}
	s := newTestStore(b, true)
	m := importTree(b, s, RAM, root)
	id, err := s.PutManifest(m)
	if err != nil {
		b.Fatal(err)
	}
	files := 0
	for i := range m.Entries {
		if m.Entries[i].Type == TypeFile {
			files++
		}
	}
	dst := s.TreePath(RAM, id)
	for _, workers := range []int{Workers, 1} {
		b.Run("workers="+strconv.Itoa(workers), func(b *testing.B) {
			farmWorkers = workers
			defer func() { farmWorkers = Workers }()
			best := time.Duration(1 << 62)
			for range b.N {
				start := time.Now()
				err := s.materialize(m, RAM, dst)
				if err != nil {
					b.Fatal(err)
				}
				best = min(best, time.Since(start))
				b.StopTimer()
				_, err = forceRemove(dst)
				if err != nil {
					b.Fatal(err)
				}
				b.StartTimer()
			}
			b.ReportMetric(float64(len(m.Entries)), "entries")
			b.ReportMetric(float64(files), "files")
			b.ReportMetric(float64(best.Microseconds())/1000, "best-ms")
		})
	}
}
