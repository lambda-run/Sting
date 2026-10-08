// Package actor is Sting's actor runtime (spec/protocol.md §2).
//
// Every actor owns one goroutine, a mailbox bounded by envelope count and
// payload bytes, and a small control lane that is drained before the
// mailbox. Senders never block: a send that does not fit fails with ErrFull
// unless the envelope is a coalescible stream chunk (pty.out, llm.delta,
// tokens) that can be merged into the sender's last queued envelope.
// Addresses carry an incarnation; envelopes for an older incarnation are
// rejected with error{code:"stale"} back to the sender. A panicking handler
// is restarted with a fresh incarnation at most 3 times in 10 s, then the
// actor stays failed and agent.state{failed} is published.
package actor

import (
	"context"
	"errors"
	"fmt"
	"sync"
	"sync/atomic"
	"time"

	"github.com/lambda-run/Sting/types"
)

// Handler processes one envelope at a time on the actor's goroutine.
type Handler interface {
	Receive(c *Context, env types.Envelope)
}

// HandlerFunc adapts a function to Handler.
type HandlerFunc func(c *Context, env types.Envelope)

func (f HandlerFunc) Receive(c *Context, env types.Envelope) { f(c, env) }

// Options bound an actor's mailbox and choose whether it is restarted after
// a crash. Zero values take the protocol defaults.
type Options struct {
	MailboxCount int  // default 1024 envelopes
	MailboxBytes int  // default 1 MiB of payload
	Restart      bool // restart after a panic (max 3 per 10 s)
}

const (
	DefaultMailboxCount = 1024
	DefaultMailboxBytes = 1 << 20
	controlCap          = 32
	maxRestarts         = 3
	restartWindow       = 10 * time.Second
)

var (
	ErrFull    = errors.New("actor: mailbox full")
	ErrStale   = errors.New("actor: stale incarnation")
	ErrNoActor = errors.New("actor: no such actor")
	ErrFailed  = errors.New("actor: actor failed")
	ErrExists  = errors.New("actor: name already in use")
	ErrClosed  = errors.New("actor: system closed")
)

// Context is handed to Receive. Ctx is cancelled when the actor stops; for
// an envelope that belongs to an operation (Envelope.Op set) it is also
// cancelled by control{cancel, target: <op>}, delivered or not, so a busy
// handler sees the cancellation immediately, and it ends when Receive
// returns. Life spans the whole incarnation (cancelled by stop, restart
// or Close): work a handler continues after Receive returns hangs off it.
type Context struct {
	Self types.Address
	Sys  *System
	Ctx  context.Context
	Life context.Context
}

// Emit publishes body from this actor to every subscriber.
func (c *Context) Emit(op types.ID, body types.Body) {
	c.Sys.Publish(types.New(c.Self, types.Address{}, op, body))
}

// Send is shorthand for Sys.Send with From set to Self.
func (c *Context) Send(to types.Address, op types.ID, body types.Body) error {
	return c.Sys.Send(types.New(c.Self, to, op, body))
}

// System hosts actors and the publish/subscribe bus.
type System struct {
	mu     sync.RWMutex
	actors map[string]*cell
	closed bool
	wg     sync.WaitGroup
	root   context.Context
	cancel context.CancelFunc

	subMu sync.Mutex
	subs  atomic.Pointer[[]*sub]
}

// NewSystem returns an empty system.
func NewSystem() *System {
	s := &System{actors: map[string]*cell{}}
	s.root, s.cancel = context.WithCancel(context.Background())
	empty := []*sub{}
	s.subs.Store(&empty)
	return s
}

type entry struct {
	env  types.Envelope
	size int
	acc  []byte // coalesced stream bytes (owned); nil when not coalesced
}

// body materializes a coalesced entry.
func (e entry) body() types.Envelope {
	if e.acc == nil {
		return e.env
	}
	env := e.env
	switch b := env.Body.(type) {
	case types.PTYOutput:
		env.Body = types.PTYOutput{Data: e.acc}
	case types.Delta:
		env.Body = types.Delta{Channel: b.Channel, Text: string(e.acc)}
	}
	return env
}

type cell struct {
	sys  *System
	name string
	mk   func() Handler
	opt  Options

	mu       sync.Mutex
	inc      uint64
	mail     []entry // FIFO; mail[head:] is live
	head     int
	bytes    int
	ctrl     []types.Envelope
	stopped  bool
	failed   bool
	restarts []time.Time
	ctx      context.Context
	cancel   context.CancelFunc
	curOp    types.ID           // operation of the envelope being handled
	opCancel context.CancelFunc // cancels the in-flight delivery's Ctx

	wake chan struct{}
}

// Spawn starts an actor under a unique name and returns its address
// (incarnation 1).
func (s *System) Spawn(name string, mk func() Handler, opt Options) (types.Address, error) {
	if name == "" {
		return types.Address{}, errors.New("actor: empty name")
	}
	if opt.MailboxCount <= 0 {
		opt.MailboxCount = DefaultMailboxCount
	}
	if opt.MailboxBytes <= 0 {
		opt.MailboxBytes = DefaultMailboxBytes
	}
	c := &cell{sys: s, name: name, mk: mk, opt: opt, inc: 1, wake: make(chan struct{}, 1)}
	c.ctx, c.cancel = context.WithCancel(s.root)
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return types.Address{}, ErrClosed
	}
	_, dup := s.actors[name]
	if dup {
		s.mu.Unlock()
		return types.Address{}, fmt.Errorf("%w: %q", ErrExists, name)
	}
	s.actors[name] = c
	s.wg.Add(1)
	s.mu.Unlock()
	go c.run()
	return types.Address{Actor: name, Inc: 1}, nil
}

// Lookup returns the live address of name.
func (s *System) Lookup(name string) (types.Address, bool) {
	s.mu.RLock()
	c := s.actors[name]
	s.mu.RUnlock()
	if c == nil {
		return types.Address{}, false
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	return types.Address{Actor: name, Inc: c.inc}, true
}

// Send delivers env to env.To without blocking. Control envelopes use the
// control lane and are always accepted. Other envelopes fail with ErrFull
// when the mailbox has no room and they cannot be coalesced. An envelope
// for an older incarnation fails with ErrStale and the sender receives an
// error{code:"stale"} envelope.
func (s *System) Send(env types.Envelope) error {
	s.mu.RLock()
	c := s.actors[env.To.Actor]
	s.mu.RUnlock()
	if c == nil {
		return fmt.Errorf("%w: %q", ErrNoActor, env.To.Actor)
	}
	c.mu.Lock()
	if c.stopped {
		c.mu.Unlock()
		return fmt.Errorf("%w: %q", ErrNoActor, env.To.Actor)
	}
	if c.failed {
		c.mu.Unlock()
		return fmt.Errorf("%w: %q", ErrFailed, env.To.Actor)
	}
	if env.To.Inc != 0 && env.To.Inc != c.inc {
		cur := c.inc
		c.mu.Unlock()
		s.replyStale(env, cur)
		return fmt.Errorf("%w: %q incarnation %d, live %d", ErrStale, env.To.Actor, env.To.Inc, cur)
	}
	if env.Kind == types.KindControl {
		c.pushControl(env)
		c.mu.Unlock()
		c.signal()
		return nil
	}
	err := c.pushMail(env)
	c.mu.Unlock()
	if err != nil {
		return err
	}
	c.signal()
	return nil
}

// Unsupported answers env, whose kind this actor does not handle, with
// error{unsupported} to its sender (spec/protocol.md section 2). Errors are
// never answered with errors.
func (c *Context) Unsupported(env types.Envelope) {
	if env.Kind == types.KindError {
		return
	}
	reply := types.New(c.Self, env.From, env.Op, types.Error{
		Code:    "unsupported",
		Message: fmt.Sprintf("%s does not handle %s", c.Self.Actor, env.Kind),
	})
	reply.Cause = env.ID
	if env.From.Actor != "" {
		reply.To.Inc = 0
		err := c.Sys.Send(reply)
		if err == nil {
			return
		}
	}
	reply.To = env.From
	c.Sys.Publish(reply)
}

// replyStale tells the sender its envelope targeted a dead incarnation.
// Errors are never answered with errors (no ping-pong of rejections).
func (s *System) replyStale(env types.Envelope, cur uint64) {
	if env.Kind == types.KindError {
		return
	}
	reply := types.New(types.Address{Actor: env.To.Actor, Inc: cur}, env.From, env.Op, types.Error{
		Code:    "stale",
		Message: fmt.Sprintf("%s for %s incarnation %d rejected; live incarnation is %d", env.Kind, env.To.Actor, env.To.Inc, cur),
	})
	reply.Cause = env.ID
	if env.From.Actor != "" {
		reply.To.Inc = 0
		err := s.Send(reply)
		if err == nil {
			return
		}
	}
	reply.To = env.From
	s.Publish(reply)
}

// Stop stops name: its Ctx is cancelled at once, queued envelopes are
// discarded (reported with one published error), and the goroutine exits
// after the current Receive returns. Stop does not wait for that.
func (s *System) Stop(name string) error {
	s.mu.Lock()
	c := s.actors[name]
	if c == nil {
		s.mu.Unlock()
		return fmt.Errorf("%w: %q", ErrNoActor, name)
	}
	delete(s.actors, name)
	s.mu.Unlock()
	c.stop()
	return nil
}

// Close stops every actor, waits for their goroutines and closes every
// subscription. It must not be called from inside a handler.
func (s *System) Close() {
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return
	}
	s.closed = true
	cells := make([]*cell, 0, len(s.actors))
	for _, c := range s.actors {
		cells = append(cells, c)
	}
	s.actors = map[string]*cell{}
	s.mu.Unlock()
	for _, c := range cells {
		c.stop()
	}
	s.cancel()
	s.wg.Wait()
	s.subMu.Lock()
	for _, sb := range *s.subs.Load() {
		sb.close()
	}
	empty := []*sub{}
	s.subs.Store(&empty)
	s.subMu.Unlock()
}

func (c *cell) signal() {
	select {
	case c.wake <- struct{}{}:
	default:
	}
}

func (c *cell) stop() {
	c.mu.Lock()
	if c.stopped {
		c.mu.Unlock()
		return
	}
	c.stopped = true
	dropped := len(c.mail) - c.head
	c.mail, c.head, c.bytes, c.ctrl = nil, 0, 0, nil
	inc := c.inc
	c.mu.Unlock()
	c.cancel()
	c.signal()
	if dropped > 0 {
		c.sys.Publish(types.New(types.Address{Actor: c.name, Inc: inc}, types.Address{}, "", types.Error{
			Code:    "stopped",
			Message: fmt.Sprintf("%s stopped with %d queued envelopes discarded", c.name, dropped),
		}))
	}
}

// pushControl appends to the control lane. A control envelope with the
// same action and target as a queued one replaces it in place (it carries
// no new information); a full lane evicts the oldest entry with the same
// action, else the oldest entry. Called with c.mu held.
func (c *cell) pushControl(env types.Envelope) {
	ctl, _ := env.Body.(types.Control)
	if ctl.Action == types.ControlCancel && ctl.Target != "" && types.ID(ctl.Target) == c.curOp && c.opCancel != nil {
		c.opCancel()
	}
	if isSelfStop(env, c.name) {
		// Stop must reach a busy handler: cancel its context now; the
		// envelope itself is still delivered so the handler can clean up.
		c.cancel()
	}
	for i, q := range c.ctrl {
		qc, _ := q.Body.(types.Control)
		if qc == ctl {
			c.ctrl[i] = env
			return
		}
	}
	if len(c.ctrl) < controlCap {
		c.ctrl = append(c.ctrl, env)
		return
	}
	victim := 0
	for i, q := range c.ctrl {
		qc, _ := q.Body.(types.Control)
		if qc.Action == ctl.Action {
			victim = i
			break
		}
	}
	copy(c.ctrl[victim:], c.ctrl[victim+1:])
	c.ctrl[len(c.ctrl)-1] = env
}

// pushMail enqueues env or coalesces it into the sender's last queued
// envelope. Called with c.mu held.
func (c *cell) pushMail(env types.Envelope) error {
	size := Size(env)
	n := len(c.mail) - c.head
	if n < c.opt.MailboxCount && c.bytes+size <= c.opt.MailboxBytes {
		if c.head > 0 && len(c.mail) == cap(c.mail) {
			copy(c.mail, c.mail[c.head:])
			clear(c.mail[n:])
			c.mail = c.mail[:n]
			c.head = 0
		}
		c.mail = append(c.mail, entry{env: env, size: size})
		c.bytes += size
		return nil
	}
	if c.coalesce(env, size) {
		return nil
	}
	return fmt.Errorf("%w: %q holds %d envelopes / %d bytes (limits %d / %d)", ErrFull, c.name, n, c.bytes, c.opt.MailboxCount, c.opt.MailboxBytes)
}

// coalesce merges a stream chunk into the most recent queued envelope from
// the same sender when that envelope is the same stream (kind, op, and for
// deltas the channel). Only the sender's last envelope qualifies, so
// per-pair FIFO order is preserved. Concatenation must still fit the byte
// bound; a token-rate sample replaces the older one. Merged bytes collect
// in an owned buffer and become the body when the envelope is dequeued.
func (c *cell) coalesce(env types.Envelope, size int) bool {
	switch env.Kind {
	case types.KindPTYOutput, types.KindDelta, types.KindTokenRate:
	default:
		return false
	}
	for i := len(c.mail) - 1; i >= c.head; i-- {
		q := &c.mail[i]
		if q.env.From.Actor != env.From.Actor {
			continue
		}
		if q.env.Kind != env.Kind || q.env.Op != env.Op || q.env.To != env.To {
			return false
		}
		switch b := env.Body.(type) {
		case types.TokenRate:
			c.bytes += size - q.size
			q.env, q.size, q.acc = env, size, nil
			return true
		case types.PTYOutput:
			prev := len(q.acc)
			if q.acc == nil {
				prev = len(q.env.Body.(types.PTYOutput).Data)
			}
			grown := q.size - b64(prev) + b64(prev+len(b.Data))
			if c.bytes-q.size+grown > c.opt.MailboxBytes {
				return false
			}
			if q.acc == nil {
				q.acc = append(make([]byte, 0, 2*(prev+len(b.Data))), q.env.Body.(types.PTYOutput).Data...)
			}
			q.acc = append(q.acc, b.Data...)
			c.bytes += grown - q.size
			q.size = grown
			return true
		case types.Delta:
			if q.env.Body.(types.Delta).Channel != b.Channel {
				return false
			}
			grown := q.size + len(b.Text)
			if c.bytes-q.size+grown > c.opt.MailboxBytes {
				return false
			}
			if q.acc == nil {
				old := q.env.Body.(types.Delta).Text
				q.acc = append(make([]byte, 0, 2*(len(old)+len(b.Text))), old...)
			}
			q.acc = append(q.acc, b.Text...)
			c.bytes += grown - q.size
			q.size = grown
			return true
		}
		return false
	}
	return false
}

// next blocks until there is an envelope to deliver (control lane first)
// or the actor stopped.
func (c *cell) next() (types.Envelope, bool) {
	for {
		c.mu.Lock()
		if c.stopped && len(c.ctrl) == 0 {
			c.mu.Unlock()
			return types.Envelope{}, false
		}
		if len(c.ctrl) > 0 {
			env := c.ctrl[0]
			copy(c.ctrl, c.ctrl[1:])
			c.ctrl[len(c.ctrl)-1] = types.Envelope{}
			c.ctrl = c.ctrl[:len(c.ctrl)-1]
			c.mu.Unlock()
			return env, true
		}
		if c.head < len(c.mail) {
			e := c.mail[c.head]
			c.mail[c.head] = entry{}
			c.head++
			c.bytes -= e.size
			if c.head == len(c.mail) {
				c.mail, c.head = c.mail[:0], 0
			}
			c.mu.Unlock()
			return e.body(), true
		}
		c.mu.Unlock()
		<-c.wake
	}
}

func (c *cell) run() {
	defer c.sys.wg.Done()
	h := c.mk()
	for {
		env, ok := c.next()
		if !ok {
			return
		}
		crashed := c.deliver(h, env)
		if isSelfStop(env, c.name) {
			c.sys.remove(c)
			c.stop()
			return
		}
		if crashed == nil {
			continue
		}
		if !c.restart(crashed) {
			return
		}
		h = c.mk()
	}
}

// isSelfStop reports whether env is control{stop} aimed at the actor
// itself (Target empty or its own name). Such an envelope is delivered
// once for cleanup, then the actor ends.
func isSelfStop(env types.Envelope, name string) bool {
	ctl, ok := env.Body.(types.Control)
	return ok && ctl.Action == types.ControlStop && (ctl.Target == "" || ctl.Target == name)
}

// remove unregisters c if it is still the cell registered under its name.
func (s *System) remove(c *cell) {
	s.mu.Lock()
	if s.actors[c.name] == c {
		delete(s.actors, c.name)
	}
	s.mu.Unlock()
}

// deliver runs one Receive, converting a panic into an error.
func (c *cell) deliver(h Handler, env types.Envelope) (crash error) {
	c.mu.Lock()
	inc, ctx := c.inc, c.ctx
	life := ctx
	if env.To.Inc != 0 && env.To.Inc != inc {
		c.mu.Unlock()
		c.sys.replyStale(env, inc)
		return nil
	}
	var cancel context.CancelFunc
	if env.Op != "" {
		ctx, cancel = context.WithCancel(ctx)
		c.curOp, c.opCancel = env.Op, cancel
	}
	c.mu.Unlock()
	defer func() {
		r := recover()
		if cancel != nil {
			c.mu.Lock()
			c.curOp, c.opCancel = "", nil
			c.mu.Unlock()
			cancel()
		}
		if r != nil {
			crash = fmt.Errorf("panic handling %s: %v", env.Kind, r)
		}
	}()
	h.Receive(&Context{Self: types.Address{Actor: c.name, Inc: inc}, Sys: c.sys, Ctx: ctx, Life: life}, env)
	return nil
}

// restart applies the supervision policy after a crash and reports
// whether the actor continues with a new incarnation.
func (c *cell) restart(crash error) bool {
	now := time.Now()
	c.mu.Lock()
	keep := c.restarts[:0]
	for _, t := range c.restarts {
		if now.Sub(t) < restartWindow {
			keep = append(keep, t)
		}
	}
	c.restarts = keep
	old := c.inc
	if c.stopped || !c.opt.Restart || len(c.restarts) >= maxRestarts {
		c.failed = true
		c.mail, c.head, c.bytes, c.ctrl = nil, 0, 0, nil
		c.mu.Unlock()
		from := types.Address{Actor: c.name, Inc: old}
		c.sys.Publish(types.New(from, types.Address{}, "", types.Error{Code: "crash", Message: crash.Error()}))
		c.sys.Publish(types.New(from, types.Address{}, "", types.AgentState{Agent: c.name, State: types.AgentFailed, Detail: crash.Error()}))
		return false
	}
	c.restarts = append(c.restarts, now)
	c.inc++
	c.cancel()
	c.ctx, c.cancel = context.WithCancel(c.sys.root)
	c.mu.Unlock()
	c.sys.Publish(types.New(types.Address{Actor: c.name, Inc: old}, types.Address{}, "", types.Error{
		Code:    "crash",
		Message: fmt.Sprintf("%s; restarted as incarnation %d", crash, old+1),
	}))
	return true
}
