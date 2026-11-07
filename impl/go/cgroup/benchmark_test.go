//go:build linux

package cgroup

import (
	"bytes"
	"os"
	"testing"
)

func TestBenchmarkSliceRouting(t *testing.T) {
	const slice = "stingbench0123456789abcdef0123456789abcdef.slice"
	t.Setenv("STING_BENCH_SLICE", slice)
	got, err := benchmarkSlice()
	if err != nil || got != slice {
		t.Fatalf("slice = %q, %v", got, err)
	}
	private := privateStream(1000, 4242, 8<<30)
	bus := busCalls(4242, 8<<30)
	for _, message := range [][]byte{private, bus} {
		if !bytes.Contains(message, []byte("Slice\x00")) || !bytes.Contains(message, []byte(slice+"\x00")) {
			t.Fatal("scope request omitted explicit Slice property")
		}
	}
	err = benchmarkAncestry(os.Getpid(), slice, false)
	if err == nil {
		t.Fatal("routing accepted a source process outside the dedicated slice")
	}
}

func TestBenchmarkSliceRejectsUnsafeNames(t *testing.T) {
	for _, slice := range []string{"app.slice", "../escape.slice", "stingbench0123456789abcdef0123456789abcdef-extra.slice", "stingbench0123456789ABCDEF0123456789abcdef.slice"} {
		t.Setenv("STING_BENCH_SLICE", slice)
		_, err := benchmarkSlice()
		if err == nil || err.Error() != "invalid STING_BENCH_SLICE" {
			t.Errorf("%q: %v", slice, err)
		}
		err = StartScope(os.Getpid(), 8<<30)
		if err == nil || err.Error() != "invalid STING_BENCH_SLICE" {
			t.Errorf("scope start for %q: %v", slice, err)
		}
	}
	t.Setenv("STING_BENCH_SLICE", "")
	slice, err := benchmarkSlice()
	if slice != "" || err != nil {
		t.Fatalf("ordinary scope changed: %q, %v", slice, err)
	}
}
