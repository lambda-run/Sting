#!/usr/bin/env python3
"""Darwin/VZ guest acceptance matrix for `sting sandbox`.

Drives the real Go binary against the production no-NIC guest (vmbroker
reached through sting-vzlaunch's deployment unix-socket bridge). Every case
runs a genuine upload/exec/diff round-trip; the suite skips wholesale —
it never fails — when the socket or binary is absent, so developers and
CI without a running guest get a clean skip.

Run: python3 tools/test-darwin-vz.py
Build the binary first: cd impl/go && CGO_ENABLED=0 go build -o bin/sting ./cmd/sting
Overrides: STING_GO_BINARY, STING_VZ_SOCK
"""
import concurrent.futures
import hashlib
import http.server
import os
from pathlib import Path
import shutil
import signal
import socket
import subprocess
import tempfile
import threading
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]
BINARY = Path(os.environ.get("STING_GO_BINARY", ROOT / "impl/go/bin/sting")).resolve()
TIMEOUT = 180
DEPLOYMENT = Path(os.environ.get(
    "STING_VZ_DEPLOYMENT",
    Path.home() / ".local/share/sting/vmvz/deployment.json"))


def broker_sock():
    """The socket the backend would dial: deployment.json's sock field,
    or the ~/.local/share/sting/vmvz/vz.sock fallback loadDeployment uses
    without one."""
    if "STING_VZ_SOCK" in os.environ:
        return Path(os.environ["STING_VZ_SOCK"])
    try:
        import json
        data = json.loads(DEPLOYMENT.read_text())
        if data.get("sock"):
            return Path(data["sock"])
    except (OSError, ValueError):
        pass
    return Path.home() / ".local/share/sting/vmvz/vz.sock"


def backend_up():
    sock = broker_sock()
    if not sock.exists():
        return False
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as probe:
            probe.settimeout(2)
            probe.connect(str(sock))
        return True
    except OSError:
        return False


def sandbox(project, *argv, apply=False, no_net=False):
    """One `sting sandbox` invocation: create + upload + exec + diff (+apply)."""
    cmd = [str(BINARY), "sandbox", "-dir", str(project)]
    if apply:
        cmd.append("--apply")
    if no_net:
        cmd.append("--no-net")
    cmd += ["--", *argv]
    return subprocess.run(cmd, text=True, capture_output=True, timeout=TIMEOUT)


def fixture(entries):
    """A project dir from {relpath: content | (content, mode)}; returns the Path."""
    root = Path(tempfile.mkdtemp(prefix="sting-vz-accept-"))
    for rel, spec in entries.items():
        content, mode = spec if isinstance(spec, tuple) else (spec, 0o644)
        path = root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content if isinstance(content, bytes) else content.encode())
        path.chmod(mode)
    return root


class VZAcceptance(unittest.TestCase):
    project = None

    @classmethod
    def setUpClass(cls):
        if not BINARY.exists():
            raise unittest.SkipTest(f"sting binary not built: {BINARY}")
        if not backend_up():
            raise unittest.SkipTest(f"VZ guest backend unreachable at {broker_sock()}")

    def tearDown(self):
        if self.project is not None:
            shutil.rmtree(self.project, ignore_errors=True)

    def make(self, entries):
        self.project = fixture(entries)
        return self.project

    def test_upload_exec_diff_roundtrip(self):
        """Multi-file upload, guest exec, change listing; host untouched."""
        proj = self.make({"a.txt": "hello\n", "sub/b.txt": "world\n"})
        r = sandbox(proj, "sh", "-c", "cat a.txt; echo guest-note > note.txt; mkdir sub/deep")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout, "hello\n")
        ops = {"add", "modify", "delete", "opaque"}
        changes = {line.split()[1] for line in r.stderr.splitlines()
                   if line.split() and line.split()[0] in ops}
        # The change list folds the upload baseline: only the guest's own
        # writes list (like the Linux overlay over the host dir); neither
        # unchanged uploads nor the seeded toolchain (bin/, lib/) appear.
        self.assertEqual({"note.txt", "sub/deep"}, changes, r.stderr)
        self.assertFalse({"bin", "bin/busybox", "bin/sh", "lib"} & changes, r.stderr)
        self.assertFalse((proj / "note.txt").exists(), "guest writes must not reach the host without --apply")

    def test_apply_publishes_changes(self):
        """--apply publishes guest writes and edits back byte-exact."""
        proj = self.make({"a.txt": "original\n", "sub/b.txt": "bee\n"})
        r = sandbox(proj, "sh", "-c",
                    "echo edited > a.txt; mkdir out; busybox sort sub/b.txt a.txt > out/sorted.txt",
                    apply=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("applied ", r.stderr)
        self.assertEqual((proj / "a.txt").read_text(), "edited\n")
        self.assertEqual((proj / "out/sorted.txt").read_text(), "bee\nedited\n")

    def test_pipeline_workload(self):
        """A checked-in script runs a real busybox pipeline in the guest."""
        proj = self.make({
            "data/events.log": "boot\nlogin\nlogout\nlogin\nlogin\nboot\n",
            "run.sh": ("busybox sort data/events.log | busybox uniq -c > report.txt\n"
                       "busybox wc -l < data/events.log >> report.txt\n"),
        })
        r = sandbox(proj, "sh", "run.sh", apply=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual((proj / "report.txt").read_text(),
                         "      2 boot\n      3 login\n      1 logout\n6\n")

    def test_http_proxy_networking(self):
        """Net sandbox fetches a host 127.0.0.1 listener via the guest
        CONNECT proxy (injected http_proxy); --no-net cannot."""
        proj = self.make({"index.txt": "marker\n"})
        hits = []

        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                hits.append(self.path)
                body = b"host-body:" + self.path.encode()
                self.send_response(200)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, *args):
                pass

        server = http.server.HTTPServer(("127.0.0.1", 0), Handler)
        port = server.server_address[1]
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            r = sandbox(proj, "sh", "-c",
                        f"echo proxy=$http_proxy; busybox wget -q -T 15 -O - http://127.0.0.1:{port}/probe")
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertIn("proxy=http://127.0.0.1:40002", r.stdout)
            self.assertIn("host-body:/probe", r.stdout)
            self.assertEqual(hits, ["/probe"])

            r = sandbox(proj, "sh", "-c",
                        f"echo proxy=$http_proxy; busybox wget -q -T 5 -O - http://127.0.0.1:{port}/probe || exit 5",
                        no_net=True)
            self.assertEqual(r.returncode, 5, r.stdout + r.stderr)
            self.assertTrue(r.stdout.startswith("proxy=\n"), r.stdout)
            self.assertEqual(hits, ["/probe"], "no-net sandbox reached the host")
        finally:
            server.shutdown()
            server.server_close()

    def test_large_tree_upload(self):
        """~1.5 MB over the 64 KiB stdin lane verified by sha256sum -c."""
        sums = []
        entries = {}
        for i in range(96):
            rel = f"tree/d{i % 8:02d}/f{i:03d}.bin"
            body = "".join(f"{j:08x}:{hashlib.sha256(f'sting-{i}'.encode()).hexdigest()}\n"
                           for j in range(512)).encode()[: 16000 + i % 997]
            entries[rel] = (body, 0o644)
            sums.append(f"{hashlib.sha256(body).hexdigest()}  {rel}\n")
        entries["checksums.txt"] = ("".join(sums), 0o644)
        proj = self.make(entries)
        r = sandbox(proj, "sh", "-c", "busybox sha256sum -c checksums.txt")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout.count(": OK"), 96, r.stdout[-200:])

    def test_stdin_full_duplex(self):
        """600 KiB piped through the guest returns byte-exact — pins the
        full-duplex path: stdin forwards over lane 1 while stdout floods
        back on lane 2, with credit pacing on both ends."""
        proj = self.make({"a.txt": "x\n"})
        payload = "".join(f"{i:08x}-full-duplex-sting\n" for i in range(24000))
        r = subprocess.run([str(BINARY), "sandbox", "-dir", str(proj), "--", "cat"],
                           input=payload, text=True, capture_output=True, timeout=TIMEOUT)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout, payload)

    def test_concurrent_sandboxes(self):
        """Parallel invocations get isolated guest workspaces."""
        projs = [fixture({"who.txt": f"owner-{i}\n"}) for i in range(3)]
        try:
            def drive(i):
                return sandbox(projs[i], "sh", "-c", f"echo guest-{i} > marker.txt; cat who.txt marker.txt")
            with concurrent.futures.ThreadPoolExecutor(3) as pool:
                results = list(pool.map(drive, range(3)))
            for i, r in enumerate(results):
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertEqual(r.stdout, f"owner-{i}\nguest-{i}\n")
                self.assertNotIn("owner-", r.stderr)
        finally:
            for p in projs:
                shutil.rmtree(p, ignore_errors=True)

    def test_error_paths(self):
        """Missing dir, failing exit codes, empty argv and missing programs."""
        proj = self.make({"a.txt": "x\n"})
        r = sandbox(proj / "missing", "sh", "-c", "true")
        self.assertEqual(r.returncode, 1)
        self.assertIn("sting:", r.stderr)

        r = sandbox(proj, "sh", "-c", "exit 42")
        self.assertEqual(r.returncode, 42, r.stderr)

        r = subprocess.run([str(BINARY), "sandbox", "-dir", str(proj), "--"],
                           text=True, capture_output=True, timeout=TIMEOUT)
        self.assertEqual(r.returncode, 2)
        self.assertIn("usage: sting sandbox", r.stderr)

        # A program absent from the guest fails the exec; the wire reports
        # a dispatch error rather than a clean run (never a silent zero).
        r = sandbox(proj, "/no/such/program", "arg")
        self.assertNotEqual(r.returncode, 0)
        self.assertTrue(r.stderr.strip(), "expected a diagnostic")

    def test_signal_forwarding(self):
        """SIGINT to the frontend kills the guest process over the wire
        Signal frame: the reply carries the real Signaled termination —
        128+2 locally — not a conn-close exit, and the guest does not
        run out the sleep."""
        proj = self.make({"a.txt": "x\n"})
        proc = subprocess.Popen(
            [str(BINARY), "sandbox", "-dir", str(proj), "--", "sleep", "30"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            time.sleep(4)  # let the exec reach the guest
            sent = time.monotonic()
            proc.send_signal(signal.SIGINT)
            _, err = proc.communicate(timeout=30)
        finally:
            proc.kill()
        self.assertEqual(proc.returncode, 130, err)
        self.assertLess(time.monotonic() - sent, 20, "guest ran out the sleep after SIGINT")

    def test_serialized_sessions_one_sandbox(self):
        """One run is create -> upload-exec -> exec -> diff -> destroy over
        serialized sessions; sequential guest writes stay ordered."""
        proj = self.make({"log.txt": ""})
        r = sandbox(proj, "sh", "-c",
                    "for i in 0 1 2 3; do echo step-$i >> log.txt; done; cat log.txt",
                    apply=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout, "step-0\nstep-1\nstep-2\nstep-3\n")
        self.assertEqual((proj / "log.txt").read_text(), "step-0\nstep-1\nstep-2\nstep-3\n")


if __name__ == "__main__":
    unittest.main(verbosity=2)
