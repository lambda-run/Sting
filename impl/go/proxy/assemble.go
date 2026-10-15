package proxy

import (
	"bytes"
	"encoding/json"
	"errors"
	"io"
	"net/http"
	"sort"

	"github.com/lambda-run/Sting/llm/sse"
)

// assemble answers a non-streaming /v1/responses request whose upstream
// (the Codex backend, which only streams) was asked to stream. The final
// object is the response of response.completed / response.incomplete with
// "output" replaced by the items of every response.output_item.done in
// output_index order: the Codex CLI itself takes output items from
// output_item.done and only id/usage from the terminal event
// (openai/codex codex-rs/codex-api/src/sse/responses.rs:353-360, :418-440).
// response.failed and error events become 502 with an OpenAI error object
// (responses.rs:348-352, :413-416 treat both as API errors).
func (s *Server) assemble(w http.ResponseWriter, body io.Reader, m *usageMeter) {
	type item struct {
		index int
		raw   json.RawMessage
	}
	var items []item
	rd := sse.NewReader(body)
	for {
		e, err := rd.Next()
		if err != nil {
			msg := "upstream stream ended before response.completed"
			if !errors.Is(err, io.EOF) {
				msg = "upstream stream: " + err.Error()
			}
			writeOpenAIErr(w, json.RawMessage(mustJSON(map[string]string{"type": "server_error", "message": msg})))
			return
		}
		var ev struct {
			Type        string          `json:"type"`
			OutputIndex int             `json:"output_index"`
			Item        json.RawMessage `json:"item"`
			Response    json.RawMessage `json:"response"`
			Code        string          `json:"code"`
			Message     string          `json:"message"`
		}
		err = json.Unmarshal(e.Data, &ev)
		if err != nil {
			continue
		}
		switch ev.Type {
		case "response.output_item.done":
			if len(ev.Item) > 0 {
				items = append(items, item{ev.OutputIndex, append(json.RawMessage(nil), ev.Item...)})
			}
		case "response.completed", "response.incomplete":
			final := ev.Response
			trimmed := bytes.TrimSpace(final)
			if len(trimmed) == 0 || trimmed[0] != '{' {
				writeOpenAIErr(w, json.RawMessage(`{"type":"server_error","message":"upstream terminal response is not an object"}`))
				return
			}
			// A terminal response may already contain its entire output when
			// no item events preceded it. Never replace that content with [].
			if len(items) > 0 {
				if len(items) > 1 {
					sort.SliceStable(items, func(i, j int) bool { return items[i].index < items[j].index })
				}
				var out bytes.Buffer
				out.WriteByte('[')
				for i, it := range items {
					if i > 0 {
						out.WriteByte(',')
					}
					out.Write(it.raw)
				}
				out.WriteByte(']')
				final, err = replaceKey(ev.Response, "output", out.Bytes())
				if err != nil {
					writeOpenAIErr(w, json.RawMessage(mustJSON(map[string]string{"type": "server_error", "message": "upstream response object: " + err.Error()})))
					return
				}
			}
			m.onJSON(final, true)
			w.WriteHeader(http.StatusOK)
			w.Write(final)
			return
		case "response.failed":
			var r struct {
				Error json.RawMessage `json:"error"`
			}
			json.Unmarshal(ev.Response, &r)
			if len(r.Error) == 0 || string(r.Error) == "null" {
				r.Error = json.RawMessage(`{"type":"server_error","message":"response failed"}`)
			}
			writeOpenAIErr(w, r.Error)
			return
		case "error":
			writeOpenAIErr(w, json.RawMessage(mustJSON(map[string]string{"type": "server_error", "code": ev.Code, "message": ev.Message})))
			return
		}
	}
}

func mustJSON(v any) []byte {
	b, err := json.Marshal(v)
	if err != nil {
		panic(err) // maps of strings always marshal
	}
	return b
}

// writeOpenAIErr writes 502 {"error":<obj>}.
func writeOpenAIErr(w http.ResponseWriter, obj json.RawMessage) {
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(http.StatusBadGateway)
	w.Write([]byte(`{"error":`))
	w.Write(obj)
	w.Write([]byte("}"))
}

// replaceKey returns the JSON object obj with the value of key replaced by
// val in place (other keys keep their order and bytes), or appended when
// key is absent.
func replaceKey(obj json.RawMessage, key string, val []byte) ([]byte, error) {
	obj = bytes.TrimSpace(obj)
	dec := json.NewDecoder(bytes.NewReader(obj))
	tok, err := dec.Token()
	if err != nil || tok != json.Delim('{') {
		return nil, errors.New("not a JSON object")
	}
	for dec.More() {
		kt, err := dec.Token()
		if err != nil {
			return nil, err
		}
		afterKey := int(dec.InputOffset())
		var v json.RawMessage
		err = dec.Decode(&v)
		if err != nil {
			return nil, err
		}
		end := int(dec.InputOffset())
		if kt != key {
			continue
		}
		start := afterKey + bytes.IndexByte(obj[afterKey:], ':') + 1
		for start < end && (obj[start] == ' ' || obj[start] == '\t' || obj[start] == '\n' || obj[start] == '\r') {
			start++
		}
		out := make([]byte, 0, len(obj)-(end-start)+len(val))
		out = append(out, obj[:start]...)
		out = append(out, val...)
		return append(out, obj[end:]...), nil
	}
	closing := bytes.LastIndexByte(obj, '}')
	out := make([]byte, 0, len(obj)+len(key)+len(val)+4)
	out = append(out, obj[:closing]...)
	if bytes.ContainsAny(bytes.TrimSpace(obj[1:closing]), "\"") {
		out = append(out, ',')
	}
	kb, _ := json.Marshal(key)
	out = append(out, kb...)
	out = append(out, ':')
	out = append(out, val...)
	return append(out, obj[closing:]...), nil
}
