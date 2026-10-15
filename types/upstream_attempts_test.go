package types

import (
	"bytes"
	"reflect"
	"testing"
)

func TestUpstreamAttemptsOptionalWireRoundTrip(t *testing.T) {
	attempts := &UpstreamAttempts{Generation: 6, Transport: 2, Control: 1, Failed: 5}
	for _, fixture := range []struct {
		name    string
		body    Body
		present bool
	}{
		{"native-done-absent", Done{Model: "openai/native", Stop: "completed"}, false},
		{"native-error-absent", Error{Code: "http", Message: "failed"}, false},
		{"reported-done", Done{Model: "actual-provider/model", UpstreamAttempts: attempts}, true},
		{"reported-error", Error{Code: "upstream_error", Message: "failed", UpstreamAttempts: attempts}, true},
		{"reported-zero", Done{Model: "actual-provider/model", UpstreamAttempts: &UpstreamAttempts{}}, true},
	} {
		t.Run(fixture.name, func(t *testing.T) {
			envelope := New(Address{Actor: "model"}, Address{}, "", fixture.body)
			encoded, err := Encode(envelope)
			if err != nil {
				t.Fatal(err)
			}
			if bytes.Contains(encoded, []byte(`"upstream_attempts"`)) != fixture.present {
				t.Fatalf("attempt presence fabricated or dropped: %s", encoded)
			}
			decoded, err := Decode(encoded)
			if err != nil || !reflect.DeepEqual(decoded.Body, fixture.body) {
				t.Fatalf("attempt metadata changed across wire codec: body=%+v err=%v", decoded.Body, err)
			}
		})
	}
}
