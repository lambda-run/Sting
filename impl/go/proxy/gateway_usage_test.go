package proxy

import "testing"

func TestGatewayWireUsageAcrossProviderIdentities(t *testing.T) {
	cases := []struct {
		name  string
		meter usageMeter
		body  string
	}{
		{"chat-completions", usageMeter{provider: "openai", sse: true}, "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":12,\"completion_tokens\":7,\"prompt_tokens_details\":{\"cached_tokens\":4}}}\n\n"},
		{"messages-wire-custom-provider", usageMeter{provider: "anthropic", sse: true}, "data: {\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":8,\"cache_read_input_tokens\":4,\"output_tokens\":7}}}\n\n"},
		{"normalized-sting", usageMeter{ndjson: true}, "{\"type\":\"done\",\"done\":{\"model\":\"actual-provider/model\",\"usage\":{\"input_tokens\":8,\"output_tokens\":7,\"cache_read_tokens\":4}}}\n"},
	}
	for _, fixture := range cases {
		t.Run(fixture.name, func(t *testing.T) {
			for _, value := range []byte(fixture.body) {
				fixture.meter.Write([]byte{value})
			}
			fixture.meter.finish()
			if fixture.meter.in != 8 || fixture.meter.out != 7 || fixture.meter.cacheRead != 4 {
				t.Fatalf("wire/provider accounting mismatch: in=%d out=%d cached=%d", fixture.meter.in, fixture.meter.out, fixture.meter.cacheRead)
			}
		})
	}
}
