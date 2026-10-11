/* test_sse.c - event-stream framing: line endings, fragmentation at every
 * byte boundary, comments, multi-line data, size bound, early stop. */
#include "sting/http.h"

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

typedef struct {
	st_buf log;
	int events;
	int stop_after;
} rec;

static int on_event(void *ud, const char *event, const char *data, size_t n)
{
	rec *r = ud;
	r->events++;
	st_buf_printf(&r->log, "[%s|", event);
	st_buf_put(&r->log, data, n);
	st_buf_puts(&r->log, "]");
	return r->stop_after && r->events >= r->stop_after ? 7 : 0;
}

/* Feed s split at every possible single boundary and byte by byte; all
 * must produce want. */
static void expect(const char *s, const char *want)
{
	size_t n = strlen(s);
	for (size_t cut = 0; cut <= n + 1; cut++) {
		rec r = {0};
		st_sse sse;
		st_sse_init(&sse, 1 << 16, on_event, &r);
		if (cut == n + 1) {
			for (size_t i = 0; i < n; i++)
				CHECK(st_sse_feed(&sse, s + i, 1) == 0);
		} else {
			CHECK(st_sse_feed(&sse, s, cut) == 0);
			CHECK(st_sse_feed(&sse, s + cut, n - cut) == 0);
		}
		const char *got = r.log.p ? r.log.p : "";
		if (strcmp(got, want)) {
			fprintf(stderr, "cut %zu: got %s want %s\n", cut, got, want);
			failures++;
			cut = n + 2;
		}
		st_buf_free(&r.log);
		st_sse_free(&sse);
	}
}

int main(void)
{
	/* Anthropic-style named events, LF */
	expect("event: message_start\ndata: {\"a\":1}\n\nevent: ping\ndata: {}\n\n",
	       "[message_start|{\"a\":1}][ping|{}]");
	/* CRLF and bare CR, CR LF split across feeds is one terminator */
	expect("data: x\r\n\r\ndata: y\r\rdata: z\n\n", "[message|x][message|y][message|z]");
	/* comments, id/retry ignored, multi-line data joined by \n, one space stripped */
	expect(": comment\nid: 7\nretry: 100\ndata:a\ndata:  b\ndata\n\n", "[message|a\n b\n]");
	/* blank lines without data dispatch nothing; event name resets */
	expect("event: x\n\n\ndata: 1\n\n", "[message|1]");
	/* field without colon, unknown fields */
	expect("foo: bar\ndata: q\n\n", "[message|q]");
	/* UTF-8 passes through unchanged */
	expect("data: h\xc3\xa9llo \xe2\x80\xa8\n\n", "[message|h\xc3\xa9llo \xe2\x80\xa8]");
	/* incomplete trailing event is not dispatched */
	expect("data: done\n\ndata: partial\n", "[message|done]");

	/* size bound */
	{
		rec r = {0};
		st_sse sse;
		st_sse_init(&sse, 16, on_event, &r);
		CHECK(st_sse_feed(&sse, "data: 0123456789abcdefXYZ\n\n", 28) < 0);
		CHECK(strstr(st_errmsg(), "larger than") != NULL);
		st_sse_free(&sse);
		st_sse_init(&sse, 16, on_event, &r);
		CHECK(st_sse_feed(&sse, "data: 0123456789abcdefXYZ", 25) < 0); /* unterminated line too */
		st_sse_free(&sse);
		st_buf_free(&r.log);
	}
	/* callback stop value propagates and halts parsing */
	{
		rec r = {.stop_after = 1};
		st_sse sse;
		st_sse_init(&sse, 0, on_event, &r);
		CHECK(st_sse_feed(&sse, "data: 1\n\ndata: 2\n\n", 18) == 7);
		CHECK(r.events == 1);
		st_sse_free(&sse);
		st_buf_free(&r.log);
	}
	if (failures) {
		fprintf(stderr, "test_sse: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_sse: ok");
	return 0;
}
