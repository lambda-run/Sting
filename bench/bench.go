// Package bench implements `sting bench` (spec/protocol.md section 11):
// footprint and throughput measurements printed as JSON lines
// {name, value, unit, conditions}. Every number is measured in this
// process; nothing is estimated.
package bench

import (
	"bufio"
	"bytes"
	"context"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"runtime"
	"runtime/debug"
	"strconv"
	"strings"
	"sync/atomic"
	"time"

	"github.com/lambda-run/Sting/actor"
	"github.com/lambda-run/Sting/auth"
	"github.com/lambda-run/Sting/classify"
	"github.com/lambda-run/Sting/llm"
	"github.com/lambda-run/Sting/types"
)

// Result is one output line.
type Result struct {
	Name       string            `json:"name"`
	Value      float64           `json:"value"`
	Unit       string            `json:"unit"`
	Conditions map[string]string `json:"conditions"`
}

// Names lists every measurement in run order.
var Names = []string{
	"rss_idle_kb", "classify_ns", "rss_after_classify_kb", "parse_mb_s",
	"actor_msgs_s", "stream_tokens_s", "rss_after_stream_kb", "rss_peak_kb",
}

// Workload sizes.
const (
	Classifications = 10_000
	ParseMinBytes   = 50_000_000
	ActorMinTime    = time.Second
	StreamTokens    = 120_000 // fixture output tokens (>= 100k)
)

// Options select what runs and where the spec vectors live.
type Options struct {
	Only    map[string]bool // nil = everything
	SpecDir string          // directory holding vectors/; "" = search upward from cwd
}

func (o Options) want(names ...string) bool {
	if o.Only == nil {
		return true
	}
	for _, n := range names {
		if o.Only[n] {
			return true
		}
	}
	return false
}

// Run performs the selected measurements in order, calling out for each
// result as soon as it is known.
func Run(ctx context.Context, opt Options, out func(Result)) error {
	base := baseConditions()
	cond := func(extra ...string) map[string]string {
		m := make(map[string]string, len(base)+len(extra)/2)
		for k, v := range base {
			m[k] = v
		}
		for i := 0; i+1 < len(extra); i += 2 {
			m[extra[i]] = extra[i+1]
		}
		return m
	}
	emit := func(name string, v float64, unit string, c map[string]string) {
		if opt.want(name) {
			out(Result{Name: name, Value: v, Unit: unit, Conditions: c})
		}
	}
	// The kernel's VmHWM is maintained from cached per-thread counters and
	// can lag a VmRSS read; the peak reports the larger of the two.
	var maxRSS int64
	sample := func() (int64, int64, error) {
		rss, hwm, err := ProcStatus()
		maxRSS = max(maxRSS, rss)
		return rss, hwm, err
	}
	idle, _, err := sample()
	if err != nil {
		return err
	}
	emit("rss_idle_kb", float64(idle), "kB", cond("phase", "process start, before any workload"))

	if opt.want("classify_ns", "rss_after_classify_kb") {
		inputs, err := classifyInputs(opt.SpecDir)
		if err != nil {
			return err
		}
		ns, err := benchClassify(inputs)
		if err != nil {
			return err
		}
		emit("classify_ns", ns, "ns/op", cond("inputs", strconv.Itoa(len(inputs))+" lines of spec/vectors/classify.tsv, cycled",
			"classifications", strconv.Itoa(Classifications), "env", "classify.NewHostEnv(real cwd and $PATH)"))
		rss, _, err := sample()
		if err != nil {
			return err
		}
		emit("rss_after_classify_kb", float64(rss), "kB", cond("phase", "after "+strconv.Itoa(Classifications)+" classifications"))
	}
	if opt.want("parse_mb_s") {
		srcs, err := parseInputs(opt.SpecDir)
		if err != nil {
			return err
		}
		mbs, total, err := benchParse(srcs)
		if err != nil {
			return err
		}
		emit("parse_mb_s", mbs, "MB/s", cond("input", strconv.Itoa(len(srcs))+" src records of spec/vectors/bash/core.jsonl ("+strconv.Itoa(sumLen(srcs))+" bytes), repeated",
			"bytes_parsed", strconv.FormatInt(total, 10), "parser", "classify.Parse (mvdan.cc/sh/v3 bash, comments kept)", "mb", "10^6 bytes"))
	}
	if opt.want("actor_msgs_s") {
		rate, n, err := benchActors(ctx)
		if err != nil {
			return err
		}
		emit("actor_msgs_s", rate, "msgs/s", cond("pattern", "2-actor ping-pong, one envelope in flight, types.Input body",
			"messages", strconv.FormatInt(n, 10), "min_duration", ActorMinTime.String()))
	}
	if opt.want("stream_tokens_s", "rss_after_stream_kb") {
		st, err := benchStream(ctx)
		if err != nil {
			return err
		}
		emit("stream_tokens_s", st.tokensPerSec, "tokens/s", cond("fixture", fmt.Sprintf("in-process HTTP/1.1 SSE server on 127.0.0.1, Anthropic Messages events, %d text_delta events of %d-%d bytes", st.deltas, minDelta, maxDelta),
			"output_tokens", strconv.FormatInt(st.tokens, 10)+" (fixture usage via llm.Turn.Done)", "bytes", strconv.Itoa(st.bytes), "client", "llm.Client.Stream, emit discards"))
		rss, _, err := sample()
		if err != nil {
			return err
		}
		emit("rss_after_stream_kb", float64(rss), "kB", cond("phase", "after the streamed fixture call (fixture server in-process)"))
	}
	rss, hwm, err := sample()
	if err != nil {
		return err
	}
	emit("rss_peak_kb", float64(max(hwm, maxRSS)), "kB", cond("phase", "end of run: max(VmHWM, highest VmRSS sampled)",
		"vmhwm_kb", strconv.FormatInt(hwm, 10), "vmrss_kb", strconv.FormatInt(rss, 10), "max_sampled_vmrss_kb", strconv.FormatInt(maxRSS, 10)))
	return nil
}

// ProcStatus returns VmRSS and VmHWM in kB from /proc/self/status.
func ProcStatus() (rss, hwm int64, err error) {
	f, err := os.Open("/proc/self/status")
	if err != nil {
		return 0, 0, err
	}
	defer f.Close()
	sc := bufio.NewScanner(f)
	for sc.Scan() {
		line := sc.Text()
		k, v, ok := strings.Cut(line, ":")
		if !ok || (k != "VmRSS" && k != "VmHWM") {
			continue
		}
		n, perr := strconv.ParseInt(strings.TrimSuffix(strings.TrimSpace(v), " kB"), 10, 64)
		if perr != nil {
			return 0, 0, fmt.Errorf("bench: parse %s: %w", k, perr)
		}
		if k == "VmRSS" {
			rss = n
		} else {
			hwm = n
		}
	}
	if rss == 0 || hwm == 0 {
		return 0, 0, errors.New("bench: VmRSS/VmHWM missing from /proc/self/status")
	}
	return rss, hwm, sc.Err()
}

func baseConditions() map[string]string {
	m := map[string]string{
		"go":         runtime.Version(),
		"os_arch":    runtime.GOOS + "/" + runtime.GOARCH,
		"gomaxprocs": strconv.Itoa(runtime.GOMAXPROCS(0)),
		"cpus":       strconv.Itoa(runtime.NumCPU()),
		"gogc":       envOr("GOGC", "100 (default)"),
		"gomemlimit": envOr("GOMEMLIMIT", "unset"),
	}
	bi, ok := debug.ReadBuildInfo()
	if ok {
		var flags []string
		ldflags := false
		trimpath := false
		for _, s := range bi.Settings {
			switch s.Key {
			case "-ldflags", "-trimpath", "CGO_ENABLED", "-gcflags", "-tags", "GOAMD64", "-race", "vcs.revision", "vcs.modified":
				flags = append(flags, s.Key+"="+s.Value)
			}
			ldflags = ldflags || s.Key == "-ldflags"
			trimpath = trimpath || (s.Key == "-trimpath" && s.Value == "true")
		}
		if trimpath && !ldflags {
			// cmd/go leaves -ldflags out of the build info under -trimpath.
			flags = append(flags, "-ldflags=(not recorded under -trimpath)")
		}
		m["build"] = strings.Join(flags, " ")
	}
	return m
}

func envOr(k, def string) string {
	v := os.Getenv(k)
	if v == "" {
		return def
	}
	return v
}

func sumLen(ss []string) int {
	n := 0
	for _, s := range ss {
		n += len(s)
	}
	return n
}

// ---- spec vectors ----

// vectorsDir finds <spec>/vectors: dir if given, else spec/vectors in the
// cwd or any parent.
func vectorsDir(dir string) (string, error) {
	if dir != "" {
		return filepath.Join(dir, "vectors"), nil
	}
	wd, err := os.Getwd()
	if err != nil {
		return "", err
	}
	for d := wd; ; d = filepath.Dir(d) {
		p := filepath.Join(d, "spec", "vectors")
		st, err := os.Stat(p)
		if err == nil && st.IsDir() {
			return p, nil
		}
		if filepath.Dir(d) == d {
			return "", errors.New("bench: spec/vectors not found from the current directory; run from the repository or pass --spec <dir>")
		}
	}
}

// classifyInputs returns the input column of classify.tsv, unescaped
// (\n, \t, \\ per the file header).
func classifyInputs(specDir string) ([]string, error) {
	dir, err := vectorsDir(specDir)
	if err != nil {
		return nil, err
	}
	data, err := os.ReadFile(filepath.Join(dir, "classify.tsv"))
	if err != nil {
		return nil, err
	}
	var out []string
	for _, line := range strings.Split(string(data), "\n") {
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		in, _, _ := strings.Cut(line, "\t")
		out = append(out, unescapeTSV(in))
	}
	if len(out) == 0 {
		return nil, errors.New("bench: classify.tsv has no vectors")
	}
	return out, nil
}

func unescapeTSV(s string) string {
	if !strings.Contains(s, `\`) {
		return s
	}
	var b strings.Builder
	for i := 0; i < len(s); i++ {
		if s[i] == '\\' && i+1 < len(s) {
			switch s[i+1] {
			case 'n':
				b.WriteByte('\n')
				i++
				continue
			case 't':
				b.WriteByte('\t')
				i++
				continue
			case '\\':
				b.WriteByte('\\')
				i++
				continue
			}
		}
		b.WriteByte(s[i])
	}
	return b.String()
}

// parseInputs returns every src (or decoded src_base64) of core.jsonl.
func parseInputs(specDir string) ([]string, error) {
	dir, err := vectorsDir(specDir)
	if err != nil {
		return nil, err
	}
	f, err := os.Open(filepath.Join(dir, "bash", "core.jsonl"))
	if err != nil {
		return nil, err
	}
	defer f.Close()
	sc := bufio.NewScanner(f)
	sc.Buffer(make([]byte, 64<<10), 16<<20)
	var out []string
	for sc.Scan() {
		var rec struct {
			Src   *string `json:"src"`
			Src64 string  `json:"src_base64"`
		}
		err := json.Unmarshal(sc.Bytes(), &rec)
		if err != nil {
			return nil, fmt.Errorf("bench: core.jsonl: %w", err)
		}
		switch {
		case rec.Src != nil:
			out = append(out, *rec.Src)
		case rec.Src64 != "":
			b, err := base64.StdEncoding.DecodeString(rec.Src64)
			if err != nil {
				return nil, fmt.Errorf("bench: core.jsonl src_base64: %w", err)
			}
			out = append(out, string(b))
		}
	}
	if sc.Err() != nil {
		return nil, sc.Err()
	}
	if len(out) == 0 {
		return nil, errors.New("bench: core.jsonl has no src records")
	}
	return out, nil
}

// ---- workloads ----

func benchClassify(inputs []string) (float64, error) {
	wd, err := os.Getwd()
	if err != nil {
		return 0, err
	}
	env := classify.NewHostEnv(classify.State{Cwd: wd, Path: os.Getenv("PATH")})
	// One warm-up pass fills the host environment's command cache, as a
	// running session would have.
	for _, in := range inputs {
		classify.Classify(types.Input{Text: in}, env)
	}
	start := time.Now()
	for i := range Classifications {
		classify.Classify(types.Input{Text: inputs[i%len(inputs)]}, env)
	}
	return float64(time.Since(start).Nanoseconds()) / Classifications, nil
}

func benchParse(srcs []string) (float64, int64, error) {
	var total int64
	start := time.Now()
	for total < ParseMinBytes {
		for _, s := range srcs {
			classify.Parse(s) // syntax errors are part of the corpus
			total += int64(len(s))
		}
	}
	el := time.Since(start).Seconds()
	return float64(total) / 1e6 / el, total, nil
}

func benchActors(ctx context.Context) (float64, int64, error) {
	sys := actor.NewSystem()
	defer sys.Close()
	var count atomic.Int64
	done := make(chan struct{})
	var stop atomic.Bool
	deadline := time.Now().Add(ActorMinTime)
	pong := func(peer string) func() actor.Handler {
		return func() actor.Handler {
			return actor.HandlerFunc(func(c *actor.Context, env types.Envelope) {
				n := count.Add(1)
				if n&1023 == 0 && time.Now().After(deadline) {
					if stop.CompareAndSwap(false, true) {
						close(done)
					}
					return
				}
				if stop.Load() {
					return
				}
				err := c.Send(types.Address{Actor: peer}, "", env.Body)
				if err != nil && stop.CompareAndSwap(false, true) {
					close(done)
				}
			})
		}
	}
	_, err := sys.Spawn("ping", pong("pong"), actor.Options{})
	if err != nil {
		return 0, 0, err
	}
	_, err = sys.Spawn("pong", pong("ping"), actor.Options{})
	if err != nil {
		return 0, 0, err
	}
	start := time.Now()
	err = sys.Send(types.New(types.Address{Actor: "bench"}, types.Address{Actor: "ping"}, "", types.Input{Text: "ping"}))
	if err != nil {
		return 0, 0, err
	}
	select {
	case <-done:
	case <-ctx.Done():
		return 0, 0, ctx.Err()
	}
	el := time.Since(start).Seconds()
	n := count.Load()
	return float64(n) / el, n, nil
}

type streamStats struct {
	tokensPerSec float64
	tokens       int64
	deltas       int
	bytes        int
}

func benchStream(ctx context.Context) (streamStats, error) {
	fx := NewFixture(StreamTokens)
	srv, err := fx.Serve()
	if err != nil {
		return streamStats{}, err
	}
	defer srv.Close()
	// The fixture is plain HTTP on loopback; the API key is a placeholder
	// the fixture ignores, so no real credential is read.
	os.Setenv("STING_ANTHROPIC_BASE_URL", srv.URL)
	os.Setenv("STING_ANTHROPIC_API_KEY", "bench-fixture")
	c := llm.NewClient(auth.NewResolver())
	req := types.ModelRequest{Model: "anthropic/bench-fixture", MaxTokens: StreamTokens,
		Messages: []types.Message{{Role: types.RoleUser, Parts: []types.Part{{Type: types.PartText, Text: "stream"}}}}}
	start := time.Now()
	turn, err := c.Stream(ctx, req, func(types.Body) {})
	el := time.Since(start).Seconds()
	if err != nil {
		return streamStats{}, err
	}
	if turn.Done.Usage.OutputTokens != fx.Tokens {
		return streamStats{}, fmt.Errorf("bench: fixture reported %d output tokens, client saw %d", fx.Tokens, turn.Done.Usage.OutputTokens)
	}
	text := 0
	for _, p := range turn.Message.Parts {
		text += len(p.Text)
	}
	if text != fx.TextBytes {
		return streamStats{}, fmt.Errorf("bench: client assembled %d text bytes, fixture sent %d", text, fx.TextBytes)
	}
	return streamStats{tokensPerSec: float64(turn.Done.Usage.OutputTokens) / el, tokens: turn.Done.Usage.OutputTokens, deltas: fx.Deltas, bytes: len(fx.Body)}, nil
}

// WriteJSON prints results as JSON lines.
func WriteJSON(w io.Writer, r Result) error {
	var b bytes.Buffer
	enc := json.NewEncoder(&b)
	enc.SetEscapeHTML(false)
	err := enc.Encode(r)
	if err != nil {
		return err
	}
	_, err = w.Write(b.Bytes())
	return err
}
