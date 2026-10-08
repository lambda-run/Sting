/* ui.c - the inverted terminal (spec/protocol.md section 4) and its
 * session commands: `sting` / `sting shell` (local terminal + session),
 * `sting serve` (headless session), `sting attach` (remote terminal).
 * Same behavior as worktrees/go/ui (ui.go, render.go, track.go, meta.go,
 * attach.go).
 *
 * Every submitted line is classified (spec/classify.md): valid bash runs
 * in the persistent PTY shell with raw passthrough; everything else goes
 * to the default agent ("main"), whose stream is written straight to the
 * terminal. The app is also the "ui" actor of the session, so attached
 * members and agents share it.
 */
#include "sting/actor.h"
#include "sting/agent.h"
#include "sting/base.h"
#include "sting/classify.h"
#include "sting/config.h"
#include "sting/hooks.h"
#include "sting/json.h"
#include "sting/loop.h"
#include "sting/session.h"
#include "sting/shell.h"
#include "sting/term.h"
#include "sting/types.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "cmd.h"

#define DEFAULT_AGENT "main"
#define MAX_SPAWN 16
#define COL_UNKNOWN (-1)

#define SGR_RESET "\033[0m"
#define SGR_DIM "\033[2m"
#define SGR_RED "\033[31m"
#define SGR_GREEN "\033[32m"
#define SGR_BOLD "\033[1m"
#define SGR_MAGENTA "\033[35m"
#define SGR_YELLOW "\033[33m"

static const char help_text[] =
	"Sting: valid bash runs in your shell; anything else goes to the agent.\n"
	"  $ cmd         force shell          Alt-Enter   force the agent\n"
	"  Ctrl-C        clear line / cancel the agent / interrupt the command\n"
	"  Ctrl-D        quit (empty line)    Ctrl-R      search history\n"
	"/help                       this help\n"
	"/quit                       end the session\n"
	"/agents                     list agents and their states\n"
	"/spawn N task\xe2\x80\xa6              start N agents on one task, each in its own RAM sandbox\n"
	"/stop [agent]               cancel an agent's running task (sandbox kept)\n"
	"/diff [agent]               list an agent's sandbox changes\n"
	"/apply [agent] [paths\xe2\x80\xa6]     write sandbox changes to disk\n"
	"/judge [agent]              judge the agent's last task now\n"
	"/model provider/model       set the model for new tasks\n"
	"/login claude|codex         log in with a subscription account\n"
	"/hook push SLOT action      push builtin:\xe2\x80\xa6 shell:\xe2\x80\xa6 or llm:\xe2\x80\xa6 onto F1-F10 / alt-N / an event\n"
	"/hook pop SLOT | /hook list\n"
	"Hotkeys: F1-F10 and Alt-1..Alt-0 fire the top action of their slot.";

static const char attach_usage[] =
	"usage: sting attach [session]\n"
	"\n"
	"Joins a running session (sting or sting serve) as another member: you see\n"
	"every event (shell output, agent streams, verdicts) and your lines are\n"
	"classified and run by the session exactly like the owner's.\n"
	"Without a session name: \"default\", else the only live session.\n"
	"\n"
	"Limits: the keyboard is never passed through to the session's PTY (spec\n"
	"\xc2\xa7" "3: only the owner's terminal gets passthrough), so full-screen or\n"
	"interactive programs started from here cannot be driven from here; Ctrl-C\n"
	"interrupts the running command or cancels the agent instead. Ctrl-D on an\n"
	"empty line detaches; /quit ends the whole session.";

/* ---- small helpers ---- */

static st_str S(const char *s)
{
	return (st_str){(char *)s, s ? strlen(s) : 0};
}

static st_address A(const char *s)
{
	return (st_address){S(s), 0};
}

static bool str_is(st_str s, const char *c)
{
	size_t n = strlen(c);
	return s.n == n && (n == 0 || !memcmp(s.p, c, n));
}

static char *dupstr(st_str s)
{
	return st_xstrndup(s.p ? s.p : "", s.n);
}

static const char *base_name(const char *path)
{
	if (!path || !*path)
		return "";
	const char *s = strrchr(path, '/');
	if (!s)
		return path;
	if (s[1] == '\0')
		return s == path ? "/" : s + 1; /* "/" only for the root itself */
	return s + 1;
}

static const char *user_name(char *buf, size_t n)
{
	const char *u = getenv("USER");
	if (u && *u)
		snprintf(buf, n, "%s", u);
	else
		snprintf(buf, n, "uid%u", (unsigned)getuid());
	return buf;
}

static bool live(const char *path)
{
	struct sockaddr_un sa = {.sun_family = AF_UNIX};
	if (strlen(path) >= sizeof sa.sun_path)
		return false;
	strcpy(sa.sun_path, path);
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return false;
	bool ok = connect(fd, (struct sockaddr *)&sa, sizeof sa) == 0;
	close(fd);
	return ok;
}

/* Go oneLine + cut: newlines/tabs become spaces, other controls dropped,
 * shortened to n columns with a trailing "…". */
static void one_line_cut(st_buf *out, const char *t, size_t tn, int n)
{
	st_buf b = {0};
	for (size_t i = 0; i < tn; i++) {
		unsigned char c = (unsigned char)t[i];
		if (c == '\n' || c == '\r' || c == '\t')
			st_buf_putc(&b, ' ');
		else if (c >= 0x20 && c != 0x7f)
			st_buf_putc(&b, (char)c);
	}
	if (!b.p)
		st_buf_put(&b, "", 0);
	if (st_string_width(b.p, b.n) <= n) {
		st_buf_put(out, b.p, b.n);
		st_buf_free(&b);
		return;
	}
	int w = 0;
	uint32_t prev = 0;
	for (size_t i = 0; i < b.n;) {
		uint32_t r;
		size_t m = st_utf8_decode((const unsigned char *)b.p + i, b.n - i, &r);
		if (!m)
			break;
		int rw = st_width(prev, r);
		if (w + rw > n - 1) {
			st_buf_put(out, b.p, i);
			st_buf_puts(out, "\xe2\x80\xa6");
			st_buf_free(&b);
			return;
		}
		w += rw;
		prev = r;
		i += m;
	}
	st_buf_put(out, b.p, b.n);
	st_buf_free(&b);
}

/* ---- status line segments (spec/protocol.md section 4) ---- */

#define STATUS_SEGS 8

/* The status line in display order; drop orders what goes first when it
 * is too wide: 1 first, 0 never (Go statusSeg). */
typedef struct {
	char *text[STATUS_SEGS];
	int drop[STATUS_SEGS];
	size_t n;
} status_line;

/* Appends b's text as a segment and frees b. */
static void status_take(status_line *l, int drop, st_buf *b)
{
	if (l->n < STATUS_SEGS) {
		l->text[l->n] = st_xstrndup(b->p ? b->p : "", b->n);
		l->drop[l->n++] = drop;
	}
	st_buf_free(b);
}

static void status_free(status_line *l)
{
	for (size_t i = 0; i < l->n; i++)
		free(l->text[i]);
	l->n = 0;
}

static bool status_equal(const status_line *a, const status_line *b)
{
	if (a->n != b->n)
		return false;
	for (size_t i = 0; i < a->n; i++)
		if (a->drop[i] != b->drop[i] || strcmp(a->text[i], b->text[i]))
			return false;
	return true;
}

/* Renders the segments as " a │ b │ c" within width cells, dropping whole
 * segments (lowest drop rank first) until the line fits; when only
 * undroppable segments are left and they still do not fit, the line is
 * cut with "…" (Go fitStatus). */
static void status_fit(const status_line *l, int width, st_buf *out)
{
	bool keep[STATUS_SEGS];
	for (size_t i = 0; i < l->n; i++)
		keep[i] = true;
	st_buf line = {0};
	for (;;) {
		st_buf_reset(&line);
		bool first = true;
		for (size_t i = 0; i < l->n; i++) {
			if (!keep[i])
				continue;
			st_buf_puts(&line, first ? " " : " \xe2\x94\x82 ");
			st_buf_puts(&line, l->text[i]);
			first = false;
		}
		if (!line.p)
			st_buf_put(&line, "", 0);
		if (st_string_width(line.p, line.n) <= width) {
			st_buf_put(out, line.p, line.n);
			break;
		}
		int drop = -1;
		for (size_t i = 0; i < l->n; i++)
			if (keep[i] && l->drop[i] > 0 && (drop < 0 || l->drop[i] < l->drop[drop]))
				drop = (int)i;
		if (drop < 0) {
			one_line_cut(out, line.p, line.n, width);
			break;
		}
		keep[drop] = false;
	}
	st_buf_free(&line);
}

/* ---- screen: everything drawn on the real terminal (Go render.go) ---- */

typedef struct screen {
	st_loop *loop;
	st_out *out;
	st_buf tmp;
	int rows, cols;
	st_editor *ed;
	void (*prompt)(void *ud);
	void *pud;
	bool ed_shown, ed_below, want_ed, status_on, sync_open, frame_queued;
	int col;     /* cells used on the current output row (st_width), COL_UNKNOWN after raw bytes */
	st_buf row;  /* bytes of the current output row from its start, for reprinting */
	bool row_ok; /* row is complete (false after raw bytes or a resize) */
	uint32_t prev; /* last rune on the row (for st_width's VS16 rule) */
	status_line status;
} screen;

/* Bounds the bytes kept for reprinting the current row; a row with more
 * (combining-mark floods) is simply not reprinted. */
#define MAX_ROW (4 << 10)

static void scr_frame(st_loop *l, void *ud);

static void scr_touch(screen *s)
{
	if (!s->frame_queued) {
		s->frame_queued = true;
		st_loop_defer(s->loop, scr_frame, s);
	}
}

static void scr_put(screen *s, const char *str)
{
	st_out_write(s->out, str, strlen(str));
	scr_touch(s);
}

static void scr_tmp(screen *s)
{
	st_out_write(s->out, s->tmp.p, s->tmp.n);
	st_buf_reset(&s->tmp);
	scr_touch(s);
}

static void scr_open_sync(screen *s)
{
	if (!s->sync_open) {
		scr_put(s, ST_SYNC_BEGIN);
		s->sync_open = true;
	}
}

static void scr_draw_status(screen *s)
{
	if (!s->status_on)
		return;
	st_buf line = {0};
	status_fit(&s->status, s->cols - 1, &line);
	st_term_status(&s->tmp, (uint16_t)s->rows, (uint16_t)s->cols, line.p ? line.p : "");
	st_buf_free(&line);
	scr_tmp(s);
}

static void scr_begin(screen *s)
{
	st_term_region(&s->tmp, (uint16_t)s->rows);
	scr_tmp(s);
	scr_put(s, ST_PASTE_ON);
	s->status_on = true;
	scr_draw_status(s);
}

/* Takes l's segments (l is emptied either way). */
static void scr_set_status(screen *s, status_line *l)
{
	if (status_equal(&s->status, l)) {
		status_free(l);
		return;
	}
	status_free(&s->status);
	s->status = *l;
	l->n = 0;
	scr_draw_status(s);
}

/* Records that the cursor is at the start of a fresh row on which style is
 * active. */
static void scr_new_row(screen *s, const char *style)
{
	s->col = 0;
	s->prev = 0;
	s->row_ok = true;
	st_buf_reset(&s->row);
	st_buf_puts(&s->row, style);
}

/* Removes the line editor. If it sat below a partial stream row, the
 * cursor goes back up and that row is reprinted from its start, so the
 * terminal itself puts the cursor after the last character: no column
 * arithmetic that could disagree with how it drew wide or combining
 * characters. */
static void scr_hide_editor(screen *s)
{
	if (!s->ed_shown)
		return;
	scr_open_sync(s);
	st_editor_erase(s->ed, &s->tmp);
	scr_tmp(s);
	s->ed_shown = false;
	if (!s->ed_below)
		return;
	s->ed_below = false;
	if (s->row_ok && s->col > 0) {
		scr_put(s, "\033[A\r\033[K");
		st_out_write(s->out, s->row.p, s->row.n);
		return;
	}
	/* The row's content is unknown (raw PTY bytes): continue on the
	 * editor's row instead. */
	scr_new_row(s, "");
}

static void scr_show_editor(screen *s)
{
	scr_open_sync(s);
	if (!s->ed_shown) {
		s->ed_below = s->col != 0;
		if (s->ed_below)
			scr_put(s, "\r\n");
	}
	s->prompt(s->pud);
	st_editor_render(s->ed, &s->tmp, (uint16_t)s->cols);
	scr_tmp(s);
	s->ed_shown = true;
}

static void scr_settle(screen *s)
{
	if (s->want_ed && !s->ed_shown)
		scr_show_editor(s);
	if (s->sync_open) {
		scr_put(s, ST_SYNC_END);
		s->sync_open = false;
	}
}

/* ---- footprint: release code pages while idle ----
 *
 * Executable file mappings (this binary, libc, ld.so) are never written,
 * so dropping their page-table entries with MADV_DONTNEED is lossless: the
 * pages stay in the page cache and fault back in on use. Startup touches a
 * lot of code once (dynamic loading, bashrc banner, first classification)
 * and the kernel's fault-around maps 64 KiB per fault; 2 s after the last
 * frame the idle process gives those pages back. Only r-xp mappings are
 * touched: relocated (RELRO) and data pages are private copies and stay. */
static st_loop *trim_loop;
static uint64_t trim_timer;

static void release_text(void)
{
	int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	char buf[8192];
	size_t have = 0;
	for (;;) {
		ssize_t r = read(fd, buf + have, sizeof buf - 1 - have);
		if (r <= 0)
			break;
		have += (size_t)r;
		buf[have] = '\0';
		char *line = buf, *nl;
		while ((nl = strchr(line, '\n'))) {
			*nl = '\0';
			unsigned long lo, hi;
			char perms[8];
			int path_at = 0;
			if (sscanf(line, "%lx-%lx %7s %*s %*s %*s %n", &lo, &hi, perms, &path_at) == 3 &&
			    !strcmp(perms, "r-xp") && path_at > 0 && line[path_at] == '/')
				madvise((void *)lo, hi - lo, MADV_DONTNEED);
			line = nl + 1;
		}
		have = (size_t)(buf + have - line);
		memmove(buf, line, have);
	}
	close(fd);
}

static void on_trim(st_loop *l, void *ud)
{
	trim_timer = 0;
	release_text();
}

static void trim_kick(void)
{
	if (!trim_loop)
		return;
	if (trim_timer)
		st_loop_cancel_timer(trim_loop, trim_timer);
	trim_timer = st_loop_timer(trim_loop, 2LL * 1000000000, on_trim, NULL);
}

static void scr_frame(st_loop *l, void *ud)
{
	screen *s = ud;
	scr_settle(s); /* frame_queued stays set: settle's writes join this frame */
	s->frame_queued = false;
	st_out_flush(s->out);
	trim_kick();
}

static void scr_redraw(screen *s)
{
	s->want_ed = true;
	scr_show_editor(s);
}

static void scr_submitted(screen *s)
{
	if (s->ed_shown) {
		scr_open_sync(s);
		s->prompt(s->pud); /* the record shows the route of the submitted text */
		st_editor_commit(s->ed, &s->tmp);
		scr_tmp(s);
		s->ed_shown = false;
		s->ed_below = false;
	}
	scr_new_row(s, "");
}

static void scr_line_start(screen *s)
{
	scr_hide_editor(s);
	if (s->col != 0)
		scr_put(s, SGR_RESET "\r\n");
	scr_new_row(s, "");
}

static void scr_end(screen *s)
{
	scr_hide_editor(s);
	scr_line_start(s);
	st_term_region_reset(&s->tmp, (uint16_t)s->rows);
	scr_tmp(s);
	scr_put(s, ST_PASTE_OFF SGR_RESET);
	s->status_on = false;
	scr_settle(s);
}

static void scr_passthrough(screen *s, bool on)
{
	if (on) {
		scr_hide_editor(s);
		s->want_ed = false;
		st_term_region_reset(&s->tmp, (uint16_t)s->rows);
		scr_tmp(s);
		scr_put(s, ST_PASTE_OFF);
		s->status_on = false;
		return;
	}
	scr_put(s, SGR_RESET);
	scr_line_start(s);
	scr_begin(s);
}

static void scr_resize(screen *s, int rows, int cols)
{
	if (!rows || !cols)
		return;
	scr_hide_editor(s);
	s->rows = rows;
	s->cols = cols;
	/* A resizing terminal may reflow the current row: never reprint it. */
	s->row_ok = s->col == 0;
	if (s->status_on) {
		st_term_region_reset(&s->tmp, (uint16_t)rows);
		scr_tmp(s);
		scr_begin(s);
	}
}

/* PTY bytes, unchanged. */
static void scr_raw(screen *s, const char *b, size_t n)
{
	if (!n)
		return;
	scr_hide_editor(s);
	st_out_write(s->out, b, n);
	scr_touch(s);
	if (b[n - 1] == '\n') {
		scr_new_row(s, "");
		return;
	}
	s->col = COL_UNKNOWN;
	s->row_ok = false;
}

static void scr_emit(screen *s, uint32_t r, const char *style)
{
	int w = st_width(s->prev, r);
	if (s->col > 0 && s->col + st_reserve(s->prev, r) > s->cols - 1) {
		st_buf_put(&s->tmp, "\r\n", 2);
		scr_new_row(s, style);
	}
	char u[4];
	size_t m = st_utf8_encode(r, u);
	st_buf_put(&s->tmp, u, m);
	if (s->row_ok && s->row.n < MAX_ROW)
		st_buf_put(&s->row, u, m);
	else
		s->row_ok = false;
	s->col += w;
	s->prev = r;
}

/* Model text: newlines become CRLF (the terminal is raw), tabs expand,
 * other control characters are dropped. Rows are broken explicitly one
 * column before the edge: the terminal never wraps on its own and never
 * holds a pending wrap, so the row structure is exactly what we wrote even
 * if it draws some character narrower or wider than st_width says (widths
 * err on the wide side). */
static void scr_text(screen *s, const char *t, size_t n, const char *style)
{
	if (!n)
		return;
	if (!style)
		style = "";
	scr_hide_editor(s);
	if (s->col != 0 && !s->row_ok) {
		scr_put(s, "\r\n");
		scr_new_row(s, "");
	}
	st_buf_puts(&s->tmp, style);
	st_buf_puts(&s->row, style);
	for (size_t i = 0; i < n;) {
		uint32_t r;
		size_t m = st_utf8_decode((const unsigned char *)t + i, n - i, &r);
		if (!m) {
			m = n - i;
			r = 0xfffd;
		}
		if (r == '\n') {
			st_buf_put(&s->tmp, "\r\n", 2);
			scr_new_row(s, style);
		} else if (r == '\t') {
			for (int k = 8 - s->col % 8; k > 0; k--)
				scr_emit(s, ' ', style);
		} else if (r < 0x20 || r == 0x7f || (r >= 0x80 && r < 0xa0)) {
			/* dropped */
		} else {
			scr_emit(s, r, style);
		}
		i += m;
	}
	if (*style) {
		st_buf_puts(&s->tmp, SGR_RESET);
		st_buf_puts(&s->row, SGR_RESET);
	}
	scr_tmp(s);
}

/* One full line cut to the width (last column unused). */
static void scr_line(screen *s, const char *t, size_t n, const char *style)
{
	scr_line_start(s);
	if (style && *style)
		st_buf_puts(&s->tmp, style);
	one_line_cut(&s->tmp, t, n, s->cols - 1);
	if (style && *style)
		st_buf_puts(&s->tmp, SGR_RESET);
	st_buf_puts(&s->tmp, "\r\n");
	scr_tmp(s);
	scr_new_row(s, "");
}

static void scr_linef(screen *s, const char *style, const char *fmt, ...) ST_PRINTF(3, 4);
static void scr_linef(screen *s, const char *style, const char *fmt, ...)
{
	char buf[2048];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	scr_line(s, buf, (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1, style);
}

static void scr_block(screen *s, const char *t, const char *style)
{
	size_t n = strlen(t);
	while (n && t[n - 1] == '\n')
		n--;
	for (size_t i = 0; i <= n;) {
		const char *nl = memchr(t + i, '\n', n - i);
		size_t e = nl ? (size_t)(nl - t) : n;
		scr_line(s, t + i, e - i, style);
		i = e + 1;
		if (!nl)
			break;
	}
}

/* ---- tracker: what the status line shows (Go track.go) ---- */

typedef struct {
	char *name;
	char *state;
	int64_t changes;
} agent_row;

typedef struct {
	char *session, *model, *cwd;
	agent_row *rows;
	size_t n;
	st_token_rate rate;
} tracker;

static agent_row *trk_row(tracker *t, st_str name)
{
	for (size_t i = 0; i < t->n; i++)
		if (str_is(name, t->rows[i].name))
			return &t->rows[i];
	/* Keep rows sorted by name (Go sorts on every status). */
	t->rows = st_xrealloc(t->rows, (t->n + 1) * sizeof *t->rows);
	size_t at = t->n;
	char *nm = dupstr(name);
	while (at > 0 && strcmp(t->rows[at - 1].name, nm) > 0)
		at--;
	memmove(t->rows + at + 1, t->rows + at, (t->n - at) * sizeof *t->rows);
	t->rows[at] = (agent_row){nm, NULL, 0};
	t->n++;
	return &t->rows[at];
}

static void trk_set_str(char **dst, st_str v)
{
	free(*dst);
	*dst = dupstr(v);
}

/* Counts the changes /apply writes: the ones not ignored. */
static int64_t applicable(const st_changes *c)
{
	int64_t n = 0;
	for (size_t i = 0; i < c->n_entries; i++)
		n += !c->entries[i].ignored;
	return n;
}

/* Updates the tracker; true when the status changed. Changes rows are
 * created only for agent.state (Go: states map drives the agent list). */
static bool trk_observe(tracker *t, const st_envelope *env)
{
	switch (env->kind) {
	case ST_KIND_AGENT_STATE: {
		agent_row *r = trk_row(t, env->body.agent_state.agent);
		if (r->state && str_is(env->body.agent_state.state, r->state))
			return false;
		trk_set_str(&r->state, env->body.agent_state.state);
		return true;
	}
	case ST_KIND_TOKEN_RATE:
		t->rate = env->body.token_rate;
		return true;
	case ST_KIND_CHANGES:
		trk_row(t, env->body.changes.agent)->changes = applicable(&env->body.changes);
		return true;
	case ST_KIND_APPLIED:
		trk_row(t, env->body.applied.agent)->changes = 0;
		return true;
	case ST_KIND_SHELL_DONE:
		trk_set_str(&t->cwd, env->body.shell_done.cwd);
		return true;
	case ST_KIND_WELCOME:
		trk_set_str(&t->cwd, env->body.welcome.cwd);
		return true;
	case ST_KIND_SESSION: {
		const st_session_state *b = &env->body.session;
		if (t->model && t->cwd && str_is(b->model, t->model) && str_is(b->cwd, t->cwd))
			return false;
		trk_set_str(&t->model, b->model);
		trk_set_str(&t->cwd, b->cwd);
		return true;
	}
	default:
		return false;
	}
}

static void milli(st_buf *b, int64_t v)
{
	st_buf_printf(b, "%lld.%lld", (long long)(v / 1000), (long long)(v % 1000 / 100));
}

static void kilo(st_buf *b, int64_t v)
{
	if (v < 1000)
		st_buf_printf(b, "%lld", (long long)v);
	else
		st_buf_printf(b, "%lld.%lldk", (long long)(v / 1000), (long long)(v % 1000 / 100));
}

/* The status line in display order (spec/protocol.md section 4); the burn
 * rate shows only while a model call is active (Go segments). */
static void trk_segments(const tracker *t, status_line *l)
{
	st_buf b = {0};
	st_buf_printf(&b, "sting %s", t->session ? t->session : "");
	status_take(l, 0, &b);
	if (t->model && *t->model) {
		st_buf_puts(&b, t->model);
		status_take(l, 2, &b);
	}
	int64_t total = 0;
	for (size_t i = 0; i < t->n; i++) {
		if (!t->rows[i].state)
			continue;
		st_buf_printf(&b, "%s%s:%s", b.n ? " " : "", t->rows[i].name, t->rows[i].state);
		total += t->rows[i].changes;
	}
	if (b.n)
		status_take(l, 6, &b);
	const st_token_rate *r = &t->rate;
	if (r->active_calls > 0) {
		milli(&b, r->out_milli_ps);
		st_buf_puts(&b, " tok/s out, ");
		milli(&b, r->in_milli_ps);
		st_buf_puts(&b, " in");
		status_take(l, 4, &b);
	}
	if (r->total_in > 0 || r->total_out > 0) {
		st_buf_puts(&b, "\xce\xa3 ");
		kilo(&b, r->total_in);
		st_buf_puts(&b, " in ");
		kilo(&b, r->total_out);
		st_buf_puts(&b, " out");
		status_take(l, 3, &b);
	}
	st_buf_printf(&b, "\xce\x94 %lld change%s", (long long)total, total == 1 ? "" : "s");
	status_take(l, 5, &b);
	if (t->cwd && *t->cwd) {
		st_buf_puts(&b, base_name(t->cwd));
		status_take(l, 1, &b);
	}
}

static void trk_free(tracker *t)
{
	for (size_t i = 0; i < t->n; i++) {
		free(t->rows[i].name);
		free(t->rows[i].state);
	}
	free(t->rows);
	free(t->session);
	free(t->model);
	free(t->cwd);
}

/* ---- meta-commands ---- */

static const char *const meta_names[] = {"help", "quit", "agents", "spawn", "stop", "diff",
					 "apply", "judge", "model", "login", "hook"};

typedef struct {
	char *name;
	char **args;
	size_t n;
	char *store;
} meta_cmd;

/* A line whose exact first word is a meta-command (no newlines). */
static bool parse_meta(const char *text, size_t n, meta_cmd *out)
{
	while (n && (*text == ' ' || *text == '\t'))
		text++, n--;
	while (n && (text[n - 1] == ' ' || text[n - 1] == '\t'))
		n--;
	if (!n || text[0] != '/' || memchr(text, '\n', n))
		return false;
	char *store = st_xstrndup(text + 1, n - 1);
	char **f = NULL;
	size_t k = 0;
	for (char *p = store;;) {
		while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\v' || *p == '\f')
			p++;
		if (!*p)
			break;
		char *start = p;
		while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\v' && *p != '\f')
			p++;
		bool end = !*p;
		*p = '\0';
		f = st_xrealloc(f, (k + 1) * sizeof *f);
		f[k++] = start;
		if (end)
			break;
		p++;
	}
	bool ok = false;
	for (size_t i = 0; k && i < ST_ARRAY_LEN(meta_names); i++)
		ok |= !strcmp(f[0], meta_names[i]);
	if (!ok) {
		free(f);
		free(store);
		return false;
	}
	if (out) {
		*out = (meta_cmd){f[0], f + 1, k - 1, store};
		out->args = f; /* f[0] is the name; args start at f + 1 */
	} else {
		free(f);
		free(store);
	}
	return true;
}

static void meta_free(meta_cmd *m)
{
	free(m->args);
	free(m->store);
}

/* ---- view: event rendering shared by the local terminal and attach ---- */

typedef struct {
	screen *scr;
	const tracker *track; /* the session's cwd, shown in other members' lines */
	const char *self;     /* our principal: our own inputs are already on screen */
	const char *fg_agent;
	char last_delta[16];
	char **diff_ops; /* operations of /diff lines whose changes are shown */
	size_t n_diff;
} view;

/* Bounds the ignored changes /diff lists by name. */
#define MAX_IGNORED_SHOWN 10

/* The prompt indicator of a route and its color: $ shell, ? llm, … more,
 * / meta-command (Go routeMark). */
static const char *route_mark(const st_routed *r, const char **style)
{
	if (str_is(r->reason, "meta")) {
		*style = SGR_BOLD;
		return "/";
	}
	if (str_is(r->route, "llm")) {
		*style = SGR_MAGENTA;
		return "?";
	}
	if (str_is(r->route, "more")) {
		*style = SGR_YELLOW;
		return "\xe2\x80\xa6";
	}
	*style = SGR_GREEN;
	return "$";
}

static void tool_args(st_buf *out, const st_tool_call *c)
{
	st_arena *a = st_arena_new(c->args.n + 1024);
	st_json *j = st_json_parse(a, c->args.p ? c->args.p : "", c->args.n);
	const char *v = NULL;
	if (j) {
		v = st_json_get_str(j, "cmd");
		if (!v)
			v = st_json_get_str(j, "path");
	}
	if (v)
		st_buf_puts(out, v);
	else
		st_buf_put(out, c->args.p ? c->args.p : "", c->args.n);
	st_arena_free(a);
}

static int count_lines(st_str s)
{
	if (!s.n)
		return 0;
	int n = 0;
	for (size_t i = 0; i < s.n; i++)
		n += s.p[i] == '\n';
	if (s.p[s.n - 1] != '\n')
		n++;
	return n;
}

static bool view_take_diff(view *v, st_str op)
{
	for (size_t i = 0; i < v->n_diff; i++) {
		if (str_is(op, v->diff_ops[i])) {
			free(v->diff_ops[i]);
			v->diff_ops[i] = v->diff_ops[--v->n_diff];
			return true;
		}
	}
	return false;
}

static void view_add_diff(view *v, const char *op)
{
	v->diff_ops = st_xrealloc(v->diff_ops, (v->n_diff + 1) * sizeof *v->diff_ops);
	v->diff_ops[v->n_diff++] = st_xstrndup(op, strlen(op));
}

static void view_free(view *v)
{
	for (size_t i = 0; i < v->n_diff; i++)
		free(v->diff_ops[i]);
	free(v->diff_ops);
}

static const char *change_mark(st_str op)
{
	if (str_is(op, "add"))
		return "A";
	if (str_is(op, "modify"))
		return "M";
	if (str_is(op, "delete"))
		return "D";
	if (str_is(op, "opaque"))
		return "R";
	return "";
}

static void view_render(view *v, const st_envelope *env)
{
	screen *s = v->scr;
	st_str who = env->from.actor;
	const char *fg = v->fg_agent;
	switch (env->kind) {
	case ST_KIND_DELTA: {
		if (!str_is(who, fg))
			return;
		const st_delta *d = &env->body.delta;
		if (str_is(d->channel, "thinking")) {
			scr_text(s, d->text.p, d->text.n, SGR_DIM);
		} else {
			if (!strcmp(v->last_delta, "thinking"))
				scr_line_start(s);
			scr_text(s, d->text.p, d->text.n, "");
		}
		snprintf(v->last_delta, sizeof v->last_delta, "%.*s", (int)d->channel.n, d->channel.p);
		return;
	}
	case ST_KIND_TOOL_CALL: {
		if (!str_is(who, fg))
			return;
		v->last_delta[0] = '\0';
		st_buf b = {0};
		st_buf_printf(&b, "\xe2\x8f\xba %.*s ", (int)env->body.tool_call.name.n, env->body.tool_call.name.p);
		tool_args(&b, &env->body.tool_call);
		scr_line(s, b.p, b.n, SGR_DIM);
		st_buf_free(&b);
		return;
	}
	case ST_KIND_TOOL_RESULT: {
		if (!str_is(who, fg))
			return;
		const st_tool_result *r = &env->body.tool_result;
		scr_linef(s, SGR_DIM, "  \xe2\x8e\xbf %.*s, %d lines%s", (int)r->status.n, r->status.p,
			  count_lines(r->output), r->truncated ? " (truncated)" : "");
		return;
	}
	case ST_KIND_VERDICT: {
		const st_verdict *b = &env->body.verdict;
		if (b->pass) {
			scr_linef(s, SGR_GREEN, "judge (%.*s): PASS %.*s", (int)who.n, who.p, (int)b->rubric.n,
				  b->rubric.p);
			return;
		}
		scr_linef(s, SGR_RED, "judge (%.*s): FAIL %.*s", (int)who.n, who.p, (int)b->rubric.n, b->rubric.p);
		for (size_t i = 0; i < b->n_criteria; i++) {
			const st_criterion_result *c = &b->criteria[i];
			if (!str_is(c->result, "pass"))
				scr_linef(s, SGR_DIM, "  %.*s %.*s: %.*s", (int)c->result.n, c->result.p, (int)c->id.n,
					  c->id.p, (int)c->evidence.n, c->evidence.p);
		}
		return;
	}
	case ST_KIND_CHANGES: {
		if (!view_take_diff(v, env->op))
			return;
		const st_changes *b = &env->body.changes;
		if (!b->n_entries) {
			scr_linef(s, SGR_DIM, "[%.*s] no changes", (int)b->agent.n, b->agent.p);
			return;
		}
		long long kept = (long long)applicable(b);
		size_t ignored = b->n_entries - (size_t)kept;
		if (ignored)
			scr_linef(s, "", "[%.*s] %lld change(s), %zu ignored:", (int)b->agent.n, b->agent.p, kept,
				  ignored);
		else
			scr_linef(s, "", "[%.*s] %lld change(s):", (int)b->agent.n, b->agent.p, kept);
		for (size_t i = 0; i < b->n_entries; i++)
			if (!b->entries[i].ignored)
				scr_linef(s, "", "  %s %.*s", change_mark(b->entries[i].op),
					  (int)b->entries[i].path.n, b->entries[i].path.p);
		size_t shown = 0;
		for (size_t i = 0; i < b->n_entries; i++) {
			if (!b->entries[i].ignored)
				continue;
			if (shown == MAX_IGNORED_SHOWN) {
				scr_linef(s, SGR_DIM, "  \xe2\x80\xa6 %zu more ignored", ignored - shown);
				break;
			}
			scr_linef(s, SGR_DIM, "  %s %.*s", change_mark(b->entries[i].op), (int)b->entries[i].path.n,
				  b->entries[i].path.p);
			shown++;
		}
		return;
	}
	case ST_KIND_APPLIED: {
		const st_applied *b = &env->body.applied;
		scr_linef(s, SGR_GREEN, "[%.*s] applied %lld change(s) to %.*s", (int)b->agent.n, b->agent.p,
			  (long long)b->count, (int)b->dest.n, b->dest.p);
		return;
	}
	case ST_KIND_ERROR:
		scr_linef(s, SGR_RED, "error: %.*s: %.*s", (int)env->body.error.code.n, env->body.error.code.p,
			  (int)env->body.error.message.n, env->body.error.message.p);
		return;
	case ST_KIND_NOTICE: {
		char *t = dupstr(env->body.notice.text);
		scr_block(s, t, "");
		free(t);
		return;
	}
	case ST_KIND_AGENT_STATE: {
		const st_agent_state *b = &env->body.agent_state;
		if (str_is(b->state, "done"))
			scr_linef(s, SGR_GREEN, "[%.*s] done %.*s", (int)b->agent.n, b->agent.p, (int)b->detail.n,
				  b->detail.p);
		else if (str_is(b->state, "failed"))
			scr_linef(s, SGR_RED, "[%.*s] failed: %.*s", (int)b->agent.n, b->agent.p, (int)b->detail.n,
				  b->detail.p);
		else if (str_is(b->state, "cancelled"))
			scr_linef(s, SGR_DIM, "[%.*s] cancelled", (int)b->agent.n, b->agent.p);
		return;
	}
	case ST_KIND_OP_STATE:
		if (str_is(env->body.op_state.state, "rejected"))
			scr_linef(s, SGR_RED, "rejected: %.*s", (int)env->body.op_state.detail.n,
				  env->body.op_state.detail.p);
		return;
	case ST_KIND_HOOK_FIRE:
		scr_linef(s, SGR_DIM, "hook %.*s \xe2\x86\x92 %.*s", (int)env->body.hook_fire.trigger.n,
			  env->body.hook_fire.trigger.p, (int)env->body.hook_fire.action.n,
			  env->body.hook_fire.action.p);
		return;
	case ST_KIND_HOOK_STACK: {
		const st_hook_stack *b = &env->body.hook_stack;
		st_buf t = {0};
		if (b->slot == 0)
			st_buf_puts(&t, "hook slot event: ");
		else
			st_buf_printf(&t, "hook slot F%lld: ", (long long)b->slot);
		for (size_t i = 0; i < b->n_actions; i++)
			st_buf_printf(&t, "%s%.*s", i ? " | " : "", (int)b->actions[i].n, b->actions[i].p);
		scr_line(s, t.p, t.n, SGR_DIM);
		st_buf_free(&t);
		return;
	}
	case ST_KIND_MEMBER:
		scr_linef(s, SGR_DIM, "[%.*s %s]", (int)env->body.member.member.principal.n,
			  env->body.member.member.principal.p, env->body.member.joined ? "joined" : "left");
		return;
	case ST_KIND_ROUTE: {
		const st_routed *r = &env->body.route;
		meta_cmd m;
		if (str_is(r->reason, "meta") && parse_meta(r->text.p, r->text.n, &m)) {
			if (!strcmp(m.name, "diff") && env->op.n) {
				char *op = dupstr(env->op);
				view_add_diff(v, op);
				free(op);
			}
			meta_free(&m);
		}
		if (str_is(env->principal, v->self) || !env->principal.n)
			return;
		/* Another member's line, the way their prompt showed it (Go memberLine). */
		const char *style;
		const char *mark = route_mark(r, &style);
		st_buf b = {0};
		scr_line_start(s);
		st_buf_printf(&b, "%.*s ", (int)env->principal.n, env->principal.p);
		scr_text(s, b.p, b.n, SGR_DIM);
		st_buf_reset(&b);
		st_buf_printf(&b, "%s %s ", base_name(v->track->cwd ? v->track->cwd : ""), mark);
		scr_text(s, b.p, b.n, style);
		st_buf_free(&b);
		scr_text(s, r->text.p, r->text.n, "");
		scr_line_start(s);
		return;
	}
	default:
		return;
	}
}

static char *join_args(char **args, size_t n)
{
	st_buf b = {0};
	for (size_t i = 0; i < n; i++)
		st_buf_printf(&b, "%s%s", i ? " " : "", args[i]);
	if (!b.p)
		st_buf_put(&b, "", 0);
	return b.p;
}

static bool shell_safe(const char *s)
{
	if (!*s)
		return false;
	for (; *s; s++) {
		char c = *s;
		if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
		      strchr("_./:@%+=-", c)))
			return false;
	}
	return true;
}

static void shell_quote(st_buf *b, const char *s)
{
	if (shell_safe(s)) {
		st_buf_puts(b, s);
		return;
	}
	st_buf_putc(b, '\'');
	for (; *s; s++) {
		if (*s == '\'')
			st_buf_puts(b, "'\\''");
		else
			st_buf_putc(b, *s);
	}
	st_buf_putc(b, '\'');
}

/* Strip escape sequences (Go ansi regexp) and CRLF -> LF. */
static void strip_ansi(st_buf *out, const char *p, size_t n)
{
	for (size_t i = 0; i < n;) {
		unsigned char c = (unsigned char)p[i];
		if (c == 0x1b && i + 1 < n) {
			unsigned char d = (unsigned char)p[i + 1];
			if (d == '[') {
				size_t j = i + 2;
				while (j < n && p[j] >= 0x30 && p[j] <= 0x3f)
					j++;
				while (j < n && p[j] >= 0x20 && p[j] <= 0x2f)
					j++;
				if (j < n && p[j] >= 0x40 && p[j] <= 0x7e) {
					i = j + 1;
					continue;
				}
			} else if (d == ']') {
				size_t j = i + 2;
				while (j < n && p[j] != 0x07 && p[j] != 0x1b)
					j++;
				if (j < n && p[j] == 0x07) {
					i = j + 1;
					continue;
				}
				if (j + 1 < n && p[j] == 0x1b && p[j + 1] == '\\') {
					i = j + 2;
					continue;
				}
			} else if ((d >= '@' && d <= 'Z') || d == '\\' || d == ']' || d == '^' || d == '_') {
				i += 2;
				continue;
			}
		}
		if (c == '\r' && i + 1 < n && p[i + 1] == '\n') {
			i++;
			continue;
		}
		st_buf_putc(out, (char)c);
		i++;
	}
}

/* ---- the session app (Go ui.go) ---- */

struct job {
	char *cmd, *principal;
	bool hook;
	struct job *next;
};

typedef struct app {
	st_loop *loop;
	st_system *sys;
	st_shell *sh;
	st_host_env *env;
	st_hooks *hooks;
	char *model, *session, *principal, *dir;
	bool terminal;
	st_config conf; /* the configuration with the session's flags applied */
	st_address self;
	st_actor *ui;
	uint64_t sub;
	st_session *sess;
	tracker track;
	bool started;
	bool ready;                /* setup finished: the terminal and the shell are up */
	st_envelope **early;       /* member envelopes that arrived while the shell started */
	size_t n_early_bus;
	st_envelope **early_bus;   /* bus events published meanwhile, drawn once set up */
	size_t n_early;
	st_buf startup;

	/* terminal side */
	st_out *out;
	screen scr;
	st_editor *ed;
	st_keydec dec;
	view view;
	uint64_t esc_timer;
	int sigfd;
	bool raw;
	sigset_t oldmask; /* before setup blocked the loop's signals */
	bool masked;

	struct job *queue, *queue_tail, *running;
	bool typed_pt; /* keys went to the PTY during this command */
	char *last_cmd;
	st_buf last_out;

	char **fg; /* default-agent operations still running */
	size_t nfg;
	char **typed; /* lines typed during a stream, run after it */
	size_t ntyped;
	int agent_seq;
	char **agents;
	size_t nagents;

	st_buf state_key; /* the last session.state published, as compared bytes */
	bool state_sent;

	int exit;
	bool done;
	bool sh_exited; /* bash has exited (on_sh_exit) */
	bool closing;   /* teardown waits for bash to finish ~/.bash_logout */
} app;

static void app_pub(app *a, const char *principal, const char *op, st_kind kind, const void *body)
{
	st_envelope *e = st_envelope_new(a->self, A(NULL), op, kind, body);
	if (principal && *principal)
		e->principal = (st_str){st_arena_strndup(e->arena, principal, strlen(principal)), strlen(principal)};
	st_publish(a->sys, e);
}

static void app_error(app *a, const char *code, const char *msg)
{
	st_error e = {S(code), S(msg), false};
	app_pub(a, NULL, NULL, ST_KIND_ERROR, &e);
}

static void app_quit(app *a, int code)
{
	a->exit = code;
	a->done = true;
	st_loop_stop(a->loop);
}

/* Publishes a notice: every member's terminal shows it (Go say). */
static void app_say(app *a, const char *text)
{
	st_notice b = {S(text)};
	app_pub(a, NULL, NULL, ST_KIND_NOTICE, &b);
}

static void state_key_put(st_buf *k, const char *s)
{
	s = s ? s : "";
	st_buf_put(k, s, strlen(s) + 1);
}

/* Publishes session.state when it differs from the last one published, or
 * always when force (a member joined and needs it) (Go publishState). */
static void publish_state(app *a, bool force)
{
	const st_shell_state *st = st_shell_last_state(a->sh);
	if (!st || !a->sys)
		return;
	st_buf key = {0};
	state_key_put(&key, a->model);
	state_key_put(&key, st->cwd);
	state_key_put(&key, st->path);
	for (size_t i = 0; i < st->n_functions; i++)
		state_key_put(&key, st->functions[i]);
	st_buf_putc(&key, '\x01');
	for (size_t i = 0; i < st->n_aliases; i++)
		state_key_put(&key, st->aliases[i]);
	if (!force && a->state_sent && key.n == a->state_key.n && !memcmp(key.p, a->state_key.p, key.n)) {
		st_buf_free(&key);
		return;
	}
	st_buf_free(&a->state_key);
	a->state_key = key;
	a->state_sent = true;
	st_str *fn = st_xcalloc(st->n_functions + 1, sizeof *fn);
	for (size_t i = 0; i < st->n_functions; i++)
		fn[i] = S(st->functions[i]);
	st_str *al = st_xcalloc(st->n_aliases + 1, sizeof *al);
	for (size_t i = 0; i < st->n_aliases; i++)
		al[i] = S(st->aliases[i]);
	st_session_state b = {S(a->model), S(st->cwd ? st->cwd : ""), S(st->path ? st->path : ""),
			      fn, st->n_functions, al, st->n_aliases};
	app_pub(a, NULL, NULL, ST_KIND_SESSION, &b);
	free(fn);
	free(al);
}

static bool has_agent(app *a, const char *name)
{
	for (size_t i = 0; i < a->nagents; i++)
		if (!strcmp(a->agents[i], name))
			return true;
	return false;
}

static void app_send(app *a, const char *to, const char *op, const char *principal, st_kind kind, const void *body)
{
	st_envelope *e = st_envelope_new(a->self, A(to), op, kind, body);
	if (principal && *principal)
		e->principal = (st_str){st_arena_strndup(e->arena, principal, strlen(principal)), strlen(principal)};
	if (st_send(a->sys, e) < 0) {
		char msg[512];
		snprintf(msg, sizeof msg, "%s: %s", to, st_errmsg());
		app_error(a, "send", msg);
	}
}

static bool streaming(const app *a)
{
	return a->nfg > 0;
}

static void fg_add(app *a, const char *op)
{
	a->fg = st_xrealloc(a->fg, (a->nfg + 1) * sizeof *a->fg);
	a->fg[a->nfg++] = st_xstrndup(op, strlen(op));
}

static bool fg_take(app *a, st_str op)
{
	for (size_t i = 0; i < a->nfg; i++) {
		if (str_is(op, a->fg[i])) {
			free(a->fg[i]);
			a->fg[i] = a->fg[--a->nfg];
			return true;
		}
	}
	return false;
}

static int spawn_agent(app *a, const char *name)
{
	st_agent_config cfg = {.name = name, .model = a->model, .dir = a->dir, .conf = &a->conf};
	if (!st_agent_spawn(a->sys, &cfg))
		return -1;
	a->agents = st_xrealloc(a->agents, (a->nagents + 1) * sizeof *a->agents);
	a->agents[a->nagents++] = st_xstrndup(name, strlen(name));
	return 0;
}

static void app_ask(app *a, const char *to, const char *text, const char *principal, const char *model)
{
	char op[ST_ID_LEN + 1];
	st_new_id(op);
	if (!strcmp(to, DEFAULT_AGENT))
		fg_add(a, op);
	st_ask b = {S(text), S(to), S(model && *model ? model : a->model)};
	app_send(a, to, op, principal, ST_KIND_ASK, &b);
}

static void cancel_agent(app *a, const char *name)
{
	st_control c = {S("cancel"), S(name)};
	app_send(a, name, NULL, a->principal, ST_KIND_CONTROL, &c);
}

static void spawn_task(app *a, int n, const char *task, const char *model, const char *principal)
{
	for (int i = 0; i < n; i++) {
		char name[32];
		do
			snprintf(name, sizeof name, "a%d", ++a->agent_seq);
		while (has_agent(a, name));
		if (spawn_agent(a, name) < 0) {
			app_error(a, "spawn", st_errmsg());
			return;
		}
		app_ask(a, name, task, principal, model);
	}
}

static void next_job(app *a);
static void after_submit(app *a);
static void drain_typed(app *a);
static void meta(app *a, const char *name, char **args, size_t n, const char *principal, const char *op);

static void dispatch(app *a, const st_route *r, const char *text, const char *principal, bool hook)
{
	if (!strcmp(r->route, "shell")) {
		/* spec/classify.md rule 1: Routed.text keeps a leading "$ ";
		 * whoever runs a shell/forced result removes it. */
		if (!strcmp(r->reason, "forced") && text[0] == '$' && text[1] == ' ')
			text += 2;
		struct job *j = st_xcalloc(1, sizeof *j);
		j->cmd = st_xstrndup(text, strlen(text));
		j->principal = st_xstrndup(principal, strlen(principal));
		j->hook = hook;
		if (a->queue_tail)
			a->queue_tail->next = j;
		else
			a->queue = j;
		a->queue_tail = j;
		next_job(a);
	} else if (!strcmp(r->route, "llm")) {
		app_ask(a, DEFAULT_AGENT, text, principal, "");
	}
}

static void pub_routed(app *a, const char *principal, const char *op, const char *text, const st_route *r)
{
	st_str *cmds = st_xcalloc(r->n_commands + 1, sizeof *cmds);
	for (size_t i = 0; i < r->n_commands; i++)
		cmds[i] = S(r->commands[i]);
	st_routed b = {S(text), S(r->route), S(r->reason), S(r->detail), cmds, r->n_commands};
	app_pub(a, principal, op, ST_KIND_ROUTE, &b);
	free(cmds);
}

/* Publishes a meta-command line, so every member sees who typed it, and
 * runs it as operation op (Go metaLine). */
static void meta_line(app *a, const char *text, const meta_cmd *m, const char *principal, const char *op)
{
	st_routed b = {S(text), S("none"), S("meta"), S(""), NULL, 0};
	app_pub(a, principal, op, ST_KIND_ROUTE, &b);
	meta(a, m->name, m->args + 1, m->n, principal, op);
}

static int classify(app *a, st_arena *ar, const char *text, const char *force, st_route *r)
{
	return st_classify(ar, text, strlen(text), force, st_host_env_iface(a->env), r);
}

/* Run a command as if typed with the "$ " prefix. */
static void run_shell(app *a, const char *cmd, const char *principal, bool hook)
{
	st_route r = {.route = "shell", .reason = "forced", .detail = "", .commands = NULL, .n_commands = 0};
	pub_routed(a, principal, NULL, cmd, &r);
	dispatch(a, &r, cmd, principal, hook);
}

/* A complete line as if entered by principal. */
static void submit_text(app *a, const char *text, const char *principal)
{
	meta_cmd m;
	if (parse_meta(text, strlen(text), &m)) {
		char op[ST_ID_LEN + 1];
		st_new_id(op);
		meta_line(a, text, &m, principal, op);
		meta_free(&m);
		return;
	}
	st_arena *ar = st_arena_new(4096);
	st_route r;
	if (classify(a, ar, text, "", &r) == 0) {
		pub_routed(a, principal, NULL, text, &r);
		dispatch(a, &r, text, principal, false);
	} else {
		app_error(a, "classify", st_errmsg());
	}
	st_arena_free(ar);
}

static void drain_typed(app *a)
{
	while (a->ntyped && !streaming(a) && !a->running && !a->done) {
		char *t = a->typed[0];
		memmove(a->typed, a->typed + 1, (a->ntyped - 1) * sizeof *a->typed);
		a->ntyped--;
		submit_text(a, t, a->principal);
		free(t);
	}
}

static void after_submit(app *a)
{
	if (a->terminal && !a->running && !a->done)
		scr_redraw(&a->scr);
}

/* The last command and its output, escapes removed (hooks {last}). */
static char *last_text(app *a)
{
	st_buf b = {0};
	st_buf_printf(&b, "$ %s\n", a->last_cmd ? a->last_cmd : "");
	strip_ansi(&b, a->last_out.p ? a->last_out.p : "", a->last_out.n);
	return b.p;
}

/* ---- hooks ---- */

static void hook_stack_pub(app *a, st_hook_target t, const char *principal)
{
	size_t n;
	const st_action *st = st_hooks_stack(a->hooks, t, &n);
	st_str *acts = st_xcalloc(n + 1, sizeof *acts);
	char **strs = st_xcalloc(n + 1, sizeof *strs);
	for (size_t i = 0; i < n; i++) {
		strs[i] = st_action_string(&st[i]);
		acts[i] = S(strs[i]);
	}
	st_hook_stack b = {t.slot, acts, n};
	app_pub(a, principal, NULL, ST_KIND_HOOK_STACK, &b);
	for (size_t i = 0; i < n; i++)
		free(strs[i]);
	free(strs);
	free(acts);
}

static void hook_cmd(app *a, char **args, size_t n, const char *principal)
{
	const char *usage = "/hook push SLOT action | /hook pop SLOT | /hook list";
	const char *first = n ? args[0] : "";
	if (!strcmp(first, "list")) {
		st_buf b = {0};
		for (int slot = 1; slot <= ST_HOOK_SLOTS; slot++) {
			st_hook_target t = {slot, -1};
			size_t k;
			const st_action *st = st_hooks_stack(a->hooks, t, &k);
			if (!k)
				continue;
			st_buf_printf(&b, "F%d: ", slot);
			for (size_t i = 0; i < k; i++) {
				char *s = st_action_string(&st[i]);
				st_buf_printf(&b, "%s%s", i ? " | " : "", s);
				free(s);
			}
			st_buf_putc(&b, '\n');
		}
		for (int e = 0; e < ST_HOOK_EVENTS; e++) {
			st_hook_target t = {0, e};
			size_t k;
			const st_action *st = st_hooks_stack(a->hooks, t, &k);
			if (!k)
				continue;
			st_buf_printf(&b, "%s: ", st_hook_events[e]);
			for (size_t i = 0; i < k; i++) {
				char *s = st_action_string(&st[i]);
				st_buf_printf(&b, "%s%s", i ? " | " : "", s);
				free(s);
			}
			st_buf_putc(&b, '\n');
		}
		app_say(a, b.n ? b.p : "no hooks");
		st_buf_free(&b);
		return;
	}
	if (!strcmp(first, "push")) {
		if (n < 3) {
			app_error(a, "usage", usage);
			return;
		}
		st_hook_target t;
		if (st_hook_target_parse(args[1], &t) < 0) {
			app_error(a, "hook", st_errmsg());
			return;
		}
		char *joined = join_args(args + 2, n - 2);
		st_action act;
		int rc = st_action_parse(joined, &act);
		free(joined);
		if (rc < 0) {
			app_error(a, "hook", st_errmsg());
			return;
		}
		st_hooks_push(a->hooks, t, act);
		hook_stack_pub(a, t, principal);
		return;
	}
	if (!strcmp(first, "pop")) {
		if (n != 2) {
			app_error(a, "usage", usage);
			return;
		}
		st_hook_target t;
		if (st_hook_target_parse(args[1], &t) < 0) {
			app_error(a, "hook", st_errmsg());
			return;
		}
		st_action got;
		if (st_hooks_pop(a->hooks, t, &got) < 0) {
			app_error(a, "hook", st_errmsg());
			return;
		}
		st_action_free(&got);
		hook_stack_pub(a, t, principal);
		return;
	}
	app_error(a, "usage", usage);
}

static void builtin(app *a, const char *name, const char *principal)
{
	if (!strcmp(name, "spawn")) {
		size_t n = 0;
		const char *t = a->ed ? st_editor_buffer(a->ed, &n) : "";
		while (n && (*t == ' ' || *t == '\t' || *t == '\n'))
			t++, n--;
		while (n && (t[n - 1] == ' ' || t[n - 1] == '\t' || t[n - 1] == '\n'))
			n--;
		if (!n) {
			app_error(a, "usage", "builtin:spawn starts one agent on the text in the line editor; it is empty");
			return;
		}
		char *task = st_xstrndup(t, n);
		st_editor_history_add(a->ed, task, n);
		st_editor_load(a->ed, "", 0);
		spawn_task(a, 1, task, "", principal);
		free(task);
		return;
	}
	if (!strcmp(name, "last-output")) {
		char *l = last_text(a);
		app_say(a, l);
		free(l);
		return;
	}
	char op[ST_ID_LEN + 1];
	st_new_id(op);
	meta(a, name, NULL, 0, principal, op);
}

static void fire(app *a, int slot, const char *trigger, const st_action *act)
{
	char *as = st_action_string(act);
	st_hook_fire b = {slot, S(trigger), S(as)};
	app_pub(a, NULL, NULL, ST_KIND_HOOK_FIRE, &b);
	free(as);
	char *arg = st_xstrndup(act->arg, strlen(act->arg)); /* the stack may change below */
	switch (act->kind) {
	case ST_ACTION_SHELL:
		run_shell(a, arg, a->principal, true);
		break;
	case ST_ACTION_LLM: {
		char *last = last_text(a);
		char *prompt = st_hook_expand(arg, last, strlen(last));
		app_ask(a, DEFAULT_AGENT, prompt, a->principal, "");
		free(prompt);
		free(last);
		break;
	}
	case ST_ACTION_BUILTIN:
		builtin(a, arg, a->principal);
		break;
	}
	free(arg);
	after_submit(a);
}

static void fire_slot(app *a, int slot, const char *trigger)
{
	const st_action *act = st_hooks_top(a->hooks, (st_hook_target){slot, -1});
	if (act)
		fire(a, slot, trigger, act);
}

static void fire_event(app *a, int event)
{
	const st_action *act = st_hooks_top(a->hooks, (st_hook_target){0, event});
	if (act)
		fire(a, 0, st_hook_events[event], act);
}

/* ---- meta-commands (Go meta.go) ---- */

static const char *agent_arg(app *a, char **args, size_t n, size_t *used)
{
	if (n > 0 && has_agent(a, args[0])) {
		*used = 1;
		return args[0];
	}
	*used = 0;
	return DEFAULT_AGENT;
}

/* Runs a meta-command entered by principal as operation op. */
static void meta(app *a, const char *name, char **args, size_t n, const char *principal, const char *op)
{
	size_t used;
	if (!strcmp(name, "help")) {
		if (a->terminal)
			scr_block(&a->scr, help_text, "");
	} else if (!strcmp(name, "quit")) {
		st_control c = {S("quit"), S("")};
		app_pub(a, principal, NULL, ST_KIND_CONTROL, &c);
		app_quit(a, 0);
	} else if (!strcmp(name, "agents")) {
		st_buf b = {0};
		for (size_t i = 0; i < a->nagents; i++) {
			const char *st = "idle";
			int64_t ch = 0;
			for (size_t k = 0; k < a->track.n; k++) {
				if (!strcmp(a->track.rows[k].name, a->agents[i])) {
					if (a->track.rows[k].state)
						st = a->track.rows[k].state;
					ch = a->track.rows[k].changes;
				}
			}
			st_buf_printf(&b, "%s  %s  %lld change(s)\n", a->agents[i], st, (long long)ch);
		}
		app_say(a, b.p ? b.p : "");
		st_buf_free(&b);
	} else if (!strcmp(name, "spawn")) {
		char *end = NULL;
		long cnt = n ? strtol(args[0], &end, 10) : 0;
		if (!n || !end || *end || cnt < 1 || cnt > MAX_SPAWN || n < 2) {
			char msg[64];
			snprintf(msg, sizeof msg, "/spawn N task\xe2\x80\xa6 (N = 1..%d)", MAX_SPAWN);
			app_error(a, "usage", msg);
			return;
		}
		char *task = join_args(args + 1, n - 1);
		spawn_task(a, (int)cnt, task, "", principal);
		free(task);
	} else if (!strcmp(name, "stop")) {
		cancel_agent(a, agent_arg(a, args, n, &used));
	} else if (!strcmp(name, "diff")) {
		const char *ag = agent_arg(a, args, n, &used);
		if (a->terminal)
			view_add_diff(&a->view, op);
		st_diff_request b = {S(ag)};
		app_send(a, ag, op, principal, ST_KIND_DIFF, &b);
	} else if (!strcmp(name, "apply")) {
		const char *ag = agent_arg(a, args, n, &used);
		st_str *paths = st_xcalloc(n + 1, sizeof *paths);
		for (size_t i = used; i < n; i++)
			paths[i - used] = S(args[i]);
		st_apply b = {S(ag), paths, n - used, S("")};
		app_send(a, ag, op, principal, ST_KIND_APPLY, &b);
		free(paths);
	} else if (!strcmp(name, "judge")) {
		const char *ag = agent_arg(a, args, n, &used);
		st_judge_request b;
		memset(&b, 0, sizeof b);
		app_send(a, ag, op, principal, ST_KIND_JUDGE_REQ, &b);
	} else if (!strcmp(name, "model")) {
		char msg[300];
		if (n != 1) {
			snprintf(msg, sizeof msg, "model: %s", a->model);
			app_say(a, msg);
			return;
		}
		if (!st_config_valid_model(args[0])) {
			snprintf(msg, sizeof msg, "model \"%s\" is not anthropic/<id> or openai/<id>", args[0]);
			app_error(a, "model", msg);
			return;
		}
		free(a->model);
		a->model = st_xstrndup(args[0], strlen(args[0]));
		publish_state(a, false);
		snprintf(msg, sizeof msg, "model: %s", a->model);
		app_say(a, msg);
	} else if (!strcmp(name, "login")) {
		if (n != 1 || (strcmp(args[0], "claude") && strcmp(args[0], "codex"))) {
			app_error(a, "usage", "/login claude|codex");
			return;
		}
		char exe[PATH_MAX];
		ssize_t len = readlink("/proc/self/exe", exe, sizeof exe - 1);
		if (len <= 0) {
			app_error(a, "login", strerror(errno));
			return;
		}
		exe[len] = '\0';
		st_buf cmd = {0};
		shell_quote(&cmd, exe);
		st_buf_printf(&cmd, " login %s", args[0]);
		run_shell(a, cmd.p, principal, true);
		st_buf_free(&cmd);
	} else if (!strcmp(name, "hook")) {
		hook_cmd(a, args, n, principal);
	}
}

/* ---- shell ---- */

static void job_free(struct job *j)
{
	if (!j)
		return;
	free(j->cmd);
	free(j->principal);
	free(j);
}

static void next_job(app *a)
{
	if (a->running || !a->queue || !a->started)
		return;
	struct job *j = a->queue;
	a->queue = j->next;
	if (!a->queue)
		a->queue_tail = NULL;
	j->next = NULL;
	if (st_shell_run(a->sh, j->cmd) < 0) {
		app_error(a, "shell", st_errmsg());
		job_free(j);
		return;
	}
	a->running = j;
	free(a->last_cmd);
	a->last_cmd = st_xstrndup(j->cmd, strlen(j->cmd));
	st_buf_reset(&a->last_out);
	st_shell_start_body ss = {S(j->cmd)};
	app_pub(a, j->principal, NULL, ST_KIND_SHELL_START, &ss);
	if (a->terminal)
		scr_passthrough(&a->scr, true);
}

static void on_sh_output(void *ud, const char *p, size_t n)
{
	app *a = ud;
	if (a->closing)
		return; /* ~/.bash_logout after the screen is gone */
	if (!a->started) {
		st_buf_put(&a->startup, p, n); /* bashrc banner, shown once the screen is up */
		return;
	}
	if (a->terminal)
		scr_raw(&a->scr, p, n);
	if (a->running) {
		st_buf_put(&a->last_out, p, n);
		if (a->last_out.n > 2 * ST_HOOK_LAST_CAP) {
			memmove(a->last_out.p, a->last_out.p + a->last_out.n - ST_HOOK_LAST_CAP, ST_HOOK_LAST_CAP);
			a->last_out.n = ST_HOOK_LAST_CAP;
		}
	}
	st_pty_output b = {{(uint8_t *)p, n}};
	app_pub(a, NULL, NULL, ST_KIND_PTY_OUTPUT, &b);
}

static void app_key(void *ud, const st_key *k);

static void on_sh_done(void *ud, const st_shell_state *st)
{
	app *a = ud;
	st_host_env_update(a->env, st->cwd, st->path, st->functions, st->n_functions, st->aliases, st->n_aliases);
	if (!a->started) {
		a->started = true;
		free(a->track.cwd);
		a->track.cwd = st_xstrndup(st->cwd, strlen(st->cwd));
		st_loop_stop(a->loop); /* setup waits for this */
		return;
	}
	publish_state(a, false);
	struct job *j = a->running;
	a->running = NULL;
	st_shell_done b = {st->status, S(st->cwd)};
	app_pub(a, NULL, NULL, ST_KIND_SHELL_DONE, &b);
	if (a->terminal)
		scr_passthrough(&a->scr, false);
	/* Keys typed after the command stopped reading belong to the line
	 * editor, as with bash's own typeahead; they are decoded last. */
	st_buf ahead = {0};
	if (a->typed_pt) {
		a->typed_pt = false;
		if (a->terminal)
			st_shell_take_typeahead(a->sh, &ahead);
	}
	if (j && !j->hook) {
		fire_event(a, 1); /* shell.done */
		if (st->status != 0)
			fire_event(a, 0); /* shell.fail */
	}
	job_free(j);
	next_job(a);
	if (!a->running) {
		drain_typed(a);
		after_submit(a);
	}
	if (ahead.n && !a->done)
		st_keydec_feed(&a->dec, ahead.p, ahead.n, app_key, a);
	st_buf_free(&ahead);
}

static void on_sh_exit(void *ud, int status)
{
	app *a = ud;
	a->sh_exited = true;
	app_quit(a, status);
}

/* ---- terminal input ---- */

static const char *app_indicator(app *a, const char *text, size_t n, const char **style)
{
	if (streaming(a)) {
		*style = SGR_DIM;
		return "\xe2\x8b\xaf"; /* ⋯ */
	}
	if (parse_meta(text, n, NULL)) {
		*style = SGR_BOLD;
		return "/";
	}
	st_arena *ar = st_arena_new(4096);
	st_route r;
	const char *ind = "$";
	*style = SGR_GREEN;
	if (st_classify(ar, text, n, "", st_host_env_iface(a->env), &r) == 0) {
		if (!strcmp(r.route, "llm")) {
			ind = "?";
			*style = SGR_MAGENTA;
		} else if (!strcmp(r.route, "more")) {
			ind = "\xe2\x80\xa6";
			*style = SGR_YELLOW;
		}
	}
	st_arena_free(ar);
	return ind;
}

static void app_prompt(void *ud)
{
	app *a = ud;
	size_t n;
	const char *text = st_editor_buffer(a->ed, &n);
	const char *style;
	const char *ind = app_indicator(a, text, n, &style);
	const st_shell_state *st = st_shell_last_state(a->sh);
	char p[PATH_MAX + 16];
	snprintf(p, sizeof p, "%s %s ", base_name(st ? st->cwd : a->dir), ind);
	st_editor_set_prompt(a->ed, style, p);
}

/* Editor route callback: Enter continues the line on "more". */
static const char *app_route(void *ud, const char *text, size_t n)
{
	app *a = ud;
	if (parse_meta(text, n, NULL))
		return "meta";
	static char route[8];
	st_arena *ar = st_arena_new(4096);
	st_route r;
	snprintf(route, sizeof route, "shell");
	if (st_classify(ar, text, n, "", st_host_env_iface(a->env), &r) == 0)
		snprintf(route, sizeof route, "%s", r.route);
	st_arena_free(ar);
	return route;
}

static void submit_local(app *a, const char *text, const char *force)
{
	screen *s = &a->scr;
	size_t tn = strlen(text);
	if (streaming(a)) {
		bool blank = true;
		for (size_t i = 0; i < tn; i++)
			blank &= text[i] == ' ' || text[i] == '\t' || text[i] == '\n';
		if (blank) {
			scr_redraw(s);
			return;
		}
		scr_submitted(s);
		a->typed = st_xrealloc(a->typed, (a->ntyped + 1) * sizeof *a->typed);
		a->typed[a->ntyped++] = st_xstrndup(text, tn);
		st_buf q = {0};
		st_buf_printf(&q, "queued: %s", text);
		scr_line(s, q.p, q.n, SGR_DIM);
		st_buf_free(&q);
		scr_redraw(s);
		return;
	}
	meta_cmd m;
	if (parse_meta(text, tn, &m)) {
		scr_submitted(s);
		char op[ST_ID_LEN + 1];
		st_new_id(op);
		meta_line(a, text, &m, a->principal, op);
		meta_free(&m);
		after_submit(a);
		return;
	}
	st_arena *ar = st_arena_new(4096);
	st_route r;
	if (st_classify(ar, text, tn, force, st_host_env_iface(a->env), &r) < 0) {
		scr_submitted(s);
		app_error(a, "classify", st_errmsg());
		st_arena_free(ar);
		after_submit(a);
		return;
	}
	if (!strcmp(r.route, "more")) {
		/* "$ " + an incomplete line: keep editing on a new line. */
		char *t = st_xmalloc(tn + 2);
		memcpy(t, text, tn);
		t[tn] = '\n';
		t[tn + 1] = '\0';
		st_editor_load(a->ed, t, tn + 1);
		free(t);
		scr_redraw(s);
		st_arena_free(ar);
		return;
	}
	scr_submitted(s);
	if (!strcmp(r.route, "none")) {
		st_arena_free(ar);
		scr_redraw(s);
		return;
	}
	/* Routed.text keeps a "$ " prefix; dispatch strips it before running. */
	pub_routed(a, a->principal, NULL, text, &r);
	dispatch(a, &r, text, a->principal, false);
	st_arena_free(ar);
	after_submit(a);
}

static void app_key(void *ud, const st_key *k)
{
	app *a = ud;
	if (a->done)
		return;
	if (a->running) {
		/* A command started while keys were being decoded: forward them. */
		char b[8];
		size_t n = 0;
		if (k->type == ST_KEY_PASTE) {
			st_shell_write(a->sh, k->text, k->n);
			a->typed_pt = true;
			return;
		}
		if (k->type == ST_KEY_CTRL)
			b[n++] = k->rune == '@' ? 0 : (char)(k->rune - 'a' + 1);
		else if (k->type == ST_KEY_RUNE) {
			if (k->alt)
				b[n++] = 0x1b;
			n += st_utf8_encode(k->rune, b + n);
		} else if (k->type == ST_KEY_ENTER)
			b[n++] = '\r';
		else if (k->type == ST_KEY_TAB)
			b[n++] = '\t';
		else if (k->type == ST_KEY_BACKSPACE)
			b[n++] = 0x7f;
		else if (k->type == ST_KEY_ESCAPE)
			b[n++] = 0x1b;
		else if (k->type == ST_KEY_UNKNOWN) {
			st_shell_write(a->sh, k->text, k->n);
			a->typed_pt = true;
			return;
		}
		if (n) {
			st_shell_write(a->sh, b, n);
			a->typed_pt = true;
		}
		return;
	}
	int slot = st_key_slot(k);
	if (slot) {
		char trig[16];
		if (k->type == ST_KEY_F)
			snprintf(trig, sizeof trig, "F%d", slot);
		else
			snprintf(trig, sizeof trig, "alt-%c", (char)k->rune);
		fire_slot(a, slot, trig);
		return;
	}
	if (k->type == ST_KEY_CTRL && k->rune == 'c' && streaming(a)) {
		cancel_agent(a, DEFAULT_AGENT);
		return;
	}
	screen *s = &a->scr;
	switch (st_editor_key(a->ed, k)) {
	case ST_ED_NONE:
	case ST_ED_CANCEL:
		scr_redraw(s);
		break;
	case ST_ED_SUBMIT: {
		size_t n;
		const char *t = st_editor_text(a->ed, &n);
		char *text = st_xstrndup(t, n);
		const char *force = st_editor_force(a->ed);
		submit_local(a, text, force);
		free(text);
		break;
	}
	case ST_ED_EOF:
		if (!streaming(a)) {
			scr_submitted(s);
			app_quit(a, 0);
		}
		break;
	case ST_ED_CLEAR:
		scr_hide_editor(s);
		st_editor_detach(a->ed);
		scr_put(s, "\033[H\033[2J");
		scr_new_row(s, "");
		scr_begin(s);
		scr_redraw(s);
		break;
	case ST_ED_HOTKEY:
	case ST_ED_IGNORED:
		break;
	}
}

static void on_esc_timeout(st_loop *l, void *ud)
{
	app *a = ud;
	a->esc_timer = 0;
	st_keydec_timeout(&a->dec, app_key, a);
}

static void on_stdin(st_loop *l, int fd, uint32_t ev, void *ud)
{
	app *a = ud;
	char buf[4096];
	ssize_t r = read(fd, buf, sizeof buf);
	if (r < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	if (r <= 0) {
		st_loop_del_fd(l, fd);
		app_quit(a, 0);
		return;
	}
	if (a->running) {
		/* Passthrough: every byte goes to the PTY unchanged. */
		if (a->dec.n) {
			st_shell_write(a->sh, a->dec.buf, a->dec.n);
			a->dec.n = 0;
		}
		st_shell_write(a->sh, buf, (size_t)r);
		a->typed_pt = true;
		return;
	}
	st_keydec_feed(&a->dec, buf, (size_t)r, app_key, a);
	if (a->esc_timer) {
		st_loop_cancel_timer(l, a->esc_timer);
		a->esc_timer = 0;
	}
	if (st_keydec_pending(&a->dec))
		a->esc_timer = st_loop_timer(l, ST_ESC_TIMEOUT_NS, on_esc_timeout, a);
}

static void app_resize(app *a)
{
	uint16_t r, c;
	if (st_term_size(1, &r, &c) < 0 || !r || !c)
		return;
	st_shell_resize(a->sh, r, c);
	scr_resize(&a->scr, r, c);
	if (!a->running)
		scr_redraw(&a->scr);
}

static void on_signal(st_loop *l, int fd, uint32_t ev, void *ud)
{
	app *a = ud;
	struct signalfd_siginfo si;
	while (read(fd, &si, sizeof si) == (ssize_t)sizeof si) {
		if (si.ssi_signo == SIGWINCH && a->terminal)
			app_resize(a);
		else if (si.ssi_signo == SIGINT || si.ssi_signo == SIGTERM || si.ssi_signo == SIGHUP)
			app_quit(a, 0);
	}
}

/* ---- bus events and remote members ---- */

static void on_bus(void *ud, const st_envelope *env)
{
	app *a = ud;
	trim_kick();
	if (!a->ready) {
		/* The shell is still starting and nothing is drawn yet: keep the
		 * event for after setup, as Go's buffered subscription does. */
		a->early_bus = st_xrealloc(a->early_bus, (a->n_early_bus + 1) * sizeof *a->early_bus);
		a->early_bus[a->n_early_bus++] = st_envelope_clone(env);
		return;
	}
	if (str_is(env->from.actor, "ui") &&
	    (env->kind == ST_KIND_PTY_OUTPUT || env->kind == ST_KIND_SHELL_START || env->kind == ST_KIND_SHELL_DONE))
		return; /* drawn locally already */
	if (trk_observe(&a->track, env) && a->terminal) {
		status_line l = {0};
		trk_segments(&a->track, &l);
		scr_set_status(&a->scr, &l);
	}
	if (a->terminal)
		view_render(&a->view, env);
	switch (env->kind) {
	case ST_KIND_OP_STATE: {
		st_str s = env->body.op_state.state;
		if ((str_is(s, "completed") || str_is(s, "cancelled") || str_is(s, "rejected") || str_is(s, "unknown")) &&
		    fg_take(a, env->op) && !streaming(a)) {
			if (a->terminal)
				scr_line_start(&a->scr);
			drain_typed(a);
			after_submit(a);
		}
		break;
	}
	case ST_KIND_DONE:
		if (str_is(env->from.actor, DEFAULT_AGENT))
			fire_event(a, 2); /* llm.done */
		break;
	case ST_KIND_AGENT_STATE:
		if (str_is(env->body.agent_state.state, "done"))
			fire_event(a, 3);
		else if (str_is(env->body.agent_state.state, "failed"))
			fire_event(a, 4);
		break;
	case ST_KIND_CONTROL:
		if (str_is(env->body.control.action, "quit"))
			app_quit(a, 0);
		break;
	case ST_KIND_MEMBER:
		if (env->body.member.joined)
			publish_state(a, true);
		break;
	default:
		break;
	}
	if (a->terminal && !a->running && !a->done)
		a->scr.want_ed = true;
}

static void on_bus_overflow(void *ud)
{
	app *a = ud;
	if (a->terminal)
		a->scr.want_ed = true;
}

static void forward(app *a, const char *to, const st_envelope *env)
{
	if (!has_agent(a, to)) {
		char msg[128];
		snprintf(msg, sizeof msg, "no agent %s", to);
		app_error(a, "no_agent", msg);
		return;
	}
	st_envelope *f = st_envelope_clone(env);
	f->from = a->self;
	f->to = (st_address){{st_arena_strndup(f->arena, to, strlen(to)), strlen(to)}, 0};
	f->cause = (st_str){st_arena_strndup(f->arena, env->id.p, env->id.n), env->id.n};
	char id[ST_ID_LEN + 1];
	st_new_id(id);
	f->id = (st_str){st_arena_strndup(f->arena, id, ST_ID_LEN), ST_ID_LEN};
	f->time = st_now_ns();
	if (st_send(a->sys, f) < 0) {
		char msg[512];
		snprintf(msg, sizeof msg, "%s: %s", to, st_errmsg());
		app_error(a, "send", msg);
	}
}

static void control(app *a, const st_envelope *env)
{
	const st_control *b = &env->body.control;
	char target[128];
	snprintf(target, sizeof target, "%.*s", (int)b->target.n, b->target.p);
	if (str_is(b->action, "quit")) {
		app_quit(a, 0);
	} else if (str_is(b->action, "cancel")) {
		if (!strcmp(target, "shell") || (!*target && a->running))
			st_shell_interrupt(a->sh);
		else if (!*target)
			cancel_agent(a, DEFAULT_AGENT);
		else if (has_agent(a, target))
			cancel_agent(a, target);
		else
			forward(a, DEFAULT_AGENT, env);
	} else if (str_is(b->action, "stop")) {
		const char *t = *target ? target : DEFAULT_AGENT;
		if (has_agent(a, t))
			cancel_agent(a, t);
	}
}

/* Envelopes addressed to "ui": remote members and agents (Go remote). */
static void ui_handle(app *a, const st_envelope *env0)
{
	char p[256];
	snprintf(p, sizeof p, "%.*s", (int)env0->principal.n, env0->principal.p);
	char op[256];
	if (env0->op.n)
		snprintf(op, sizeof op, "%.*s", (int)env0->op.n, env0->op.p);
	else
		snprintf(op, sizeof op, "%.*s", (int)env0->id.n, env0->id.p); /* the request is the operation */
	st_envelope *env = st_envelope_clone(env0);
	env->op = (st_str){st_arena_strndup(env->arena, op, strlen(op)), strlen(op)};
	switch (env->kind) {
	case ST_KIND_INPUT: {
		char *text = dupstr(env->body.input.text);
		char *force = dupstr(env->body.input.force);
		meta_cmd m;
		if (parse_meta(text, strlen(text), &m)) {
			meta_line(a, text, &m, p, op);
			meta_free(&m);
		} else {
			st_arena *ar = st_arena_new(4096);
			st_route r;
			if (classify(a, ar, text, force, &r) == 0) {
				pub_routed(a, p, op, text, &r);
				dispatch(a, &r, text, p, false);
			}
			st_arena_free(ar);
		}
		free(text);
		free(force);
		after_submit(a);
		break;
	}
	case ST_KIND_ASK: {
		char *to = env->body.ask.agent.n ? dupstr(env->body.ask.agent) : st_xstrndup(DEFAULT_AGENT, 4);
		if (!strcmp(to, DEFAULT_AGENT))
			fg_add(a, op);
		forward(a, to, env);
		free(to);
		break;
	}
	case ST_KIND_SPAWN: {
		const st_spawn *b = &env->body.spawn;
		bool blank = true;
		for (size_t i = 0; i < b->task.n; i++)
			blank &= b->task.p[i] == ' ' || b->task.p[i] == '\t' || b->task.p[i] == '\n';
		if (b->count < 1 || b->count > MAX_SPAWN || blank) {
			char msg[64];
			snprintf(msg, sizeof msg, "spawn needs 1..%d agents and a task", MAX_SPAWN);
			app_error(a, "spawn", msg);
			break;
		}
		char *task = dupstr(b->task), *model = dupstr(b->model);
		spawn_task(a, (int)b->count, task, model, p);
		free(task);
		free(model);
		break;
	}
	case ST_KIND_DIFF: {
		char *to = env->body.diff.agent.n ? dupstr(env->body.diff.agent) : st_xstrndup(DEFAULT_AGENT, 4);
		forward(a, to, env);
		free(to);
		break;
	}
	case ST_KIND_APPLY: {
		char *to = env->body.apply.agent.n ? dupstr(env->body.apply.agent) : st_xstrndup(DEFAULT_AGENT, 4);
		forward(a, to, env);
		free(to);
		break;
	}
	case ST_KIND_JUDGE_REQ:
		forward(a, DEFAULT_AGENT, env);
		break;
	case ST_KIND_CONTROL:
		control(a, env);
		break;
	case ST_KIND_RESIZE:
		if (!a->terminal)
			st_shell_resize(a->sh, env->body.resize.rows, env->body.resize.cols);
		break;
	case ST_KIND_PTY_INPUT: {
		char msg[384];
		snprintf(msg, sizeof msg, "PTY input is reserved for the session owner's terminal (%s)", p);
		app_error(a, "denied", msg);
		break;
	}
	default:
		break;
	}
	st_envelope_destroy(env);
}

static void ui_receive(st_actor *self, const st_envelope *env0)
{
	app *a = st_actor_state(self);
	if (!a->ready) {
		/* A member attached while the shell starts: run it once set up. */
		a->early = st_xrealloc(a->early, (a->n_early + 1) * sizeof *a->early);
		a->early[a->n_early++] = st_envelope_clone(env0);
		return;
	}
	ui_handle(a, env0);
}

/* ---- run ---- */

typedef struct {
	const char *session, *model;
	bool terminal, no_sandbox, no_net;
	st_shell_startup startup; /* the user's startup files (spec/shell.md) */
	const char *rcfile;
} run_opts;

static void startup_timeout(st_loop *l, void *ud)
{
	*(bool *)ud = true;
	st_loop_stop(l);
}

static int app_setup(app *a, const run_opts *o)
{
	char cwd[PATH_MAX];
	if (!getcwd(cwd, sizeof cwd)) {
		st_seterr("getcwd: %s", strerror(errno));
		return -1;
	}
	a->dir = st_xstrndup(cwd, strlen(cwd));
	char user[128];
	char pr[160];
	snprintf(pr, sizeof pr, "human:%s", user_name(user, sizeof user));
	a->principal = st_xstrndup(pr, strlen(pr));
	/* a->conf is the loaded configuration with the session flags applied
	 * (app_run); its model is valid (the loader rejects anything else). */
	a->model = st_xstrndup(a->conf.model, strlen(a->conf.model));
	a->hooks = st_hooks_from_config(&a->conf);
	if (o->session && *o->session) {
		a->session = st_xstrndup(o->session, strlen(o->session));
	} else {
		char *p = st_session_socket_path("default");
		bool busy = live(p);
		free(p);
		char name[32];
		snprintf(name, sizeof name, busy ? "%d" : "default", (int)getpid());
		a->session = st_xstrndup(name, strlen(name));
	}
	a->track.session = st_xstrndup(a->session, strlen(a->session));
	a->track.model = st_xstrndup(a->model, strlen(a->model));
	a->track.cwd = st_xstrndup(a->dir, strlen(a->dir));
	a->self = A("ui");
	a->terminal = o->terminal;

	uint16_t rows = 24, cols = 80;
	if (a->terminal) {
		if (!isatty(0) || !isatty(1)) {
			st_seterr("ui: stdin and stdout must be a terminal (use `sting serve` for a headless session)");
			return -1;
		}
		uint16_t r, c;
		if (st_term_size(1, &r, &c) == 0 && r && c)
			rows = r, cols = c;
	}
	/* Signals arrive on the loop; children get a clean mask (shell.c). */
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGWINCH);
	if (!a->terminal) {
		sigaddset(&set, SIGINT);
		sigaddset(&set, SIGTERM);
		sigaddset(&set, SIGHUP);
	}
	sigprocmask(SIG_BLOCK, &set, &a->oldmask);
	a->masked = true;
	a->sigfd = signalfd(-1, &set, SFD_CLOEXEC | SFD_NONBLOCK);
	if (a->sigfd >= 0)
		st_loop_add_fd(a->loop, a->sigfd, ST_EV_READ, on_signal, a);

	a->env = st_host_env_new();
	/* Raw mode first: keys typed while a slow rc file runs stay unechoed in
	 * the tty until the editor reads them. The PTY gets the modes saved
	 * before the switch (shell.c). */
	if (a->terminal) {
		if (st_term_raw(0) < 0)
			return -1;
		a->raw = true;
	}
	/* The session is reachable before the shell starts (a heavy ~/.bashrc
	 * can take seconds): members who attach meanwhile get their welcome,
	 * and what they send runs once setup is done. */
	a->sys = st_system_new(a->loop);
	a->sub = st_subscribe(a->sys, 4096, on_bus, on_bus_overflow, a);
	a->ui = st_actor_spawn(a->sys, "ui", ui_receive, NULL, a, NULL);
	if (!a->ui)
		return -1;
	if (spawn_agent(a, DEFAULT_AGENT) < 0)
		return -1;
	char *sock = st_session_socket_path(a->session);
	a->sess = st_session_serve(a->sys, sock, a->session, a->dir, a->terminal ? a->principal : NULL, 0);
	if (!a->sess)
		app_error(a, "session", st_errmsg());
	free(sock);
	st_shell_opts so = {.pty = true, .dir = a->dir, .rows = rows, .cols = cols, .startup = o->startup,
			    .rcfile = o->rcfile, .ud = a, .on_output = on_sh_output, .on_done = on_sh_done,
			    .on_exit = on_sh_exit};
	a->sh = st_shell_start(a->loop, &so);
	if (!a->sh)
		return -1;
	bool timed_out = false;
	uint64_t t = st_loop_timer(a->loop, 30LL * 1000000000, startup_timeout, &timed_out);
	st_loop_run(a->loop);
	st_loop_cancel_timer(a->loop, t);
	if (a->done) {
		st_seterr("shell exited during startup (status %d)", a->exit);
		return -1;
	}
	if (!a->started) {
		st_seterr("shell did not start within 30 s");
		return -1;
	}
	publish_state(a, true);

	if (a->terminal) {
		char *hist = st_history_default_path();
		a->ed = st_editor_new(hist, app_route, a);
		free(hist);
		a->out = st_out_new(a->loop, 1);
		a->scr = (screen){.loop = a->loop, .out = a->out, .rows = rows, .cols = cols, .ed = a->ed,
				  .prompt = app_prompt, .pud = a, .row_ok = true};
		a->view = (view){.scr = &a->scr, .track = &a->track, .self = a->principal, .fg_agent = DEFAULT_AGENT};
		st_loop_add_fd(a->loop, 0, ST_EV_READ, on_stdin, a);
		if (a->startup.n)
			scr_raw(&a->scr, a->startup.p, a->startup.n);
		/* Configuration problems above the first prompt (spec/config.md
		 * "Diagnostics"): errors red, warnings yellow. */
		for (size_t i = 0; i < a->conf.n_diags; i++) {
			const st_config_diag *d = &a->conf.diags[i];
			st_buf b = {0};
			st_buf_printf(&b, "%s\n", d->line);
			scr_text(&a->scr, b.p, b.n, d->warning ? SGR_YELLOW : SGR_RED);
			st_buf_free(&b);
		}
		trk_segments(&a->track, &a->scr.status);
		scr_begin(&a->scr);
		scr_redraw(&a->scr);
		scr_settle(&a->scr);
		st_out_flush(a->out);
	}
	st_buf_free(&a->startup);
	trim_loop = a->loop;
	trim_kick();
	a->ready = true;
	for (size_t i = 0; i < a->n_early_bus; i++) {
		on_bus(a, a->early_bus[i]);
		st_envelope_destroy(a->early_bus[i]);
	}
	free(a->early_bus);
	a->early_bus = NULL;
	a->n_early_bus = 0;
	for (size_t i = 0; i < a->n_early; i++) {
		ui_handle(a, a->early[i]);
		st_envelope_destroy(a->early[i]);
	}
	free(a->early);
	a->early = NULL;
	a->n_early = 0;
	return 0;
}

static void app_teardown(app *a)
{
	if (a->raw)
		st_loop_del_fd(a->loop, 0);
	if (a->esc_timer)
		st_loop_cancel_timer(a->loop, a->esc_timer);
	a->esc_timer = 0;
	if (a->terminal && a->out) {
		a->scr.want_ed = false;
		scr_end(&a->scr);
		scr_put(&a->scr, "\r\n");
		st_out_flush(a->out);
	}
	if (a->raw)
		st_term_restore();
	if (a->sess)
		st_session_close(a->sess);
	if (a->sys)
		st_system_free(a->sys);
	if (a->sh) {
		static bool tick;
		/* An idle bash gets end of input, so it exits as it would at the
		 * end of a terminal session and a login shell runs
		 * ~/.bash_logout (spec/shell.md); its output is discarded, the
		 * screen is gone. 2 s, then (or with a command running) hang up. */
		if (a->started && !a->sh_exited && !st_shell_busy(a->sh)) {
			a->closing = true;
			st_shell_close_input(a->sh);
			int64_t until = st_mono_ns() + 2000000000LL;
			while (!a->sh_exited && st_mono_ns() < until) {
				uint64_t t = st_loop_timer(a->loop, 20 * 1000000, startup_timeout, &tick);
				st_loop_run(a->loop);
				st_loop_cancel_timer(a->loop, t);
			}
		}
		/* Hang bash up and let the loop reap it (SIGKILL after 2 s), so
		 * nothing outlives the session and nothing is left unreaped. */
		pid_t pid = st_shell_pid(a->sh);
		st_shell_free(a->sh);
		a->sh = NULL;
		int64_t until = st_mono_ns() + 3000000000LL;
		while (pid > 0 && st_mono_ns() < until && !(kill(pid, 0) < 0 && errno == ESRCH)) {
			st_loop_timer(a->loop, 20 * 1000000, startup_timeout, &tick);
			st_loop_run(a->loop);
		}
	}
	if (a->sigfd >= 0) {
		st_loop_del_fd(a->loop, a->sigfd);
		close(a->sigfd);
	}
	st_out_free(a->out);
	st_editor_free(a->ed);
	st_keydec_free(&a->dec);
	view_free(&a->view);
	st_hooks_free(a->hooks);
	st_host_env_free(a->env);
	trk_free(&a->track);
	status_free(&a->scr.status);
	st_buf_free(&a->state_key);
	st_buf_free(&a->scr.tmp);
	st_buf_free(&a->scr.row);
	while (a->queue) {
		struct job *j = a->queue;
		a->queue = j->next;
		job_free(j);
	}
	job_free(a->running);
	for (size_t i = 0; i < a->nfg; i++)
		free(a->fg[i]);
	free(a->fg);
	for (size_t i = 0; i < a->ntyped; i++)
		free(a->typed[i]);
	free(a->typed);
	for (size_t i = 0; i < a->nagents; i++)
		free(a->agents[i]);
	free(a->agents);
	for (size_t i = 0; i < a->n_early; i++)
		st_envelope_destroy(a->early[i]);
	free(a->early);
	for (size_t i = 0; i < a->n_early_bus; i++)
		st_envelope_destroy(a->early_bus[i]);
	free(a->early_bus);
	free(a->last_cmd);
	st_buf_free(&a->last_out);
	st_buf_free(&a->startup);
	free(a->model);
	free(a->session);
	free(a->principal);
	free(a->dir);
}

/* Loads the configuration (spec/config.md); NULL after printing a --set
 * problem (the command exits 2). A headless session reports diagnostics on
 * stderr, the terminal above its first prompt (app_setup). */
static st_config *load_config(const st_config_opts *g, bool print_diags)
{
	st_config *c;
	if (st_config_load(g, &c) < 0) {
		fprintf(stderr, "sting: %s\n", st_errmsg());
		return NULL;
	}
	if (print_diags)
		st_config_print_diags(c, stderr, false);
	return c;
}

/* Runs a session with the loaded configuration (freed here) plus the
 * session's flags (the command-line layer). Its exit status, or -1 with
 * st_err when it could not start (everything undone, including the signal
 * mask, so the caller may exec bash instead: spec/shell.md rule 6). */
static int app_run(const run_opts *o, st_config *loaded)
{
	st_config_set_current(loaded);
	app a;
	memset(&a, 0, sizeof a);
	a.conf = *loaded;
	if (o->model && *o->model)
		a.conf.model = o->model;
	if (o->no_sandbox)
		a.conf.sandbox.enabled = false;
	if (o->no_net)
		a.conf.sandbox.network = false;
	a.sigfd = -1;
	a.loop = st_loop_new();
	int code;
	if (app_setup(&a, o) < 0) {
		char msg[600];
		snprintf(msg, sizeof msg, "%s", st_errmsg());
		app_teardown(&a);
		st_loop_free(a.loop);
		if (a.masked)
			sigprocmask(SIG_SETMASK, &a.oldmask, NULL);
		st_seterr("%s", msg);
		code = -1;
	} else {
		while (!a.done)
			st_loop_run(a.loop);
		code = a.exit;
		app_teardown(&a);
		trim_loop = NULL;
		trim_timer = 0;
		/* Let the killed shell/agents be reaped before the loop goes. */
		st_loop_free(a.loop);
	}
	st_config_set_current(NULL);
	st_config_free(loaded);
	return code;
}

/* sting serve: --session NAME | --session=NAME | -session NAME, --model ...,
 * --no-sandbox, --no-net */
static int parse_session_flags(int argc, char **argv, run_opts *o, const char *usage)
{
	for (int i = 1; i < argc; i++) {
		const char *f = argv[i];
		if (f[0] != '-') {
			fprintf(stderr, "sting: unknown command \"%s\" (sting help lists them)\n", f);
			return 2;
		}
		const char *name = f + (f[1] == '-' ? 2 : 1);
		const char *eq = strchr(name, '=');
		size_t nl = eq ? (size_t)(eq - name) : strlen(name);
		const char **dst = NULL;
		if (nl == 7 && !strncmp(name, "session", 7))
			dst = &o->session;
		else if (nl == 5 && !strncmp(name, "model", 5))
			dst = &o->model;
		else if (nl == 10 && !strncmp(name, "no-sandbox", 10) && !eq) {
			o->no_sandbox = true;
			continue;
		} else if (nl == 6 && !strncmp(name, "no-net", 6) && !eq) {
			o->no_net = true;
			continue;
		} else if ((nl == 1 && name[0] == 'h') || (nl == 4 && !strncmp(name, "help", 4))) {
			puts(usage);
			return 0;
		}
		if (!dst) {
			fprintf(stderr, "sting: unknown flag %s\n%s\n", f, usage);
			return 2;
		}
		if (eq) {
			*dst = eq + 1;
		} else if (i + 1 < argc) {
			*dst = argv[++i];
		} else {
			fprintf(stderr, "sting: flag needs an argument: %s\n", f);
			return 2;
		}
	}
	if (o->no_net && o->no_sandbox) {
		fputs("sting serve: --no-net needs the sandbox\n", stderr);
		return 2;
	}
	if (o->model && *o->model && !st_config_valid_model(o->model)) {
		fprintf(stderr, "sting serve: --model: model \"%s\" is not anthropic/<id> or openai/<id>\n", o->model);
		return 2;
	}
	return -1;
}

/* spec/shell.md "Startup files": login wins over --norc, --norc over
 * --rcfile; --noprofile only matters for a login session. */
int st_terminal_run(const st_terminal_opts *t)
{
	if (t->no_net && t->no_sandbox) {
		fputs("sting: --no-net needs the sandbox\n", stderr);
		return 2;
	}
	if (t->model && *t->model && !st_config_valid_model(t->model)) {
		fprintf(stderr, "sting: --model: model \"%s\" is not anthropic/<id> or openai/<id>\n", t->model);
		return 2;
	}
	run_opts o = {.terminal = true, .session = t->session, .model = t->model, .no_sandbox = t->no_sandbox,
		      .no_net = t->no_net, .rcfile = t->rcfile};
	if (t->login)
		o.startup = t->noprofile ? ST_STARTUP_LOGIN_NOPROFILE : ST_STARTUP_LOGIN;
	else if (t->norc)
		o.startup = ST_STARTUP_NORC;
	st_config *c = load_config(t->globals, false);
	return c ? app_run(&o, c) : 2;
}

int cmd_serve(int argc, char **argv)
{
	run_opts o = {.terminal = false};
	int rc = parse_session_flags(argc, argv, &o,
				     "usage: sting serve [--session NAME] [--model provider/model] [--no-sandbox] [--no-net]\n"
				     "Runs the session without a terminal until SIGINT/SIGTERM, /quit or the shell exits.");
	if (rc >= 0)
		return rc;
	st_config *c = load_config(st_config_options(), true);
	if (!c)
		return 2;
	if (!o.session || !*o.session)
		o.session = "default";
	char *p = st_session_socket_path(o.session);
	fprintf(stderr, "sting: serving session %s on %s\n", o.session, p);
	free(p);
	rc = app_run(&o, c);
	if (rc < 0) {
		fprintf(stderr, "sting serve: %s\n", st_errmsg());
		return 1;
	}
	return rc;
}

/* ---- sting attach: a remote terminal (Go attach.go) ---- */

typedef struct {
	st_loop *loop;
	st_client *cl;
	const char *self;
	st_out *out;
	screen scr;
	st_editor *ed;
	view view;
	st_keydec dec;
	st_host_env *env;
	tracker track;
	char *pending; /* submitted text waiting for its route */
	bool busy;     /* a shell command is running in the session */
	int code;      /* -1 while running */
	uint64_t esc_timer;
	int sigfd;
} attach;

static void at_finish(attach *t, int code)
{
	if (t->code < 0)
		t->code = code;
	st_loop_stop(t->loop);
}

static void at_prompt(void *ud)
{
	attach *t = ud;
	const char *base = base_name(t->track.cwd);
	char p[PATH_MAX + 16];
	const char *style = SGR_GREEN, *ind = "$";
	size_t n;
	const char *text = st_editor_buffer(t->ed, &n);
	if (t->busy) {
		style = SGR_DIM;
		ind = "\xe2\x8b\xaf";
	} else if (parse_meta(text, n, NULL)) {
		style = SGR_BOLD;
		ind = "/";
	} else {
		st_arena *ar = st_arena_new(4096);
		st_route r;
		if (st_classify(ar, text, n, "", st_host_env_iface(t->env), &r) == 0) {
			if (!strcmp(r.route, "llm"))
				style = SGR_MAGENTA, ind = "?";
			else if (!strcmp(r.route, "more"))
				style = SGR_YELLOW, ind = "\xe2\x80\xa6";
		}
		st_arena_free(ar);
	}
	snprintf(p, sizeof p, "%s %s ", base, ind);
	st_editor_set_prompt(t->ed, style, p);
}

/* The session decides continuation (Go attach submits every Enter). */
static const char *at_route(void *ud, const char *text, size_t n)
{
	return "shell";
}

static void at_send(attach *t, st_kind kind, const void *body)
{
	st_envelope *e = st_envelope_new(A(t->self), A(NULL), NULL, kind, body);
	if (st_client_send(t->cl, e) < 0) {
		char msg[512];
		snprintf(msg, sizeof msg, "send: %s", st_errmsg());
		scr_line(&t->scr, msg, strlen(msg), SGR_RED);
	}
}

static void at_key(void *ud, const st_key *k)
{
	attach *t = ud;
	if (t->code >= 0)
		return;
	screen *s = &t->scr;
	size_t bn;
	st_editor_buffer(t->ed, &bn);
	if (k->type == ST_KEY_CTRL && k->rune == 'c' && bn == 0) {
		st_control c = {S("cancel"), S("")};
		at_send(t, ST_KIND_CONTROL, &c);
		scr_redraw(s);
		return;
	}
	switch (st_editor_key(t->ed, k)) {
	case ST_ED_NONE:
	case ST_ED_CANCEL:
		scr_redraw(s);
		break;
	case ST_ED_SUBMIT: {
		size_t n;
		const char *tx = st_editor_text(t->ed, &n);
		char *text = st_xstrndup(tx, n);
		const char *force = st_editor_force(t->ed);
		bool blank = true;
		for (size_t i = 0; i < n; i++)
			blank &= text[i] == ' ' || text[i] == '\t' || text[i] == '\n';
		if (blank) {
			scr_submitted(s);
			scr_redraw(s);
			free(text);
			break;
		}
		meta_cmd m;
		bool is_meta = parse_meta(text, n, &m);
		if (is_meta && !strcmp(m.name, "help") && m.n == 0) {
			meta_free(&m);
			scr_submitted(s);
			scr_block(s, help_text, "");
			scr_redraw(s);
			free(text);
			break;
		}
		if (is_meta)
			meta_free(&m);
		st_input in = {S(text), S(force)};
		at_send(t, ST_KIND_INPUT, &in);
		if (is_meta) {
			scr_submitted(s);
			scr_redraw(s);
			free(text);
			break;
		}
		/* The line stays in the editor until the session routes it (Go
		 * attach): "more" continues it there, anything else records it. */
		free(t->pending);
		t->pending = text;
		break;
	}
	case ST_ED_EOF:
		scr_submitted(s);
		at_finish(t, 0);
		break;
	case ST_ED_CLEAR:
		scr_hide_editor(s);
		st_editor_detach(t->ed);
		scr_put(s, "\033[H\033[2J");
		scr_new_row(s, "");
		scr_begin(s);
		scr_redraw(s);
		break;
	case ST_ED_HOTKEY:
	case ST_ED_IGNORED:
		break;
	}
}

static void at_event(void *ud, const st_envelope *env)
{
	attach *t = ud;
	screen *s = &t->scr;
	if (!env) {
		char msg[600];
		snprintf(msg, sizeof msg, "session ended: %s", st_errmsg());
		if (strstr(msg, "connection closed"))
			snprintf(msg, sizeof msg, "session ended");
		scr_line(s, msg, strlen(msg), SGR_DIM);
		at_finish(t, 0);
		return;
	}
	if (trk_observe(&t->track, env)) {
		status_line l = {0};
		trk_segments(&t->track, &l);
		scr_set_status(s, &l);
	}
	switch (env->kind) {
	case ST_KIND_ROUTE:
		if (str_is(env->principal, t->self) && t->pending && str_is(env->body.route.text, t->pending)) {
			if (str_is(env->body.route.route, "more")) {
				/* Continue the line here: text + newline back in the editor. */
				size_t n = strlen(t->pending);
				char *again = st_xmalloc(n + 2);
				memcpy(again, t->pending, n);
				again[n] = '\n';
				again[n + 1] = '\0';
				st_editor_load(t->ed, again, n + 1);
				free(again);
			} else {
				scr_submitted(s);
			}
			free(t->pending);
			t->pending = NULL;
			scr_redraw(s);
		}
		break;
	case ST_KIND_SHELL_START:
		t->busy = true;
		scr_line_start(s);
		break;
	case ST_KIND_PTY_OUTPUT:
		scr_raw(s, (const char *)env->body.pty_output.data.p, env->body.pty_output.data.n);
		break;
	case ST_KIND_SHELL_DONE:
		t->busy = false;
		scr_put(s, SGR_RESET);
		scr_line_start(s);
		break;
	case ST_KIND_SESSION: {
		/* Classify with the session's own shell state (Go attach). */
		const st_session_state *b = &env->body.session;
		char **fn = st_xcalloc(b->n_functions + 1, sizeof *fn);
		char **al = st_xcalloc(b->n_aliases + 1, sizeof *al);
		for (size_t i = 0; i < b->n_functions; i++)
			fn[i] = dupstr(b->functions[i]);
		for (size_t i = 0; i < b->n_aliases; i++)
			al[i] = dupstr(b->aliases[i]);
		char *cwd = dupstr(b->cwd), *path = dupstr(b->path);
		st_host_env_update(t->env, cwd, path, (const char *const *)fn, b->n_functions,
				   (const char *const *)al, b->n_aliases);
		for (size_t i = 0; i < b->n_functions; i++)
			free(fn[i]);
		for (size_t i = 0; i < b->n_aliases; i++)
			free(al[i]);
		free(fn);
		free(al);
		free(cwd);
		free(path);
		break;
	}
	case ST_KIND_CONTROL:
		if (str_is(env->body.control.action, "quit")) {
			scr_linef(s, SGR_DIM, "session ended by %.*s", (int)env->principal.n, env->principal.p);
			at_finish(t, 0);
			return;
		}
		break;
	default:
		break;
	}
	view_render(&t->view, env);
	s->want_ed = true;
}

static void at_esc(st_loop *l, void *ud)
{
	attach *t = ud;
	t->esc_timer = 0;
	st_keydec_timeout(&t->dec, at_key, t);
}

static void at_stdin(st_loop *l, int fd, uint32_t ev, void *ud)
{
	attach *t = ud;
	char buf[4096];
	ssize_t r = read(fd, buf, sizeof buf);
	if (r < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	if (r <= 0) {
		st_loop_del_fd(l, fd);
		at_finish(t, 0);
		return;
	}
	st_keydec_feed(&t->dec, buf, (size_t)r, at_key, t);
	if (t->esc_timer) {
		st_loop_cancel_timer(l, t->esc_timer);
		t->esc_timer = 0;
	}
	if (st_keydec_pending(&t->dec))
		t->esc_timer = st_loop_timer(l, ST_ESC_TIMEOUT_NS, at_esc, t);
}

static void at_signal(st_loop *l, int fd, uint32_t ev, void *ud)
{
	attach *t = ud;
	struct signalfd_siginfo si;
	while (read(fd, &si, sizeof si) == (ssize_t)sizeof si) {
		uint16_t r, c;
		if (si.ssi_signo == SIGWINCH && st_term_size(1, &r, &c) == 0) {
			scr_resize(&t->scr, r, c);
			scr_redraw(&t->scr);
		}
	}
}

/* "default" if live, else the only live session. */
static char *find_session(const char *name)
{
	if (name && *name)
		return st_session_socket_path(name);
	char *p = st_session_socket_path("default");
	if (live(p))
		return p;
	char *dir = st_xstrndup(p, strlen(p));
	free(p);
	char *slash = strrchr(dir, '/');
	if (slash)
		*slash = '\0';
	DIR *d = opendir(dir);
	char **alive = NULL;
	size_t n = 0;
	for (struct dirent *e; d && (e = readdir(d));) {
		size_t l = strlen(e->d_name);
		if (l < 6 || strcmp(e->d_name + l - 5, ".sock"))
			continue;
		st_buf full = {0};
		st_buf_printf(&full, "%s/%s", dir, e->d_name);
		if (live(full.p)) {
			alive = st_xrealloc(alive, (n + 1) * sizeof *alive);
			alive[n++] = full.p;
		} else {
			st_buf_free(&full);
		}
	}
	if (d)
		closedir(d);
	for (size_t i = 1; i < n; i++) /* sort for a stable message */
		for (size_t j = i; j > 0 && strcmp(alive[j - 1], alive[j]) > 0; j--) {
			char *x = alive[j];
			alive[j] = alive[j - 1];
			alive[j - 1] = x;
		}
	char *res = NULL;
	if (n == 0) {
		st_seterr("attach: no live session in %s", dir);
	} else if (n == 1) {
		res = alive[0];
		alive[0] = NULL;
	} else {
		st_buf names = {0};
		for (size_t i = 0; i < n; i++) {
			const char *b = base_name(alive[i]);
			st_buf_printf(&names, "%s%.*s", i ? " " : "", (int)(strlen(b) - 5), b);
		}
		st_seterr("attach: several sessions, name one: %s", names.p);
		st_buf_free(&names);
	}
	for (size_t i = 0; i < n; i++)
		free(alive[i]);
	free(alive);
	free(dir);
	return res;
}

int cmd_attach(int argc, char **argv)
{
	if (argc > 2 || (argc == 2 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help")))) {
		puts(attach_usage);
		return argc == 2 ? 0 : 2;
	}
	char *path = find_session(argc == 2 ? argv[1] : NULL);
	if (!path) {
		fprintf(stderr, "sting: %s\n", st_errmsg());
		return 1;
	}
	if (!isatty(0) || !isatty(1)) {
		free(path);
		fprintf(stderr, "sting attach: attach: stdin and stdout must be a terminal\n");
		return 2;
	}
	attach t;
	memset(&t, 0, sizeof t);
	t.code = -1;
	t.loop = st_loop_new();
	char user[128], pr[160];
	snprintf(pr, sizeof pr, "human:%s", user_name(user, sizeof user));
	t.self = pr;
	st_hello h = {S(pr), S("sting/attach"), S(STING_VERSION), S("")};
	st_envelope *w = NULL;
	t.cl = st_client_dial(t.loop, path, &h, &w, at_event, &t);
	free(path);
	if (!t.cl) {
		fprintf(stderr, "sting attach: %s\n", st_errmsg());
		st_loop_free(t.loop);
		return 1;
	}
	uint16_t rows = 24, cols = 80, r, c;
	if (st_term_size(1, &r, &c) == 0 && r && c)
		rows = r, cols = c;
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGWINCH);
	sigprocmask(SIG_BLOCK, &set, NULL);
	t.sigfd = signalfd(-1, &set, SFD_CLOEXEC | SFD_NONBLOCK);
	if (t.sigfd >= 0)
		st_loop_add_fd(t.loop, t.sigfd, ST_EV_READ, at_signal, &t);
	if (st_term_raw(0) < 0) {
		fprintf(stderr, "sting attach: %s\n", st_errmsg());
		st_envelope_destroy(w);
		st_client_close(t.cl);
		st_loop_free(t.loop);
		return 1;
	}
	/* The session may assign another principal ("human:x#2"). */
	char me[256];
	snprintf(me, sizeof me, "%.*s", (int)w->body.welcome.principal.n, w->body.welcome.principal.p);
	if (me[0])
		t.self = me;
	/* The session's own classifier state arrives in session.state right
	 * after the join; until then classify with this process's PATH. */
	char *wcwd = dupstr(w->body.welcome.cwd);
	t.env = st_host_env_new();
	st_host_env_update(t.env, wcwd, getenv("PATH") ? getenv("PATH") : "", NULL, 0, NULL, 0);
	t.track.session = dupstr(w->body.welcome.session);
	t.track.model = st_xstrndup("", 0);
	t.track.cwd = wcwd;
	t.ed = st_editor_new(NULL, at_route, &t);
	t.out = st_out_new(t.loop, 1);
	t.scr = (screen){.loop = t.loop, .out = t.out, .rows = rows, .cols = cols, .ed = t.ed, .prompt = at_prompt,
			 .pud = &t, .row_ok = true};
	t.view = (view){.scr = &t.scr, .track = &t.track, .self = t.self, .fg_agent = DEFAULT_AGENT};
	trk_segments(&t.track, &t.scr.status);
	scr_begin(&t.scr);
	st_buf names = {0};
	for (size_t i = 0; i < w->body.welcome.n_members; i++)
		st_buf_printf(&names, "%s%.*s", i ? ", " : "", (int)w->body.welcome.members[i].principal.n,
			      w->body.welcome.members[i].principal.p);
	scr_linef(&t.scr, SGR_DIM, "attached to %.*s (%.*s) as %s; members: %s", (int)w->body.welcome.session.n,
		  w->body.welcome.session.p, (int)w->body.welcome.cwd.n, w->body.welcome.cwd.p, t.self,
		  names.p ? names.p : "");
	st_buf_free(&names);
	st_envelope_destroy(w);
	scr_redraw(&t.scr);
	scr_settle(&t.scr);
	st_out_flush(t.out);
	st_loop_add_fd(t.loop, 0, ST_EV_READ, at_stdin, &t);
	trim_loop = t.loop;
	trim_kick();
	while (t.code < 0)
		st_loop_run(t.loop);
	t.scr.want_ed = false;
	scr_end(&t.scr);
	scr_put(&t.scr, "\r\n");
	st_out_flush(t.out);
	st_term_restore();
	st_client_close(t.cl);
	if (t.sigfd >= 0) {
		st_loop_del_fd(t.loop, t.sigfd);
		close(t.sigfd);
	}
	st_out_free(t.out);
	st_editor_free(t.ed);
	st_keydec_free(&t.dec);
	view_free(&t.view);
	st_host_env_free(t.env);
	trk_free(&t.track);
	status_free(&t.scr.status);
	st_buf_free(&t.scr.tmp);
	st_buf_free(&t.scr.row);
	free(t.pending);
	trim_loop = NULL;
	trim_timer = 0;
	st_loop_free(t.loop);
	return t.code;
}
