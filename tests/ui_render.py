#!/usr/bin/env python3
"""Rendering regression for the inverted terminal (src/ui.c).

Runs bin/sting on a PTY against an in-process fake Anthropic SSE server and
checks the final screen through the pyte terminal emulator, sized exactly
like the PTY. The stream covers what moves the output cursor: a partial line
longer than the width while the user types (the line editor is drawn below
the partial line and hidden again), a delta that ends exactly at the right
margin (pending wrap), a newline, wide characters (emoji, CJK) and a line
longer than the width. Also checks that $? survives across commands
(spec/sting.bash) and that "$ " forces the shell.

usage: python3 tests/ui_render.py bin/sting      (needs python3 + pyte)
"""
import http.server, json, os, pty, select, struct, sys, tempfile, threading, time, fcntl, termios

import pyte

ROWS, COLS = 30, 100
LONG = 'L' * 70 + ' ' + 'M' * 70 + ' tail-of-long'
PARTS = [(0.0, 'partial line ' + 'P' * 117), (1.2, 'X' * 70), (1.2, 'continued after typing\n'),
         (0.05, 'wide \U0001F642 \u4e2d\u6587 ok\n'), (0.05, LONG), (0.05, '\nend-of-stream\n')]


class Fake(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def log_message(self, *a):
        pass

    def do_POST(self):
        n = int(self.headers.get('content-length', 0))
        body = json.loads(self.rfile.read(n) or b'{}')
        self.send_response(200)
        self.send_header('content-type', 'text/event-stream')
        self.send_header('transfer-encoding', 'chunked')
        self.end_headers()

        def ev(name, data):
            c = ('event: %s\ndata: %s\n\n' % (name, json.dumps(data))).encode()
            self.wfile.write(b'%x\r\n' % len(c) + c + b'\r\n')
            self.wfile.flush()
        try:
            ev('message_start', {'type': 'message_start', 'message': {'id': 'm', 'type': 'message', 'role': 'assistant',
               'model': body.get('model'), 'content': [], 'stop_reason': None, 'usage': {'input_tokens': 1, 'output_tokens': 1}}})
            ev('content_block_start', {'type': 'content_block_start', 'index': 0, 'content_block': {'type': 'text', 'text': ''}})
            for delay, t in PARTS:
                time.sleep(delay)
                ev('content_block_delta', {'type': 'content_block_delta', 'index': 0, 'delta': {'type': 'text_delta', 'text': t}})
            ev('content_block_stop', {'type': 'content_block_stop', 'index': 0})
            ev('message_delta', {'type': 'message_delta', 'delta': {'stop_reason': 'end_turn', 'stop_sequence': None},
               'usage': {'output_tokens': 5}})
            ev('message_stop', {'type': 'message_stop'})
            self.wfile.write(b'0\r\n\r\n')
            self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError):
            pass


def main():
    binary = os.path.abspath(sys.argv[1])
    srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Fake)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    tmp = tempfile.mkdtemp(prefix='sting-render-')
    home = os.path.join(tmp, 'home')
    os.makedirs(home)
    os.makedirs(os.path.join(tmp, 'run'), mode=0o700)
    env = {'PATH': os.environ.get('PATH', '/usr/bin:/bin'), 'HOME': home, 'TERM': 'xterm-256color',
           'XDG_RUNTIME_DIR': os.path.join(tmp, 'run'), 'XDG_STATE_HOME': os.path.join(tmp, 'state'),
           'STING_ANTHROPIC_BASE_URL': 'http://127.0.0.1:%d' % srv.server_address[1], 'ANTHROPIC_API_KEY': 'sk-fake'}
    pid, fd = pty.fork()
    if pid == 0:
        os.chdir(home)
        os.execve(binary, [binary, '--no-sandbox'], env)
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack('HHHH', ROWS, COLS, 0, 0))
    out = bytearray()

    def pump(secs, until=None):
        end = time.time() + secs
        while time.time() < end:
            if until and until.encode() in out:
                return
            r, _, _ = select.select([fd], [], [], 0.05)
            if r:
                try:
                    d = os.read(fd, 65536)
                except OSError:
                    return
                if not d:
                    return
                out.extend(d)

    def send(b):
        os.write(fd, b)

    pump(15, 'home $')
    send(b'false\r'); pump(1)
    # Wait for the output (not the echoed command line): keys typed while a
    # command runs go to the PTY by design (passthrough).
    send(b'echo status=$?\r'); pump(5, 'status=1\r\n'); pump(0.3)
    send(b'$ echo forced-ok\r'); pump(5, 'forced-ok\r\n')
    pump(0.5)
    send(b'tell me\r'); pump(10, 'partial line')
    pump(0.3)
    send(b'abc')
    pump(10, 'X' * 10)
    pump(0.3)
    send(b'def')
    pump(15, 'end-of-stream')
    pump(0.5)
    send(b'\x03'); pump(0.5)      # cancel the agent's follow-up turns
    send(b'\x15'); pump(0.3)      # clear the typed line
    send(b'/quit\r'); pump(3)
    try:
        os.waitpid(pid, 0)
    except ChildProcessError:
        pass
    screen = pyte.Screen(COLS, ROWS)
    pyte.ByteStream(screen).feed(bytes(out))
    lines = [l.rstrip() for l in screen.display]
    text = '\n'.join(lines)
    want = [
        'status=1',
        'forced-ok',
        'partial line ' + 'P' * (COLS - 13),
        'P' * 30 + 'X' * 70,
        'continued after typing',
        'wide \U0001F642 \u4e2d\u6587 ok',
        'L' * 70 + ' ' + 'M' * 29,
        'M' * 41 + ' tail-of-long',
        'end-of-stream',
    ]
    missing = [w for w in want if w not in lines]
    if missing:
        sys.stderr.write('ui_render: FAIL, missing screen lines:\n%s\n--- screen ---\n%s\n' % ('\n'.join(missing), text))
        return 1
    print('ui_render: ok')
    return 0


if __name__ == '__main__':
    sys.exit(main())
