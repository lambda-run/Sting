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
import uuid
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
RESOURCE_PROFILE = "delegated"  # require one exclusive, finitely bounded deployment slice
DEPLOYMENT_MEMORY_BYTES = 8 << 30
DEPLOYMENT_PIDS = 2048
DEPLOYMENT_CPU_PERCENT = 400
CASE_DEPLOYMENT = None  # set only by the isolated per-case worker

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
    seen, stack = set(), [root]
    while stack:
        pid = stack.pop()
        if pid in seen:
            continue
        seen.add(pid)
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
        self.seen_mono = None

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
            self.seen_mono = time.monotonic()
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


# The legacy cgroup_scope_* columns remain readable by existing reports. New
# records identify their source explicitly: one exclusive deployment ancestor,
# never a sum of scope peaks. Observational runs leave all aggregate fields null.
CGROUP_FIELDS = ("cgroup_scope_memory_current_bytes", "cgroup_scope_memory_peak_bytes",
                 "cgroup_scope_memory_current_peak_observed_bytes", "cgroup_scope_memory_swap_current_bytes",
                 "cgroup_scope_memory_events_oom", "cgroup_scope_memory_events_oom_kill",
                 "cgroup_scope_cpu_usage_usec", "cgroup_leaf_count", "cgroup_leaf_memory_peak_bytes",
                 "cgroup_leaf_cpu_usage_usec_total", "cgroup_leaf_memory_events_oom_kill_total")
DEPLOYMENT_COUNTERS = ("memory_current_bytes", "memory_peak_bytes", "memory_current_peak_observed_bytes",
                       "memory_swap_current_bytes", "memory_swap_peak_bytes",
                       "memory_events_oom", "memory_events_oom_kill", "cpu_usage_usec",
                       "cpu_user_usec", "cpu_system_usec", "cpu_nr_throttled", "cpu_throttled_usec")
CGROUP_ROOT = Path("/sys/fs/cgroup")


def pid_cgroup(pid):
    for line in Path(f"/proc/{pid}/cgroup").read_text().splitlines():
        if line.startswith("0::/"):
            path = line[3:]
            if ".." not in Path(path).parts:
                return path
    raise RuntimeError(f"pid {pid} has no visible cgroup v2 path")


def beneath(path, ancestor):
    return path == ancestor or path.startswith(ancestor + "/")


def partial_accounting(reason):
    return dict.fromkeys(CGROUP_FIELDS) | {
        **{"deployment_" + key: None for key in DEPLOYMENT_COUNTERS},
        "cgroup_scope_count": 0, "cgroup_scope_paths": None, "cgroup_scope_notes": [],
        "cgroup_accounting_kind": "observational-process-only",
        "cgroup_accounting_reason": reason,
        "deployment_cgroup_path": None, "deployment_ancestry_verified": False, "deployment_accounting_complete": False,
        "deployment_limits_verified": False, "deployment_limit_failures": None,
        "deployment_accounting_window": None}


def manager_env():
    """Only manager routing and the proxy's credential-file HOME, never keys."""
    env = {"HOME": os.environ["HOME"], "PATH": "/usr/bin:/bin", "LANG": "C.UTF-8"}
    for name in ("XDG_RUNTIME_DIR", "DBUS_SESSION_BUS_ADDRESS"):
        if os.environ.get(name):
            env[name] = os.environ[name]
    return env


def systemctl(*args, check=True):
    result = subprocess.run(["systemctl", "--user", *args], env=manager_env(),
                            capture_output=True, text=True, timeout=30)
    if check and result.returncode:
        raise RuntimeError("systemd deployment setup failed: " + result.stderr.strip()[:600])
    return result


class CgroupAccountant(threading.Thread):
    """Read one pinned, exclusive slice's hierarchical kernel counters.

    The controller stays outside the slice. The case driver, store work, proxy,
    harness, scorer and every sandbox scope stay inside. Counters are retained
    before the slice is stopped, even when short-lived child scopes disappeared.
    PSS remains a separate sampled process metric.
    """

    def __init__(self, ancestor, expected_limits=None):
        super().__init__(daemon=True)
        self.ancestor = ancestor
        self.directory = CGROUP_ROOT / ancestor.lstrip("/")
        self.stop_ev = threading.Event()
        self.root = None
        self.final, self.notes, self.violations = {}, [], {}
        self.counter_failures = set()
        self.expected_limits = expected_limits or {}
        self.limit_failures = {}
        self.samples = self.peak_current = 0
        self.observed_paths = set()
        self.lock = threading.Lock()

    @staticmethod
    def keyed(path):
        return {key: int(value) for key, value in
                (line.split() for line in path.read_text().splitlines())}

    def sample(self):
        with self.lock:
            for filename, key in (("memory.current", "memory_current_bytes"),
                                  ("memory.peak", "memory_peak_bytes"),
                                  ("memory.swap.current", "memory_swap_current_bytes"),
                                  ("memory.swap.peak", "memory_swap_peak_bytes")):
                try:
                    self.final[key] = int((self.directory / filename).read_text().strip())
                except (OSError, ValueError):
                    self.final.setdefault(key, None)
                    if filename in ("memory.current", "memory.swap.current"):
                        self.counter_failures.add(filename)
                    note = f"{filename} unavailable; no fabricated or child-peak substitute"
                    if note not in self.notes:
                        self.notes.append(note)
            self.peak_current = max(self.peak_current, self.final.get("memory_current_bytes") or 0)
            for filename, keys in (("memory.events", {"oom": "memory_events_oom", "oom_kill": "memory_events_oom_kill"}),
                                   ("cpu.stat", {"usage_usec": "cpu_usage_usec", "user_usec": "cpu_user_usec",
                                                 "system_usec": "cpu_system_usec", "nr_throttled": "cpu_nr_throttled",
                                                 "throttled_usec": "cpu_throttled_usec"})):
                try:
                    values = self.keyed(self.directory / filename)
                    for source, target in keys.items():
                        self.final[target] = values.get(source)
                except (OSError, ValueError):
                    self.counter_failures.add(filename)
                    note = f"{filename} unavailable"
                    if note not in self.notes:
                        self.notes.append(note)
            for filename, expected in self.expected_limits.items():
                try:
                    actual = (self.directory / filename).read_text().strip()
                except OSError as exc:
                    actual = "unreadable: " + str(exc)
                if actual != expected:
                    self.limit_failures[filename] = {"expected": expected, "actual": actual}
            if self.root is not None:
                for pid in set(proc_tree(self.root)):
                    try:
                        path = pid_cgroup(pid)
                    except (FileNotFoundError, ProcessLookupError):  # raced a process exit
                        continue
                    except OSError as exc:
                        self.violations[pid] = "cannot verify cgroup ancestry: " + str(exc)
                        continue
                    except RuntimeError as exc:
                        self.violations[pid] = str(exc)
                        continue
                    self.observed_paths.add(path)
                    if not beneath(path, self.ancestor):
                        self.violations[pid] = path
            self.samples += 1

    def run(self):
        while not self.stop_ev.is_set():
            self.sample()
            self.stop_ev.wait(SAMPLE_S)

    def stop(self):
        self.stop_ev.set()
        self.join(5)
        self.sample()

    def result(self):
        counters = {key: self.final.get(key) for key in DEPLOYMENT_COUNTERS}
        counters["memory_current_peak_observed_bytes"] = self.peak_current
        reason = "process escaped exclusive ancestor: " + repr(self.violations) if self.violations else None
        required = ("memory_current_bytes", "memory_swap_current_bytes", "memory_events_oom",
                    "memory_events_oom_kill", "cpu_usage_usec")
        missing = [key for key in required if counters[key] is None]
        if missing:
            reason = "required deployment counters unavailable: " + ", ".join(missing)
        if reason is None and self.counter_failures:
            reason = "required deployment counters became unreadable: " + ", ".join(sorted(self.counter_failures))
        if reason is None and self.limit_failures:
            reason = "exclusive deployment limits changed or became unreadable: " + repr(self.limit_failures)
        if reason is None and self.root is None:
            reason = "case worker ancestry was not verified"
        legacy = {"cgroup_scope_" + key: counters[key] for key in
                  ("memory_current_bytes", "memory_peak_bytes", "memory_current_peak_observed_bytes",
                   "memory_swap_current_bytes", "memory_events_oom", "memory_events_oom_kill", "cpu_usage_usec")}
        return dict.fromkeys(CGROUP_FIELDS) | legacy | {
            **{"deployment_" + key: value for key, value in counters.items()},
            "cgroup_scope_count": 1, "cgroup_scope_paths": [self.ancestor],
            "cgroup_scope_notes": self.notes, "cgroup_accounting_reason": reason,
            "cgroup_accounting_kind": "exclusive-deployment-ancestor" if reason is None else "incomplete-deployment-ancestor",
            "deployment_cgroup_path": self.ancestor, "deployment_ancestry_verified": not self.violations and self.root is not None,
            "deployment_accounting_complete": reason is None,
            "deployment_limits_verified": bool(self.expected_limits) and not self.limit_failures,
            "deployment_limit_failures": self.limit_failures,
            "deployment_observed_process_cgroups": sorted(self.observed_paths),
            "deployment_escaped_processes": self.violations, "deployment_mem_samples": self.samples,
            "deployment_accounting_window": "exclusive slice creation through final retained sample before slice stop, including preparation and scoring"}


def enforce_cpu_quota(directory, percent):
    """Verify systemd's quota, or enforce it only in this case's owned cgroup."""
    path = directory / "cpu.max"
    quota, period = path.read_text().split()
    if quota != "max" and int(quota) > 0 and int(period) > 0 and int(quota) * 100 == int(period) * percent:
        return int(quota), int(period), "systemd"
    # Older user managers may cache the controller mask from before delegation
    # changed: their unit property says CPUQuota=400%, while cpu.max stays max.
    # Never compensate at an ancestor or write a control file owned by another UID.
    requested_period = 100000
    requested_quota = percent * 1000
    requested = f"{requested_quota} {requested_period}"
    try:
        if directory.stat().st_uid != os.geteuid():
            raise RuntimeError("exclusive deployment cgroup is not owned by this UID")
        fd = os.open(path, os.O_WRONLY | os.O_CLOEXEC | os.O_NOFOLLOW)
        try:
            if os.fstat(fd).st_uid != os.geteuid():
                raise RuntimeError("exclusive deployment cpu.max is not owned by this UID")
            payload = (requested + "\n").encode()
            if os.write(fd, payload) != len(payload):
                raise RuntimeError("short write enforcing exclusive deployment CPU quota")
        finally:
            os.close(fd)
    except OSError as exc:
        raise RuntimeError("systemd did not enforce the CPU quota and this case's owned cpu.max is not writable; "
                           "administrator must provide writable CPU delegation: " + str(exc)) from exc
    if path.read_text().strip() != requested:
        raise RuntimeError("exclusive deployment CPU quota was not enforced in its owned cgroup")
    return requested_quota, requested_period, "owned-cgroupfs"


class Deployment:
    """An active unique slice pins aggregate counters until the controller reads them."""

    def __init__(self):
        self.name = "stingbench" + uuid.uuid4().hex + ".slice"
        self.scope = self.name[:-6] + ".scope"
        self.path = None
        self.accountant = None
        self.limits = None
        self.started = False

    def start(self):
        manager_group = systemctl("show", "--property=ControlGroup", "--value", "--", "-.slice").stdout.strip()
        if not manager_group.startswith("/") or ".." in Path(manager_group).parts:
            raise RuntimeError("cannot identify the systemd user manager's accounting root")
        controllers_file = CGROUP_ROOT / manager_group.lstrip("/") / "cgroup.controllers"
        available = set(controllers_file.read_text().split())
        required = {"cpu", "memory", "pids"}
        missing = required - available
        if missing:
            enable = " ".join("+" + controller for controller in sorted(missing))
            raise RuntimeError(f"required controllers are not delegated to {manager_group}: {', '.join(sorted(missing))}; "
                               f"host administrator must enable {enable} parent-first in affected ancestors' cgroup.subtree_control "
                               f"between {CGROUP_ROOT} and {controllers_file.parent}, preserving other controllers, "
                               f"and ensure host delegation policy permits them; verify {controllers_file} before retrying. "
                               "Active systemd Delegate property changes are version-dependent and may be unsupported.")
        self.started = True
        systemctl("start", self.name)
        systemctl("set-property", "--runtime", self.name, "MemoryAccounting=yes", "CPUAccounting=yes",
                  "TasksAccounting=yes", f"MemoryMax={DEPLOYMENT_MEMORY_BYTES}", "MemorySwapMax=0",
                  f"TasksMax={DEPLOYMENT_PIDS}", f"CPUQuota={DEPLOYMENT_CPU_PERCENT}%")
        self.path = systemctl("show", "--property=ControlGroup", "--value", self.name).stdout.strip()
        if not self.path.startswith("/") or Path(self.path).name != self.name or ".." in Path(self.path).parts:
            raise RuntimeError("systemd returned an invalid dedicated slice cgroup")
        if beneath(pid_cgroup(os.getpid()), self.path):
            raise RuntimeError("deployment controller leaked into its own case slice")
        directory = CGROUP_ROOT / self.path.lstrip("/")
        expected = {"memory.max": DEPLOYMENT_MEMORY_BYTES, "memory.swap.max": 0, "pids.max": DEPLOYMENT_PIDS}
        for filename, value in expected.items():
            if (directory / filename).read_text().strip() != str(value):
                raise RuntimeError(f"exclusive deployment {filename} limit was not enforced")
        quota, period, cpu_source = enforce_cpu_quota(directory, DEPLOYMENT_CPU_PERCENT)
        for filename in ("memory.current", "memory.events", "cpu.stat"):
            (directory / filename).read_text()
        self.limits = {**{filename.replace(".", "_"): value for filename, value in expected.items()},
                       "cpu_quota_usec": quota, "cpu_period_usec": period, "cpu_enforcement_source": cpu_source}
        expected_files = {filename: str(value) for filename, value in expected.items()}
        expected_files["cpu.max"] = f"{quota} {period}"
        self.accountant = CgroupAccountant(self.path, expected_files)
        self.accountant.start()

    def close(self):
        if not self.started:
            return
        if self.accountant is not None:
            self.accountant.stop()
        stopped = systemctl("stop", self.name, check=False)
        if stopped.returncode:
            raise RuntimeError("could not stop exclusive deployment slice: " + stopped.stderr.strip()[:400])
        systemctl("reset-failed", self.scope, self.name, check=False)
        systemctl("revert", self.name, check=False)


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
    if CASE_DEPLOYMENT is not None:
        env["STING_BENCH_SLICE"] = CASE_DEPLOYMENT["slice"]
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


def run_process(cmd, env, cwd, rd, completion_state_line=False):
    """Run a one-shot harness; elapsed times start immediately before Popen."""
    t0 = time.time()
    mono0 = time.monotonic()
    p, pumps = launch(cmd, env, cwd, rd)
    sampler = Sampler(p.pid)
    sampler.start()
    watch = StateLineWatch(rd / "stdout.log") if completion_state_line else None
    if watch:
        watch.start()
    timed_out = False
    try:
        p.wait(TIMEOUT_S)
    except subprocess.TimeoutExpired:
        timed_out = True
    t1 = time.time()
    process_wall = time.monotonic() - mono0
    if watch:
        watch.stop()
    sampler.stop()
    kill_tree(p.pid)
    p.wait()
    for t in pumps:
        t.join(10)
    r = {"t0": t0, "t1": t1, "wall_s": process_wall, "exit_code": p.returncode, "timed_out": timed_out,
         "sampler": sampler, "process_wall_s": process_wall,
         "completion_event_source": "process-exit" if not timed_out else None,
         "completion_event_s": process_wall if not timed_out else None,
         "completion_event_missing_reason": "process timeout" if timed_out else None}
    if watch:
        if watch.seen_at:
            r["completion_event_source"] = "sting-final-state-line"
            r["completion_event_s"] = watch.seen_mono - mono0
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
            if CASE_DEPLOYMENT is None or str(scope.parent) != str(CGROUP_ROOT / CASE_DEPLOYMENT["path"].lstrip("/")):
                raise RuntimeError("native sandbox scope escaped the exclusive deployment slice")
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
                        env, repo, rd, completion_state_line=True)
        r["resource_profile"] = "bounded-deployment" if CASE_DEPLOYMENT is not None else "observational"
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
    if usage.exists():
        r["completion_event_source"] = "usage-file-mtime"
        r["completion_event_s"] = usage.stat().st_mtime - r["t0"]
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
    if out.exists():
        r["completion_event_source"] = "report-file-mtime"
        r["completion_event_s"] = out.stat().st_mtime - r["t0"]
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
        mono0 = time.monotonic()
        p, pumps = launch([str(NAC), "-C", str(repo), "-y", "--no-open", "--port", str(port),
                           "--store-path", str(rd / "nac.db")], env, repo, rd)
        sampler = Sampler(p.pid)
        sampler.start()
        r = {"t0": t0, "sampler": sampler, "self": {}, "timed_out": False, "outcome": "start-failed"}
        final, sse_events, done = {}, [], threading.Event()
        try:
            cold = None
            while time.monotonic() - mono0 < 60 and p.poll() is None:
                try:
                    if http("GET", f"{api}/health", timeout=2)[0] == 200:
                        cold = time.monotonic() - mono0
                        break
                except OSError:
                    pass
                time.sleep(0.02)
            if cold is None:
                raise RuntimeError("nac-web did not become healthy within 60 s")
            r["server_ready_s"] = cold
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
                                final["mono"] = time.monotonic()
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
                r["completion_event_s"] = final["mono"] - mono0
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
        process_wall = time.monotonic() - mono0
        sampler.stop()
        kill_tree(p.pid)
        p.wait()
        for t in pumps:
            t.join(10)
        r["exit_code"] = p.returncode
        r["process_wall_s"] = process_wall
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


def run_case(harness, task, rep, day, attempt, rd):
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
    rec["resource_profile"] = "bounded-deployment" if CASE_DEPLOYMENT is not None else "observational"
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
    if CASE_DEPLOYMENT is not None:
        elapsed = r.get("completion_event_s")
        completion = r["t0"] + (elapsed if elapsed is not None else r["t1"] - r["t0"])
        rec["deployment_completion_s"] = round(completion - CASE_DEPLOYMENT["launch_time"], 3)
        rec["deployment_harness_launch_s"] = round(r["t0"] - CASE_DEPLOYMENT["launch_time"], 3)
    proxy_sampler.stop()
    rec.update(proxy_memory_fields(proxy_sampler))
    (rd / "proxy_requests.json").write_text(json.dumps(reqs))

    smp = r["sampler"]
    accts = usage.get("accounts", [])
    tot = {k: sum(a.get(k, 0) for a in accts) for k in
           ("requests", "errors", "input_tokens", "output_tokens", "cache_read_tokens", "cache_write_tokens")}
    win0 = r.get("run_t0", r["t0"])
    wall = r.get("completion_event_s")
    if wall is None:
        wall = r.get("process_wall_s", r["t1"] - r["t0"])
    starts = [q["start_ns"] for q in reqs]
    model_time = union_seconds([(q["start_ns"], q["end_ns"]) for q in reqs if q.get("end_ns")])
    rec.update({
        "wall_s": round(wall, 3),
        "timing_definition_version": 2,
        "timing_origin": "immediately before harness process launch; wall_s ends at completion event or process deadline",
        "process_wall_s": round(r.get("process_wall_s", r["t1"] - r["t0"]), 3),
        # The cold boundary is identical for one-shot and server harnesses.
        "cold_start_s": round(min(starts) / 1e9 - r["t0"], 3) if starts else None,
        "cold_start_source": "harness-launch-to-first-proxied-request",
        "server_ready_s": round(r["server_ready_s"], 3) if r.get("server_ready_s") is not None else None,
        "completion_event_s": round(r["completion_event_s"], 3) if r.get("completion_event_s") is not None else None,
        "completion_event_source": r.get("completion_event_source"),
        "first_request_s": round(min(starts) / 1e9 - r["t0"], 3) if starts else None,
        "first_request_after_prompt_s": round(min(starts) / 1e9 - win0, 3) if starts else None,
        "prompt_wall_s": round(r["t0"] + wall - win0, 3),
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
    rec.update(partial_accounting("observational mode has no exclusive deployment ancestor; PSS excludes kernel/tmpfs charges and escaped or reparented processes"))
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


def write_json(path, value):
    temporary = path.with_name(path.name + ".tmp")
    with open(temporary, "w", opener=lambda p, flags: os.open(p, flags, 0o600)) as stream:
        json.dump(value, stream, sort_keys=True)
    os.replace(temporary, path)


def case_spec():
    return {"proxy": str(PROXY), "sting_go": str(STING_GO), "sting_c": str(STING_C), "model": MODEL,
            "memory_bytes": DEPLOYMENT_MEMORY_BYTES, "pids": DEPLOYMENT_PIDS,
            "cpu_percent": DEPLOYMENT_CPU_PERCENT}


def isolated_case(spec, rd):
    deployment = Deployment()
    started = time.monotonic()
    process = sampler = None
    rec = {"notes": [], "resource_profile": "bounded-deployment", "resource_verified": False,
           "model": MODEL, "started_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
           "run_dir": str(rd.relative_to(BENCH))}
    for key in ("harness", "task", "rep", "attempt"):
        if key in spec:
            rec[key] = spec[key]
    try:
        deployment.start()
        spec = spec | {"rd": str(rd), "slice": deployment.name, "scope": deployment.scope,
                       "path": deployment.path, "launch_time": time.time()}
        write_json(rd / "case-request.json", spec)
        with open(rd / "deployment.log", "wb") as log:
            process = subprocess.Popen(
                ["systemd-run", "--user", "--scope", "--quiet", "--unit=" + deployment.scope,
                 "--slice=" + deployment.name, "--property=Delegate=yes", "--",
                 sys.executable, str(Path(__file__).resolve()), "_case", str(rd / "case-request.json")],
                env=manager_env(), cwd=ROOT, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT,
                start_new_session=True)
            deadline = time.monotonic() + 30
            ready_path = rd / "case-ready.json"
            while not ready_path.exists():
                if process.poll() is not None or time.monotonic() >= deadline:
                    raise RuntimeError("isolated case worker did not enter its dedicated scope; see deployment.log")
                time.sleep(0.02)
            ready = json.loads(ready_path.read_text())
            expected = deployment.path + "/" + deployment.scope
            if ready["cgroup"] != expected or pid_cgroup(ready["pid"]) != expected:
                raise RuntimeError("case worker is not in its exclusive deployment scope")
            deployment.accountant.root = ready["pid"]
            deployment.accountant.sample()
            if deployment.accountant.result()["cgroup_accounting_reason"] is not None:
                raise RuntimeError("exclusive deployment accounting preflight failed")
            sampler = Sampler(ready["pid"])
            sampler.start()
            write_json(rd / "case-release.json", {"verified": True})
            deadline = time.monotonic() + TIMEOUT_S + 300
            while process.poll() is None:
                if deployment.accountant.violations or deployment.accountant.counter_failures or deployment.accountant.limit_failures:
                    raise RuntimeError("exclusive deployment ancestry, accounting or enforced limits failed")
                if time.monotonic() >= deadline:
                    raise RuntimeError("exclusive deployment case exceeded its finite wall deadline")
                time.sleep(SAMPLE_S)
        response = rd / "case-result.json"
        if not response.exists():
            raise RuntimeError(f"isolated worker exited {process.returncode} without a result; see deployment.log")
        rec.update(json.loads(response.read_text()))
        rec["deployment_worker_exit_code"] = process.returncode
        rec["deployment_controller_pid"] = os.getpid()
        rec["deployment_controller_cgroup"] = pid_cgroup(os.getpid())
        rec["deployment_worker_pid"] = ready["pid"]
        rec["deployment_worker_cgroup"] = ready["cgroup"]
    except Exception as exc:
        rec.update(outcome=f"driver-error: {exc}"[:800], infra_failure=True, resource_failure=True,
                   tests_pass=False, resource_verified=False)
        if process is None:
            rec["requests"] = 0
            rec["no_model_call_reason"] = "deployment setup rejected before any case worker or proxy launch"
    finally:
        if sampler is not None:
            sampler.stop()
            rec.update({"deployment_process_peak_tree_pss_kb": sampler.peak_pss_kb,
                        "deployment_process_peak_tree_procs": sampler.peak_procs,
                        "deployment_process_mem_samples": sampler.samples,
                        "deployment_process_unreadable": sampler.unreadable})
        try:
            deployment.close()
        except (OSError, RuntimeError, subprocess.TimeoutExpired) as exc:
            rec.setdefault("notes", []).append("deployment cleanup failed: " + str(exc))
            rec["resource_failure"] = True
        if process is not None and process.poll() is None:
            kill_tree(process.pid)
            process.wait()
    accounting = deployment.accountant.result() if deployment.accountant is not None else partial_accounting(
        "exclusive deployment setup failed before a cgroup accounting ancestor was available")
    rec.update(accounting)
    rec["resource_profile"] = "bounded-deployment"
    rec["resource_verified"] = bool(deployment.limits and accounting["deployment_ancestry_verified"]
                                    and accounting["deployment_limits_verified"]
                                    and accounting["cgroup_accounting_reason"] is None and not rec.get("resource_failure"))
    rec["deployment_limits"] = deployment.limits
    rec["deployment_slice_unit"] = deployment.name
    rec["deployment_scope_unit"] = deployment.scope
    rec["deployment_timing_origin"] = "controller launch of the isolated case worker, before preparation/proxy/harness"
    rec["cgroup_legacy_fields_source"] = "same exclusive ancestor as deployment_*; leaf statistics intentionally null"
    if accounting["cgroup_scope_notes"]:
        rec.setdefault("notes", []).append("cgroup: " + "; ".join(accounting["cgroup_scope_notes"]))
    rec["deployment_wall_s"] = round(time.monotonic() - started, 3)
    if accounting["cgroup_accounting_reason"] is not None:
        rec["resource_failure"] = True
        rec["infra_failure"] = True
    write_json(rd / "deployment-result.json", rec)
    return rec


def run_one(harness, task, rep, day, attempt=1):
    stamp = datetime.datetime.now(datetime.timezone.utc).strftime("%H%M%S")
    rd = BENCH / "runs" / day / f"{harness}-{task}-r{rep}-{stamp}-{uuid.uuid4().hex[:8]}"
    rd.mkdir(parents=True, mode=0o700)
    if RESOURCE_PROFILE == "delegated":
        return isolated_case(case_spec() | {"kind": "benchmark", "harness": harness, "task": task,
                                            "rep": rep, "day": day, "attempt": attempt}, rd)
    rec = run_case(harness, task, rep, day, attempt, rd)
    rec.update(partial_accounting("observational mode has no exclusive deployment ancestor; process PSS is partial, not deployment RAM"))
    rec["resource_profile"] = "observational"
    rec["resource_verified"] = False
    return rec


def cmd_case(a):
    global PROXY, STING_GO, STING_C, MODEL, CASE_DEPLOYMENT
    spec = json.loads(Path(a.request).read_text())
    PROXY, STING_GO, STING_C = Path(spec["proxy"]), Path(spec["sting_go"]), Path(spec["sting_c"])
    MODEL = spec["model"]
    CASE_DEPLOYMENT = spec
    rd = Path(spec["rd"])
    own_group = pid_cgroup(os.getpid())
    if own_group != spec["path"] + "/" + spec["scope"]:
        raise RuntimeError("case entry rejected: worker is outside dedicated deployment scope")
    write_json(rd / "case-ready.json", {"pid": os.getpid(), "cgroup": own_group})
    deadline = time.monotonic() + 30
    while not (rd / "case-release.json").exists():
        if time.monotonic() >= deadline:
            raise RuntimeError("controller did not verify deployment ancestry")
        time.sleep(0.02)
    try:
        if spec["kind"] == "smoke":
            rec = resource_smoke_case(rd, spec)
        else:
            rec = run_case(spec["harness"], spec["task"], spec["rep"], spec["day"], spec["attempt"], rd)
    except Exception as exc:
        rec = {"outcome": f"driver-error: {exc}"[:800], "infra_failure": True, "resource_failure": True,
               "resource_verified": False, "notes": []}
    write_json(rd / "case-result.json", rec)


def resource_smoke_case(rd, spec):
    """Real native store/sandbox/proxy work; only local accounting HTTP calls."""
    binary = Path(spec["smoke_sting"])
    repo = rd / "repo"
    repo.mkdir()
    # Native project snapshotting/import traverses this real fixture. The parent
    # allocation stays live while two non-overlapping child allocations run.
    fixture_bytes = 8 << 20
    (repo / "store-fixture.bin").write_bytes(b"store fixture\n" * (fixture_bytes // 14))
    fixture_bytes = (repo / "store-fixture.bin").stat().st_size
    parent_bytes = 64 << 20
    parent_allocation = bytearray(parent_bytes)
    for offset in range(0, parent_bytes, 4096):
        parent_allocation[offset] = 1
    env = base_env(rd)
    if spec.get("missing_delegation"):
        env.pop("XDG_RUNTIME_DIR", None)
        env.pop("DBUS_SESSION_BUS_ADDRESS", None)
    try:
        limits = verify_sting_delegation(binary, env, repo, rd)
    except Exception as exc:
        if spec.get("missing_delegation"):
            errors = (rd / "resource-preflight.log").read_text("utf-8", "replace")
            if "per-sandbox memory limits are unavailable" not in errors or "$XDG_RUNTIME_DIR is not set" not in errors:
                raise RuntimeError("negative smoke did not reach the native missing-delegation rejection: " + str(exc)) from exc
            return {"outcome": "missing-delegation-rejected: " + str(exc), "missing_delegation_rejected": True,
                    "infra_failure": True, "resource_failure": True, "requests": 0, "notes": [],
                    "smoke_no_model_calls": True, "no_model_call_reason": "native delegation rejected before proxy launch"}
        raise
    if spec.get("missing_delegation"):
        raise RuntimeError("missing manager routing unexpectedly retained native delegation")
    port = free_port()
    url = f"http://127.0.0.1:{port}"
    rec = {"outcome": "resource-smoke-completed", "infra_failure": False, "resource_failure": False,
           "requests": 0, "notes": [], "resource_preflight_limits": limits,
           "smoke_parent_allocation_bytes": parent_bytes, "smoke_native_store_fixture_bytes": fixture_bytes,
           "smoke_allocation_schedule": "parent held live; two sequential, non-overlapping native sandbox children",
           "smoke_child_allocations_bytes": [32 << 20, 64 << 20],
           "smoke_parent_cgroup": pid_cgroup(os.getpid()), "smoke_child_cgroups": [],
           "smoke_child_cpu_seconds": [], "smoke_no_model_calls": False}
    proxy_t0 = time.monotonic()
    with open(rd / "proxy.log", "wb") as log:
        proxy = subprocess.Popen([str(PROXY), "proxy", "--listen", f"127.0.0.1:{port}"],
                                 env=manager_env(), stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
        proxy_sampler = Sampler(proxy.pid)
        proxy_sampler.start()
        try:
            if not wait_port(port, 10):
                raise RuntimeError("real proxy did not listen during resource smoke")
            rec["smoke_proxy_ready_s"] = time.monotonic() - proxy_t0
            rec["smoke_proxy_cgroup"] = pid_cgroup(proxy.pid)
            if not beneath(rec["smoke_proxy_cgroup"], spec["path"]):
                raise RuntimeError("proxy escaped exclusive deployment slice")
            child_code = (
                "import json,time; from pathlib import Path; "
                "data=bytearray(int(__import__('sys').argv[1])); "
                "data[::4096]=b'x'*len(data[::4096]); "
                "start=time.process_time(); end=time.monotonic()+0.8; n=1\n"
                "while time.monotonic()<end: n=(n*1664525+1013904223)%4294967296\n"
                "time.sleep(0.3)\n"
                "print(json.dumps({'cgroup':Path('/proc/self/cgroup').read_text(),"
                "'cpu_s':time.process_time()-start,'allocation_bytes':len(data)}),flush=True)\n")
            cpu0 = time.process_time()
            until = time.monotonic() + 0.3
            checksum = 1
            while time.monotonic() < until:
                checksum = (checksum * 1664525 + 1013904223) % 4294967296
            rec["smoke_parent_cpu_seconds"] = time.process_time() - cpu0
            for index, size in enumerate(rec["smoke_child_allocations_bytes"]):
                stage = rd / f"child-{index}"
                stage.mkdir()
                result = run_process([str(binary), "--set", "sandbox.root=host", "sandbox", "--dir", str(repo),
                                      "--size", "256M", "--", PY_TESTS, "-c", child_code, str(size)],
                                     env, repo, stage)
                if result["exit_code"] != 0 or result["timed_out"]:
                    raise RuntimeError(f"native allocation sandbox {index} failed; see {stage}")
                child = json.loads((stage / "stdout.log").read_text().strip())
                group = next(line[3:] for line in child["cgroup"].splitlines() if line.startswith("0::/"))
                if not beneath(group, spec["path"]) or "/sting-" not in group or not re.search(r"/a\d+$", group):
                    raise RuntimeError("allocation child escaped routed native delegated scope")
                rec["smoke_child_cgroups"].append(group)
                rec["smoke_child_cpu_seconds"].append(child["cpu_s"])
            usage = json.loads(http("GET", url + "/v1/usage")[1])
            requests = json.loads(http("GET", url + "/v1/requests")[1])["requests"]
            if requests or any(account.get("requests", 0) for account in usage.get("accounts", [])):
                raise RuntimeError("resource smoke unexpectedly made a model request")
            rec["smoke_no_model_calls"] = True
            # Keep the held allocation observably live through the final GET.
            rec["smoke_parent_allocation_checksum"] = sum(parent_allocation[::4096]) + checksum
        finally:
            kill_tree(proxy.pid)
            proxy.wait()
            proxy_sampler.stop()
    rec.update(proxy_memory_fields(proxy_sampler))
    return rec


def positive_int(value):
    number = int(value)
    if number <= 0:
        raise argparse.ArgumentTypeError("must be a positive integer")
    return number


def resource_arguments(parser):
    parser.add_argument("--deployment-memory-bytes", type=positive_int, default=8 << 30,
                        help="finite aggregate RAM cap for the case driver, proxy, harness and all sandboxes")
    parser.add_argument("--deployment-pids", type=positive_int, default=2048)
    parser.add_argument("--deployment-cpu-percent", type=positive_int, default=400,
                        help="finite aggregate CPU quota; 100 is one CPU")


def cmd_resource_smoke(a):
    global PROXY, DEPLOYMENT_MEMORY_BYTES, DEPLOYMENT_PIDS, DEPLOYMENT_CPU_PERCENT
    PROXY = Path(a.proxy).resolve()
    DEPLOYMENT_MEMORY_BYTES, DEPLOYMENT_PIDS, DEPLOYMENT_CPU_PERCENT = (
        a.deployment_memory_bytes, a.deployment_pids, a.deployment_cpu_percent)
    binary = Path(a.sting).resolve()
    for path in (PROXY, binary, Path(PY_TESTS)):
        if not path.is_file():
            sys.exit(f"missing {path}")
    rd = BENCH / "runs" / ("resource-smoke-" + uuid.uuid4().hex)
    rd.mkdir(parents=True, mode=0o700)
    rec = isolated_case(case_spec() | {"kind": "smoke", "smoke_sting": str(binary),
                                      "missing_delegation": a.missing_delegation}, rd)
    if a.out:
        write_json(Path(a.out), rec)
    print(json.dumps(rec, indent=2, sort_keys=True))
    if not rec.get("resource_verified"):
        sys.exit(1)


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
    global PROXY, STING_GO, STING_C, RESOURCE_PROFILE, DEPLOYMENT_MEMORY_BYTES, DEPLOYMENT_PIDS, DEPLOYMENT_CPU_PERCENT
    RESOURCE_PROFILE = a.resource_profile
    DEPLOYMENT_MEMORY_BYTES, DEPLOYMENT_PIDS, DEPLOYMENT_CPU_PERCENT = (
        a.deployment_memory_bytes, a.deployment_pids, a.deployment_cpu_percent)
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
    """Accounted cgroup peak, with an explicitly sampled fallback for old rows.

    The record's cgroup_accounting_kind distinguishes exclusive deployment
    ancestors from historical partial Sting scopes. Neither sums child peaks.
    """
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
               "| peak proxy PSS MiB (median / max) | peak accounted cgroup RAM MiB (median / max) |")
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
    out.append("\nCgroup RAM is labeled by cgroup_accounting_kind: exclusive-deployment-ancestor rows cover "
               "the case driver/store/proxy/harness/scorer and every routed sandbox; historical rows measure "
               "only native scopes. Observational rows are null. Aggregate memory.peak is read once per ancestor, "
               "never summed from independent peaks. PSS is process-only; missing kernel peak is explicitly sampled.\n")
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
    out.append("\nNew records: cold start is harness launch → first proxied request for every harness; "
               "NAC health readiness is separate server_ready_s. Wall/completion share the harness-launch origin; "
               "NAC prompt-only elapsed time is prompt_wall_s. Completion uses final state/SSE/report when available, "
               "otherwise one-shot process exit. Historical rows retain their original timing definitions.\n")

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
                   help="require an exclusive RAM/zero-swap/PID/CPU-bounded deployment slice for every harness "
                        "and native sandbox delegation before model calls (default); observational is process-only")
    resource_arguments(r)
    worker = sub.add_parser("_case", help=argparse.SUPPRESS)
    worker.add_argument("request")
    smoke = sub.add_parser("resource-smoke", help="no-paid real proxy/store/sandbox deployment accounting scenario")
    smoke.add_argument("--sting", required=True, help="native Sting binary whose sandbox/store path to exercise")
    smoke.add_argument("--proxy", required=True, help="native Sting binary serving the real local proxy")
    smoke.add_argument("--missing-delegation", action="store_true",
                       help="remove native manager routing; must fail before any model call (exit 1)")
    smoke.add_argument("--out")
    resource_arguments(smoke)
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
     "footprint": cmd_footprint, "_case": cmd_case, "resource-smoke": cmd_resource_smoke}[a.cmd](a)


if __name__ == "__main__":
    main()
