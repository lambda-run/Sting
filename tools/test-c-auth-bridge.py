#!/usr/bin/env python3
"""Actual C public bridge with local WebSocket/PTY peers and private homes."""
from pathlib import Path
import base64
import fcntl
import hashlib
import json
import os
import pty
import select
import signal
import ssl
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time


def exact(conn, n):
    data = b""
    while len(data) < n:
        part = conn.recv(n - len(data))
        if not part:
            raise EOFError("bridge closed")
        data += part
    return data


def frame(conn):
    h = exact(conn, 2)
    assert h[0] & 128 and h[1] & 128
    n = h[1] & 127
    if n == 126:
        n = struct.unpack("!H", exact(conn, 2))[0]
    elif n == 127:
        n = struct.unpack("!Q", exact(conn, 8))[0]
    assert n <= 1024 * 1024
    mask, data = exact(conn, 4), exact(conn, n)
    return h[0] & 15, bytes(b ^ mask[i % 4] for i, b in enumerate(data))


def send(conn, obj, op=1):
    data = json.dumps(obj).encode() if isinstance(obj, dict) else obj
    length = bytes([len(data)]) if len(data) < 126 else b"\x7e" + struct.pack("!H", len(data)) if len(data) <= 65535 else b"\x7f" + struct.pack("!Q", len(data))
    conn.sendall(bytes([128 | op]) + length + data)


def exercise(binary, root, mode, sig=None, defer_accept=False):
    tls = mode.startswith("tls-")
    rejected_tls = mode in ("tls-untrusted", "tls-hostname")
    fault = mode if mode in ("source", "pipe", "fork", "socket", "random", "watch", "raw", "busy", "raw-busy", "child-reaper", "child-nocldwait", "dns", "dns-timeout") else None
    no_request = mode in ("source", "pipe", "fork", "socket", "busy", "raw-busy", "child-reaper", "child-nocldwait", "dns", "dns-timeout")
    stalled = mode in ("stall", "deadline")
    closed = mode.startswith("closed-")
    fatal = mode == "fatal"
    expected = 128 + sig if sig and not fatal else 0 if mode in ("complete", "pty", "file", "tls-complete") else 1
    listener = socket.socket()
    listener.bind(("127.0.0.1", 0)); listener.listen(1); listener.settimeout(12)
    master, slave = pty.openpty()
    original = termios.tcgetattr(slave)
    notify_read, notify_write = os.pipe()
    env = {"HOME": str(root), "XDG_CONFIG_HOME": str(root), "PATH": "/nonexistent", "LC_ALL": "C",
           "STING_AUTH_BRIDGE_URL": "%s://%s:%d/auth/terminal" % ("wss" if tls else "ws", "localhost" if tls and mode != "tls-hostname" else "127.0.0.1", listener.getsockname()[1]),
           "STING_AUTH_BRIDGE_TOKEN": "isolated-native-bridge-capability",
           "STING_AUTH_HELPER": "/must-not-launch-a-helper",
           "STING_BRIDGE_FIXTURE_NOTIFY": str(notify_write), "STING_BRIDGE_FIXTURE_EXPECT": str(expected),
           "UBSAN_OPTIONS": "halt_on_error=1", "ASAN_OPTIONS": "halt_on_error=1", "TSAN_OPTIONS": "halt_on_error=1"}
    if fault:
        env["STING_BRIDGE_FIXTURE_FAULT"] = fault
    if tls and mode != "tls-untrusted":
        env["SSL_CERT_FILE"] = str(root / "server.pem")
    if mode in ("fatal", "closed-default"):
        env["STING_BRIDGE_FIXTURE_DEFAULT"] = "1"
    if mode == "closed-ignore":
        env["STING_BRIDGE_FIXTURE_IGNORE_PIPE"] = "1"
    if mode == "closed-pending":
        env["STING_BRIDGE_FIXTURE_PENDING_PIPE"] = "1"
    started, proceed, accept_allowed = threading.Event(), threading.Event(), threading.Event()
    errors, messages = [], []

    def serve():
        try:
            if defer_accept:
                assert mode == "random" and accept_allowed.wait(12), "deferred accept was not released"
            conn, _ = listener.accept()
            conn.settimeout(12)
            if tls:
                context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
                context.load_cert_chain(str(root / "server.pem"), str(root / "server.key"))
                try:
                    conn = context.wrap_socket(conn, server_side=True)
                except ssl.SSLError:
                    conn.close()
                    assert rejected_tls, mode
                    return
            with conn:
                conn.settimeout(12)
                if rejected_tls:
                    assert conn.recv(1) == b"", "TLS rejection exposed application data"
                    return
                if mode == "random":
                    assert conn.recv(1) == b""
                    return
                head = b""
                while not head.endswith(b"\r\n\r\n"):
                    head += exact(conn, 1)
                    assert len(head) < 32768
                assert head.startswith(b"GET /auth/terminal HTTP/1.1\r\n")
                assert b"Authorization: Bearer isolated-native-bridge-capability\r\n" in head
                key = next(line.split(b":", 1)[1].strip() for line in head.split(b"\r\n") if line.lower().startswith(b"sec-websocket-key:"))
                if mode in ("upgrade", "upgrade-timeout"):
                    started.set()
                    assert conn.recv(1) == b""
                    return
                accept = base64.b64encode(hashlib.sha1(key + b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest())
                conn.sendall(b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + accept + b"\r\n\r\n")
                if mode in ("watch", "raw"):
                    assert conn.recv(1) == b""
                    return
                op, data = frame(conn)
                assert op == 1
                start = json.loads(data)
                assert start["type"] == "start" and start["argv"] == ["providers", "--json"]
                started.set()
                assert proceed.wait(5)
                if stalled:
                    send(conn, {"type": "stdout", "data": base64.b64encode(b"x" * (256 * 1024)).decode()})
                elif not sig:
                    send(conn, b"ping", 9)
                    while True:
                        op, data = frame(conn)
                        if op == 10:
                            assert data == b"ping"
                            break
                        assert mode == "pty" and op == 1
                        messages.append(json.loads(data))
                    if mode == "pty":
                        while len(messages) < 2:
                            op, data = frame(conn); assert op == 1
                            messages.append(json.loads(data))
                        assert any(m["type"] == "stdin" and base64.b64decode(m["data"]) == b"synthetic input\n" for m in messages)
                        assert any(m["type"] == "resize" and m["cols"] == 91 and m["rows"] == 31 for m in messages)
                    send(conn, {"type": "stdout", "data": base64.b64encode(b"x" * (256 * 1024) if mode == "file" else b"fixture-native\n").decode()})
                    if not closed:
                        send(conn, {"type": "exit", "code": 0})
                assert conn.recv(1) == b""
        except (BrokenPipeError, ConnectionResetError):
            if not (closed or sig or stalled):
                errors.append("unexpected disconnect")
        except Exception as error:
            errors.append(error)

    thread = None
    if not no_request:
        thread = threading.Thread(target=serve); thread.start()
    closed_write = None
    if closed:
        reader, closed_write = os.pipe(); os.close(reader)
    begin = time.monotonic()
    output_file = open(root / "output.bin", "w+b") if mode == "file" else None
    try:
        with subprocess.Popen([str(binary)], env=env, cwd=root, stdin=slave,
                              stdout=slave if mode == "pty" else output_file if output_file else closed_write if closed else subprocess.PIPE,
                              stderr=subprocess.PIPE, pass_fds=(notify_write,)) as child:
            os.close(notify_write); notify_write = None
            if closed_write is not None:
                os.close(closed_write); closed_write = None
            try:
                active = not no_request and mode not in ("random", "watch", "raw") and not rejected_tls
                if active:
                    assert started.wait(8), (mode, "bridge did not become active", errors)
                    if mode not in ("upgrade", "upgrade-timeout"):
                        until = time.monotonic() + 2
                        while termios.tcgetattr(slave)[3] & termios.ICANON and time.monotonic() < until:
                            time.sleep(0.005)
                        assert not termios.tcgetattr(slave)[3] & termios.ICANON, "terminal not raw"
                        if mode == "pty":
                            fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 31, 91, 0, 0))
                            os.write(master, b"synthetic input\n")
                            child.send_signal(signal.SIGWINCH)
                        proceed.set()
                if stalled or mode in ("dns", "dns-timeout"):
                    assert select.select([notify_read], [], [], 8)[0], "bridge resource readiness timeout"
                    assert os.read(notify_read, 1) == (b"o" if stalled else b"d")
                cancelled_at = time.monotonic()
                if sig:
                    child.send_signal(sig)
                if stalled:
                    child.wait(timeout=8 if mode == "deadline" else 3)
                output, error = child.communicate(timeout=10)
                elapsed = time.monotonic() - begin
                assert child.returncode == (-signal.SIGQUIT if fatal else 0), (mode, child.returncode, error.decode())
                if not fatal:
                    assert b"auth_bridge_fixture: clean" in error, (mode, error.decode())
                assert b"Sanitizer" not in error and b"runtime error:" not in error, error.decode()
                assert b"isolated-native-bridge-capability" not in error, error
                if sig:
                    assert time.monotonic() - cancelled_at < 3, mode
                if mode in ("deadline", "upgrade-timeout", "dns-timeout"):
                    assert 4 <= elapsed <= 9, (mode, elapsed)
                if mode in ("complete", "tls-complete"):
                    assert output == b"fixture-native\n", output
                if mode == "file":
                    output_file.seek(0)
                    assert output_file.read() == b"x" * (256 * 1024)
                if mode == "pty":
                    assert select.select([master], [], [], 1)[0]
                    assert os.read(master, 65536) == b"fixture-native\n"
                if closed:
                    assert b"stdout:" in error and b"Broken pipe" in error, error
            finally:
                proceed.set()
                if child.poll() is None:
                    child.kill(); child.wait(timeout=5)
        restored = termios.tcgetattr(slave)
        if sys.platform == "darwin" and (restored[3] ^ original[3]) == termios.PENDIN:
            # Reprocess (never flush) XNU's transient ICANON-restore input bit,
            # then compare every mode/control character exactly, as attach does.
            fcntl.ioctl(slave, termios.FIONREAD, struct.pack("i", 0))
            restored = termios.tcgetattr(slave)
        assert restored == original, (mode, "terminal not restored", original, restored)
        if no_request:
            assert not select.select([listener], [], [], 0)[0], (mode, "preflight failure made a TCP connection")
    finally:
        proceed.set()
        # The worker owns accept until it exits. A quick pre-upgrade client
        # failure can finish before this thread was scheduled at all; closing
        # its listener first races accept with EBADF instead of testing EOF.
        accept_allowed.set()
        if thread:
            thread.join(timeout=13)
        listener.close()
        if output_file:
            output_file.close()
        for fd in (master, slave, notify_read, notify_write, closed_write):
            if fd is not None:
                os.close(fd)
        if thread:
            assert not thread.is_alive(), "peer leaked"
    assert not errors, (mode, errors)


def main():
    binary = Path(sys.argv[1]).resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="sting-c-auth-bridge-") as temp:
        root = Path(temp)
        config = root / "openssl.cnf"
        config.write_text("[req]\nprompt=no\ndistinguished_name=dn\nx509_extensions=v3\n[dn]\nCN=localhost\n[v3]\nsubjectAltName=DNS:localhost\nbasicConstraints=critical,CA:TRUE\nkeyUsage=critical,keyCertSign,digitalSignature,keyEncipherment\nextendedKeyUsage=serverAuth\n")
        openssl = shutil.which("openssl")
        assert openssl, "OpenSSL fixture certificate generator required"
        subprocess.run([openssl, "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", str(root / "server.key"),
                        "-out", str(root / "server.pem"), "-days", "1", "-config", str(config)], capture_output=True, check=True, timeout=20)
        (root / "server.key").chmod(0o600)
        for mode in ("complete", "tls-complete", "tls-untrusted", "tls-hostname", "pty", "file", "source", "pipe", "fork", "socket", "random", "watch", "raw", "busy", "raw-busy", "child-reaper", "child-nocldwait",
                     "closed-default", "closed-custom", "closed-ignore", "closed-pending", "deadline", "upgrade-timeout", "dns-timeout"):
            exercise(binary, root, mode)
        # Force the accept thread to remain unscheduled until after the fast
        # random-source failure client exits. Teardown must still accept/see EOF.
        exercise(binary, root, "random", defer_accept=True)
        for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
            exercise(binary, root, "cancel", sig)
            exercise(binary, root, "stall", sig)
        exercise(binary, root, "upgrade", signal.SIGTERM)
        exercise(binary, root, "dns", signal.SIGTERM)
        exercise(binary, root, "fatal", signal.SIGQUIT)
    print("C auth bridge: real WebSocket/PTY, input/resize, DNS/upgrade/output deadlines and cancellation, SIGPIPE/fatal guards and exact ownership cleanup passed")


if __name__ == "__main__":
    main()
