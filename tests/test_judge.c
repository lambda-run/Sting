/* test_judge.c - judge: Myers added lines (checked against brute-force LCS),
 * placeholder scan, strict schema, verdict rules, end-to-end evaluation
 * against a fake Anthropic server (forced tool call). */
#include "sting/base.h"
#include "sting/json.h"
#include "sting/config.h"
#include "sting/judge.h"
#include "sting/loop.h"

#include "fake_server.h"

#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int failures;
#define CHECK(c)                                                                          \
	do {                                                                              \
		if (!(c)) {                                                               \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                                       \
		}                                                                         \
	} while (0)

static void lines_of(st_buf *b, const char *const *s, size_t n)
{
	st_buf_reset(b);
	for (size_t i = 0; i < n; i++) {
		st_buf_puts(b, s[i]);
		st_buf_putc(b, '\n');
	}
	if (!b->p)
		st_buf_put(b, "", 0);
}

static void test_added(void)
{
	st_buf o = {0}, n = {0};
	const char *a[] = {"a", "b", "c", "d"}, *b[] = {"a", "X", "b", "d", "Y"};
	lines_of(&o, a, 4);
	lines_of(&n, b, 5);
	st_added_lines got = {0};
	st_judge_added(&got, "f.go", o.p, o.n, n.p, n.n);
	CHECK(got.n == 2);
	CHECK(got.n == 2 && got.v[0].line == 2 && !strcmp(got.v[0].text, "X") &&
	      !strcmp(got.v[0].path, "f.go") && got.v[1].line == 5 && !strcmp(got.v[1].text, "Y"));
	st_added_lines_free(&got);

	st_judge_added(&got, "n.txt", NULL, 0, "one\ntwo", 7);
	CHECK(got.n == 2 && got.v[1].line == 2 && !strcmp(got.v[1].text, "two"));
	st_added_lines_free(&got);
	st_judge_added(&got, "b.bin", NULL, 0, "a\0b\nTODO\n", 9);
	CHECK(got.n == 0);
	st_judge_added(&got, "same", "x\ny\n", 4, "x\ny\n", 4);
	CHECK(got.n == 0);
	st_added_lines_free(&got);
	st_buf_free(&o);
	st_buf_free(&n);
}

static size_t lcs(const char *a, size_t na, const char *b, size_t nb)
{
	size_t prev[16] = {0}, cur[16] = {0};
	for (size_t i = 0; i < na; i++) {
		for (size_t j = 0; j < nb; j++) {
			if (a[i] == b[j])
				cur[j + 1] = prev[j] + 1;
			else
				cur[j + 1] = prev[j + 1] >= cur[j] ? prev[j + 1] : cur[j];
		}
		memcpy(prev, cur, sizeof prev);
	}
	return prev[nb];
}

static uint64_t rng = 0x9e3779b97f4a7c15ull;
static unsigned rnd(unsigned n)
{
	rng ^= rng << 13;
	rng ^= rng >> 7;
	rng ^= rng << 17;
	return (unsigned)(rng % n);
}

/* The kept lines of new form a common subsequence with old and their
 * number equals the LCS length: the diff is minimal. */
static void test_minimal(void)
{
	for (int iter = 0; iter < 3000; iter++) {
		char a[14], b[14];
		size_t na = rnd(14), nb = rnd(14);
		for (size_t i = 0; i < na; i++)
			a[i] = (char)('a' + rnd(4));
		for (size_t i = 0; i < nb; i++)
			b[i] = (char)('a' + rnd(4));
		char ta[32], tb[32];
		for (size_t i = 0; i < na; i++) {
			ta[2 * i] = a[i];
			ta[2 * i + 1] = '\n';
		}
		for (size_t i = 0; i < nb; i++) {
			tb[2 * i] = b[i];
			tb[2 * i + 1] = '\n';
		}
		st_added_lines got = {0};
		st_judge_added(&got, "p", ta, 2 * na, tb, 2 * nb);
		bool added[14] = {0};
		for (size_t i = 0; i < got.n; i++)
			added[got.v[i].line - 1] = true;
		char kept[14];
		size_t nk = 0;
		for (size_t i = 0; i < nb; i++)
			if (!added[i])
				kept[nk++] = b[i];
		size_t want = lcs(a, na, b, nb);
		bool ok = nk == want && lcs(a, na, kept, nk) == nk;
		if (!ok)
			fprintf(stderr, "iter %d: a=%.*s b=%.*s kept=%.*s lcs=%zu\n", iter, (int)na, a,
				(int)nb, b, (int)nk, kept, want);
		CHECK(ok);
		st_added_lines_free(&got);
		if (!ok)
			break;
	}
}

static void test_large_edit(void)
{
	st_buf a = {0}, b = {0};
	for (int i = 0; i < 3000; i++) {
		st_buf_printf(&a, "old%c\n", 'a' + i % 26);
		st_buf_printf(&b, "new%c\n", 'a' + i % 26);
	}
	st_added_lines got = {0};
	st_judge_added(&got, "big", a.p, a.n, b.p, b.n);
	CHECK(got.n == 3000);
	st_added_lines_free(&got);
	st_buf_free(&a);
	st_buf_free(&b);
}

static void add_line(st_added_lines *l, const char *path, int64_t no, const char *text)
{
	char buf[256];
	snprintf(buf, sizeof buf, "%s", text);
	size_t before = l->n;
	st_judge_added(l, path, NULL, 0, buf, strlen(buf));
	if (l->n == before + 1)
		l->v[before].line = no;
}

static void test_scan(void)
{
	static const char *hits[][2] = {
		{"a.go", "\t// TODO: handle errors"},
		{"a.go", "\tpanic(\"TODO\")"},
		{"b.py", "    raise NotImplementedError"},
		{"b.py", "    ..."},
		{"c.rs", "    unimplemented!()"},
		{"c_test.go", "\tt.Skip(\"flaky\")"},
		{"d.js", "it.skip('works', () => {})"},
		{"e.go", "return errors.New(\"not implemented\")"},
		{"f.html", "<input Placeholder=\"name\">"},
		{"g.py", "@pytest.mark.skip(reason='later')"},
		{"h.rs", "#[ignore]"},
		{"i.c", "/* FIXME */"},
		{"j.c", "XXX hack"},
		{"k.py", "    pass  # TODO"},
		{"l.ts", "  ...;"},
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(hits); i++) {
		const char *m = st_judge_match(hits[i][1], strlen(hits[i][1]));
		if (!m)
			fprintf(stderr, "missed: %s\n", hits[i][1]);
		CHECK(m != NULL);
	}
	static const char *clean[] = {"TODOS := 3", "size := \"XXXL\"", "f(...args)",
				      "return a + b", "todo list rendering", "MYTODO", "x = ..."};
	for (size_t i = 0; i < ST_ARRAY_LEN(clean); i++) {
		const char *m = st_judge_match(clean[i], strlen(clean[i]));
		if (m)
			fprintf(stderr, "false positive %s on %s\n", m, clean[i]);
		CHECK(m == NULL);
	}
	/* mechanical verdict: file:line evidence, others unknown, never pass */
	st_added_lines l = {0};
	add_line(&l, "a.go", 3, "\t// TODO: handle errors");
	add_line(&l, "a.go", 4, "return a + b");
	add_line(&l, "b.py", 11, "    ...");
	st_arena *ar = st_arena_new(4096);
	st_verdict v;
	st_judge_mechanical_fail(st_judge_default_rubric(), &l, ar, &v);
	CHECK(!v.pass && v.n_criteria == 5 && !strcmp(v.rubric.p, "complete"));
	CHECK(!strcmp(v.criteria[2].id.p, "no-placeholders") && !strcmp(v.criteria[2].result.p, "fail"));
	CHECK(strstr(v.criteria[2].evidence.p, "2 placeholder marker(s) in added lines:\n"
					       "a.go:3: TODO: // TODO: handle errors\n"
					       "b.py:11: ... statement: ...") != NULL);
	CHECK(!strcmp(v.criteria[0].result.p, "unknown") && !strcmp(v.criteria[1].result.p, "unknown"));
	CHECK(!strcmp(v.criteria[1].id.p, "requirements-covered"));
	st_arena_free(ar);
	st_added_lines_free(&l);
}

static void test_schema(void)
{
	st_buf b = {0};
	st_judge_schema(st_judge_default_rubric(), &b);
	st_arena *a = st_arena_new(4096);
	st_json *s = st_json_parse(a, b.p, b.n);
	CHECK(s && !strcmp(st_json_get_str(s, "type"), "object"));
	CHECK(s && st_json_get(s, "additionalProperties")->type == ST_JSON_FALSE);
	static const char *ids[] = {"task-done", "requirements-covered", "no-placeholders", "tests-run",
				    "claims-supported"};
	st_json *req = s ? st_json_get(s, "required") : NULL;
	CHECK(req && req->n == 5);
	size_t i = 0;
	for (st_json *r = req ? req->child : NULL; r; r = r->next, i++)
		CHECK(i < 5 && !strcmp(r->s, ids[i]));
	st_json *props = s ? st_json_get(s, "properties") : NULL;
	CHECK(props && props->n == 5);
	for (i = 0; props && i < 5; i++) {
		st_json *p = st_json_get(props, ids[i]);
		CHECK(p && st_json_get(p, "additionalProperties")->type == ST_JSON_FALSE);
		st_json *res = p ? st_json_get(st_json_get(p, "properties"), "result") : NULL;
		st_json *en = res ? st_json_get(res, "enum") : NULL;
		CHECK(en && en->n == 3 && !strcmp(en->child->s, "pass") &&
		      !strcmp(en->child->next->s, "fail") && !strcmp(en->child->next->next->s, "unknown"));
		st_json *pr = p ? st_json_get(p, "required") : NULL;
		CHECK(pr && pr->n == 2);
	}
	/* hostile ids are escaped */
	st_criterion c = {{"we\"ird<id>", 10}, {"", 0}, {"", 0}, true};
	st_rubric r = {{"q", 1}, &c, 1};
	st_buf_reset(&b);
	st_judge_schema(&r, &b);
	CHECK(st_json_parse(a, b.p, b.n) != NULL);
	st_arena_free(a);
	st_buf_free(&b);
}

static void decide(const char *raw, st_verdict *v, st_arena *a, const st_rubric *r)
{
	st_judge_decide(r, raw, raw ? strlen(raw) : 0, "m", a, v);
}

static void test_decide(void)
{
	st_criterion crit[6];
	const st_rubric *d = st_judge_default_rubric();
	CHECK(d->n_criteria == 5);
	memcpy(crit, d->criteria, 5 * sizeof *crit);
	crit[5] = (st_criterion){{"style", 5}, {"", 0}, {"", 0}, false};
	st_rubric r = {{"complete", 8}, crit, 6};
	st_arena *a = st_arena_new(4096);
	st_verdict v;
	const char *all_pass =
		"{\"task-done\":{\"evidence\":\"e1\",\"result\":\"pass\"},\"requirements-covered\":{\"evidence\":"
		"\"R1 ok\",\"result\":\"pass\"},\"no-placeholders\":{\"evidence\":"
		"\"e2\",\"result\":\"pass\"},\"tests-run\":{\"evidence\":\"exit 0\",\"result\":\"pass\"},"
		"\"claims-supported\":{\"evidence\":\"e4\",\"result\":\"pass\"},\"style\":{\"evidence\":"
		"\"meh\",\"result\":\"fail\"}}";
	decide(all_pass, &v, a, &r);
	CHECK(v.pass && v.n_criteria == 6 && !strcmp(v.criteria[3].evidence.p, "exit 0"));
	CHECK(!strcmp(v.model.p, "m"));
	st_buf f = {0};
	st_judge_failures(&v, &f);
	CHECK(f.p && !strcmp(f.p, "- style: fail — meh\n"));
	st_buf_free(&f);
	/* requirements-covered failing fails the verdict, with its reason */
	char *s = strdup(all_pass);
	memcpy(strstr(s, "\"pass\"},\"no-placeholders\""), "\"fail\"", 6);
	decide(s, &v, a, &r);
	CHECK(!v.pass && !strcmp(v.criteria[1].result.p, "fail"));
	st_buf_reset(&f);
	st_judge_failures(&v, &f);
	CHECK(f.p && strstr(f.p, "- requirements-covered: fail — R1 ok\n"));
	st_buf_free(&f);
	free(s);
	/* unknown on a mandatory criterion fails */
	s = strdup(all_pass);
	memcpy(strstr(s, "\"pass\"},\"tests-run\""), "\"nope\"", 6);
	decide(s, &v, a, &r);
	CHECK(!v.pass && !strcmp(v.criteria[2].result.p, "unknown"));
	CHECK(strstr(v.criteria[2].evidence.p, "unrecognized result \"nope\"") != NULL);
	free(s);
	/* a missing requirements-covered is unknown, named in the failures */
	decide("{\"task-done\":{\"evidence\":\"\",\"result\":\"PASS\"}}", &v, a, &r);
	CHECK(!v.pass && !strcmp(v.criteria[0].result.p, "unknown"));
	CHECK(!strcmp(v.criteria[1].result.p, "unknown"));
	CHECK(!strcmp(v.criteria[1].evidence.p, "criterion missing from the judge's answer"));
	st_judge_failures(&v, &f);
	CHECK(f.p && strstr(f.p, "- requirements-covered: unknown — criterion missing from the judge's answer"));
	st_buf_free(&f);
	decide(NULL, &v, a, &r);
	CHECK(!v.pass && v.n_criteria == 6);
	CHECK(!strcmp(v.criteria[0].evidence.p, "judge model returned no verdict tool call"));
	decide("{\"task-done\": 3}", &v, a, &r);
	CHECK(!v.pass && strstr(v.criteria[0].evidence.p, "not a valid verdict object"));
	decide("[1]", &v, a, &r);
	CHECK(!v.pass);
	decide("{not json", &v, a, &r);
	CHECK(!v.pass);
	for (size_t i = 0; i < v.n_criteria; i++)
		CHECK(strcmp(v.criteria[i].result.p, "pass") != 0);
	st_arena_free(a);
}

static char *unified(const char *path, const char *old, const char *nw)
{
	st_buf b = {0};
	st_judge_unified(&b, path, old, old ? strlen(old) : 0, nw, strlen(nw));
	return b.p;
}

static size_t count(const char *hay, const char *needle)
{
	size_t n = 0;
	for (const char *p = hay; (p = strstr(p, needle)); p++)
		n++;
	return n;
}

/* Same cases as Go TestUnifiedDiff. */
static void test_unified(void)
{
	char *u = unified("f.txt", "a\nb\nc\nd\ne\nf\ng\nh\ni\nj\nk\nl\n",
			  "a\nB\nc\nd\ne\nf\ng\nh\ni\nj\nk\nl\nm\n");
	CHECK(u && !strcmp(u, "--- a/f.txt\n+++ b/f.txt\n"
			      "@@ -1,5 +1,5 @@\n a\n-b\n+B\n c\n d\n e\n"
			      "@@ -10,3 +10,4 @@\n j\n k\n l\n+m\n"));
	free(u);
	/* changes at most 6 unchanged lines apart share one hunk */
	u = unified("f.txt", "1\n2\n3\n4\n5\n6\n7\n8\n", "1\nX\n3\n4\n5\n6\n7\n8\n9\n");
	CHECK(u && count(u, "@@ -") == 1);
	free(u);
	u = unified("n.txt", NULL, "x\ny\n");
	CHECK(u && !strcmp(u, "--- /dev/null\n+++ b/n.txt\n@@ -0,0 +1,2 @@\n+x\n+y\n"));
	free(u);
	/* deletions only: an empty new range names the line before it */
	u = unified("d.txt", "a\nb\nc\n", "a\nc\n");
	CHECK(u && !strcmp(u, "--- a/d.txt\n+++ b/d.txt\n@@ -1,3 +1,2 @@\n a\n-b\n c\n"));
	free(u);
	u = unified("e.txt", "a\n", "");
	CHECK(u && !strcmp(u, "--- a/e.txt\n+++ b/e.txt\n@@ -1 +0,0 @@\n-a\n"));
	free(u);
	/* the '+' lines of the unified diff are exactly the added lines */
	for (int iter = 0; iter < 500; iter++) {
		char a[32], b[32];
		size_t na = rnd(12), nb = rnd(12);
		for (size_t i = 0; i < na; i++) {
			a[2 * i] = (char)('a' + rnd(3));
			a[2 * i + 1] = '\n';
		}
		for (size_t i = 0; i < nb; i++) {
			b[2 * i] = (char)('a' + rnd(3));
			b[2 * i + 1] = '\n';
		}
		a[2 * na] = b[2 * nb] = '\0';
		u = unified("p", a, b);
		st_added_lines l = {0};
		st_judge_added(&l, "p", a, 2 * na, b, 2 * nb);
		size_t plus = count(u, "\n+") - 1; /* minus the +++ header */
		if (plus != l.n)
			fprintf(stderr, "a=%s b=%s: %zu '+' lines, %zu added\n%s", a, b, plus, l.n, u);
		CHECK(plus == l.n);
		st_added_lines_free(&l);
		free(u);
	}
}

/* ---- Collect (Go TestCollectBounds): contents with line numbers,
 * per-file and total caps, binary named, deletions not read ---- */
struct memfile {
	const char *path;
	const char *old;
	size_t old_n;
	const char *now;
	size_t now_n;
};

static struct memfile mem[16];
static size_t n_mem;

static int mem_read(void *ud, const char *path, bool old, st_buf *out)
{
	for (size_t i = 0; i < n_mem; i++) {
		if (strcmp(mem[i].path, path))
			continue;
		const char *p = old ? mem[i].old : mem[i].now;
		if (!p)
			return 0;
		st_buf_put(out, p, old ? mem[i].old_n : mem[i].now_n);
		return 1;
	}
	CHECK(!"read of an unknown or deleted path");
	return 0;
}

static char *repeat(const char *s, size_t times, size_t *n)
{
	size_t l = strlen(s);
	char *p = st_xmalloc(l * times + 1);
	for (size_t i = 0; i < times; i++)
		memcpy(p + i * l, s, l);
	p[l * times] = '\0';
	*n = l * times;
	return p;
}

static void test_collect(void)
{
	const char *doc = "def slugify(text, max_len=None):\n"
			  "    \"\"\"Truncate at a word boundary when max_len is set.\"\"\"\n"
			  "    return text\n";
	char after[512];
	snprintf(after, sizeof after, "%s# done\n", doc);
	n_mem = 0;
	st_change ch[16];
	size_t nc = 0;
	mem[n_mem++] = (struct memfile){"a/slug.py", doc, strlen(doc), after, strlen(after)};
	ch[nc++] = (st_change){{"a/slug.py", 9}, {"modify", 6}, 0, false};
	size_t big_n, x_n;
	char *big = repeat("line of text that is long enough\n", 2000, &big_n); /* ~66 KiB */
	mem[n_mem++] = (struct memfile){"b/big.txt", NULL, 0, big, big_n};
	ch[nc++] = (st_change){{"b/big.txt", 9}, {"add", 3}, 0, false};
	mem[n_mem++] = (struct memfile){"c/blob.bin", NULL, 0, "\0\1\2", 3};
	ch[nc++] = (st_change){{"c/blob.bin", 10}, {"add", 3}, 0, false};
	char *xs = repeat("x\n", 9000, &x_n); /* 81 KiB numbered: cut to 32 KiB each */
	static char names[6][24];
	for (int i = 0; i < 6; i++) {
		snprintf(names[i], sizeof names[i], "d/f%d.txt", i);
		mem[n_mem++] = (struct memfile){names[i], NULL, 0, xs, x_n};
		ch[nc++] = (st_change){{names[i], strlen(names[i])}, {"add", 3}, 0, false};
	}
	ch[nc++] = (st_change){{"e/gone.txt", 10}, {"delete", 6}, 0, false};
	st_judge_files f = {0};
	CHECK(st_judge_collect(&f, ch, nc, mem_read, NULL) == 0);
	const char *c = f.contents.p ? f.contents.p : "";
	const char *d = f.diff.p ? f.diff.p : "";
	/* unchanged docstring lines are in the contents, not the added lines */
	CHECK(strstr(c, "=== a/slug.py (4 lines)\n     1\tdef slugify(text, max_len=None):\n"
			"     2\t    \"\"\"Truncate at a word boundary when max_len is set.\"\"\"\n") != NULL);
	CHECK(f.added.n > 0 && !strcmp(f.added.v[0].path, "a/slug.py") && f.added.v[0].line == 4 &&
	      !strcmp(f.added.v[0].text, "# done"));
	CHECK(strstr(d, "--- a/a/slug.py\n+++ b/a/slug.py\n@@ -1,3 +1,4 @@\n") != NULL);
	CHECK(strstr(d, "[diff of b/big.txt omitted: the 32 KiB evidence budget is used up]\n\n") != NULL);
	CHECK(strstr(c, "elided: file exceeds the 32 KiB per-file budget") != NULL);
	CHECK(strstr(c, "=== c/blob.bin: binary, 3 bytes, not shown\n\n") != NULL);
	CHECK(strstr(c, "omitted: the 128 KiB evidence budget is used up") != NULL);
	CHECK(f.contents.n <= ST_JUDGE_FILES_CAP + 4096);
	CHECK(strstr(d, "omitted: the 32 KiB evidence budget is used up") != NULL);
	CHECK(f.diff.n <= ST_JUDGE_DIFF_CAP + 4096);
	CHECK(!strstr(c, "gone.txt") && !strstr(d, "gone.txt"));
	/* every numbered file stays within its cap */
	const char *p = strstr(c, "=== d/f0.txt");
	const char *q = p ? strstr(p + 1, "=== ") : NULL;
	CHECK(p && q && (size_t)(q - p) <= ST_JUDGE_FILE_CAP + 256);
	/* what the verifier sees: pre-change content of modified files, added
	 * paths, the post-change surface */
	CHECK(f.pre.p && strstr(f.pre.p, "=== a/slug.py (3 lines)\n     1\tdef slugify(text, max_len=None):\n"));
	CHECK(f.pre.p && !strstr(f.pre.p, "# done") && !strstr(f.pre.p, "big.txt"));
	CHECK(f.n_new == 7 && !strcmp(f.new_paths[0], "b/big.txt") && !strcmp(f.new_paths[1], "d/f0.txt"));
	CHECK(f.surface.p && strstr(f.surface.p, "=== a/slug.py\n     1\tdef slugify(text, max_len=None):\n"));
	st_judge_files_free(&f);
	free(big);
	free(xs);
}

static void check_numbered_edge(const st_buf *data, const st_buf *want)
{
	mem[0] = (struct memfile){"edge", data->p, data->n, data->p, data->n};
	n_mem = 1;
	st_change ch = {{"edge", 4}, {"modify", 6}, 0, false};
	st_judge_files f = {0};
	CHECK(st_judge_collect(&f, &ch, 1, mem_read, NULL) == 0);
	CHECK(f.contents.n == want->n && !memcmp(f.contents.p, want->p, want->n));
	st_judge_files_free(&f);
}

static void test_numbered_whole_line_caps(void)
{
	st_buf data = {0}, want = {0};
	for (size_t i = 0; i < ST_JUDGE_FILE_CAP - 8; i++)
		st_buf_putc(&data, 'x');
	st_buf_puts(&want, "=== edge (1 lines)\n     1\t");
	st_buf_put(&want, data.p, data.n);
	st_buf_puts(&want, "\n\n");
	check_numbered_edge(&data, &want);

	st_buf_putc(&data, 'x');
	st_buf_reset(&want);
	st_buf_puts(&want, "=== edge (1 lines)\n[… lines 1-1 elided: file exceeds the 32 KiB per-file budget …]\n\n");
	check_numbered_edge(&data, &want);

	st_buf_reset(&data);
	st_buf_reset(&want);
	for (size_t i = 0; i < (ST_JUDGE_FILE_CAP / 2 - 8) / 2; i++)
		st_buf_puts(&data, "λ");
	st_buf_puts(&want, "=== edge (3 lines)\n     1\t");
	st_buf_put(&want, data.p, data.n);
	st_buf_putc(&data, '\n');
	for (size_t i = 0; i < ST_JUDGE_FILE_CAP; i++)
		st_buf_putc(&data, 'x');
	st_buf_puts(&data, "\nβ");
	st_buf_puts(&want, "\n[… lines 2-2 elided: file exceeds the 32 KiB per-file budget …]\n     3\tβ\n\n");
	check_numbered_edge(&data, &want);
	st_buf_free(&data);
	st_buf_free(&want);
}

/* ---- specification checks ---- */

static char *sdup(const char *s)
{
	return s ? st_xstrndup(s, strlen(s)) : NULL;
}

static st_check mk_check(const char *id, const char *req, const char *cmd, const char *deriv,
			 int64_t exit_status, const char *expect)
{
	return (st_check){sdup(id), sdup(req), sdup(cmd), sdup(deriv), exit_status, sdup(expect),
			  expect ? strlen(expect) : 0};
}

static st_check_outcome mk_run(st_check_status s, int exit_status, const char *out,
			       const char *err, const char *note)
{
	return (st_check_outcome){s, exit_status, sdup(out), out ? strlen(out) : 0,
				  sdup(err), err ? strlen(err) : 0, sdup(note)};
}

static char *rep(const char *s, size_t times)
{
	size_t n;
	return repeat(s, times, &n);
}

static void test_bound_checks(void)
{
	size_t n = ST_JUDGE_MAX_CHECKS + 2;
	st_check *in = st_xcalloc(n, sizeof *in);
	for (size_t i = 0; i < n; i++)
		in[i] = mk_check("dup", "r", "true", "", 0, NULL);
	free(in[1].command);
	in[1].command = sdup(" ");
	free(in[2].command);
	in[2].command = rep("x", ST_JUDGE_MAX_CHECK_COMMAND + 1);
	in[3].expect_stdout = rep("y", ST_JUDGE_MAX_CHECK_EXPECT + 1);
	in[3].expect_n = ST_JUDGE_MAX_CHECK_EXPECT + 1;
	free(in[4].requirement);
	in[4].requirement = rep("\xc3\xa9", 300);
	st_check *ok;
	st_check_result *bad;
	size_t n_ok, n_bad;
	st_judge_bound_checks(in, n, &ok, &n_ok, &bad, &n_bad);
	CHECK(n_ok == ST_JUDGE_MAX_CHECKS - 3 && n_bad == 5);
	if (n_ok >= 2 && n_bad >= 4) {
		CHECK(!strcmp(ok[0].id, "c1") && !strcmp(ok[1].id, "c5"));
		CHECK(!strcmp(bad[0].check.id, "c2") && !strcmp(bad[3].check.id, "c25"));
		CHECK(strstr(bad[1].post.note, "command longer than") != NULL);
		CHECK(strstr(bad[3].pre.note, "beyond the limit of 24") != NULL);
		CHECK(bad[0].cls == ST_CLASS_INVALID && bad[0].pre.status == ST_CHECK_INVALID &&
		      bad[0].post.status == ST_CHECK_INVALID && !strcmp(bad[0].pre.note, "empty command"));
		CHECK(strlen(ok[1].requirement) <= 400 + 32);
		/* clipped on a character boundary: no lone continuation byte */
		const char *m = strstr(ok[1].requirement, "… [");
		CHECK(m && ((m - ok[1].requirement) % 2) == 0);
	}
	st_checks_free(ok, n_ok);
	st_check_results_free(bad, n_bad);
}

static void test_compare(void)
{
	st_check c = mk_check("c", "", "", "", 0, "'hello world'");
	struct {
		int exit;
		const char *out;
		bool truncated;
		st_check_status status;
		const char *note;
	} cases[] = {
		{0, "'hello world'\n", false, ST_CHECK_PASS, ""},
		{0, "'hello world'", false, ST_CHECK_PASS, ""},
		{0, "'hello'\n", false, ST_CHECK_FAIL, "stdout differs"},
		{1, "'hello world'\n", false, ST_CHECK_FAIL, "exit 1, expected 0"},
		{0, "'hello world'\n", true, ST_CHECK_FAIL, "stdout exceeds the output cap"},
		{2, "x", false, ST_CHECK_FAIL, "exit 2, expected 0; stdout differs"},
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(cases); i++) {
		char note[128];
		st_check_status s = st_judge_compare(&c, cases[i].exit, cases[i].out, strlen(cases[i].out),
						     cases[i].truncated, note, sizeof note);
		CHECK(s == cases[i].status && !strcmp(note, cases[i].note));
	}
	st_check d = mk_check("d", "", "", "", 3, NULL);
	char note[128];
	CHECK(st_judge_compare(&d, 3, "anything", 8, false, note, sizeof note) == ST_CHECK_PASS);
	st_check *both = st_xcalloc(2, sizeof *both);
	both[0] = c;
	both[1] = d;
	st_checks_free(both, 2);
}

static void test_classify(void)
{
	st_check_outcome pass = {.status = ST_CHECK_PASS}, fail = {.status = ST_CHECK_FAIL},
			 inv = {.status = ST_CHECK_INVALID}, nr = {.status = ST_CHECK_NOT_RUN};
	struct {
		const st_check_outcome *pre, *post;
		st_check_class want;
	} cases[] = {
		{&fail, &pass, ST_CLASS_FIXED},        {&pass, &pass, ST_CLASS_STABLE},
		{&pass, &fail, ST_CLASS_REGRESSED},    {&fail, &fail, ST_CLASS_STILL_FAILING},
		{&inv, &pass, ST_CLASS_INVALID},       {&pass, &inv, ST_CLASS_INVALID},
		{&nr, &pass, ST_CLASS_NOT_RUN},        {&fail, &nr, ST_CLASS_NOT_RUN},
		{&nr, &inv, ST_CLASS_INVALID},
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(cases); i++)
		CHECK(st_judge_classify(cases[i].pre, cases[i].post) == cases[i].want);
	CHECK(!strcmp(st_judge_check_class_name(ST_CLASS_STILL_FAILING), "still-failing"));
	CHECK(!strcmp(st_judge_check_class_name(ST_CLASS_NOT_RUN), "not-run"));
}

static void test_render_checks(void)
{
	st_check_result *r = st_xcalloc(5, sizeof *r);
	r[0] = (st_check_result){mk_check("c1", "short text", "echo a", "", 0, NULL),
				 mk_run(ST_CHECK_PASS, 0, "'a'\n", NULL, NULL),
				 mk_run(ST_CHECK_PASS, 0, "'a'\n", NULL, NULL), ST_CLASS_STABLE};
	r[1] = (st_check_result){
		mk_check("c2", "boundary", "python3 -c 'print(1)'", "11 chars, so 2", 0, "2"),
		mk_run(ST_CHECK_FAIL, 0, "0\n", NULL, "stdout differs"),
		mk_run(ST_CHECK_FAIL, 0, "1\n", "warn\n", "stdout differs"), ST_CLASS_STILL_FAILING};
	r[2] = (st_check_result){mk_check("c3", "", "touch x", "", 0, NULL),
				 mk_run(ST_CHECK_PASS, 0, "'a'\n", NULL, NULL),
				 mk_run(ST_CHECK_INVALID, -1, NULL, NULL, "the check changed project files (x)"),
				 ST_CLASS_INVALID};
	r[3] = (st_check_result){mk_check("c4", "lower", "echo b", "", 0, "b"),
				 mk_run(ST_CHECK_PASS, 0, "b\n", NULL, NULL),
				 mk_run(ST_CHECK_FAIL, 1, "", NULL, "exit 1, expected 0; stdout differs"),
				 ST_CLASS_REGRESSED};
	r[4] = (st_check_result){mk_check("c5", "new", "echo c", "", 0, NULL),
				 mk_run(ST_CHECK_FAIL, 1, NULL, NULL, NULL),
				 mk_run(ST_CHECK_PASS, 0, "'a'\n", NULL, NULL), ST_CLASS_FIXED};
	st_buf ev = {0};
	st_judge_render_checks(r, 5, NULL, &ev);
	const char *e = ev.p ? ev.p : "";
	const char *still = strstr(e, "### c2 STILL-FAILING — boundary\n$ python3 -c 'print(1)'\nderivation: 11 chars, so 2\nexpected: exit 0, stdout \"2\"\npre :     fail, exit 0, stdout \"0\\n\" (stdout differs)\npost:     fail, exit 0, stdout \"1\\n\", stderr \"warn\\n\" (stdout differs)\n");
	const char *regressed = strstr(e, "### c4 REGRESSED — lower");
	const char *invalid = strstr(e, "### c3 INVALID");
	const char *fixed = strstr(e, "c5 FIXED — new — $ echo c\n");
	const char *stable = strstr(e, "c1 STABLE — short text — $ echo a\n");
	CHECK(regressed && still && invalid && fixed && stable);
	CHECK(regressed < still && still < invalid && invalid < fixed && fixed < stable);
	CHECK(strstr(e, "post:     invalid (the check changed project files (x))\n") != NULL);
	CHECK(strstr(e, "5 checks: 1 regressed, 1 still-failing, 1 invalid, 0 not-run, 1 fixed, 1 stable.") != NULL);
	if (!regressed || !still || !fixed || !stable)
		fprintf(stderr, "evidence:\n%s\n", e);
	st_buf ag = {0};
	st_judge_check_failures(r, 5, &ag);
	const char *a = ag.p ? ag.p : "";
	const char *a4 = strstr(a, "### c4 REGRESSED"), *a2 = strstr(a, "### c2 STILL-FAILING");
	CHECK(a4 && a2 && a4 < a2);
	CHECK(!strstr(a, "c1 ") && !strstr(a, "c3") && !strstr(a, "c5"));
	CHECK(strstr(a, "check <id> is defective because") != NULL);
	st_buf_reset(&ag);
	st_judge_check_failures(r, 1, &ag);
	st_judge_check_failures(r + 4, 1, &ag);
	CHECK(ag.n == 0); /* stable and fixed checks render nothing for the agent */
	st_buf_reset(&ev);
	st_judge_render_checks(NULL, 0, "no sandbox", &ev);
	CHECK(ev.p && strstr(ev.p, "Not run: no sandbox"));
	st_buf_reset(&ev);
	st_judge_render_checks(NULL, 0, NULL, &ev);
	CHECK(ev.p && strstr(ev.p, "0 checks: 0 regressed") && strstr(ev.p, "The verifier wrote no checks."));
	st_check_results_free(r, 5);
	/* bounded */
	st_check_result *many = st_xcalloc(24, sizeof *many);
	for (int i = 0; i < 24; i++) {
		char id[16];
		snprintf(id, sizeof id, "c%d", i);
		char *x = rep("x", 4000), *d = rep("d", 4000), *y = rep("y", 4000), *z = rep("z", 4000),
		     *w = rep("e", 4000);
		many[i] = (st_check_result){mk_check(id, "", x, d, 0, y),
					    mk_run(ST_CHECK_FAIL, 0, z, w, NULL),
					    mk_run(ST_CHECK_FAIL, 0, z, w, NULL), ST_CLASS_STILL_FAILING};
		free(x);
		free(d);
		free(y);
		free(z);
		free(w);
	}
	st_buf_reset(&ev);
	st_buf_reset(&ag);
	st_judge_render_checks(many, 24, NULL, &ev);
	st_judge_check_failures(many, 24, &ag);
	CHECK(ev.n <= (32 << 10) + 2048 && ag.n <= (16 << 10) + 2048);
	CHECK(strstr(ev.p, "detail omitted, the 32 KiB budget is used up]") != NULL);
	CHECK(strstr(ag.p, "STILL-FAILING: detail omitted for length]") != NULL);
	st_check_results_free(many, 24);
	st_buf_free(&ev);
	st_buf_free(&ag);
}

/* Same input as Go TestSurface. */
static void test_surface(void)
{
	const char *src = "import re\n"
			  "def slugify(text, sep=\"-\",\n"
			  "            max_len=None):\n"
			  "    \"\"\"Doc.\"\"\"\n"
			  "    return re.sub('x', sep, text)\n"
			  "class Cache:\n"
			  "    def get(self, key):\n"
			  "        return self.d[key]\n"
			  "func Parse(s string) (int, error) {\n"
			  "\treturn 0, nil\n"
			  "}\n"
			  "static int count(const char *s) {\n"
			  "    if (s) return 1;\n"
			  "    parser.add_argument('--json', action='store_true')\n"
			  "if __name__ == \"__main__\":\n"
			  "    main()\n";
	st_buf b = {0};
	st_judge_surface(&b, "m.py", src, strlen(src));
	const char *got = b.p ? b.p : "";
	static const char *const want[] = {
		"=== m.py\n",
		"     2\tdef slugify(text, sep=\"-\",\n     3\t            max_len=None):\n",
		"class Cache:",
		"def get(self, key):",
		"func Parse(s string) (int, error) {",
		"static int count(const char *s) {",
		"add_argument('--json'",
		"__name__",
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(want); i++)
		CHECK(strstr(got, want[i]) != NULL);
	static const char *const body[] = {"re.sub", "self.d[key]", "return 0, nil", "if (s)", "main()"};
	for (size_t i = 0; i < ST_ARRAY_LEN(body); i++)
		CHECK(!strstr(got, body[i]));
	st_buf_reset(&b);
	st_judge_surface(&b, "none.txt", "just text\n", 10);
	CHECK(b.n == 0);
	/* C-style rules: control keywords and lone identifiers are not
	 * declarations */
	const char *c = "if (x) {\nreturn (y);\nf(\nint main(void)\n";
	st_judge_surface(&b, "c.c", c, strlen(c));
	CHECK(b.p && !strstr(b.p, "if (x)") && !strstr(b.p, "return (y)") && !strstr(b.p, "     3\tf(") &&
	      strstr(b.p, "     4\tint main(void)\n"));
	st_buf_free(&b);
}

/* ---- the verifier request against a fake Anthropic server ---- */

static char *sse_ok(const char *tool, const char *args)
{
	st_buf d = {0}, b = {0};
	st_json_put_cstr(&d, args);
	st_buf_printf(&b,
		      "event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"model\":\"m\",\"usage\":{\"input_tokens\":7,\"output_tokens\":1}}}\n\n"
		      "event: content_block_start\ndata: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"tool_use\",\"id\":\"v\",\"name\":\"%s\",\"input\":{}}}\n\n"
		      "event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":%s}}\n\n"
		      "event: content_block_stop\ndata: {\"type\":\"content_block_stop\",\"index\":0}\n\n"
		      "event: message_delta\ndata: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"tool_use\"},\"usage\":{\"output_tokens\":9}}\n\n"
		      "event: message_stop\ndata: {\"type\":\"message_stop\"}\n\n",
		      tool, d.p);
	st_buf r = {0};
	st_buf_printf(&r, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s",
		      b.n, b.p);
	st_buf_free(&d);
	st_buf_free(&b);
	return r.p;
}

struct vres {
	st_loop *loop;
	int calls;
	size_t n_ok, n_bad;
	bool null_first, hi_second;
	char err[600];
	int64_t out_tokens;
};

static void verified(void *ud, const st_check *ok, size_t n_ok, const st_check_result *bad,
		     size_t n_bad, const st_done *done, const char *err)
{
	struct vres *v = ud;
	v->calls++;
	v->n_ok = n_ok;
	v->n_bad = n_bad;
	v->null_first = n_ok > 0 && !ok[0].expect_stdout;
	v->hi_second = n_ok > 1 && ok[1].expect_stdout && !strcmp(ok[1].expect_stdout, "hi");
	snprintf(v->err, sizeof v->err, "%s", err ? err : "");
	v->out_tokens = done ? done->usage.output_tokens : -1;
	st_loop_stop(v->loop);
}

static void stop_loop(st_loop *l, void *ud)
{
	st_loop_stop(l);
}

static void test_spec_checks_request(void)
{
	st_buf s = {0};
	st_judge_verifier_schema(&s);
	st_arena *a = st_arena_new(4096);
	CHECK(st_json_parse(a, s.p, s.n) != NULL);
	static const char *const banned[] = {"maxItems", "maxLength", "minLength", "minimum", "maximum"};
	for (size_t i = 0; i < ST_ARRAY_LEN(banned); i++)
		CHECK(!strstr(s.p, banned[i])); /* strict tool schemas reject them */
	st_arena_free(a);
	st_buf_free(&s);
	static const char *const sys[] = {"runs every check twice",
					  "Never run the project's test suite or any test runner",
					  "print(repr(m.f(...)))", "just below it and just above it"};
	for (size_t i = 0; i < ST_ARRAY_LEN(sys); i++)
		CHECK(strstr(st_judge_verifier_system, sys[i]) != NULL);
	static const char *const jsys[] = {"regressed (passed before the change, fails after)",
					   "still-failing (fails before and after)",
					   "Never fail the agent solely because of a defective check",
					   "Address every dispute by check id"};
	for (size_t i = 0; i < ST_ARRAY_LEN(jsys); i++)
		CHECK(strstr(st_judge_system, jsys[i]) != NULL);

	char *ok = sse_ok("spec_checks",
			  "{\"checks\":[{\"id\":\"a\",\"requirement\":\"r\",\"command\":\"true\",\"derivation\":\"\",\"expect_exit\":0,\"expect_stdout\":null},"
			  "{\"id\":\"b\",\"requirement\":\"r\",\"command\":\"echo hi\",\"derivation\":\"\",\"expect_exit\":0,\"expect_stdout\":\"hi\"}]}");
	char *none = sse_ok("other", "{}");
	fake_server srv = {.nresp = 2};
	srv.resp[0] = FS(ok, 0, 0, false);
	srv.resp[1] = FS(none, 0, 0, false);
	CHECK(fs_start(&srv) == 0);
	static char url[64];
	static st_config conf;
	snprintf(url, sizeof url, "http://127.0.0.1:%d", srv.port);
	conf = *st_config_current();
	conf.providers.anthropic = url;
	st_config_set_current(&conf);
	setenv("STING_ANTHROPIC_API_KEY", "k", 1);
	st_judge_files f = {0};
	st_buf_puts(&f.pre, "=== a.py (1 lines)\n     1\t\"\"\"spec\"\"\"\n");
	st_buf_puts(&f.surface, "=== a.py\n     3\tdef f(x):\n");
	f.new_paths = st_xcalloc(1, sizeof *f.new_paths);
	f.new_paths[0] = sdup("b.py");
	f.n_new = 1;
	st_loop *l = st_loop_new();
	struct vres v = {.loop = l};
	st_verifier_call *c = st_judge_spec_checks(l, "anthropic/m", "do it", 5, "/proj", &f, verified, &v);
	CHECK(c != NULL);
	st_loop_timer(l, 10LL * 1000000000, stop_loop, NULL);
	st_loop_run(l);
	CHECK(v.calls == 1 && !v.err[0] && v.n_ok == 2 && v.n_bad == 0 && v.null_first && v.hi_second);
	CHECK(v.out_tokens == 9);
	const char *req = srv.req[0] ? srv.req[0] : "";
	CHECK(strstr(req, "\"tool_choice\":{\"type\":\"tool\",\"name\":\"spec_checks\"}") != NULL);
	CHECK(strstr(req, "\"strict\":true") && !strstr(req, "cache_control"));
	CHECK(strstr(req, "You write executable specification checks") != NULL);
	CHECK(strstr(req, "Record the specification checks the harness will run on the project before and after the change.") != NULL);
	static const char *const prompt[] = {"do it", "/proj (every command runs here)",
					     "\\\"\\\"\\\"spec\\\"\\\"\\\"", "b.py", "def f(x):"};
	for (size_t i = 0; i < ST_ARRAY_LEN(prompt); i++)
		CHECK(strstr(req, prompt[i]) != NULL);
	/* a missing tool call is an error */
	v = (struct vres){.loop = l};
	c = st_judge_spec_checks(l, "anthropic/m", "do it", 5, "/proj", &f, verified, &v);
	CHECK(c != NULL);
	st_loop_run(l);
	CHECK(v.calls == 1 && strstr(v.err, "verifier returned no spec_checks call"));
	/* no model: refused up front */
	CHECK(st_judge_spec_checks(l, "", "x", 1, "/p", &f, verified, &v) == NULL);
	/* parse: bad shapes are errors, null fields are empty */
	st_check *pc;
	size_t pn;
	static const char *const good = "{\"checks\":[{\"id\":null,\"expect_exit\":3}]}";
	CHECK(st_judge_parse_checks(good, strlen(good), &pc, &pn) == 0);
	CHECK(pn == 1 && !strcmp(pc[0].command, "") && pc[0].expect_exit == 3 && !pc[0].expect_stdout);
	st_checks_free(pc, pn);
	static const char *const bad[] = {"{\"checks\":[{\"expect_exit\":1.5}]}", "[1]",
					  "{\"checks\":3}", "{\"checks\":[{\"command\":2}]}"};
	for (size_t i = 0; i < ST_ARRAY_LEN(bad); i++)
		CHECK(st_judge_parse_checks(bad[i], strlen(bad[i]), &pc, &pn) < 0);
	st_loop_free(l);
	fs_stop(&srv);
	free(ok);
	free(none);
	st_judge_files_free(&f);
}

int main(void)
{
	test_added();
	test_minimal();
	test_large_edit();
	test_scan();
	test_schema();
	test_decide();
	test_unified();
	test_collect();
	test_numbered_whole_line_caps();
	test_bound_checks();
	test_compare();
	test_classify();
	test_render_checks();
	test_surface();
	test_spec_checks_request();
	if (failures) {
		fprintf(stderr, "test_judge: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_judge: ok");
	return 0;
}
