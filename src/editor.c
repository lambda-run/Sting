/* editor.c - Sting's line editor (include/sting/term.h, spec/protocol.md
 * section 4 "Edit mode", spec/classify.md "Continuation"). Same keys and
 * history format as worktrees/go/term/editor.go and history.go.
 *
 * The buffer is UTF-8 with a byte cursor that always sits on a code point
 * boundary. Rendering redraws the whole edit area from its first row with
 * one row-clear per row; it never clears to the end of the screen, so the
 * status line below the scroll region survives.
 */
#include "sting/term.h"
#include "sting/config.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CONT_PROMPT "> "

struct st_editor {
	st_buf buf;
	size_t cur;
	char *prompt, *style; /* prompt text and its SGR style */
	st_ed_route_fn route;
	void *ud;

	char **hist; /* oldest first */
	size_t nhist, hist_max; /* hist_max: history.size */
	size_t hpos; /* == nhist: editing the new line */
	st_buf saved;
	char *hist_path;

	char *ring[ST_KILL_RING];
	size_t nring, ring_top;
	bool last_kill, last_yank;
	bool chain; /* the previous key was a kill: append to the ring top */
	size_t yank_start, yank_end, yank_idx;

	bool searching, search_failed;
	st_buf query;
	size_t match; /* history index; nhist = none */
	st_buf search_saved;
	size_t search_saved_cur;

	st_buf submitted;
	const char *force;
	int slot;

	bool attached; /* an area is on screen */
	int area_rows, cursor_row;
	uint16_t cols;  /* width of the last render */
	size_t *row_starts, nrow_starts, row_starts_cap; /* render scratch: offsets of row starts in b */
	bool final;     /* buffer holds the just-submitted text until commit/render/key */
};

/* ---- history ---- */

char *st_history_default_path(void)
{
	st_buf b = {0};
	const char *x = getenv("XDG_STATE_HOME");
	if (x && *x == '/') {
		st_buf_printf(&b, "%s/sting/history", x);
	} else {
		const char *home = getenv("HOME");
		st_buf_printf(&b, "%s/.local/state/sting/history", home ? home : "");
	}
	return b.p;
}

static void escape_into(st_buf *b, const char *s, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		if (s[i] == '\\')
			st_buf_put(b, "\\\\", 2);
		else if (s[i] == '\n')
			st_buf_put(b, "\\n", 2);
		else
			st_buf_putc(b, s[i]);
	}
}

static char *unescape(const char *s, size_t n)
{
	char *out = st_xmalloc(n + 1);
	size_t k = 0;
	for (size_t i = 0; i < n; i++) {
		if (s[i] == '\\' && i + 1 < n && (s[i + 1] == 'n' || s[i + 1] == '\\')) {
			out[k++] = s[i + 1] == 'n' ? '\n' : '\\';
			i++;
		} else {
			out[k++] = s[i];
		}
	}
	out[k] = '\0';
	return out;
}

static void hist_push(st_editor *e, char *s)
{
	if (!e->hist_max) {
		free(s);
		return;
	}
	if (e->nhist == e->hist_max) {
		free(e->hist[0]);
		memmove(e->hist, e->hist + 1, (e->nhist - 1) * sizeof *e->hist);
		e->nhist--;
	}
	e->hist[e->nhist++] = s;
}

static void mkdir_parents(const char *path)
{
	char *p = st_xstrndup(path, strlen(path));
	for (char *s = p + 1; *s; s++) {
		if (*s != '/')
			continue;
		*s = '\0';
		mkdir(p, 0700);
		*s = '/';
	}
	free(p);
}

static void hist_rewrite(st_editor *e)
{
	st_buf b = {0}, tmp = {0};
	for (size_t i = 0; i < e->nhist; i++) {
		escape_into(&b, e->hist[i], strlen(e->hist[i]));
		st_buf_putc(&b, '\n');
	}
	st_buf_printf(&tmp, "%s.tmp%d", e->hist_path, (int)getpid());
	int fd = open(tmp.p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd >= 0) {
		ssize_t w = b.n ? write(fd, b.p, b.n) : 0;
		close(fd);
		if (w == (ssize_t)b.n)
			rename(tmp.p, e->hist_path);
		else
			unlink(tmp.p);
	}
	st_buf_free(&b);
	st_buf_free(&tmp);
}

static void hist_load(st_editor *e)
{
	FILE *f = fopen(e->hist_path, "rb");
	if (!f)
		return;
	char *line = NULL;
	size_t cap = 0, lines = 0;
	ssize_t r;
	while ((r = getline(&line, &cap, f)) > 0) {
		size_t n = (size_t)r;
		if (line[n - 1] == '\n')
			n--;
		lines++;
		if (n)
			hist_push(e, unescape(line, n));
	}
	free(line);
	fclose(f);
	if (lines > 2 * e->hist_max)
		hist_rewrite(e); /* keep the file bounded */
}

static bool all_space(const char *s, size_t n)
{
	for (size_t i = 0; i < n; i++)
		if (s[i] != ' ' && s[i] != '\t' && s[i] != '\n')
			return false;
	return true;
}

void st_editor_history_add(st_editor *e, const char *text, size_t n)
{
	if (!e->hist_max || !n || all_space(text, n) || text[0] == ' ')
		return;
	if (e->nhist && strlen(e->hist[e->nhist - 1]) == n && !memcmp(e->hist[e->nhist - 1], text, n))
		return;
	hist_push(e, st_xstrndup(text, n));
	if (!e->hist_path)
		return;
	mkdir_parents(e->hist_path);
	int fd = open(e->hist_path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
	if (fd < 0)
		return;
	st_buf b = {0};
	escape_into(&b, text, n);
	st_buf_putc(&b, '\n');
	ssize_t w = write(fd, b.p, b.n);
	(void)w;
	close(fd);
	st_buf_free(&b);
}

size_t st_editor_history_len(const st_editor *e)
{
	return e->nhist;
}

const char *st_editor_history_at(const st_editor *e, size_t i)
{
	return i < e->nhist ? e->hist[i] : NULL;
}

/* ---- lifecycle ---- */

st_editor *st_editor_new(const char *history_path, st_ed_route_fn route, void *ud)
{
	st_editor *e = st_xcalloc(1, sizeof *e);
	e->route = route;
	e->ud = ud;
	/* history.size (spec/config.md): 0 keeps no history at all */
	e->hist_max = (size_t)st_config_current()->history.size;
	e->hist = st_xcalloc(e->hist_max ? e->hist_max : 1, sizeof *e->hist);
	e->prompt = st_xstrndup("$ ", 2);
	e->style = st_xstrndup("", 0);
	e->force = "";
	st_buf_put(&e->buf, "", 0);
	if (history_path && e->hist_max) {
		e->hist_path = st_xstrndup(history_path, strlen(history_path));
		hist_load(e);
	}
	e->hpos = e->nhist;
	return e;
}

void st_editor_free(st_editor *e)
{
	if (!e)
		return;
	for (size_t i = 0; i < e->nhist; i++)
		free(e->hist[i]);
	free(e->hist);
	for (size_t i = 0; i < e->nring; i++)
		free(e->ring[i]);
	st_buf_free(&e->buf);
	st_buf_free(&e->saved);
	st_buf_free(&e->query);
	st_buf_free(&e->search_saved);
	st_buf_free(&e->submitted);
	free(e->prompt);
	free(e->style);
	free(e->hist_path);
	free(e->row_starts);
	free(e);
}

void st_editor_set_prompt(st_editor *e, const char *style, const char *text)
{
	if (strcmp(e->prompt, text)) {
		char *prompt = st_xstrndup(text, strlen(text));
		free(e->prompt);
		e->prompt = prompt;
	}
	if (strcmp(e->style, style)) {
		char *new_style = st_xstrndup(style, strlen(style));
		free(e->style);
		e->style = new_style;
	}
}

const char *st_editor_buffer(const st_editor *e, size_t *n)
{
	if (n)
		*n = e->buf.n;
	return e->buf.p;
}

void st_editor_load(st_editor *e, const char *text, size_t n)
{
	e->searching = false;
	e->final = false;
	st_buf_reset(&e->buf);
	st_buf_put(&e->buf, text, n);
	e->cur = n;
}

/* ---- buffer primitives ---- */

static void set_text(st_editor *e, const char *s, size_t n)
{
	st_buf_reset(&e->buf);
	st_buf_put(&e->buf, s, n);
	e->cur = n;
}

static void insert(st_editor *e, const char *s, size_t n)
{
	st_buf_grow(&e->buf, n);
	memmove(e->buf.p + e->cur + n, e->buf.p + e->cur, e->buf.n - e->cur + 1);
	memcpy(e->buf.p + e->cur, s, n);
	e->buf.n += n;
	e->cur += n;
}

static void delete_range(st_editor *e, size_t a, size_t b)
{
	memmove(e->buf.p + a, e->buf.p + b, e->buf.n - b + 1);
	e->buf.n -= b - a;
	if (e->cur >= b)
		e->cur -= b - a;
	else if (e->cur > a)
		e->cur = a;
}

static size_t next_cp(const st_editor *e, size_t i)
{
	if (i >= e->buf.n)
		return e->buf.n;
	i++;
	while (i < e->buf.n && ((unsigned char)e->buf.p[i] & 0xc0) == 0x80)
		i++;
	return i;
}

static size_t prev_cp(const st_editor *e, size_t i)
{
	if (i == 0)
		return 0;
	i--;
	while (i > 0 && ((unsigned char)e->buf.p[i] & 0xc0) == 0x80)
		i--;
	return i;
}

static bool is_word(const st_editor *e, size_t i)
{
	unsigned char c = (unsigned char)e->buf.p[i];
	return c >= 0x80 || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static size_t word_fwd(const st_editor *e, size_t i)
{
	while (i < e->buf.n && !is_word(e, i))
		i = next_cp(e, i);
	while (i < e->buf.n && is_word(e, i))
		i = next_cp(e, i);
	return i;
}

static size_t word_back(const st_editor *e, size_t i)
{
	while (i > 0 && !is_word(e, prev_cp(e, i)))
		i = prev_cp(e, i);
	while (i > 0 && is_word(e, prev_cp(e, i)))
		i = prev_cp(e, i);
	return i;
}

static size_t line_start(const st_editor *e, size_t i)
{
	while (i > 0 && e->buf.p[i - 1] != '\n')
		i--;
	return i;
}

static size_t line_end(const st_editor *e, size_t i)
{
	while (i < e->buf.n && e->buf.p[i] != '\n')
		i++;
	return i;
}

/* ---- kill ring ---- */

static void kill_text(st_editor *e, size_t a, size_t b, bool backward)
{
	if (a >= b)
		return;
	size_t n = b - a;
	if (e->chain && e->nring) {
		char *top = e->ring[e->ring_top];
		size_t tn = strlen(top);
		char *m = st_xmalloc(tn + n + 1);
		if (backward) {
			memcpy(m, e->buf.p + a, n);
			memcpy(m + n, top, tn);
		} else {
			memcpy(m, top, tn);
			memcpy(m + tn, e->buf.p + a, n);
		}
		m[tn + n] = '\0';
		free(top);
		e->ring[e->ring_top] = m;
	} else {
		if (e->nring < ST_KILL_RING) {
			e->ring_top = e->nring++;
		} else {
			e->ring_top = (e->ring_top + 1) % ST_KILL_RING;
			free(e->ring[e->ring_top]);
		}
		e->ring[e->ring_top] = st_xstrndup(e->buf.p + a, n);
	}
	delete_range(e, a, b);
}

static void yank(st_editor *e, size_t idx)
{
	const char *s = e->ring[(e->ring_top + e->nring - idx % e->nring) % e->nring];
	e->yank_start = e->cur;
	insert(e, s, strlen(s));
	e->yank_end = e->cur;
	e->yank_idx = idx;
}

/* ---- routing ---- */

static const char *route_of(const st_editor *e)
{
	if (!e->route)
		return "shell";
	return e->route(e->ud, e->buf.p, e->buf.n);
}

/* ---- history navigation ---- */

static void hist_go(st_editor *e, size_t pos)
{
	if (e->hpos == e->nhist) {
		st_buf_reset(&e->saved);
		st_buf_put(&e->saved, e->buf.p, e->buf.n);
	}
	e->hpos = pos;
	if (pos == e->nhist)
		set_text(e, e->saved.p ? e->saved.p : "", e->saved.n);
	else
		set_text(e, e->hist[pos], strlen(e->hist[pos]));
}

/* Move the cursor one line up/down keeping the column (in code points). */
static bool move_line(st_editor *e, int dir)
{
	size_t ls = line_start(e, e->cur);
	size_t col = 0;
	for (size_t i = ls; i < e->cur; i = next_cp(e, i))
		col++;
	size_t target;
	if (dir < 0) {
		if (ls == 0)
			return false;
		target = line_start(e, ls - 1);
	} else {
		size_t le = line_end(e, e->cur);
		if (le >= e->buf.n)
			return false;
		target = le + 1;
	}
	size_t te = line_end(e, target);
	while (col-- && target < te)
		target = next_cp(e, target);
	e->cur = target;
	return true;
}

/* ---- search ---- */

/* Search entries older than index `from` for the query. skip: text of the
 * current match, so repeated Ctrl-R never shows the same line twice. */
static void search_find(st_editor *e, size_t from, const char *skip)
{
	e->search_failed = false;
	if (!e->query.n) {
		e->match = e->nhist;
		return;
	}
	for (size_t i = from; i-- > 0;) {
		if (strstr(e->hist[i], e->query.p) && !(skip && !strcmp(e->hist[i], skip))) {
			e->match = i;
			return;
		}
	}
	e->search_failed = true;
}

static void search_start(st_editor *e)
{
	e->searching = true;
	e->search_failed = false;
	st_buf_reset(&e->query);
	st_buf_put(&e->query, "", 0);
	st_buf_reset(&e->search_saved);
	st_buf_put(&e->search_saved, e->buf.p, e->buf.n);
	e->search_saved_cur = e->cur;
	e->match = e->nhist;
}

static void search_accept(st_editor *e)
{
	e->searching = false;
	if (e->match < e->nhist) {
		set_text(e, e->hist[e->match], strlen(e->hist[e->match]));
		e->hpos = e->nhist;
	}
}

static void search_cancel(st_editor *e)
{
	e->searching = false;
	set_text(e, e->search_saved.p, e->search_saved.n);
	e->cur = e->search_saved_cur;
}

/* ---- keys ---- */

/* The submitted text stays in the buffer (final) so st_editor_commit can
 * leave it on screen with the normal prompt; any render or key clears it. */
static st_ed_result submit(st_editor *e, const char *force)
{
	st_buf_reset(&e->submitted);
	st_buf_put(&e->submitted, e->buf.p, e->buf.n);
	e->force = force;
	st_editor_history_add(e, e->buf.p, e->buf.n);
	e->cur = e->buf.n;
	e->final = true;
	e->hpos = e->nhist;
	st_buf_reset(&e->saved);
	return ST_ED_SUBMIT;
}

static void clear_final(st_editor *e)
{
	if (e->final) {
		e->final = false;
		set_text(e, "", 0);
	}
}

static void insert_paste(st_editor *e, const char *s, size_t n)
{
	/* Terminals send newlines in pastes as CR; keep them as LF. */
	st_buf t = {0};
	for (size_t i = 0; i < n; i++) {
		if (s[i] == '\r') {
			st_buf_putc(&t, '\n');
			if (i + 1 < n && s[i + 1] == '\n')
				i++;
		} else {
			st_buf_putc(&t, s[i]);
		}
	}
	if (t.n)
		insert(e, t.p, t.n);
	st_buf_free(&t);
}

static st_ed_result search_key(st_editor *e, const st_key *k, bool *handled)
{
	*handled = true;
	if (k->type == ST_KEY_RUNE && !k->alt) {
		char u[4];
		st_buf_put(&e->query, u, st_utf8_encode(k->rune, u));
		search_find(e, e->match < e->nhist ? e->match + 1 : e->nhist, NULL);
		return ST_ED_NONE;
	}
	if (k->type == ST_KEY_BACKSPACE && !k->alt) {
		if (e->query.n) {
			size_t i = e->query.n - 1;
			while (i > 0 && ((unsigned char)e->query.p[i] & 0xc0) == 0x80)
				i--;
			e->query.n = i;
			e->query.p[i] = '\0';
		}
		search_find(e, e->nhist, NULL);
		return ST_ED_NONE;
	}
	if (k->type == ST_KEY_CTRL && k->rune == 'r') {
		if (e->match < e->nhist)
			search_find(e, e->match, e->hist[e->match]);
		else
			search_find(e, e->nhist, NULL);
		return ST_ED_NONE;
	}
	if (k->type == ST_KEY_CTRL && k->rune == 'g') {
		search_cancel(e);
		return ST_ED_NONE;
	}
	if (k->type == ST_KEY_CTRL && k->rune == 'c') {
		e->searching = false;
		set_text(e, "", 0);
		return ST_ED_CANCEL;
	}
	/* Anything else accepts the match and is then handled normally. */
	search_accept(e);
	*handled = false;
	return ST_ED_NONE;
}

st_ed_result st_editor_key(st_editor *e, const st_key *k)
{
	clear_final(e);
	if (e->searching) {
		bool handled;
		st_ed_result r = search_key(e, k, &handled);
		if (handled)
			return r;
	}
	bool was_yank = e->last_yank;
	e->chain = e->last_kill;
	e->last_kill = false;
	e->last_yank = false;
	int slot = st_key_slot(k);
	if (slot) {
		e->slot = slot;
		return ST_ED_HOTKEY;
	}
	switch (k->type) {
	case ST_KEY_RUNE:
		if (!k->alt) {
			char u[4];
			insert(e, u, st_utf8_encode(k->rune, u));
			return ST_ED_NONE;
		}
		switch (k->rune) {
		case 'b':
			e->cur = word_back(e, e->cur);
			return ST_ED_NONE;
		case 'f':
			e->cur = word_fwd(e, e->cur);
			return ST_ED_NONE;
		case 'd':
			kill_text(e, e->cur, word_fwd(e, e->cur), false);
			e->last_kill = true;
			return ST_ED_NONE;
		case 'y':
			if (!was_yank || !e->nring)
				return ST_ED_IGNORED;
			delete_range(e, e->yank_start, e->yank_end);
			e->cur = e->yank_start;
			yank(e, (e->yank_idx + 1) % e->nring);
			e->last_yank = true;
			return ST_ED_NONE;
		}
		return ST_ED_IGNORED;
	case ST_KEY_ENTER:
		if (k->alt)
			return submit(e, "llm");
		if (!strcmp(route_of(e), "more")) {
			e->cur = e->buf.n;
			insert(e, "\n", 1);
			return ST_ED_NONE;
		}
		return submit(e, "");
	case ST_KEY_BACKSPACE:
		if (k->alt) {
			kill_text(e, word_back(e, e->cur), e->cur, true);
			e->last_kill = true;
			return ST_ED_NONE;
		}
		if (!e->cur)
			return ST_ED_IGNORED;
		delete_range(e, prev_cp(e, e->cur), e->cur);
		return ST_ED_NONE;
	case ST_KEY_DELETE:
		if (e->cur >= e->buf.n)
			return ST_ED_IGNORED;
		delete_range(e, e->cur, next_cp(e, e->cur));
		return ST_ED_NONE;
	case ST_KEY_LEFT:
		if (k->alt || k->ctrl)
			e->cur = word_back(e, e->cur);
		else
			e->cur = prev_cp(e, e->cur);
		return ST_ED_NONE;
	case ST_KEY_RIGHT:
		if (k->alt || k->ctrl)
			e->cur = word_fwd(e, e->cur);
		else
			e->cur = next_cp(e, e->cur);
		return ST_ED_NONE;
	case ST_KEY_HOME:
		e->cur = line_start(e, e->cur);
		return ST_ED_NONE;
	case ST_KEY_END:
		e->cur = line_end(e, e->cur);
		return ST_ED_NONE;
	case ST_KEY_UP:
		if (move_line(e, -1))
			return ST_ED_NONE;
		if (e->hpos == 0)
			return ST_ED_IGNORED;
		hist_go(e, e->hpos - 1);
		return ST_ED_NONE;
	case ST_KEY_DOWN:
		if (move_line(e, 1))
			return ST_ED_NONE;
		if (e->hpos >= e->nhist)
			return ST_ED_IGNORED;
		hist_go(e, e->hpos + 1);
		return ST_ED_NONE;
	case ST_KEY_PASTE:
		insert_paste(e, k->text, k->n);
		return ST_ED_NONE;
	case ST_KEY_CTRL:
		switch (k->rune) {
		case 'a':
			e->cur = line_start(e, e->cur);
			return ST_ED_NONE;
		case 'e':
			e->cur = line_end(e, e->cur);
			return ST_ED_NONE;
		case 'b':
			e->cur = prev_cp(e, e->cur);
			return ST_ED_NONE;
		case 'f':
			e->cur = next_cp(e, e->cur);
			return ST_ED_NONE;
		case 'p': {
			st_key up = {.type = ST_KEY_UP};
			return st_editor_key(e, &up);
		}
		case 'n': {
			st_key down = {.type = ST_KEY_DOWN};
			return st_editor_key(e, &down);
		}
		case 'k': {
			size_t end = line_end(e, e->cur);
			if (end == e->cur && end < e->buf.n)
				end++; /* at a line end: kill the newline (joins lines) */
			kill_text(e, e->cur, end, false);
			e->last_kill = true;
			return ST_ED_NONE;
		}
		case 'u':
			kill_text(e, line_start(e, e->cur), e->cur, true);
			e->last_kill = true;
			return ST_ED_NONE;
		case 'w': {
			size_t i = e->cur;
			while (i > 0 && (e->buf.p[i - 1] == ' ' || e->buf.p[i - 1] == '\t' || e->buf.p[i - 1] == '\n'))
				i--;
			while (i > 0 && e->buf.p[i - 1] != ' ' && e->buf.p[i - 1] != '\t' && e->buf.p[i - 1] != '\n')
				i--;
			kill_text(e, i, e->cur, true);
			e->last_kill = true;
			return ST_ED_NONE;
		}
		case 'y':
			if (!e->nring)
				return ST_ED_IGNORED;
			yank(e, 0);
			e->last_yank = true;
			return ST_ED_NONE;
		case 'h':
			if (!e->cur)
				return ST_ED_IGNORED;
			delete_range(e, prev_cp(e, e->cur), e->cur);
			return ST_ED_NONE;
		case 'l':
			return ST_ED_CLEAR;
		case 'r':
			search_start(e);
			return ST_ED_NONE;
		case 'c':
			set_text(e, "", 0);
			e->hpos = e->nhist;
			return ST_ED_CANCEL;
		case 'd':
			if (!e->buf.n)
				return ST_ED_EOF;
			if (e->cur >= e->buf.n)
				return ST_ED_IGNORED;
			delete_range(e, e->cur, next_cp(e, e->cur));
			return ST_ED_NONE;
		}
		return ST_ED_IGNORED;
	default:
		return ST_ED_IGNORED;
	}
}

const char *st_editor_text(const st_editor *e, size_t *n)
{
	if (n)
		*n = e->submitted.n;
	return e->submitted.p ? e->submitted.p : "";
}

const char *st_editor_force(const st_editor *e)
{
	return e->force;
}

int st_editor_slot(const st_editor *e)
{
	return e->slot;
}

/* ---- rendering ---- */

/* Rows are broken explicitly and the last column is never written, so the
 * terminal never wraps on its own and the row count is exact even where
 * its character widths differ from ours. The cursor is placed by
 * reprinting its row up to the cursor, so the terminal computes the
 * column itself (Go term.Editor.Render). */
struct layout {
	st_editor *e;
	st_buf *out;
	int cols, row, col;
	uint32_t prev;
	const char *style; /* re-emitted after an implicit row break */
	int crow;          /* cursor row, -1 until placed */
	size_t cur_off;    /* offset in out where the cursor's row prefix ends */
	bool at_cursor;
};

static void lay_row_start(struct layout *L)
{
	st_editor *e = L->e;
	if (e->nrow_starts == e->row_starts_cap) {
		e->row_starts_cap = e->row_starts_cap ? e->row_starts_cap * 2 : 8;
		e->row_starts = st_xrealloc(e->row_starts, e->row_starts_cap * sizeof *e->row_starts);
	}
	e->row_starts[e->nrow_starts++] = L->out->n;
}

static void lay_newrow(struct layout *L)
{
	st_buf_puts(L->out, "\033[K\r\n");
	L->row++;
	L->col = 0;
	L->prev = 0;
	lay_row_start(L);
}

static void lay_put(struct layout *L, uint32_t r)
{
	int w = st_width(L->prev, r);
	if (L->col > 0 && L->col + st_reserve(L->prev, r) > L->cols - 1) {
		lay_newrow(L);
		st_buf_puts(L->out, L->style);
	}
	if (L->at_cursor) {
		L->crow = L->row;
		L->cur_off = L->out->n;
		L->at_cursor = false;
	}
	if (r < 0x20 || r == 0x7f) {
		st_buf_putc(L->out, '^');
		st_buf_putc(L->out, (char)(r ^ 0x40));
	} else {
		char u[4];
		st_buf_put(L->out, u, st_utf8_encode(r, u));
	}
	L->col += w;
	L->prev = r;
}

/* Lay out s (UTF-8). Control characters show as ^X. cursor: byte offset
 * within s whose position is recorded (SIZE_MAX = none). */
static void lay_text(struct layout *L, const char *s, size_t n, size_t cursor, bool hard_newlines)
{
	const unsigned char *p = (const unsigned char *)s;
	for (size_t i = 0; i < n;) {
		L->at_cursor = i == cursor;
		if (p[i] == '\n' && hard_newlines) {
			if (L->at_cursor) {
				L->crow = L->row;
				L->cur_off = L->out->n;
				L->at_cursor = false;
			}
			lay_newrow(L);
			L->style = "\033[2m";
			st_buf_puts(L->out, L->style);
			for (const char *c = CONT_PROMPT; *c; c++)
				lay_put(L, (unsigned char)*c);
			st_buf_puts(L->out, "\033[0m");
			L->style = "";
			i++;
			continue;
		}
		uint32_t r;
		size_t m = st_utf8_decode(p + i, n - i, &r);
		if (!m)
			m = n - i, r = 0xfffd;
		lay_put(L, r);
		i += m;
	}
	L->at_cursor = false;
}

static void cursor_up(st_buf *b, int n)
{
	if (n > 0)
		st_buf_printf(b, "\033[%dA", n);
}

static void render_area(st_editor *e, st_buf *b, uint16_t cols);

void st_editor_render(st_editor *e, st_buf *b, uint16_t cols)
{
	clear_final(e);
	render_area(e, b, cols);
}

static void render_area(st_editor *e, st_buf *b, uint16_t cols)
{
	e->cols = cols;
	int c = cols < 2 ? 80 : cols;
	cursor_up(b, e->cursor_row);
	st_buf_putc(b, '\r');
	e->nrow_starts = 0;
	struct layout L = {.e = e, .out = b, .cols = c, .style = "", .crow = -1};
	lay_row_start(&L);
	if (e->searching) {
		st_buf p = {0};
		st_buf_printf(&p, "(%sreverse-i-search)`%s': ", e->search_failed ? "failed " : "",
			      e->query.p ? e->query.p : "");
		lay_text(&L, p.p, p.n, SIZE_MAX, false);
		st_buf_free(&p);
		const char *m = e->match < e->nhist ? e->hist[e->match] : "";
		size_t mn = strlen(m);
		const char *at = e->query.n ? strstr(m, e->query.p) : NULL;
		lay_text(&L, m, mn, at ? (size_t)(at - m) : mn, true);
	} else {
		L.style = e->style;
		st_buf_puts(b, L.style);
		lay_text(&L, e->prompt, strlen(e->prompt), SIZE_MAX, false);
		if (*L.style)
			st_buf_puts(b, "\033[0m");
		L.style = "";
		lay_text(&L, e->buf.p ? e->buf.p : "", e->buf.n, e->cur, true);
	}
	if (L.crow < 0) {
		L.crow = L.row;
		L.cur_off = b->n;
	}
	st_buf_puts(b, "\033[K");
	/* Clear rows left over from a taller previous render. */
	for (int i = L.row + 1; i < e->area_rows; i++)
		st_buf_puts(b, "\r\n\033[K");
	int end = L.row > e->area_rows - 1 ? L.row : e->area_rows - 1;
	cursor_up(b, end - L.crow);
	st_buf_putc(b, '\r');
	size_t start = e->row_starts[L.crow], len = L.cur_off - start;
	st_buf_grow(b, len);
	st_buf_put(b, b->p + start, len);
	st_buf_puts(b, "\033[0m");
	e->attached = true;
	e->area_rows = L.row + 1;
	e->cursor_row = L.crow;
}

void st_editor_erase(st_editor *e, st_buf *b)
{
	if (!e->attached)
		return;
	cursor_up(b, e->cursor_row);
	st_buf_puts(b, "\r\033[K");
	for (int i = 1; i < e->area_rows; i++)
		st_buf_puts(b, "\r\n\033[K");
	cursor_up(b, e->area_rows - 1);
	e->attached = false;
	e->area_rows = 0;
	e->cursor_row = 0;
}

void st_editor_detach(st_editor *e)
{
	e->attached = false;
	e->area_rows = 0;
	e->cursor_row = 0;
}

void st_editor_commit(st_editor *e, st_buf *b)
{
	if (!e->attached) {
		clear_final(e);
		return;
	}
	if (e->final)
		render_area(e, b, e->cols); /* the record: normal prompt + text */
	clear_final(e);
	int down = e->area_rows - 1 - e->cursor_row;
	if (down > 0)
		st_buf_printf(b, "\033[%dB", down);
	st_buf_puts(b, "\r\n");
	st_editor_detach(e);
}
