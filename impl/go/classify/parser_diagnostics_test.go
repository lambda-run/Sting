package classify

import (
	"bytes"
	"context"
	"encoding/json"
	"os"
	"os/exec"
	"strconv"
	"strings"
	"testing"
	"time"
)

func TestParserDiagnosticInterop(t *testing.T) {
	peer := os.Getenv("STING_BASH_DIAGNOSTICS_TEST_PEER")
	if peer == "" {
		t.Skip("run test-platform-bash-diagnostics for actual C formatter/Go reference parity")
	}
	for _, n := range []int{1, 1000, 1023, 1024, 4096, 16384} {
		for _, unit := range []string{"x", "é"} {
			t.Run(strconv.Itoa(n)+"-"+unit, func(t *testing.T) {
				src := "[[ lhs " + strings.Repeat(unit, n) + " rhs ]]"
				want, ok := AppendRecord(nil, src, RecordOptions{Recovered: true})
				if ok {
					t.Fatal("invalid operator unexpectedly parsed")
				}
				var record struct {
					Message string `json:"msg"`
				}
				err := json.Unmarshal(want, &record)
				if err != nil || len(record.Message) < n {
					t.Fatal("reference diagnostic was truncated", err)
				}
				ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
				defer cancel()
				cmd := exec.CommandContext(ctx, peer, "--record")
				cmd.Env = []string{"PATH=/usr/bin:/bin"}
				cmd.Stdin = strings.NewReader(src)
				got, err := cmd.CombinedOutput()
				if err != nil || !bytes.Equal(got, want) {
					t.Fatalf("C diagnostic record differs: %v, bytes=%d want=%d", err, len(got), len(want))
				}
			})
		}
	}
}
