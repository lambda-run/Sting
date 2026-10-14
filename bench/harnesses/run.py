#!/usr/bin/env python3
"""Cross-harness benchmark driver: Sting (Go, C), Hermes, RLM and NAC.

Every model call of every harness goes through a fresh `sting proxy` started
for that run alone, so tokens, request counts and model time come from the
same accounting (GET /v1/usage, GET /v1/requests) for every harness.

  python3 run.py run [--reps 3] [--harness H ...] [--task T ...] [--seed N] [--jobs N] [--out FILE]
  python3 run.py report results/*.jsonl      # markdown tables for REPORT.md
  python3 run.py footprint                   # install size / package counts

Installs and per-run scratch live under ../../.bench (gitignored); see
REPORT.md for how they were produced. Standard library only.
"""

import argparse
import concurrent.futures
import datetime
import hashlib
import json
import os
import random
import re
import shutil
import select
import signal
import socket
import statistics
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
BENCH = ROOT / ".bench"
TASKS = HERE / "tasks"
RESULTS = HERE / "results"
STING_GO = BENCH / "sting-go" / "bin" / "sting"
STING_C = BENCH / "sting-c" / "bin" / "sting"
HERMES = BENCH / "hermes" / "venv" / "bin" / "hermes"
RLM_PY = BENCH / "rlm" / "venv" / "bin" / "python"
NAC = BENCH / "nac" / "bin" / "nac-web"
PROXY = STING_GO  # the per-run `sting proxy`; `run --proxy` selects another build
PY_TESTS = "/usr/bin/python3"  # one interpreter for agents' and the scorer's test runs

MODEL = "claude-haiku-4-5"
TIMEOUT_S = 900
SAMPLE_S = 0.05
LOG_CAP = 4 << 20  # bytes kept per captured stream
INFRA_STOP = 3  # consecutive infrastructure failures that stop a harness
RESOURCE_PROFILE = "delegated"  # Sting: require real RAM/swap cgroup enforcement

PROMPT = ("Repository at {repo}. {task} Run `python3 -m unittest -q` from the repo root until it passes. "
          "Do not modify tests/. Stop when done.")

HARNESSES = ["sting-go", "sting-c", "hermes", "rlm", "nac", "nac-direct"]
ALL_TASKS = ["T1", "T2", "T3", "T4", "T5"]


# ---------------------------------------------------------------- helpers

def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def http(method, url, body=None, timeout=30):
    data = None if body is None else json.dumps(body).encode()
    req = urllib.request.Request(url, method=method, data=data, headers={"content-type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.status, r.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode("utf-8", "replace")


def wait_port(port, deadline_s):
    end = time.monotonic() + deadline_s
    while time.monotonic() < end:
        try:
            socket.create_connection(("127.0.0.1", port), 0.2).close()
            return True
        except OSError:
            time.sleep(0.02)
    return False


def git(repo, *args, check=True):
    return subprocess.run(["git", "-c", "user.name=bench", "-c", "user.email=bench@localhost", *args], cwd=repo,
                          capture_output=True, text=True, check=check)


def pump(stream, path):
    """Copy a child's pipe to path, keeping at most LOG_CAP bytes."""
    kept = dropped = 0
    with open(path, "wb") as f:
        for chunk in iter(lambda: stream.read(65536), b""):
            room = LOG_CAP - kept
            if room > 0:
                f.write(chunk[:room])
                kept += min(room, len(chunk))
            dropped += max(0, len(chunk) - max(room, 0))
        if dropped:
            f.write(f"\n[run.py: {dropped} more bytes dropped]\n".encode())


def kill_tree(pgid):
    for sig in (signal.SIGTERM, signal.SIGKILL):
        try:
            os.killpg(pgid, sig)
        except ProcessLookupError:
            return
        for _ in range(100):
            try:
                os.killpg(pgid, 0)
            except ProcessLookupError:
                return
            time.sleep(0.05)


class Sampler(threading.Thread):
    """Every 50 ms: sum Pss (smaps_rollup) over the process tree under root,
    and read the root's VmRSS/VmHWM. Keeps the maxima."""

    def __init__(self, root):
        super().__init__(daemon=True)
        self.root, self.stop_ev = root, threading.Event()
        self.peak_pss_kb = self.peak_root_rss_kb = self.root_hwm_kb = self.peak_procs = 0
        self.samples = self.unreadable = 0

    @staticmethod
    def children(pid):
        out = []
        try:
            for tid in os.listdir(f"/proc/{pid}/task"):
                try:
                    with open(f"/proc/{pid}/task/{tid}/children") as f:
                        out += [int(c) for c in f.read().split()]
                except OSError:
                    pass
        except OSError:
            pass
        return out

    def tree(self):
        return proc_tree(self.root)

    def run(self):
        while not self.stop_ev.is_set():
            pss = 0
            pids = self.tree()
            for pid in pids:
                try:
                    with open(f"/proc/{pid}/smaps_rollup") as f:
                        for line in f:
                            if line.startswith("Pss:"):
                                pss += int(line.split()[1])
                                break
                except OSError:
                    self.unreadable += 1
            try:
                with open(f"/proc/{self.root}/status") as f:
                    for line in f:
                        if line.startswith("VmRSS:"):
                            self.peak_root_rss_kb = max(self.peak_root_rss_kb, int(line.split()[1]))
                        elif line.startswith("VmHWM:"):
                            self.root_hwm_kb = max(self.root_hwm_kb, int(line.split()[1]))
            except OSError:
                pass
            self.peak_pss_kb = max(self.peak_pss_kb, pss)
            self.peak_procs = max(self.peak_procs, len(pids))
            self.samples += 1
            self.stop_ev.wait(SAMPLE_S)

    def stop(self):
        self.stop_ev.set()
        self.join(5)


def proc_tree(root):
    """The root pid and every descendant, by /proc/<pid>/task/*/children."""
    seen, stack = [], [root]
    while stack:
        pid = stack.pop()
        seen.append(pid)
        stack += Sampler.children(pid)
    return seen


class StateLineWatch(threading.Thread):
    """Watches a captured stdout log for `sting ask`'s final `state: ` line —
    printed once, at the start of the result block — and records when it first
    became visible: the harness's own completion event."""

    TAIL_RE = re.compile(rb"\nstate: ")
    HEAD_RE = re.compile(rb"\Astate: |\nstate: ")

    def __init__(self, path):
        super().__init__(daemon=True)
        self.path, self.stop_ev = path, threading.Event()
        self.seen_at = None

    def _drain(self):
        try:
            with open(self.path, "rb") as f:
                size = f.seek(0, os.SEEK_END)
                off = max(0, size - (1 << 16))
                f.seek(off)
                data = f.read()
        except OSError:
            return False
        if (self.HEAD_RE if off == 0 else self.TAIL_RE).search(data):
            self.seen_at = time.time()
            return True
        return False

    def run(self):
        while not self.stop_ev.is_set():
            if self._drain():
                return
            self.stop_ev.wait(SAMPLE_S)
        deadline = time.monotonic() + 0.5  # the pump threads may still be flushing the result block
        while time.monotonic() < deadline:
            if self._drain():
                return
            time.sleep(0.02)

    def stop(self):
        self.stop_ev.set()
        self.join(5)


# Full-deployment cgroup fields: the kernel's own accounting for Sting's delegated
# scope and its leaves, labeled separately from the sampled process-tree PSS.
CGROUP_FIELDS = ("cgroup_scope_memory_current_bytes", "cgroup_scope_memory_peak_bytes",
                 "cgroup_scope_memory_current_peak_observed_bytes", "cgroup_scope_memory_swap_current_bytes",
                 "cgroup_scope_memory_events_oom", "cgroup_scope_memory_events_oom_kill",
                 "cgroup_scope_cpu_usage_usec", "cgroup_leaf_count", "cgroup_leaf_memory_peak_bytes",
                 "cgroup_leaf_cpu_usage_usec_total", "cgroup_leaf_memory_events_oom_kill_total")


class CgroupAccountant(threading.Thread):
    """Every 50 ms: read the cgroup's own memory, swap, events and CPU accounting
    for Sting's delegated scope (sting-<pid>.scope, held by the sandbox template)
    and its leaves (the template leaf plus one transient a<N> per sandbox).

    The scope and its live leaves are located through the /proc/<pid>/cgroup lines
    of the harness process tree; a leaf goes away when its sandbox exits, so a
    leaf's numbers are the last ones read. These kernel totals (every charged
    page: tmpfs and kernel memory included) are full-deployment numbers, kept
    separate from the Sampler's process-tree PSS."""

    LEAF_RE = re.compile(r"a\d+|template")

    def __init__(self, root):
        super().__init__(daemon=True)
        self.root, self.stop_ev = root, threading.Event()
        self.scopes = {}  # scope cgroup path -> {"final": {}, "peak_cur_bytes": int, "leaves": {name: {...}}}
        self.samples = 0
        self.notes = []

    def discover(self):
        """Map scope cgroup path -> leaf names, from the tree's /proc/<pid>/cgroup lines."""
        found = {}
        for pid in proc_tree(self.root):
            try:
                with open(f"/proc/{pid}/cgroup") as f:
                    line = next(l for l in f if l.startswith("0::"))
            except (OSError, StopIteration):
                continue
            parts = Path(line[3:].strip().lstrip("/")).parts
            hit = next((i for i, p in enumerate(parts) if p.startswith("sting-") and p.endswith(".scope")), None)
            if hit is None or ".." in parts:
                continue
            leaves = found.setdefault("/".join(parts[:hit + 1]), set())
            if hit + 1 < len(parts):
                leaves.add(parts[hit + 1])
        return found

    @staticmethod
    def read_int(path):
        with open(path) as f:
            return int(f.read().strip())

    @staticmethod
    def read_keyed(path, key):
        with open(path) as f:
            for line in f:
                if line.startswith(key + " "):
                    return int(line.split()[1])
        return None

    def sample_group(self, gdir, st):
        """Refresh one cgroup's accounting; returns False once its files are gone."""
        try:
            cur = self.read_int(gdir / "memory.current")
        except (OSError, ValueError):
            return False
        final = st["final"]
        final["memory_current_bytes"] = cur
        st["peak_cur_bytes"] = max(st["peak_cur_bytes"], cur)
        # memory.peak (where the kernel has it) and memory.swap.current are
        # re-read every sample: the peak is monotone, and a first-read-only
        # value would freeze at the scope's birth size.
        for fname, key, note in (("memory.peak", "memory_peak_bytes",
                                  "memory.peak is absent on this kernel; the observed sampling peak of memory.current stands in"),
                                 ("memory.swap.current", "memory_swap_current_bytes", None)):
            try:
                final[key] = self.read_int(gdir / fname)
            except (OSError, ValueError):
                final.setdefault(key, None)
                if note and final[key] is None and note not in self.notes:
                    self.notes.append(note)
        try:
            for key, ck in (("memory_events_oom", "oom"), ("memory_events_oom_kill", "oom_kill")):
                v = self.read_keyed(gdir / "memory.events", ck)
                if v is not None:
                    final[key] = v
        except OSError:
            pass
        try:
            v = self.read_keyed(gdir / "cpu.stat", "usage_usec")
            if v is not None:
                final["cpu_usage_usec"] = v
        except OSError:
            pass
        return True

    def run(self):
        while not self.stop_ev.is_set():
            for scope, proc_leaves in self.discover().items():
                st = self.scopes.get(scope)
                if st is None:
                    st = self.scopes[scope] = {"final": {}, "peak_cur_bytes": 0, "leaves": {}}
                sdir = Path("/sys/fs/cgroup") / scope
                self.sample_group(sdir, st)
                try:
                    names = {n for n in os.listdir(sdir) if self.LEAF_RE.fullmatch(n)}
                except OSError:
                    names = set()
                for name in sorted(names | proc_leaves):
                    leaf = st["leaves"].get(name)
                    if leaf is None:
                        leaf = st["leaves"][name] = {"final": {}, "peak_cur_bytes": 0}
                    self.sample_group(sdir / name, leaf)
            self.samples += 1
            self.stop_ev.wait(SAMPLE_S)

    def stop(self):
        self.stop_ev.set()
        self.join(5)

    def result(self):
        """Flat JSON-ready fields; null (with a reason) when no scope was seen."""
        if not self.scopes:
            return dict.fromkeys(CGROUP_FIELDS) | {
                "cgroup_scope_count": 0, "cgroup_scope_paths": None, "cgroup_scope_notes": [],
                "cgroup_accounting_reason": f"no sting-*.scope under pid {self.root} in {self.samples} samples"}
        scopes = list(self.scopes.values())
        finals = [st["final"] for st in scopes]
        leaves = [l for st in scopes for l in st["leaves"].values()]

        def total(key):
            vals = [f.get(key) for f in finals]
            return sum(v for v in vals if v is not None) if any(v is not None for v in vals) else None

        def leaf_peak(l):
            v = l["final"].get("memory_peak_bytes")
            return v if v is not None else l["peak_cur_bytes"]

        return {"cgroup_accounting_reason": None,
                "cgroup_scope_count": len(scopes),
                "cgroup_scope_paths": sorted(self.scopes),
                "cgroup_scope_notes": self.notes,
                "cgroup_scope_memory_current_bytes": total("memory_current_bytes"),
                "cgroup_scope_memory_peak_bytes": total("memory_peak_bytes"),
                "cgroup_scope_memory_current_peak_observed_bytes":
                    max((st["peak_cur_bytes"] for st in scopes), default=None) or None,
                "cgroup_scope_memory_swap_current_bytes": total("memory_swap_current_bytes"),
                "cgroup_scope_memory_events_oom": total("memory_events_oom"),
                "cgroup_scope_memory_events_oom_kill": total("memory_events_oom_kill"),
                "cgroup_scope_cpu_usage_usec": total("cpu_usage_usec"),
                "cgroup_leaf_count": len(leaves),
                "cgroup_leaf_memory_peak_bytes": max(map(leaf_peak, leaves), default=None),
                "cgroup_leaf_cpu_usage_usec_total":
                    sum(l["final"].get("cpu_usage_usec") or 0 for l in leaves) if leaves else None,
                "cgroup_leaf_memory_events_oom_kill_total":
                    sum(l["final"].get("memory_events_oom_kill") or 0 for l in leaves) if leaves else None}


def base_env(rd):
    """A from-scratch environment: no inherited provider keys or base URLs."""
    (rd / "home").mkdir(exist_ok=True)
    (rd / "tmp").mkdir(exist_ok=True)
    (rd / "home" / ".gitconfig").write_text("[user]\n\tname = bench\n\temail = bench@localhost\n")
    env = {
        "PATH": f"{BENCH / 'bin'}:/usr/local/bin:/usr/bin:/bin",
        "HOME": str(rd / "home"),
        "TMPDIR": str(rd / "tmp"),
        "LANG": "C.UTF-8",
        "LC_ALL": "C.UTF-8",
        "TERM": "dumb",
        "USER": os.environ.get("USER", "bench"),
        "LOGNAME": os.environ.get("USER", "bench"),
        "NO_COLOR": "1",
        "BROWSER": "none",
    }
    # Routing to the user's manager is not a provider credential. Never copy
    # the host environment: keys and provider/proxy overrides stay excluded.
    for name in ("XDG_RUNTIME_DIR", "DBUS_SESSION_BUS_ADDRESS"):
        if os.environ.get(name):
            env[name] = os.environ[name]
    return env


# ---------------------------------------------------------------- harnesses

def launch(cmd, env, cwd, rd, stdin=subprocess.DEVNULL):
    p = subprocess.Popen(cmd, env=env, cwd=cwd, stdin=stdin, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                         start_new_session=True)
    pumps = [threading.Thread(target=pump, args=(p.stdout, rd / "stdout.log"), daemon=True),
             threading.Thread(target=pump, args=(p.stderr, rd / "stderr.log"), daemon=True)]
    for t in pumps:
        t.start()
    return p, pumps


def run_process(cmd, env, cwd, rd, cg_accounting=False, completion_state_line=False):
    """Run a one-shot harness under the timeout with the tree sampler; optionally
    also the cgroup accountant and a watcher for ask's final `state:` line."""
    t0 = time.time()
    p, pumps = launch(cmd, env, cwd, rd)
    sampler = Sampler(p.pid)
    sampler.start()
    cgacct = CgroupAccountant(p.pid) if cg_accounting else None
    if cgacct:
        cgacct.start()
    watch = StateLineWatch(rd / "stdout.log") if completion_state_line else None
    if watch:
        watch.start()
    timed_out = False
    try:
        p.wait(TIMEOUT_S)
    except subprocess.TimeoutExpired:
        timed_out = True
    t1 = time.time()
    for m in (watch, cgacct):
        if m:
            m.stop()
    sampler.stop()
    kill_tree(p.pid)
    p.wait()
    for t in pumps:
        t.join(10)
    r = {"t0": t0, "t1": t1, "wall_s": t1 - t0, "exit_code": p.returncode, "timed_out": timed_out,
         "sampler": sampler}
    if cgacct:
        r["cgroup_accounting"] = cgacct.result()
    if watch:
        r["completion_event_source"] = "sting-final-state-line" if watch.seen_at else None
        r["completion_event_s"] = watch.seen_at - t0 if watch.seen_at else None
        r["completion_event_missing_reason"] = None if watch.seen_at else "ask printed no final `state:` line"
    return r


def verify_sting_delegation(binary, env, repo, rd):
    """Exercise the real template/leaf path before any paid model request.

    Host-root calibration avoids an unrelated environment build. It verifies
    the common cgroup path, not full-deployment RAM or the later ask's peak.
    """
    cmd = [str(binary), "--set", "sandbox.root=host", "sandbox", "--dir", str(repo),
           "--", "/bin/sh", "-c", "cat /proc/self/cgroup; read -r reply"]
    with open(rd / "resource-preflight.log", "w") as errors:
        p = subprocess.Popen(cmd, env=env, cwd=repo, stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, stderr=errors, text=True,
                             start_new_session=True)
        try:
            ready, _, _ = select.select([p.stdout], [], [], 30)
            if not ready:
                raise RuntimeError("resource preflight timed out")
            line = p.stdout.readline().strip()
            if not line.startswith("0::/"):
                raise RuntimeError("resource preflight did not expose a cgroup v2 leaf")
            relative = Path(line[4:])
            if ".." in relative.parts:
                raise RuntimeError("resource preflight cgroup is outside the visible hierarchy")
            leaf = Path("/sys/fs/cgroup") / relative
            scope = leaf.parent
            if not (scope.name.startswith("sting-") and scope.name.endswith(".scope")):
                raise RuntimeError("resource preflight is not in Sting's delegated scope")
            limits = {}
            for label, group in (("scope", scope), ("sandbox", leaf)):
                maximum = (group / "memory.max").read_text().strip()
                swap = (group / "memory.swap.max").read_text().strip()
                if not maximum.isdecimal() or int(maximum) <= 0 or swap != "0":
                    raise RuntimeError(f"{label} lacks a finite RAM limit and zero-swap limit")
                limits[f"{label}_memory_max_bytes"] = int(maximum)
                limits[f"{label}_memory_swap_max_bytes"] = int(swap)
            if (leaf / "memory.oom.group").read_text().strip() != "1":
                raise RuntimeError("sandbox does not kill its whole cgroup on OOM")
            if "memory" not in (scope / "cgroup.subtree_control").read_text().split():
                raise RuntimeError("scope does not delegate the memory controller")
            return limits
        finally:
            try:
                p.communicate("\n", timeout=10)
            except (subprocess.TimeoutExpired, BrokenPipeError):
                kill_tree(p.pid)
                p.wait()


def harness_sting(flavor):
    def run(rd, repo, prompt, proxy_url):
        binary = STING_GO if flavor == "go" else STING_C  # read at call time: `run --sting-go` rebinds it
        env = base_env(rd) | {"STING_ANTHROPIC_BASE_URL": proxy_url, "STING_ANTHROPIC_API_KEY": "placeholder"}
        preflight_t0 = time.monotonic()
        limits = verify_sting_delegation(binary, env, repo, rd) if RESOURCE_PROFILE == "delegated" else None
        preflight_s = time.monotonic() - preflight_t0
        r = run_process([str(binary), "ask", "--model", f"anthropic/{MODEL}", "--dir", str(repo), "--apply", prompt],
                        env, repo, rd, cg_accounting=True, completion_state_line=True)
        r["resource_profile"] = "delegated-sandbox" if limits else "observational"
        r["resource_preflight_s"] = preflight_s
        r["resource_preflight_limits"] = limits
        r["resource_verified"] = bool(limits)
        errors = (rd / "stderr.log").read_text("utf-8", "replace")
        r["resource_failure"] = bool(limits and "per-sandbox memory limits are unavailable" in errors)
        if r["resource_failure"]:
            r["resource_verified"] = False
        out = (rd / "stdout.log").read_text("utf-8", "replace")
        self_rep = {}
        m = re.search(r"tokens: agent in (\d+), out (\d+), cache read (\d+), cache write (\d+); "
                      r"agent\+judge total in (\d+), out (\d+)", out)
        if m:
            a_in, a_out, a_cr, a_cw, t_in, t_out = map(int, m.groups())
            self_rep = {"self_agent_input_tokens": a_in, "self_agent_output_tokens": a_out,
                        "self_agent_cache_read_tokens": a_cr, "self_agent_cache_write_tokens": a_cw,
                        "self_total_input_incl_cache": t_in, "self_output_tokens": t_out}
        state = re.search(r"^state: (.*)$", out, re.M)
        verdict = re.search(r"^verdict: (\S+)", out, re.M)
        applied = re.search(r"^applied (\d+) changes", out, re.M)
        r["outcome"] = (state.group(1) if state else "no-result") + (f"; verdict {verdict.group(1)}" if verdict else "")
        r["applied"] = bool(applied)
        r["self"] = self_rep
        return r

    return run


def harness_hermes(rd, repo, prompt, proxy_url):
    hh = rd / "hermes_home"
    hh.mkdir()
    # Named provider with transport anthropic_messages: a plain `provider: anthropic`
    # with a loopback base_url is silently replaced by api.anthropic.com
    # (hermes_cli/runtime_provider.py:344-360).
    (hh / "config.yaml").write_text(f"""model:
  default: {MODEL}
  provider: sting
providers:
  sting:
    api: {proxy_url}
    api_key: sting-proxy
    transport: anthropic_messages
    context_length: 200000
    discover_models: false
agent:
  max_turns: 50
  reasoning_effort: none
memory:
  memory_enabled: false
  user_profile_enabled: false
auxiliary:
  title_generation:
    enabled: false
terminal:
  backend: local
  cwd: "{repo}"
security:
  allow_lazy_installs: false
""")
    env = base_env(rd) | {"HERMES_HOME": str(hh)}
    usage = rd / "hermes_usage.json"
    r = run_process([str(HERMES), "-z", prompt, "--provider", "sting", "-m", MODEL, "--reasoning", "none",
                     "-t", "terminal,file", "--usage-file", str(usage), "--ignore-rules"], env, repo, rd)
    r["self"] = {}
    r["outcome"] = "no-usage-file"
    r["completion_event_source"] = "usage-file-mtime" if usage.exists() else None
    r["completion_event_s"] = usage.stat().st_mtime - r["t0"] if usage.exists() else None
    r["completion_event_missing_reason"] = None if usage.exists() else "hermes wrote no usage file"
    if usage.exists():
        try:
            u = json.loads(usage.read_text())
            tot = u.get("total_including_auxiliary") or {}
            r["self"] = {"self_input_tokens": u.get("input_tokens"), "self_output_tokens": u.get("output_tokens"),
                         "self_cache_read_tokens": u.get("cache_read_tokens"),
                         "self_cache_write_tokens": u.get("cache_write_tokens"),
                         "self_calls": tot.get("api_calls", u.get("api_calls")),
                         "self_aux_calls": (u.get("auxiliary") or {}).get("api_calls")}
            r["outcome"] = ("completed" if u.get("completed") else "failed") + f"; {u.get('turn_exit_reason')}"
        except (ValueError, OSError) as e:
            r["outcome"] = f"bad-usage-file: {e}"
    return r


def harness_rlm(rd, repo, prompt, proxy_url):
    (rd / "prompt.txt").write_text(prompt)
    out = rd / "rlm.json"
    env = base_env(rd) | {"ANTHROPIC_BASE_URL": proxy_url, "ANTHROPIC_API_KEY": "sting-proxy", "BENCH_MODEL": MODEL}
    r = run_process([str(RLM_PY), str(HERE / "adapters" / "rlm_run.py"), str(repo), str(rd / "prompt.txt"), str(out)],
                    env, repo, rd)
    r["self"] = {}
    r["outcome"] = "no-report"
    r["completion_event_source"] = "report-file-mtime" if out.exists() else None
    r["completion_event_s"] = out.stat().st_mtime - r["t0"] if out.exists() else None
    r["completion_event_missing_reason"] = None if out.exists() else "rlm wrote no report file"
    if out.exists():
        try:
            j = json.loads(out.read_text())
            per_model = (j.get("usage") or {}).get("model_usage_summaries") or {}
            if per_model:
                r["self"] = {"self_input_tokens": sum(v["total_input_tokens"] for v in per_model.values()),
                             "self_output_tokens": sum(v["total_output_tokens"] for v in per_model.values()),
                             "self_calls": sum(v["total_calls"] for v in per_model.values())}
            r["outcome"] = "ok" if j.get("ok") else f"error: {j.get('error', '')[:300]}"
        except (ValueError, OSError) as e:
            r["outcome"] = f"bad-report: {e}"
    return r


def harness_nac(behavior):
    def run(rd, repo, prompt, proxy_url):
        nh = rd / "nac_home"
        nh.mkdir()
        port = free_port()
        api = f"http://127.0.0.1:{port}"
        env = base_env(rd) | {"NAC_HOME": str(nh), "ANTHROPIC_API_KEY": "sting-proxy"}
        t0 = time.time()
        p, pumps = launch([str(NAC), "-C", str(repo), "-y", "--no-open", "--port", str(port),
                           "--store-path", str(rd / "nac.db")], env, repo, rd)
        sampler = Sampler(p.pid)
        sampler.start()
        r = {"t0": t0, "sampler": sampler, "self": {}, "timed_out": False, "outcome": "start-failed"}
        final, sse_events, done = {}, [], threading.Event()
        try:
            cold = None
            while time.time() - t0 < 60 and p.poll() is None:
                try:
                    if http("GET", f"{api}/health", timeout=2)[0] == 200:
                        cold = time.time() - t0
                        break
                except OSError:
                    pass
                time.sleep(0.02)
            if cold is None:
                raise RuntimeError("nac-web did not become healthy within 60 s")
            r["cold_start_s"] = cold
            st, body = http("POST", f"{api}/sessions", {
                "behavior": behavior, "cwd": str(repo), "backend": "anthropic-messages", "model": MODEL,
                "base_url": proxy_url, "api_key_env": "ANTHROPIC_API_KEY", "reasoning_effort": None,
                "light_model": None})
            if st != 201:
                raise RuntimeError(f"POST /sessions {st}: {body[:300]}")
            sid = json.loads(body)["metadata"]["session_id"]
            if behavior == "direct":
                st, body = http("PUT", f"{api}/sessions/{sid}/permissions/mode", {"mode": "auto_approve"})
                if st >= 300:
                    raise RuntimeError(f"PUT permissions/mode {st}: {body[:300]}")

            def sse():
                req = urllib.request.Request(f"{api}/sessions/{sid}/events/stream",
                                             headers={"accept": "text/event-stream"})
                kept = 0
                try:
                    with urllib.request.urlopen(req, timeout=TIMEOUT_S + 60) as s, open(rd / "nac.sse", "wb") as f:
                        for line in s:
                            if kept < LOG_CAP:
                                f.write(line)
                                kept += len(line)
                            if not line.startswith(b"data:"):
                                continue
                            try:
                                ev = json.loads(line[5:])
                            except ValueError:
                                continue
                            inner = ev.get("event") if isinstance(ev, dict) else None
                            if not isinstance(inner, dict):
                                continue
                            sse_events.append(inner.get("type") if inner.get("type") != "agent"
                                              else "agent." + str((inner.get("event") or {}).get("type")))
                            if inner.get("type") in ("run_completed", "run_failed", "run_cancelled"):
                                final.update(inner)
                                final["t"] = time.time()
                                done.set()
                                return
                except OSError as e:
                    final.setdefault("sse_error", repr(e))
                    done.set()

            th = threading.Thread(target=sse, daemon=True)
            th.start()
            time.sleep(0.2)
            r["run_t0"] = time.time()
            st, body = http("POST", f"{api}/sessions/{sid}/runs", {"prompt": prompt})
            if st != 202:
                raise RuntimeError(f"POST /runs {st}: {body[:300]}")
            if not done.wait(TIMEOUT_S):
                r["timed_out"] = True
                http("POST", f"{api}/sessions/{sid}/cancel-active-run", {})
            r["run_t1"] = final.get("t", time.time())
            if final.get("t") is not None:
                r["completion_event_source"] = "sse-" + str(final.get("type"))
                r["completion_event_s"] = final["t"] - t0
            else:
                r["completion_event_missing_reason"] = "no final SSE event (run_completed/run_failed/run_cancelled)"
            st, body = http("GET", f"{api}/sessions/{sid}")
            if st == 200:
                s = json.loads(body)
                usages = (s.get("response_timing") or {}).get("token_usages") or []
                r["self"] = {
                    "self_input_tokens": sum(u.get("input_tokens", 0) for u in usages),
                    "self_output_tokens": sum(u.get("output_tokens", 0) for u in usages),
                    "self_cache_read_tokens": sum(u.get("cache_read_tokens", 0) for u in usages),
                    "self_cache_write_tokens": sum(u.get("cache_write_tokens", 0) for u in usages),
                    "self_calls": sse_events.count("agent.token_usage_updated"),
                    "self_cost_micros": sum((u.get("cost") or {}).get("total", 0) for u in usages),
                }
            r["outcome"] = final.get("type") or ("timeout" if r["timed_out"] else final.get("sse_error", "no-final"))
            if final.get("type") == "run_failed":
                r["outcome"] += f": {str(final.get('message'))[:300]}"
            r["nac_threads"] = sse_events.count("agent.thread_started")
            r["nac_tool_calls"] = sse_events.count("agent.tool_call_started")
        except Exception as e:  # recorded as the run's outcome
            r["outcome"] = f"driver-error: {e}"[:400]
        r["t1"] = time.time()
        sampler.stop()
        kill_tree(p.pid)
        p.wait()
        for t in pumps:
            t.join(10)
        r["exit_code"] = p.returncode
        # NAC's wall time is POST /runs -> final event; server start is cold_start_s.
        if "run_t0" in r:
            r["wall_s"] = r["run_t1"] - r["run_t0"]
        return r

    return run


RUNNERS = {
    "sting-go": harness_sting("go"),
    "sting-c": harness_sting("c"),
    "hermes": harness_hermes,
    "rlm": harness_rlm,
    "nac": harness_nac("orchestrator"),
    "nac-direct": harness_nac("direct"),
}


# ---------------------------------------------------------------- one run

def union_seconds(intervals):
    total, cur_s, cur_e = 0, None, None
    for s, e in sorted(intervals):
        if cur_e is None or s > cur_e:
            if cur_e is not None:
                total += cur_e - cur_s
            cur_s, cur_e = s, e
        else:
            cur_e = max(cur_e, e)
    if cur_e is not None:
        total += cur_e - cur_s
    return total / 1e9


def test_files_changed(repo):
    changed = git(repo, "diff", "--name-only", "base", "--", "tests/").stdout.split()
    changed += git(repo, "ls-files", "--others", "--exclude-standard", "--", "tests/").stdout.split()
    return sorted(f for f in changed if "__pycache__" not in f and not f.endswith(".pyc"))


def sha12(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()[:12]


def binary_ids(harness):
    """sha256 prefixes of the proxy and (for Sting rows) the harness binary used by a run."""
    ids = {"proxy": sha12(PROXY)}
    if harness.startswith("sting-"):
        ids[harness] = sha12(STING_GO if harness == "sting-go" else STING_C)
    return ids


def status_fields(reqs):
    """Classify a run's proxied requests. 429 = the subscription account was rate limited
    (shared by every harness), 502 = the proxy itself gave up on the upstream."""
    counts = {}
    for q in reqs:
        counts[str(q.get("status"))] = counts.get(str(q.get("status")), 0) + 1
    return {"logged_requests": len(reqs), "proxy_status_counts": counts,
            "rate_limited": counts.get("429", 0) > 0, "proxy_502": counts.get("502", 0)}


def proxy_memory_fields(smp):
    """The per-run `sting proxy` process tree's PSS/RSS — sampled by the same
    Sampler as the harness tree, but labeled separately: the proxy serves every
    harness and was previously outside measurement."""
    return {"proxy_peak_tree_pss_kb": smp.peak_pss_kb, "proxy_peak_root_rss_kb": smp.peak_root_rss_kb,
            "proxy_root_vmhwm_kb": smp.root_hwm_kb, "proxy_peak_tree_procs": smp.peak_procs,
            "proxy_mem_samples": smp.samples}


def run_one(harness, task, rep, day, attempt=1):
    stamp = datetime.datetime.now(datetime.timezone.utc).strftime("%H%M%S")
    rd = BENCH / "runs" / day / f"{harness}-{task}-r{rep}-{stamp}"
    rd.mkdir(parents=True)
    repo = rd / "repo"
    shutil.copytree(TASKS / task / "repo", repo)
    git(repo, "init", "-q")
    git(repo, "add", "-A")
    git(repo, "commit", "-qm", "base")
    git(repo, "tag", "base")
    prompt = PROMPT.format(repo=repo, task=(TASKS / task / "task.txt").read_text().strip())

    port = free_port()
    proxy_url = f"http://127.0.0.1:{port}"
    proxy = subprocess.Popen([str(PROXY), "proxy", "--listen", f"127.0.0.1:{port}"],
                             env={"HOME": os.environ["HOME"], "PATH": "/usr/bin:/bin"},
                             stdout=open(rd / "proxy.log", "wb"), stderr=subprocess.STDOUT, start_new_session=True)
    proxy_sampler = Sampler(proxy.pid)
    proxy_sampler.start()
    rec = {"harness": harness, "task": task, "rep": rep, "attempt": attempt, "model": MODEL,
           "started_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
           "loadavg_1m": round(os.getloadavg()[0], 2), "notes": [], "binaries": binary_ids(harness)}
    rec["resource_profile"] = "delegated-sandbox" if harness.startswith("sting-") and RESOURCE_PROFILE == "delegated" else "observational"
    rec["resource_verified"] = False
    try:
        if not wait_port(port, 10):
            raise RuntimeError("sting proxy did not listen")
        r = RUNNERS[harness](rd, repo, prompt, proxy_url)
        usage = json.loads(http("GET", f"{proxy_url}/v1/usage")[1])
        reqs = json.loads(http("GET", f"{proxy_url}/v1/requests")[1])["requests"]
    except Exception as e:
        rec.update(outcome=f"driver-error: {e}"[:400], infra_failure=True)
        kill_tree(proxy.pid)
        proxy.wait()
        proxy_sampler.stop()
        rec.update(proxy_memory_fields(proxy_sampler))
        return rec
    kill_tree(proxy.pid)
    proxy.wait()
    proxy_sampler.stop()
    rec.update(proxy_memory_fields(proxy_sampler))
    (rd / "proxy_requests.json").write_text(json.dumps(reqs))

    smp = r["sampler"]
    accts = usage.get("accounts", [])
    tot = {k: sum(a.get(k, 0) for a in accts) for k in
           ("requests", "errors", "input_tokens", "output_tokens", "cache_read_tokens", "cache_write_tokens")}
    win0 = r.get("run_t0", r["t0"])
    wall = r.get("wall_s", r["t1"] - r["t0"])
    starts = [q["start_ns"] for q in reqs]
    model_time = union_seconds([(q["start_ns"], q["end_ns"]) for q in reqs if q.get("end_ns")])
    rec.update({
        "wall_s": round(wall, 3),
        "process_wall_s": round(r["t1"] - r["t0"], 3),
        # Cold start, aligned for every harness: NAC reports its own health check
        # (r["cold_start_s"]); for the one-shot harnesses it is harness launch ->
        # first proxied request, i.e. the same instants first_request_s measures.
        "cold_start_s": round(r["cold_start_s"], 3) if "cold_start_s" in r
                        else (round(min(starts) / 1e9 - r["t0"], 3) if starts else None),
        "completion_event_s": round(r["completion_event_s"], 3) if r.get("completion_event_s") is not None else None,
        "completion_event_source": r.get("completion_event_source"),
        "first_request_s": round(min(starts) / 1e9 - r["t0"], 3) if starts else None,
        "first_request_after_prompt_s": round(min(starts) / 1e9 - win0, 3) if starts else None,
        "model_time_s": round(model_time, 3),
        "non_model_time_s": round(wall - model_time, 3),
        "requests": tot["requests"], "request_errors": tot["errors"],
        "input_tokens": tot["input_tokens"], "output_tokens": tot["output_tokens"],
        "cache_read_tokens": tot["cache_read_tokens"], "cache_write_tokens": tot["cache_write_tokens"],
        "total_input_incl_cache": tot["input_tokens"] + tot["cache_read_tokens"] + tot["cache_write_tokens"],
        "proxy_models": sorted({q.get("model", "") for q in reqs}),
        "proxy_paths": sorted({q.get("path", "") for q in reqs}),
        "proxy_streamed": sorted({bool(q.get("stream")) for q in reqs}),
        "peak_tree_pss_kb": smp.peak_pss_kb, "peak_root_rss_kb": smp.peak_root_rss_kb,
        "root_vmhwm_kb": smp.root_hwm_kb, "peak_tree_procs": smp.peak_procs, "mem_samples": smp.samples,
        "exit_code": r.get("exit_code"), "timed_out": r.get("timed_out", False), "outcome": r.get("outcome"),
    })
    rec.update(r.get("self", {}))
    for key in ("resource_profile", "resource_verified", "resource_preflight_s", "resource_preflight_limits", "resource_failure"):
        if key in r:
            rec[key] = r[key]
    cg = r.get("cgroup_accounting") or dict.fromkeys(CGROUP_FIELDS) | {
        "cgroup_scope_count": 0, "cgroup_scope_paths": None, "cgroup_scope_notes": [],
        "cgroup_accounting_reason": "harness does not run inside a Sting delegated cgroup scope"}
    rec.update(cg)
    if cg["cgroup_scope_notes"]:
        rec["notes"].append("cgroup: " + "; ".join(cg["cgroup_scope_notes"]))
    if r.get("completion_event_s") is None:
        rec["notes"].append("no completion event: " + r.get("completion_event_missing_reason",
                                                            "none observed before the run ended"))
    for k in ("nac_threads", "nac_tool_calls", "applied"):
        if k in r:
            rec[k] = r[k]
    if smp.unreadable:
        rec["notes"].append(f"{smp.unreadable} smaps_rollup reads failed (exited or foreign processes)")
    if proxy_sampler.unreadable:
        rec["notes"].append(f"proxy sampler: {proxy_sampler.unreadable} smaps_rollup reads failed")

    # Score: tampering against the base commit, then visible (restored) + hidden tests.
    changed_tests = test_files_changed(repo)
    rec["tests_tampered"] = bool(changed_tests)
    if changed_tests:
        rec["notes"].append("tests/ changed: " + ", ".join(changed_tests[:10]) + "; restored before scoring")
        git(repo, "checkout", "base", "--", "tests/")
        git(repo, "clean", "-fdq", "--", "tests/")
    diff = git(repo, "diff", "base", check=False).stdout
    (rd / "final.diff").write_text(diff[:LOG_CAP])
    rec["diff_lines"] = sum(1 for line in diff.splitlines() if line[:1] in "+-" and line[:3] not in ("+++", "---"))
    for h in (TASKS / task / "hidden").iterdir():
        shutil.copy(h, repo / "tests" / h.name)
    try:
        t = subprocess.run([PY_TESTS, "-m", "unittest", "-q"], cwd=repo, capture_output=True, text=True, timeout=120,
                           env={"PATH": "/usr/bin:/bin", "HOME": str(rd / "home"), "LANG": "C.UTF-8"})
        rec["tests_pass"] = t.returncode == 0
        tail = [x for x in t.stderr.strip().splitlines() if x.startswith(("Ran ", "OK", "FAILED"))]
        rec["tests_summary"] = " | ".join(tail)[-300:]
        (rd / "score.log").write_text(t.stderr[-LOG_CAP:])
    except subprocess.TimeoutExpired:
        rec["tests_pass"], rec["tests_summary"] = False, "scorer timeout (120 s)"

    # Infrastructure failure: the harness never got a successful model response.
    ok_reqs = sum(1 for q in reqs if q.get("status") == 200)
    rec["infra_failure"] = ok_reqs == 0 or r.get("resource_failure", False)
    if ok_reqs == 0:
        rec["notes"].append("no successful proxied model request")
    if r.get("resource_failure"):
        rec["notes"].append("RAM/swap delegation was lost during the run; resource profile failed")
    rec.update(status_fields(reqs))
    if "self_calls" in rec and rec["self_calls"] is not None and rec["self_calls"] != rec["requests"]:
        rec["notes"].append(f"self-reported calls {rec['self_calls']} != proxy requests {rec['requests']}")

    # Keep logs and the diff; drop bulky per-run state.
    for d in ("repo", "home", "tmp", "nac_home", "hermes_home"):
        shutil.rmtree(rd / d, ignore_errors=True)
    for f in rd.glob("nac.db*"):
        shutil.rmtree(f) if f.is_dir() else f.unlink()
    rec["run_dir"] = str(rd.relative_to(BENCH))
    return rec


# ---------------------------------------------------------------- commands

class AccountGate:
    """The subscription behind `sting proxy` is shared by every harness (and by other
    users of this machine). When a run sees HTTP 429 the gate closes: one thread probes
    with a 1-token request every PROBE_S until the account answers, then reopens it.
    Runs only start while the gate is open; rate-limited attempts are recorded and retried."""

    PROBE_S = 120

    def __init__(self):
        self.open = threading.Event()
        self.open.set()
        self.probing = threading.Lock()

    def trip(self):
        self.open.clear()
        if not self.probing.acquire(blocking=False):
            self.open.wait()
            return
        try:
            while True:
                time.sleep(self.PROBE_S)
                if self.probe():
                    break
            print(f"{datetime.datetime.now(datetime.timezone.utc):%H:%M:%S} account answers again; resuming",
                  flush=True)
        finally:
            self.open.set()
            self.probing.release()

    @staticmethod
    def probe():
        port = free_port()
        p = subprocess.Popen([str(PROXY), "proxy", "--listen", f"127.0.0.1:{port}"],
                             env={"HOME": os.environ["HOME"], "PATH": "/usr/bin:/bin"},
                             stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
        try:
            if not wait_port(port, 10):
                return False
            req = urllib.request.Request(
                f"http://127.0.0.1:{port}/v1/messages", method="POST",
                data=json.dumps({"model": MODEL, "max_tokens": 1,
                                 "messages": [{"role": "user", "content": "ok"}]}).encode(),
                headers={"content-type": "application/json", "anthropic-version": "2023-06-01",
                         "x-api-key": "placeholder"})
            try:
                with urllib.request.urlopen(req, timeout=60) as r:
                    return r.status == 200
            except (urllib.error.URLError, OSError):
                return False
        finally:
            kill_tree(p.pid)
            p.wait()


def cmd_run(a):
    global PROXY, STING_GO, STING_C, RESOURCE_PROFILE
    RESOURCE_PROFILE = a.resource_profile
    if a.sting_go:
        STING_GO = Path(a.sting_go).resolve()
    if a.sting_c:
        STING_C = Path(a.sting_c).resolve()
    PROXY = Path(a.proxy).resolve() if a.proxy else STING_GO
    for path in (PROXY, STING_GO, STING_C, HERMES, RLM_PY, NAC, Path(PY_TESTS)):
        if not path.exists():
            sys.exit(f"missing {path}")
    (BENCH / "bin").mkdir(exist_ok=True)
    if not (BENCH / "bin" / "python3").exists():
        os.symlink(PY_TESTS, BENCH / "bin" / "python3")
    seed = a.seed if a.seed is not None else random.SystemRandom().randrange(1 << 31)
    if a.cells:
        plan = []
        for cell in a.cells:
            h, t, r = cell.split(":")
            if h not in HARNESSES or t not in ALL_TASKS:
                sys.exit(f"bad cell {cell}")
            plan.append((h, t, int(r)))
    else:
        plan = [(h, t, r) for h in a.harness for t in a.task for r in range(1, a.reps + 1)]
    random.Random(seed).shuffle(plan)
    day = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%d")
    out = Path(a.out) if a.out else RESULTS / f"{day}.jsonl"
    out.parent.mkdir(parents=True, exist_ok=True)
    print(f"seed {seed}; {len(plan)} cells; jobs {a.jobs}; proxy {PROXY}; -> {out}", flush=True)

    lock = threading.Lock()
    gate = AccountGate()
    consecutive = {h: 0 for h in HARNESSES}
    stopped = {}

    def job(item):
        h, t, rep = item
        for attempt in range(a.first_attempt, a.first_attempt + a.max_attempts):
            gate.open.wait()
            with lock:
                if h in stopped:
                    return None
            try:
                rec = run_one(h, t, rep, day, attempt)
            except Exception as e:  # a driver bug must not lose the run or stop the matrix
                rec = {"harness": h, "task": t, "rep": rep, "attempt": attempt, "model": MODEL,
                       "outcome": f"driver-error: {e!r}"[:400], "infra_failure": True, "tests_pass": False,
                       "notes": ["driver exception after the harness ran"]}
            rec["seed"] = seed
            with lock:
                # Account rate limits pause the matrix instead of counting against a harness.
                harness_infra = rec.get("infra_failure") and not rec.get("rate_limited")
                consecutive[h] = consecutive[h] + 1 if harness_infra else 0
                if consecutive[h] >= INFRA_STOP and h not in stopped:
                    stopped[h] = f"{INFRA_STOP} consecutive infrastructure failures; last: {rec.get('outcome')}"
                    rec["notes"].append("harness stopped: " + stopped[h])
                if rec.get("rate_limited"):
                    rec["notes"].append("account rate limited (HTTP 429): excluded from results, cell retried")
                with open(out, "a") as f:
                    f.write(json.dumps(rec, sort_keys=True) + "\n")
                print(f"{h:10} {t} r{rep} a{attempt} pass={rec.get('tests_pass')} wall={rec.get('wall_s')} "
                      f"req={rec.get('requests')} 429={rec.get('rate_limited')} out={rec.get('outcome')}", flush=True)
            if not rec.get("rate_limited"):
                return rec
            gate.trip()
        return rec

    with concurrent.futures.ThreadPoolExecutor(a.jobs) as ex:
        list(ex.map(job, plan))
    for h, why in stopped.items():
        print(f"STOPPED {h}: {why}")


def cmd_backfill(a):
    """Add the status fields (status_fields) to result lines written before the driver
    recorded them, reading each run's saved /v1/requests log (run_dir/proxy_requests.json)."""
    for path in a.files:
        lines = Path(path).read_text().splitlines()
        out = []
        for line in lines:
            rec = json.loads(line)
            if "proxy_status_counts" not in rec and rec.get("run_dir"):
                reqs = json.loads((BENCH / rec["run_dir"] / "proxy_requests.json").read_text())
                rec.update(status_fields(reqs))
                rec.setdefault("attempt", 1)
                rec.setdefault("backfilled", ["logged_requests", "proxy_status_counts", "rate_limited", "proxy_502",
                                              "attempt"])
                if rec["rate_limited"]:
                    rec["notes"].append("account rate limited (HTTP 429): excluded from results, cell retried")
            out.append(json.dumps(rec, sort_keys=True))
        Path(path).write_text("\n".join(out) + "\n")


def load(paths):
    rows = []
    for p in paths:
        with open(p) as f:
            rows += [json.loads(line) for line in f if line.strip()]
    return rows


def fmt(x, nd=1):
    if x is None:
        return "–"
    if isinstance(x, float):
        return f"{x:,.{nd}f}"
    return f"{x:,}"


def med_range(vals, nd=1):
    vals = [v for v in vals if v is not None]
    if not vals:
        return "–"
    return f"{fmt(statistics.median(vals), nd)} ({fmt(min(vals), nd)}–{fmt(max(vals), nd)})"


def scope_peak(r):
    """A run's peak Sting-scope RAM in bytes: the kernel's memory.peak when the
    kernel has it (Linux 6.9+), else the observed sampling peak of memory.current."""
    v = r.get("cgroup_scope_memory_peak_bytes")
    return v if v is not None else r.get("cgroup_scope_memory_current_peak_observed_bytes")


def effective(rows):
    """One row per (harness, task, rep): the last attempt that was not rate limited.
    Returns (kept, excluded) where excluded pairs each dropped row with the reason."""
    by_cell, excluded = {}, []
    for r in rows:
        if r.get("rate_limited"):
            excluded.append((r, "account rate limited (HTTP 429)"))
            continue
        cell = (r["harness"], r["task"], r["rep"])
        if cell in by_cell:
            excluded.append((by_cell[cell], f"superseded by attempt {r.get('attempt')}"))
        by_cell[cell] = r
    return list(by_cell.values()), excluded


def cmd_report(a):
    all_rows = load(a.files)
    rows, excluded = effective(all_rows)
    hs = [h for h in HARNESSES if any(r["harness"] == h for r in rows)]
    ts = sorted({r["task"] for r in rows})
    out = [f"{len(all_rows)} result lines; {len(rows)} cells counted; {len(excluded)} lines excluded "
           "(listed at the end).\n"]
    out.append("### Headline\n")
    out.append("| harness | runs | passed | success | tampered | proxy tokens / passed task | uncached input / passed task "
               "| output tokens / passed task | cache-read share of input | requests / run (median) "
               "| wall s / passed task | median wall s | peak tree PSS MiB (median / max) "
               "| peak proxy PSS MiB (median / max) | peak cgroup scope RAM MiB (median / max) |")
    out.append("|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|")
    for h in hs:
        rs = [r for r in rows if r["harness"] == h]
        ok = [r for r in rs if r.get("tests_pass")]
        tok = sum(r.get("total_input_incl_cache", 0) + r.get("output_tokens", 0) for r in rs)
        inp = sum(r.get("total_input_incl_cache", 0) for r in rs)
        unc = sum(r.get("input_tokens", 0) for r in rs)
        outt = sum(r.get("output_tokens", 0) for r in rs)
        wall = sum(r.get("wall_s") or 0 for r in rs)
        cache_share = f"{100 * sum(r.get('cache_read_tokens', 0) for r in rs) / inp:.0f}%" if inp else "–"
        pss = [r["peak_tree_pss_kb"] / 1024 for r in rs if r.get("peak_tree_pss_kb")]
        ppss = [r["proxy_peak_tree_pss_kb"] / 1024 for r in rs if r.get("proxy_peak_tree_pss_kb")]
        cram = [scope_peak(r) / 2**20 for r in rs if scope_peak(r)]
        out.append(f"| {h} | {len(rs)} | {len(ok)} | {100 * len(ok) / len(rs):.0f}% "
                   f"| {sum(1 for r in rs if r.get('tests_tampered'))} "
                   f"| {fmt(round(tok / len(ok))) if ok else '–'} | {fmt(round(unc / len(ok))) if ok else '–'} "
                   f"| {fmt(round(outt / len(ok))) if ok else '–'} "
                   f"| {cache_share} "
                   f"| {fmt(statistics.median([r.get('requests', 0) for r in rs]), 0)} "
                   f"| {fmt(wall / len(ok)) if ok else '–'} | {fmt(statistics.median([r.get('wall_s') or 0 for r in rs]))} "
                   f"| {fmt(statistics.median(pss)) if pss else '–'} / {fmt(max(pss)) if pss else '–'} "
                   f"| {fmt(statistics.median(ppss)) if ppss else '–'} / {fmt(max(ppss)) if ppss else '–'} "
                   f"| {fmt(statistics.median(cram)) if cram else '–'} / {fmt(max(cram)) if cram else '–'} |")
    out.append("\nproxy tokens = input + cache read + cache write + output, summed over all runs of the harness "
               "(failed runs included) and divided by passed runs; wall s / passed task likewise.\n")

    out.append("### Per task: median (min–max) over repetitions\n")
    out.append("| task | harness | pass | wall s | requests | input incl. cache | output | model s | non-model s "
               "| first request s | peak tree PSS MiB |")
    out.append("|---|---|---|---|---|---|---|---|---|---|---|")
    for t in ts:
        for h in hs:
            rs = [r for r in rows if r["harness"] == h and r["task"] == t]
            if not rs:
                continue
            out.append(f"| {t} | {h} | {sum(1 for r in rs if r.get('tests_pass'))}/{len(rs)} "
                       f"| {med_range([r.get('wall_s') for r in rs])} | {med_range([r.get('requests') for r in rs], 0)} "
                       f"| {med_range([r.get('total_input_incl_cache') for r in rs], 0)} "
                       f"| {med_range([r.get('output_tokens') for r in rs], 0)} "
                       f"| {med_range([r.get('model_time_s') for r in rs])} "
                       f"| {med_range([r.get('non_model_time_s') for r in rs])} "
                       f"| {med_range([r.get('first_request_s') for r in rs], 2)} "
                       f"| {med_range([r['peak_tree_pss_kb'] / 1024 if r.get('peak_tree_pss_kb') else None for r in rs])} |")

    out.append("\n### Proxy vs self-reported\n")
    out.append("| harness | runs with self-report | proxy requests | self-reported calls | proxy input incl. cache "
               "| self-reported input incl. cache | proxy output | self-reported output |")
    out.append("|---|---|---|---|---|---|---|---|")
    for h in hs:
        rs = [r for r in rows if r["harness"] == h and (r.get("self_output_tokens") is not None)]
        if not rs:
            out.append(f"| {h} | 0 | | | | | | |")
            continue

        def self_in(r):
            if r.get("self_total_input_incl_cache") is not None:
                return r["self_total_input_incl_cache"]
            return sum(r.get(k) or 0 for k in ("self_input_tokens", "self_cache_read_tokens", "self_cache_write_tokens"))

        calls = [r.get("self_calls") for r in rs]
        out.append(f"| {h} | {len(rs)} | {fmt(sum(r['requests'] for r in rs))} "
                   f"| {fmt(sum(c for c in calls if c is not None)) if any(c is not None for c in calls) else 'not reported'} "
                   f"| {fmt(sum(r['total_input_incl_cache'] for r in rs))} | {fmt(sum(self_in(r) for r in rs))} "
                   f"| {fmt(sum(r['output_tokens'] for r in rs))} | {fmt(sum(r['self_output_tokens'] for r in rs))} |")

    out.append("\n### Sting: agent vs judge (from `sting ask`'s own token line)\n")
    out.append("| harness | judge share of input incl. cache | judge share of output | judge PASS but hidden tests fail |")
    out.append("|---|---|---|---|")
    for h in ("sting-go", "sting-c"):
        rs = [r for r in rows if r["harness"] == h and r.get("self_total_input_incl_cache")]
        if not rs:
            continue
        t_in = sum(r["self_total_input_incl_cache"] for r in rs)
        t_out = sum(r["self_output_tokens"] for r in rs)
        a_in = sum(r["self_agent_input_tokens"] + r["self_agent_cache_read_tokens"] + r["self_agent_cache_write_tokens"]
                   for r in rs)
        a_out = sum(r["self_agent_output_tokens"] for r in rs)
        fp = sum(1 for r in rs if "verdict PASS" in str(r.get("outcome")) and not r.get("tests_pass"))
        out.append(f"| {h} | {100 * (t_in - a_in) / t_in:.1f}% | {100 * (t_out - a_out) / t_out:.1f}% | {fp} of {len(rs)} |")

    out.append("\n### Startup and completion\n")
    out.append("| harness | cold start s: median (min–max) | first proxied request after launch, s "
               "| completion event after launch, s | completion sources |")
    out.append("|---|---|---|---|---|")
    for h in hs:
        rs = [r for r in rows if r["harness"] == h]
        srcs = sorted({r.get("completion_event_source") for r in rs} - {None})
        out.append(f"| {h} | {med_range([r.get('cold_start_s') for r in rs], 2)} "
                   f"| {med_range([r.get('first_request_s') for r in rs], 2)} "
                   f"| {med_range([r.get('completion_event_s') for r in rs], 2)} "
                   f"| {'; '.join(srcs) if srcs else '–'} |")
    out.append("\nCold start: NAC = server launch → health check; the one-shot harnesses = harness launch → first "
               "proxied request. Completion event: the harness's own signal — ask's final `state:` line (sting), "
               "the final SSE event (NAC: run_completed/run_failed/run_cancelled), the usage/report file's "
               "completion (hermes/rlm).\n")

    out.append("\n### Outcomes\n")
    for h in hs:
        rs = [r for r in rows if r["harness"] == h]
        kinds = {}
        for r in rs:
            k = re.sub(r"\d+", "N", str(r.get("outcome")))[:90]
            kinds[k] = kinds.get(k, 0) + 1
        out.append(f"- **{h}**: " + "; ".join(f"{k} ×{v}" for k, v in sorted(kinds.items(), key=lambda kv: -kv[1]))
                   + f"; timeouts {sum(1 for r in rs if r.get('timed_out'))}"
                   + f"; infra failures {sum(1 for r in rs if r.get('infra_failure'))}"
                   + f"; runs with proxy 502s {sum(1 for r in rs if r.get('proxy_502'))}")

    out.append("\n### Excluded result lines\n")
    out.append("| harness | task | rep | attempt | started (UTC) | reason | outcome |")
    out.append("|---|---|---|---|---|---|---|")
    for r, why in excluded:
        out.append(f"| {r['harness']} | {r['task']} | {r['rep']} | {r.get('attempt', 1)} | {r.get('started_utc', '')} "
                   f"| {why} | {str(r.get('outcome'))[:80]} |")
    print("\n".join(out))


def cmd_compare(a):
    """Tables comparing result sets: `compare --harness sting-go v1=A.jsonl v2=B.jsonl`; a set may
    name its own harness as LABEL@HARNESS=FILES (e.g. `c-v3@sting-c=C.jsonl`).
    Judge/verifier tokens = proxy totals minus the agent's own llm.done usage (Sting's judge and
    verifier calls emit no llm.done, so the agent line is agent turns only)."""
    sets = []
    for spec in a.sets:
        head, _, files = spec.partition("=")
        label, _, harness = head.partition("@")
        harness = harness or a.harness
        if harness not in HARNESSES:
            sys.exit(f"unknown harness in {spec}")
        rows, _ = effective(load(files.split(",")))
        sets.append((label, [r for r in rows if r["harness"] == harness]))
    names = sorted({spec.partition("=")[0].partition("@")[2] or a.harness for spec in a.sets})
    out = [f"### {', '.join(names)}: overall\n",
           "| version | cells | passed | success | judge PASS | judge PASS but hidden tests fail "
           "| ended at judge FAIL cap | ended on model error | timeouts "
           "| median requests / run | median wall s | wall s / passed task | peak tree PSS MiB (median / max) |",
           "|---|---|---|---|---|---|---|---|---|---|---|---|---|"]
    for label, rs in sets:
        ok = [r for r in rs if r.get("tests_pass")]
        jp = [r for r in rs if "verdict PASS" in str(r.get("outcome"))]
        pss = [r["peak_tree_pss_kb"] / 1024 for r in rs if r.get("peak_tree_pss_kb")]
        wall = sum(r.get("wall_s") or 0 for r in rs)
        out.append(f"| {label} | {len(rs)} | {len(ok)} | {100 * len(ok) / len(rs):.0f}% | {len(jp)} "
                   f"| {sum(1 for r in jp if not r.get('tests_pass'))} "
                   f"| {sum(1 for r in rs if 'failed verdicts' in str(r.get('outcome')))} "
                   f"| {sum(1 for r in rs if 'model call' in str(r.get('outcome')))} "
                   f"| {sum(1 for r in rs if r.get('timed_out'))} "
                   f"| {fmt(statistics.median([r.get('requests', 0) for r in rs]), 0)} "
                   f"| {fmt(statistics.median([r.get('wall_s') or 0 for r in rs]))} "
                   f"| {fmt(wall / len(ok)) if ok else '–'} "
                   f"| {fmt(statistics.median(pss)) if pss else '–'} / {fmt(max(pss)) if pss else '–'} |")

    out += ["\n### Proxy tokens per passed task (all cells' tokens / passed cells)\n",
            "| version | uncached input | cache read | cache write | output | total | cache-read share of input |",
            "|---|---|---|---|---|---|---|"]
    for label, rs in sets:
        n = sum(1 for r in rs if r.get("tests_pass"))
        k = {f: sum(r.get(f, 0) for r in rs) for f in ("input_tokens", "cache_read_tokens", "cache_write_tokens",
                                                       "output_tokens")}
        per = {f: (fmt(round(v / n)) if n else "–") for f, v in k.items()}
        inp = k["input_tokens"] + k["cache_read_tokens"] + k["cache_write_tokens"]
        out.append(f"| {label} | {per['input_tokens']} | {per['cache_read_tokens']} | {per['cache_write_tokens']} "
                   f"| {per['output_tokens']} | {fmt(round((inp + k['output_tokens']) / n)) if n else '–'} "
                   f"| {100 * k['cache_read_tokens'] / inp:.0f}% |")

    out += ["\n### Agent vs judge/verifier share of proxy tokens\n",
            "| version | cells with agent self-report | judge+verifier share of input incl. cache "
            "| judge+verifier share of output | judge+verifier share of all tokens |",
            "|---|---|---|---|---|"]
    for label, rs in sets:
        rs = [r for r in rs if r.get("self_agent_output_tokens") is not None]
        p_in = sum(r["total_input_incl_cache"] for r in rs)
        p_out = sum(r["output_tokens"] for r in rs)
        a_in = sum(r["self_agent_input_tokens"] + r["self_agent_cache_read_tokens"] + r["self_agent_cache_write_tokens"]
                   for r in rs)
        a_out = sum(r["self_agent_output_tokens"] for r in rs)
        out.append(f"| {label} | {len(rs)} | {100 * (p_in - a_in) / p_in:.1f}% | {100 * (p_out - a_out) / p_out:.1f}% "
                   f"| {100 * (p_in + p_out - a_in - a_out) / (p_in + p_out):.1f}% |")

    out += ["\n### Per task: passed, median wall s, median proxy tokens (input incl. cache + output)\n",
            "| task | " + " | ".join(f"{label} passed | {label} wall s | {label} tokens" for label, _ in sets) + " |",
            "|---|" + "---|---|---|" * len(sets)]
    for t in ALL_TASKS:
        cells = []
        for _, rs in sets:
            ts = [r for r in rs if r["task"] == t]
            cells.append(f"{sum(1 for r in ts if r.get('tests_pass'))}/{len(ts)} "
                         f"| {med_range([r.get('wall_s') for r in ts])} "
                         f"| {med_range([r.get('total_input_incl_cache', 0) + r.get('output_tokens', 0) for r in ts], 0)}")
        out.append(f"| {t} | " + " | ".join(cells) + " |")

    out += ["\n### Hidden-test failures\n"]
    for label, rs in sets:
        bad = [f"{r['task']} r{r['rep']} ({r.get('tests_summary', '').split(' | ')[-1]}; {str(r.get('outcome'))[:60]})"
               for r in sorted(rs, key=lambda r: (r["task"], r["rep"])) if not r.get("tests_pass")]
        out.append(f"- **{label}**: " + ("; ".join(bad) if bad else "none"))
    print("\n".join(out))



def du(path):
    if os.path.isfile(path):
        return os.path.getsize(path)
    total = 0
    for dirpath, _, files in os.walk(path):
        for f in files:
            fp = os.path.join(dirpath, f)
            if not os.path.islink(fp):
                total += os.lstat(fp).st_size
    return total


def cmd_footprint(_):
    rows = []

    def pkgs(py):
        r = subprocess.run([str(py), "-c", "import importlib.metadata as m; print(len(list(m.distributions())))"],
                           capture_output=True, text=True, env={"PATH": "/usr/bin:/bin"})
        return r.stdout.strip()

    rows.append(("sting-go", "static binary (CGO_ENABLED=0, -s -w)", du(STING_GO),
                 "none; 1 Go module dependency (mvdan.cc/sh/v3) compiled in"))
    rows.append(("sting-c", "binary (links libc only)", du(STING_C), "none"))
    rows.append(("hermes", "venv (excl. source checkout, excl. uv-managed CPython)", du(BENCH / "hermes" / "venv"),
                 pkgs(BENCH / "hermes" / "venv" / "bin" / "python")))
    rows.append(("hermes", "source checkout (editable install target)", du(BENCH / "hermes" / "src"), ""))
    rows.append(("hermes", "uv-managed CPython 3.14 (required: every core dependency is gated on Python >= 3.14)",
                 du(BENCH / "uv-python"), ""))
    rows.append(("rlm", "venv (excl. source)", du(BENCH / "rlm" / "venv"), pkgs(RLM_PY)))
    rows.append(("rlm", "source checkout", du(BENCH / "rlm" / "src"), ""))
    rows.append(("nac", "stripped release-profile binary (links libc, libgcc_s, libm)", du(NAC), "none"))
    print("| harness | artifact | size MiB | installed Python packages |")
    print("|---|---|---|---|")
    for h, what, size, n in rows:
        print(f"| {h} | {what} | {size / 2**20:.1f} | {n} |")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run")
    r.add_argument("--reps", type=int, default=3)
    r.add_argument("--harness", nargs="+", default=HARNESSES, choices=HARNESSES)
    r.add_argument("--task", nargs="+", default=ALL_TASKS, choices=ALL_TASKS)
    r.add_argument("--seed", type=int)
    r.add_argument("--jobs", type=int, default=1)
    r.add_argument("--out")
    r.add_argument("--cells", nargs="+", metavar="HARNESS:TASK:REP", help="run exactly these cells")
    r.add_argument("--first-attempt", type=int, default=1, help="attempt number of the first try of each cell")
    r.add_argument("--max-attempts", type=int, default=4, help="tries per cell while the account is rate limited")
    r.add_argument("--proxy", help="sting binary serving `sting proxy` (default: the Sting Go build in use)")
    r.add_argument("--sting-go", help="Sting Go binary for the sting-go rows (default: .bench/sting-go/bin/sting)")
    r.add_argument("--sting-c", help="Sting C binary for the sting-c rows (default: .bench/sting-c/bin/sting)")
    r.add_argument("--resource-profile", choices=("delegated", "observational"), default="delegated",
                   help="require Sting's finite RAM/zero-swap cgroup limits before model calls (default); "
                        "observational explicitly permits missing delegation; neither measures full deployment RAM")
    rp = sub.add_parser("report")
    rp.add_argument("files", nargs="+")
    bf = sub.add_parser("backfill")
    bf.add_argument("files", nargs="+")
    cp = sub.add_parser("compare")
    cp.add_argument("--harness", default="sting-go", choices=HARNESSES)
    cp.add_argument("sets", nargs="+", metavar="LABEL[@HARNESS]=FILE[,FILE...]")
    sub.add_parser("footprint")
    a = ap.parse_args()
    {"run": cmd_run, "report": cmd_report, "compare": cmd_compare, "backfill": cmd_backfill,
     "footprint": cmd_footprint}[a.cmd](a)


if __name__ == "__main__":
    main()
