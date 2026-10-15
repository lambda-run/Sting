/* test_http.c - HTTP/1.1 client on the loop against a scripted loopback
 * server: framing (content-length, chunked, close-delimited), fragmentation,
 * 1xx, failures with their stage, cancel from a callback, pause/resume,
 * idle timeout, TLS against a plaintext peer, URL parsing, and actual local
 * HTTP proxy/CONNECT relay with verified TLS, rejection and cancellation. */
#include "sting/http.h"
#include "sting/loop.h"

#include <stdio.h>

#include "fake_server.h"

static int failures;
#define CHECK(c)                                                                          \
	do {                                                                              \
		if (!(c)) {                                                               \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                                       \
		}                                                                         \
	} while (0)

typedef struct {
	st_loop *loop;
	st_http *h;
	int status;
	char ctype[64];
	st_buf body;
	int done;
	char err[512];
	st_http_stage stage;
	size_t cancel_after; /* cancel once this many body bytes arrived */
	bool pause_once;
	bool timed_out;
} run;

static void r_head(void *ud, const st_http_response *resp)
{
	run *r = ud;
	r->status = resp->status;
	size_t n;
	const char *ct = st_http_header_get(resp, "CONTENT-type", &n);
	if (ct)
		snprintf(r->ctype, sizeof r->ctype, "%.*s", (int)n, ct);
}

static void unpause(st_loop *l, void *ud)
{
	run *r = ud;
	st_http_pause(r->h, false);
}

static void r_body(void *ud, const char *p, size_t n)
{
	run *r = ud;
	st_buf_put(&r->body, p, n);
	if (r->cancel_after && r->body.n >= r->cancel_after) {
		st_http_cancel(r->h);
		r->done = 2;
		st_loop_stop(r->loop);
	}
	if (r->pause_once) {
		r->pause_once = false;
		st_http_pause(r->h, true);
		st_loop_timer(r->loop, 50 * 1000000, unpause, r);
	}
}

static void r_done(void *ud, const char *err, st_http_stage stage)
{
	run *r = ud;
	r->done = 1;
	r->stage = stage;
	if (err)
		snprintf(r->err, sizeof r->err, "%s", err);
	st_loop_stop(r->loop);
}

static void guard(st_loop *l, void *ud)
{
	run *r = ud;
	r->timed_out = true;
	st_loop_stop(l);
}

static void go(run *r, const char *url, const char *method, const char *body, int64_t idle_ns)
{
	r->loop = st_loop_new();
	st_http_request rq = {.method = method, .url = url, .headers = "X-Test: 1\r\n", .body = body,
			      .body_n = body ? strlen(body) : 0, .idle_timeout_ns = idle_ns};
	st_http_handler h = {.ud = r, .on_head = r_head, .on_body = r_body, .on_done = r_done};
	r->h = st_http_start(r->loop, &rq, &h);
	CHECK(r->h != NULL);
	uint64_t g = st_loop_timer(r->loop, 10LL * 1000000000, guard, r);
	if (r->h)
		st_loop_run(r->loop);
	st_loop_cancel_timer(r->loop, g);
	CHECK(!r->timed_out);
	st_loop_free(r->loop);
}

static void url_of(char *out, size_t n, fake_server *s, const char *path)
{
	snprintf(out, n, "http://127.0.0.1:%d%s", s->port, path);
}

static void test_content_length(void)
{
	fake_server s = {.nresp = 1};
	s.resp[0] = FS("HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 11\r\n\r\nhello world", 7,
			      2000, false);
	CHECK(fs_start(&s) == 0);
	char url[128];
	url_of(url, sizeof url, &s, "/a/b?x=1");
	run r = {0};
	go(&r, url, "POST", "{\"q\":1}", 0);
	CHECK(r.done == 1 && !r.err[0] && r.status == 200);
	CHECK(!strcmp(r.ctype, "text/plain"));
	CHECK(r.body.n == 11 && !memcmp(r.body.p, "hello world", 11));
	fs_stop(&s);
	/* request line, Host, Content-Length, extra headers, body */
	fake_server s2 = {.nresp = 1};
	s2.resp[0] = FS("HTTP/1.1 204 No Content\r\n\r\n", 0, 0, true);
	CHECK(fs_start(&s2) == 0);
	url_of(url, sizeof url, &s2, "/p?q=2");
	run r2 = {0};
	go(&r2, url, "POST", "BODY", 0);
	CHECK(r2.done == 1 && !r2.err[0] && r2.status == 204 && r2.body.n == 0);
	char host[64];
	snprintf(host, sizeof host, "Host: 127.0.0.1:%d\r\n", s2.port);
	shutdown(s2.lfd, SHUT_RDWR);
	pthread_join(s2.th, NULL);
	CHECK(s2.req[0] && !strncmp(s2.req[0], "POST /p?q=2 HTTP/1.1\r\n", 22));
	CHECK(s2.req[0] && strstr(s2.req[0], host) && strstr(s2.req[0], "Content-Length: 4\r\n") &&
	      strstr(s2.req[0], "X-Test: 1\r\n") && strstr(s2.req[0], "Connection: close\r\n"));
	CHECK(s2.req[0] && !strcmp(s2.req[0] + s2.req_n[0] - 8, "\r\n\r\nBODY"));
	close(s2.lfd);
	for (int i = 0; i < FS_MAX; i++)
		free(s2.req[i]);
	st_buf_free(&r.body);
	st_buf_free(&r2.body);
}

static void test_chunked(void)
{
	/* 100 Continue first, chunk extensions, trailers, 1-byte fragmentation */
	fake_server s = {.nresp = 1};
	s.resp[0] = FS("HTTP/1.1 100 Continue\r\n\r\n"
			      "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
			      "5;ext=1\r\nhello\r\n1\r\n \r\na\r\n0123456789\r\n0\r\nX-Trailer: y\r\n\r\n",
			      1, 300, true);
	CHECK(fs_start(&s) == 0);
	char url[128];
	url_of(url, sizeof url, &s, "/");
	run r = {0};
	go(&r, url, "GET", NULL, 0);
	CHECK(r.done == 1 && !r.err[0] && r.status == 200);
	CHECK(r.body.n == 16 && !memcmp(r.body.p, "hello 0123456789", 16));
	fs_stop(&s);
	st_buf_free(&r.body);

	/* malformed chunk size */
	fake_server s2 = {.nresp = 1};
	s2.resp[0] = FS("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\n", 0, 0, true);
	CHECK(fs_start(&s2) == 0);
	url_of(url, sizeof url, &s2, "/");
	run r2 = {0};
	go(&r2, url, "GET", NULL, 0);
	CHECK(r2.done == 1 && strstr(r2.err, "chunk size") && r2.stage == ST_HTTP_STAGE_BODY);
	fs_stop(&s2);
	st_buf_free(&r2.body);
}

static void test_close_delimited_and_truncation(void)
{
	fake_server s = {.nresp = 2};
	s.resp[0] = FS("HTTP/1.0 200 OK\r\n\r\nuntil close", 3, 1000, false);
	s.resp[1] = FS("HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\nshort", 0, 0, false);
	CHECK(fs_start(&s) == 0);
	char url[128];
	url_of(url, sizeof url, &s, "/");
	run r = {0};
	go(&r, url, "GET", NULL, 0);
	CHECK(r.done == 1 && !r.err[0] && r.body.n == 11);
	run r2 = {0};
	go(&r2, url, "GET", NULL, 0);
	CHECK(r2.done == 1 && strstr(r2.err, "before the body ended") && r2.stage == ST_HTTP_STAGE_BODY);
	CHECK(r2.body.n == 5);
	fs_stop(&s);
	st_buf_free(&r.body);
	st_buf_free(&r2.body);
}

static void test_failures(void)
{
	/* connection refused: stage CONNECT (nothing sent) */
	fake_server s = {.nresp = 0};
	CHECK(fs_start(&s) == 0);
	int port = s.port;
	fs_stop(&s);
	char url[128];
	snprintf(url, sizeof url, "http://127.0.0.1:%d/", port);
	run r = {0};
	go(&r, url, "GET", NULL, 0);
	CHECK(r.done == 1 && strstr(r.err, "connect") && r.stage == ST_HTTP_STAGE_CONNECT);

	/* peer closes without a response: stage SENT */
	fake_server s2 = {.nresp = 1};
	s2.resp[0] = FS("", 0, 0, false);
	CHECK(fs_start(&s2) == 0);
	url_of(url, sizeof url, &s2, "/");
	run r2 = {0};
	go(&r2, url, "GET", NULL, 0);
	CHECK(r2.done == 1 && strstr(r2.err, "before the response head") && r2.stage == ST_HTTP_STAGE_SENT);
	fs_stop(&s2);

	/* garbage status line */
	fake_server s3 = {.nresp = 1};
	s3.resp[0] = FS("SMTP ready\r\n\r\n", 0, 0, false);
	CHECK(fs_start(&s3) == 0);
	url_of(url, sizeof url, &s3, "/");
	run r3 = {0};
	go(&r3, url, "GET", NULL, 0);
	CHECK(r3.done == 1 && strstr(r3.err, "status line"));
	fs_stop(&s3);

	/* idle timeout while the server holds the body */
	fake_server s4 = {.nresp = 1};
	s4.resp[0] = FS("HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nab", 0, 0, true);
	CHECK(fs_start(&s4) == 0);
	url_of(url, sizeof url, &s4, "/");
	run r4 = {0};
	int64_t t0 = st_mono_ns();
	go(&r4, url, "GET", NULL, 200LL * 1000000);
	int64_t took = st_mono_ns() - t0;
	CHECK(r4.done == 1 && strstr(r4.err, ST_HTTP_TIMEOUT) && strstr(r4.err, "no data for") && r4.stage == ST_HTTP_STAGE_BODY);
	CHECK(took >= 200LL * 1000000 && took < 3LL * 1000000000);
	fs_stop(&s4);

	/* https:// to a plaintext server: TLS handshake fails cleanly */
	fake_server s5 = {.nresp = 1};
	s5.resp[0] = FS("HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n", 0, 0, false, true);
	CHECK(fs_start(&s5) == 0);
	snprintf(url, sizeof url, "https://127.0.0.1:%d/", s5.port);
	run r5 = {0};
	go(&r5, url, "GET", NULL, 0);
	CHECK(r5.done == 1 && strstr(r5.err, "tls") && r5.stage == ST_HTTP_STAGE_CONNECT);
	fs_stop(&s5);

	/* unresolvable host */
	run r6 = {0};
	go(&r6, "http://nonexistent.invalid/", "GET", NULL, 0);
	CHECK(r6.done == 1 && strstr(r6.err, "resolve") && r6.stage == ST_HTTP_STAGE_CONNECT);
	st_buf_free(&r.body);
	st_buf_free(&r2.body);
	st_buf_free(&r3.body);
	st_buf_free(&r4.body);
	st_buf_free(&r5.body);
}

static void test_cancel_and_pause(void)
{
	static char big[200000];
	size_t hl = (size_t)snprintf(big, sizeof big, "HTTP/1.1 200 OK\r\nContent-Length: %d\r\n\r\n", 150000);
	memset(big + hl, 'x', 150000);
	big[hl + 150000] = '\0';
	fake_server s = {.nresp = 2};
	s.resp[0] = FS(big, 4096, 200, true);
	s.resp[1] = FS(big, 0, 0, false);
	CHECK(fs_start(&s) == 0);
	char url[128];
	url_of(url, sizeof url, &s, "/");
	run r = {.cancel_after = 10000};
	go(&r, url, "GET", NULL, 0);
	CHECK(r.done == 2 && r.body.n >= 10000 && r.body.n < 150000);
	/* pause then resume still delivers every byte, in order */
	run r2 = {.pause_once = true};
	go(&r2, url, "GET", NULL, 0);
	CHECK(r2.done == 1 && !r2.err[0] && r2.body.n == 150000);
	fs_stop(&s);
	st_buf_free(&r.body);
	st_buf_free(&r2.body);
}

static void test_urls(void)
{
	st_url u;
	CHECK(st_url_parse("https://api.anthropic.com/v1/messages", &u) == 0 && u.tls &&
	      !strcmp(u.host, "api.anthropic.com") && !strcmp(u.port, "443") && !strcmp(u.path, "/v1/messages"));
	CHECK(st_url_parse("http://[::1]:8080", &u) == 0 && !u.tls && !strcmp(u.host, "::1") &&
	      !strcmp(u.port, "8080") && !strcmp(u.path, "/"));
	CHECK(st_url_parse("http://h:80/x?y", &u) == 0 && !strcmp(u.path, "/x?y"));
	CHECK(st_url_parse("ftp://h/", &u) < 0);
	CHECK(st_url_parse("http://:80/", &u) < 0);
	CHECK(st_url_parse("http://h:8x/", &u) < 0);
	CHECK(st_url_parse("http://user@h/", &u) < 0);
}

/* Cancel right after start, then free the loop at once: nothing leaks and
 * the resolver thread (named host) never touches the freed loop. */
static void test_cancel_early(void)
{
	static const char *const urls[] = {"http://127.0.0.1:9/", "http://localhost:9/", "http://nonexistent.invalid/"};
	for (size_t i = 0; i < ST_ARRAY_LEN(urls); i++) {
		run r = {0};
		r.loop = st_loop_new();
		st_http_request rq = {.method = "GET", .url = urls[i]};
		st_http_handler h = {.ud = &r, .on_head = r_head, .on_body = r_body, .on_done = r_done};
		r.h = st_http_start(r.loop, &rq, &h);
		CHECK(r.h != NULL);
		st_http_cancel(r.h);
		st_loop_free(r.loop);
		CHECK(r.done == 0);
	}
	usleep(300000); /* let detached resolver threads finish and free their jobs */
}

/* head and total deadlines: the head limit stops applying once the head is
 * in; the total limit always applies; a slow but steady body passes when only
 * the head limit is set. */
static void test_deadlines(void)
{
	fake_server s = {.nresp = 3};
	s.resp[0] = FS("", 0, 0, true); /* never answers */
	/* 38-byte head at once, the body 400 / 800 ms later */
	s.resp[1] = FS("HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nabcdef", 38, 400000, false);
	s.resp[2] = FS("HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nabcdef", 38, 800000, false);
	CHECK(fs_start(&s) == 0);
	char url[128];
	url_of(url, sizeof url, &s, "/");
	struct { int64_t head, total; bool ok; } cases[] = {{300LL * 1000000, 0, false},
							   {300LL * 1000000, 0, true},
							   {0, 600LL * 1000000, false}};
	for (size_t i = 0; i < ST_ARRAY_LEN(cases); i++) {
		run r = {0};
		r.loop = st_loop_new();
		st_http_request rq = {.method = "GET", .url = url, .idle_timeout_ns = -1,
				      .head_timeout_ns = cases[i].head, .total_timeout_ns = cases[i].total};
		st_http_handler h = {.ud = &r, .on_head = r_head, .on_body = r_body, .on_done = r_done};
		int64_t t0 = st_mono_ns();
		r.h = st_http_start(r.loop, &rq, &h);
		uint64_t g = st_loop_timer(r.loop, 10LL * 1000000000, guard, &r);
		st_loop_run(r.loop);
		st_loop_cancel_timer(r.loop, g);
		st_loop_free(r.loop);
		int64_t took = st_mono_ns() - t0;
		if (cases[i].ok) {
			CHECK(r.done == 1 && !r.err[0] && r.body.n == 6 && took > 350LL * 1000000);
		} else {
			int64_t lim = cases[i].head ? cases[i].head : cases[i].total;
			CHECK(r.done == 1 && !strncmp(r.err, ST_HTTP_TIMEOUT, strlen(ST_HTTP_TIMEOUT)) &&
			      strstr(r.err, "no response within 0s") && took >= lim && took < lim + 1500LL * 1000000);
		}
		st_buf_free(&r.body);
	}
	fs_stop(&s);
}

#include "http_proxy_test.h"

int main(void)
{
	test_http_proxies();
	test_urls();
	test_content_length();
	test_chunked();
	test_close_delimited_and_truncation();
	test_failures();
	test_cancel_and_pause();
	test_cancel_early();
	test_deadlines();
	if (failures) {
		fprintf(stderr, "test_http: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_http: ok");
	return 0;
}
