#!/usr/bin/env python3
"""Rendering regression for the inverted terminal (src/ui.c).

Runs bin/sting on a PTY against an in-process fake Anthropic SSE server and
checks the screen through the pyte terminal emulator, sized exactly like the
PTY. pyte draws with wcwidth widths (every emoji 2 cells, VS16 and ZWJ 0, a
regional indicator 1), which differ from Sting's for VS16 emoji, flags and
ZWJ sequences: layout must survive that (Go ui/screen_vt_test.go). The
stream ends lines mid-row while the user types (the line editor is drawn
below the partial row and hidden again), puts \u2705, \u2764\ufe0f, flags
and ZWJ sequences across the right margin, has a delta of exactly the width
(pending wrap) and a 154-character line. Every streamed logical line must be
on screen in order, split only at row boundaries (nothing lost, overwritten
or overprinted), with the line editor right below it and the cursor after
the typed text. Also checks that $? survives across commands
(spec/sting.bash) and that "$ " forces the shell, and, with a ~/.bashrc
that takes 2 s, that lines typed before the shell is ready run in order and
a line typed while a command runs (and never read by it) comes back to the
editor.

usage: python3 tests/ui_render.py bin/sting [-v]  (needs python3 + pyte; -v prints the screen)
"""
import http.server, json, os, pty, select, struct, sys, tempfile, threading, time, fcntl, termios

import unicodedata

import pyte
from wcwidth import wcwidth


class Screen(pyte.Screen):
    """pyte.Screen drawing like an xterm/wcwidth terminal: zero-width
    characters that are not combining marks (ZWJ, VS16) join the previous
    cell instead of dropping the rest of the chunk as pyte does."""

    def draw(self, data):
        for ch in data:
            if wcwidth(ch) == 0 and not unicodedata.combining(ch):
                y, x = self.cursor.y, self.cursor.x - 1
                if x < 0 and y:
                    y, x = y - 1, self.columns - 1
                while x > 0 and self.buffer[y][x].data == '':  # stub after a wide character
                    x -= 1
                if x >= 0:
                    cell = self.buffer[y][x]
                    self.buffer[y][x] = cell._replace(data=cell.data + ch)
                continue
            super().draw(ch)

ROWS, COLS = 40, 100
LONG = 'L' * 70 + ' ' + 'M' * 70 + ' tail-of-long'
HEART, CHECK, FLAG, FAMILY = '\u2764\ufe0f', '\u2705', '\U0001F1EB\U0001F1F7', '\U0001F468\u200d\U0001F469\u200d\U0001F467'
# (delay, text, keys typed once text is on screen)
PARTS = [
    (0.0, 'Hello partial', b'abc'),
    (1.0, ' world ' + CHECK + ' done\nsecond \u4e16\u754c line ' + 'w' * 75 + ' \u26a0\ufe0f ok\n', b''),
    (0.05, 'third: ' + FAMILY + ' family e\u0301\u0301 combining ' + FLAG + ' flag ' + HEART * 45 + ' end\n', b''),
    (0.05, 'flags ' + FLAG * 30 + '\nzwj ' + FAMILY * 20 + '\n', b''),
    (0.05, HEART * 4 + ' partial-two', b'y'),
    (1.0, ' more\n', b''),
    (0.05, ''.join(chr(ord('a') + i % 26) for i in range(COLS)), b''),  # exactly the width
    (0.3, 'next\n', b''),
    (0.05, CHECK * 60 + ' wait-x', b'x'),
    (1.0, ' tail\n', b''),
    (0.05, LONG, b''),
    (0.05, '\nend-of-stream\n', b''),
]
TEXT = ''.join(t for _, t, _ in PARTS)
TYPED = ''.join(k.decode() for _, _, k in PARTS)
served = []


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
            served.append(1)
            if len(served) > 1:
                time.sleep(30)  # follow-up turns stay silent until cancelled
                return
            for delay, t, _ in PARTS:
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


class Term:
    """bin/sting on a PTY of ROWS x COLS in a fresh HOME (with an optional
    ~/.bashrc), talking to the fake server."""

    def __init__(self, binary, srv, bashrc=None):
        tmp = tempfile.mkdtemp(prefix='sting-render-')
        home = os.path.join(tmp, 'home')
        os.makedirs(home)
        os.makedirs(os.path.join(tmp, 'run'), mode=0o700)
        if bashrc is not None:
            with open(os.path.join(home, '.bashrc'), 'w') as f:
                f.write(bashrc)
        env = {'PATH': os.environ.get('PATH', '/usr/bin:/bin'), 'HOME': home, 'TERM': 'xterm-256color',
               'XDG_RUNTIME_DIR': os.path.join(tmp, 'run'), 'XDG_STATE_HOME': os.path.join(tmp, 'state'),
               'STING_ANTHROPIC_BASE_URL': 'http://127.0.0.1:%d' % srv.server_address[1], 'ANTHROPIC_API_KEY': 'sk-fake'}
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            os.chdir(home)
            os.execve(binary, [binary, '--no-sandbox'], env)
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack('HHHH', ROWS, COLS, 0, 0))
        self.out = bytearray()

    def pump(self, secs, until=None):
        end = time.time() + secs
        while time.time() < end:
            if until and until.encode() in self.out:
                return
            r, _, _ = select.select([self.fd], [], [], 0.05)
            if r:
                try:
                    d = os.read(self.fd, 65536)
                except OSError:
                    return
                if not d:
                    return
                self.out.extend(d)

    def send(self, b):
        os.write(self.fd, b)

    def quit(self):
        self.send(b'\x03'); self.pump(0.5)  # cancel the agent's follow-up turns
        self.send(b'\x15'); self.pump(0.3)  # clear the typed line
        self.send(b'/quit\r'); self.pump(3)
        try:
            os.waitpid(self.pid, 0)
        except ChildProcessError:
            pass


def start(binary, srv):
    t = Term(binary, srv)
    return t.pid, t.fd, t.out, t.pump, t.send


def slow_rc(binary, srv):
    """A ~/.bashrc that takes 2 s: lines typed before the shell is ready run
    in order once it is (the terminal is raw from the start, so the tty
    neither echoes nor holds them as a cooked line), and a line typed while
    a command runs that the command never reads comes back to the editor."""
    t = Term(binary, srv, bashrc='sleep 2\n')
    t.pump(0.5)
    t.send(b'false\r'); t.pump(0.5)
    t.send(b'echo prev=$?\r')
    t.pump(15, 'prev=1\r\n'); t.pump(0.5)
    t.send(b'sleep 1\r'); t.pump(0.4)
    t.send(b'echo second\r')  # typed while sleep runs; sleep never reads it
    t.pump(8, '\nsecond\r\n'); t.pump(0.5)  # the output, not the tty's echo
    screen = Screen(COLS, ROWS)
    pyte.ByteStream(screen).feed(bytes(t.out))
    lines = [l.rstrip() for l in screen.display]
    t.quit()
    want = ['home $ false', 'home $ echo prev=$?', 'prev=1', 'home $ sleep 1', 'home $ echo second', 'second']
    at = 0
    for i, l in enumerate(lines):
        if at < len(want) and l == want[at]:
            at += 1
    if at < len(want):
        return 'slow rc: missing %r (in order: %r)\n--- screen ---\n%s' % (want[at], want, '\n'.join(lines))
    # Cooked mode during startup echoed the typed lines at once (as Go, keys
    # decoded after a submit started a command still reach its PTY, so a raw
    # "echo prev=$?" row from the PTY's echo is expected).
    if 'false' in lines:
        return 'slow rc: typeahead echoed by the terminal before the editor\n--- screen ---\n%s' % '\n'.join(lines)
    return None


def main():
    binary = os.path.abspath(sys.argv[1])
    srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Fake)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    pid, fd, out, pump, send = start(binary, srv)

    pump(15, 'home $')
    send(b'false\r'); pump(1)
    # Wait for the output (not the echoed command line): keys typed while a
    # command runs go to the PTY by design (passthrough).
    send(b'echo status=$?\r'); pump(5, 'status=1\r\n'); pump(0.3)
    send(b'$ echo forced-ok\r'); pump(5, 'forced-ok\r\n')
    pump(0.5)
    send(b'tell me\r'); pump(10, 'Hello partial')
    for _, t, keys in PARTS:
        if keys:
            pump(10, t[-7:])
            pump(0.2)
            send(keys)
    pump(15, 'end-of-stream')
    pump(0.5)
    screen = Screen(COLS, ROWS)
    pyte.ByteStream(screen).feed(bytes(out))
    lines = [l.rstrip() for l in screen.display]
    cursor = (screen.cursor.y, screen.cursor.x)
    send(b'\x03'); pump(0.5)      # cancel the agent's follow-up turns
    send(b'\x15'); pump(0.3)      # clear the typed line
    send(b'/quit\r'); pump(3)
    try:
        os.waitpid(pid, 0)
    except ChildProcessError:
        pass
    err = check(screen, lines[:-1], cursor)
    if err:
        sys.stderr.write('ui_render: FAIL, %s\n--- screen ---\n%s\n' % (err, '\n'.join(lines)))
        return 1
    if '-v' in sys.argv[2:]:
        print('\n'.join(lines))
    err = slow_rc(binary, srv)
    if err:
        sys.stderr.write('ui_render: FAIL, %s\n' % err)
        return 1
    print('ui_render: ok')
    return 0


def nfc(s):
    return unicodedata.normalize('NFC', s)


def check(screen, lines, cursor):
    """Go checkScreen: the shell results, then every streamed logical line in
    order, each split only at row boundaries, the line editor right below
    with the cursor after its last character, nothing else."""
    for want in ('status=1', 'forced-ok'):
        if want not in lines:
            return 'missing %r' % want
    start = [i for i, l in enumerate(lines) if l.startswith('home') and l.endswith('tell me')]
    if not start:
        return 'submitted line lost'
    row = start[-1] + 1
    parts = TEXT.split('\n')
    for i, logical in enumerate(parts):
        if i == len(parts) - 1 and logical == '':
            break
        # Rows are right-trimmed: blanks the row break swallowed are skipped,
        # any other blank (or anything else) must match exactly.
        want, pos = nfc(logical), 0
        while pos < len(want) and row < len(lines) and lines[row] != '':
            r = nfc(lines[row])
            if not want.startswith(r, pos):
                while pos < len(want) and want[pos] == ' ':
                    pos += 1
            if not want.startswith(r, pos):
                return 'stream line %r: row %d is %r, want it to continue at %r' % (logical, row, r, want[pos:])
            pos += len(r)
            row += 1
        if want[pos:].strip():
            return 'stream line %r: lost %r (row %d)' % (logical, want[pos:], row)
    ed = row
    got = ''
    while ed < len(lines) and lines[ed] != '':
        got += lines[ed]
        ed += 1
    if not got.startswith('home') or not got.endswith(' ' + TYPED):
        return 'editor %r not right below the stream (row %d): got %r' % (TYPED, row, got)
    y, x = cursor
    left = ''
    for cx in range(x - 1, -1, -1):
        if screen.buffer[y][cx].data:
            left = screen.buffer[y][cx].data
            break
    if y != ed - 1 or TYPED[-1] not in left or screen.buffer[y][x].data.strip():
        return 'cursor at row %d col %d (cell %r), want after %r on row %d' % (y, x, left, TYPED[-1], ed - 1)
    for i in range(ed, len(lines)):
        if lines[i]:
            return 'stray text on row %d: %r' % (i, lines[i])
    return None


if __name__ == '__main__':
    sys.exit(main())
