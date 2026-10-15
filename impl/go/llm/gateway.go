package llm

import (
	"bufio"
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"io"
	"strings"

	"github.com/lambda-run/Sting/types"
)

const maxGatewayLine = 32 << 20

// gatewayStream retains the requested provider identity. The bundled upstream
// registry chooses the wire transport; native adapters do not impersonate it.
func (c *Client) gatewayStream(ctx context.Context, req types.ModelRequest, emit func(types.Body)) (Turn, error) {
	gateway, err := c.auth.Gateway(ctx)
	if err != nil {
		if ctx.Err() != nil {
			return Turn{}, cancelled(ctx)
		}
		return Turn{}, &Error{Code: CodeAuth, Message: err.Error()}
	}
	body, err := marshalNoHTML(req)
	if err != nil {
		return Turn{}, &Error{Code: CodeBadModel, Message: err.Error()}
	}
	resp, err := gateway.Do(ctx, "POST", "/v1/sting/stream", bytes.NewReader(body))
	if err != nil {
		if ctx.Err() != nil {
			return Turn{}, cancelled(ctx)
		}
		return Turn{}, &Error{Code: CodeNetwork, Message: err.Error()}
	}
	defer resp.Body.Close()
	if resp.StatusCode != 200 {
		message, _ := io.ReadAll(io.LimitReader(resp.Body, 64<<10))
		code := CodeHTTP
		if resp.StatusCode == 401 || resp.StatusCode == 403 {
			code = CodeAuth
		}
		return Turn{}, &Error{Code: code, Status: resp.StatusCode, Message: providerMessage(message)}
	}
	turn, err := parseGateway(ctx, resp.Body, emit)
	if err != nil && ctx.Err() != nil {
		cancelledError := cancelled(ctx)
		reportedError, ok := err.(*Error)
		if ok {
			cancelledError.UpstreamAttempts = reportedError.UpstreamAttempts
		}
		return turn, cancelledError
	}
	return turn, err
}

func validGatewayArgs(raw json.RawMessage) bool {
	raw = bytes.TrimSpace(raw)
	return len(raw) <= MaxToolArgs && len(raw) > 0 && raw[0] == '{' && json.Valid(raw)
}

func parseGateway(ctx context.Context, body io.Reader, emit func(types.Body)) (turn Turn, resultErr error) {
	turn.Message.Role = types.RoleAssistant
	var pending strings.Builder
	var pendingKind types.PartType
	flushPending := func() {
		if pending.Len() > 0 {
			turn.Message.Parts = append(turn.Message.Parts, types.Part{Type: pendingKind, Text: pending.String()})
			pending.Reset()
		}
	}
	defer flushPending()
	scanner := bufio.NewScanner(body)
	scanner.Buffer(make([]byte, 64<<10), maxGatewayLine)
	for scanner.Scan() {
		if ctx.Err() != nil {
			return turn, cancelled(ctx)
		}
		var event struct {
			Type             string                  `json:"type"`
			Channel          types.Channel           `json:"channel"`
			Text             string                  `json:"text"`
			CallID           string                  `json:"call_id"`
			Name             string                  `json:"name"`
			Args             json.RawMessage         `json:"args"`
			Message          json.RawMessage         `json:"message"`
			Done             types.Done              `json:"done"`
			Code             string                  `json:"code"`
			Status           int                     `json:"status"`
			Retryable        bool                    `json:"retryable"`
			UpstreamAttempts *types.UpstreamAttempts `json:"upstream_attempts,omitempty"`
		}
		err := json.Unmarshal(scanner.Bytes(), &event)
		if err != nil {
			return turn, &Error{Code: CodeStream, Message: "invalid gateway event JSON"}
		}
		switch event.Type {
		case "delta":
			if event.Channel != types.ChannelText && event.Channel != types.ChannelThinking {
				return turn, &Error{Code: CodeStream, Message: "invalid gateway delta channel"}
			}
			emit(types.Delta{Channel: event.Channel, Text: event.Text})
			kind := types.PartText
			if event.Channel == types.ChannelThinking {
				kind = types.PartThinking
			}
			if pendingKind != kind {
				flushPending()
				pendingKind = kind
			}
			pending.WriteString(event.Text)
		case "tool":
			flushPending()
			if !validGatewayArgs(event.Args) || event.CallID == "" || event.Name == "" {
				return turn, &Error{Code: CodeToolArgs, Message: "gateway tool arguments must be a bounded JSON object with call identity"}
			}
			emit(types.ToolCall{CallID: event.CallID, Name: event.Name, Args: event.Args})
			turn.Message.Parts = append(turn.Message.Parts, types.Part{Type: types.PartToolCall, CallID: event.CallID, Name: event.Name, Args: event.Args})
		case "done":
			var message types.Message
			err = json.Unmarshal(event.Message, &message)
			if err != nil || message.Role != types.RoleAssistant {
				return turn, &Error{Code: CodeStream, Message: "invalid gateway final message"}
			}
			for _, part := range message.Parts {
				if part.Type == types.PartToolCall && !validGatewayArgs(part.Args) {
					return turn, &Error{Code: CodeToolArgs, Message: "invalid gateway final tool arguments"}
				}
			}
			_, _, err = SplitModel(event.Done.Model)
			if err != nil {
				return turn, &Error{Code: CodeStream, Message: "gateway omitted actual provider/model identity"}
			}
			pending.Reset()
			turn.Message, turn.Done = message, event.Done
			return turn, nil
		case "error":
			message := "gateway provider failed"
			json.Unmarshal(event.Message, &message)
			code := event.Code
			if code == "" {
				code = CodeProvider
			}
			return turn, &Error{Code: code, Message: message, Status: event.Status, Retryable: event.Retryable, UpstreamAttempts: event.UpstreamAttempts}
		default:
			return turn, &Error{Code: CodeStream, Message: fmt.Sprintf("unknown gateway event %q", event.Type)}
		}
	}
	err := scanner.Err()
	if err != nil {
		return turn, &Error{Code: CodeStream, Message: err.Error()}
	}
	return turn, &Error{Code: CodeStream, Message: "gateway stream ended without a terminal event"}
}
