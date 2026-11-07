package bench

import (
	"bufio"
	"errors"
	"fmt"
	"os"
	"strconv"
	"strings"
)

const (
	memoryRSSSource  = "/proc/self/status VmRSS"
	memoryPeakSource = "/proc/self/status VmHWM"
	memoryPeakPhase  = "end of run: max(VmHWM, highest VmRSS sampled)"
	memoryPeakKey    = "vmhwm_kb"
	memoryRSSKey     = "vmrss_kb"
	memorySampleKey  = "max_sampled_vmrss_kb"
)

// ProcStatus returns current and peak self RSS in 1024-byte units, not
// deployment memory. Linux's VmHWM can lag a concurrent VmRSS sample.
func ProcStatus() (rss, hwm int64, err error) {
	f, err := os.Open("/proc/self/status")
	if err != nil {
		return 0, 0, err
	}
	defer f.Close()
	sc := bufio.NewScanner(f)
	for sc.Scan() {
		k, v, ok := strings.Cut(sc.Text(), ":")
		if !ok || (k != "VmRSS" && k != "VmHWM") {
			continue
		}
		n, perr := strconv.ParseInt(strings.TrimSuffix(strings.TrimSpace(v), " kB"), 10, 64)
		if perr != nil {
			return 0, 0, fmt.Errorf("bench: parse %s: %w", k, perr)
		}
		if k == "VmRSS" {
			rss = n
		} else {
			hwm = n
		}
	}
	err = sc.Err()
	if err != nil {
		return 0, 0, err
	}
	if rss <= 0 || hwm <= 0 {
		return 0, 0, errors.New("bench: VmRSS/VmHWM missing from /proc/self/status")
	}
	return rss, hwm, nil
}
