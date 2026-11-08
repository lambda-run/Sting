#!/usr/bin/env python3
# Host half of the sting-dev (Lima) broker relay: /tmp/sting-vz.sock on the
# host → TCP 127.0.0.1:9123, which Lima's usernet forwards to the guest's
# bridge (tools/macos-bridge-guest.py) → /tmp/broker.sock → sting-vmbroker.
# Run on the host: python3 tools/macos-bridge-host.py &
import socket, threading, os
try: os.unlink("/tmp/sting-vz.sock")
except FileNotFoundError: pass
srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
srv.bind("/tmp/sting-vz.sock"); srv.listen(128)
os.chmod("/tmp/sting-vz.sock", 0o666)
def pump(a, b):
    try:
        while True:
            d = a.recv(65536)
            if not d: break
            b.sendall(d)
    except OSError: pass
    finally:
        try: b.shutdown(socket.SHUT_WR)
        except OSError: pass
def h(c):
    try:
        t = socket.create_connection(("127.0.0.1", 9123), timeout=5)
        # create_connection leaves the connect timeout armed: every later
        # recv() would raise socket.timeout after 5s of silence and the pump
        # would half-close a live conn. Blocking mode is required — a dead
        # peer still surfaces as EOF/ECONNRESET through recv().
        t.settimeout(None)
    except OSError: c.close(); return
    threading.Thread(target=pump, args=(c, t), daemon=True).start()
    threading.Thread(target=pump, args=(t, c), daemon=True).start()
while True:
    c, _ = srv.accept()
    threading.Thread(target=h, args=(c,), daemon=True).start()
