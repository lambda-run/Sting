#!/usr/bin/env python3
"""Real production C attach on a PTY against a private protocol fixture.

The peer is a deterministic local fixture, not a production host/backend.
No sandbox, model request, credential, or full-application claim is involved.
"""
import argparse
import base64
import fcntl
import json
import os
from pathlib import Path
import select
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import termios
import time

ROOT = Path(__file__).resolve().parents[1]


def envelope(kind, body):
    return json.dumps({"id": "1" * 32, "from": {"actor": "session"},
                       "to": {"actor": "human:fixture"}, "time": 0,
                       "kind": kind, "body": body}).encode() + b"\n"


def check_restored(slave, before):
    after = termios.tcgetattr(slave)
    if sys.platform == "darwin" and (after[3] ^ before[3]) == termios.PENDIN:
        # XNU tty.c TIOCSETA sets PENDIN when restoring ICANON. FIONREAD
        # calls ttnread/ttypend, reprocessing (not flushing) queued input and
        # clearing that transient bit. Then require exact attribute equality;
        # never mask away mode differences or discard input to pass the test.
        fcntl.ioctl(slave, termios.FIONREAD, struct.pack("i", 0))
        after = termios.tcgetattr(slave)
    assert after == before, f"terminal attributes not restored: {before!r} -> {after!r}"


def pump(process, master, output, marker=None):
    until = time.monotonic() + 8
    start = len(output)
    while time.monotonic() < until:
        if select.select([master], [], [], 0.02)[0]:
            try:
                output.extend(os.read(master, 65536))
            except OSError:
                if process.poll() is None:
                    raise
        if marker is not None and marker in output[start:]:
            return
        if process.poll() is not None:
            if marker is not None:
                raise RuntimeError(f"attach exited before {marker!r}: {bytes(output)!r}")
            return
    raise RuntimeError(f"attach timed out waiting for {marker!r}: {bytes(output)!r}")


def case(binary, mode, fault=None):
    base = ROOT / ".deps"
    base.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="attach-", dir=base) as temporary:
        home = Path(temporary)
        # Relative Unix socket paths avoid sockaddr_un limits in deep checkout
        # and approved temporary paths. Both endpoints use this private cwd.
        oldcwd = Path.cwd()
        listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        master, slave = os.openpty()
        process = peer = stream = None
        readonly = -1
        output = bytearray()
        before = termios.tcgetattr(slave)
        try:
            os.chdir(home)
            (home / "sting").mkdir(mode=0o700)
            listener.bind("sting/fixture.sock")
            listener.listen(1)
            listener.settimeout(8)
            fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
            env = {"HOME": str(home), "PATH": os.environ["PATH"], "TERM": "xterm-256color",
                   "XDG_CONFIG_HOME": str(home), "XDG_CACHE_HOME": str(home),
                   "XDG_DATA_HOME": str(home), "XDG_RUNTIME_DIR": ".", "USER": "fixture"}
            env["UBSAN_OPTIONS"] = "halt_on_error=1"
            if fault:
                env["STING_ATTACH_TEST_FAULT"] = fault
            if mode == "write-error":
                readonly = os.open(os.ttyname(slave), os.O_RDONLY | os.O_NOCTTY)
            process = subprocess.Popen([str(binary), "fixture"], cwd=home, env=env,
                                       stdin=slave, stdout=readonly if readonly >= 0 else slave,
                                       stderr=slave, start_new_session=True)
            peer, _ = listener.accept()
            peer.settimeout(8)
            stream = peer.makefile("rb")
            hello = json.loads(stream.readline(1024 * 1024))
            assert hello["kind"] == "hello" and hello["body"]["principal"] == "human:fixture", hello
            if mode == "refuse":
                peer.sendall(envelope("error", {"code": "fixture_refusal", "message": "fixture refused"}))
                expected = 1
            else:
                peer.sendall(envelope("welcome", {"session": "fixture", "cwd": "/fixture project",
                             "members": [{"principal": "human:fixture", "client": "test"}],
                             "principal": "human:fixture"}))
                if fault or mode == "write-error":
                    pump(process, master, output)
                    assert process.wait(timeout=3) == 1, bytes(output)
                    diagnostic = (b"terminal output:" if mode == "write-error" else
                                  b"signal source failed" if fault == "signal-source" else
                                  b"raw setup failed" if fault == "raw" else b"watch registration failed")
                    assert diagnostic in output, bytes(output)
                    check_restored(slave, before)
                    assert not any(marker in output for marker in
                                   (b"AddressSanitizer", b"runtime error:", b"LeakSanitizer")), bytes(output)
                    label = f"injected {fault}" if fault else "real read-only-terminal write failure"
                    print(f"C attach {label}: diagnostic, terminal/signal/fd cleanup passed")
                    return
                pump(process, master, output, b"attached to fixture")
                raw = termios.tcgetattr(slave)
                assert not raw[3] & (termios.ICANON | termios.ECHO), raw
                fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 37, 101, 0, 0))
                process.send_signal(signal.SIGWINCH)
                pump(process, master, output, b"\x1b[1;36r")
                os.write(master, b"\x03")
                cancel = json.loads(stream.readline(1024 * 1024))
                assert cancel["kind"] == "control" and cancel["body"]["action"] == "cancel", cancel
                if mode == "stalled-detach":
                    # Do not read the PTY while output backs up. Observing bytes
                    # in its kernel queue proves rendering has begun; an old
                    # synchronous writer cannot handle Ctrl-D until we drain it.
                    peer.sendall(envelope("notice", {"text": "before-stall-ready"}))
                    pump(process, master, output, b"before-stall-ready")
                    while select.select([master], [], [], 0)[0]:
                        output.extend(os.read(master, 65536))
                    peer.sendall(envelope("pty.out", {"data": base64.b64encode(b"x" * (128 << 10)).decode()}))
                    deadline = time.monotonic() + 3
                    while not select.select([master], [], [], 0.005)[0]:
                        if time.monotonic() >= deadline or process.poll() is not None:
                            raise RuntimeError(f"attach did not begin queued PTY output (exit={process.poll()})")
                    os.write(master, b"\x04")
                    assert process.wait(timeout=3) == 0, "stalled output prevented clean detach"
                    pump(process, master, output)
                    check_restored(slave, before)
                    assert not any(marker in output for marker in
                                   (b"AddressSanitizer", b"runtime error:", b"LeakSanitizer")), bytes(output)
                    print("C attach stalled output: Ctrl-D stays responsive, bounded teardown and cleanup passed")
                    return
                if mode == "detach":
                    os.write(master, b"\x04")
                elif mode == "quit":
                    peer.sendall(envelope("control", {"action": "quit", "target": ""}))
                else:
                    stream.close()
                    stream = None
                    peer.close()
                    peer = None
                expected = 0
            pump(process, master, output)
            assert process.wait(timeout=3) == expected, bytes(output)
            check_restored(slave, before)
            assert not any(marker in output for marker in
                           (b"AddressSanitizer", b"runtime error:", b"LeakSanitizer")), bytes(output)
            print(f"C attach {mode}: handshake, terminal/signal/fd cleanup" +
                  (", raw mode, resize, cancel passed" if mode != "refuse" else " passed"))
        finally:
            if process is not None and process.poll() is None:
                os.killpg(process.pid, signal.SIGKILL)
                process.wait(timeout=3)
            if stream is not None:
                stream.close()
            if peer is not None:
                peer.close()
            listener.close()
            os.close(master)
            os.close(slave)
            if readonly >= 0:
                os.close(readonly)
            os.chdir(oldcwd)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--faults", action="store_true", help="test only the call-shim fault build")
    args = parser.parse_args()
    binary = args.binary.resolve()
    if args.faults:
        for fault in ("raw", "signal-source", "signal-watch", "stdin-watch"):
            case(binary, "detach", fault=fault)
    else:
        for mode in ("detach", "disconnect", "quit", "refuse", "write-error", "stalled-detach"):
            case(binary, mode)


if __name__ == "__main__":
    main()
