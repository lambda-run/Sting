/* test_toml.c - TOML decoder: positions, document API, float formatting,
 * tagged JSON, and the whole toml-test 1.1.0 file list (valid files are
 * compared with their .json under the toml-test comparator rules, invalid
 * files must be rejected). The suite part is skipped with a message when the
 * reference clone is missing. */
#include "sting/toml.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sting/json.h"

static int failures;
#define CHECK(c)                                                                          \
	do {                                                                              \
		if (!(c)) {                                                               \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                                       \
		}                                                                         \
	} while (0)

/* Tests run from the worktree root (worktrees/c); the clone lives in the
 * main checkout's reference/. STING_TOML_TEST_DIR overrides. */
#define SUITE_DEFAULT "../../reference/shell-config/repos/toml-lang__toml-test/tests"

static st_toml_table *parse(st_arena *a, const char *s, size_t n, st_toml_error *err)
{
	st_toml_table *t = NULL;
	if (st_toml_parse(a, s, n, &t, err) < 0)
		return NULL;
	return t;
}

static const st_toml_kv *get(const st_toml_table *t, const char *k)
{
	return st_toml_get(t, k, strlen(k));
}

static void test_api_positions(void)
{
	st_toml_error err;
	/* é is not a bare-key character; error columns count code points. */
	st_arena *a = st_arena_new(0);
	CHECK(parse(a, "a = 1\n  é = 2\n", strlen("a = 1\n  é = 2\n"), &err) == NULL);
	CHECK(err.line == 2 && err.col == 3);
	CHECK(parse(a, "\"é\" = 1 x\n", strlen("\"é\" = 1 x\n"), &err) == NULL);
	CHECK(err.line == 1 && err.col == 9);
	st_arena_free(a);

	a = st_arena_new(0);
	const char *doc = "# c\n"
	      "title = \"h\\u00e9\"\n"
	      "[srv]\n"
	      "  \"é\".port = 8080\n"
	      "list = [1,\n  2.5]\n"
	      "[[aot]]\n"
	      "x = 1979-05-27T07:32:00.1234567891-07:30\n"
	      "\"k\\u0000z\" = 'nul'\n";
	st_toml_table *t = parse(a, doc, strlen(doc), &err);
	CHECK(t != NULL);
	if (!t) {
		fprintf(stderr, "%d:%d: %s\n", err.line, err.col, err.msg);
		st_arena_free(a);
		return;
	}
	/* insertion order and positions */
	CHECK(t->n == 3);
	CHECK(t->items[0].key_len == 5 && memcmp(t->items[0].key, "title", 5) == 0);
	CHECK(t->items[1].key_len == 3 && memcmp(t->items[1].key, "srv", 3) == 0);
	const st_toml_kv *title = get(t, "title");
	CHECK(title && title->key_pos.line == 2 && title->key_pos.col == 1);
	CHECK(title && title->value.type == ST_TOML_STRING && title->value.pos.line == 2 && title->value.pos.col == 9);
	CHECK(title && title->value.u.str.n == 3 && memcmp(title->value.u.str.p, "h\xc3\xa9", 3) == 0);
	const st_toml_kv *srv = get(t, "srv");
	CHECK(srv && srv->value.type == ST_TOML_TABLE);
	const st_toml_kv *ea = srv ? get(srv->value.u.tab, "\xc3\xa9") : NULL;
	CHECK(ea && ea->value.type == ST_TOML_TABLE);
	const st_toml_kv *port = ea ? get(ea->value.u.tab, "port") : NULL;
	CHECK(port && port->key_pos.line == 4 && port->key_pos.col == 7);
	CHECK(port && port->value.type == ST_TOML_INTEGER && port->value.u.i == 8080);
	CHECK(port && port->value.pos.line == 4 && port->value.pos.col == 14);
	const st_toml_kv *list = srv ? get(srv->value.u.tab, "list") : NULL;
	CHECK(list && list->value.type == ST_TOML_ARRAY && list->value.u.arr->n == 2);
	if (list && list->value.u.arr->n == 2) {
		const st_toml_value *v = &list->value.u.arr->items[1];
		CHECK(v->type == ST_TOML_FLOAT && v->u.f == 2.5 && v->pos.line == 6 && v->pos.col == 3);
	}
	const st_toml_kv *aot = get(t, "aot");
	CHECK(aot && aot->value.type == ST_TOML_ARRAY && aot->value.u.arr->n == 1);
	if (aot && aot->value.u.arr->n == 1) {
		const st_toml_table *el = aot->value.u.arr->items[0].u.tab;
		const st_toml_kv *x = get(el, "x");
		CHECK(x && x->value.type == ST_TOML_DATETIME);
		if (x) {
			const st_toml_datetime *d = &x->value.u.dt;
			CHECK(d->year == 1979 && d->month == 5 && d->day == 27 && d->hour == 7 && d->minute == 32 && d->second == 0);
			CHECK(d->frac_len == 9 && memcmp(d->frac, "123456789", 9) == 0);
			CHECK(d->zone == '-' && d->offset_min == 7 * 60 + 30);
		}
		const st_toml_kv *nul = st_toml_get(el, "k\0z", 3);
		CHECK(nul && nul->key_pos.line == 9 && nul->key_pos.col == 1);
	}
	st_buf b = {0};
	st_toml_tagged_json(t, &b);
	const char *want = "{\"aot\":[{\"k\\u0000z\":{\"type\":\"string\",\"value\":\"nul\"},"
			   "\"x\":{\"type\":\"datetime\",\"value\":\"1979-05-27T07:32:00.123456789-07:30\"}}],"
			   "\"srv\":{\"list\":[{\"type\":\"integer\",\"value\":\"1\"},{\"type\":\"float\",\"value\":\"2.5\"}],"
			   "\"é\":{\"port\":{\"type\":\"integer\",\"value\":\"8080\"}}},"
			   "\"title\":{\"type\":\"string\",\"value\":\"hé\"}}";
	CHECK(b.n == strlen(want) && memcmp(b.p, want, b.n) == 0);
	if (b.n != strlen(want) || memcmp(b.p, want, b.n) != 0)
		fprintf(stderr, "got  %s\nwant %s\n", b.p, want);
	st_buf_free(&b);
	st_arena_free(a);
}

static void test_errors(void)
{
	static const struct {
		const char *doc;
		int line, col;
		const char *msg;
	} cases[] = {
		{"a = 1\na = 2\n", 2, 1, "duplicate key \"a\""},
		{"a = \"x\n", 1, 7, "unterminated string"},
		{"[a]\n[a]\n", 2, 2, "table \"a\" is already defined"},
		{"a = 1\r\n\r", 2, 1, "carriage return not followed by line feed"},
		{"x = [[[1]]] \x01", 1, 13, "control character U+0001 is not allowed"},
		{"\xEF\xBB\xBF" "a = \xEF\xBB\xBF", 1, 5, "byte order mark is only allowed at the start of the document"},
		{"a.b = 1\n\"\\u00e9\" = 'x'\n\"é\" = 2\n", 3, 1, "duplicate key \"é\""},
		{"s = \"\\uD800\"", 1, 6, "\\uD800 is not a Unicode scalar value"},
		{"s = \"\\q\"", 1, 6, "invalid escape sequence \\q"},
		{"s = \"\"\"a\\  x\"\"\"", 1, 9, "invalid escape sequence: backslash followed by space"},
		{"n = 0x8000000000000000", 1, 5, "integer \"0x8000000000000000\" out of range"},
		{"f = 1e400", 1, 5, "float \"1e400\" out of range"},
		{"d = 2100-02-29", 1, 5, "invalid date-time \"2100-02-29\""},
		{"a = {b = 1}\na.c = 2", 2, 1, "cannot extend inline table \"a\""},
		{"[t]\nx = 1\n[u]\n[t.x.y]", 4, 4, "key \"x\" is not a table"},
		{"[[a]]\n[a]", 2, 2, "table \"a\" is already defined as an array of tables"},
		{"a = []\n[[a]]", 2, 3, "cannot append to static array \"a\""},
		{"[a.b]\n[a]\nb.c = 1", 3, 1, "cannot extend table \"b\" with dotted keys"},
		{"[a\n", 1, 3, "expected ']' at end of table header, found newline"},
		{"a = \n", 1, 5, "expected value, found newline"},
		{"a = 1 b = 2", 1, 7, "expected newline or end of file, found 'b'"},
		{"a = [1 2]", 1, 8, "expected ',' or ']' in array, found '2'"},
		{"é = 1", 1, 1, "expected key, found 'é'"},
	};
	st_arena *a = st_arena_new(0);
	st_toml_error err;
	for (size_t i = 0; i < ST_ARRAY_LEN(cases); i++) {
		CHECK(parse(a, cases[i].doc, strlen(cases[i].doc), &err) == NULL);
		bool ok = err.line == cases[i].line && err.col == cases[i].col && strcmp(err.msg, cases[i].msg) == 0;
		if (!ok)
			fprintf(stderr, "case %zu: got %d:%d: %s\n", i, err.line, err.col, err.msg);
		CHECK(ok);
	}
	/* depth: 128 nested arrays parse, 129 fail at the 129th '['. */
	char deep[300];
	memcpy(deep, "a=", 2);
	for (int d = 128; d <= 129; d++) {
		size_t n = 2;
		for (int i = 0; i < d; i++)
			deep[n++] = '[';
		for (int i = 0; i < d; i++)
			deep[n++] = ']';
		st_toml_table *t = parse(a, deep, n, &err);
		CHECK((t != NULL) == (d == 128));
		if (d == 129)
			CHECK(err.line == 1 && err.col == 2 + 129);
	}
	/* NUL in input is an error, not a terminator */
	CHECK(parse(a, "a = 1\0", 6, &err) == NULL);
	/* int64 bounds */
	const char *lim = "a = -9223372036854775808\nb = 9223372036854775807\n";
	st_toml_table *t = parse(a, lim, strlen(lim), &err);
	CHECK(t && get(t, "a")->value.u.i == INT64_MIN && get(t, "b")->value.u.i == INT64_MAX);
	CHECK(parse(a, "a = 9223372036854775808", 23, &err) == NULL);
	CHECK(parse(a, "a = 0x8000000000000000", 22, &err) == NULL);
	st_arena_free(a);
}

static void test_float_format(void)
{
	static const struct {
		double v;
		const char *s;
	} cases[] = {
		{0.0, "0"}, {-0.0, "-0"}, {1.0, "1"}, {300, "300"}, {0.03, "0.03"}, {1e6, "1e+06"},
		{123456, "123456"}, {1234567, "1.234567e+06"}, {1e-4, "0.0001"}, {1e-5, "1e-05"},
		{0.1, "0.1"}, {1.0 / 3, "0.3333333333333333"}, {5e-324, "5e-324"},
		{1.7976931348623157e308, "1.7976931348623157e+308"}, {1e100, "1e+100"}, {-2.5e-7, "-2.5e-07"},
		{9007199254740993.0, "9.007199254740992e+15"}, {2.2250738585072014e-308, "2.2250738585072014e-308"},
		{INFINITY, "inf"}, {-INFINITY, "-inf"}, {NAN, "nan"},
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(cases); i++) {
		st_buf b = {0};
		st_toml_format_float(cases[i].v, &b);
		if (strcmp(b.p, cases[i].s) != 0)
			fprintf(stderr, "format_float: got %s want %s\n", b.p, cases[i].s);
		CHECK(strcmp(b.p, cases[i].s) == 0);
		st_buf_free(&b);
	}
	/* round-trip on a spread of doubles */
	uint64_t x = 0x9E3779B97F4A7C15u;
	for (int i = 0; i < 20000; i++) {
		x ^= x << 13;
		x ^= x >> 7;
		x ^= x << 17;
		double v;
		memcpy(&v, &x, sizeof v);
		if (!isfinite(v))
			continue;
		st_buf b = {0};
		st_toml_format_float(v, &b);
		CHECK(strtod(b.p, NULL) == v);
		st_buf_free(&b);
	}
}

/* ---------- suite ---------- */

static char *slurp(const char *path, size_t *n)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	st_buf b = {0};
	char chunk[8192];
	size_t got;
	while ((got = fread(chunk, 1, sizeof chunk, f)) > 0)
		st_buf_put(&b, chunk, got);
	fclose(f);
	*n = b.n;
	return b.p ? b.p : st_xcalloc(1, 1);
}

/* Datetime as comparable text: separator/Z normalised, fraction trailing
 * zeros dropped, offset folded into a UTC instant (minutes since epoch
 * + seconds text) when present. */
static int64_t days_from_civil(int64_t y, int m, int d)
{
	y -= m <= 2;
	int64_t era = (y >= 0 ? y : y - 399) / 400;
	int64_t yoe = y - era * 400;
	int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
	int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + doe - 719468;
}

static void norm_dt(const char *s, size_t n, st_buf *out)
{
	/* parse via the decoder itself on "x = <s>" after normalisation */
	char tmp[96];
	if (n >= sizeof tmp - 8) {
		st_buf_put(out, s, n);
		return;
	}
	memcpy(tmp, "x = ", 4);
	for (size_t i = 0; i < n; i++) {
		char c = s[i];
		tmp[4 + i] = (i == 10 && (c == ' ' || c == 't')) ? 'T' : c == 'z' ? 'Z' : c;
	}
	st_arena *a = st_arena_new(0);
	st_toml_error err;
	st_toml_table *t = parse(a, tmp, n + 4, &err);
	if (!t) {
		st_buf_put(out, s, n);
		st_arena_free(a);
		return;
	}
	const st_toml_value *v = &t->items[0].value;
	const st_toml_datetime *d = &v->u.dt;
	int fl = d->frac_len;
	while (fl > 0 && d->frac[fl - 1] == '0')
		fl--;
	if (v->type == ST_TOML_DATETIME) {
		int off = d->zone == '-' ? -d->offset_min : d->offset_min;
		int64_t mins = days_from_civil(d->year, d->month, d->day) * 1440 + d->hour * 60 + d->minute - off;
		st_buf_printf(out, "%lld:%02d.%.*s", (long long)mins, d->second, fl, d->frac);
	} else {
		st_buf_printf(out, "%d %04d-%02d-%02d %02d:%02d:%02d.%.*s", v->type, d->year, d->month, d->day, d->hour,
			      d->minute, d->second, fl, d->frac);
	}
	st_arena_free(a);
}

static bool match(const st_toml_value *v, const st_json *j, st_buf *path);

static const char *tname(st_toml_type t)
{
	static const char *names[] = {"string", "integer", "float", "bool", "datetime", "datetime-local", "date-local", "time-local"};
	return t < ST_TOML_ARRAY ? names[t] : "?";
}

static bool match_table(const st_toml_table *t, const st_json *j)
{
	if (j->type != ST_JSON_OBJECT || j->n != t->n)
		return false;
	for (const st_json *c = j->child; c; c = c->next) {
		const st_toml_kv *kv = st_toml_get(t, c->key, c->key_n);
		if (!kv || !match(&kv->value, c, NULL))
			return false;
	}
	return true;
}

static bool match(const st_toml_value *v, const st_json *j, st_buf *path)
{
	(void)path;
	if (v->type == ST_TOML_TABLE)
		return match_table(v->u.tab, j);
	if (v->type == ST_TOML_ARRAY) {
		if (j->type != ST_JSON_ARRAY || j->n != v->u.arr->n)
			return false;
		const st_json *c = j->child;
		for (size_t i = 0; i < v->u.arr->n; i++, c = c->next)
			if (!match(&v->u.arr->items[i], c, NULL))
				return false;
		return true;
	}
	if (j->type != ST_JSON_OBJECT || j->n != 2)
		return false;
	const st_json *jt = st_json_get(j, "type"), *jv = st_json_get(j, "value");
	if (!jt || !jv || jt->type != ST_JSON_STRING || jv->type != ST_JSON_STRING || strcmp(jt->s, tname(v->type)) != 0)
		return false;
	st_toml_value w = *v;
	st_buf got = {0};
	bool ok;
	if (v->type == ST_TOML_FLOAT) {
		st_toml_format_float(v->u.f, &got);
		bool gn = isnan(v->u.f), wn = jv->n >= 3 && strcmp(jv->s + jv->n - 3, "nan") == 0;
		if (gn || wn)
			ok = gn && wn;
		else if (strcmp(jv->s, "inf") == 0 || strcmp(jv->s, "+inf") == 0)
			ok = v->u.f == INFINITY;
		else if (strcmp(jv->s, "-inf") == 0)
			ok = v->u.f == -INFINITY;
		else
			ok = strtod(jv->s, NULL) == v->u.f;
	} else if (v->type >= ST_TOML_DATETIME) {
		st_buf want = {0};
		st_buf_put(&got, "", 0);
		/* render ours through the tagged JSON writer, then normalise both */
		st_toml_table one = {0};
		st_toml_kv kv = {.key = "x", .key_len = 1, .value = w};
		one.items = &kv;
		one.n = 1;
		st_buf js = {0};
		st_toml_tagged_json(&one, &js);
		const char *q = strstr(js.p, "\"value\":\"") + 9;
		norm_dt(q, (size_t)(strchr(q, '"') - q), &got);
		norm_dt(jv->s, jv->n, &want);
		ok = got.n == want.n && memcmp(got.p, want.p, got.n) == 0;
		st_buf_free(&js);
		st_buf_free(&want);
	} else {
		st_toml_table one = {0};
		st_toml_kv kv = {.key = "x", .key_len = 1, .value = w};
		one.items = &kv;
		one.n = 1;
		st_toml_tagged_json(&one, &got);
		st_buf want = {0};
		st_buf_puts(&want, "{\"x\":{\"type\":\"");
		st_buf_puts(&want, tname(v->type));
		st_buf_puts(&want, "\",\"value\":");
		size_t vstart = want.n;
		(void)vstart;
		/* compare decoded value text instead of escaping */
		const char *q = strstr(got.p, "\"value\":") + 8;
		st_arena *a = st_arena_new(0);
		st_json *parsed = st_json_parse(a, q, strlen(q) - 2);
		ok = parsed && parsed->type == ST_JSON_STRING && parsed->n == jv->n && memcmp(parsed->s, jv->s, jv->n) == 0;
		st_arena_free(a);
		st_buf_free(&want);
	}
	st_buf_free(&got);
	return ok;
}

static void test_suite(void)
{
	size_t ln;
	const char *suite = getenv("STING_TOML_TEST_DIR");
	if (!suite || !*suite)
		suite = SUITE_DEFAULT;
	char path[512];
	snprintf(path, sizeof path, "%s/files-toml-1.1.0", suite);
	char *list = slurp(path, &ln);
	if (!list) {
		printf("SKIP suite: %s not found (reference clone missing)\n", path);
		return;
	}
	int nvalid = 0, ninvalid = 0;
	char *save = NULL;
	for (char *f = strtok_r(list, "\n", &save); f; f = strtok_r(NULL, "\n", &save)) {
		size_t fl = strlen(f);
		if (fl < 5 || strcmp(f + fl - 5, ".toml") != 0)
			continue;
		snprintf(path, sizeof path, "%s/%s", suite, f);
		size_t n;
		char *doc = slurp(path, &n);
		CHECK(doc != NULL);
		if (!doc)
			continue;
		st_arena *a = st_arena_new(0);
		st_toml_error err;
		st_toml_table *t = parse(a, doc, n, &err);
		if (strncmp(f, "invalid/", 8) == 0) {
			ninvalid++;
			if (t)
				fprintf(stderr, "accepted invalid %s\n", f);
			CHECK(t == NULL);
		} else {
			nvalid++;
			if (!t) {
				fprintf(stderr, "rejected valid %s: %d:%d: %s\n", f, err.line, err.col, err.msg);
				CHECK(t != NULL);
			} else {
				snprintf(path + strlen(path) - 5, 6, ".json");
				size_t jn;
				char *js = slurp(path, &jn);
				st_json *j = js ? st_json_parse_opts(a, js, jn, 1024, ST_JSON_MAX_BYTES) : NULL;
				bool ok = j && match_table(t, j);
				if (!ok)
					fprintf(stderr, "mismatch %s\n", f);
				CHECK(ok);
				free(js);
			}
		}
		st_arena_free(a);
		free(doc);
	}
	free(list);
	printf("suite: %d valid, %d invalid files checked\n", nvalid, ninvalid);
	CHECK(nvalid == 218 && ninvalid == 494);
}

int main(void)
{
	test_api_positions();
	test_errors();
	test_float_format();
	test_suite();
	if (failures) {
		fprintf(stderr, "test_toml: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_toml: ok");
	return 0;
}
