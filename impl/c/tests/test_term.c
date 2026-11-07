/* test_term.c - key decoder, line editor, history, flush policy, screen
 * helpers and raw-mode restore. */
#include "sting/base.h"
#include "sting/loop.h"
#include "sting/config.h"
#include "sting/term.h"

#include <fcntl.h>
#include <errno.h>
#if defined(__APPLE__)
#include <util.h>
#else
#include <pty.h>
#endif
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;
#define CHECK(c)                                                                  \
	do {                                                                      \
		if (!(c)) {                                                       \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                               \
		}                                                                 \
	} while (0)

/* ---- decoder ---- */

static st_buf klog;

static void log_key(void *ud, const st_key *k)
{
	static const char *names[] = {"rune", "ctrl", "enter", "tab", "bs", "esc", "up", "down", "left", "right",
				      "home", "end", "ins", "del", "pgup", "pgdn", "F", "paste", "unknown"};
	st_buf_puts(&klog, k->alt ? "A-" : "");
	st_buf_puts(&klog, k->ctrl && k->type != ST_KEY_CTRL ? "C-" : "");
	st_buf_puts(&klog, k->shift ? "S-" : "");
	st_buf_puts(&klog, names[k->type]);
	if (k->type == ST_KEY_RUNE || k->type == ST_KEY_CTRL) {
		char u[4];
		st_buf_putc(&klog, ':');
		st_buf_put(&klog, u, st_utf8_encode(k->rune, u));
	}
	if (k->type == ST_KEY_F)
		st_buf_printf(&klog, "%d", k->fn);
	if (k->type == ST_KEY_PASTE)
		st_buf_printf(&klog, "[%zu:%.*s]", k->n, k->n > 20 ? 20 : (int)k->n, k->text);
	st_buf_putc(&klog, ' ');
}

static const char *decode_all(const char *in, size_t n, size_t chunk)
{
	st_keydec d = {0};
	st_buf_reset(&klog);
	for (size_t i = 0; i < n; i += chunk)
		st_keydec_feed(&d, in + i, i + chunk > n ? n - i : chunk, log_key, NULL);
	if (st_keydec_pending(&d))
		st_keydec_timeout(&d, log_key, NULL);
	st_keydec_free(&d);
	return klog.p ? klog.p : "";
}

static void test_decoder(void)
{
	static const struct {
		const char *in;
		const char *want;
	} cases[] = {
		{"ab\xc3\xa9", "rune:a rune:b rune:é "},
		{"\r\n\t\x7f\x08", "enter enter tab bs bs "},
		{"\x01\x03\x12\x1f\x00", "ctrl:a ctrl:c ctrl:r ctrl:_ ctrl:@ "},
		{"\033[A\033[B\033[C\033[D\033[H\033[F", "up down right left home end "},
		{"\033OA\033OH", "up home "},
		{"\033[1~\033[4~\033[2~\033[3~\033[5~\033[6~\033[7~\033[8~", "home end ins del pgup pgdn home end "},
		{"\033OP\033OQ\033OR\033OS", "F1 F2 F3 F4 "},
		{"\033[15~\033[17~\033[18~\033[19~\033[20~\033[21~\033[23~\033[24~", "F5 F6 F7 F8 F9 F10 F11 F12 "},
		{"\033[11~\033[1;2P", "F1 S-F1 "},
		{"\033[1;3A\033[1;5C\033[3;5~", "A-up C-right C-del "},
		{"\033b\033\r\0331\0330\033\x7f", "A-rune:b A-enter A-rune:1 A-rune:0 A-bs "},
		{"\033\033[A", "A-up "},
		{"\033[Z", "S-tab "},
		{"\033[200~hello\r\nworld\033[201~x", "paste[12:hello\r\nworld] rune:x "},
		{"\033[200~\033[A\x03\033[201~", "paste[4:\033[A\x03] "},
		{"\033", "esc "},
		{"\033[", "A-rune:[ "},
		{"\033[99x", "unknown "},
		{"\xff" "a", "rune:\xef\xbf\xbd rune:a "},
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(cases); i++) {
		size_t n = strlen(cases[i].in);
		if (i == 2)
			n = 5; /* includes the NUL */
		/* Whole, byte by byte and in 3-byte chunks: same keys. */
		for (size_t chunk = 1; chunk <= 3; chunk += 2) {
			const char *got = decode_all(cases[i].in, n, chunk);
			if (strcmp(got, cases[i].want)) {
				fprintf(stderr, "decode %zu chunk %zu: got \"%s\" want \"%s\"\n", i, chunk, got,
					cases[i].want);
				failures++;
			}
		}
		const char *got = decode_all(cases[i].in, n, n ? n : 1);
		CHECK(!strcmp(got, cases[i].want));
	}
	/* Pending: a lone ESC waits for the timeout, a full sequence does not. */
	st_keydec d = {0};
	st_buf_reset(&klog);
	st_keydec_feed(&d, "\033", 1, log_key, NULL);
	CHECK(st_keydec_pending(&d) && klog.n == 0);
	st_keydec_feed(&d, "[A", 2, log_key, NULL);
	CHECK(!st_keydec_pending(&d) && !strcmp(klog.p, "up "));
	/* Split UTF-8 is not "pending" (no ESC), and completes. */
	st_buf_reset(&klog);
	st_keydec_feed(&d, "\xe2\x80", 2, log_key, NULL);
	CHECK(!st_keydec_pending(&d) && klog.n == 0);
	st_keydec_feed(&d, "\xa6", 1, log_key, NULL);
	CHECK(!strcmp(klog.p, "rune:… "));
	st_keydec_free(&d);
	/* Paste over the cap is truncated to ST_PASTE_MAX and still ends. */
	size_t big = ST_PASTE_MAX + 5000;
	char *p = malloc(big + 20);
	memcpy(p, "\033[200~", 6);
	memset(p + 6, 'z', big);
	memcpy(p + 6 + big, "\033[201~q", 7);
	st_buf_reset(&klog);
	memset(&d, 0, sizeof d);
	st_keydec_feed(&d, p, 6 + big + 7, log_key, NULL);
	char want[64];
	snprintf(want, sizeof want, "paste[%u:zzzzzzzzzzzzzzzzzzzz] rune:q ", ST_PASTE_MAX);
	CHECK(!strcmp(klog.p, want));
	st_keydec_free(&d);
	free(p);
	/* Hotkey slots. */
	st_key f3 = {.type = ST_KEY_F, .fn = 3}, f11 = {.type = ST_KEY_F, .fn = 11};
	st_key a0 = {.type = ST_KEY_RUNE, .rune = '0', .alt = true}, a7 = {.type = ST_KEY_RUNE, .rune = '7', .alt = true};
	st_key r7 = {.type = ST_KEY_RUNE, .rune = '7'};
	CHECK(st_key_slot(&f3) == 3 && st_key_slot(&f11) == 0 && st_key_slot(&a0) == 10 && st_key_slot(&a7) == 7 &&
	      st_key_slot(&r7) == 0);
}

/* ---- editor ---- */

static const char *route_stub(void *ud, const char *text, size_t n)
{
	/* Unbalanced quote -> more; '?' at end -> llm; "/x" -> meta. */
	size_t q = 0;
	for (size_t i = 0; i < n; i++)
		q += text[i] == '\'';
	if (q % 2)
		return "more";
	if (n && text[0] == '/')
		return "meta";
	if (n && text[n - 1] == '?')
		return "llm";
	return n ? "shell" : "none";
}

static st_editor *cur_ed;
static st_ed_result last_res;
static void ed_key(void *ud, const st_key *k)
{
	last_res = st_editor_key(cur_ed, k);
}

static st_ed_result keys(st_editor *e, const char *s)
{
	st_keydec d = {0};
	cur_ed = e;
	last_res = ST_ED_IGNORED;
	st_keydec_feed(&d, s, strlen(s), ed_key, NULL);
	if (st_keydec_pending(&d))
		st_keydec_timeout(&d, ed_key, NULL);
	st_keydec_free(&d);
	return last_res;
}

static void submit_text(st_editor *e, char *out, size_t cap)
{
	size_t n;
	const char *t = st_editor_text(e, &n);
	snprintf(out, cap, "%.*s", (int)n, t);
}

static void test_editor(void)
{
	char tmp[] = "/tmp/sting-ed-XXXXXX";
	CHECK(mkdtemp(tmp) != NULL);
	char path[256];
	snprintf(path, sizeof path, "%s/state/sting/history", tmp);
	st_editor *e = st_editor_new(path, route_stub, NULL);
	char got[256];

	CHECK(keys(e, "echo hi\r") == ST_ED_SUBMIT);
	submit_text(e, got, sizeof got);
	CHECK(!strcmp(got, "echo hi") && !strcmp(st_editor_force(e), ""));
	/* Alt-Enter forces llm. */
	CHECK(keys(e, "ls\033\r") == ST_ED_SUBMIT && !strcmp(st_editor_force(e), "llm"));
	/* Movement and editing: Ctrl-A, Ctrl-E, Ctrl-B, Ctrl-F, Delete, Backspace. */
	CHECK(keys(e, "world\x01hello \x05!\x02\x02\x7fX\r") == ST_ED_SUBMIT);
	submit_text(e, got, sizeof got);
	CHECK(!strcmp(got, "hello worXd!"));
	CHECK(keys(e, "abc\033[D\033[D\033[3~\r") == ST_ED_SUBMIT);
	submit_text(e, got, sizeof got);
	CHECK(!strcmp(got, "ac"));
	/* Words: Alt-B, Alt-F, Alt-D, Ctrl-W, kill ring with append, Ctrl-Y, Alt-Y. */
	CHECK(keys(e, "one two three\033b\033b\033d\r") == ST_ED_SUBMIT);
	submit_text(e, got, sizeof got);
	CHECK(!strcmp(got, "one  three"));
	CHECK(keys(e, "aa bb cc\x17\x17\x19\r") == ST_ED_SUBMIT); /* two kills join, yank both */
	submit_text(e, got, sizeof got);
	CHECK(!strcmp(got, "aa bb cc"));
	CHECK(keys(e, "first\x15second\x15\x19\033y\r") == ST_ED_SUBMIT); /* yank-pop to older */
	submit_text(e, got, sizeof got);
	CHECK(!strcmp(got, "first"));
	CHECK(keys(e, "x\x01\x0b\x19\x19\r") == ST_ED_SUBMIT); /* Ctrl-K then yank twice */
	submit_text(e, got, sizeof got);
	CHECK(!strcmp(got, "xx"));
	/* UTF-8 aware deletion. */
	CHECK(keys(e, "h\xc3\xa9\xe2\x80\xa6\x7f\x7f\r") == ST_ED_SUBMIT);
	submit_text(e, got, sizeof got);
	CHECK(!strcmp(got, "h"));
	/* Ctrl-C clears; Ctrl-D on empty is EOF, otherwise delete. */
	CHECK(keys(e, "junk\x03") == ST_ED_CANCEL);
	CHECK(keys(e, "\x04") == ST_ED_EOF);
	CHECK(keys(e, "ab\x01\x04\r") == ST_ED_SUBMIT);
	submit_text(e, got, sizeof got);
	CHECK(!strcmp(got, "b"));
	CHECK(keys(e, "\x0c") == ST_ED_CLEAR);
	/* Hotkeys: F2, Alt-0. */
	CHECK(keys(e, "\033OQ") == ST_ED_HOTKEY && st_editor_slot(e) == 2);
	CHECK(keys(e, "\0330") == ST_ED_HOTKEY && st_editor_slot(e) == 10);
	/* Continuation: an open quote makes Enter insert a newline. */
	CHECK(keys(e, "echo 'a\r") == ST_ED_NONE);
	CHECK(!strcmp(st_editor_buffer(e, NULL), "echo 'a\n"));
	CHECK(keys(e, "b'\r") == ST_ED_SUBMIT);
	submit_text(e, got, sizeof got);
	CHECK(!strcmp(got, "echo 'a\nb'"));
	/* Load replaces the buffer (remote continuation). */
	st_editor_load(e, "x\n", 2);
	CHECK(keys(e, "y\r") == ST_ED_SUBMIT);
	submit_text(e, got, sizeof got);
	CHECK(!strcmp(got, "x\ny"));
	/* Paste: inserted literally, CR -> LF, never submits. */
	CHECK(keys(e, "\033[200~a\rb\r\nc\033[201~") == ST_ED_NONE);
	CHECK(keys(e, "\r") == ST_ED_SUBMIT);
	submit_text(e, got, sizeof got);
	CHECK(!strcmp(got, "a\nb\nc"));

	/* History: skip empty, space-prefixed and consecutive duplicates. */
	size_t before = st_editor_history_len(e);
	keys(e, "\r");
	keys(e, " secret\r");
	keys(e, "dup\r");
	keys(e, "dup\r");
	CHECK(st_editor_history_len(e) == before + 1);
	/* Up/Down navigation restores the edited line. */
	keys(e, "draft");
	keys(e, "\033[A");
	keys(e, "\033[A");
	keys(e, "\033[B\033[B");
	CHECK(keys(e, "\r") == ST_ED_SUBMIT);
	submit_text(e, got, sizeof got);
	CHECK(!strcmp(got, "draft"));
	keys(e, "\033[A\r");
	submit_text(e, got, sizeof got);
	CHECK(!strcmp(got, "draft"));
	/* Up inside a multi-line buffer moves lines, not history. */
	keys(e, "\033[200~l1\nl2\033[201~\033[Ax\r");
	submit_text(e, got, sizeof got);
	CHECK(!strcmp(got, "l1x\nl2"));
	/* Ctrl-R: incremental, Ctrl-R again for older, Enter accepts and submits. */
	keys(e, "make test\r");
	keys(e, "make build\r");
	keys(e, "ls\r");
	CHECK(keys(e, "\x12make\r") == ST_ED_SUBMIT);
	submit_text(e, got, sizeof got);
	CHECK(!strcmp(got, "make build"));
	CHECK(keys(e, "\x12make\x12\r") == ST_ED_SUBMIT);
	submit_text(e, got, sizeof got);
	CHECK(!strcmp(got, "make test"));
	/* Ctrl-G cancels and restores; other keys accept then apply. */
	keys(e, "orig\x12mak\x07");
	CHECK(keys(e, "\r") == ST_ED_SUBMIT);
	submit_text(e, got, sizeof got);
	CHECK(!strcmp(got, "orig"));
	keys(e, "\x12make t\x05!\r");
	submit_text(e, got, sizeof got);
	CHECK(!strcmp(got, "make test!"));
	st_buf r = {0};
	keys(e, "\x12nomatch");
	st_editor_render(e, &r, 80);
	CHECK(strstr(r.p, "(failed reverse-i-search)`nomatch': ") != NULL);
	keys(e, "\x03");
	st_buf_free(&r);
	size_t hn = st_editor_history_len(e);
	st_editor_free(e);

	/* The file persists with escaping; a new editor reloads the same list. */
	e = st_editor_new(path, route_stub, NULL);
	CHECK(st_editor_history_len(e) == hn);
	int found = 0;
	for (size_t i = 0; i < st_editor_history_len(e); i++)
		found |= !strcmp(st_editor_history_at(e, i), "echo 'a\nb'");
	CHECK(found);
	struct stat sb;
	CHECK(stat(path, &sb) == 0 && (sb.st_mode & 0777) == 0600);
	FILE *f = fopen(path, "r");
	char line[256];
	int escaped = 0;
	while (fgets(line, sizeof line, f))
		escaped |= !strcmp(line, "echo 'a\\nb'\n");
	fclose(f);
	CHECK(escaped);
	/* Bounded by history.size (default 1000): 2500 entries keep the newest
	 * 1000; the file is compacted on load. */
	const size_t max = (size_t)st_config_current()->history.size;
	CHECK(max == 1000);
	for (int i = 0; i < 2500; i++) {
		char t[32];
		snprintf(t, sizeof t, "cmd %d", i);
		st_editor_history_add(e, t, strlen(t));
	}
	CHECK(st_editor_history_len(e) == max);
	CHECK(!strcmp(st_editor_history_at(e, max - 1), "cmd 2499"));
	st_editor_free(e);
	e = st_editor_new(path, NULL, NULL);
	CHECK(st_editor_history_len(e) == max && !strcmp(st_editor_history_at(e, 0), "cmd 1500"));
	st_editor_free(e);
	e = st_editor_new(path, NULL, NULL);
	CHECK(st_editor_history_len(e) == max);
	f = fopen(path, "r");
	int lines = 0;
	while (fgets(line, sizeof line, f))
		lines++;
	fclose(f);
	CHECK(lines == (int)max);
	st_editor_free(e);
	/* history.size = 3 keeps three; 0 keeps nothing and writes no file */
	const st_config *saved = st_config_current();
	st_config conf = *saved;
	conf.history.size = 3;
	st_config_set_current(&conf);
	e = st_editor_new(path, NULL, NULL);
	CHECK(st_editor_history_len(e) == 3 && !strcmp(st_editor_history_at(e, 2), "cmd 2499"));
	st_editor_free(e);
	unlink(path);
	conf.history.size = 0;
	e = st_editor_new(path, NULL, NULL);
	st_editor_history_add(e, "ls", 2);
	CHECK(st_editor_history_len(e) == 0 && access(path, F_OK) != 0);
	st_editor_free(e);
	st_config_set_current(saved);
	char d1[300];
	snprintf(d1, sizeof d1, "%s/state/sting", tmp);
	rmdir(d1);
	snprintf(d1, sizeof d1, "%s/state", tmp);
	rmdir(d1);
	rmdir(tmp);

	setenv("XDG_STATE_HOME", "/x/state", 1);
	char *hp = st_history_default_path();
	CHECK(!strcmp(hp, "/x/state/sting/history"));
	free(hp);
	unsetenv("XDG_STATE_HOME");
	setenv("HOME", "/h", 1);
	hp = st_history_default_path();
	CHECK(!strcmp(hp, "/h/.local/state/sting/history"));
	free(hp);
}

static int count_str(const char *hay, const char *needle)
{
	int n = 0;
	for (const char *p = hay; (p = strstr(p, needle)); p += strlen(needle))
		n++;
	return n;
}

static bool has_suffix(const st_buf *b, const char *s)
{
	size_t n = strlen(s);
	return b->n >= n && !memcmp(b->p + b->n - n, s, n);
}

static void test_render(void)
{
	st_editor *e = st_editor_new(NULL, route_stub, NULL);
	st_editor_set_prompt(e, "\033[32m", "proj $ ");
	st_buf b = {0};
	keys(e, "ls");
	st_editor_render(e, &b, 80);
	/* Styled prompt, then the text; the cursor is placed by reprinting its
	 * row up to the cursor (no CSI n C). */
	CHECK(strstr(b.p, "\033[32mproj $ \033[0mls") != NULL);
	CHECK(has_suffix(&b, "\033[K\r\033[32mproj $ \033[0mls\033[0m"));
	CHECK(strstr(b.p, "C") == NULL);
	CHECK(strstr(b.p, "\033[J") == NULL); /* never clears the status row */
	st_editor_free(e);

	/* Go TestEditorRenderWrap. */
	e = st_editor_new(NULL, route_stub, NULL);
	st_editor_set_prompt(e, "", "p $ ");
	st_buf_reset(&b);
	keys(e, "xxxxxxxxxxxxxxxxxxxxxxxxx"); /* 25 */
	/* 9 usable columns (the last is never written): 4 + 25 = 29 -> 9+9+9+2. */
	st_editor_render(e, &b, 10);
	CHECK(count_str(b.p, "\r\n") == 3);
	CHECK(strstr(b.p, "p $ xxxxx\033[K\r\nxxxxxxxxx\033[K\r\nxxxxxxxxx\033[K\r\nxx\033[K") != NULL);
	CHECK(has_suffix(&b, "\033[K\rxx\033[0m"));
	/* Redraw goes up from row 3, clears the three stale rows, comes back
	 * up and reprints "p $ a" to land between a and b. */
	st_buf_reset(&b);
	keys(e, "\x15" "ab\033[D");
	st_editor_render(e, &b, 10);
	CHECK(!strncmp(b.p, "\033[3A\r", 5));
	CHECK(count_str(b.p, "\r\n\033[K") == 3);
	CHECK(has_suffix(&b, "\033[3A\rp $ a\033[0m"));
	/* 4 + 6 = 10 > 9: the third wide character wraps. */
	st_buf_reset(&b);
	keys(e, "\x15" "\xe4\xb8\x96\xe4\xb8\x96\xe4\xb8\x96");
	st_editor_render(e, &b, 10);
	CHECK(strstr(b.p, "p $ \xe4\xb8\x96\xe4\xb8\x96\033[K\r\n\xe4\xb8\x96") != NULL);
	CHECK(count_str(b.p, "\r\n") == 1 && has_suffix(&b, "\r\xe4\xb8\x96\033[0m"));
	/* VS16 emoji: 2 cells each, 4 + 8 > 9 -> 2 rows. */
	st_buf_reset(&b);
	keys(e, "\x15" "\xe2\x9a\xa0\xef\xb8\x8f\xe2\x9a\xa0\xef\xb8\x8f\xe2\x9a\xa0\xef\xb8\x8f\xe2\x9a\xa0\xef\xb8\x8f");
	st_editor_render(e, &b, 10);
	CHECK(count_str(b.p, "\r\n") == 1);
	CHECK(strstr(b.p, "p $ \xe2\x9a\xa0\xef\xb8\x8f\xe2\x9a\xa0\xef\xb8\x8f\033[K\r\n") != NULL);
	st_buf_reset(&b);
	st_editor_commit(e, &b);
	CHECK(!strcmp(b.p, "\r\n"));

	/* Go TestEditorContinuation: continuation rows use a dim "> ". */
	st_editor_set_prompt(e, "", "d $ ");
	st_buf_reset(&b);
	keys(e, "\x15" "echo 'x\r");
	st_editor_render(e, &b, 80);
	CHECK(strstr(b.p, "\r\n\033[2m> \033[0m") != NULL);
	st_buf_reset(&b);
	st_editor_erase(e, &b);
	CHECK(!strcmp(b.p, "\033[1A\r\033[K\r\n\033[K\033[1A"));
	st_buf_reset(&b);
	st_editor_erase(e, &b); /* nothing on screen */
	CHECK(b.n == 0);
	st_buf_free(&b);
	st_editor_free(e);
}

/* ---- flush policy ---- */

static void stop_cb(st_loop *l, void *ud)
{
	st_loop_stop(l);
}

static int64_t first_write_ns;
static int reader_fd;
static size_t got_bytes;
static int reads;
static void on_read(st_loop *l, int fd, uint32_t ev, void *ud)
{
	char buf[65536];
	ssize_t r = read(fd, buf, sizeof buf);
	if (r > 0) {
		if (!first_write_ns)
			first_write_ns = st_mono_ns();
		got_bytes += (size_t)r;
		reads++;
	}
}

static void producer_idle(st_loop *l, void *ud)
{
	st_out *o = ud;
	st_out_write(o, "x", 1);
	st_out_idle(o);
}

static void test_out(void)
{
	st_loop *l = st_loop_new();
	int p[2];
	CHECK(pipe(p) == 0);
#if defined(__linux__)
	fcntl(p[1], F_SETPIPE_SZ, 1 << 20);
#endif
	reader_fd = p[0];
	st_loop_add_fd(l, p[0], ST_EV_READ, on_read, NULL);
	st_out *o = st_out_new(l, p[1]);

	/* Many small writes within one iteration: one flush after 8 ms max. */
	int64_t t0 = st_mono_ns();
	for (int i = 0; i < 100; i++)
		st_out_write(o, "abc", 3);
	CHECK(st_out_flushes(o) == 0 && st_out_pending(o) == 300);
	st_loop_timer(l, 30 * 1000000, stop_cb, NULL);
	st_loop_run(l);
	CHECK(st_out_flushes(o) == 1 && got_bytes == 300);
	CHECK(first_write_ns - t0 >= ST_OUT_MAX_DELAY_NS && first_write_ns - t0 < 25 * 1000000);

	/* 16 KiB: flushed at once, with one write. */
	char big[ST_OUT_HIGH_WATER];
	memset(big, 'y', sizeof big);
	st_out_write(o, big, sizeof big);
	CHECK(st_out_flushes(o) == 2 && st_out_pending(o) == 0);

	/* Idle producer: flushed at the end of this loop iteration (< 8 ms). */
	st_loop_timer(l, 5 * 1000000, stop_cb, NULL); /* drain the 16 KiB first */
	st_loop_run(l);
	first_write_ns = 0;
	got_bytes = 0;
	st_loop_defer(l, producer_idle, o);
	t0 = st_mono_ns();
	st_loop_timer(l, 20 * 1000000, stop_cb, NULL);
	st_loop_run(l);
	CHECK(got_bytes == 1 && st_out_flushes(o) == 3);
	CHECK(first_write_ns - t0 < ST_OUT_MAX_DELAY_NS);
	st_out_write(o, "tail", 4);
	st_out_free(o); /* flushes */
	char buf[8];
	CHECK(read(p[0], buf, sizeof buf) == 4);
	st_loop_del_fd(l, p[0]);
	close(p[0]);
	close(p[1]);
	st_loop_free(l);
}

/* ---- screen helpers ---- */

struct out_failure {
	st_loop *loop;
	int calls, error;
};

static void output_failed(void *ud, int error)
{
	struct out_failure *f = ud;
	f->calls++;
	f->error = error;
	st_loop_stop(f->loop);
}

static void test_out_failure(void)
{
	st_loop *loop = st_loop_new();
	struct out_failure f = {.loop = loop};
	int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
	CHECK(fd >= 0);
	st_out *out = st_out_new(loop, fd);
	st_out_on_error(out, output_failed, &f);
	CHECK(st_out_error(out) == 0);
	st_out_puts(out, "timer must report the real write failure");
	uint64_t watchdog = st_loop_timer(loop, 1000000000, stop_cb, NULL);
	st_loop_run(loop);
	st_loop_cancel_timer(loop, watchdog);
	CHECK(f.calls == 1 && f.error == EBADF && st_out_error(out) == EBADF);
	CHECK(st_out_pending(out) == 0);
	st_out_puts(out, "discard after failure");
	st_out_flush(out);
	CHECK(f.calls == 1 && st_out_pending(out) == 0);
	st_out_free(out);
	CHECK(fcntl(fd, F_GETFD) >= 0); /* borrowed descriptor, never owned */
	close(fd);

	/* Destruction must not call into an owner that is already tearing down. */
	fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
	out = st_out_new(loop, fd);
	st_out_on_error(out, output_failed, &f);
	st_out_puts(out, "destructor flush failure");
	st_out_free(out);
	CHECK(f.calls == 1);
	close(fd);
	st_loop_free(loop);
}

static void test_screen(void)
{
	st_buf b = {0};
	st_term_status(&b, 24, 10, "agents \033[2m1\033[0m 0123456789");
	CHECK(strstr(b.p, "\033[24;1H\033[2K") != NULL);
	/* Truncated at 9 cells: the last column stays unwritten. */
	CHECK(strstr(b.p, "agents \033[2m1\033[0m \033[0m") != NULL);
	st_buf_reset(&b);
	st_term_status(&b, 24, 10, "ok \xe2\x9c\x85\xe2\x9c\x85 x"); /* "ok ✅" fills 5, the second ✅ ends at 7 */
	CHECK(strstr(b.p, "ok \xe2\x9c\x85\xe2\x9c\x85 x\033[0m") != NULL);
	st_buf_reset(&b);
	st_term_status(&b, 24, 8, "ok \xe2\x9c\x85\xe2\x9c\x85 x"); /* 7 usable: ✅✅ ends at 7, " x" dropped */
	CHECK(strstr(b.p, "ok \xe2\x9c\x85\xe2\x9c\x85\033[0m") != NULL);
	CHECK(!strncmp(b.p, ST_SYNC_BEGIN, strlen(ST_SYNC_BEGIN)));
	CHECK(b.n > strlen(ST_SYNC_END) && !strcmp(b.p + b.n - strlen(ST_SYNC_END), ST_SYNC_END));
	st_buf_reset(&b);
	st_term_region(&b, 24);
	CHECK(strstr(b.p, "\033[1;23r") != NULL);
	st_buf_reset(&b);
	st_term_region_reset(&b, 24);
	CHECK(strstr(b.p, "\033[24;1H\033[2K\033[r") != NULL);
	st_buf_free(&b);
}

/* Go TestRuneWidth. */
static void test_width(void)
{
	static const struct {
		uint32_t r;
		int w;
	} runes[] = {
		{'a', 1},     {0xe9, 1},    {0x301, 0},   {0x200d, 0},  {0x200b, 0},  {0xad, 1},
		{0xfe0f, 0},  {0x4e16, 2},  {0xff21, 2},  {0xd55c, 2},  {0x1161, 0},  {0x2705, 2},
		{0x274c, 2},  {0x26a0, 1},  {0x2764, 1},  {0x1f468, 2}, {0x1f1eb, 2}, {0x2026, 1},
		{0x2502, 1},  {0x01, 2},    {0x231a, 2},
	};
	for (size_t i = 0; i < sizeof runes / sizeof runes[0]; i++) {
		int got = st_rune_width(runes[i].r);
		if (got != runes[i].w) {
			fprintf(stderr, "st_rune_width(U+%04X) = %d, want %d\n", (unsigned)runes[i].r, got, runes[i].w);
			failures++;
		}
	}
	static const struct {
		const char *s;
		int w;
	} strs[] = {
		{"\xe2\x9a\xa0\xef\xb8\x8f", 2},                                         /* ⚠️ */
		{"\xe2\x9d\xa4\xef\xb8\x8fx", 3},                                        /* ❤️x */
		{"a\xef\xb8\x8f", 1},                                                    /* a + VS16 */
		{"e\xcc\x81", 1},                                                        /* e + combining acute */
		{"\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7", 6}, /* 👨‍👩‍👧 */
		{"\xf0\x9f\x87\xab\xf0\x9f\x87\xb7", 4},                                 /* 🇫🇷 */
		{"ok \xe2\x9c\x85", 5},                                                  /* ok ✅ */
	};
	for (size_t i = 0; i < sizeof strs / sizeof strs[0]; i++) {
		int got = st_string_width(strs[i].s, strlen(strs[i].s));
		if (got != strs[i].w) {
			fprintf(stderr, "st_string_width(%s) = %d, want %d\n", strs[i].s, got, strs[i].w);
			failures++;
		}
	}
	/* Reserve: a text-default emoji keeps 2 cells free for a later VS16;
	 * marks and VS16 never start a row. */
	CHECK(st_reserve(0, 0x2764) == 2 && st_reserve(0x2764, 0xfe0f) == 0 && st_reserve(0, 0x301) == 0);
	CHECK(st_reserve(0, 'a') == 1 && st_reserve(0, 0x2705) == 2 && st_width(0x2764, 0xfe0f) == 1);
}

/* ---- raw mode: restored on exit and on a fatal signal ---- */

static void test_raw_restore(void)
{
	for (int mode = 0; mode < 3; mode++) {
		int master;
		pid_t pid = forkpty(&master, NULL, NULL, NULL);
		if (pid == 0) {
			if (st_term_raw(0) < 0)
				_exit(90);
			struct termios t;
			tcgetattr(0, &t);
			if (t.c_lflag & (ICANON | ECHO))
				_exit(91);
			if (mode == 0)
				exit(0); /* atexit restores */
			if (mode == 1)
				raise(SIGTERM);
			st_term_restore();
			tcgetattr(0, &t);
			_exit(t.c_lflag & ICANON ? 0 : 92);
		}
		/* Probe the slave's modes after the child is gone via a second open. */
		int status;
		char sink[256];
		while (waitpid(pid, &status, WNOHANG) == 0)
			if (read(master, sink, sizeof sink) < 0)
				usleep(1000);
		int sl = -1;
		char *name = ptsname(master);
		if (mode != 2 && name)
			sl = open(name, O_RDWR | O_NOCTTY);
		if (sl >= 0) {
			struct termios t;
			tcgetattr(sl, &t);
			CHECK(t.c_lflag & ICANON);
			CHECK(t.c_lflag & ECHO);
			close(sl);
		}
		if (mode == 1)
			CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM);
		else
			CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
		close(master);
	}
}

int main(void)
{
	test_decoder();
	test_editor();
	test_render();
	test_out();
	test_out_failure();
	test_screen();
	test_width();
	test_raw_restore();
	st_buf_free(&klog);
	if (failures) {
		fprintf(stderr, "test_term: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_term: ok");
	return 0;
}
