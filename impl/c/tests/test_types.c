/* test_types.c - wire conformance with spec/vectors/envelopes.jsonl and the
 * decoder's rejection rules (spec/protocol.md section 1). */
#include "sting/json.h"
#include "sting/types.h"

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

static void test_vectors(void)
{
	FILE *f = fopen("../../spec/vectors/envelopes.jsonl", "r");
	CHECK(f != NULL);
	if (!f)
		return;
	char *line = NULL;
	size_t cap = 0;
	ssize_t n;
	int lines = 0;
	bool seen[ST_KIND__COUNT] = {0};
	st_buf out = {0};
	while ((n = getline(&line, &cap, f)) > 0) {
		lines++;
		st_envelope env;
		if (st_envelope_decode(line, (size_t)n, &env) < 0) {
			fprintf(stderr, "line %d: decode: %s\n", lines, st_errmsg());
			failures++;
			continue;
		}
		seen[env.kind] = true;
		st_buf_reset(&out);
		CHECK(st_envelope_encode(&env, &out) == 0);
		if (out.n != (size_t)n || memcmp(out.p, line, out.n)) {
			fprintf(stderr, "line %d differs:\n  in  %s  out %s", lines, line, out.p);
			failures++;
		}
		/* deep clone encodes identically and survives freeing the source */
		st_envelope *c = st_envelope_clone(&env);
		st_envelope_free(&env);
		st_buf_reset(&out);
		CHECK(st_envelope_encode(c, &out) == 0);
		CHECK(out.n == (size_t)n && !memcmp(out.p, line, out.n));
		/* st_envelope_new copies the body and stamps a fresh id/time */
		st_envelope *e = st_envelope_new(c->from, c->to, "op1", c->kind, &c->body);
		CHECK(e->id.n == ST_ID_LEN && e->time > 0 && e->op.n == 3);
		st_envelope_destroy(c);
		st_buf_reset(&out);
		CHECK(st_envelope_encode(e, &out) == 0);
		const char *body = strstr(out.p, ",\"body\":");
		const char *want = strstr(line, ",\"body\":");
		CHECK(body && want && !strcmp(body, want));
		st_envelope_destroy(e);
	}
	for (int k = 0; k < ST_KIND__COUNT; k++)
		if (!seen[k]) {
			fprintf(stderr, "kind %s not covered by vectors\n", st_kind_names[k]);
			failures++;
		}
	free(line);
	st_buf_free(&out);
	fclose(f);
}

static int decode_fails(const char *s, const char *needle)
{
	st_envelope env;
	if (st_envelope_decode(s, strlen(s), &env) == 0) {
		st_envelope_free(&env);
		fprintf(stderr, "accepted: %s\n", s);
		return 0;
	}
	if (needle && !strstr(st_errmsg(), needle)) {
		fprintf(stderr, "error [%s] lacks %s: %s\n", st_errmsg(), needle, s);
		return 0;
	}
	return 1;
}

static void test_reject(void)
{
	CHECK(decode_fails("{\"id\":\"1\",\"from\":{\"actor\":\"a\"},\"to\":{\"actor\":\"b\"},\"time\":1,"
			   "\"kind\":\"nope\",\"body\":{}}",
			   "unknown kind"));
	CHECK(decode_fails("{\"id\":\"1\",\"from\":{\"actor\":\"a\"},\"to\":{\"actor\":\"b\"},\"time\":1,"
			   "\"kind\":\"input\",\"body\":{\"text\":\"x\"},\"extra\":1}",
			   "unknown field \"extra\""));
	CHECK(decode_fails("{\"id\":\"1\",\"from\":{\"actor\":\"a\"},\"to\":{\"actor\":\"b\"},\"time\":1,"
			   "\"kind\":\"input\",\"body\":{\"text\":\"x\",\"Text\":\"y\"}}",
			   "unknown field \"Text\""));
	CHECK(decode_fails("{\"id\":\"1\",\"from\":{\"actor\":\"a\",\"x\":1},\"to\":{\"actor\":\"b\"},\"time\":1,"
			   "\"kind\":\"input\",\"body\":{}}",
			   "unknown field \"x\""));
	CHECK(decode_fails("{\"id\":\"1\",\"time\":1,\"kind\":\"judge.req\",\"body\":{\"rubric\":{\"name\":\"r\","
			   "\"criteria\":[{\"id\":\"a\",\"bogus\":true}]}}}",
			   "unknown field \"bogus\""));
	CHECK(decode_fails("{\"id\":\"1\",\"time\":1,\"kind\":\"input\"}", "missing body"));
	CHECK(decode_fails("{\"id\":\"1\",\"time\":1,\"body\":{}}", "missing kind"));
	CHECK(decode_fails("{\"id\":\"1\",\"time\":1.5,\"kind\":\"input\",\"body\":{}}", "time"));
	CHECK(decode_fails("{\"id\":\"1\",\"time\":1,\"kind\":\"pty.resize\",\"body\":{\"rows\":70000}}", "uint16"));
	CHECK(decode_fails("{\"id\":\"1\",\"time\":1,\"kind\":\"pty.in\",\"body\":{\"data\":\"!!\"}}", "base64"));
	CHECK(decode_fails("{\"id\":\"1\",\"time\":1,\"kind\":\"input\",\"body\":{\"text\":1}}", "string"));
	CHECK(decode_fails("{\"id\":\"1\",\"time\":1,\"kind\":\"input\",\"body\":{},\"id\":\"2\"}", "duplicate"));
	CHECK(decode_fails("[]", "expected object"));

	/* Oversized line is rejected before parsing. */
	size_t big = ST_MAX_LINE + 1;
	char *s = malloc(big);
	memset(s, ' ', big);
	st_envelope env;
	CHECK(st_envelope_decode(s, big, &env) < 0 && strstr(st_errmsg(), "limit"));
	free(s);
}

static void test_encode_rules(void)
{
	/* nil vs empty slices/bytes, omitempty, escaping, uint64 inc */
	st_str cmds[1] = {{"x", 1}};
	st_routed r = {.text = {"a\x01\xe2\x80\xa8<&>\xff", 9}, .route = {"llm", 3}, .reason = {"r", 1},
		       .commands = cmds, .n_commands = 0};
	st_envelope e = {.id = {"i", 1}, .from = {{"a", 1}, UINT64_MAX}, .to = {{"", 0}, 0}, .time = -5,
			 .kind = ST_KIND_ROUTE};
	e.body.route = r;
	st_buf b = {0};
	CHECK(st_envelope_encode(&e, &b) == 0);
	const char *want = "{\"id\":\"i\",\"from\":{\"actor\":\"a\",\"inc\":18446744073709551615},\"to\":{\"actor\":\"\"},"
			   "\"time\":-5,\"kind\":\"route\",\"body\":{\"text\":\"a\\u0001\\u2028<&>\\ufffd\",\"route\":\"llm\","
			   "\"reason\":\"r\"}}\n";
	if (strcmp(b.p, want))
		fprintf(stderr, "got  %swant %s", b.p, want);
	CHECK(!strcmp(b.p, want));

	st_envelope d;
	CHECK(st_envelope_decode(b.p, b.n, &d) == 0);
	CHECK(d.from.inc == UINT64_MAX && d.time == -5);
	st_envelope_free(&d);

	/* nil members -> null; empty non-nil -> []; nil bytes -> null; empty bytes -> "" */
	st_envelope w = {.id = {"i", 1}, .kind = ST_KIND_WELCOME};
	st_buf_reset(&b);
	CHECK(st_envelope_encode(&w, &b) == 0);
	CHECK(strstr(b.p, "\"members\":null") != NULL);
	st_member none[1];
	w.body.welcome.members = none;
	st_buf_reset(&b);
	CHECK(st_envelope_encode(&w, &b) == 0);
	CHECK(strstr(b.p, "\"members\":[]") != NULL);
	CHECK(st_envelope_decode(b.p, b.n, &d) == 0);
	CHECK(d.body.welcome.members != NULL && d.body.welcome.n_members == 0);
	st_buf_reset(&b);
	CHECK(st_envelope_encode(&d, &b) == 0 && strstr(b.p, "\"members\":[]"));
	st_envelope_free(&d);

	st_envelope p = {.id = {"i", 1}, .kind = ST_KIND_PTY_OUTPUT};
	st_buf_reset(&b);
	CHECK(st_envelope_encode(&p, &b) == 0 && strstr(b.p, "\"data\":null"));
	p.body.pty_output.data.p = (uint8_t *)"";
	st_buf_reset(&b);
	CHECK(st_envelope_encode(&p, &b) == 0 && strstr(b.p, "\"data\":\"\""));

	/* tool args: embedded compact, null when empty; decode compacts */
	const char *in = "{\"id\":\"i\",\"from\":{\"actor\":\"\"},\"to\":{\"actor\":\"\"},\"time\":0,\"kind\":\"llm.tool\","
			 "\"body\":{\"call_id\":\"c\",\"name\":\"n\",\"args\":{ \"k\" : [ 1, \"a b\" ] }}}";
	CHECK(st_envelope_decode(in, strlen(in), &d) == 0);
	CHECK(d.body.tool_call.args.n && !strcmp(d.body.tool_call.args.p, "{\"k\":[1,\"a b\"]}"));
	st_envelope_free(&d);

	/* Oversized encodes fail and leave out untouched. */
	size_t big = ST_MAX_LINE;
	char *s = malloc(big);
	memset(s, 'a', big);
	st_envelope t = {.id = {"i", 1}, .kind = ST_KIND_INPUT};
	t.body.input.text = (st_str){s, big};
	st_buf_reset(&b);
	st_buf_puts(&b, "keep");
	CHECK(st_envelope_encode(&t, &b) < 0 && b.n == 4 && !strcmp(b.p, "keep"));
	free(s);
	st_buf_free(&b);
}

static void test_upstream_attempts(void)
{
	for (int kind = 0; kind < 2; kind++) {
		st_envelope source = {.id = {"i", 1}, .kind = kind ? ST_KIND_ERROR : ST_KIND_DONE};
		if (kind)
			source.body.error = (st_error){.code = {"upstream", 8}, .message = {"failed", 6}};
		else
			source.body.done = (st_done){.model = {"test/model", 10}, .stop = {"end_turn", 8},
						    .usage = {.input_tokens = 2, .output_tokens = 3}};
		st_upstream_attempts *counts = kind ? &source.body.error.upstream_attempts : &source.body.done.upstream_attempts;
		bool *present = kind ? &source.body.error.has_upstream_attempts : &source.body.done.has_upstream_attempts;
		*counts = (st_upstream_attempts){.generation = 2, .transport = 3, .control = 1, .failed = 1};
		st_buf wire = {0};
		CHECK(st_envelope_encode(&source, &wire) == 0);
		CHECK(!strstr(wire.p, "upstream_attempts")); /* no inference from nonzero memory */
		st_envelope decoded;
		CHECK(st_envelope_decode(wire.p, wire.n, &decoded) == 0);
		CHECK(kind ? !decoded.body.error.has_upstream_attempts : !decoded.body.done.has_upstream_attempts);
		st_envelope_free(&decoded);

		*present = true;
		st_envelope *owned = st_envelope_new(source.from, source.to, "op", source.kind, &source.body);
		counts->generation = 99;
		st_buf_reset(&wire);
		CHECK(st_envelope_encode(owned, &wire) == 0);
		CHECK(strstr(wire.p, "\"upstream_attempts\":{\"generation\":2,\"transport\":3,\"control\":1,\"failed\":1}"));
		CHECK(st_envelope_decode(wire.p, wire.n, &decoded) == 0);
		st_envelope *copy = st_envelope_clone(&decoded);
		st_envelope_free(&decoded);
		st_envelope_destroy(owned);
		memset(wire.p, 'x', wire.n); /* neither decoded nor cloned values point into source JSON */
		const st_upstream_attempts *retained = kind ? &copy->body.error.upstream_attempts : &copy->body.done.upstream_attempts;
		CHECK(kind ? copy->body.error.has_upstream_attempts : copy->body.done.has_upstream_attempts);
		CHECK(retained->generation == 2 && retained->transport == 3 && retained->control == 1 && retained->failed == 1);
		st_buf_reset(&wire);
		CHECK(st_envelope_encode(copy, &wire) == 0);
		CHECK(strstr(wire.p, "\"generation\":2"));
		st_envelope_destroy(copy);

		*counts = (st_upstream_attempts){0};
		st_buf_reset(&wire);
		CHECK(st_envelope_encode(&source, &wire) == 0);
		CHECK(strstr(wire.p, "\"upstream_attempts\":{\"generation\":0,\"transport\":0,\"control\":0,\"failed\":0}"));
		CHECK(st_envelope_decode(wire.p, wire.n, &decoded) == 0);
		CHECK(kind ? decoded.body.error.has_upstream_attempts : decoded.body.done.has_upstream_attempts);
		st_envelope_free(&decoded);
		st_buf_free(&wire);
	}
	const char *null_summary = "{\"kind\":\"error\",\"body\":{\"code\":\"upstream\",\"message\":\"failed\",\"upstream_attempts\":null}}";
	st_envelope e;
	CHECK(st_envelope_decode(null_summary, strlen(null_summary), &e) == 0);
	CHECK(!e.body.error.has_upstream_attempts);
	st_envelope_free(&e);
	CHECK(decode_fails("{\"kind\":\"llm.done\",\"body\":{\"upstream_attempts\":[]}}", "expected object"));
	CHECK(decode_fails("{\"kind\":\"error\",\"body\":{\"upstream_attempts\":{\"generation\":\"2\"}}}", "int64"));
	CHECK(decode_fails("{\"kind\":\"error\",\"body\":{\"upstream_attempts\":{\"estimated\":1}}}", "unknown field"));
}

static void test_ids(void)
{
	char a[ST_ID_LEN + 1], b[ST_ID_LEN + 1];
	st_new_id(a);
	for (int i = 0; i < 10000; i++) {
		st_new_id(b);
		CHECK(strlen(b) == ST_ID_LEN && strspn(b, "0123456789abcdef") == ST_ID_LEN);
		CHECK(memcmp(a, b, 16) < 0); /* strictly increasing clock part */
		memcpy(a, b, sizeof a);
	}
	st_kind k;
	CHECK(st_kind_parse("judge.verdict", 13, &k) == 0 && k == ST_KIND_VERDICT);
	CHECK(st_kind_parse("judge.verdic", 12, &k) < 0);
	CHECK(st_kind_parse("judge.verdictx", 14, &k) < 0);
}

int main(void)
{
	test_vectors();
	test_reject();
	test_encode_rules();
	test_upstream_attempts();
	test_ids();
	if (failures) {
		fprintf(stderr, "test_types: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_types: ok");
	return 0;
}
