/* ui.c - the inverted terminal (spec/protocol.md section 4) and its
 * session commands: `sting` / `sting shell` (local terminal + session),
 * `sting attach` (remote terminal).
 * Same behavior as worktrees/go/ui (ui.go, render.go, track.go, meta.go,
 * attach.go).
 *
 * The session itself (shell, agents, hooks, members) is src/host.c; this
 * file is its owner's terminal (host_terminal): the screen, the line
 * editor and passthrough. Every submitted line is classified
 * (spec/classify.md): valid bash runs in the persistent PTY shell with raw
 * passthrough; everything else goes to the default agent ("main"), whose
 * stream is written straight to the terminal.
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
#include "sting/signals.h"
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "cmd.h"
#include "host.h"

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
	"/login [PROVIDER] [--headless] log in with any supported provider\n"
	"/providers                  list supported authentication providers\n"
	"/accounts                   list saved accounts\n"
	"/logout PROVIDER [--all|--account ID] remove saved credentials\n"
	"/usage                      show authentication usage\n"
	"/check [PROVIDER]            check available credentials\n"
	"/env                        environment, pool, store residency and memory\n"
	"/commit AGENT [NAME]        the agent's root changes become a new environment\n"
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

static void scr_frame(st_loop *l, void *ud)
{
	screen *s = ud;
	scr_settle(s); /* frame_queued stays set: settle's writes join this frame */
	s->frame_queued = false;
	st_out_flush(s->out);
	host_trim_kick();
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
		trk_row(t, env->body.changes.agent)->changes = host_applicable(&env->body.changes);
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
		long long kept = (long long)host_applicable(b);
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

/* ---- the owner's terminal (Go ui.go) ---- */

typedef struct app {
	st_loop *loop;
	host *h;
	host_terminal ht; /* what the host calls */
	tracker track;
	st_out *out;
	screen scr;
	st_editor *ed;
	st_keydec dec;
	view view;
	uint64_t esc_timer;
	bool raw;
	bool typed_pt; /* keys went to the PTY during this command */
	st_buf held;   /* keys typed after the command stopped reading */
	char **typed;  /* lines typed during a stream, run after it */
	size_t ntyped;
} app;

static void app_key(void *ud, const st_key *k);

static void drain_typed(app *a)
{
	while (a->ntyped && !host_streaming(a->h) && !host_running(a->h) && !host_done(a->h)) {
		char *t = a->typed[0];
		memmove(a->typed, a->typed + 1, (a->ntyped - 1) * sizeof *a->typed);
		a->ntyped--;
		host_submit_text(a->h, t, host_principal(a->h));
		free(t);
	}
}

static void after_submit(app *a)
{
	if (!host_running(a->h) && !host_done(a->h))
		scr_redraw(&a->scr);
}

static void app_resize(app *a);

/* ---- host_terminal ---- */

static void t_passthrough(void *ud, bool on)
{
	app *a = ud;
	scr_passthrough(&a->scr, on);
	/* Keys typed after the command stopped reading belong to the line
	 * editor, as with bash's own typeahead; t_shell_done decodes them. */
	if (!on && a->typed_pt) {
		a->typed_pt = false;
		st_shell_take_typeahead(host_shell(a->h), &a->held);
	}
}

static void t_pty(void *ud, const char *p, size_t n)
{
	app *a = ud;
	scr_raw(&a->scr, p, n);
}

static void t_render(void *ud, const st_envelope *env)
{
	app *a = ud;
	bool changed = trk_observe(&a->track, env);
	if (env->kind == ST_KIND_ROUTE) {
		/* Local routes precede their queued bus copy; a pending
		 * session.state must not leave the member's cwd stale. */
		const st_shell_state *st = st_shell_last_state(host_shell(a->h));
		if (st && st->cwd && (!a->track.cwd || strcmp(a->track.cwd, st->cwd))) {
			trk_set_str(&a->track.cwd, S(st->cwd));
			changed = true;
		}
	}
	if (changed) {
		status_line l = {0};
		trk_segments(&a->track, &l);
		scr_set_status(&a->scr, &l);
	}
	view_render(&a->view, env);
}

static void t_after_event(void *ud)
{
	app *a = ud;
	if (!host_running(a->h) && !host_done(a->h))
		a->scr.want_ed = true;
}

static void t_overflow(void *ud)
{
	app *a = ud;
	a->scr.want_ed = true;
}

static void t_shell_done(void *ud, bool idle)
{
	app *a = ud;
	if (idle) {
		drain_typed(a);
		after_submit(a);
	}
	if (a->held.n && !host_done(a->h))
		st_keydec_feed(&a->dec, a->held.p, a->held.n, app_key, a);
	st_buf_reset(&a->held);
}

static void t_stream_ended(void *ud)
{
	app *a = ud;
	scr_line_start(&a->scr);
	drain_typed(a);
	after_submit(a);
}

static void t_redraw(void *ud)
{
	after_submit(ud);
}

static void t_help(void *ud)
{
	app *a = ud;
	scr_block(&a->scr, help_text, "");
}

static char *t_take_editor_text(void *ud)
{
	app *a = ud;
	size_t n = 0;
	const char *t = st_editor_buffer(a->ed, &n);
	while (n && (*t == ' ' || *t == '\t' || *t == '\n'))
		t++, n--;
	while (n && (t[n - 1] == ' ' || t[n - 1] == '\t' || t[n - 1] == '\n'))
		n--;
	if (!n)
		return NULL;
	char *task = st_xstrndup(t, n);
	st_editor_history_add(a->ed, task, n);
	st_editor_load(a->ed, "", 0);
	return task;
}

static void t_diff_requested(void *ud, const char *op)
{
	app *a = ud;
	view_add_diff(&a->view, op);
}

static void t_resize(void *ud)
{
	app *a = ud;
	if (a->out) /* not before the screen is up */
		app_resize(a);
}

/* ---- terminal input ---- */

static const char *app_indicator(app *a, const char *text, size_t n, const char **style)
{
	if (host_streaming(a->h)) {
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
	if (st_classify(ar, text, n, "", host_classify_env(a->h), &r) == 0) {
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
	const st_shell_state *st = st_shell_last_state(host_shell(a->h));
	char p[PATH_MAX + 16];
	snprintf(p, sizeof p, "%s %s ", base_name(st ? st->cwd : host_dir(a->h)), ind);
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
	if (st_classify(ar, text, n, "", host_classify_env(a->h), &r) == 0)
		snprintf(route, sizeof route, "%s", r.route);
	st_arena_free(ar);
	return route;
}

static void submit_local(app *a, const char *text, const char *force)
{
	screen *s = &a->scr;
	size_t tn = strlen(text);
	if (host_streaming(a->h)) {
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
		host_meta_line(a->h, text, &m, host_principal(a->h), op);
		meta_free(&m);
		after_submit(a);
		return;
	}
	st_arena *ar = st_arena_new(4096);
	st_route r;
	if (st_classify(ar, text, tn, force, host_classify_env(a->h), &r) < 0) {
		scr_submitted(s);
		host_error(a->h, "classify", st_errmsg());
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
	host_pub_routed(a->h, host_principal(a->h), NULL, text, &r);
	host_dispatch(a->h, &r, text, host_principal(a->h), false);
	st_arena_free(ar);
	after_submit(a);
}

static void app_key(void *ud, const st_key *k)
{
	app *a = ud;
	if (host_done(a->h))
		return;
	if (host_running(a->h)) {
		/* A command started while keys were being decoded: forward them. */
		char b[8];
		size_t n = 0;
		if (k->type == ST_KEY_PASTE) {
			st_shell_write(host_shell(a->h), k->text, k->n);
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
			st_shell_write(host_shell(a->h), k->text, k->n);
			a->typed_pt = true;
			return;
		}
		if (n) {
			st_shell_write(host_shell(a->h), b, n);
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
		host_fire_slot(a->h, slot, trig);
		return;
	}
	if (k->type == ST_KEY_CTRL && k->rune == 'c' && host_streaming(a->h)) {
		host_cancel_agent(a->h, DEFAULT_AGENT);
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
		if (!host_streaming(a->h)) {
			scr_submitted(s);
			host_quit(a->h, 0);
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
		host_quit(a->h, 0);
		return;
	}
	if (host_running(a->h)) {
		/* Passthrough: every byte goes to the PTY unchanged. */
		if (a->dec.n) {
			st_shell_write(host_shell(a->h), a->dec.buf, a->dec.n);
			a->dec.n = 0;
		}
		st_shell_write(host_shell(a->h), buf, (size_t)r);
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
	st_shell_resize(host_shell(a->h), r, c);
	scr_resize(&a->scr, r, c);
	if (!host_running(a->h))
		scr_redraw(&a->scr);
}

/* ---- run ---- */

static void app_output_error(void *ud, int error)
{
	app *a = ud;
	fprintf(stderr, "sting: terminal output: %s\n", strerror(error));
	host_quit(a->h, 1);
}

static int app_setup(app *a, const st_config *loaded, const host_opts *opts)
{
	host_opts o = *opts;
	if (!isatty(0) || !isatty(1)) {
		st_seterr("ui: stdin and stdout must be a terminal (use `sting serve` for a headless session)");
		return -1;
	}
	uint16_t rows = 24, cols = 80, r, c;
	if (st_term_size(1, &r, &c) == 0 && r && c)
		rows = r, cols = c;
	o.rows = rows;
	o.cols = cols;
	/* Raw mode first: keys typed while a slow rc file runs stay unechoed in
	 * the tty until the editor reads them. The PTY gets the modes saved
	 * before the switch (shell.c). */
	if (st_term_raw(0) < 0)
		return -1;
	a->raw = true;
	a->ht = (host_terminal){.ud = a,
				.passthrough = t_passthrough,
				.pty = t_pty,
				.render = t_render,
				.after_event = t_after_event,
				.overflow = t_overflow,
				.shell_done = t_shell_done,
				.stream_ended = t_stream_ended,
				.redraw = t_redraw,
				.help = t_help,
				.take_editor_text = t_take_editor_text,
				.diff_requested = t_diff_requested,
				.resize = t_resize};
	o.term = &a->ht;
	a->h = host_new(a->loop);
	if (host_start(a->h, loaded, &o) < 0)
		return -1;
	const st_shell_state *st = st_shell_last_state(host_shell(a->h));
	const char *cwd = st && st->cwd ? st->cwd : host_dir(a->h);
	a->track.session = st_xstrndup(host_session(a->h), strlen(host_session(a->h)));
	a->track.model = st_xstrndup(host_model(a->h), strlen(host_model(a->h)));
	a->track.cwd = st_xstrndup(cwd, strlen(cwd));

	char *hist = st_history_default_path();
	a->ed = st_editor_new(hist, app_route, a);
	free(hist);
	a->out = st_out_new(a->loop, 1);
	st_out_on_error(a->out, app_output_error, a);
	a->scr = (screen){.loop = a->loop, .out = a->out, .rows = rows, .cols = cols, .ed = a->ed,
			  .prompt = app_prompt, .pud = a, .row_ok = true};
	a->view = (view){.scr = &a->scr, .track = &a->track, .self = host_principal(a->h), .fg_agent = DEFAULT_AGENT};
	st_loop_add_fd(a->loop, 0, ST_EV_READ, on_stdin, a);
	size_t n;
	const char *banner = host_startup(a->h, &n);
	if (n)
		scr_raw(&a->scr, banner, n);
	/* Configuration problems above the first prompt (spec/config.md
	 * "Diagnostics"): errors red, warnings yellow. */
	const st_config *conf = host_config(a->h);
	for (size_t i = 0; i < conf->n_diags; i++) {
		const st_config_diag *d = &conf->diags[i];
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
	host_ready(a->h);
	return 0;
}

static void app_teardown(app *a, bool failed)
{
	if (a->raw)
		st_loop_del_fd(a->loop, 0);
	if (a->esc_timer)
		st_loop_cancel_timer(a->loop, a->esc_timer);
	a->esc_timer = 0;
	if (a->out) {
		a->scr.want_ed = false;
		scr_end(&a->scr);
		scr_put(&a->scr, "\r\n");
		st_out_flush(a->out);
	}
	if (a->raw)
		st_term_restore();
	if (a->h)
		host_free(a->h, failed);
	a->h = NULL;
	st_out_free(a->out);
	st_editor_free(a->ed);
	st_keydec_free(&a->dec);
	view_free(&a->view);
	trk_free(&a->track);
	status_free(&a->scr.status);
	st_buf_free(&a->scr.tmp);
	st_buf_free(&a->scr.row);
	st_buf_free(&a->held);
	for (size_t i = 0; i < a->ntyped; i++)
		free(a->typed[i]);
	free(a->typed);
}

/* Runs a terminal session with the loaded configuration (freed here) plus
 * the session's flags (the command-line layer). Its exit status, or -1
 * with st_err when it could not start (everything undone, including the
 * signal mask, so the caller may exec bash instead: spec/shell.md rule 6). */
static int app_run(const host_opts *o, st_config *loaded)
{
	st_config_set_current(loaded);
	app a;
	memset(&a, 0, sizeof a);
	a.loop = st_loop_new();
	int code;
	if (app_setup(&a, loaded, o) < 0) {
		char msg[600];
		snprintf(msg, sizeof msg, "%s", st_errmsg());
		app_teardown(&a, true);
		st_loop_free(a.loop);
		st_seterr("%s", msg);
		code = -1;
	} else {
		while (!host_done(a.h))
			st_loop_run(a.loop);
		code = host_exit(a.h);
		app_teardown(&a, false);
		host_trim_stop();
		/* Let the killed shell/agents be reaped before the loop goes. */
		st_loop_free(a.loop);
	}
	st_config_set_current(NULL);
	st_config_free(loaded);
	return code;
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
		fprintf(stderr, "sting: --model: model \"%s\" is not provider/<id>\n", t->model);
		return 2;
	}
	host_opts o = {.session = t->session, .model = t->model, .no_sandbox = t->no_sandbox,
		      .no_net = t->no_net, .rcfile = t->rcfile};
	if (t->login)
		o.startup = t->noprofile ? ST_STARTUP_LOGIN_NOPROFILE : ST_STARTUP_LOGIN;
	else if (t->norc)
		o.startup = ST_STARTUP_NORC;
	st_config *c = host_load_config(t->globals, false);
	return c ? app_run(&o, c) : 2;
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
	st_signals *signals;
} attach;

static void at_finish(attach *t, int code)
{
	if (t->code < 0)
		t->code = code;
	st_loop_stop(t->loop);
}

static void at_output_error(void *ud, int error)
{
	attach *t = ud;
	fprintf(stderr, "sting attach: terminal output: %s\n", strerror(error));
	at_finish(t, 1);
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
	int sig, result;
	while ((result = st_signals_next(t->signals, &sig)) == 1) {
		uint16_t r, c;
		if (sig == SIGWINCH && st_term_size(1, &r, &c) == 0) {
			scr_resize(&t->scr, r, c);
			scr_redraw(&t->scr);
		}
	}
	if (result < 0) {
		t->code = 1;
		st_loop_stop(l);
	}
}

/* "default" if live, else the only live session. */
char *ui_find_session(const char *name)
{
	if (name && *name)
		return st_session_socket_path(name);
	char *p = st_session_socket_path("default");
	if (host_live(p))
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
		if (host_live(full.p)) {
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
	char *path = ui_find_session(argc == 2 ? argv[1] : NULL);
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
	snprintf(pr, sizeof pr, "human:%s", host_user_name(user, sizeof user));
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
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGWINCH);
	t.signals = st_signals_new(&set);
	t.sigfd = t.signals ? st_signals_fd(t.signals) : -1;
	if (!t.signals || st_loop_add_fd(t.loop, t.sigfd, ST_EV_READ, at_signal, &t) < 0) {
		fprintf(stderr, "sting attach: %s\n", st_errmsg());
		st_envelope_destroy(w);
		st_client_close(t.cl);
		st_signals_close(t.signals, true);
		st_loop_free(t.loop);
		return 1;
	}
	uint16_t rows = 24, cols = 80, r, c;
	if (st_term_size(1, &r, &c) == 0 && r && c)
		rows = r, cols = c;
	if (st_term_raw(0) < 0) {
		fprintf(stderr, "sting attach: %s\n", st_errmsg());
		st_loop_del_fd(t.loop, t.sigfd);
		st_signals_close(t.signals, true);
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
	st_out_on_error(t.out, at_output_error, &t);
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
	if (st_loop_add_fd(t.loop, 0, ST_EV_READ, at_stdin, &t) < 0) {
		fprintf(stderr, "sting attach: %s\n", st_errmsg());
		t.code = 1;
	} else {
		host_trim_start(t.loop);
	}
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
		st_signals_close(t.signals, true);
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
	host_trim_stop();
	st_loop_free(t.loop);
	return t.code;
}
