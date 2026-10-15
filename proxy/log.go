package proxy

import (
	"bufio"
	"encoding/json"
	"net/http"
	"strconv"
	"sync"
	"time"

	"github.com/lambda-run/Sting/types"
)

// MaxLogEntries bounds the per-request log (a ring of the latest entries).
const MaxLogEntries = 100_000

// RequestLog is one client request as reported by GET /v1/requests
// (spec/protocol.md section 7). Times are Unix nanoseconds; FirstByteNS is
// when the first response body byte was written to the client (0 if none).
type RequestLog struct {
	Seq              uint64                  `json:"seq"`
	StartNS          int64                   `json:"start_ns"`
	EndNS            int64                   `json:"end_ns"`
	FirstByteNS      int64                   `json:"first_byte_ns"`
	Provider         string                  `json:"provider"`
	Account          string                  `json:"account"`
	Model            string                  `json:"model"`
	Path             string                  `json:"path"`
	Stream           bool                    `json:"stream"`
	Status           int                     `json:"status"`
	InputTokens      int64                   `json:"input_tokens"`
	OutputTokens     int64                   `json:"output_tokens"`
	CacheRead        int64                   `json:"cache_read_tokens"`
	CacheWrite       int64                   `json:"cache_write_tokens"`
	UpstreamAttempts *types.UpstreamAttempts `json:"upstream_attempts,omitempty"`
}

// ring keeps the last MaxLogEntries entries; seq starts at 1.
type ring struct {
	mu   sync.Mutex
	buf  []RequestLog
	next int // write position once len(buf) == cap
	seq  uint64
	max  int
}

func (r *ring) add(e RequestLog) {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.seq++
	e.Seq = r.seq
	if len(r.buf) < r.max {
		r.buf = append(r.buf, e)
		return
	}
	r.buf[r.next] = e
	r.next = (r.next + 1) % r.max
}

// since returns the retained entries with Seq > after, oldest first.
func (r *ring) since(after uint64) []RequestLog {
	r.mu.Lock()
	defer r.mu.Unlock()
	var out []RequestLog
	n := len(r.buf)
	for i := range n {
		e := r.buf[(r.next+i)%n]
		if e.Seq > after {
			out = append(out, e)
		}
	}
	return out
}

// Requests returns the log entries after seq (0 = all retained).
func (s *Server) Requests(after uint64) []RequestLog { return s.log.since(after) }

func (s *Server) requests(w http.ResponseWriter, r *http.Request) {
	var after uint64
	v := r.URL.Query().Get("since")
	if v != "" {
		n, err := strconv.ParseUint(v, 10, 64)
		if err != nil {
			writeErr(w, http.StatusBadRequest, "invalid_request_error", "since must be a non-negative integer")
			return
		}
		after = n
	}
	entries := s.log.since(after)
	w.Header().Set("Content-Type", "application/json")
	bw := bufio.NewWriterSize(w, 32<<10)
	bw.WriteString(`{"requests":[`)
	for i := range entries {
		if i > 0 {
			bw.WriteByte(',')
		}
		b, _ := json.Marshal(&entries[i])
		bw.Write(b)
	}
	bw.WriteString("]}")
	bw.Flush()
}

// logWriter records the status and first body byte sent to the client.
type logWriter struct {
	http.ResponseWriter
	status int
	first  int64
}

func (l *logWriter) WriteHeader(code int) {
	if l.status == 0 {
		l.status = code
	}
	l.ResponseWriter.WriteHeader(code)
}

func (l *logWriter) Write(p []byte) (int, error) {
	if l.status == 0 {
		l.status = http.StatusOK
	}
	if l.first == 0 && len(p) > 0 {
		l.first = time.Now().UnixNano()
	}
	return l.ResponseWriter.Write(p)
}

func (l *logWriter) Flush() {
	f, ok := l.ResponseWriter.(http.Flusher)
	if ok {
		f.Flush()
	}
}
