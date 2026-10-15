package llm

import (
	"context"
	"errors"
	"strings"
	"testing"

	"github.com/lambda-run/Sting/types"
)

func TestGatewayRetainsAuthoritativeAttemptMetadata(t *testing.T) {
	for _, fixture := range []struct {
		name     string
		metadata string
		want     *types.UpstreamAttempts
	}{
		{"absent", "", nil},
		{"reported", `,"upstream_attempts":{"generation":6,"transport":2,"control":1,"failed":5}`, &types.UpstreamAttempts{Generation: 6, Transport: 2, Control: 1, Failed: 5}},
		{"reported-zero", `,"upstream_attempts":{"generation":0,"transport":0,"control":0,"failed":0}`, &types.UpstreamAttempts{}},
	} {
		t.Run(fixture.name, func(t *testing.T) {
			stream := `{"type":"done","message":{"role":"assistant","parts":[]},"done":{"model":"actual-provider/model","stop":"stop","usage":{"input_tokens":1,"output_tokens":2}` + fixture.metadata + "}}\n"
			turn, err := parseGateway(context.Background(), strings.NewReader(stream), func(types.Body) {})
			if err != nil {
				t.Fatal(err)
			}
			got := turn.Done.UpstreamAttempts
			if (got == nil) != (fixture.want == nil) || got != nil && *got != *fixture.want {
				t.Fatalf("attempt metadata fabricated or lost: got=%+v want=%+v", got, fixture.want)
			}
		})
	}
	stream := "{\"type\":\"error\",\"code\":\"upstream_error\",\"message\":\"failed\",\"upstream_attempts\":{\"generation\":6,\"transport\":2,\"control\":1,\"failed\":6}}\n"
	_, err := parseGateway(context.Background(), strings.NewReader(stream), func(types.Body) {})
	var reported *Error
	if !errors.As(err, &reported) || reported.UpstreamAttempts == nil || reported.UpstreamAttempts.Generation != 6 || reported.UpstreamAttempts.Failed != 6 {
		t.Fatalf("error attempt metadata lost: %+v", err)
	}
}
