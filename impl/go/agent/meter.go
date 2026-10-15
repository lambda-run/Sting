package agent

import (
	"context"
	"sync"
	"time"

	"github.com/lambda-run/Sting/actor"
	"github.com/lambda-run/Sting/judge"
	"github.com/lambda-run/Sting/llm"
	"github.com/lambda-run/Sting/types"
)

// MeterAddress is the sender of `tokens` samples.
var MeterAddress = types.Address{Actor: "tokens"}

// meterPeriod is the sampling period of the burn-rate meter.
var meterPeriod = time.Second

// meter aggregates provider-confirmed usage of every agent (and judge)
// call on one actor system and publishes a TokenRate sample every period
// while at least one call is active, plus one final sample when the last
// call ends. The ticking goroutine exists only while calls are active.
type meter struct {
	sys *actor.System

	mu        sync.Mutex
	active    int
	totalIn   int64
	totalOut  int64
	lastIn    int64
	lastOut   int64
	lastTick  time.Time
	stop      chan struct{}
	stoppedCh chan struct{}
}

var (
	metersMu sync.Mutex
	meters   = map[*actor.System]*meter{}
)

// meterFor returns the system's shared meter.
func meterFor(sys *actor.System) *meter {
	metersMu.Lock()
	defer metersMu.Unlock()
	m := meters[sys]
	if m == nil {
		m = &meter{sys: sys}
		meters[sys] = m
	}
	return m
}

func (m *meter) begin() {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.active++
	if m.active > 1 {
		return
	}
	m.lastTick = time.Now()
	m.lastIn, m.lastOut = m.totalIn, m.totalOut
	m.stop = make(chan struct{})
	m.stoppedCh = make(chan struct{})
	go m.tick(m.stop, m.stoppedCh)
}

func (m *meter) end(u types.Usage) {
	m.mu.Lock()
	m.totalIn += u.InputTokens + u.CacheReadTokens + u.CacheWriteTokens
	m.totalOut += u.OutputTokens
	m.active--
	if m.active > 0 {
		m.mu.Unlock()
		return
	}
	stop, stopped := m.stop, m.stoppedCh
	m.mu.Unlock()
	close(stop)
	<-stopped
	m.sample()
}

func (m *meter) tick(stop <-chan struct{}, stopped chan<- struct{}) {
	defer close(stopped)
	t := time.NewTicker(meterPeriod)
	defer t.Stop()
	for {
		select {
		case <-t.C:
			m.sample()
		case <-stop:
			return
		}
	}
}

// sample publishes the rate since the previous sample.
func (m *meter) sample() {
	now := time.Now()
	m.mu.Lock()
	ms := now.Sub(m.lastTick).Milliseconds()
	if ms <= 0 {
		ms = 1
	}
	r := types.TokenRate{
		WindowMS:    ms,
		InMilliPS:   (m.totalIn - m.lastIn) * 1_000_000 / ms,
		OutMilliPS:  (m.totalOut - m.lastOut) * 1_000_000 / ms,
		TotalIn:     m.totalIn,
		TotalOut:    m.totalOut,
		ActiveCalls: m.active,
	}
	m.lastTick, m.lastIn, m.lastOut = now, m.totalIn, m.totalOut
	m.mu.Unlock()
	m.sys.Publish(types.New(MeterAddress, types.Address{}, "", r))
}

// metered wraps a Streamer so its calls count on the meter.
type metered struct {
	inner judge.Streamer
	m     *meter
}

func (s metered) Stream(ctx context.Context, req types.ModelRequest, emit func(types.Body)) (llm.Turn, error) {
	s.m.begin()
	turn, err := s.inner.Stream(ctx, req, emit)
	s.m.end(turn.Done.Usage)
	return turn, err
}
