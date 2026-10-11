package bench

import (
	"bytes"
	"encoding/json"
	"io"
	"testing"

	"github.com/lambda-run/Sting/llm/sse"
)

// The fixture's reported usage must equal its own per-delta accounting,
// independently re-derived from the event stream.
func TestFixtureUsageAccounting(t *testing.T) {
	f := NewFixture(100_000)
	rd := sse.NewReader(bytes.NewReader(f.Body))
	var deltas, text int
	var tokens, reported int64
	var stop bool
	for {
		e, err := rd.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			t.Fatal(err)
		}
		var ev struct {
			Type  string `json:"type"`
			Delta struct {
				Type string `json:"type"`
				Text string `json:"text"`
			} `json:"delta"`
			Usage struct {
				OutputTokens int64 `json:"output_tokens"`
			} `json:"usage"`
		}
		err = json.Unmarshal(e.Data, &ev)
		if err != nil {
			t.Fatalf("event %q: %v", e.Data, err)
		}
		if e.Type != ev.Type {
			t.Fatalf("event name %q != type %q", e.Type, ev.Type)
		}
		switch ev.Type {
		case "content_block_delta":
			n := len(ev.Delta.Text)
			if n < minDelta || n > maxDelta {
				t.Fatalf("delta of %d bytes", n)
			}
			deltas++
			text += n
			tokens += int64((n + 3) / 4)
		case "message_delta":
			reported = ev.Usage.OutputTokens
		case "message_stop":
			stop = true
		}
	}
	if !stop || deltas != f.Deltas || text != f.TextBytes || tokens != f.Tokens || reported != f.Tokens {
		t.Fatalf("stop=%v deltas %d/%d text %d/%d tokens %d reported %d fixture %d", stop, deltas, f.Deltas, text, f.TextBytes, tokens, reported, f.Tokens)
	}
	if f.Tokens < 100_000 || f.Tokens > 100_000+maxDelta/4 {
		t.Fatalf("tokens %d not just over the request", f.Tokens)
	}
}

func TestUnescapeTSV(t *testing.T) {
	for in, want := range map[string]string{`a\nb`: "a\nb", `x\\ny`: `x\ny`, `t\tz`: "t\tz", `end\`: `end\`, `plain`: "plain"} {
		got := unescapeTSV(in)
		if got != want {
			t.Errorf("%q -> %q, want %q", in, got, want)
		}
	}
}
