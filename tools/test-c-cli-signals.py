#!/usr/bin/env python3
"""Exercise real C ask cancellation and early/ready headless host shutdown.

No credentials or inference: the helper sees only an isolated HOME and fake key.
The request-ready barrier ensures cancellation happens with actor workers live.
"""
import http.server
import json
import os
from pathlib import Path
import signal
import socket
import subprocess
import tempfile
import threading
import time

ROOT = Path(__file__).resolve().parents[1]
BINARY = Path(os.environ.get("STING_CLI_TEST_BINARY", ROOT / "impl/c/bin/sting")).resolve()


def serve_shutdown():
    cases = ((phase, sig) for phase in ("startup", "ready")
             for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP))
    for phase, sig in cases:
        with tempfile.TemporaryDirectory(prefix="sting-signal-", dir=os.environ.get("TMPDIR")) as home:
            Path(home, ".bashrc").write_text(
                'printf "%s\\n" "$$" > "$HOME/shell.pid"\n'
                'if [ -e "$HOME/hold-startup" ]; then read -r fixture_hold; fi\n')
            if phase == "startup":
                Path(home, "hold-startup").touch()
            env = {"HOME": home, "PATH": os.environ["PATH"], "LANG": "C.UTF-8",
                   "XDG_CONFIG_HOME": home, "XDG_CACHE_HOME": home,
                   "XDG_DATA_HOME": home, "XDG_RUNTIME_DIR": home}
            process = subprocess.Popen([str(BINARY), "serve",
                                        "--no-sandbox", "--session", "signals"],
                                       env=env, cwd=home, stdin=subprocess.DEVNULL,
                                       stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                       start_new_session=True)
            try:
                until = time.monotonic() + 10
                sockpath = Path(home, "sting/signals.sock")
                pidpath = Path(home, "shell.pid")
                while not (sockpath.exists() and pidpath.exists() and pidpath.stat().st_size):
                    if process.poll() is not None or time.monotonic() >= until:
                        raise RuntimeError("serve did not reach shell/session readiness")
                    time.sleep(0.01)
                shell_pid = int(pidpath.read_text())
                if phase == "ready":
                    wait_host_ready(sockpath)
                process.send_signal(sig)
                out, err = process.communicate(timeout=10)
                if process.returncode != 0 or sockpath.exists() or b"shell exited during startup" in err:
                    raise RuntimeError(f"serve {phase} {sig.name}: exit={process.returncode}, stdout={out!r}, stderr={err!r}")
                try:
                    os.kill(shell_pid, 0)
                except ProcessLookupError:
                    pass
                else:
                    raise RuntimeError(f"serve {phase} {sig.name}: shell was not reaped")
                print(f"C serve {phase} {sig.name}: clean shutdown, socket removal and shell reaping passed")
            finally:
                if process.poll() is None:
                    os.killpg(process.pid, signal.SIGKILL)
                    process.communicate(timeout=5)


def wait_host_ready(sockpath):
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
        client.settimeout(10)
        client.connect(str(sockpath))
        hello = {"id": "0" * 32, "from": {"actor": "fixture"},
                 "to": {"actor": "session"}, "time": 0, "kind": "hello",
                 "body": {"principal": "human:fixture", "client": "test", "version": "1"}}
        client.sendall(json.dumps(hello).encode() + b"\n")
        with client.makefile("rb") as events:
            # Member publication is queued until host_ready: a socket
            # or bashrc marker alone can still be mid-startup.
            for _ in range(100):
                line = events.readline(1024 * 1024)
                if not line:
                    raise RuntimeError("serve closed before ready session state")
                if json.loads(line)["kind"] == "session.state":
                    break
            else:
                raise RuntimeError("serve did not publish ready session state")


def serve_startup_failure():
    # A startup shell can fail even with status zero: only an explicitly
    # requested shutdown may turn the host_start failure into success.
    for status in (0, 17):
        with tempfile.TemporaryDirectory(prefix="sting-signal-", dir=os.environ.get("TMPDIR")) as home:
            Path(home, ".bashrc").write_text(
                f'printf "%s\\n" "$$" > "$HOME/shell.pid"\nexit {status}\n')
            env = {"HOME": home, "PATH": os.environ["PATH"], "LANG": "C.UTF-8",
                   "XDG_CONFIG_HOME": home, "XDG_CACHE_HOME": home,
                   "XDG_DATA_HOME": home, "XDG_RUNTIME_DIR": home}
            process = subprocess.Popen([str(BINARY), "serve",
                                        "--no-sandbox", "--session", "signals"],
                                       env=env, cwd=home, stdin=subprocess.DEVNULL,
                                       stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                       start_new_session=True)
            try:
                out, err = process.communicate(timeout=10)
                diagnostic = f"shell exited during startup (status {status})".encode()
                if process.returncode != 1 or diagnostic not in err or Path(home, "sting/signals.sock").exists():
                    raise RuntimeError(f"genuine startup failure {status}: exit={process.returncode}, stdout={out!r}, stderr={err!r}")
                shell_pid = int(Path(home, "shell.pid").read_text())
                try:
                    os.kill(shell_pid, 0)
                except ProcessLookupError:
                    pass
                else:
                    raise RuntimeError("failed startup shell was not reaped")
                print(f"C serve genuine startup exit {status}: failure diagnostic, socket removal and shell reaping passed")
            finally:
                if process.poll() is None:
                    os.killpg(process.pid, signal.SIGKILL)
                    process.communicate(timeout=5)


def main():
    for sig in (signal.SIGINT, signal.SIGTERM):
        requested, release = threading.Event(), threading.Event()

        class Provider(http.server.BaseHTTPRequestHandler):
            def do_POST(self):
                self.rfile.read(int(self.headers.get("Content-Length", "0")))
                requested.set()
                release.wait(15)

            def log_message(self, *args):
                pass

        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Provider)
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        scratch = ROOT / ".deps"
        scratch.mkdir(exist_ok=True)
        try:
            with tempfile.TemporaryDirectory(prefix="cli-signals-", dir=scratch) as home:
                env = {"HOME": home, "PATH": os.environ["PATH"], "LANG": "C.UTF-8",
                       "XDG_CONFIG_HOME": home, "XDG_CACHE_HOME": home,
                       "XDG_DATA_HOME": home, "STING_ANTHROPIC_API_KEY": "test-key"}
                command = [str(BINARY), "--set",
                           f"providers.anthropic.base_url=http://127.0.0.1:{server.server_port}",
                           "ask", "--model", "anthropic/fake-model", "--no-sandbox",
                           "--no-judge", "--dir", home, "Signal lifecycle fixture"]
                process = subprocess.Popen(command, env=env, stdin=subprocess.DEVNULL,
                                           stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                           start_new_session=True)
                try:
                    if not requested.wait(10):
                        raise RuntimeError("CLI did not reach the private provider")
                    process.send_signal(sig)
                    out, err = process.communicate(timeout=10)
                    if process.returncode != 1 or b"sting ask: cancelling" not in err:
                        raise RuntimeError(f"{sig.name}: exit={process.returncode}, stdout={out!r}, stderr={err!r}")
                    print(f"C ask {sig.name}: worker-active cancellation and clean exit passed")
                finally:
                    if process.poll() is None:
                        os.killpg(process.pid, signal.SIGKILL)
                        process.communicate(timeout=5)
        finally:
            release.set()
            server.shutdown()
            server.server_close()
            worker.join(timeout=5)
    serve_shutdown()
    serve_startup_failure()


if __name__ == "__main__":
    main()
