package proxy

import (
	"bytes"
	"encoding/json"

	"github.com/lambda-run/Sting/auth"
	"github.com/lambda-run/Sting/types"
)

// usageMeter watches a response body as it streams past and records the
// provider-reported usage: Anthropic message_start.message.usage and
// message_delta.usage (cumulative, docs/platform.claude.com/streaming.md:
// 302), OpenAI response.completed / response.incomplete response.usage
// (docs/developers.openai.com/responses-streaming-events.md:29217-29227),
// or the top-level usage of a JSON body. The mode comes from the upstream
// Content-Type (text/event-stream or not). Input tokens exclude cache reads
// for both providers, as in llm.
type usageMeter struct {
	provider string
	sse      bool
	ndjson   bool
	line     []byte
	overflow bool   // current line exceeded maxUsageLine; skip it
	whole    []byte // JSON body, bounded by maxUsageLine
	tooBig   bool

	in, out, cacheRead, cacheWrite int64
	upstreamAttempts               *types.UpstreamAttempts
}

func (m *usageMeter) Write(p []byte) {
	if !m.sse && !m.ndjson {
		if len(m.whole)+len(p) > maxUsageLine {
			m.tooBig = true
			m.whole = nil
		}
		if !m.tooBig {
			m.whole = append(m.whole, p...)
		}
		return
	}
	for len(p) > 0 {
		i := bytes.IndexByte(p, '\n')
		chunk := p
		if i >= 0 {
			chunk = p[:i]
			// Complete lines can be inspected in the caller's buffer;
			// only a line split across writes needs owned storage.
			if len(m.line) == 0 && !m.overflow {
				if len(chunk) <= maxUsageLine {
					m.onLine(bytes.TrimRight(chunk, "\r"))
				}
				p = p[i+1:]
				continue
			}
		}
		if !m.overflow {
			if len(m.line)+len(chunk) > maxUsageLine {
				m.overflow = true
				m.line = m.line[:0]
			} else {
				m.line = append(m.line, chunk...)
			}
		}
		if i < 0 {
			return
		}
		if !m.overflow {
			m.onLine(bytes.TrimRight(m.line, "\r"))
		}
		m.line = m.line[:0]
		m.overflow = false
		p = p[i+1:]
	}
}

func (m *usageMeter) finish() {
	if !m.sse && !m.ndjson && len(m.whole) > 0 {
		m.onJSON(m.whole, true)
	}
	m.whole = nil
}

func (m *usageMeter) onLine(line []byte) {
	data := line
	if !m.ndjson {
		var ok bool
		data, ok = bytes.CutPrefix(line, []byte("data:"))
		if !ok {
			return
		}
	}
	if bytes.Contains(data, []byte(`"usage"`)) || bytes.Contains(data, []byte(`"upstream_attempts"`)) {
		m.onJSON(bytes.TrimSpace(data), false)
	}
}

type wireUsage struct {
	InputTokens  *int64 `json:"input_tokens"`
	OutputTokens *int64 `json:"output_tokens"`
	CacheWrite   *int64 `json:"cache_creation_input_tokens"`
	CacheRead    *int64 `json:"cache_read_input_tokens"`
	InputDetails *struct {
		Cached     int64 `json:"cached_tokens"`
		CacheWrite int64 `json:"cache_write_tokens"`
	} `json:"input_tokens_details"`
	PromptTokens     *int64 `json:"prompt_tokens"`
	CompletionTokens *int64 `json:"completion_tokens"`
	PromptDetails    *struct {
		Cached     int64 `json:"cached_tokens"`
		CacheWrite int64 `json:"cache_write_tokens"`
	} `json:"prompt_tokens_details"`
}

func (m *usageMeter) onJSON(data []byte, whole bool) {
	if m.ndjson {
		var ev struct {
			Type string `json:"type"`
			Done *struct {
				Usage            types.Usage             `json:"usage"`
				UpstreamAttempts *types.UpstreamAttempts `json:"upstream_attempts"`
			} `json:"done"`
			UpstreamAttempts *types.UpstreamAttempts `json:"upstream_attempts"`
		}
		if json.Unmarshal(data, &ev) != nil {
			return
		}
		switch {
		case ev.Type == "done" && ev.Done != nil:
			m.upstreamAttempts = ev.Done.UpstreamAttempts
			u := ev.Done.Usage
			m.in, m.out, m.cacheRead, m.cacheWrite = u.InputTokens, u.OutputTokens, u.CacheReadTokens, u.CacheWriteTokens
		case ev.Type == "error":
			m.upstreamAttempts = ev.UpstreamAttempts
		}
		return
	}
	var ev struct {
		Type    string     `json:"type"`
		Usage   *wireUsage `json:"usage"`
		Message *struct {
			Usage *wireUsage `json:"usage"`
		} `json:"message"`
		Response *struct {
			Usage *wireUsage `json:"usage"`
		} `json:"response"`
	}
	err := json.Unmarshal(data, &ev)
	if err != nil {
		return
	}
	if m.provider == auth.Anthropic {
		switch {
		case whole || ev.Type == "message_delta":
			m.applyAnthropic(ev.Usage)
		case ev.Type == "message_start" && ev.Message != nil:
			m.applyAnthropic(ev.Message.Usage)
		}
		return
	}
	switch {
	case whole:
		m.applyOpenAI(ev.Usage)
	case (ev.Type == "response.completed" || ev.Type == "response.incomplete" || ev.Type == "response.failed") && ev.Response != nil:
		m.applyOpenAI(ev.Response.Usage)
	case ev.Usage != nil:
		m.applyOpenAI(ev.Usage)
	}
}

func (m *usageMeter) applyAnthropic(u *wireUsage) {
	if u == nil {
		return
	}
	if u.InputTokens != nil {
		m.in = *u.InputTokens
	}
	if u.OutputTokens != nil {
		m.out = *u.OutputTokens
	}
	if u.CacheRead != nil {
		m.cacheRead = *u.CacheRead
	}
	if u.CacheWrite != nil {
		m.cacheWrite = *u.CacheWrite
	}
}

func (m *usageMeter) applyOpenAI(u *wireUsage) {
	if u == nil {
		return
	}
	if u.InputTokens != nil {
		m.in = *u.InputTokens
	} else if u.PromptTokens != nil {
		m.in = *u.PromptTokens
	}
	if u.OutputTokens != nil {
		m.out = *u.OutputTokens
	} else if u.CompletionTokens != nil {
		m.out = *u.CompletionTokens
	}
	if u.InputDetails != nil {
		m.cacheRead = u.InputDetails.Cached
		m.cacheWrite = u.InputDetails.CacheWrite
		m.in -= m.cacheRead
	}
	if u.InputDetails == nil && u.PromptDetails != nil {
		m.cacheRead = u.PromptDetails.Cached
		m.cacheWrite = u.PromptDetails.CacheWrite
		m.in -= m.cacheRead
	}
}
