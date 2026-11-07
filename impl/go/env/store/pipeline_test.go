package store

import (
	"bytes"
	"crypto/sha256"
	"errors"
	"io"
	"os"
	"path/filepath"
	"strconv"
	"syscall"
	"testing"
)

type pipelineErrorReader struct{ err error }

func (r pipelineErrorReader) Read(p []byte) (int, error) {
	return copy(p, "partial tail"), r.err
}

func TestStreamingObjectBoundaries(t *testing.T) {
	for _, tier := range []Tier{Disk, RAM} {
		t.Run(tier.String(), func(t *testing.T) {
			s := newTestStore(t, tier == RAM)
			for _, size := range []int{0, smallObject - 1, smallObject, smallObject + 1, 3*smallObject + 17} {
				t.Run(strconv.Itoa(size), func(t *testing.T) {
					data := bytes.Repeat([]byte{byte(size), 0x81, 0x37}, (size+2)/3)[:size]
					// LimitReader exercises streaming copying rather than WriterTo.
					o, err := s.PutObject(tier, io.LimitReader(bytes.NewReader(data), int64(size)), 0755)
					if err != nil || o.Sum != sha256.Sum256(data) || o.Size != int64(size) {
						t.Fatalf("object = %+v, error = %v", o, err)
					}
					_, _, err = s.Flush()
					if err != nil {
						t.Fatal(err)
					}
					for _, checkTier := range []Tier{tier, Disk} {
						path := s.ObjectPath(checkTier, o.Sum, o.Mode)
						got, err := os.ReadFile(path)
						if err != nil || !bytes.Equal(got, data) {
							t.Fatalf("%s content differs: %v", path, err)
						}
						var st syscall.Stat_t
						err = syscall.Stat(path, &st)
						if err != nil || st.Mode&07777 != 0755 {
							t.Fatalf("%s mode = %o, error = %v", path, st.Mode&07777, err)
						}
					}
				})
			}
		})
	}
}

func TestPipelineFailureCleanup(t *testing.T) {
	for _, failure := range []string{"copy", "sync", "rename"} {
		t.Run(failure, func(t *testing.T) {
			s := newTestStore(t, false)
			data := bytes.Repeat([]byte("failure"), smallObject)
			b := s.Batch(Disk)
			defer b.Abort()
			reader := io.Reader(io.LimitReader(bytes.NewReader(data), int64(len(data))))
			copyErr := errors.New("injected reader failure")
			if failure == "copy" {
				reader = io.MultiReader(reader, pipelineErrorReader{copyErr})
			}
			o, err := b.PutObject(reader, 0644)
			if failure == "copy" {
				if !errors.Is(err, copyErr) {
					t.Fatalf("copy error = %v", err)
				}
			} else {
				if err != nil {
					t.Fatal(err)
				}
				if s.hasObject(Disk, objRel(o.Sum, o.Mode)) {
					t.Fatal("object published before commit")
				}
				if failure == "sync" {
					fd := s.objfd[Disk]
					s.objfd[Disk] = -1
					_, _, err = b.Commit()
					s.objfd[Disk] = fd
					if !errors.Is(err, syscall.EBADF) {
						t.Fatalf("sync error = %v", err)
					}
				} else {
					// A non-directory shard makes the real rename fail.
					shard := filepath.Join(s.Root(Disk), "objects", objRel(o.Sum, o.Mode)[:2])
					err := os.WriteFile(shard, []byte("blocked"), 0600)
					if err != nil {
						t.Fatal(err)
					}
					_, _, err = b.Commit()
					if !errors.Is(err, syscall.ENOTDIR) {
						t.Fatalf("rename error = %v", err)
					}
				}
				if s.hasObject(Disk, objRel(o.Sum, o.Mode)) {
					t.Fatal("failed object was published")
				}
			}
			entries, err := os.ReadDir(filepath.Join(s.Root(Disk), "tmp"))
			if err != nil || len(entries) != 0 {
				t.Fatalf("temporary entries = %d, error = %v", len(entries), err)
			}
		})
	}
}

func TestFinishObjectClosesAfterChmodFailure(t *testing.T) {
	path := filepath.Join(t.TempDir(), "object")
	err := os.WriteFile(path, []byte("data"), 0600)
	if err != nil {
		t.Fatal(err)
	}
	fd, want, err := chmodFailureFD(path)
	if err != nil {
		t.Fatal(err)
	}
	f := os.NewFile(uintptr(fd), path)
	defer f.Close()
	err = finishObject(f, 0644)
	if !errors.Is(err, want) {
		t.Fatalf("chmod error = %v", err)
	}
	var st syscall.Stat_t
	err = syscall.Fstat(fd, &st)
	if err != syscall.EBADF {
		t.Fatalf("descriptor remains open: %v", err)
	}
}

func TestCopyTierKeepsOffsetsAndErrors(t *testing.T) {
	for _, crossDev := range []bool{false, true} {
		t.Run(strconv.FormatBool(crossDev), func(t *testing.T) {
			s := &Store{crossDev: crossDev}
			data := bytes.Repeat([]byte("offset-sensitive"), 2*smallObject)
			src, err := os.CreateTemp(t.TempDir(), "source")
			if err != nil {
				t.Fatal(err)
			}
			defer src.Close()
			_, err = src.Write(data)
			if err != nil {
				t.Fatal(err)
			}
			_, err = src.Seek(17, io.SeekStart)
			if err != nil {
				t.Fatal(err)
			}
			dst, err := os.CreateTemp(t.TempDir(), "destination")
			if err != nil {
				t.Fatal(err)
			}
			defer dst.Close()
			n, err := s.copyTier(dst, src)
			if err != nil || n != int64(len(data)-17) {
				t.Fatalf("copy = %d, %v", n, err)
			}
			got, err := os.ReadFile(dst.Name())
			if err != nil || !bytes.Equal(got, data[17:]) {
				t.Fatalf("offset copy differs: %v", err)
			}
			offset, err := src.Seek(0, io.SeekCurrent)
			if err != nil || offset != int64(len(data)) {
				t.Fatalf("source offset = %d, %v", offset, err)
			}
			err = src.Close()
			if err != nil {
				t.Fatal(err)
			}
			_, err = s.copyTier(dst, src)
			if !errors.Is(err, os.ErrClosed) {
				t.Fatalf("closed source error = %v", err)
			}
		})
	}
}
