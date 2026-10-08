package store

import (
	"errors"
	"io"
	"os"
	"sync"
	"syscall"
)

// writeBehind copies new RAM-tier objects to the disk tier in the
// background (spec/env.md section 2.8): whatever is queued when a batch
// starts is copied into the disk tier's tmp/ by Workers goroutines, made
// durable by one syncfs, then renamed into place.
type writeBehind struct {
	s       *Store
	mu      sync.Mutex
	cond    *sync.Cond
	queue   []wbItem
	pending int  // queued + in the current batch
	running bool // the batch loop is active
	stopped bool
	objects int
	bytes   int64
	err     error
}

type wbItem struct {
	sum  [32]byte
	mode uint32
}

// staged is one copied, not yet renamed object of a batch.
type staged struct {
	tmp, rel string
	size     int64
}

func (w *writeBehind) init(s *Store) {
	w.s = s
	w.cond = sync.NewCond(&w.mu)
}

// count records an object persisted outside the queue.
func (w *writeBehind) count(n int64) {
	w.mu.Lock()
	w.objects++
	w.bytes += n
	w.mu.Unlock()
}

func (w *writeBehind) add(sum [32]byte, mode uint32) {
	w.mu.Lock()
	defer w.mu.Unlock()
	if w.stopped {
		return
	}
	w.queue = append(w.queue, wbItem{sum, mode})
	w.pending++
	if !w.running {
		w.running = true
		go w.loop()
	}
}

// loop runs batches until the queue is empty.
func (w *writeBehind) loop() {
	for {
		w.mu.Lock()
		batch := w.queue
		w.queue = nil
		if len(batch) == 0 {
			w.running = false
			w.mu.Unlock()
			return
		}
		w.mu.Unlock()
		n, size, err := w.s.persistBatch(batch)
		w.mu.Lock()
		w.objects += n
		w.bytes += size
		if err != nil && w.err == nil {
			w.err = errors.New("write-behind: " + err.Error())
		}
		w.pending -= len(batch)
		w.cond.Broadcast()
		w.mu.Unlock()
	}
}

// persistBatch copies RAM objects to the disk tier: staged in tmp/ on
// Workers goroutines, one syncfs, then renamed. It returns the objects
// (and bytes) it created.
func (s *Store) persistBatch(batch []wbItem) (int, int64, error) {
	s.Begin()
	defer s.End()
	out := make([]staged, len(batch))
	errs := make([]error, len(batch))
	parallel(len(batch), func(i int) {
		out[i], errs[i] = s.stage(batch[i].sum, batch[i].mode)
	})
	var first error
	for _, err := range errs {
		if err != nil && first == nil {
			first = err
		}
	}
	dirty := false
	for i := range out {
		dirty = dirty || out[i].tmp != ""
	}
	if dirty {
		err := s.syncDisk()
		if err != nil {
			for i := range out {
				if out[i].tmp != "" {
					os.Remove(out[i].tmp)
				}
			}
			return 0, 0, err
		}
	}
	n, size := 0, int64(0)
	for i := range out {
		if out[i].tmp == "" {
			continue
		}
		created, err := s.placeObject(Disk, out[i].tmp, out[i].rel)
		if err != nil && first == nil {
			first = err
		}
		if created {
			n++
			size += out[i].size
		}
	}
	return n, size, first
}

// stage copies a RAM object into the disk tier's tmp/ with its mode,
// without syncing; tmp is "" when the disk tier already has it.
func (s *Store) stage(sum [32]byte, mode uint32) (staged, error) {
	rel := objRel(sum, mode)
	if s.hasObject(Disk, rel) {
		return staged{}, nil
	}
	src, err := openRead(s.objfd[RAM], rel)
	if err != nil {
		return staged{}, err
	}
	defer src.Close()
	tmp := s.TempPath(Disk, "")
	f, err := os.OpenFile(tmp, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0600)
	if err != nil {
		return staged{}, err
	}
	n, err := io.Copy(f, src)
	if err == nil {
		err = finishObject(f, RAM, mode) // chmod and close; syncfs follows
	} else {
		f.Close()
	}
	if err != nil {
		os.Remove(tmp)
		return staged{}, err
	}
	return staged{tmp: tmp, rel: rel, size: n}, nil
}

// syncDisk is syncfs(2) on the disk tier's filesystem.
func (s *Store) syncDisk() error {
	_, _, e := syscall.Syscall(sysSyncfs, uintptr(s.objfd[Disk]), 0, 0)
	if e != 0 {
		return &os.PathError{Op: "syncfs", Path: s.root[Disk], Err: e}
	}
	return nil
}

// Flush waits until every queued object is on the disk tier and returns
// how many objects (and bytes) the write-behind copied since Open, with
// the first copy error (the persist phase of spec/env.md section 7).
func (s *Store) Flush() (int, int64, error) {
	w := &s.wb
	w.mu.Lock()
	defer w.mu.Unlock()
	for w.pending > 0 {
		w.cond.Wait()
	}
	return w.objects, w.bytes, w.err
}

func (w *writeBehind) stop() {
	w.mu.Lock()
	w.stopped = true
	w.mu.Unlock()
}
