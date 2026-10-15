package main

import (
	"bufio"
	"context"
	"errors"
	"flag"
	"fmt"
	"os"
	"os/signal"
	"strings"

	"github.com/lambda-run/Sting/auth"
	"github.com/lambda-run/Sting/llm"
	"github.com/lambda-run/Sting/types"
)

func init() {
	register("llm", "stream one model turn: sting llm [--model provider/id] [--json] \"prompt\"", runLLM)
}

func runLLM(args []string) int {
	conf, ok := loadConfig()
	if !ok {
		return 2
	}
	fs := flag.NewFlagSet("llm", flag.ContinueOnError)
	model := fs.String("model", conf.Model, "provider/model (configuration: model)")
	asJSON := fs.Bool("json", false, "print envelopes as JSON lines instead of text")
	system := fs.String("system", "", "system prompt")
	maxTokens := fs.Int("max-tokens", 1024, "max output tokens")
	thinking := fs.Bool("thinking", false, "enable extended thinking / reasoning")
	err := fs.Parse(args)
	if err != nil {
		return 2
	}
	prompt := strings.Join(fs.Args(), " ")
	if prompt == "" {
		fmt.Fprintln(os.Stderr, "usage: sting llm [--model provider/id] [--json] [--system s] [--max-tokens n] [--thinking] \"prompt\"")
		return 2
	}
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt)
	defer stop()
	req := types.ModelRequest{
		Model:     *model,
		System:    *system,
		Messages:  []types.Message{{Role: types.RoleUser, Parts: []types.Part{{Type: types.PartText, Text: prompt}}}},
		MaxTokens: *maxTokens,
		Thinking:  *thinking,
	}
	out := bufio.NewWriterSize(os.Stdout, 4096)
	defer out.Flush()
	from := types.Address{Actor: "llm"}
	op := types.NewID()
	write := func(b types.Body) {
		line, err := types.Encode(types.New(from, types.Address{}, op, b))
		if err != nil {
			fmt.Fprintln(os.Stderr, "sting llm:", err)
			return
		}
		out.Write(line) // Encode terminates the line
		out.Flush()
	}
	inThinking := false
	emit := func(b types.Body) {
		if *asJSON {
			write(b)
			return
		}
		switch v := b.(type) {
		case types.Delta:
			if v.Channel == types.ChannelThinking {
				if !inThinking {
					out.WriteString("\x1b[2m")
					inThinking = true
				}
			} else if inThinking {
				out.WriteString("\x1b[0m\n")
				inThinking = false
			}
			out.WriteString(v.Text)
		case types.ToolCall:
			fmt.Fprintf(out, "\n⏺ %s %s\n", v.Name, v.Args)
		}
		out.Flush()
	}
	client := llm.NewClient(auth.NewResolver(), llm.Bases(conf.Bases()))
	defer client.Close()
	turn, err := client.Stream(ctx, req, emit)
	if inThinking {
		out.WriteString("\x1b[0m")
	}
	if err != nil {
		var le *llm.Error
		e := types.Error{Code: "llm", Message: err.Error()}
		if errors.As(err, &le) {
			e = types.Error{Code: le.Code, Message: le.Message, Retryable: le.Retryable, UpstreamAttempts: le.UpstreamAttempts}
		}
		if *asJSON {
			write(e)
		} else {
			out.WriteString("\n")
			out.Flush()
			fmt.Fprintln(os.Stderr, "sting llm:", err)
		}
		return 1
	}
	if *asJSON {
		write(turn.Done)
		return 0
	}
	u := turn.Done.Usage
	out.WriteString("\n")
	out.Flush()
	fmt.Fprintf(os.Stderr, "[%s stop=%s in=%d out=%d cache_read=%d cache_write=%d]\n",
		turn.Done.Model, turn.Done.Stop, u.InputTokens, u.OutputTokens, u.CacheReadTokens, u.CacheWriteTokens)
	return 0
}
