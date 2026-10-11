/* term.c - raw mode, key decoder, output writer and status line
 * (include/sting/term.h). Escape sequences per xterm ctlseqs (the same set
 * xterm.js and ghostty decode; see reference/todo/repos/xtermjs__xterm.js
 * src/common/input/Keyboard.ts and ghostty-org__ghostty src/input/). */
#include "sting/term.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "width_table.h"

/* ---- raw mode ---- */

static struct termios saved;
static volatile sig_atomic_t raw_fd = -1;
static bool guards_installed;

/* Written right before the modes come back: scroll region reset, cursor
 * visible, bracketed paste and synchronized output off. */
static const char reset_seq[] = "\0337\033[r\0338\033[?25h" ST_PASTE_OFF ST_SYNC_END;

static void restore_raw(void)
{
	int fd = raw_fd;
	if (fd < 0)
		return;
	raw_fd = -1;
	ssize_t w = write(fd, reset_seq, sizeof reset_seq - 1);
	(void)w;
	tcsetattr(fd, TCSANOW, &saved);
}

static void on_fatal(int sig)
{
	restore_raw(); /* async-signal-safe: write(2) + tcsetattr(3) */
	signal(sig, SIG_DFL);
	raise(sig);
}

static void on_exit_restore(void)
{
	restore_raw();
}

int st_term_raw(int fd)
{
	if (raw_fd >= 0)
		return 0;
	struct termios t;
	if (tcgetattr(fd, &t) < 0) {
		st_seterr("tcgetattr: %s", strerror(errno));
		return -1;
	}
	saved = t;
	cfmakeraw(&t);
	t.c_cc[VMIN] = 1;
	t.c_cc[VTIME] = 0;
	if (!guards_installed) {
		guards_installed = true;
		atexit(on_exit_restore);
		static const int sigs[] = {SIGTERM, SIGHUP, SIGQUIT, SIGINT, SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
		for (size_t i = 0; i < ST_ARRAY_LEN(sigs); i++) {
			struct sigaction sa;
			memset(&sa, 0, sizeof sa);
			sa.sa_handler = on_fatal;
			sigemptyset(&sa.sa_mask);
			sa.sa_flags = SA_RESETHAND;
			sigaction(sigs[i], &sa, NULL);
		}
	}
	raw_fd = fd;
	/* TCSANOW, not TCSAFLUSH: keys typed while bash started are kept. */
	if (tcsetattr(fd, TCSANOW, &t) < 0) {
		raw_fd = -1;
		st_seterr("tcsetattr: %s", strerror(errno));
		return -1;
	}
	return 0;
}

void st_term_restore(void)
{
	restore_raw();
}

const struct termios *st_term_saved(void)
{
	return raw_fd >= 0 ? &saved : NULL;
}

int st_term_size(int fd, uint16_t *rows, uint16_t *cols)
{
	struct winsize ws;
	if (ioctl(fd, TIOCGWINSZ, &ws) < 0) {
		st_seterr("TIOCGWINSZ: %s", strerror(errno));
		return -1;
	}
	*rows = ws.ws_row;
	*cols = ws.ws_col;
	return 0;
}

/* ---- UTF-8 ---- */

size_t st_utf8_decode(const unsigned char *p, size_t n, uint32_t *r)
{
	if (!n)
		return 0;
	unsigned char c = p[0];
	if (c < 0x80) {
		*r = c;
		return 1;
	}
	size_t len;
	uint32_t v, min;
	if ((c & 0xe0) == 0xc0) {
		len = 2, v = c & 0x1f, min = 0x80;
	} else if ((c & 0xf0) == 0xe0) {
		len = 3, v = c & 0x0f, min = 0x800;
	} else if ((c & 0xf8) == 0xf0 && c <= 0xf4) {
		len = 4, v = c & 0x07, min = 0x10000;
	} else {
		*r = 0xfffd;
		return 1;
	}
	for (size_t i = 1; i < len; i++) {
		if (i >= n)
			return 0; /* incomplete */
		if ((p[i] & 0xc0) != 0x80) {
			*r = 0xfffd;
			return 1;
		}
		v = v << 6 | (p[i] & 0x3f);
	}
	if (v < min || v > 0x10ffff || (v >= 0xd800 && v <= 0xdfff)) {
		*r = 0xfffd;
		return 1;
	}
	*r = v;
	return len;
}

size_t st_utf8_encode(uint32_t r, char out[4])
{
	if (r < 0x80) {
		out[0] = (char)r;
		return 1;
	}
	if (r < 0x800) {
		out[0] = (char)(0xc0 | r >> 6);
		out[1] = (char)(0x80 | (r & 0x3f));
		return 2;
	}
	if (r >= 0xd800 && r <= 0xdfff)
		r = 0xfffd;
	if (r < 0x10000) {
		out[0] = (char)(0xe0 | r >> 12);
		out[1] = (char)(0x80 | (r >> 6 & 0x3f));
		out[2] = (char)(0x80 | (r & 0x3f));
		return 3;
	}
	if (r > 0x10ffff)
		return st_utf8_encode(0xfffd, out);
	out[0] = (char)(0xf0 | r >> 18);
	out[1] = (char)(0x80 | (r >> 12 & 0x3f));
	out[2] = (char)(0x80 | (r >> 6 & 0x3f));
	out[3] = (char)(0x80 | (r & 0x3f));
	return 4;
}

static bool in_table(const st_width_range *t, size_t n, uint32_t r)
{
	size_t lo = 0, hi = n; /* first range with hi >= r */
	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2;
		if (t[mid].hi < r)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo < n && t[lo].lo <= r;
}

int st_rune_width(uint32_t r)
{
	if (r < 0x20 || r == 0x7f)
		return 2;
	if (r < 0x300)
		return 1;
	if ((r >= 0x1160 && r <= 0x11ff) || (r >= 0xd7b0 && r <= 0xd7ff))
		return 0;
	if (in_table(st_zero_table, st_zero_table_len, r))
		return 0;
	if (in_table(st_wide_table, st_wide_table_len, r))
		return 2;
	return 1;
}

int st_width(uint32_t prev, uint32_t r)
{
	if (r == 0xfe0f && in_table(st_text_emoji_table, st_text_emoji_table_len, prev))
		return 1;
	return st_rune_width(r);
}

int st_reserve(uint32_t prev, uint32_t r)
{
	if (st_rune_width(r) == 0)
		return 0;
	if (in_table(st_text_emoji_table, st_text_emoji_table_len, r))
		return 2;
	return st_width(prev, r);
}

int st_string_width(const char *s, size_t n)
{
	const unsigned char *p = (const unsigned char *)s;
	int w = 0;
	uint32_t prev = 0;
	for (size_t i = 0; i < n;) {
		uint32_t r;
		size_t m = st_utf8_decode(p + i, n - i, &r);
		if (!m) {
			m = n - i;
			r = 0xfffd;
		}
		w += st_width(prev, r);
		prev = r;
		i += m;
	}
	return w;
}

/* ---- key decoder ---- */

static void emit(st_key_fn fn, void *ud, st_key k)
{
	fn(ud, &k);
}

static st_key simple(st_key_type t)
{
	return (st_key){.type = t};
}

/* Control byte (< 0x20 or 0x7f) to a key. */
static st_key ctrl_key(unsigned char c)
{
	switch (c) {
	case '\r':
	case '\n':
		return simple(ST_KEY_ENTER);
	case '\t':
		return simple(ST_KEY_TAB);
	case 0x7f:
	case 0x08:
		return simple(ST_KEY_BACKSPACE);
	case 0x1b:
		return simple(ST_KEY_ESCAPE);
	case 0:
		return (st_key){.type = ST_KEY_CTRL, .rune = '@', .ctrl = true};
	}
	if (c < 0x1b)
		return (st_key){.type = ST_KEY_CTRL, .rune = 'a' + c - 1, .ctrl = true};
	return (st_key){.type = ST_KEY_CTRL, .rune = "\\]^_"[c - 0x1c], .ctrl = true};
}

/* xterm modifier parameter: 1 + (shift 1 | alt 2 | ctrl 4 | meta 8). */
static void apply_mod(st_key *k, int mod)
{
	if (mod < 2)
		return;
	mod--;
	k->shift = mod & 1;
	k->alt = (mod & 2) || (mod & 8);
	k->ctrl = mod & 4;
}

/* Length of a complete escape sequence at p (starting with ESC), 0 when
 * incomplete. Decodes it into *k. */
static size_t parse_esc(const unsigned char *p, size_t n, st_key *k)
{
	if (n < 2)
		return 0;
	if (p[1] == '[' || p[1] == 'O') {
		bool ss3 = p[1] == 'O';
		size_t i = 2;
		/* CSI: parameter bytes 0x30-0x3f, intermediates 0x20-0x2f, final 0x40-0x7e. */
		while (i < n && p[i] >= 0x20 && p[i] <= 0x3f)
			i++;
		if (i >= n) {
			if (i >= sizeof(((st_keydec *)0)->buf)) {
				*k = (st_key){.type = ST_KEY_UNKNOWN, .text = (const char *)p, .n = i};
				return i;
			}
			return 0;
		}
		unsigned char fin = p[i];
		size_t len = i + 1;
		if (fin < 0x40 || fin > 0x7e) {
			/* Not a valid sequence: ESC [ / ESC O as Alt-[ / Alt-O. */
			*k = (st_key){.type = ST_KEY_RUNE, .rune = p[1], .alt = true};
			return 2;
		}
		int params[4] = {0, 0, 0, 0};
		int np = 0;
		for (size_t j = 2; j < i && np < 4; j++) {
			if (p[j] >= '0' && p[j] <= '9')
				params[np] = params[np] * 10 + (p[j] - '0');
			else if (p[j] == ';')
				np++;
		}
		np++;
		*k = (st_key){.type = ST_KEY_UNKNOWN, .text = (const char *)p, .n = len};
		switch (fin) {
		case 'A': *k = simple(ST_KEY_UP); break;
		case 'B': *k = simple(ST_KEY_DOWN); break;
		case 'C': *k = simple(ST_KEY_RIGHT); break;
		case 'D': *k = simple(ST_KEY_LEFT); break;
		case 'H': *k = simple(ST_KEY_HOME); break;
		case 'F': *k = simple(ST_KEY_END); break;
		case 'P': case 'Q': case 'R': case 'S':
			*k = (st_key){.type = ST_KEY_F, .fn = fin - 'P' + 1};
			break;
		case 'Z': *k = (st_key){.type = ST_KEY_TAB, .shift = true}; break;
		case '~':
			if (ss3)
				break;
			switch (params[0]) {
			case 1: case 7: *k = simple(ST_KEY_HOME); break;
			case 4: case 8: *k = simple(ST_KEY_END); break;
			case 2: *k = simple(ST_KEY_INSERT); break;
			case 3: *k = simple(ST_KEY_DELETE); break;
			case 5: *k = simple(ST_KEY_PGUP); break;
			case 6: *k = simple(ST_KEY_PGDN); break;
			case 11: case 12: case 13: case 14: case 15:
				*k = (st_key){.type = ST_KEY_F, .fn = params[0] - 10};
				break;
			case 17: case 18: case 19: case 20: case 21:
				*k = (st_key){.type = ST_KEY_F, .fn = params[0] - 11};
				break;
			case 23: case 24:
				*k = (st_key){.type = ST_KEY_F, .fn = params[0] - 12};
				break;
			}
			break;
		}
		if (k->type != ST_KEY_UNKNOWN && np >= 2)
			apply_mod(k, params[1]);
		return len;
	}
	/* ESC + key = Alt-key. A nested escape sequence (ESC ESC [ A) is Alt
	 * plus that sequence. */
	if (p[1] == 0x1b) {
		if (n >= 3 && (p[2] == '[' || p[2] == 'O')) {
			size_t m = parse_esc(p + 1, n - 1, k);
			if (!m)
				return 0;
			k->alt = true;
			return m + 1;
		}
		if (n < 3)
			return 0;
		*k = (st_key){.type = ST_KEY_ESCAPE, .alt = true};
		return 2;
	}
	if (p[1] < 0x20 || p[1] == 0x7f) {
		*k = ctrl_key(p[1]);
		k->alt = true;
		return 2;
	}
	uint32_t r;
	size_t m = st_utf8_decode(p + 1, n - 1, &r);
	if (!m)
		return 0;
	*k = (st_key){.type = ST_KEY_RUNE, .rune = r, .alt = true};
	return m + 1;
}

static const char paste_end[] = "\033[201~";

static void paste_put(st_keydec *d, const void *p, size_t n)
{
	if (d->paste.n >= ST_PASTE_MAX)
		return; /* over the cap: the rest of the paste is dropped */
	if (n > ST_PASTE_MAX - d->paste.n)
		n = ST_PASTE_MAX - d->paste.n;
	st_buf_put(&d->paste, p, n);
}

/* Consume paste bytes; returns bytes used. The end marker ESC[201~ is
 * matched incrementally (it can span reads) and never enters the text. */
static size_t feed_paste(st_keydec *d, const unsigned char *p, size_t n, st_key_fn fn, void *ud)
{
	const size_t el = sizeof paste_end - 1;
	for (size_t i = 0; i < n; i++) {
		if (p[i] == (unsigned char)paste_end[d->paste_match]) {
			if (++d->paste_match < el)
				continue;
			d->paste_match = 0;
			d->in_paste = false;
			st_buf_put(&d->paste, "", 0);
			emit(fn, ud, (st_key){.type = ST_KEY_PASTE, .text = d->paste.p, .n = d->paste.n});
			st_buf_free(&d->paste);
			return i + 1;
		}
		/* A false start: the matched bytes were content. ESC restarts. */
		paste_put(d, paste_end, d->paste_match);
		d->paste_match = 0;
		if (p[i] == 0x1b)
			d->paste_match = 1;
		else
			paste_put(d, p + i, 1);
	}
	return n;
}

static void decode(st_keydec *d, const unsigned char *p, size_t n, st_key_fn fn, void *ud, size_t *used)
{
	size_t i = 0;
	while (i < n) {
		if (d->in_paste) {
			i += feed_paste(d, p + i, n - i, fn, ud);
			continue;
		}
		unsigned char c = p[i];
		if (c == 0x1b) {
			if (n - i >= 6 && !memcmp(p + i, "\033[200~", 6)) {
				d->in_paste = true;
				d->paste_match = 0;
				st_buf_reset(&d->paste);
				i += 6;
				continue;
			}
			if (n - i < 6 && !memcmp(p + i, "\033[200~", n - i))
				break; /* maybe a paste start: wait */
			st_key k;
			size_t m = parse_esc(p + i, n - i, &k);
			if (!m)
				break;
			emit(fn, ud, k);
			i += m;
			continue;
		}
		if (c < 0x20 || c == 0x7f) {
			emit(fn, ud, ctrl_key(c));
			i++;
			continue;
		}
		uint32_t r;
		size_t m = st_utf8_decode(p + i, n - i, &r);
		if (!m)
			break;
		emit(fn, ud, (st_key){.type = ST_KEY_RUNE, .rune = r});
		i += m;
	}
	*used = i;
}

void st_keydec_feed(st_keydec *d, const void *data, size_t n, st_key_fn fn, void *ud)
{
	const unsigned char *p = data;
	/* Complete a held partial sequence byte by byte from the new data. */
	while (d->n && n) {
		size_t take = sizeof d->buf - d->n;
		if (take > n)
			take = n;
		memcpy(d->buf + d->n, p, take);
		size_t total = d->n + take, used;
		decode(d, d->buf, total, fn, ud, &used);
		if (used == 0 && total == sizeof d->buf) {
			/* Hopeless garbage: emit it raw. */
			emit(fn, ud, (st_key){.type = ST_KEY_UNKNOWN, .text = (const char *)d->buf, .n = total});
			used = total;
		}
		if (used < d->n) {
			/* Still incomplete with all of take consumed into buf. */
			memmove(d->buf, d->buf + used, total - used);
			d->n = total - used;
			p += take;
			n -= take;
			continue;
		}
		size_t from_new = used - d->n;
		d->n = 0;
		p += from_new;
		n -= from_new;
	}
	size_t used;
	decode(d, p, n, fn, ud, &used);
	if (used < n) {
		size_t rest = n - used;
		if (rest > sizeof d->buf) {
			emit(fn, ud, (st_key){.type = ST_KEY_UNKNOWN, .text = (const char *)p + used, .n = rest});
			return;
		}
		memcpy(d->buf, p + used, rest);
		d->n = rest;
	}
}

bool st_keydec_pending(const st_keydec *d)
{
	return d->n > 0 && d->buf[0] == 0x1b;
}

void st_keydec_timeout(st_keydec *d, st_key_fn fn, void *ud)
{
	if (!d->n)
		return;
	unsigned char b[sizeof d->buf];
	size_t n = d->n;
	memcpy(b, d->buf, n);
	d->n = 0;
	if (b[0] != 0x1b) {
		/* Truncated UTF-8 that never completed. */
		emit(fn, ud, (st_key){.type = ST_KEY_RUNE, .rune = 0xfffd});
		return;
	}
	if (n == 1) {
		emit(fn, ud, simple(ST_KEY_ESCAPE));
		return;
	}
	if (n == 2) {
		st_key k = b[1] < 0x20 || b[1] == 0x7f ? ctrl_key(b[1]) : (st_key){.type = ST_KEY_RUNE, .rune = b[1]};
		if (b[1] == 0x1b)
			k = simple(ST_KEY_ESCAPE);
		k.alt = true;
		emit(fn, ud, k);
		return;
	}
	emit(fn, ud, (st_key){.type = ST_KEY_UNKNOWN, .text = (const char *)b, .n = n});
}

void st_keydec_free(st_keydec *d)
{
	st_buf_free(&d->paste);
	d->n = 0;
	d->in_paste = false;
}

int st_key_slot(const st_key *k)
{
	if (k->type == ST_KEY_F && k->fn >= 1 && k->fn <= 10 && !k->alt && !k->ctrl && !k->shift)
		return k->fn;
	if (k->type == ST_KEY_RUNE && k->alt && k->rune >= '0' && k->rune <= '9')
		return k->rune == '0' ? 10 : (int)(k->rune - '0');
	return 0;
}

/* ---- output ---- */

struct st_out {
	st_loop *loop;
	int fd;
	st_buf buf;
	uint64_t timer;
	bool idle_deferred;
	bool dead; /* freed while the idle task was queued */
	uint64_t flushes;
};

static void out_timer(st_loop *l, void *ud)
{
	st_out *o = ud;
	o->timer = 0;
	st_out_flush(o);
}

void st_out_flush(st_out *o)
{
	if (o->timer) {
		st_loop_cancel_timer(o->loop, o->timer);
		o->timer = 0;
	}
	if (!o->buf.n)
		return;
	size_t off = 0;
	while (off < o->buf.n) {
		ssize_t w = write(o->fd, o->buf.p + off, o->buf.n - off);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN) {
				/* A blocking terminal fd never says EAGAIN; a non-blocking
				 * one waits for room (the UI never sets O_NONBLOCK). */
				fd_set wr;
				FD_ZERO(&wr);
				FD_SET(o->fd, &wr);
				select(o->fd + 1, NULL, &wr, NULL, NULL);
				continue;
			}
			break; /* terminal gone: drop the output */
		}
		off += (size_t)w;
	}
	o->flushes++;
	o->buf.n = 0;
	if (o->buf.cap > 4 * ST_OUT_HIGH_WATER)
		st_buf_free(&o->buf); /* don't pin a burst's peak */
}

st_out *st_out_new(st_loop *l, int fd)
{
	st_out *o = st_xcalloc(1, sizeof *o);
	o->loop = l;
	o->fd = fd;
	return o;
}

void st_out_write(st_out *o, const void *p, size_t n)
{
	if (!n)
		return;
	st_buf_put(&o->buf, p, n);
	if (o->buf.n >= ST_OUT_HIGH_WATER) {
		st_out_flush(o);
		return;
	}
	if (!o->timer)
		o->timer = st_loop_timer(o->loop, ST_OUT_MAX_DELAY_NS, out_timer, o);
}

void st_out_puts(st_out *o, const char *s)
{
	st_out_write(o, s, strlen(s));
}

static void out_idle_task(st_loop *l, void *ud)
{
	st_out *o = ud;
	o->idle_deferred = false;
	if (o->dead) {
		free(o);
		return;
	}
	st_out_flush(o);
}

void st_out_idle(st_out *o)
{
	if (o->idle_deferred || !o->buf.n)
		return;
	o->idle_deferred = true;
	st_loop_defer(o->loop, out_idle_task, o);
}

size_t st_out_pending(const st_out *o)
{
	return o->buf.n;
}

uint64_t st_out_flushes(const st_out *o)
{
	return o->flushes;
}

void st_out_free(st_out *o)
{
	if (!o)
		return;
	st_out_flush(o);
	st_buf_free(&o->buf);
	if (o->idle_deferred) {
		o->dead = true; /* the queued idle task frees it */
		return;
	}
	free(o);
}

/* ---- screen helpers ---- */

void st_term_region(st_buf *b, uint16_t rows)
{
	if (rows < 2)
		return;
	/* LF then CUU: a no-op unless the cursor sits on the last row, where
	 * the LF scrolls one line so the cursor ends up inside the region.
	 * DECSTBM homes the cursor, hence save/restore around it. */
	st_buf_printf(b, "\n\033[A\0337\033[1;%ur\0338", (unsigned)rows - 1);
}

void st_term_region_reset(st_buf *b, uint16_t rows)
{
	st_buf_printf(b, "\0337\033[%u;1H\033[2K\033[r\0338", (unsigned)rows);
}

void st_term_status(st_buf *b, uint16_t rows, uint16_t cols, const char *text)
{
	st_buf_printf(b, ST_SYNC_BEGIN "\0337\033[%u;1H\033[2K", (unsigned)rows);
	const unsigned char *p = (const unsigned char *)text;
	size_t n = strlen(text);
	/* The last column stays unwritten: no pending wrap on the bottom row,
	 * and a terminal that draws something wider than counted still never
	 * wraps (which would scroll the whole screen). */
	int w = 0;
	uint32_t prev = 0;
	for (size_t i = 0; i < n;) {
		uint32_t r;
		size_t m = st_utf8_decode(p + i, n - i, &r);
		if (!m)
			break;
		if (r == 0x1b && i + 1 < n && p[i + 1] == '[') {
			/* CSI (SGR colors): zero width, passed through. */
			size_t j = i + 2;
			while (j < n && !(p[j] >= 0x40 && p[j] <= 0x7e))
				j++;
			j = j < n ? j + 1 : n;
			st_buf_put(b, p + i, j - i);
			i = j;
			continue;
		}
		if (r < 0x20) {
			i += m;
			continue;
		}
		int rw = st_width(prev, r);
		if (w + rw > cols - 1)
			break;
		w += rw;
		prev = r;
		st_buf_put(b, p + i, m);
		i += m;
	}
	st_buf_puts(b, "\033[0m\0338" ST_SYNC_END);
}
