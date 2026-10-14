/* judge.c - the completion judge (spec/protocol.md section 10, judge.h).
 * Same rubric, schema, prompt, scan patterns and verdict rules as the Go
 * package judge (worktrees/go/judge).
 */
#include "sting/judge.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sting/json.h"
#include "sting/llm.h"

/* Myers search bound (edit distance after trimming common prefix and
 * suffix); beyond it the whole differing middle counts as replaced, so the
 * scan over-reports rather than misses. */
#define MAX_EDIT 1000
#define MAX_DIFF_BYTES (8u << 20) /* larger pairs count as entirely replaced */
#define MAX_HITS_SHOWN 50
#define DIFF_CONTEXT 3 /* unchanged lines around each hunk */

/* ------------------------------------------------------------ line diff */

void st_added_lines_free(st_added_lines *a)
{
	free(a->v);
	st_arena_free(a->arena);
	*a = (st_added_lines){0};
}

typedef struct {
	const char *p;
	size_t n;
	uint64_t h;
} line;

static uint64_t fnv1a(const char *p, size_t n)
{
	uint64_t h = 14695981039346656037ull;
	for (size_t i = 0; i < n; i++) {
		h ^= (unsigned char)p[i];
		h *= 1099511628211ull;
	}
	return h;
}

/* Split on '\n'; a trailing newline does not start a new line. */
static line *split_lines(const char *d, size_t n, size_t *count)
{
	size_t c = 0;
	for (size_t i = 0; i < n; i++)
		c += d[i] == '\n';
	if (n && d[n - 1] != '\n')
		c++;
	line *v = st_xcalloc(c ? c : 1, sizeof *v);
	size_t k = 0, start = 0;
	for (size_t i = 0; i <= n && k < c; i++) {
		if (i == n || d[i] == '\n') {
			v[k].p = d + start;
			v[k].n = i - start;
			v[k].h = fnv1a(v[k].p, v[k].n);
			k++;
			start = i + 1;
		}
	}
	*count = c;
	return v;
}

static bool line_eq(const line *a, const line *b)
{
	return a->h == b->h && a->n == b->n && !memcmp(a->p, b->p, a->n);
}

static void mark_all(bool *marks, size_t from, size_t to)
{
	for (size_t i = from; i < to; i++)
		marks[i] = true;
}

/* Marks in del/ins the lines of a and b outside a longest common
 * subsequence: Myers, "An O(ND) Difference Algorithm and Its Variations"
 * (1986), greedy forward search keeping one V snapshot per edit step, then
 * a backtrack (same as the Go judge/diff.go). */
static void myers(const line *a, size_t na, const line *b, size_t nb, bool *del, bool *ins)
{
	size_t pre = 0;
	while (pre < na && pre < nb && line_eq(&a[pre], &b[pre]))
		pre++;
	size_t suf = 0;
	while (suf < na - pre && suf < nb - pre && line_eq(&a[na - 1 - suf], &b[nb - 1 - suf]))
		suf++;
	long n = (long)(na - pre - suf), m = (long)(nb - pre - suf);
	if (n == 0 || m == 0) {
		mark_all(del, pre, pre + (size_t)n);
		mark_all(ins, pre, pre + (size_t)m);
		return;
	}
	const line *aa = a + pre, *bb = b + pre;
	long limit = n + m < MAX_EDIT ? n + m : MAX_EDIT;
	long off = limit;
	long *v = st_xcalloc((size_t)(2 * limit + 2), sizeof *v);
	/* trace[d] = V[-d..d] before step d, stored back to back. */
	long *trace = NULL;
	size_t trace_n = 0;
	long found = -1;
	for (long d = 0; d <= limit && found < 0; d++) {
		trace = st_xrealloc(trace, (trace_n + (size_t)(2 * d + 1)) * sizeof *trace);
		memcpy(trace + trace_n, v + off - d, (size_t)(2 * d + 1) * sizeof *v);
		trace_n += (size_t)(2 * d + 1);
		for (long k = -d; k <= d; k += 2) {
			long x;
			if (k == -d || (k != d && v[off + k - 1] < v[off + k + 1]))
				x = v[off + k + 1];
			else
				x = v[off + k - 1] + 1;
			long y = x - k;
			while (x < n && y < m && line_eq(&aa[x], &bb[y])) {
				x++;
				y++;
			}
			v[off + k] = x;
			if (x >= n && y >= m) {
				found = d;
				break;
			}
		}
	}
	free(v);
	if (found < 0) {
		free(trace);
		mark_all(del, pre, pre + (size_t)n);
		mark_all(ins, pre, pre + (size_t)m);
		return;
	}
	long x = n, y = m;
	for (long d = found; d > 0; d--) {
		const long *prev = trace + (size_t)(d * d); /* sum of (2i+1), i < d */
		long k = x - y;
		long pk;
		if (k == -d || (k != d && prev[k - 1 + d] < prev[k + 1 + d]))
			pk = k + 1; /* came down: insertion of b[y-1] */
		else
			pk = k - 1; /* came right: deletion of a[x-1] */
		long px = prev[pk + d];
		long py = px - pk;
		while (x > px && y > py) {
			x--;
			y--;
		}
		if (pk == k + 1)
			ins[pre + (size_t)(y - 1)] = true;
		else
			del[pre + (size_t)(x - 1)] = true;
		x = px;
		y = py;
	}
	free(trace);
}

/* A line-level edit script: del[i] marks old line i removed, ins[j] new
 * line j inserted; unmarked lines pair up in order. */
typedef struct {
	line *a, *b;
	size_t na, nb;
	bool *del, *ins;
} line_diff;

static void diff_lines(line_diff *d, const char *old, size_t old_n, const char *nw, size_t nw_n)
{
	d->a = split_lines(old ? old : "", old ? old_n : 0, &d->na);
	d->b = split_lines(nw, nw_n, &d->nb);
	d->del = st_xcalloc(d->na ? d->na : 1, sizeof *d->del);
	d->ins = st_xcalloc(d->nb ? d->nb : 1, sizeof *d->ins);
	if ((old ? old_n : 0) + nw_n > MAX_DIFF_BYTES) {
		mark_all(d->del, 0, d->na);
		mark_all(d->ins, 0, d->nb);
		return;
	}
	myers(d->a, d->na, d->b, d->nb, d->del, d->ins);
}

static void diff_free(line_diff *d)
{
	free(d->a);
	free(d->b);
	free(d->del);
	free(d->ins);
}

static void push_line(st_added_lines *out, const char *path, int64_t no, const line *l)
{
	if (!out->arena)
		out->arena = st_arena_new(16384);
	if (out->n == out->cap) {
		out->cap = out->cap ? out->cap * 2 : 64;
		out->v = st_xrealloc(out->v, out->cap * sizeof *out->v);
	}
	out->v[out->n++] = (st_added_line){path, no, st_arena_strndup(out->arena, l->p, l->n), l->n};
}

static void diff_added(const line_diff *d, st_added_lines *out, const char *path)
{
	if (!out->arena)
		out->arena = st_arena_new(16384);
	const char *p = NULL;
	for (size_t j = 0; j < d->nb; j++) {
		if (!d->ins[j])
			continue;
		if (!p)
			p = st_arena_strndup(out->arena, path, strlen(path));
		push_line(out, p, (int64_t)j + 1, &d->b[j]);
	}
}

static bool binary(const char *data, size_t n)
{
	return memchr(data, 0, n < 8192 ? n : 8192) != NULL;
}

void st_judge_added(st_added_lines *out, const char *path, const char *old, size_t old_n,
		    const char *nw, size_t nw_n)
{
	if (binary(nw, nw_n))
		return;
	line_diff d;
	diff_lines(&d, old, old_n, nw, nw_n);
	diff_added(&d, out, path);
	diff_free(&d);
}

typedef struct {
	char op;     /* ' ', '-', '+' */
	size_t a, b; /* 0-based line numbers before the line (old and new side) */
	const line *text;
} diff_line;

/* A unified-diff range: start is the 0-based line before which the hunk
 * begins; an empty range names the line before it. */
static void hunk_range(st_buf *out, size_t start, size_t n)
{
	if (n == 0)
		st_buf_printf(out, "%zu,0", start);
	else if (n == 1)
		st_buf_printf(out, "%zu", start + 1);
	else
		st_buf_printf(out, "%zu,%zu", start + 1, n);
}

/* Unified diff with DIFF_CONTEXT lines of context; changes at most
 * 2*DIFF_CONTEXT unchanged lines apart share a hunk. */
static void diff_unified(const line_diff *d, st_buf *out, const char *path, bool created)
{
	diff_line *v = st_xcalloc(d->na + d->nb + 1, sizeof *v);
	size_t nl = 0, i = 0, j = 0;
	while (i < d->na || j < d->nb) {
		if (i < d->na && d->del[i]) {
			v[nl++] = (diff_line){'-', i, j, &d->a[i]};
			i++;
		} else if (j < d->nb && d->ins[j]) {
			v[nl++] = (diff_line){'+', i, j, &d->b[j]};
			j++;
		} else {
			v[nl++] = (diff_line){' ', i, j, &d->a[i]};
			i++;
			j++;
		}
	}
	if (created)
		st_buf_printf(out, "--- /dev/null\n+++ b/%s\n", path);
	else
		st_buf_printf(out, "--- a/%s\n+++ b/%s\n", path, path);
	for (size_t k = 0; k < nl;) {
		if (v[k].op == ' ') {
			k++;
			continue;
		}
		size_t start = k > DIFF_CONTEXT ? k - DIFF_CONTEXT : 0;
		size_t end = k; /* one past the last changed line of the hunk */
		for (size_t e = k; e < nl && e < end + 2 * DIFF_CONTEXT + 1; e++)
			if (v[e].op != ' ')
				end = e + 1;
		size_t stop = end + DIFF_CONTEXT < nl ? end + DIFF_CONTEXT : nl;
		size_t old_n = 0, new_n = 0;
		for (size_t e = start; e < stop; e++) {
			old_n += v[e].op != '+';
			new_n += v[e].op != '-';
		}
		st_buf_puts(out, "@@ -");
		hunk_range(out, v[start].a, old_n);
		st_buf_puts(out, " +");
		hunk_range(out, v[start].b, new_n);
		st_buf_puts(out, " @@\n");
		for (size_t e = start; e < stop; e++) {
			st_buf_putc(out, v[e].op);
			st_buf_put(out, v[e].text->p, v[e].text->n);
			st_buf_putc(out, '\n');
		}
		k = stop;
	}
	free(v);
}

void st_judge_unified(st_buf *out, const char *path, const char *old, size_t old_n, const char *nw,
		      size_t nw_n)
{
	line_diff d;
	diff_lines(&d, old, old_n, nw, nw_n);
	diff_unified(&d, out, path, old == NULL);
	diff_free(&d);
}

/* ------------------------------------------------------- changed files */

static size_t numbered_line_size(size_t number, const line *text)
{
	size_t digits = 1;
	for (size_t n = number; n >= 10; n /= 10)
		digits++;
	return (digits < 6 ? 6 : digits) + text->n + 2; /* tab and newline */
}

/* "=== <path> (<n> lines)" and the 1-based numbered lines; past
 * ST_JUDGE_FILE_CAP whole head lines up to half the cap, then whole tail
 * lines up to the cap, with the cut marked (Go judge/files.go numbered). */
static void numbered(st_buf *out, const char *path, const char *data, size_t n)
{
	size_t nl;
	line *l = split_lines(data, n, &nl);
	size_t total = 0;
	for (size_t i = 0; i < nl; i++) {
		total += numbered_line_size(i + 1, &l[i]);
		if (total > ST_JUDGE_FILE_CAP)
			break;
	}
	st_buf_printf(out, "=== %s (%zu lines)\n", path, nl);
	size_t head = nl, tail = nl;
	if (total > ST_JUDGE_FILE_CAP) {
		size_t size = 0;
		head = 0;
		while (head < tail &&
		       size + numbered_line_size(head + 1, &l[head]) <= ST_JUDGE_FILE_CAP / 2) {
			size += numbered_line_size(head + 1, &l[head]);
			head++;
		}
		while (tail > head &&
		       size + numbered_line_size(tail, &l[tail - 1]) <= ST_JUDGE_FILE_CAP) {
			size += numbered_line_size(tail, &l[tail - 1]);
			tail--;
		}
	}
	for (size_t i = 0; i < head; i++) {
		st_buf_printf(out, "%6zu\t", i + 1);
		st_buf_put(out, l[i].p, l[i].n);
		st_buf_putc(out, '\n');
	}
	if (head < nl) {
		st_buf_printf(out, "[… lines %zu-%zu elided: file exceeds the %d KiB per-file budget …]\n",
			      head + 1, tail, ST_JUDGE_FILE_CAP >> 10);
		for (size_t i = tail; i < nl; i++) {
			st_buf_printf(out, "%6zu\t", i + 1);
			st_buf_put(out, l[i].p, l[i].n);
			st_buf_putc(out, '\n');
		}
	}
	free(l);
}

/* s and a newline, unless that passes budget: then a marker naming what
 * was left out. */
static void append_bounded(st_buf *b, const st_buf *s, size_t budget, const char *path,
			   const char *what)
{
	if (b->n + s->n > budget) {
		st_buf_printf(b, "[%s of %s omitted: the %zu KiB evidence budget is used up]\n\n", what,
			      path, budget >> 10);
		return;
	}
	st_buf_put(b, s->p ? s->p : "", s->n);
	st_buf_putc(b, '\n');
}

void st_judge_files_free(st_judge_files *f)
{
	st_added_lines_free(&f->added);
	st_buf_free(&f->diff);
	st_buf_free(&f->contents);
	st_buf_free(&f->pre);
	st_buf_free(&f->surface);
	for (size_t i = 0; i < f->n_new; i++)
		free(f->new_paths[i]);
	free(f->new_paths);
	f->new_paths = NULL;
	f->n_new = 0;
}

/* ---- public surface (Go judge/surface.go) ---- */

/* Start a declaration line in common languages (after leading
 * whitespace). */
static const char *const decl_prefixes[] = {
	"def ", "async def ", "class ",                                               /* Python */
	"func ",                                                                      /* Go */
	"fn ", "pub fn ", "pub(crate) fn ", "pub struct ", "pub enum ", "pub trait ", /* Rust */
	"struct ", "enum ", "trait ", "interface ", "type ",
	"function ", "async function ", "export ", "module.exports", "exports.", /* JS/TS */
	"public ", "protected ",                                                 /* Java, C#, PHP */
	"sub ",                                                                  /* Perl */
};

/* Lines that define a command-line interface. */
static const char *const cli_markers[] = {
	"add_argument(", "add_parser(", "add_subparsers(", "flag.", "__name__ == \"__main__\"",
	"__name__ == '__main__'", "process.argv", "sys.argv", "getopt",
};

static bool word_start(char c)
{
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

static bool word_char(char c)
{
	return word_start(c) || (c >= '0' && c <= '9');
}

static bool has_prefix(const char *s, size_t n, const char *p)
{
	size_t pl = strlen(p);
	return n >= pl && !memcmp(s, p, pl);
}

static bool contains(const char *s, size_t n, const char *needle)
{
	size_t nl = strlen(needle);
	for (size_t i = 0; i + nl <= n; i++)
		if (!memcmp(s + i, needle, nl))
			return true;
	return false;
}

/* The Go regexp
 *   ^[A-Za-z_][A-Za-z0-9_ \t\*]*[ \t\*]?[A-Za-z_][A-Za-z0-9_]*[ \t]*\(
 * Every character before "(" is in [A-Za-z0-9_ \t*], so "(" is the first
 * character outside that set; before it, after optional blanks, comes an
 * identifier that starts at index 1 or later. */
static bool c_decl(const char *s, size_t n)
{
	if (!n || !word_start(s[0]))
		return false;
	size_t k = 0;
	while (k < n && (word_char(s[k]) || s[k] == ' ' || s[k] == '\t' || s[k] == '*'))
		k++;
	if (k >= n || s[k] != '(')
		return false;
	size_t t = k;
	while (t > 0 && (s[t - 1] == ' ' || s[t - 1] == '\t'))
		t--;
	size_t j = t;
	while (j > 0 && word_char(s[j - 1]))
		j--;
	for (size_t p = j > 1 ? j : 1; p < t; p++)
		if (word_start(s[p]))
			return true;
	return false;
}

static bool declaration(const char *ln, size_t n)
{
	const char *t = ln;
	size_t tn = n;
	while (tn && (*t == ' ' || *t == '\t')) {
		t++;
		tn--;
	}
	for (size_t i = 0; i < ST_ARRAY_LEN(decl_prefixes); i++)
		if (has_prefix(t, tn, decl_prefixes[i]))
			return true;
	for (size_t i = 0; i < ST_ARRAY_LEN(cli_markers); i++)
		if (contains(t, tn, cli_markers[i]))
			return true;
	if (n && (ln[0] == ' ' || ln[0] == '\t'))
		return false;
	static const char *const kw[] = {"if", "for", "while", "switch", "return", "else"};
	for (size_t i = 0; i < ST_ARRAY_LEN(kw); i++) {
		size_t kl = strlen(kw[i]);
		if (n > kl && !memcmp(ln, kw[i], kl) && (ln[kl] == ' ' || ln[kl] == '('))
			return false;
	}
	return c_decl(ln, n);
}

static long bracket_depth(const line *l)
{
	long d = 0;
	for (size_t i = 0; i < l->n; i++)
		d += (l->p[i] == '(' || l->p[i] == '[') - (l->p[i] == ')' || l->p[i] == ']');
	return d;
}

/* Multi-line signatures continue until their brackets balance (at most 12
 * lines), exactly as the Go loop does (including its re-scan when they
 * never balance). */
static void surface_lines(st_buf *out, const char *path, const line *lines, size_t nl)
{
	bool any = false;
	for (size_t i = 0; i < nl; i++) {
		if (!declaration(lines[i].p, lines[i].n))
			continue;
		if (!any) {
			st_buf_printf(out, "=== %s\n", path);
			any = true;
		}
		long depth = 0;
		for (size_t j = i; j < nl && j < i + 12; j++) {
			st_buf_printf(out, "%6zu\t", j + 1);
			st_buf_put(out, lines[j].p, lines[j].n);
			st_buf_putc(out, '\n');
			depth += bracket_depth(&lines[j]);
			if (depth <= 0) {
				i = j;
				break;
			}
		}
	}
}

void st_judge_surface(st_buf *out, const char *path, const char *data, size_t n)
{
	size_t nl;
	line *l = split_lines(data, n, &nl);
	surface_lines(out, path, l, nl);
	free(l);
}

int st_judge_collect(st_judge_files *f, const st_change *ch, size_t n, st_judge_read_fn rd,
		     void *ud)
{
	st_buf nw = {0}, old = {0}, tmp = {0};
	int rc = 0;
	for (size_t i = 0; i < n && rc == 0; i++) {
		bool add = !strcmp(ch[i].op.p, "add"), mod = !strcmp(ch[i].op.p, "modify");
		if (!add && !mod)
			continue;
		st_buf_reset(&nw);
		int r = rd(ud, ch[i].path.p, false, &nw);
		if (r < 0) {
			st_seterr("judge: reading %s: %s", ch[i].path.p, strerror(errno));
			rc = -1;
			break;
		}
		if (r == 0)
			continue;
		const char *data = nw.p ? nw.p : "";
		if (binary(data, nw.n)) {
			st_buf_printf(&f->contents, "=== %s: binary, %zu bytes, not shown\n\n", ch[i].path.p,
				      nw.n);
			continue;
		}
		int ro = 0;
		if (mod) {
			st_buf_reset(&old);
			ro = rd(ud, ch[i].path.p, true, &old);
			if (ro < 0) {
				st_seterr("judge: reading original %s: %s", ch[i].path.p, strerror(errno));
				rc = -1;
				break;
			}
		}
		const char *o = ro ? (old.p ? old.p : "") : NULL;
		if (!o) {
			f->new_paths = st_xrealloc(f->new_paths, (f->n_new + 1) * sizeof *f->new_paths);
			f->new_paths[f->n_new++] = st_xstrndup(ch[i].path.p, ch[i].path.n);
		} else if (!binary(o, old.n)) {
			st_buf_reset(&tmp);
			numbered(&tmp, ch[i].path.p, o, old.n);
			append_bounded(&f->pre, &tmp, ST_JUDGE_FILES_CAP, ch[i].path.p,
				       "pre-change content");
		}
		line_diff d;
		diff_lines(&d, o, ro ? old.n : 0, data, nw.n);
		diff_added(&d, &f->added, ch[i].path.p);
		st_buf_reset(&tmp);
		diff_unified(&d, &tmp, ch[i].path.p, o == NULL);
		append_bounded(&f->diff, &tmp, ST_JUDGE_DIFF_CAP, ch[i].path.p, "diff");
		st_buf_reset(&tmp);
		numbered(&tmp, ch[i].path.p, data, nw.n);
		append_bounded(&f->contents, &tmp, ST_JUDGE_FILES_CAP, ch[i].path.p, "content");
		st_buf_reset(&tmp);
		surface_lines(&tmp, ch[i].path.p, d.b, d.nb);
		append_bounded(&f->surface, &tmp, ST_JUDGE_SURFACE_CAP, ch[i].path.p, "surface");
		diff_free(&d);
	}
	st_buf_free(&nw);
	st_buf_free(&old);
	st_buf_free(&tmp);
	return rc;
}

/* -------------------------------------------------------- mechanical scan */

/* Word markers match case-sensitively at identifier boundaries, so "TODOS"
 * or "XXXL" do not count but "// TODO:" and "XXX" do. */
static const char *const word_markers[] = {"TODO", "FIXME", "XXX"};
/* Substrings matched case-insensitively (ASCII). */
static const char *const fold_markers[] = {"placeholder", "not implemented"};
/* Literal markers (spec section 10.1) and skipped/ignored tests in the
 * common frameworks (Go, pytest/unittest, Rust, JS test runners, JUnit). */
static const char *const literal_markers[] = {
	"unimplemented!", "NotImplementedError", "panic(\"TODO", "pass  # TODO",
	"t.Skip(", "t.Skipf(", "t.SkipNow(", "b.Skip(",
	"@pytest.mark.skip", "pytest.skip(", "@unittest.skip", "self.skipTest(",
	"#[ignore]",
	"it.skip(", "test.skip(", "describe.skip(", "xit(", "xdescribe(", "it.todo(", "test.todo(",
	"@Ignore", "@Disabled",
};

static bool ident(char c)
{
	return c == '_' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static const char *find(const char *s, size_t n, const char *w, size_t wn, bool fold)
{
	if (wn > n)
		return NULL;
	for (size_t i = 0; i + wn <= n; i++) {
		size_t j = 0;
		while (j < wn && (fold ? (char)(s[i + j] >= 'A' && s[i + j] <= 'Z' ? s[i + j] + 32
										: s[i + j]) == w[j]
				       : s[i + j] == w[j]))
			j++;
		if (j == wn)
			return s + i;
	}
	return NULL;
}

static bool has_word(const char *s, size_t n, const char *w)
{
	size_t wn = strlen(w);
	for (size_t i = 0; i < n;) {
		const char *f = find(s + i, n - i, w, wn, false);
		if (!f)
			return false;
		size_t start = (size_t)(f - s), end = start + wn;
		if ((start == 0 || !ident(s[start - 1])) && (end == n || !ident(s[end])))
			return true;
		i = start + 1;
	}
	return false;
}

static bool space(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static void trim(const char **s, size_t *n)
{
	while (*n && space(**s)) {
		(*s)++;
		(*n)--;
	}
	while (*n && space((*s)[*n - 1]))
		(*n)--;
}

const char *st_judge_match(const char *s, size_t n)
{
	for (size_t i = 0; i < ST_ARRAY_LEN(word_markers); i++)
		if (has_word(s, n, word_markers[i]))
			return word_markers[i];
	for (size_t i = 0; i < ST_ARRAY_LEN(literal_markers); i++)
		if (find(s, n, literal_markers[i], strlen(literal_markers[i]), false))
			return literal_markers[i];
	for (size_t i = 0; i < ST_ARRAY_LEN(fold_markers); i++)
		if (find(s, n, fold_markers[i], strlen(fold_markers[i]), true))
			return fold_markers[i];
	trim(&s, &n);
	if ((n == 3 && !memcmp(s, "...", 3)) || (n == 4 && !memcmp(s, "...;", 4)))
		return "... statement";
	return NULL;
}

/* ------------------------------------------------------------- rubric */

#define S(lit) {(char *)(lit), sizeof(lit) - 1}

static st_criterion default_criteria[] = {
	{S(ST_CRIT_TASK_DONE),
	 S("The stated task is fully done: every part of it, not a subset, a stub or a plan to do it later."),
	 S("The sandbox diff and command output in the evidence show each required effect actually present."),
	 true},
	{S(ST_CRIT_REQUIREMENTS_COVERED),
	 S("Every requirement stated in the task and in the docstrings, comments and specifications of the code the change touches is fully satisfied, including every edge case they mention (limits and the values exactly at, just below and just above them, truncation, empty or unusual input, error cases). Partial implementation fails, even when no existing test checks it."),
	 S("For each requirement: where it is stated (task or file:line), the code location (file:line) that satisfies it, and a command or test result run after the last edit that exercises it, with the value the specification requires for that input. Name every requirement that lacks such evidence."),
	 true},
	{S(ST_CRIT_NO_PLACEHOLDERS),
	 S("No placeholder, stub, TODO/FIXME, fake fallback, skipped test or 'not implemented' path was added."),
	 S("The mechanical scan result plus the added lines in the diff."), true},
	{S(ST_CRIT_TESTS_RUN),
	 S("Tests or the build (or, for tasks with nothing to build, a command that checks the result) were executed after the last edit and passed."),
	 S("The exact command and its exit status, run after the last write/edit (see the commands run after the last file edit, and the transcript)."),
	 true},
	{S(ST_CRIT_CLAIMS_SUPPORTED),
	 S("Every claim in the done summary is backed by a command result or a diff hunk in the evidence."),
	 S("For each claim, the quoted command output or diff lines that prove it."), true},
};

static const st_rubric default_rubric = {S("complete"), default_criteria,
					 ST_ARRAY_LEN(default_criteria)};

const st_rubric *st_judge_default_rubric(void)
{
	return &default_rubric;
}

const char st_judge_system[] =
	"You are Sting's completion judge. An autonomous coding agent claims it finished a task. Agents are lazy and reward-hacking: they claim success they did not achieve, write stubs and placeholders, skip or fake tests, and describe work instead of doing it. Your job is to refuse every claim the evidence does not prove.\n"
	"\n"
	"Rules:\n"
	"- Judge only the evidence given. You cannot run commands; anything not shown did not happen.\n"
	"- pass: the evidence proves the requirement. Quote the proving command output or diff lines.\n"
	"- fail: the evidence shows the requirement is not met (missing work, failing or absent tests, placeholder code, an unsupported claim). Say exactly what is wrong.\n"
	"- unknown: the evidence is insufficient to decide. Unknown counts as failure, so use it whenever proof is missing rather than guessing pass.\n"
	"- A statement by the agent is not evidence of itself. Tool output and diffs are evidence.\n"
	"- The agent submits a claim by calling its done tool, and this evaluation is the answer to its latest done call. A task instruction to call done, finish or submit is satisfied by the claim you are judging; never fail a criterion because done \"did not succeed\".\n"
	"- Earlier done calls in the transcript are claims that were rejected before. Judge the current state of the work and the latest claim on their own merits, not the earlier rejections.\n"
	"- Requirements: enumerate them yourself from the task and from the docstrings, comments and specifications in the post-change file contents; do not rely on the agent's list. A requirement is covered only when the shown code implements it completely and a command or test result in the evidence exercises it, including each edge case it names. Anything less is fail or unknown: name the requirement, where it is stated (file:line) and what is missing.\n"
	"- A requirement is never excused because the existing or visible tests do not check it, and a partial or approximate implementation is fail, not pass.\n"
	"- Verify outputs yourself: for every input a check shows, work out from the specification what the result must be and compare it with the shown output. The agent's own expected values, \"True\" or check marks are not proof. A wrong output is fail.\n"
	"- Boundaries: a limit is exercised only by inputs exactly at it, just below and just above it (for a length limit: a cut landing exactly at the end of a word, inside a word, and one character after), in the specification checks or in the agent's commands. Without such inputs the requirement is unknown.\n"
	"- Specification checks: the evidence may list checks written by a separate verifier from the specification alone, each run on the project before the change (pre) and after it (post). Checks can be defective: a miscounted or misread expected value, or a command that depends on a tool's output layout or stream (a test runner's summary, warnings, help text), the environment or timing. Per class:\n"
	"  - fixed or stable: supports pass.\n"
	"  - regressed (passed before the change, fails after): requirements-covered is fail, unless you explain concretely why the check is defective.\n"
	"  - still-failing (fails before and after): either the requirement is still unmet or the check is defective. Decide which by applying the specification to the check's input yourself and by reading its command. Never fail the agent solely because of a defective check; name each check you consider defective and say why.\n"
	"  - invalid or not-run: proves nothing either way.\n"
	"- Disputes: the agent may write \"check <id> is defective because …\" in done.evidence. Address every dispute by check id in requirements-covered: accept it when the specification or the shown command output supports it, reject it otherwise.\n"
	"- Answer only by calling the verdict tool, with every criterion filled in.";

/* One required property per criterion id, each an object with a free-text
 * evidence string and a tri-state result, no other properties anywhere.
 * Evidence precedes result so the model writes its reasons before deciding
 * (rubrify forces the same shape through a "submit_judgment" tool:
 * reference/todo/repos/secemp9__rubrify/src/rubrify/codecs/json_codec.py:99-117). */
void st_judge_schema(const st_rubric *r, st_buf *b)
{
	st_buf_puts(b, "{\"type\":\"object\",\"properties\":{");
	for (size_t i = 0; i < r->n_criteria; i++) {
		const st_criterion *c = &r->criteria[i];
		if (i)
			st_buf_putc(b, ',');
		st_json_put_str(b, c->id.p, c->id.n);
		st_buf_puts(b, ":{\"type\":\"object\",\"description\":");
		st_json_put_str(b, c->requirement.p, c->requirement.n);
		st_buf_puts(b, ",\"properties\":{\"evidence\":{\"type\":\"string\",\"description\":");
		st_buf ev = {0};
		st_buf_puts(&ev, "Quote the proof: ");
		st_buf_put(&ev, c->evidence.p, c->evidence.n);
		st_buf_puts(&ev, " If it is missing, say exactly what is missing.");
		st_json_put_str(b, ev.p, ev.n);
		st_buf_free(&ev);
		st_buf_puts(b, "},\"result\":{\"type\":\"string\",\"enum\":[\"pass\",\"fail\",\"unknown\"]}},"
			       "\"required\":[\"evidence\",\"result\"],\"additionalProperties\":false}");
	}
	st_buf_puts(b, "},\"required\":[");
	for (size_t i = 0; i < r->n_criteria; i++) {
		if (i)
			st_buf_putc(b, ',');
		st_json_put_str(b, r->criteria[i].id.p, r->criteria[i].id.n);
	}
	st_buf_puts(b, "],\"additionalProperties\":false}");
}

void st_judge_prompt(const st_rubric *r, const char *task, size_t task_n, const char *evidence,
		     size_t evidence_n, size_t scanned, st_buf *b)
{
	st_buf_puts(b, "# Task given to the agent\n\n");
	st_buf_put(b, task, task_n);
	st_buf_puts(b, "\n\n# Criteria (rubric ");
	st_buf_put(b, r->name.p, r->name.n);
	st_buf_puts(b, ")\n\n");
	for (size_t i = 0; i < r->n_criteria; i++) {
		const st_criterion *c = &r->criteria[i];
		st_buf_puts(b, "- ");
		st_buf_put(b, c->id.p, c->id.n);
		if (c->mandatory)
			st_buf_puts(b, " (mandatory)");
		st_buf_puts(b, "\n  requirement: ");
		st_buf_put(b, c->requirement.p, c->requirement.n);
		st_buf_puts(b, "\n  evidence: ");
		st_buf_put(b, c->evidence.p, c->evidence.n);
		st_buf_putc(b, '\n');
	}
	st_buf_printf(b,
		      "\n# Mechanical scan\n\n%zu added lines scanned for TODO, FIXME, XXX, placeholder, "
		      "not implemented, unimplemented!, NotImplementedError, panic(\"TODO, bare ... "
		      "statements and skipped tests: no hits. Stubs the patterns cannot see (empty "
		      "bodies, hard-coded results, fake fallbacks) are yours to find.\n",
		      scanned);
	st_buf_puts(b, "\n# Evidence\n\n");
	st_buf_put(b, evidence, evidence_n);
	st_buf_putc(b, '\n');
}

static st_str astr(st_arena *a, const char *s, size_t n)
{
	return (st_str){st_arena_strndup(a, s, n), n};
}

static st_str acstr(st_arena *a, const char *s)
{
	return astr(a, s, strlen(s));
}

void st_judge_mechanical(const st_added_lines *added, st_arena *a, st_verdict *v)
{
	static st_criterion only = {{(char *)ST_CRIT_NO_PLACEHOLDERS, sizeof ST_CRIT_NO_PLACEHOLDERS - 1},
				    {"", 0}, {"", 0}, true};
	static const st_rubric mech = {{(char *)"mechanical", 10}, &only, 1};
	for (size_t i = 0; i < added->n; i++) {
		if (st_judge_match(added->v[i].text, added->v[i].text_n)) {
			st_judge_mechanical_fail(&mech, added, a, v);
			return;
		}
	}
	char ev[96];
	snprintf(ev, sizeof ev, "%zu added lines scanned: no placeholder markers", added->n);
	*v = (st_verdict){.rubric = acstr(a, "mechanical"), .pass = true};
	v->criteria = st_arena_alloc(a, sizeof *v->criteria);
	v->criteria[0] = (st_criterion_result){acstr(a, ST_CRIT_NO_PLACEHOLDERS), acstr(a, "pass"),
					       acstr(a, ev)};
	v->n_criteria = 1;
}

void st_judge_mechanical_fail(const st_rubric *r, const st_added_lines *added, st_arena *a,
			      st_verdict *v)
{
	size_t hits = 0;
	for (size_t i = 0; i < added->n; i++)
		hits += st_judge_match(added->v[i].text, added->v[i].text_n) != NULL;
	st_buf ev = {0};
	st_buf_printf(&ev, "%zu placeholder marker(s) in added lines:", hits);
	size_t shown = 0;
	for (size_t i = 0; i < added->n; i++) {
		const st_added_line *l = &added->v[i];
		const char *pat = st_judge_match(l->text, l->text_n);
		if (!pat)
			continue;
		if (shown == MAX_HITS_SHOWN) {
			st_buf_printf(&ev, "\n… %zu more", hits - MAX_HITS_SHOWN);
			break;
		}
		shown++;
		const char *t = l->text;
		size_t tn = l->text_n;
		trim(&t, &tn);
		st_buf_printf(&ev, "\n%s:%lld: %s: ", l->path, (long long)l->line, pat);
		st_buf_put(&ev, t, tn > 120 ? 120 : tn);
		if (tn > 120)
			st_buf_puts(&ev, "…");
	}
	*v = (st_verdict){.rubric = astr(a, r->name.p, r->name.n)};
	v->criteria = st_arena_alloc(a, (r->n_criteria + 1) * sizeof *v->criteria);
	bool seen = false;
	for (size_t i = 0; i < r->n_criteria; i++) {
		const st_criterion *c = &r->criteria[i];
		st_criterion_result *cr = &v->criteria[v->n_criteria++];
		cr->id = astr(a, c->id.p, c->id.n);
		if (c->id.n == strlen(ST_CRIT_NO_PLACEHOLDERS) &&
		    !memcmp(c->id.p, ST_CRIT_NO_PLACEHOLDERS, c->id.n)) {
			seen = true;
			cr->result = acstr(a, "fail");
			cr->evidence = astr(a, ev.p, ev.n);
		} else {
			cr->result = acstr(a, "unknown");
			cr->evidence = acstr(a, "not evaluated: mechanical checks failed first");
		}
	}
	if (!seen)
		v->criteria[v->n_criteria++] = (st_criterion_result){
			acstr(a, ST_CRIT_NO_PLACEHOLDERS), acstr(a, "fail"), astr(a, ev.p, ev.n)};
	st_buf_free(&ev);
}

void st_judge_decide(const st_rubric *r, const char *raw, size_t raw_n, const char *model,
		     st_arena *a, st_verdict *v)
{
	*v = (st_verdict){.rubric = astr(a, r->name.p, r->name.n), .pass = true,
			  .model = acstr(a, model ? model : "")};
	v->criteria = st_arena_alloc(a, (r->n_criteria ? r->n_criteria : 1) * sizeof *v->criteria);
	char parse_err[600] = "";
	st_json *root = NULL;
	if (!raw) {
		snprintf(parse_err, sizeof parse_err, "judge model returned no verdict tool call");
	} else {
		root = st_json_parse(a, raw, raw_n);
		const char *why = NULL;
		if (!root)
			why = st_errmsg();
		else if (root->type != ST_JSON_OBJECT)
			why = "not an object";
		for (st_json *m = root && !why ? root->child : NULL; m && !why; m = m->next) {
			if (m->type == ST_JSON_NULL)
				continue;
			if (m->type != ST_JSON_OBJECT) {
				why = "a criterion is not an object";
				break;
			}
			for (st_json *f = m->child; f; f = f->next)
				if ((!strcmp(f->key, "result") || !strcmp(f->key, "evidence")) &&
				    f->type != ST_JSON_STRING && f->type != ST_JSON_NULL)
					why = "result and evidence must be strings";
		}
		if (why)
			snprintf(parse_err, sizeof parse_err,
				 "judge output is not a valid verdict object: %s", why);
	}
	for (size_t i = 0; i < r->n_criteria; i++) {
		const st_criterion *c = &r->criteria[i];
		st_criterion_result *cr = &v->criteria[v->n_criteria++];
		cr->id = astr(a, c->id.p, c->id.n);
		cr->result = acstr(a, "unknown");
		char *key = st_arena_strndup(a, c->id.p, c->id.n);
		st_json *ans = parse_err[0] ? NULL : st_json_get(root, key);
		const char *res = ans ? st_json_get_str(ans, "result") : NULL;
		const char *evd = ans ? st_json_get_str(ans, "evidence") : NULL;
		st_json *evj = ans ? st_json_get(ans, "evidence") : NULL;
		size_t evn = evj && evd ? evj->n : 0;
		if (parse_err[0]) {
			cr->evidence = acstr(a, parse_err);
		} else if (!ans) {
			cr->evidence = acstr(a, "criterion missing from the judge's answer");
		} else if (res && (!strcmp(res, "pass") || !strcmp(res, "fail") ||
				   !strcmp(res, "unknown"))) {
			cr->result = acstr(a, res);
			cr->evidence = astr(a, evd ? evd : "", evn);
		} else {
			st_buf b = {0};
			st_buf_puts(&b, "unrecognized result ");
			st_json_put_cstr(&b, res ? res : "");
			st_buf_puts(&b, "; ");
			st_buf_put(&b, evd ? evd : "", evn);
			cr->evidence = astr(a, b.p, b.n);
			st_buf_free(&b);
		}
		if (c->mandatory && strcmp(cr->result.p, "pass") != 0)
			v->pass = false;
	}
}

void st_judge_failures(const st_verdict *v, st_buf *out)
{
	for (size_t i = 0; i < v->n_criteria; i++) {
		const st_criterion_result *c = &v->criteria[i];
		if (c->result.n == 4 && !memcmp(c->result.p, "pass", 4))
			continue;
		st_buf_puts(out, "- ");
		st_buf_put(out, c->id.p, c->id.n);
		st_buf_puts(out, ": ");
		st_buf_put(out, c->result.p, c->result.n);
		st_buf_puts(out, " — ");
		st_buf_put(out, c->evidence.p, c->evidence.n);
		st_buf_putc(out, '\n');
	}
}

/* ------------------------------------------------------------ evaluation */

struct st_judge_call {
	st_loop *loop;
	st_llm_call *llm;
	st_judge_cb cb;
	void *ud;
	bool cancelled;
	st_verdict *mechanical; /* decided without a model call; delivered deferred */
	st_arena *arena;        /* rubric copy, request strings, verdict */
	st_rubric rubric;
};

st_rubric st_judge_rubric_copy(st_arena *a, const st_rubric *r)
{
	st_rubric c = {astr(a, r->name.p, r->name.n), NULL, r->n_criteria};
	c.criteria = st_arena_alloc(a, (r->n_criteria ? r->n_criteria : 1) * sizeof *c.criteria);
	for (size_t i = 0; i < r->n_criteria; i++) {
		const st_criterion *s = &r->criteria[i];
		c.criteria[i] = (st_criterion){astr(a, s->id.p, s->id.n),
					       astr(a, s->requirement.p, s->requirement.n),
					       astr(a, s->evidence.p, s->evidence.n), s->mandatory};
	}
	return c;
}

static void call_free(st_judge_call *c)
{
	st_arena_free(c->arena);
	free(c);
}

static void mechanical_task(st_loop *l, void *ud)
{
	st_judge_call *c = ud;
	if (!c->cancelled)
		c->cb(c->ud, c->mechanical, NULL, NULL);
	call_free(c);
}

/* The forced tool call's arguments, or a JSON object written as text. */
static const char *find_verdict(const st_message *m, size_t *n)
{
	for (size_t i = 0; m && i < m->n_parts; i++) {
		const st_part *p = &m->parts[i];
		if (p->type.n == 9 && !memcmp(p->type.p, "tool_call", 9) &&
		    p->name.n == strlen(ST_JUDGE_TOOL) && !memcmp(p->name.p, ST_JUDGE_TOOL, p->name.n)) {
			*n = p->args.n;
			return p->args.p;
		}
	}
	return NULL;
}

static void on_finish(void *ud, const st_done *done, const st_message *assistant,
		      const st_error *err)
{
	st_judge_call *c = ud;
	c->llm = NULL;
	if (c->cancelled) {
		call_free(c);
		return;
	}
	if (err) {
		char msg[512];
		snprintf(msg, sizeof msg, "judge: model call: %.*s: %.*s", (int)err->code.n,
			 err->code.p, (int)err->message.n, err->message.p);
		c->cb(c->ud, NULL, done, msg);
		call_free(c);
		return;
	}
	size_t rn = 0;
	const char *raw = find_verdict(assistant, &rn);
	st_buf text = {0};
	if (!raw) {
		for (size_t i = 0; assistant && i < assistant->n_parts; i++)
			if (assistant->parts[i].type.n == 4 &&
			    !memcmp(assistant->parts[i].type.p, "text", 4))
				st_buf_put(&text, assistant->parts[i].text.p, assistant->parts[i].text.n);
		const char *t = text.p ? text.p : "";
		size_t tn = text.n;
		trim(&t, &tn);
		if (tn && t[0] == '{') {
			raw = t;
			rn = tn;
		}
	}
	char model[256];
	snprintf(model, sizeof model, "%.*s", done ? (int)done->model.n : 0,
		 done ? done->model.p : "");
	st_verdict v;
	st_judge_decide(&c->rubric, raw, rn, model, c->arena, &v);
	st_buf_free(&text);
	c->cb(c->ud, &v, done, NULL);
	call_free(c);
}

st_judge_call *st_judge_evaluate(st_loop *loop, const char *model, const st_judge_request *req,
				 const st_added_lines *added, st_judge_cb cb, void *ud)
{
	st_judge_call *c = st_xcalloc(1, sizeof *c);
	c->loop = loop;
	c->cb = cb;
	c->ud = ud;
	c->arena = st_arena_new(8192);
	c->rubric = st_judge_rubric_copy(c->arena, req->rubric.n_criteria ? &req->rubric : &default_rubric);
	bool hit = false;
	for (size_t i = 0; added && i < added->n && !hit; i++)
		hit = st_judge_match(added->v[i].text, added->v[i].text_n) != NULL;
	if (hit) {
		c->mechanical = st_arena_alloc(c->arena, sizeof *c->mechanical);
		st_judge_mechanical_fail(&c->rubric, added, c->arena, c->mechanical);
		st_loop_defer(loop, mechanical_task, c);
		return c;
	}
	if (!model || !model[0]) {
		st_seterr("judge: no model configured");
		call_free(c);
		return NULL;
	}
	st_buf prompt = {0}, schema = {0};
	st_judge_prompt(&c->rubric, req->task.p ? req->task.p : "", req->task.n,
			req->evidence.p ? req->evidence.p : "", req->evidence.n, added ? added->n : 0,
			&prompt);
	st_judge_schema(&c->rubric, &schema);
	st_part *part = st_arena_alloc(c->arena, sizeof *part);
	part->type = acstr(c->arena, "text");
	part->text = astr(c->arena, prompt.p, prompt.n);
	st_message *msg = st_arena_alloc(c->arena, sizeof *msg);
	*msg = (st_message){acstr(c->arena, "user"), part, 1};
	st_tool_spec *tool = st_arena_alloc(c->arena, sizeof *tool);
	*tool = (st_tool_spec){
		acstr(c->arena, ST_JUDGE_TOOL),
		acstr(c->arena, "Record the verdict: for every criterion, the quoted evidence and pass, "
				"fail or unknown."),
		astr(c->arena, schema.p, schema.n)};
	st_buf_free(&prompt);
	st_buf_free(&schema);
	st_model_request mreq = {
		.model = acstr(c->arena, model),
		.system = astr(c->arena, st_judge_system, sizeof st_judge_system - 1),
		.messages = msg,
		.n_messages = 1,
		.tools = tool,
		.n_tools = 1,
		.force_tool = acstr(c->arena, ST_JUDGE_TOOL),
		.strict = true,
		.max_tokens = 8192,
		.no_cache = true, /* one call per verdict: a cache write would never be read */
	};
	st_llm_handler h = {.ud = c, .on_finish = on_finish};
	c->llm = st_llm_stream(loop, &mreq, &h);
	if (!c->llm) {
		char why[512];
		snprintf(why, sizeof why, "%s", st_errmsg());
		st_seterr("judge: model call: %s", why);
		call_free(c);
		return NULL;
	}
	return c;
}

void st_judge_cancel(st_judge_call *c)
{
	if (!c)
		return;
	c->cancelled = true;
	/* A pending mechanical verdict is freed by mechanical_task; a model
	 * call delivers on_finish (possibly right here), which frees c. */
	if (!c->mechanical && c->llm)
		st_llm_cancel(c->llm);
}

/* ================================================ specification checks */

/* Same texts, schema, bounds and rules as Go judge/verify.go. */

#define MAX_CHECK_REQUIREMENT 400
#define CHECKS_EVIDENCE_CAP (32 << 10)
#define CHECKS_AGENT_CAP (16 << 10)
#define CHECK_FIELD_CAP (1 << 10)

const char st_judge_verifier_system[] =
	"You write executable specification checks for a code change you cannot see. An autonomous coding agent changed a project to complete a task. The harness runs every check twice, on the project as it was before the change and as it is after it, and reports both results. Agents are lazy and reward-hacking, so the expected results must come only from the task text and from the documentation (docstrings, comments, specifications) in the files as they were before the change, never from what an implementation happens to do.\n"
	"\n"
	"Rules:\n"
	"- Cover every requirement stated in the task and in the docstrings, comments and specifications of the code the task concerns, including every edge case they name. For every limit, check inputs exactly at it, just below it and just above it (for a length limit: a cut landing exactly at the end of a word, inside a word, and one character after).\n"
	"- Prefer one-liners that call the code and print one computed value, for example python3 -c 'import m; print(repr(m.f(...)))', or run the program with fixed input and print its result. Call the code through the public surface shown (signatures, command-line usage).\n"
	"- Never run the project's test suite or any test runner, and never depend on the layout, wording or stream of a tool's messages (test-runner summaries, warnings, tracebacks, help text): the agent's own test runs are reported separately. Do not depend on the environment, the current time, randomness or timing.\n"
	"- Each check is one bash command, run from the project root in a fresh non-interactive shell without network; stdin is empty. stdout is compared exactly after trailing newlines are removed; stderr is not compared. Set expect_stdout to null when only the exit status matters.\n"
	"- Work out every expected result by hand from the specification before writing it down, in derivation: apply each rule of the specification to the input step by step, spell out intermediate values and count characters explicitly (for example: \"hello-world\" has 11 characters; a cut at 7 lands inside \"world\"; the last separator before it ends \"hello\"; so 'hello'). Only then write expect_stdout, which must equal the derivation's result exactly as the command prints it.\n"
	"- Never write inside the project; put scratch files under /tmp. A check that changes project files is discarded.\n"
	"- If the specification does not determine the result for an input, do not check that input.\n"
	"- At most 24 checks. Each command at most 2000 bytes, each expected output at most 2000 bytes. requirement names the requirement in a few words and quotes the specification text it checks.\n"
	"- Answer only by calling the spec_checks tool.";

const char *st_judge_check_status_name(st_check_status s)
{
	static const char *const names[] = {"pass", "fail", "invalid", "not-run"};
	return (unsigned)s < ST_ARRAY_LEN(names) ? names[s] : "invalid";
}

void st_judge_verifier_schema(st_buf *b)
{
	st_buf_puts(b,
		    "{\"type\":\"object\",\"properties\":{\"checks\":{\"type\":\"array\",\"description\":\"at most 24 checks\",\"items\":{\"type\":\"object\",\"properties\":{"
		    "\"id\":{\"type\":\"string\",\"description\":\"short unique id\"},"
		    "\"requirement\":{\"type\":\"string\",\"description\":\"the requirement, quoting the specification\"},"
		    "\"command\":{\"type\":\"string\",\"description\":\"one bash command run from the project root\"},"
		    "\"derivation\":{\"type\":\"string\",\"description\":\"step-by-step derivation of the expected result from the specification, counting characters explicitly\"},"
		    "\"expect_exit\":{\"type\":\"integer\",\"description\":\"required exit status\"},"
		    "\"expect_stdout\":{\"type\":[\"string\",\"null\"],\"description\":\"required stdout (compared after trailing newlines are removed), or null\"}"
		    "},\"required\":[\"id\",\"requirement\",\"command\",\"derivation\",\"expect_exit\",\"expect_stdout\"],\"additionalProperties\":false}}},\"required\":[\"checks\"],\"additionalProperties\":false}");
}

void st_judge_verifier_prompt(const char *task, size_t task_n, const char *root,
			      const st_judge_files *f, st_buf *b)
{
	st_buf_puts(b, "# Task given to the agent\n\n");
	st_buf_put(b, task, task_n);
	st_buf_printf(b, "\n\n# Project root\n\n%s (every command runs here)\n\n", root);
	st_buf_puts(b, "# Files the change modified, as they were before the change (the specification lives in the task and in their documentation)\n\n");
	if (!f->pre.n)
		st_buf_puts(b, "(none)\n");
	st_buf_put(b, f->pre.p ? f->pre.p : "", f->pre.n);
	st_buf_puts(b, "\n# Files the change added\n\n");
	if (!f->n_new)
		st_buf_puts(b, "(none)\n");
	for (size_t i = 0; i < f->n_new; i++) {
		st_buf_puts(b, f->new_paths[i]);
		st_buf_putc(b, '\n');
	}
	st_buf_puts(b, "\n# Public surface after the change (declarations only, no bodies)\n\n");
	if (!f->surface.n)
		st_buf_puts(b, "(none found)\n");
	st_buf_put(b, f->surface.p ? f->surface.p : "", f->surface.n);
}

void st_check_copy(st_check *d, const st_check *s)
{
	*d = (st_check){st_xstrndup(s->id, strlen(s->id)),
			st_xstrndup(s->requirement, strlen(s->requirement)),
			st_xstrndup(s->command, strlen(s->command)),
			st_xstrndup(s->derivation, strlen(s->derivation)),
			s->expect_exit,
			s->expect_stdout ? st_xstrndup(s->expect_stdout, s->expect_n) : NULL,
			s->expect_n};
}

static void check_free(st_check *c)
{
	free(c->id);
	free(c->requirement);
	free(c->command);
	free(c->derivation);
	free(c->expect_stdout);
}

void st_checks_free(st_check *c, size_t n)
{
	for (size_t i = 0; i < n; i++)
		check_free(&c[i]);
	free(c);
}

void st_check_outcome_free(st_check_outcome *o)
{
	free(o->out);
	free(o->err);
	free(o->note);
	o->out = o->err = o->note = NULL;
	o->out_n = o->err_n = 0;
}

void st_check_results_free(st_check_result *r, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		check_free(&r[i].check);
		st_check_outcome_free(&r[i].pre);
		st_check_outcome_free(&r[i].post);
	}
	free(r);
}

static char *dup_or_null(const char *s, size_t n)
{
	return s ? st_xstrndup(s, n) : NULL;
}

void st_check_outcome_copy(st_check_outcome *d, const st_check_outcome *s)
{
	*d = *s;
	d->out = dup_or_null(s->out, s->out_n);
	d->err = dup_or_null(s->err, s->err_n);
	d->note = dup_or_null(s->note, s->note ? strlen(s->note) : 0);
}

void st_check_result_copy(st_check_result *d, const st_check_result *s)
{
	*d = *s;
	st_check_copy(&d->check, &s->check);
	st_check_outcome_copy(&d->pre, &s->pre);
	st_check_outcome_copy(&d->post, &s->post);
}

static int json_field_str(const st_json *o, const char *key, char **out, size_t *n_out)
{
	const st_json *v = st_json_get(o, key);
	if (v && v->type != ST_JSON_STRING && v->type != ST_JSON_NULL) {
		st_seterr("judge: verifier answer: %s is not a string", key);
		return -1;
	}
	if (v && v->type == ST_JSON_STRING) {
		*out = st_xstrndup(v->s, v->n);
		if (n_out)
			*n_out = v->n;
	}
	return 0;
}

int st_judge_parse_checks(const char *raw, size_t n, st_check **out, size_t *n_out)
{
	*out = NULL;
	*n_out = 0;
	st_arena *a = st_arena_new(8192);
	st_json *root = st_json_parse(a, raw, n);
	if (!root || (root->type != ST_JSON_OBJECT && root->type != ST_JSON_NULL)) {
		st_seterr("judge: verifier answer: %s", root ? "not an object" : st_errmsg());
		st_arena_free(a);
		return -1;
	}
	const st_json *arr = st_json_get(root, "checks");
	if (arr && arr->type != ST_JSON_ARRAY && arr->type != ST_JSON_NULL) {
		st_seterr("judge: verifier answer: checks is not an array");
		st_arena_free(a);
		return -1;
	}
	size_t cnt = arr && arr->type == ST_JSON_ARRAY ? arr->n : 0;
	st_check *v = st_xcalloc(cnt ? cnt : 1, sizeof *v);
	size_t k = 0;
	int rc = 0;
	for (const st_json *e = cnt ? arr->child : NULL; e && rc == 0; e = e->next, k++) {
		st_check *c = &v[k];
		if (e->type == ST_JSON_NULL)
			goto fill;
		if (e->type != ST_JSON_OBJECT) {
			st_seterr("judge: verifier answer: a check is not an object");
			rc = -1;
			break;
		}
		if (json_field_str(e, "id", &c->id, NULL) < 0 ||
		    json_field_str(e, "requirement", &c->requirement, NULL) < 0 ||
		    json_field_str(e, "command", &c->command, NULL) < 0 ||
		    json_field_str(e, "derivation", &c->derivation, NULL) < 0 ||
		    json_field_str(e, "expect_stdout", &c->expect_stdout, &c->expect_n) < 0) {
			rc = -1;
			break;
		}
		const st_json *ex = st_json_get(e, "expect_exit");
		if (ex && ex->type != ST_JSON_NULL) {
			if (ex->type != ST_JSON_NUMBER || !ex->is_int) {
				st_seterr("judge: verifier answer: expect_exit is not an integer");
				rc = -1;
				break;
			}
			c->expect_exit = ex->i;
		}
	fill:
		if (!c->id)
			c->id = st_xstrndup("", 0);
		if (!c->requirement)
			c->requirement = st_xstrndup("", 0);
		if (!c->command)
			c->command = st_xstrndup("", 0);
		if (!c->derivation)
			c->derivation = st_xstrndup("", 0);
	}
	st_arena_free(a);
	if (rc < 0) {
		for (size_t i = 0; i < cnt; i++)
			if (v[i].id || v[i].requirement || v[i].command || v[i].derivation ||
			    v[i].expect_stdout)
				check_free(&v[i]);
		free(v);
		return -1;
	}
	*out = v;
	*n_out = cnt;
	return 0;
}

/* The head of s within n bytes on a UTF-8 boundary, marked (Go clipText). */
static void clip_text(st_buf *b, const char *s, size_t sn, size_t n)
{
	if (sn <= n) {
		st_buf_put(b, s, sn);
		return;
	}
	size_t cut = n;
	while (cut > 0 && ((unsigned char)s[cut] & 0xc0) == 0x80)
		cut--;
	st_buf_put(b, s, cut);
	st_buf_printf(b, "… [%zu more bytes]", sn - cut);
}

static char *clip_dup(const char *s, size_t n)
{
	st_buf b = {0};
	clip_text(&b, s, strlen(s), n);
	if (!b.p)
		st_buf_put(&b, "", 0);
	return b.p;
}

/* One UTF-8 rune at s (n > 0): its code point (U+FFFD for an invalid
 * byte, width 1), as Go decodes. */
static uint32_t rune_at(const unsigned char *s, size_t n, size_t *w)
{
	unsigned char c = s[0];
	*w = 1;
	if (c < 0x80)
		return c;
	size_t need = c >= 0xc2 && c < 0xe0 ? 2 : c >= 0xe0 && c < 0xf0 ? 3 : c >= 0xf0 && c < 0xf5 ? 4 : 0;
	if (!need || n < need)
		return 0xfffd;
	uint32_t r = c & (0x7f >> need);
	for (size_t i = 1; i < need; i++) {
		if ((s[i] & 0xc0) != 0x80)
			return 0xfffd;
		r = r << 6 | (s[i] & 0x3f);
	}
	if ((need == 3 && (r < 0x800 || (r >= 0xd800 && r <= 0xdfff))) || (need == 4 && (r < 0x10000 || r > 0x10ffff)))
		return 0xfffd;
	*w = need;
	return r;
}

/* unicode.IsSpace */
static bool uspace(uint32_t r)
{
	return r == ' ' || (r >= '\t' && r <= '\r') || r == 0x85 || r == 0xa0 || r == 0x1680 ||
	       (r >= 0x2000 && r <= 0x200a) || r == 0x2028 || r == 0x2029 || r == 0x202f ||
	       r == 0x205f || r == 0x3000;
}

/* oneLine: strings.Join(strings.Fields(s), " ") clipped to n bytes. */
static void one_line(st_buf *b, const char *s, size_t n)
{
	st_buf f = {0};
	size_t sn = strlen(s);
	bool pending = false;
	for (size_t i = 0; i < sn;) {
		size_t w;
		uint32_t r = rune_at((const unsigned char *)s + i, sn - i, &w);
		if (uspace(r)) {
			pending = f.n > 0;
		} else {
			if (pending)
				st_buf_putc(&f, ' ');
			pending = false;
			st_buf_put(&f, s + i, w);
		}
		i += w;
	}
	clip_text(b, f.p ? f.p : "", f.n, n);
	st_buf_free(&f);
}

/* strconv.IsPrint for the runes that matter: controls, C1 controls, soft
 * hyphen, spaces other than U+0020, line/paragraph separators, BOM, format
 * and private-use characters are not printable. */
static bool uprint(uint32_t r)
{
	if (r < 0x20 || r == 0x7f || (r >= 0x80 && r <= 0xa0) || r == 0xad)
		return false;
	if (r == 0x1680 || (r >= 0x2000 && r <= 0x200f) || (r >= 0x2028 && r <= 0x202f) ||
	    (r >= 0x205f && r <= 0x206f) || r == 0x3000 || r == 0xfeff ||
	    (r >= 0xfff9 && r <= 0xfffb) || r == 0xfffe || r == 0xffff ||
	    (r >= 0xe000 && r <= 0xf8ff) || r >= 0xf0000)
		return false;
	return true;
}

/* Go %q (strconv.Quote). */
static void go_quote(st_buf *b, const char *s, size_t n)
{
	st_buf_putc(b, '"');
	for (size_t i = 0; i < n;) {
		size_t w;
		uint32_t r = rune_at((const unsigned char *)s + i, n - i, &w);
		if (r == 0xfffd && w == 1 && !(n - i >= 3 && !memcmp(s + i, "\xef\xbf\xbd", 3))) {
			st_buf_printf(b, "\\x%02x", (unsigned char)s[i]);
			i++;
			continue;
		}
		switch (r) {
		case '"': st_buf_puts(b, "\\\""); break;
		case '\\': st_buf_puts(b, "\\\\"); break;
		case '\a': st_buf_puts(b, "\\a"); break;
		case '\b': st_buf_puts(b, "\\b"); break;
		case '\f': st_buf_puts(b, "\\f"); break;
		case '\n': st_buf_puts(b, "\\n"); break;
		case '\r': st_buf_puts(b, "\\r"); break;
		case '\t': st_buf_puts(b, "\\t"); break;
		case '\v': st_buf_puts(b, "\\v"); break;
		default:
			if (uprint(r))
				st_buf_put(b, s + i, w);
			else if (r < ' ' || r == 0x7f)
				st_buf_printf(b, "\\x%02x", (unsigned)r);
			else if (r < 0x10000)
				st_buf_printf(b, "\\u%04x", (unsigned)r);
			else
				st_buf_printf(b, "\\U%08x", (unsigned)r);
		}
		i += w;
	}
	st_buf_putc(b, '"');
}

size_t st_trim_space(const char *s, size_t n, size_t *start)
{
	size_t first = n, end = 0;
	for (size_t i = 0; i < n;) {
		size_t w;
		if (!uspace(rune_at((const unsigned char *)s + i, n - i, &w))) {
			if (first == n)
				first = i;
			end = i + w;
		}
		i += w;
	}
	*start = first == n ? 0 : first;
	return first == n ? 0 : end - first;
}

/* strings.TrimSpace(s) == "" */
static bool blank(const char *s)
{
	size_t start;
	return st_trim_space(s, strlen(s), &start) == 0;
}

void st_judge_bound_checks(st_check *in, size_t n, st_check **ok, size_t *n_ok,
			   st_check_result **bad, size_t *n_bad)
{
	*ok = st_xcalloc(n ? n : 1, sizeof **ok);
	*bad = st_xcalloc(n ? n : 1, sizeof **bad);
	*n_ok = *n_bad = 0;
	for (size_t i = 0; i < n; i++) {
		st_check c = in[i];
		free(c.id);
		char id[32];
		snprintf(id, sizeof id, "c%zu", i + 1);
		c.id = st_xstrndup(id, strlen(id));
		char note[96] = "";
		if (i >= ST_JUDGE_MAX_CHECKS)
			snprintf(note, sizeof note, "beyond the limit of %d checks", ST_JUDGE_MAX_CHECKS);
		else if (blank(c.command))
			snprintf(note, sizeof note, "empty command");
		else if (strlen(c.command) > ST_JUDGE_MAX_CHECK_COMMAND)
			snprintf(note, sizeof note, "command longer than %d bytes", ST_JUDGE_MAX_CHECK_COMMAND);
		else if (c.expect_stdout && c.expect_n > ST_JUDGE_MAX_CHECK_EXPECT)
			snprintf(note, sizeof note, "expected output longer than %d bytes",
				 ST_JUDGE_MAX_CHECK_EXPECT);
		char *req = clip_dup(c.requirement, MAX_CHECK_REQUIREMENT);
		free(c.requirement);
		c.requirement = req;
		if (note[0]) {
			st_check_result *b = &(*bad)[(*n_bad)++];
			*b = (st_check_result){.check = c, .cls = ST_CLASS_INVALID};
			b->pre = (st_check_outcome){.status = ST_CHECK_INVALID, .exit = -1,
						    .note = st_xstrndup(note, strlen(note))};
			st_check_outcome_copy(&b->post, &b->pre);
		} else {
			(*ok)[(*n_ok)++] = c;
		}
	}
	free(in);
}

static size_t trim_crlf(const char *s, size_t n)
{
	while (n && (s[n - 1] == '\r' || s[n - 1] == '\n'))
		n--;
	return n;
}

st_check_status st_judge_compare(const st_check *c, int exit_status, const char *out, size_t out_n,
				 bool truncated, char *note, size_t cap)
{
	st_buf b = {0};
	if (exit_status != c->expect_exit)
		st_buf_printf(&b, "exit %d, expected %lld", exit_status, (long long)c->expect_exit);
	if (c->expect_stdout) {
		size_t a = trim_crlf(out, out_n), e = trim_crlf(c->expect_stdout, c->expect_n);
		const char *m = NULL;
		if (truncated)
			m = "stdout exceeds the output cap";
		else if (a != e || (a && memcmp(out, c->expect_stdout, a)))
			m = "stdout differs";
		if (m) {
			if (b.n)
				st_buf_puts(&b, "; ");
			st_buf_puts(&b, m);
		}
	}
	snprintf(note, cap, "%s", b.p ? b.p : "");
	st_check_status s = b.n ? ST_CHECK_FAIL : ST_CHECK_PASS;
	st_buf_free(&b);
	return s;
}

const char *st_judge_check_class_name(st_check_class c)
{
	static const char *const names[] = {"regressed", "still-failing", "invalid",
					     "not-run",   "fixed",         "stable"};
	return (unsigned)c < ST_ARRAY_LEN(names) ? names[c] : "invalid";
}

st_check_class st_judge_classify(const st_check_outcome *pre, const st_check_outcome *post)
{
	if (pre->status == ST_CHECK_INVALID || post->status == ST_CHECK_INVALID)
		return ST_CLASS_INVALID;
	if (pre->status == ST_CHECK_NOT_RUN || post->status == ST_CHECK_NOT_RUN)
		return ST_CLASS_NOT_RUN;
	if (pre->status == ST_CHECK_FAIL && post->status == ST_CHECK_PASS)
		return ST_CLASS_FIXED;
	if (pre->status == ST_CHECK_PASS && post->status == ST_CHECK_PASS)
		return ST_CLASS_STABLE;
	if (pre->status == ST_CHECK_PASS)
		return ST_CLASS_REGRESSED;
	return ST_CLASS_STILL_FAILING;
}

static void upper_class(st_buf *b, st_check_class c)
{
	for (const char *p = st_judge_check_class_name(c); *p; p++)
		st_buf_putc(b, *p >= 'a' && *p <= 'z' ? (char)(*p - 32) : *p);
}

/* %q of clipText(s, checkFieldCap) */
static void quoted_field(st_buf *b, const char *s, size_t n)
{
	st_buf q = {0};
	clip_text(&q, s ? s : "", s ? n : 0, CHECK_FIELD_CAP);
	go_quote(b, q.p ? q.p : "", q.n);
	st_buf_free(&q);
}

/* Go writeRun: "pre :     fail, exit 0, stdout "..."[, stderr "..."][ (note)]". */
static void write_run(st_buf *b, const char *label, const st_check_outcome *o)
{
	st_buf_printf(b, "%s:     %s", label, st_judge_check_status_name(o->status));
	if (o->status == ST_CHECK_PASS || o->status == ST_CHECK_FAIL) {
		st_buf_printf(b, ", exit %d, stdout ", o->exit);
		quoted_field(b, o->out, o->out_n);
		if (o->err_n) {
			st_buf_puts(b, ", stderr ");
			quoted_field(b, o->err, o->err_n);
		}
	}
	if (o->note && o->note[0])
		st_buf_printf(b, " (%s)", o->note);
	st_buf_putc(b, '\n');
}

/* Go detail(). */
static void detail(st_buf *b, const st_check_result *r)
{
	st_buf_printf(b, "### %s ", r->check.id);
	upper_class(b, r->cls);
	st_buf_puts(b, " — ");
	one_line(b, r->check.requirement, 400);
	st_buf_puts(b, "\n$ ");
	clip_text(b, r->check.command, strlen(r->check.command), CHECK_FIELD_CAP);
	st_buf_putc(b, '\n');
	if (r->check.derivation[0]) {
		st_buf_puts(b, "derivation: ");
		one_line(b, r->check.derivation, 600);
		st_buf_putc(b, '\n');
	}
	st_buf_printf(b, "expected: exit %lld", (long long)r->check.expect_exit);
	if (r->check.expect_stdout) {
		st_buf_puts(b, ", stdout ");
		quoted_field(b, r->check.expect_stdout, r->check.expect_n);
	}
	st_buf_putc(b, '\n');
	write_run(b, "pre ", &r->pre);
	write_run(b, "post", &r->post);
	st_buf_putc(b, '\n');
}

/* Shown with both runs in full (not fixed or stable). */
static bool detailed(st_check_class c)
{
	return c != ST_CLASS_FIXED && c != ST_CLASS_STABLE;
}

void st_judge_render_checks(const st_check_result *res, size_t n, const char *unavailable,
			    st_buf *out)
{
	st_buf b = {0};
	st_buf_puts(&b, "## Specification checks\n\n");
	if (unavailable) {
		st_buf_printf(&b, "Not run: %s\n\n", unavailable);
		st_buf_put(out, b.p, b.n);
		st_buf_free(&b);
		return;
	}
	st_buf_puts(&b, "Written by a separate verifier from the task and the pre-change documentation only (it never saw the new implementation). The harness ran each check twice, without network, in throwaway copies of the project: before the change (pre) and after it (post). Classes: fixed = fails pre, passes post; stable = passes both; regressed = passes pre, fails post; still-failing = fails both. A check can itself be defective.\n\n");
	size_t cnt[ST_CLASS_STABLE + 1] = {0};
	for (size_t i = 0; i < n; i++)
		cnt[res[i].cls]++;
	st_buf_printf(&b, "%zu checks: ", n);
	for (int c = ST_CLASS_REGRESSED; c <= ST_CLASS_STABLE; c++)
		st_buf_printf(&b, "%s%zu %s", c ? ", " : "", cnt[c],
			      st_judge_check_class_name((st_check_class)c));
	st_buf_puts(&b, ".\n\n");
	if (!n)
		st_buf_puts(&b, "The verifier wrote no checks.\n\n");
	st_buf blk = {0};
	for (int c = ST_CLASS_REGRESSED; c <= ST_CLASS_STABLE; c++) {
		for (size_t i = 0; i < n; i++) {
			if ((int)res[i].cls != c || !detailed(res[i].cls))
				continue;
			st_buf_reset(&blk);
			detail(&blk, &res[i]);
			if (b.n + blk.n > CHECKS_EVIDENCE_CAP) {
				st_buf_printf(&b, "[%s ", res[i].check.id);
				upper_class(&b, res[i].cls);
				st_buf_printf(&b, ": detail omitted, the %d KiB budget is used up]\n",
					      CHECKS_EVIDENCE_CAP >> 10);
				continue;
			}
			st_buf_put(&b, blk.p, blk.n);
		}
	}
	for (int c = ST_CLASS_REGRESSED; c <= ST_CLASS_STABLE; c++) {
		for (size_t i = 0; i < n; i++) {
			if ((int)res[i].cls != c || detailed(res[i].cls))
				continue;
			st_buf_reset(&blk);
			st_buf_printf(&blk, "%s ", res[i].check.id);
			upper_class(&blk, res[i].cls);
			st_buf_puts(&blk, " — ");
			one_line(&blk, res[i].check.requirement, 200);
			st_buf_puts(&blk, " — $ ");
			one_line(&blk, res[i].check.command, 300);
			st_buf_putc(&blk, '\n');
			if (b.n + blk.n > CHECKS_EVIDENCE_CAP) {
				st_buf_printf(&b, "[%s ", res[i].check.id);
				upper_class(&b, res[i].cls);
				st_buf_puts(&b, ": omitted, the budget is used up]\n");
				continue;
			}
			st_buf_put(&b, blk.p, blk.n);
		}
	}
	st_buf_putc(&b, '\n');
	st_buf_put(out, b.p, b.n);
	st_buf_free(&blk);
	st_buf_free(&b);
}

void st_judge_check_failures(const st_check_result *res, size_t n, st_buf *out)
{
	static const st_check_class failing[] = {ST_CLASS_REGRESSED, ST_CLASS_STILL_FAILING};
	st_buf b = {0}, blk = {0};
	for (size_t k = 0; k < ST_ARRAY_LEN(failing); k++) {
		for (size_t i = 0; i < n; i++) {
			if (res[i].cls != failing[k])
				continue;
			st_buf_reset(&blk);
			detail(&blk, &res[i]);
			if (b.n + blk.n > CHECKS_AGENT_CAP) {
				st_buf_printf(&b, "[%s ", res[i].check.id);
				upper_class(&b, res[i].cls);
				st_buf_puts(&b, ": detail omitted for length]\n");
				continue;
			}
			st_buf_put(&b, blk.p, blk.n);
		}
	}
	if (b.n) {
		st_buf_puts(out, "Specification checks that fail after your change (written from the task and the documentation only; each was run before and after your change). Fix the code; or, if a check is defective (it contradicts the specification, or depends on a tool's output layout or stream, the environment or timing), write \"check <id> is defective because …\" in done.evidence together with a command output that proves it.\n\n");
		st_buf_put(out, b.p, b.n);
	}
	st_buf_free(&blk);
	st_buf_free(&b);
}

/* ---- the verifier call ---- */

struct st_verifier_call {
	st_llm_call *llm;
	st_checks_cb cb;
	void *ud;
	bool cancelled;
	st_arena *arena;
};

static void verifier_finish(void *ud, const st_done *done, const st_message *assistant,
			    const st_error *err)
{
	struct st_verifier_call *c = ud;
	c->llm = NULL;
	if (c->cancelled) {
		st_arena_free(c->arena);
		free(c);
		return;
	}
	char msg[600];
	const char *raw = NULL;
	size_t rn = 0;
	for (size_t i = 0; !err && assistant && i < assistant->n_parts; i++) {
		const st_part *p = &assistant->parts[i];
		if (p->type.n == 9 && !memcmp(p->type.p, "tool_call", 9) &&
		    p->name.n == strlen(ST_JUDGE_VERIFIER_TOOL) &&
		    !memcmp(p->name.p, ST_JUDGE_VERIFIER_TOOL, p->name.n)) {
			raw = p->args.p;
			rn = p->args.n;
		}
	}
	st_check *in = NULL, *ok = NULL;
	st_check_result *bad = NULL;
	size_t n_in = 0, n_ok = 0, n_bad = 0;
	const char *e = NULL;
	if (err) {
		snprintf(msg, sizeof msg, "judge: verifier call: %.*s: %.*s", (int)err->code.n, err->code.p,
			 (int)err->message.n, err->message.p);
		e = msg;
	} else if (!raw) {
		snprintf(msg, sizeof msg, "judge: verifier returned no %s call", ST_JUDGE_VERIFIER_TOOL);
		e = msg;
	} else if (st_judge_parse_checks(raw, rn, &in, &n_in) < 0) {
		snprintf(msg, sizeof msg, "%s", st_errmsg());
		e = msg;
	} else {
		st_judge_bound_checks(in, n_in, &ok, &n_ok, &bad, &n_bad);
	}
	c->cb(c->ud, ok, n_ok, bad, n_bad, done, e);
	st_checks_free(ok, n_ok);
	st_check_results_free(bad, n_bad);
	st_arena_free(c->arena);
	free(c);
}

st_verifier_call *st_judge_spec_checks(st_loop *loop, const char *model, const char *task,
				       size_t task_n, const char *root, const st_judge_files *f,
				       st_checks_cb cb, void *ud)
{
	if (!model || !model[0]) {
		st_seterr("judge: no model configured");
		return NULL;
	}
	struct st_verifier_call *c = st_xcalloc(1, sizeof *c);
	c->cb = cb;
	c->ud = ud;
	c->arena = st_arena_new(8192);
	st_buf prompt = {0}, schema = {0};
	st_judge_verifier_prompt(task, task_n, root, f, &prompt);
	st_judge_verifier_schema(&schema);
	st_part *part = st_arena_alloc(c->arena, sizeof *part);
	part->type = acstr(c->arena, "text");
	part->text = astr(c->arena, prompt.p, prompt.n);
	st_message *msg = st_arena_alloc(c->arena, sizeof *msg);
	*msg = (st_message){acstr(c->arena, "user"), part, 1};
	st_tool_spec *tool = st_arena_alloc(c->arena, sizeof *tool);
	*tool = (st_tool_spec){acstr(c->arena, ST_JUDGE_VERIFIER_TOOL),
			       acstr(c->arena, "Record the specification checks the harness will run on the project before and after the change."),
			       astr(c->arena, schema.p, schema.n)};
	st_buf_free(&prompt);
	st_buf_free(&schema);
	st_model_request req = {
		.model = acstr(c->arena, model),
		.system = astr(c->arena, st_judge_verifier_system, sizeof st_judge_verifier_system - 1),
		.messages = msg,
		.n_messages = 1,
		.tools = tool,
		.n_tools = 1,
		.force_tool = acstr(c->arena, ST_JUDGE_VERIFIER_TOOL),
		.strict = true,
		.max_tokens = 8192,
		.no_cache = true, /* one call per verdict: a cache write would never be read */
	};
	st_llm_handler h = {.ud = c, .on_finish = verifier_finish};
	c->llm = st_llm_stream(loop, &req, &h);
	if (!c->llm) {
		char why[512];
		snprintf(why, sizeof why, "%s", st_errmsg());
		st_seterr("judge: verifier call: %s", why);
		st_arena_free(c->arena);
		free(c);
		return NULL;
	}
	return c;
}

void st_verifier_cancel(st_verifier_call *c)
{
	if (!c)
		return;
	c->cancelled = true;
	if (c->llm)
		st_llm_cancel(c->llm); /* verifier_finish frees c */
}
