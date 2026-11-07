#!/usr/bin/env python3
"""Run every production C benchmark workload with private fixture credentials."""
from pathlib import Path
import json
import math
import subprocess
import sys
import tempfile


def main():
    binary = Path(sys.argv[1]).resolve(strict=True)
    spec = Path(__file__).resolve().parent.parent / "spec"
    with tempfile.TemporaryDirectory(prefix="sting-c-bench-") as temp:
        env = {"HOME": temp, "XDG_CONFIG_HOME": temp, "XDG_CONFIG_DIRS": temp,
               "XDG_CACHE_HOME": temp, "XDG_DATA_HOME": temp, "XDG_STATE_HOME": temp,
               "PATH": "/usr/bin:/bin", "LC_ALL": "C", "TMPDIR": temp,
               "UBSAN_OPTIONS": "halt_on_error=1", "ASAN_OPTIONS": "halt_on_error=1"}
        result = subprocess.run([str(binary), "--spec", str(spec)], cwd=temp, env=env,
                                capture_output=True, text=True, timeout=600)
        assert result.returncode == 0 and not result.stderr, result.stderr
        rows = [json.loads(line) for line in result.stdout.splitlines()]
        assert [r["name"] for r in rows] == ["rss_idle_kb", "classify_ns", "rss_after_classify_kb",
            "parse_mb_s", "actor_msgs_s", "stream_tokens_s", "rss_after_stream_kb", "rss_peak_kb"], rows
        darwin = sys.platform == "darwin"
        for row in rows:
            assert math.isfinite(row["value"]) and row["value"] > 0, row
            c = row["conditions"]
            assert int(c["cpus"]) > 0 and c["os_arch"], c
            assert c["memory_unit_bytes"] == "1024", c
            assert c["memory_scope"] == "current frontend process only; excludes VM, helpers and deployment", c
            assert c["rss_source"] == ("proc_pidinfo PROC_PIDTASKINFO resident_size" if darwin else "/proc/self/status VmRSS"), c
            if darwin:
                assert c["libc"] == "Darwin libSystem", c
            if row["name"].startswith("rss_"):
                assert row["unit"] == "kB", row
        assert rows[1]["conditions"]["classifications"] == "10000"
        assert int(rows[3]["conditions"]["bytes_parsed"]) >= 50000000
        assert rows[4]["conditions"]["min_duration"] == "1s"
        assert int(rows[5]["conditions"]["output_tokens"].split()[0]) >= 120000
        peak = rows[-1]
        c = peak["conditions"]
        high = int(c["rusage_maxrss_kb" if darwin else "vmhwm_kb"])
        sampled = int(c["max_sampled_resident_size_kb" if darwin else "max_sampled_vmrss_kb"])
        assert peak["value"] == max(high, sampled)
        assert peak["value"] >= max(r["value"] for r in rows if r["name"].startswith("rss_"))
        for args, diagnostic in [(["--only", "unknown"], "unknown measurement"),
                                 (["--unknown"], "usage: sting bench")]:
            failed = subprocess.run([str(binary)] + args, cwd=temp, env=env,
                                    capture_output=True, text=True, timeout=15)
            assert failed.returncode == 2 and not failed.stdout and diagnostic in failed.stderr, failed
    print("C production benchmark: all eight measurements, actual parser/classifier/actors/local model stream and kernel RSS scope passed")


if __name__ == "__main__":
    main()
