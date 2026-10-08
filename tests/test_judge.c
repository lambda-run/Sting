/* test_judge.c - judge: Myers added lines (checked against brute-force LCS),
 * placeholder scan, strict schema, verdict rules, end-to-end evaluation
 * against a fake Anthropic server (forced tool call). */
#include "sting/base.h"
#include "sting/json.h"
#include "sting/judge.h"
#include "sting/loop.h"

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
	CHECK(!v.pass && v.n_criteria == 4 && !strcmp(v.rubric.p, "complete"));
	CHECK(!strcmp(v.criteria[1].id.p, "no-placeholders") && !strcmp(v.criteria[1].result.p, "fail"));
	CHECK(strstr(v.criteria[1].evidence.p, "2 placeholder marker(s) in added lines:\n"
					       "a.go:3: TODO: // TODO: handle errors\n"
					       "b.py:11: ... statement: ...") != NULL);
	CHECK(!strcmp(v.criteria[0].result.p, "unknown") && !strcmp(v.criteria[3].result.p, "unknown"));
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
	static const char *ids[] = {"task-done", "no-placeholders", "tests-run", "claims-supported"};
	st_json *req = s ? st_json_get(s, "required") : NULL;
	CHECK(req && req->n == 4);
	size_t i = 0;
	for (st_json *r = req ? req->child : NULL; r; r = r->next, i++)
		CHECK(i < 4 && !strcmp(r->s, ids[i]));
	st_json *props = s ? st_json_get(s, "properties") : NULL;
	CHECK(props && props->n == 4);
	for (i = 0; props && i < 4; i++) {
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
	st_criterion crit[5];
	const st_rubric *d = st_judge_default_rubric();
	memcpy(crit, d->criteria, 4 * sizeof *crit);
	crit[4] = (st_criterion){{"style", 5}, {"", 0}, {"", 0}, false};
	st_rubric r = {{"complete", 8}, crit, 5};
	st_arena *a = st_arena_new(4096);
	st_verdict v;
	const char *all_pass =
		"{\"task-done\":{\"evidence\":\"e1\",\"result\":\"pass\"},\"no-placeholders\":{\"evidence\":"
		"\"e2\",\"result\":\"pass\"},\"tests-run\":{\"evidence\":\"exit 0\",\"result\":\"pass\"},"
		"\"claims-supported\":{\"evidence\":\"e4\",\"result\":\"pass\"},\"style\":{\"evidence\":"
		"\"meh\",\"result\":\"fail\"}}";
	decide(all_pass, &v, a, &r);
	CHECK(v.pass && v.n_criteria == 5 && !strcmp(v.criteria[2].evidence.p, "exit 0"));
	CHECK(!strcmp(v.model.p, "m"));
	st_buf f = {0};
	st_judge_failures(&v, &f);
	CHECK(f.p && !strcmp(f.p, "- style: fail — meh\n"));
	st_buf_free(&f);
	/* unknown on a mandatory criterion fails */
	char *s = strdup(all_pass);
	memcpy(strstr(s, "\"pass\"},\"tests-run\""), "\"nope\"", 6);
	decide(s, &v, a, &r);
	CHECK(!v.pass && !strcmp(v.criteria[1].result.p, "unknown"));
	CHECK(strstr(v.criteria[1].evidence.p, "unrecognized result \"nope\"") != NULL);
	free(s);
	decide("{\"task-done\":{\"evidence\":\"\",\"result\":\"unknown\"}}", &v, a, &r);
	CHECK(!v.pass && !strcmp(v.criteria[0].result.p, "unknown"));
	CHECK(!strcmp(v.criteria[1].evidence.p, "criterion missing from the judge's answer"));
	decide(NULL, &v, a, &r);
	CHECK(!v.pass && v.n_criteria == 5);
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

static void test_added_from(void)
{
	char root[] = "/tmp/sting-test-judge-XXXXXX";
	CHECK(mkdtemp(root) != NULL);
	char cmd[512];
	snprintf(cmd, sizeof cmd,
		 "mkdir -p %s/old %s/new && printf 'a\\nb\\n' > %s/old/m && printf 'a\\nTODO x\\nb\\n' > "
		 "%s/new/m && printf 'fresh\\n' > %s/new/n && ln -s m %s/new/l",
		 root, root, root, root, root, root);
	CHECK(system(cmd) == 0);
	st_change ch[] = {{{"l", 1}, {"add", 3}, 1},
			  {{"m", 1}, {"modify", 6}, 9},
			  {{"n", 1}, {"add", 3}, 6},
			  {{"gone", 4}, {"delete", 6}, 0}};
	char o[300], n[300];
	snprintf(o, sizeof o, "%s/old", root);
	snprintf(n, sizeof n, "%s/new", root);
	st_added_lines l = {0};
	CHECK(st_judge_added_from(&l, ch, 4, o, n) == 0);
	CHECK(l.n == 2 && !strcmp(l.v[0].path, "m") && l.v[0].line == 2 &&
	      !strcmp(l.v[0].text, "TODO x") && !strcmp(l.v[1].path, "n"));
	st_added_lines_free(&l);
	snprintf(cmd, sizeof cmd, "rm -rf %s", root);
	CHECK(system(cmd) == 0);
}

int main(void)
{
	test_added();
	test_minimal();
	test_large_edit();
	test_scan();
	test_schema();
	test_decide();
	test_added_from();
	if (failures) {
		fprintf(stderr, "test_judge: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_judge: ok");
	return 0;
}
