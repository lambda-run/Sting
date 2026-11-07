#!/usr/bin/env python3
"""Check the production benchmark's memory sampler/emitter, not a native CLI."""
import json
import subprocess
import sys


def main():
    result = subprocess.run([sys.argv[1]], capture_output=True, text=True,
                            check=True, timeout=15)
    assert not result.stderr, result.stderr
    rows = [json.loads(line) for line in result.stdout.splitlines()]
    assert [row["name"] for row in rows] == ["rss_idle_kb", "rss_peak_kb"], rows
    darwin = sys.platform == "darwin"
    rss_source = ("proc_pidinfo PROC_PIDTASKINFO resident_size" if darwin
                  else "/proc/self/status VmRSS")
    peak_source = ("getrusage RUSAGE_SELF ru_maxrss (bytes)" if darwin
                   else "/proc/self/status VmHWM")
    for row in rows:
        c = row["conditions"]
        assert int(c["cpus"]) > 0 and c["os_arch"], c
        assert row["value"] > 0 and row["unit"] == "kB", row
        assert c["memory_unit_bytes"] == "1024", c
        assert c["memory_scope"] == "current frontend process only; excludes VM, helpers and deployment", c
        assert c["rss_source"] == rss_source and c["peak_rss_source"] == peak_source, c
        if darwin:
            assert c["libc"] == "Darwin libSystem", c
            assert not any("vmhwm" in k or "vmrss" in k for k in c), c
    peak = rows[1]
    c = peak["conditions"]
    high = int(c["rusage_maxrss_kb" if darwin else "vmhwm_kb"])
    sampled = int(c["max_sampled_resident_size_kb" if darwin else "max_sampled_vmrss_kb"])
    assert peak["value"] == max(high, sampled), peak
    assert int(c["resident_size_kb" if darwin else "vmrss_kb"]) > 0, c
    assert c["phase"] == ("end of run: max(ru_maxrss, highest resident_size sampled)" if darwin
                          else "end of run: max(VmHWM, highest VmRSS sampled)"), c
    for flag, diagnostic in [("--uname-untouched", "bench: uname:"),
                             ("--uname-poisoned", "bench: uname:"),
                             ("--cpus-error", "no positive CPU count"),
                             ("--cpus-zero", "no positive CPU count")]:
        failed = subprocess.run([sys.argv[1], flag], capture_output=True,
                                text=True, timeout=15)
        assert failed.returncode == 1 and failed.stdout == "", failed
        assert diagnostic in failed.stderr, failed.stderr
        assert not any(s in failed.stderr for s in ("Sanitizer", "runtime error:")), failed.stderr
    print("C benchmark memory: RSS/peak units/source/scope and uname/CPU failure-before-output passed")


if __name__ == "__main__":
    main()
