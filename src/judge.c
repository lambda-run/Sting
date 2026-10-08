/* judge.c - the completion judge (spec/protocol.md section 10, judge.h).
 * Same rubric, schema, prompt, scan patterns and verdict rules as the Go
 * package judge (worktrees/go/judge).
 */
#include "sting/judge.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "sting/json.h"
#include "sting/llm.h"

/* Myers search bound (edit distance after trimming common prefix and
 * suffix); beyond it every remaining new line counts as added, so the scan
 * over-reports rather than misses. */
#define MAX_EDIT 1000
#define MAX_DIFF_BYTES (8u << 20)
#define MAX_HITS_SHOWN 50
#define MAX_SCAN_FILE (16u << 20) /* bytes of one file read for the diff */

/* ------------------------------------------------------------ added lines */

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

typedef struct {
	size_t *v;
	size_t n, cap;
} idxlist;

static void idx_push(idxlist *l, size_t i)
{
	if (l->n == l->cap) {
		l->cap = l->cap ? l->cap * 2 : 64;
		l->v = st_xrealloc(l->v, l->cap * sizeof *l->v);
	}
	l->v[l->n++] = i;
}

static void idx_range(idxlist *l, size_t start, size_t n)
{
	for (size_t i = 0; i < n; i++)
		idx_push(l, start + i);
}

/* Indices of b's lines outside a longest common subsequence with a: Myers,
 * "An O(ND) Difference Algorithm and Its Variations" (1986): greedy forward
 * search keeping one V snapshot per edit step, then a backtrack. */
static void inserted_lines(const line *a, size_t na, const line *b, size_t nb, idxlist *out)
{
	size_t pre = 0;
	while (pre < na && pre < nb && line_eq(&a[pre], &b[pre]))
		pre++;
	size_t suf = 0;
	while (suf < na - pre && suf < nb - pre && line_eq(&a[na - 1 - suf], &b[nb - 1 - suf]))
		suf++;
	long n = (long)(na - pre - suf), m = (long)(nb - pre - suf);
	if (m == 0)
		return;
	if (n == 0) {
		idx_range(out, pre, (size_t)m);
		return;
	}
	a += pre;
	b += pre;
	long max = n + m < MAX_EDIT ? n + m : MAX_EDIT;
	long off = max;
	long *v = st_xcalloc((size_t)(2 * max + 2), sizeof *v);
	/* trace[d] = V[-d..d] before step d, stored back to back. */
	long *trace = NULL;
	size_t trace_n = 0;
	long found = -1;
	for (long d = 0; d <= max && found < 0; d++) {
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
			while (x < n && y < m && line_eq(&a[x], &b[y])) {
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
		idx_range(out, pre, (size_t)m);
		return;
	}
	size_t first = out->n;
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
			idx_push(out, pre + (size_t)(y - 1));
		x = px;
		y = py;
	}
	free(trace);
	for (size_t i = first, j = out->n ? out->n - 1 : 0; i < j; i++, j--) {
		size_t t = out->v[i];
		out->v[i] = out->v[j];
		out->v[j] = t;
	}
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

void st_judge_added(st_added_lines *out, const char *path, const char *old, size_t old_n,
		    const char *nw, size_t nw_n)
{
	size_t head = nw_n < 8192 ? nw_n : 8192;
	if (memchr(nw, 0, head))
		return; /* binary */
	if (!out->arena)
		out->arena = st_arena_new(16384);
	const char *p = st_arena_strndup(out->arena, path, strlen(path));
	size_t nb;
	line *b = split_lines(nw, nw_n, &nb);
	idxlist idx = {0};
	if (!old || old_n + nw_n > MAX_DIFF_BYTES) {
		idx_range(&idx, 0, nb);
	} else {
		size_t na;
		line *a = split_lines(old, old_n, &na);
		inserted_lines(a, na, b, nb, &idx);
		free(a);
	}
	for (size_t i = 0; i < idx.n; i++)
		push_line(out, p, (int64_t)idx.v[i] + 1, &b[idx.v[i]]);
	free(idx.v);
	free(b);
}

/* Whole regular file at root/rel. 1 = read, 0 = not a regular file or
 * absent, -1 = I/O error. */
static int read_file(const char *root, const char *rel, st_buf *out)
{
	char path[8192];
	snprintf(path, sizeof path, "%s/%s", root, rel);
	int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	struct stat st;
	if (fd < 0)
		return errno == ENOENT || errno == ELOOP || errno == ENOTDIR ? 0 : -1;
	if (fstat(fd, &st) < 0) {
		close(fd);
		return -1;
	}
	if (!S_ISREG(st.st_mode)) {
		close(fd);
		return 0;
	}
	st_buf_reset(out);
	char buf[65536];
	while (out->n < MAX_SCAN_FILE) {
		size_t want = MAX_SCAN_FILE - out->n < sizeof buf ? MAX_SCAN_FILE - out->n : sizeof buf;
		ssize_t r = read(fd, buf, want);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0) {
			close(fd);
			return -1;
		}
		if (r == 0)
			break;
		st_buf_put(out, buf, (size_t)r);
	}
	close(fd);
	return 1;
}

int st_judge_added_from(st_added_lines *out, const st_change *ch, size_t n, const char *old_root,
			const char *new_root)
{
	st_buf nw = {0}, old = {0};
	int rc = 0;
	for (size_t i = 0; i < n && rc == 0; i++) {
		bool add = !strcmp(ch[i].op.p, "add"), mod = !strcmp(ch[i].op.p, "modify");
		if (!add && !mod)
			continue;
		int r = read_file(new_root, ch[i].path.p, &nw);
		if (r < 0) {
			st_seterr("judge: reading %s: %s", ch[i].path.p, strerror(errno));
			rc = -1;
			break;
		}
		if (r == 0)
			continue;
		int ro = 0;
		if (mod) {
			ro = read_file(old_root, ch[i].path.p, &old);
			if (ro < 0) {
				st_seterr("judge: reading original %s: %s", ch[i].path.p, strerror(errno));
				rc = -1;
				break;
			}
		}
		st_judge_added(out, ch[i].path.p, ro ? (old.p ? old.p : "") : NULL, ro ? old.n : 0,
			       nw.p ? nw.p : "", nw.n);
	}
	st_buf_free(&nw);
	st_buf_free(&old);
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
	{S(ST_CRIT_NO_PLACEHOLDERS),
	 S("No placeholder, stub, TODO/FIXME, fake fallback, skipped test or 'not implemented' path was added."),
	 S("The mechanical scan result plus the added lines in the diff."), true},
	{S(ST_CRIT_TESTS_RUN),
	 S("Tests or the build (or, for tasks with nothing to build, a command that checks the result) were executed after the last edit and passed."),
	 S("The exact command and its exit status from the transcript, run after the last write/edit."),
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

static st_rubric copy_rubric(st_arena *a, const st_rubric *r)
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
	c->rubric = copy_rubric(c->arena, req->rubric.n_criteria ? &req->rubric : &default_rubric);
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
		.max_tokens = 4096,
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
