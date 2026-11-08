#!/usr/bin/env python3
# Guest half of the sting-dev (Lima) broker relay: TCP :9123 inside the guest
# → /tmp/broker.sock, where sting-vmbroker listens. Run in the guest:
#   python3 macos-bridge-guest.py &
import socket, threading
srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("0.0.0.0", 9123)); srv.listen(128)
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
    try: u = socket.socket(socket.AF_UNIX); u.connect("/tmp/broker.sock")
    except OSError: c.close(); return
    threading.Thread(target=pump, args=(c, u), daemon=True).start()
    threading.Thread(target=pump, args=(u, c), daemon=True).start()
while True:
    c, _ = srv.accept()
    threading.Thread(target=h, args=(c,), daemon=True).start()
