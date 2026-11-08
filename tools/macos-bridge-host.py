#!/usr/bin/env python3
# Host half of the sting-dev (Lima) broker relay: /tmp/sting-vz.sock on the
# host → TCP 127.0.0.1:9123, which Lima's usernet forwards to the guest's
# bridge (tools/macos-bridge-guest.py) → /tmp/broker.sock → sting-vmbroker.
# Run on the host: python3 tools/macos-bridge-host.py &
import socket, threading, os, sys
try: os.unlink("/tmp/sting-vz.sock")
except FileNotFoundError: pass
# argv: [guest-host] [guest-port] — default the Lima TCP forward; an SSH
# local-forward (-L PORT:127.0.0.1:9123) is the reliable alternative when the
# limactl proxy stalls on bulk streams.
BRIDGE_HOST = sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1"
BRIDGE_PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 9123
srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
srv.bind("/tmp/sting-vz.sock"); srv.listen(128)
os.chmod("/tmp/sting-vz.sock", 0o666)
def pump(a, b, other):
    try:
        while True:
            d = a.recv(65536)
            if not d: break
            b.sendall(d)
    except OSError: pass
    finally:
        # A dead leg must tear down BOTH directions: a half-close leaves the
        # peer reading a conn nobody serves, so its writers wedge forever
        # behind full socket buffers with no error to break them out.
        for s in (b, other):
            try: s.shutdown(socket.SHUT_RDWR)
            except OSError: pass
            try: s.close()
            except OSError: pass
def h(c):
    try:
        t = socket.create_connection((BRIDGE_HOST, BRIDGE_PORT), timeout=5)
        # create_connection leaves the connect timeout armed: every later
        # recv() would raise socket.timeout after 5s of silence and the pump
        # would half-close a live conn. Blocking mode is required — a dead
        # peer still surfaces as EOF/ECONNRESET through recv().
        t.settimeout(None)
    except OSError: c.close(); return
    threading.Thread(target=pump, args=(c, t, t), daemon=True).start()
    threading.Thread(target=pump, args=(t, c, c), daemon=True).start()
while True:
    c, _ = srv.accept()
    threading.Thread(target=h, args=(c,), daemon=True).start()
