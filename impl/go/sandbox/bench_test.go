//go:build linux

package sandbox

import (
	"os"
	"slices"
	"strconv"
	"testing"
	"time"

	"github.com/lambda-run/Sting/proc"
)

// TestStartBreakdown measures, from this (small) process, a sandbox's cold
// start from a template, phase by phase, in host and env mode:
// STING_BENCH=1 go test ./sandbox -run StartBreakdown -v.
func TestStartBreakdown(t *testing.T) {
	if os.Getenv("STING_BENCH") != "1" {
		t.Skip("set STING_BENCH=1")
	}
	requireSandbox(t)
	st, err := newTestStore()
	if err != nil {
		t.Skipf("no test tree: %v", err)
	}
	t.Cleanup(func() { removeAll(st.base) })
	const runs = 30
	for _, env := range []bool{false, true} {
		cfg := TemplateConfig{}
		opts := Options{SizeBytes: 64 << 20}
		if env {
			cfg = st.config()
			opts.Tree, opts.EnvID = st.tree, st.id
		}
		var tmpl, fork, ready, cmd, closing, total []time.Duration
		for range runs {
			t0 := time.Now()
			tm, err := StartTemplate(cfg)
			if err != nil {
				t.Fatal(err)
			}
			tmpl = append(tmpl, time.Since(t0))
			lower := t.TempDir()
			for range 3 { // the first sandbox of a template, then warm ones
				t1 := time.Now()
				s, f, err := newTimed(tm, lower, opts)
				if err != nil {
					t.Fatal(err)
				}
				t2 := time.Now()
				p, err := s.Spawn(proc.Spec{Argv: []string{"/bin/true"}, Env: []string{}, Dir: "/"})
				if err != nil {
					t.Fatal(err)
				}
				p.Wait()
				t3 := time.Now()
				s.Close()
				t4 := time.Now()
				fork = append(fork, f)
				ready = append(ready, t2.Sub(t1)-f)
				cmd = append(cmd, t3.Sub(t2))
				closing = append(closing, t4.Sub(t3))
				total = append(total, t3.Sub(t1))
			}
			tm.Close()
		}
		mode := "host"
		if env {
			mode = "env"
		}
		t.Logf("%s mode, median of %d (min):", mode, len(total))
		for _, r := range []struct {
			name string
			d    []time.Duration
		}{
			{"StartTemplate (once per session)", tmpl},
			{"template: clone+exec of the init", fork},
			{"init: Go start, mounts, pivot, caps -> ready", ready},
			{"spawn+wait /bin/true", cmd},
			{"start total (new sandbox to command done)", total},
			{"Close (kill, reap, leaf)", closing},
		} {
			t.Logf("  %-46s %8s (%s)", r.name, median(r.d), slices.Min(r.d))
		}
	}
}

func median(d []time.Duration) time.Duration {
	s := slices.Clone(d)
	slices.Sort(s)
	return s[len(s)/2].Round(10 * time.Microsecond)
}

// newTimed is Template.New, also returning how long the template took to
// answer the spawn request (clone + exec of the init).
func newTimed(t *Template, lower string, opts Options) (*Sandbox, time.Duration, error) {
	saved := spawnTimer
	var d time.Duration
	spawnTimer = func(x time.Duration) { d = x }
	defer func() { spawnTimer = saved }()
	s, err := t.New(lower, opts)
	return s, d, err
}

// BenchmarkTemplateNew is a sandbox cold start from a running template
// (host mode; env mode with STING_TEST_SANDBOX_ROOT=env) up to a finished
// /bin/true.
func BenchmarkTemplateNew(b *testing.B) {
	requireSandbox(b)
	cfg, opts := TemplateConfig{}, Options{SizeBytes: 64 << 20}
	if envMode {
		_, st := envTemplate(b)
		cfg = st.config()
		cfg.RootDir += "-bench" + strconv.Itoa(b.N)
		opts.Tree, opts.EnvID = st.tree, st.id
	}
	tm, err := StartTemplate(cfg)
	if err != nil {
		b.Fatal(err)
	}
	defer tm.Close()
	lower := b.TempDir()
	b.ResetTimer()
	for range b.N {
		s, err := tm.New(lower, opts)
		if err != nil {
			b.Fatal(err)
		}
		p, err := s.Spawn(proc.Spec{Argv: []string{"/bin/true"}, Env: []string{}, Dir: "/"})
		if err != nil {
			b.Fatal(err)
		}
		p.Wait()
		b.StopTimer()
		s.Close()
		b.StartTimer()
	}
}
