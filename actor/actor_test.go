package actor

import (
	"errors"
	"fmt"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/lambda-run/Sting/types"
)

// gate is a handler that blocks on the first envelope until released and
// records everything it receives.
type gate struct {
	mu      sync.Mutex
	got     []types.Envelope
	entered chan struct{}
	release chan struct{}
	once    sync.Once
}

func newGate() *gate {
	return &gate{entered: make(chan struct{}), release: make(chan struct{})}
}

func (g *gate) Receive(c *Context, env types.Envelope) {
	g.mu.Lock()
	g.got = append(g.got, env)
	g.mu.Unlock()
	first := false
	g.once.Do(func() { first = true })
	if first {
		close(g.entered)
		select {
		case <-g.release:
		case <-c.Ctx.Done():
		}
	}
}

func (g *gate) received() []types.Envelope {
	g.mu.Lock()
	defer g.mu.Unlock()
	return append([]types.Envelope(nil), g.got...)
}

func waitFor(t *testing.T, what string, cond func() bool) {
	t.Helper()
	deadline := time.Now().Add(5 * time.Second)
	for !cond() {
		if time.Now().After(deadline) {
			t.Fatalf("timed out waiting for %s", what)
		}
		time.Sleep(time.Millisecond)
	}
}

func from(name string) types.Address { return types.Address{Actor: name} }

func send(t *testing.T, s *System, fromName, to string, body types.Body) error {
	t.Helper()
	return s.Send(types.New(from(fromName), types.Address{Actor: to}, "", body))
}

// blocked spawns a gate actor and parks it inside its first Receive.
func blocked(t *testing.T, s *System, name string, opt Options) *gate {
	t.Helper()
	g := newGate()
	_, err := s.Spawn(name, func() Handler { return g }, opt)
	if err != nil {
		t.Fatal(err)
	}
	err = send(t, s, "t", name, types.Input{Text: "park"})
	if err != nil {
		t.Fatal(err)
	}
	<-g.entered
	return g
}

func TestMailboxCountBound(t *testing.T) {
	s := NewSystem()
	defer s.Close()
	g := blocked(t, s, "a", Options{MailboxCount: 3})
	for i := range 3 {
		err := send(t, s, "t", "a", types.Input{Text: fmt.Sprint(i)})
		if err != nil {
			t.Fatalf("send %d: %v", i, err)
		}
	}
	err := send(t, s, "t", "a", types.Input{Text: "overflow"})
	if !errors.Is(err, ErrFull) {
		t.Fatalf("4th send: got %v, want ErrFull", err)
	}
	close(g.release)
	waitFor(t, "drain", func() bool { return len(g.received()) == 4 })
	err = send(t, s, "t", "a", types.Input{Text: "after"})
	if err != nil {
		t.Fatalf("send after drain: %v", err)
	}
}

func TestMailboxByteBound(t *testing.T) {
	s := NewSystem()
	defer s.Close()
	small := Size(types.New(from("t"), types.Address{Actor: "a"}, "", types.Input{Text: "x"}))
	g := blocked(t, s, "a", Options{MailboxBytes: 4096})
	big := strings.Repeat("x", 4096-small)
	err := send(t, s, "t", "a", types.Input{Text: big})
	if err != nil {
		t.Fatalf("send that exactly fits: %v", err)
	}
	err = send(t, s, "t", "a", types.Input{Text: "x"})
	if !errors.Is(err, ErrFull) {
		t.Fatalf("got %v, want ErrFull (byte bound)", err)
	}
	err = send(t, s, "t", "a", types.Input{Text: strings.Repeat("y", 5000)})
	if !errors.Is(err, ErrFull) {
		t.Fatalf("oversized: got %v, want ErrFull", err)
	}
	close(g.release)
}

func TestSizeCountsPayloadNotEncoding(t *testing.T) {
	env := types.New(from("t"), types.Address{Actor: "a"}, "", types.PTYOutput{Data: make([]byte, 3000)})
	line, err := types.Encode(env)
	if err != nil {
		t.Fatal(err)
	}
	got := Size(env)
	if got < len(line)-64 || got > len(line)+256 {
		t.Fatalf("Size=%d, encoded=%d", got, len(line))
	}
	allocs := testing.AllocsPerRun(100, func() { Size(env) })
	if allocs != 0 {
		t.Fatalf("Size allocates %.0f times", allocs)
	}
}

func TestCoalesceWhenFull(t *testing.T) {
	s := NewSystem()
	defer s.Close()
	g := blocked(t, s, "ui", Options{MailboxCount: 3})
	steps := []struct {
		from string
		body types.Body
		want error
	}{
		{"llm", types.Delta{Channel: types.ChannelText, Text: "hel"}, nil},
		{"pty", types.PTYOutput{Data: []byte("ab")}, nil},
		{"llm", types.Delta{Channel: types.ChannelText, Text: "lo"}, nil}, // fills mailbox (3)
		{"llm", types.Delta{Channel: types.ChannelText, Text: " world"}, nil},
		{"pty", types.PTYOutput{Data: []byte("cd")}, nil}, // pty's own last envelope is "ab": merges although others queued after it
		{"llm", types.Delta{Channel: types.ChannelThinking, Text: "hm"}, ErrFull},
		{"llm", types.Input{Text: "cmd"}, ErrFull},
		{"meter", types.TokenRate{TotalOut: 1}, ErrFull},
	}
	for i, st := range steps {
		err := send(t, s, st.from, "ui", st.body)
		if !errors.Is(err, st.want) {
			t.Fatalf("step %d (%s %T): got %v want %v", i, st.from, st.body, err, st.want)
		}
	}
	close(g.release)
	waitFor(t, "drain", func() bool { return len(g.received()) == 4 })
	got := g.received()[1:]
	d0, p1, d2 := got[0].Body.(types.Delta), got[1].Body.(types.PTYOutput), got[2].Body.(types.Delta)
	if d0.Text != "hel" {
		t.Fatalf("first delta %q", d0.Text)
	}
	if string(p1.Data) != "abcd" {
		t.Fatalf("pty coalesced %q", p1.Data)
	}
	if d2.Text != "lo world" {
		t.Fatalf("coalesced delta %q", d2.Text)
	}
}

func TestCoalesceTokenRateReplaces(t *testing.T) {
	s := NewSystem()
	defer s.Close()
	g := blocked(t, s, "ui", Options{MailboxCount: 1})
	for i := range 5 {
		err := send(t, s, "meter", "ui", types.TokenRate{TotalOut: int64(i)})
		if err != nil {
			t.Fatalf("sample %d: %v", i, err)
		}
	}
	close(g.release)
	waitFor(t, "drain", func() bool { return len(g.received()) == 2 })
	r := g.received()[1].Body.(types.TokenRate)
	if r.TotalOut != 4 {
		t.Fatalf("got sample %d, want the latest (4)", r.TotalOut)
	}
}

func TestControlLaneUnderFullMailbox(t *testing.T) {
	s := NewSystem()
	defer s.Close()
	g := blocked(t, s, "a", Options{MailboxCount: 2})
	for range 2 {
		err := send(t, s, "t", "a", types.Input{Text: "work"})
		if err != nil {
			t.Fatal(err)
		}
	}
	err := send(t, s, "t", "a", types.Input{Text: "x"})
	if !errors.Is(err, ErrFull) {
		t.Fatalf("mailbox not full: %v", err)
	}
	for i := range 100 {
		err := send(t, s, "t", "a", types.Control{Action: types.ControlPause, Target: fmt.Sprint(i % 40)})
		if err != nil {
			t.Fatalf("control %d refused: %v", i, err)
		}
	}
	close(g.release)
	waitFor(t, "drain", func() bool { return len(g.received()) == 1+controlCap+2 })
	got := g.received()
	for i := 1; i <= controlCap; i++ {
		if got[i].Kind != types.KindControl {
			t.Fatalf("envelope %d is %s; control lane must drain before the mailbox", i, got[i].Kind)
		}
	}
	if got[len(got)-1].Kind != types.KindInput {
		t.Fatal("mailbox envelopes lost")
	}
}

func TestStopReachesBusyHandler(t *testing.T) {
	s := NewSystem()
	defer s.Close()
	g := blocked(t, s, "a", Options{MailboxCount: 1})
	err := send(t, s, "t", "a", types.Input{Text: "fill"})
	if err != nil {
		t.Fatal(err)
	}
	err = send(t, s, "t", "a", types.Control{Action: types.ControlStop})
	if err != nil {
		t.Fatalf("stop refused: %v", err)
	}
	// The gate never gets released: only the cancelled Ctx unblocks it.
	waitFor(t, "stop delivered", func() bool {
		got := g.received()
		return len(got) == 2 && got[1].Kind == types.KindControl
	})
	waitFor(t, "actor removed", func() bool {
		_, ok := s.Lookup("a")
		return !ok
	})
}

func TestCancelTargetsInFlightOp(t *testing.T) {
	s := NewSystem()
	defer s.Close()
	cancelled := make(chan struct{})
	started := make(chan struct{})
	_, err := s.Spawn("a", func() Handler {
		return HandlerFunc(func(c *Context, env types.Envelope) {
			if env.Kind != types.KindAsk {
				return
			}
			close(started)
			<-c.Ctx.Done()
			close(cancelled)
		})
	}, Options{})
	if err != nil {
		t.Fatal(err)
	}
	op := types.NewID()
	err = s.Send(types.New(from("t"), types.Address{Actor: "a"}, op, types.Ask{Text: "long"}))
	if err != nil {
		t.Fatal(err)
	}
	<-started
	err = send(t, s, "t", "a", types.Control{Action: types.ControlCancel, Target: "other"})
	if err != nil {
		t.Fatal(err)
	}
	select {
	case <-cancelled:
		t.Fatal("cancel for another op cancelled the in-flight one")
	case <-time.After(20 * time.Millisecond):
	}
	err = send(t, s, "t", "a", types.Control{Action: types.ControlCancel, Target: string(op)})
	if err != nil {
		t.Fatal(err)
	}
	select {
	case <-cancelled:
	case <-time.After(5 * time.Second):
		t.Fatal("cancel did not reach the busy handler")
	}
	_, alive := s.Lookup("a")
	if !alive {
		t.Fatal("cancel must not stop the actor")
	}
}

// crasher panics on Input "boom" and records its incarnation otherwise.
func crasher(incs chan<- uint64) func() Handler {
	return func() Handler {
		return HandlerFunc(func(c *Context, env types.Envelope) {
			in, ok := env.Body.(types.Input)
			if ok && in.Text == "boom" {
				panic("boom")
			}
			if ok {
				incs <- c.Self.Inc
			}
		})
	}
}

func TestFencingAfterRestart(t *testing.T) {
	s := NewSystem()
	defer s.Close()
	incs := make(chan uint64, 10)
	addr, err := s.Spawn("w", crasher(incs), Options{Restart: true})
	if err != nil {
		t.Fatal(err)
	}
	replies := make(chan types.Envelope, 10)
	_, err = s.Spawn("client", func() Handler {
		return HandlerFunc(func(c *Context, env types.Envelope) { replies <- env })
	}, Options{})
	if err != nil {
		t.Fatal(err)
	}
	err = s.Send(types.New(from("client"), addr, "", types.Input{Text: "boom"}))
	if err != nil {
		t.Fatal(err)
	}
	waitFor(t, "restart", func() bool {
		a, _ := s.Lookup("w")
		return a.Inc == 2
	})
	err = s.Send(types.New(from("client"), addr, "op1", types.Input{Text: "late completion"}))
	if !errors.Is(err, ErrStale) {
		t.Fatalf("send to incarnation 1: got %v, want ErrStale", err)
	}
	select {
	case r := <-replies:
		e, ok := r.Body.(types.Error)
		if !ok || e.Code != "stale" || r.Op != "op1" || r.From.Inc != 2 {
			t.Fatalf("bad stale reply %+v", r)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("sender got no stale error")
	}
	select {
	case inc := <-incs:
		t.Fatalf("stale envelope delivered to incarnation %d", inc)
	default:
	}
	err = s.Send(types.New(from("client"), types.Address{Actor: "w", Inc: 2}, "", types.Input{Text: "ok"}))
	if err != nil {
		t.Fatal(err)
	}
	inc := <-incs
	if inc != 2 {
		t.Fatalf("delivered to incarnation %d", inc)
	}
}

func TestQueuedEnvelopeForOldIncarnationIsFenced(t *testing.T) {
	s := NewSystem()
	defer s.Close()
	incs := make(chan uint64, 10)
	addr, err := s.Spawn("w", crasher(incs), Options{Restart: true})
	if err != nil {
		t.Fatal(err)
	}
	events, cancel := s.Subscribe(16, nil)
	defer cancel()
	// Both queued for incarnation 1; the panic restarts before the second.
	err = s.Send(types.New(from("t"), addr, "", types.Input{Text: "boom"}))
	if err != nil {
		t.Fatal(err)
	}
	// Accepted while incarnation 1 is live (then fenced at delivery) or
	// refused after the restart: either way a stale error, never delivery.
	_ = s.Send(types.New(from("t"), addr, "", types.Input{Text: "for inc 1"}))
	for {
		select {
		case inc := <-incs:
			t.Fatalf("envelope for incarnation 1 delivered to incarnation %d", inc)
		case env := <-events:
			e, ok := env.Body.(types.Error)
			if ok && e.Code == "stale" {
				return
			}
		case <-time.After(5 * time.Second):
			t.Fatal("no stale error")
		}
	}
}

func TestSupervisionGivesUpAfterThreeRestarts(t *testing.T) {
	s := NewSystem()
	defer s.Close()
	events, cancel := s.Subscribe(64, nil)
	defer cancel()
	_, err := s.Spawn("w", crasher(make(chan uint64, 10)), Options{Restart: true})
	if err != nil {
		t.Fatal(err)
	}
	for i := range 4 {
		waitFor(t, "accept", func() bool {
			return send(t, s, "t", "w", types.Input{Text: "boom"}) == nil
		})
		if i < 3 {
			waitFor(t, "restart", func() bool {
				a, _ := s.Lookup("w")
				return a.Inc == uint64(i+2)
			})
		}
	}
	deadline := time.After(5 * time.Second)
	for {
		select {
		case env := <-events:
			st, ok := env.Body.(types.AgentState)
			if !ok || st.State != types.AgentFailed {
				continue
			}
			err := send(t, s, "t", "w", types.Input{Text: "x"})
			if !errors.Is(err, ErrFailed) {
				t.Fatalf("send to failed actor: %v", err)
			}
			a, _ := s.Lookup("w")
			if a.Inc != 4 {
				t.Fatalf("failed at incarnation %d, want 4 (3 restarts)", a.Inc)
			}
			return
		case <-deadline:
			t.Fatal("no agent.state{failed}")
		}
	}
}

func TestNoRestartFailsImmediately(t *testing.T) {
	s := NewSystem()
	defer s.Close()
	_, err := s.Spawn("w", crasher(make(chan uint64, 1)), Options{})
	if err != nil {
		t.Fatal(err)
	}
	_ = send(t, s, "t", "w", types.Input{Text: "boom"})
	waitFor(t, "failed", func() bool {
		return errors.Is(send(t, s, "t", "w", types.Input{Text: "x"}), ErrFailed)
	})
}

func TestPerSenderFIFO(t *testing.T) {
	s := NewSystem()
	defer s.Close()
	const senders, per = 8, 2000
	var mu sync.Mutex
	last := map[string]int{}
	var bad string
	total := 0
	done := make(chan struct{})
	_, err := s.Spawn("sink", func() Handler {
		return HandlerFunc(func(c *Context, env types.Envelope) {
			var n int
			fmt.Sscan(env.Body.(types.Input).Text, &n)
			mu.Lock()
			prev, seen := last[env.From.Actor]
			if seen && n != prev+1 && bad == "" {
				bad = fmt.Sprintf("%s: %d after %d", env.From.Actor, n, prev)
			}
			last[env.From.Actor] = n
			total++
			if total == senders*per {
				close(done)
			}
			mu.Unlock()
		})
	}, Options{MailboxCount: 64})
	if err != nil {
		t.Fatal(err)
	}
	var wg sync.WaitGroup
	for i := range senders {
		wg.Add(1)
		go func() {
			defer wg.Done()
			name := fmt.Sprint("s", i)
			for n := 0; n < per; {
				err := s.Send(types.New(from(name), types.Address{Actor: "sink"}, "", types.Input{Text: fmt.Sprint(n)}))
				if errors.Is(err, ErrFull) {
					time.Sleep(10 * time.Microsecond)
					continue
				}
				if err != nil {
					t.Error(err)
					return
				}
				n++
			}
		}()
	}
	wg.Wait()
	select {
	case <-done:
	case <-time.After(10 * time.Second):
		t.Fatal("not all delivered")
	}
	if bad != "" {
		t.Fatal(bad)
	}
}

func TestSubscribeOverflow(t *testing.T) {
	s := NewSystem()
	defer s.Close()
	overflowed := make(chan struct{}, 2)
	slow, _ := s.Subscribe(2, func() { overflowed <- struct{}{} })
	fast, cancel := s.Subscribe(16, nil)
	defer cancel()
	for i := range 3 {
		s.Publish(types.New(from("x"), types.Address{}, "", types.Input{Text: fmt.Sprint(i)}))
	}
	select {
	case <-overflowed:
	default:
		t.Fatal("overflow callback not called")
	}
	n := 0
	for range slow {
		n++
	}
	if n != 2 {
		t.Fatalf("slow subscriber got %d before close, want 2", n)
	}
	s.Publish(types.New(from("x"), types.Address{}, "", types.Input{Text: "3"}))
	if len(fast) != 4 {
		t.Fatalf("fast subscriber has %d, want 4", len(fast))
	}
	if len(overflowed) != 0 {
		t.Fatal("overflow called twice")
	}
}

func TestSpawnErrors(t *testing.T) {
	s := NewSystem()
	_, err := s.Spawn("a", func() Handler { return HandlerFunc(func(*Context, types.Envelope) {}) }, Options{})
	if err != nil {
		t.Fatal(err)
	}
	_, err = s.Spawn("a", func() Handler { return HandlerFunc(func(*Context, types.Envelope) {}) }, Options{})
	if !errors.Is(err, ErrExists) {
		t.Fatalf("duplicate: %v", err)
	}
	err = send(t, s, "t", "nobody", types.Input{})
	if !errors.Is(err, ErrNoActor) {
		t.Fatalf("missing: %v", err)
	}
	s.Close()
	_, err = s.Spawn("b", func() Handler { return HandlerFunc(func(*Context, types.Envelope) {}) }, Options{})
	if !errors.Is(err, ErrClosed) {
		t.Fatalf("after close: %v", err)
	}
}

// BenchmarkPingPong measures envelopes per second through two actors that
// bounce one envelope back and forth (spec/protocol.md §11 actor_msgs_s).
func BenchmarkPingPong(b *testing.B) {
	s := NewSystem()
	defer s.Close()
	done := make(chan struct{})
	remaining := b.N
	bounce := func(c *Context, env types.Envelope) {
		remaining--
		if remaining <= 0 {
			close(done)
			return
		}
		env.From, env.To = env.To, env.From
		err := c.Sys.Send(env)
		if err != nil {
			panic(err)
		}
	}
	var mu sync.Mutex
	h := HandlerFunc(func(c *Context, env types.Envelope) {
		mu.Lock()
		bounce(c, env)
		mu.Unlock()
	})
	_, _ = s.Spawn("ping", func() Handler { return h }, Options{})
	_, _ = s.Spawn("pong", func() Handler { return h }, Options{})
	b.ReportAllocs()
	b.ResetTimer()
	start := time.Now()
	err := s.Send(types.New(from("ping"), types.Address{Actor: "pong"}, "", types.Input{Text: "ball"}))
	if err != nil {
		b.Fatal(err)
	}
	<-done
	b.ReportMetric(float64(b.N)/time.Since(start).Seconds(), "msgs/s")
}
