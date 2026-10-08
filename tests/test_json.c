/* test_json.c - strict parser boundaries, writer escaping, base64, st_jw. */
#include "sting/json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c)                                                                          \
	do {                                                                              \
		if (!(c)) {                                                               \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                                       \
		}                                                                         \
	} while (0)

static st_json *parse(st_arena *a, const char *s)
{
	return st_json_parse(a, s, strlen(s));
}

static void test_reject(void)
{
	static const char *bad[] = {
		"", " ", "{", "[1,]", "{\"a\":1,}", "[01]", "-", "1.", ".5", "1e", "+1", "NaN", "tru", "nul",
		"\"\\x\"", "\"a\nb\"", "\"\\u12g4\"", "{\"a\" 1}", "{1:2}", "[1 2]", "1 2", "\"abc",
		"{\"a\":1,\"a\":2}", "/*c*/1", "\"\xc3\x28\"", "\"\xe0\x80\x80\"", "\"\xed\xa0\x80\"",
		"\"\xf4\x90\x80\x80\"", "\"\xff\"", "[1]x", "'a'",
	};
	st_arena *a = st_arena_new(0);
	for (size_t i = 0; i < ST_ARRAY_LEN(bad); i++) {
		st_json *v = parse(a, bad[i]);
		if (v)
			fprintf(stderr, "accepted invalid JSON #%zu: %s\n", i, bad[i]);
		CHECK(v == NULL);
	}
	/* Embedded NUL byte outside a string. */
	CHECK(st_json_parse(a, "[1,\0 2]", 7) == NULL);
	st_arena_free(a);
}

static void test_accept(void)
{
	st_arena *a = st_arena_new(0);
	st_json *v = parse(a, " {\"a\" : [1, -2.5e+3, true, false, null, \"x\\u00e9\\ud83d\\ude00\"], \"b\":{}} ");
	CHECK(v && v->type == ST_JSON_OBJECT && v->n == 2);
	st_json *arr = st_json_get(v, "a");
	CHECK(arr && arr->type == ST_JSON_ARRAY && arr->n == 6);
	CHECK(arr->child->is_int && arr->child->i == 1);
	CHECK(!arr->child->next->is_int && !strcmp(arr->child->next->s, "-2.5e+3"));
	CHECK(!strcmp(arr->child->next->next->next->next->next->s, "x\xc3\xa9\xf0\x9f\x98\x80"));
	CHECK(st_json_get(v, "b")->type == ST_JSON_OBJECT && st_json_get(v, "b")->n == 0);
	CHECK(st_json_get(v, "zz") == NULL);
	/* raw spans */
	CHECK(arr->raw_n == strlen("[1, -2.5e+3, true, false, null, \"x\\u00e9\\ud83d\\ude00\"]"));

	/* Lone surrogates decode to U+FFFD, a broken pair keeps the low half separate. */
	v = parse(a, "\"\\ud800x\\udc00\"");
	CHECK(v && !strcmp(v->s, "\xef\xbf\xbdx\xef\xbf\xbd"));
	/* \u0000 inside strings keeps its length. */
	v = parse(a, "\"a\\u0000b\"");
	CHECK(v && v->n == 3 && v->s[1] == '\0');

	/* int64 bounds */
	v = parse(a, "[9223372036854775807,-9223372036854775808,9223372036854775808,-0]");
	CHECK(v && v->child->is_int && v->child->i == INT64_MAX);
	CHECK(v->child->next->is_int && v->child->next->i == INT64_MIN);
	CHECK(!v->child->next->next->is_int);
	CHECK(v->child->next->next->next->is_int && v->child->next->next->next->i == 0);
	st_arena_free(a);
}

static void test_dups_large(void)
{
	st_buf b = {0};
	st_buf_putc(&b, '{');
	for (int i = 0; i < 100; i++)
		st_buf_printf(&b, "%s\"k%d\":%d", i ? "," : "", i, i);
	st_buf_puts(&b, ",\"k57\":0}");
	st_arena *a = st_arena_new(0);
	CHECK(st_json_parse(a, b.p, b.n) == NULL);
	CHECK(strstr(st_errmsg(), "duplicate key \"k57\"") != NULL);
	b.p[b.n - 6] = '9'; /* "k99" -> still a dup; change to new key */
	b.n = 0;
	st_buf_putc(&b, '{');
	for (int i = 0; i < 100; i++)
		st_buf_printf(&b, "%s\"k%d\":%d", i ? "," : "", i, i);
	st_buf_putc(&b, '}');
	st_json *v = st_json_parse(a, b.p, b.n);
	CHECK(v && v->n == 100);
	int64_t x = 0;
	CHECK(st_json_get_int(v, "k42", &x) == 0 && x == 42);
	st_arena_free(a);
	st_buf_free(&b);
}

static void test_bounds(void)
{
	st_arena *a = st_arena_new(0);
	char deep[300];
	memset(deep, '[', 129);
	memset(deep + 129, ']', 129);
	CHECK(st_json_parse(a, deep, 258) == NULL);
	CHECK(strstr(st_errmsg(), "too deep") != NULL);
	CHECK(st_json_parse(a, deep + 1, 256) != NULL); /* 128 levels is the limit */
	CHECK(st_json_parse_opts(a, "[1,2,3]", 7, 8, 6) == NULL);
	CHECK(st_json_parse_opts(a, "[1,2,3]", 7, 8, 7) != NULL);
	st_arena_free(a);
}

static void test_writer(void)
{
	st_buf b = {0};
	const char in[] = "q\"b\\\b\f\n\r\t\x01\x1f<>&/\xc3\xa9\xe2\x80\xa8\xe2\x80\xa9\xff\xe2\x82";
	st_json_put_str(&b, in, sizeof in - 1);
	const char *want = "\"q\\\"b\\\\\\b\\f\\n\\r\\t\\u0001\\u001f<>&/\xc3\xa9\\u2028\\u2029\\ufffd\\ufffd\\ufffd\"";
	if (strcmp(b.p, want))
		fprintf(stderr, "got  %s\nwant %s\n", b.p, want);
	CHECK(!strcmp(b.p, want));

	/* write(parse(x)) is compact and re-escapes */
	st_arena *a = st_arena_new(0);
	st_json *v = parse(a, "{ \"a\" : [ 1 , 2.50 ] , \"s\" : \"\\u0041\\n\\/\" }");
	st_buf_reset(&b);
	st_json_write(&b, v);
	CHECK(!strcmp(b.p, "{\"a\":[1,2.50],\"s\":\"A\\n/\"}"));

	/* compact keeps string bytes verbatim, including escaped quotes and spaces */
	const char *raw = " { \"a b\" : \"x \\\" y\\u0041\" ,\n\t\"c\" : [ ] } ";
	st_buf_reset(&b);
	st_json_compact(&b, raw, strlen(raw));
	CHECK(!strcmp(b.p, "{\"a b\":\"x \\\" y\\u0041\",\"c\":[]}"));

	st_buf_reset(&b);
	st_json_put_int(&b, INT64_MIN);
	st_buf_putc(&b, ' ');
	st_json_put_uint(&b, UINT64_MAX);
	CHECK(!strcmp(b.p, "-9223372036854775808 18446744073709551615"));
	st_arena_free(a);
	st_buf_free(&b);
}

static void test_b64(void)
{
	static const struct { const char *in, *out; } v[] = {
		{"", ""}, {"f", "Zg=="}, {"fo", "Zm8="}, {"foo", "Zm9v"}, {"foob", "Zm9vYg=="}, {"\xff\xfe\xfd", "//79"},
	};
	st_buf b = {0};
	for (size_t i = 0; i < ST_ARRAY_LEN(v); i++) {
		st_buf_reset(&b);
		st_b64_encode(&b, (const uint8_t *)v[i].in, strlen(v[i].in));
		CHECK(!strcmp(b.p, v[i].out));
		uint8_t out[16];
		long n = st_b64_decode(v[i].out, strlen(v[i].out), out);
		CHECK(n == (long)strlen(v[i].in) && !memcmp(out, v[i].in, (size_t)n));
	}
	uint8_t out[16];
	CHECK(st_b64_decode("Zg=", 3, out) < 0);
	CHECK(st_b64_decode("Z=g=", 4, out) < 0);
	CHECK(st_b64_decode("Zm9v====", 8, out) < 0);
	CHECK(st_b64_decode("Zm 9", 4, out) < 0);
	CHECK(st_b64_decode("====", 4, out) < 0);
	st_buf_free(&b);
}

static void test_jw(void)
{
	st_buf b = {0};
	st_jw w;
	st_jw_init(&w, &b);
	st_jw_obj(&w);
	st_jw_key(&w, "a");
	st_jw_arr(&w);
	st_jw_int(&w, 1);
	st_jw_obj(&w);
	st_jw_end_obj(&w);
	st_jw_cstr(&w, "x:");
	st_jw_arr(&w);
	st_jw_end_arr(&w);
	st_jw_end_arr(&w);
	st_jw_key(&w, "b");
	st_jw_bool(&w, true);
	st_jw_key(&w, "c");
	st_jw_raw(&w, "{ \"k\" : null }", 14);
	st_jw_key(&w, "d");
	st_jw_null(&w);
	st_jw_end_obj(&w);
	CHECK(!strcmp(b.p, "{\"a\":[1,{},\"x:\",[]],\"b\":true,\"c\":{\"k\":null},\"d\":null}"));
	st_arena *a = st_arena_new(0);
	CHECK(st_json_parse(a, b.p, b.n) != NULL);
	st_arena_free(a);
	st_buf_free(&b);
}

int main(void)
{
	test_reject();
	test_accept();
	test_dups_large();
	test_bounds();
	test_writer();
	test_b64();
	test_jw();
	if (failures) {
		fprintf(stderr, "test_json: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_json: ok");
	return 0;
}
