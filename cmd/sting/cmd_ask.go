package main

import (
	"bytes"
	"flag"
	"fmt"
	"io"
	"os"
	"os/signal"
	"strings"
	"syscall"
	"time"
	"unicode/utf8"

	"github.com/lambda-run/Sting/actor"
	"github.com/lambda-run/Sting/agent"
	"github.com/lambda-run/Sting/auth"
	"github.com/lambda-run/Sting/llm"
	"github.com/lambda-run/Sting/types"
)

func init() {
	register("ask", "run one agent task headless in a RAM sandbox; exit 0 only if the judge passes", runAsk)
}

const (
	dim   = "\x1b[2m"
	bold  = "\x1b[1m"
	reset = "\x1b[0m"

	// maxIgnoredShown bounds the ignored changes listed by name (the
	// terminal's /diff uses the same bound).
	maxIgnoredShown = 10
)

func runAsk(args []string) (exit int) {
	conf, ok := loadConfig()
	if !ok {
		return 2
	}
	fs := flag.NewFlagSet("ask", flag.ContinueOnError)
	model := fs.String("model", conf.Model, "model as provider/model (configuration: model)")
	dir := fs.String("dir", ".", "project directory the sandbox overlays")
	noJudge := fs.Bool("no-judge", false, "skip the rubric model call: done is checked mechanically only (judge.enabled = false)")
	apply := fs.Bool("apply", false, "dump the sandbox to disk when the task passes")
	noSandbox := fs.Bool("no-sandbox", false, "run directly on --dir (writes hit the disk immediately; sandbox.enabled = false)")
	noNet := fs.Bool("no-net", false, "no network for the agent: own network namespace, which also cuts off the host's abstract Unix sockets (sandbox.network = false)")
	trajDir := fs.String("trajectory", "", "write the run's ATIF-v1.7 trajectory (full tool arguments, observations, token metrics) to DIR/trajectory.json")
	fs.Usage = func() {
		fmt.Fprintln(fs.Output(), `usage: sting ask [--model provider/model] [--dir D] [--no-judge] [--apply] [--no-sandbox] [--no-net] [--trajectory DIR] "task"`)
		fs.PrintDefaults()
	}
	err := fs.Parse(args)
	if err != nil {
		return 2
	}
	task := strings.TrimSpace(strings.Join(fs.Args(), " "))
	if task == "" {
		fs.Usage()
		return 2
	}
	// The flags are the top configuration layer.
	conf.Model = *model
	if *noJudge {
		conf.Judge.Enabled = false
	}
	if *noSandbox {
		conf.Sandbox.Enabled = false
	}
	if *noNet {
		conf.Sandbox.Network = false
	}
	if *apply && !conf.Sandbox.Enabled {
		fmt.Fprintln(os.Stderr, "sting ask: --apply needs the sandbox (without it changes are already on disk)")
		return 2
	}
	if *noNet && !conf.Sandbox.Enabled {
		fmt.Fprintln(os.Stderr, "sting ask: --no-net needs the sandbox")
		return 2
	}

	var rec *trajRecorder
	if *trajDir != "" {
		rec = newTrajRecorder(*model)
		rec.User(task)
		err = prepareTrajectoryDir(*trajDir)
		if err != nil {
			fmt.Fprintf(os.Stderr, "sting ask: trajectory: %v\n", err)
			return 1
		}
		// Persist even when startup or event delivery fails before a terminal
		// agent state. Normal completion writes before the result summary.
		defer func() {
			if rec.written != "" {
				return
			}
			_, writeErr := rec.WriteTo(*trajDir)
			if writeErr != nil {
				fmt.Fprintf(os.Stderr, "sting ask: trajectory: %v\n", writeErr)
				exit = 1
			}
		}()
	}
	began := time.Now()
	client := llm.NewClient(auth.NewResolver(), llm.Bases(conf.Bases()))
	defer client.Close()
	cfg := agent.NewConfig(conf, "ask", *dir, client)
	sys := actor.NewSystem()
	defer sys.Close()
	overflowed := make(chan struct{}, 1)
	events, unsubscribe := sys.Subscribe(1<<14, func() { overflowed <- struct{}{} })
	defer unsubscribe()
	addr, err := sys.Spawn("ask", func() actor.Handler { return agent.New(cfg) }, actor.Options{})
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting ask:", err)
		if rec != nil {
			rec.Error(types.Error{Code: "startup", Message: err.Error()})
		}
		return 1
	}
	op := types.NewID()
	self := types.Address{Actor: "cli"}
	err = sys.Send(types.New(self, addr, op, types.Ask{Text: task, Model: *model}))
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting ask:", err)
		if rec != nil {
			rec.Error(types.Error{Code: "startup", Message: err.Error()})
		}
		return 1
	}
	interrupts := make(chan os.Signal, 1)
	signal.Notify(interrupts, os.Interrupt, syscall.SIGTERM)
	defer signal.Stop(interrupts)

	out := &askPrinter{w: os.Stdout}
	var trajPath string
	var final types.AgentState
	var verdict *types.Verdict
	var changes *types.Changes
	var usage types.Usage
	var rate types.TokenRate
	var applied *types.Applied
	applying := false
	for changes == nil || (applying && applied == nil) {
		select {
		case <-interrupts:
			fmt.Fprintln(os.Stderr, "\nsting ask: cancelling…")
			if rec != nil {
				rec.Cancel()
			}
			sys.Send(types.New(self, addr, "", types.Control{Action: types.ControlCancel, Target: string(op)}))
			continue
		case <-overflowed:
			fmt.Fprintln(os.Stderr, "sting ask: event stream overflowed; transcript incomplete")
			if rec != nil {
				rec.Error(types.Error{Code: "overflow", Message: "event stream overflowed; trajectory incomplete"})
			}
			return 1
		case env := <-events:
			if env.From.Actor != "ask" && env.From.Actor != agent.MeterAddress.Actor {
				continue
			}
			switch b := env.Body.(type) {
			case types.Delta:
				out.delta(b)
				if rec != nil {
					rec.Delta(b)
				}
			case types.ToolCall:
				out.toolCall(b)
				if rec != nil {
					rec.ToolCall(b)
				}
			case types.ToolResult:
				out.toolResult(b)
				if rec != nil {
					rec.ToolResult(b)
				}
			case types.TokenRate:
				rate = b
				if rec != nil {
					rec.Rate(b)
				}
			case types.Done:
				usage.InputTokens += b.Usage.InputTokens
				usage.OutputTokens += b.Usage.OutputTokens
				usage.CacheReadTokens += b.Usage.CacheReadTokens
				usage.CacheWriteTokens += b.Usage.CacheWriteTokens
				if rec != nil {
					rec.Done(b)
				}
			case types.Verdict:
				v := b
				verdict = &v
				out.verdict(b)
				if rec != nil {
					rec.Verdict(b)
				}
			case types.AgentState:
				final = b
				if rec != nil {
					rec.State(b)
				}
				if b.State == types.AgentDone || b.State == types.AgentFailed || b.State == types.AgentCancelled {
					out.line(fmt.Sprintf("%s● agent %s%s %s", bold, b.State, reset, b.Detail))
				}
			case types.Error:
				out.line(fmt.Sprintf("! %s: %s", b.Code, b.Message))
				if rec != nil {
					rec.Error(b)
				}
			case types.Changes:
				if env.Op != op || final.State == "" {
					continue
				}
				c := b
				changes = &c
				if *apply && final.State == types.AgentDone {
					applying = true
					sys.Send(types.New(self, addr, op, types.Apply{Agent: "ask"}))
				}
			case types.Applied:
				a := b
				applied = &a
			}
		}
	}
	out.flushLine()
	trajectoryFailed := false
	if rec != nil {
		p, err := rec.WriteTo(*trajDir)
		if err != nil {
			fmt.Fprintf(os.Stderr, "sting ask: trajectory: %v\n", err)
			trajectoryFailed = true
		} else {
			trajPath = p
		}
	}

	fmt.Printf("\n%s── result ──%s\n", bold, reset)
	fmt.Printf("state: %s", final.State)
	if final.Detail != "" {
		fmt.Printf(" (%s)", final.Detail)
	}
	fmt.Println()
	if verdict != nil {
		fmt.Printf("verdict: %s (rubric %s", passFail(verdict.Pass), verdict.Rubric)
		if verdict.Model != "" {
			fmt.Printf(", judge %s", verdict.Model)
		}
		fmt.Println(")")
	}
	var kept, ignored []types.Change
	for _, c := range changes.Entries {
		if c.Ignored {
			ignored = append(ignored, c)
		} else {
			kept = append(kept, c)
		}
	}
	fmt.Printf("changes (%d):\n", len(kept))
	for _, c := range kept {
		fmt.Printf("  %-6s %s", c.Op, c.Path)
		if c.Size > 0 {
			fmt.Printf(" (%d bytes)", c.Size)
		}
		fmt.Println()
	}
	if len(ignored) > 0 {
		fmt.Printf("%signored, not applied (%d):\n", dim, len(ignored))
		for i, c := range ignored {
			if i == maxIgnoredShown {
				fmt.Printf("  … %d more\n", len(ignored)-i)
				break
			}
			fmt.Printf("  %-6s %s\n", c.Op, c.Path)
		}
		fmt.Print(reset)
	}
	if applied != nil {
		fmt.Printf("applied %d changes to %s\n", applied.Count, applied.Dest)
	}
	fmt.Printf("tokens: agent in %d, out %d, cache read %d, cache write %d; agent+judge total in %d, out %d\n",
		usage.InputTokens, usage.OutputTokens, usage.CacheReadTokens, usage.CacheWriteTokens, rate.TotalIn, rate.TotalOut)
	fmt.Printf("wall: %s\n", time.Since(began).Round(time.Millisecond))
	if trajPath != "" {
		fmt.Printf("trajectory: %s\n", trajPath)
	}
	if !trajectoryFailed && final.State == types.AgentDone && verdict != nil && verdict.Pass {
		return 0
	}
	return 1
}

func passFail(p bool) string {
	if p {
		return "PASS"
	}
	return "FAIL"
}

// askPrinter renders the agent's event stream as a transcript: text as
// it streams, thinking dim, one dim line per tool call and a short
// excerpt of each result.
type askPrinter struct {
	w       io.Writer
	midLine bool
	channel types.Channel
}

func (p *askPrinter) delta(d types.Delta) {
	if d.Channel != p.channel && p.midLine {
		p.flushLine()
	}
	p.channel = d.Channel
	if d.Channel == types.ChannelThinking {
		fmt.Fprint(p.w, dim+d.Text+reset)
	} else {
		fmt.Fprint(p.w, d.Text)
	}
	p.midLine = !strings.HasSuffix(d.Text, "\n")
}

func (p *askPrinter) flushLine() {
	if p.midLine {
		fmt.Fprintln(p.w)
		p.midLine = false
	}
}

func (p *askPrinter) line(s string) {
	p.flushLine()
	fmt.Fprintln(p.w, s)
}

func (p *askPrinter) toolCall(c types.ToolCall) {
	p.line(fmt.Sprintf("%s⏺ %s %s%s", dim, c.Name, clipBytes(string(c.Args), 200), reset))
}

// clipBytes shortens s to at most n bytes without splitting a UTF-8
// character, marking a cut with "…".
func clipBytes(s string, n int) string {
	if len(s) <= n {
		return s
	}
	for n > 0 && !utf8.RuneStart(s[n]) {
		n--
	}
	return s[:n] + "…"
}

func (p *askPrinter) toolResult(r types.ToolResult) {
	n := bytes.Count([]byte(r.Output), []byte{'\n'})
	if r.Output != "" && !strings.HasSuffix(r.Output, "\n") {
		n++
	}
	p.line(fmt.Sprintf("%s⎿ %s, %d lines%s", dim, r.Status, n, reset))
	lines := strings.Split(strings.TrimRight(r.Output, "\n"), "\n")
	const show = 12
	for i, l := range lines {
		if i == show {
			fmt.Fprintf(p.w, "%s  … %d more lines%s\n", dim, len(lines)-show, reset)
			break
		}
		fmt.Fprintf(p.w, "%s  %s%s\n", dim, clipBytes(l, 300), reset)
	}
}

func (p *askPrinter) verdict(v types.Verdict) {
	p.line(fmt.Sprintf("%s⚖ verdict %s%s (rubric %s)", bold, passFail(v.Pass), reset, v.Rubric))
	for _, c := range v.Criteria {
		ev := strings.ReplaceAll(c.Evidence, "\n", " ")
		if len(ev) > 240 {
			ev = ev[:240] + "…"
		}
		fmt.Fprintf(p.w, "  %-17s %-7s %s\n", c.ID, c.Result, ev)
	}
}
