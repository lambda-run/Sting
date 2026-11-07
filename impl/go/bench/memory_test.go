package bench

import (
	"context"
	"os"
	"os/exec"
	"runtime"
	"strconv"
	"testing"
)

func TestProcessMemory(t *testing.T) {
	rss, peak, err := ProcStatus()
	if err != nil {
		t.Fatal(err)
	}
	if rss <= 0 || peak <= 0 {
		t.Fatalf("rss=%d peak=%d", rss, peak)
	}
}

func TestMemoryGrowth(t *testing.T) {
	cmd := exec.Command(os.Args[0], "-test.run=^TestMemoryGrowthChild$")
	cmd.Env = append(os.Environ(), "STING_MEMORY_TEST_CHILD=1")
	out, err := cmd.CombinedOutput()
	if err != nil {
		t.Fatalf("memory child: %v\n%s", err, out)
	}
}

func TestMemoryGrowthChild(t *testing.T) {
	if os.Getenv("STING_MEMORY_TEST_CHILD") != "1" {
		return
	}
	rss, peak, err := ProcStatus()
	if err != nil {
		t.Fatal(err)
	}
	p := make([]byte, 64<<20)
	for i := 0; i < len(p); i += 4096 {
		p[i] = byte(i/4096 + 1)
	}
	grown, high, err := ProcStatus()
	if err != nil {
		t.Fatal(err)
	}
	if grown < rss+(32<<10) || high < peak {
		t.Fatalf("untouched/incorrect RSS: %d -> %d, peak %d -> %d", rss, grown, peak, high)
	}
	runtime.KeepAlive(p)
}

func TestMemoryOnlyRun(t *testing.T) {
	var results []Result
	err := Run(context.Background(), Options{Only: map[string]bool{"rss_idle_kb": true, "rss_peak_kb": true}}, func(r Result) { results = append(results, r) })
	if err != nil {
		t.Fatal(err)
	}
	if len(results) != 2 || results[0].Name != "rss_idle_kb" || results[1].Name != "rss_peak_kb" {
		t.Fatalf("%+v", results)
	}
	for _, r := range results {
		if r.Value <= 0 || r.Unit != "kB" || r.Conditions["memory_unit_bytes"] != "1024" || r.Conditions["rss_source"] != memoryRSSSource || r.Conditions["peak_rss_source"] != memoryPeakSource {
			t.Fatalf("incorrect memory measurement/units/source: %+v", r)
		}
	}
	peak := results[1]
	if peak.Conditions["phase"] != memoryPeakPhase || peak.Conditions[memoryPeakKey] == "" || peak.Conditions[memoryRSSKey] == "" || peak.Conditions[memorySampleKey] == "" {
		t.Fatalf("incorrect peak metadata: %+v", peak)
	}
	high, err := strconv.ParseInt(peak.Conditions[memoryPeakKey], 10, 64)
	if err != nil {
		t.Fatal(err)
	}
	sampled, err := strconv.ParseInt(peak.Conditions[memorySampleKey], 10, 64)
	if err != nil {
		t.Fatal(err)
	}
	if peak.Value != float64(max(high, sampled)) {
		t.Fatalf("peak does not cover sampled RSS: %+v", peak)
	}
}

func TestAllBenchmarkWorkloads(t *testing.T) {
	var results []Result
	err := Run(context.Background(), Options{}, func(r Result) { results = append(results, r) })
	if err != nil {
		t.Fatal(err)
	}
	if len(results) != len(Names) {
		t.Fatalf("got %d results, want %d", len(results), len(Names))
	}
	for i, r := range results {
		if r.Name != Names[i] || r.Value <= 0 || r.Conditions["memory_unit_bytes"] != "1024" {
			t.Fatalf("result %d: %+v", i, r)
		}
	}
}
