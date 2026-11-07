package store

import (
	"errors"
	"io"
	"os"
	"sync"
)

// pending is an object written into a tier's tmp/ and waiting for its
// rename (and, in the disk tier, for the syncfs that makes it durable).
type pending struct {
	tmp, rel string
	size     int64
	created  bool // set by the rename
}

// groupCommit lets concurrent disk-tier writers share a durability barrier: every
// request queued while a syncfs runs is made durable by the next one
// (on Linux, one syncfs per batch; Darwin additionally flushes staged files
// individually, spec/env.md 2.7).
type groupCommit struct {
	mu      sync.Mutex
	queue   []*commitReq
	running bool
}

type commitReq struct {
	items []*pending
	done  chan struct{}
	err   error
}

// publish renames staged objects of tier t into objects/; in the disk tier
// a platform barrier, shared with concurrent publishers, precedes the renames.
func (s *Store) publish(t Tier, items []*pending) error {
	if len(items) == 0 {
		return nil
	}
	if t != Disk {
		return s.renameAll(t, items, nil)
	}
	req := &commitReq{items: items, done: make(chan struct{})}
	g := &s.group
	g.mu.Lock()
	g.queue = append(g.queue, req)
	if g.running {
		g.mu.Unlock()
		<-req.done
		return req.err
	}
	g.running = true
	for len(g.queue) > 0 {
		reqs := g.queue
		g.queue = nil
		g.mu.Unlock()
		err := s.syncDisk()
		for _, r := range reqs {
			r.err = s.renameAll(Disk, r.items, err)
			close(r.done)
		}
		g.mu.Lock()
	}
	g.running = false
	g.mu.Unlock()
	return req.err
}

// renameAll renames staged objects into place (RENAME_NOREPLACE: an
// existing object keeps its name and the copy is discarded). After a
// failed syncfs nothing is renamed and every copy is removed.
func (s *Store) renameAll(t Tier, items []*pending, syncErr error) error {
	if syncErr != nil {
		for _, p := range items {
			os.Remove(p.tmp)
		}
		return syncErr
	}
	var first error
	for _, p := range items {
		created, err := s.placeObject(t, p.tmp, p.rel)
		p.created = created
		if err != nil && first == nil {
			first = err
		}
	}
	return first
}

// Batch writes many objects of one tier and publishes them together: in
// the disk tier with one syncfs before all their renames, which makes a
// package's objects durable at the cost of one syncfs instead of one
// fsync per file. Objects are invisible until Commit; manifests that name
// them must be published after Commit. A Batch is used by one goroutine.
type Batch struct {
	s       *Store
	t       Tier
	items   []*pending
	staged  map[objKey]bool
	n       int
	bytes   int64
	done    bool
	lockErr error
}

// Batch starts a batch of object writes into tier t; it holds the shared
// store lock until Commit or Abort.
func (s *Store) Batch(t Tier) *Batch {
	b := &Batch{s: s, t: t, staged: map[objKey]bool{}}
	if s.root[t] == "" {
		b.lockErr = errors.New("no " + t.String() + " tier")
		return b
	}
	s.Begin()
	return b
}

// PutObject writes r's content as object (sha256, mode) into the batch
// and returns its sum and size; New is not set (Commit counts the objects
// the batch created). In the RAM tier the object is published at once.
func (b *Batch) PutObject(r io.Reader, mode uint32) (Object, error) {
	if b.lockErr != nil {
		return Object{}, b.lockErr
	}
	if b.done {
		return Object{}, errors.New("batch already committed")
	}
	if b.t != Disk {
		o, err := b.s.PutObject(b.t, r, mode)
		if err == nil && o.New {
			b.n++
			b.bytes += o.Size
		}
		o.New = false
		return o, err
	}
	o, p, err := b.s.stageObject(b.t, r, mode)
	if err != nil || p == nil {
		return o, err
	}
	k := objKey{o.Sum, mode}
	if b.staged[k] {
		os.Remove(p.tmp)
		return o, nil
	}
	b.staged[k] = true
	b.items = append(b.items, p)
	return o, nil
}

// Commit publishes the batch's objects and returns how many objects (and
// bytes) it created; the batch cannot be used afterwards.
func (b *Batch) Commit() (int, int64, error) {
	if b.lockErr != nil {
		return 0, 0, b.lockErr
	}
	if b.done {
		return b.n, b.bytes, nil
	}
	b.done = true
	defer b.s.End()
	err := b.s.publish(b.t, b.items)
	for _, p := range b.items {
		if p.created {
			b.n++
			b.bytes += p.size
		}
	}
	b.items = nil
	return b.n, b.bytes, err
}

// Abort discards the batch's unpublished objects.
func (b *Batch) Abort() {
	if b.lockErr != nil || b.done {
		return
	}
	b.done = true
	for _, p := range b.items {
		os.Remove(p.tmp)
	}
	b.items = nil
	b.s.End()
}
