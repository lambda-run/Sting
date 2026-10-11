package xz

import (
	"bytes"
	"io"
	"os"
	"testing"
)

// BenchmarkDecode decodes the file named by $STING_BENCH_XZ (skipped when
// unset), e.g. an xz file.
func BenchmarkDecode(b *testing.B) {
	name := os.Getenv("STING_BENCH_XZ")
	if name == "" {
		b.Skip("STING_BENCH_XZ not set")
	}
	src, err := os.ReadFile(name)
	if err != nil {
		b.Fatal(err)
	}
	n, err := io.Copy(io.Discard, NewReader(bytes.NewReader(src)))
	if err != nil {
		b.Fatal(err)
	}
	b.SetBytes(n)
	b.ResetTimer()
	for b.Loop() {
		_, err = io.Copy(io.Discard, NewReader(bytes.NewReader(src)))
		if err != nil {
			b.Fatal(err)
		}
	}
}
