package bench

import (
	"encoding/json"
	"net"
	"net/http"
	"strconv"
	"strings"
)

// Delta text sizes: Anthropic text_delta events carry a few tokens each;
// the fixture cycles deterministically through minDelta..maxDelta bytes.
const (
	minDelta = 8
	maxDelta = 40
	// bytesPerToken is the fixture's token accounting: each delta is worth
	// ceil(len/4) tokens and message_delta reports their sum.
	bytesPerToken = 4
)

// Fixture is a complete Anthropic Messages SSE response body.
type Fixture struct {
	Body      []byte
	Tokens    int64 // output_tokens reported in the final message_delta
	Deltas    int   // text_delta events
	TextBytes int   // total text carried by the deltas
}

const words = "the quick brown fox jumps over a lazy dog while streaming tokens through sting's adapter at full speed "

// NewFixture builds a body worth at least tokens output tokens.
func NewFixture(tokens int64) *Fixture {
	f := &Fixture{}
	var b strings.Builder
	b.Grow(int(tokens) * 40)
	b.WriteString("event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"id\":\"msg_bench\",\"type\":\"message\",\"role\":\"assistant\",\"model\":\"bench-fixture\",\"content\":[],\"usage\":{\"input_tokens\":10,\"output_tokens\":1}}}\n\n")
	b.WriteString("event: content_block_start\ndata: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n")
	seed := uint32(1)
	pos := 0
	for f.Tokens < tokens {
		seed = seed*1664525 + 1013904223
		n := minDelta + int(seed>>16)%(maxDelta-minDelta+1)
		var t strings.Builder
		for range n {
			t.WriteByte(words[pos%len(words)])
			pos++
		}
		txt, _ := json.Marshal(t.String())
		b.WriteString("event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":")
		b.Write(txt)
		b.WriteString("}}\n\n")
		f.Deltas++
		f.TextBytes += n
		f.Tokens += int64((n + bytesPerToken - 1) / bytesPerToken)
	}
	b.WriteString("event: content_block_stop\ndata: {\"type\":\"content_block_stop\",\"index\":0}\n\n")
	b.WriteString("event: message_delta\ndata: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\",\"stop_sequence\":null},\"usage\":{\"output_tokens\":" + strconv.FormatInt(f.Tokens, 10) + "}}\n\n")
	b.WriteString("event: message_stop\ndata: {\"type\":\"message_stop\"}\n\n")
	f.Body = []byte(b.String())
	return f
}

// Server is a running fixture server.
type Server struct {
	URL string
	hs  *http.Server
}

// Close stops the server.
func (s *Server) Close() error { return s.hs.Close() }

// Serve answers every POST /v1/messages with the fixture body on a
// loopback port.
func (f *Fixture) Serve() (*Server, error) {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		return nil, err
	}
	hs := &http.Server{Handler: http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Method != http.MethodPost || r.URL.Path != "/v1/messages" {
			http.NotFound(w, r)
			return
		}
		w.Header().Set("Content-Type", "text/event-stream")
		w.Write(f.Body)
	})}
	go hs.Serve(ln)
	return &Server{URL: "http://" + ln.Addr().String(), hs: hs}, nil
}
