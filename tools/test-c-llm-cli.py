#!/usr/bin/env python3
"""Exercise production C LLM CLI locally, without host credentials/inference."""
from pathlib import Path
import json
import os
import signal
import socket
import select
import subprocess
import tempfile
import threading
import time


def run(binary, root, mode, sig=None):
    pressure = mode in ("stall", "deadline", "overflow")
    observe_backlog = pressure or mode == "drain"
    closed = mode.startswith("closed-")
    env = {"HOME": str(root), "XDG_CONFIG_HOME": str(root),
           "XDG_CONFIG_DIRS": str(root), "PATH": "/nonexistent", "LC_ALL": "C",
           "OPENAI_API_KEY": "llm-cli-synthetic-access-only",
           "UBSAN_OPTIONS": "halt_on_error=1", "ASAN_OPTIONS": "halt_on_error=1",
           "TSAN_OPTIONS": "halt_on_error=1"}
    listener = socket.socket()
    listener.bind(("127.0.0.1", 0))
    listener.listen(2)
    listener.settimeout(10)
    env["STING_OPENAI_BASE_URL"] = "http://127.0.0.1:%d" % listener.getsockname()[1]
    ready, stop = threading.Event(), threading.Event()
    requests, errors = [], []

    def serve():
        try:
            for _ in range(2 if mode == "repeat" else 1):
                conn, _ = listener.accept()
                with conn:
                    conn.settimeout(10)
                    data = b""
                    while b"\r\n\r\n" not in data:
                        chunk = conn.recv(65536)
                        assert chunk, "client closed before HTTP headers"
                        data += chunk
                    head, body = data.split(b"\r\n\r\n", 1)
                    length = int(next(line.split(b":", 1)[1] for line in head.split(b"\r\n") if line.lower().startswith(b"content-length:")))
                    while len(body) < length:
                        chunk = conn.recv(65536)
                        assert chunk, "client closed before HTTP body"
                        body += chunk
                    requests.append((head, json.loads(body)))
                    ready.set()
                    if sig and not pressure:
                        stop.wait(10)
                        assert conn.recv(1) == b"", "cancelled client kept socket open"
                    else:
                        events = [{"type": "response.output_text.delta", "item_id": "m1", "delta": "fixture-ok"},
                                  {"type": "response.completed", "response": {"model": "fixture", "status": "completed",
                                   "usage": {"input_tokens": 1, "output_tokens": 2}}}]
                        if observe_backlog or mode == "burst":
                            events = [{"type": "response.output_text.delta", "item_id": "m1", "delta": "x" * 8192}] * (512 if mode == "overflow" else 32) + ([] if pressure else events[-1:])
                        body = "".join("event: %s\ndata: %s\n\n" % (e["type"], json.dumps(e)) for e in events).encode()
                        conn.sendall(b"HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nContent-Length: " + str(len(body) + (1 if pressure else 0)).encode() + b"\r\nConnection: close\r\n\r\n" + body)
                        if pressure:
                            stop.wait(10)
                            assert conn.recv(1) == b"", "backpressured client kept upstream open"
        except (BrokenPipeError, ConnectionResetError):
            if not (pressure or closed):
                errors.append("unexpected client disconnect")
        except Exception as error:
            errors.append(error)

    no_request = mode in ("source", "watch", "busy", "invalid")
    if mode in ("source", "watch", "busy"):
        env["STING_LLM_FIXTURE_FAULT"] = mode
    if sig or no_request or pressure or closed:
        env["STING_LLM_FIXTURE_EXPECT_FAIL"] = "1"
    if mode == "repeat":
        env["STING_LLM_FIXTURE_REPEAT"] = "1"
    if mode == "ignore":
        env["STING_LLM_FIXTURE_IGNORE"] = "1"
    if mode == "closed-ignore":
        env["STING_LLM_FIXTURE_IGNORE"] = "1"
    if mode == "closed-default":
        env["STING_LLM_FIXTURE_DEFAULT_PIPE"] = "1"
    if mode == "closed-pending":
        env["STING_LLM_FIXTURE_PENDING_PIPE"] = "1"
    notify_read = notify_write = None
    if observe_backlog:
        notify_read, notify_write = os.pipe()
        env["STING_LLM_FIXTURE_NOTIFY"] = str(notify_write)
    closed_write = None
    if closed:
        reader, closed_write = os.pipe()
        os.close(reader)
    args = [str(binary), "llm", "--model", "bad" if mode == "invalid" else "openai/fixture", "--json", "--rss", "synthetic prompt"]
    thread = None
    if not no_request:
        thread = threading.Thread(target=serve)
        thread.start()
    try:
        with subprocess.Popen(args, env=env, cwd=root, stdout=closed_write if closed else subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True, pass_fds=() if notify_write is None else (notify_write,)) as child:
            if closed_write is not None:
                os.close(closed_write)
                closed_write = None
            if notify_write is not None:
                os.close(notify_write)
                notify_write = None
            try:
                if observe_backlog:
                    assert select.select([notify_read], [], [], 10)[0], "stdout backlog readiness timeout"
                    assert os.read(notify_read, 1) == b"q"
                    started = time.monotonic()
                    if mode == "drain":
                        try:
                            child.wait(timeout=0.15)
                        except subprocess.TimeoutExpired:
                            pass
                        else:
                            raise AssertionError("CLI exited before pending stdout drained")
                if sig:
                    assert ready.wait(10), "request did not become active"
                    child.send_signal(sig)
                    stop.set()
                if pressure:
                    child.wait(timeout=8 if mode == "deadline" else 3)
                    elapsed = time.monotonic() - started
                    if mode == "deadline":
                        assert 4 <= elapsed <= 8, elapsed
                    else:
                        assert elapsed < 3, elapsed
                    stop.set()
                output, error = child.communicate(timeout=15)
                assert child.returncode == 0 and "llm_cli_fixture: clean" in error, (mode, sig, child.returncode, error)
                assert "Sanitizer" not in error and "runtime error:" not in error, error
                if pressure or closed:
                    if mode == "deadline":
                        assert "stdout:" in error and "timed out" in error.lower(), error
                    elif mode == "overflow":
                        assert "stdout:" in error and ("buffer" in error.lower() or "space" in error.lower()), error
                    elif closed:
                        assert "stdout:" in error and "broken pipe" in error.lower(), error
                elif sig:
                    assert '"cancelled"' in output, output
                elif not no_request:
                    if mode in ("burst", "drain"):
                        rows = [json.loads(line) for line in output.splitlines()]
                        assert "".join(row["body"]["text"] for row in rows if row["kind"] == "llm.delta") == "x" * (32 * 8192)
                        assert rows[-1]["kind"] == "llm.done"
                    else:
                        assert "fixture-ok" in output and '"llm.done"' in output, output
                    if os.uname().sysname == "Darwin":
                        assert "resident_size=" in error and "KiB" in error and "self only" in error, error
                else:
                    assert "sting llm:" in error
            finally:
                if child.poll() is None:
                    child.kill()
                    child.wait(timeout=5)
    finally:
        stop.set()
        listener.close()
        for fd in (notify_read, notify_write, closed_write):
            if fd is not None:
                os.close(fd)
        if thread:
            thread.join(timeout=12)
            assert not thread.is_alive(), "fixture server leaked"
    assert not errors, errors
    assert len(requests) == (0 if no_request else 2 if mode == "repeat" else 1), requests
    for head, body in requests:
        assert b"Authorization: Bearer llm-cli-synthetic-access-only" in head
        assert body["model"] == "fixture" and body["stream"] is True


def main():
    import sys
    binary = Path(sys.argv[1]).resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="sting-c-llm-cli-") as temp:
        root = Path(temp)
        for mode in ("repeat", "ignore", "burst", "drain", "source", "watch", "busy", "invalid",
                     "closed-default", "closed-custom", "closed-ignore", "closed-pending", "deadline", "overflow"):
            run(binary, root, mode)
        for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
            run(binary, root, "cancel", sig)
            run(binary, root, "stall", sig)
    print("C LLM CLI: ordered streaming, stalled-output INT/TERM/HUP cancellation, real stall deadline/queue cap, SIGPIPE ownership and cleanup passed")


if __name__ == "__main__":
    main()
