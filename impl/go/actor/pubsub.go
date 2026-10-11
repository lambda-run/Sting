package actor

import (
	"sync"

	"github.com/lambda-run/Sting/types"
)

// sub is one bounded subscription.
type sub struct {
	mu       sync.Mutex
	ch       chan types.Envelope
	overflow func()
	closed   bool
}

// deliver hands env to the subscriber without blocking and reports false
// when the queue was full (the subscription is then closed).
func (sb *sub) deliver(env types.Envelope) bool {
	sb.mu.Lock()
	defer sb.mu.Unlock()
	if sb.closed {
		return true
	}
	select {
	case sb.ch <- env:
		return true
	default:
		sb.closed = true
		close(sb.ch)
		return false
	}
}

func (sb *sub) close() {
	sb.mu.Lock()
	if !sb.closed {
		sb.closed = true
		close(sb.ch)
	}
	sb.mu.Unlock()
}

// Publish broadcasts env to every subscriber. It never blocks: a
// subscriber whose queue is full is detached (its channel is closed) and
// its overflow callback runs once, on the publishing goroutine, so the
// callback must not block either.
func (s *System) Publish(env types.Envelope) {
	var dropped []*sub
	for _, sb := range *s.subs.Load() {
		if !sb.deliver(env) {
			dropped = append(dropped, sb)
		}
	}
	for _, sb := range dropped {
		s.unsubscribe(sb)
		if sb.overflow != nil {
			sb.overflow()
		}
	}
}

// Subscribe returns a channel receiving every published envelope, bounded
// at buf entries (minimum 1), and a cancel function. When the queue
// overflows the channel is closed and overflow (if non-nil) is called.
func (s *System) Subscribe(buf int, overflow func()) (<-chan types.Envelope, func()) {
	if buf < 1 {
		buf = 1
	}
	sb := &sub{ch: make(chan types.Envelope, buf), overflow: overflow}
	s.subMu.Lock()
	old := *s.subs.Load()
	next := make([]*sub, len(old), len(old)+1)
	copy(next, old)
	next = append(next, sb)
	s.subs.Store(&next)
	s.subMu.Unlock()
	return sb.ch, func() {
		s.unsubscribe(sb)
		sb.close()
	}
}

func (s *System) unsubscribe(sb *sub) {
	s.subMu.Lock()
	defer s.subMu.Unlock()
	old := *s.subs.Load()
	for i, x := range old {
		if x == sb {
			next := make([]*sub, 0, len(old)-1)
			next = append(append(next, old[:i]...), old[i+1:]...)
			s.subs.Store(&next)
			return
		}
	}
}
