/* test_llm.c - native Anthropic/OpenAI wire adapters against loopback servers.
 * An isolated executable helper fixture supplies access-only credentials.
 * Covers fragmented SSE, thinking signatures, tool gating, usage, retries,
 * cancellation, native OAuth headers and exact-token 401 delegation. */
#include "sting/auth.h"
#include "sting/config.h"
#include "sting/http.h"
#include "sting/json.h"
#include "sting/llm.h"
#include "sting/loop.h"

#include <signal.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>

#include "fake_server.h"
#include "auth_fixture.h"

static int failures;
#define CHECK(c)                                                                          \
	do {                                                                              \
		if (!(c)) {                                                               \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                                       \
		}                                                                         \
	} while (0)

static char home[256];

/* ---- helpers ---- */


static void reset_env(void)
{
	auth_fixture_reset();
	static const char *const vars[] = {"ANTHROPIC_API_KEY", "STING_ANTHROPIC_API_KEY", "OPENAI_API_KEY",
					   "STING_OPENAI_API_KEY", "CLAUDE_CONFIG_DIR", "CODEX_HOME",
					   "XDG_CONFIG_HOME", "STING_ANTHROPIC_BASE_URL", "STING_OPENAI_BASE_URL",
					   "STING_CODEX_BASE_URL"};
	for (size_t i = 0; i < ST_ARRAY_LEN(vars); i++)
		unsetenv(vars[i]);
	char cmd[1400];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'/.claude '%s'/.codex '%s'/.config '%s'/xdg", home, home, home, home);
	CHECK(system(cmd) == 0);
}

/* $STING_*_BASE_URL reaches the adapters through the configuration's
 * environment layer (spec/config.md): set it and reload. */
static void set_base(const char *env, fake_server *s)
{
	static st_config *loaded;
	char url[300];
	snprintf(url, sizeof url, "http://127.0.0.1:%d/", s->port); /* trailing slash is trimmed */
	setenv(env, url, 1);
	st_config *c;
	CHECK(st_config_load(NULL, &c) == 0 && c->n_diags == 0);
	st_config_set_current(c);
	st_config_free(loaded);
	loaded = c;
}

static char *http_resp(const char *status, const char *extra, const char *ctype, const char *body)
{
	st_buf b = {0};
	st_buf_printf(&b, "HTTP/1.1 %s\r\nContent-Type: %s\r\n%sContent-Length: %zu\r\n\r\n%s", status, ctype,
		      extra ? extra : "", strlen(body), body);
	return b.p;
}

/* ---- running one call ---- */

typedef struct {
	st_loop *loop;
	st_llm_call *call;
	st_buf text, thinking, seq, tools;
	int n_tools, finished;
	char err_code[32], err_msg[1024];
	bool retryable;
	char model[128], stop[64];
	st_usage usage;
	st_buf parts; /* "type:text|sig;" */
	bool cancel_on_delta;
} res;

static void on_delta(void *ud, const char *channel, const char *t, size_t n)
{
	res *r = ud;
	st_buf_put(!strcmp(channel, "text") ? &r->text : &r->thinking, t, n);
	st_buf_putc(&r->seq, channel[1] == 'e' ? 'd' : 'k');
	if (r->cancel_on_delta) {
		st_llm_cancel(r->call);
		st_llm_cancel(r->call); /* idempotent */
	}
}

static void on_tool(void *ud, const st_tool_call *t)
{
	res *r = ud;
	r->n_tools++;
	st_buf_putc(&r->seq, 't');
	st_buf_printf(&r->tools, "%.*s|%.*s|%.*s;", (int)t->call_id.n, t->call_id.p, (int)t->name.n, t->name.p,
		      (int)t->args.n, t->args.p);
}

static void on_finish(void *ud, const st_done *d, const st_message *m, const st_error *e)
{
	res *r = ud;
	r->finished++;
	if (e) {
		snprintf(r->err_code, sizeof r->err_code, "%.*s", (int)e->code.n, e->code.p);
		snprintf(r->err_msg, sizeof r->err_msg, "%.*s", (int)e->message.n, e->message.p);
		r->retryable = e->retryable;
	}
	if (d) {
		snprintf(r->model, sizeof r->model, "%.*s", (int)d->model.n, d->model.p);
		snprintf(r->stop, sizeof r->stop, "%.*s", (int)d->stop.n, d->stop.p);
		r->usage = d->usage;
	}
	for (size_t i = 0; m && i < m->n_parts; i++) {
		const st_part *p = &m->parts[i];
		st_buf_printf(&r->parts, "%.*s:%.*s|%.*s|%.*s;", (int)p->type.n, p->type.p, (int)p->text.n, p->text.p,
			      (int)p->signature.n, p->signature.p, (int)p->args.n, p->args.p);
	}
	st_loop_stop(r->loop);
}

static void guard(st_loop *l, void *ud)
{
	res *r = ud;
	snprintf(r->err_code, sizeof r->err_code, "GUARD");
	st_loop_stop(l);
}

static void run_call(res *r, const char *model, bool with_tool)
{
	r->loop = st_loop_new();
	st_part part = {.type = {"text", 4}, .text = {"hi there", 8}};
	st_message msg = {.role = {"user", 4}, .parts = &part, .n_parts = 1};
	st_tool_spec tool = {.name = {"bash", 4}, .description = {"run", 3},
			     .schema = {"{\"type\":\"object\"}", 17}};
	st_model_request req = {.model = {(char *)model, strlen(model)}, .messages = &msg, .n_messages = 1,
				.max_tokens = 512, .tools = with_tool ? &tool : NULL, .n_tools = with_tool};
	st_llm_handler h = {.ud = r, .on_delta = on_delta, .on_tool = on_tool, .on_finish = on_finish};
	r->call = st_llm_stream(r->loop, &req, &h);
	CHECK(r->call != NULL);
	if (!r->call)
		fprintf(stderr, "st_llm_stream: %s\n", st_errmsg());
	uint64_t g = st_loop_timer(r->loop, 20LL * 1000000000, guard, r);
	if (r->call)
		st_loop_run(r->loop);
	st_loop_cancel_timer(r->loop, g);
	st_loop_free(r->loop);
	CHECK(strcmp(r->err_code, "GUARD"));
}

static void res_free(res *r)
{
	st_buf_free(&r->text);
	st_buf_free(&r->thinking);
	st_buf_free(&r->seq);
	st_buf_free(&r->tools);
	st_buf_free(&r->parts);
}

/* ---- Anthropic ---- */

static const char *anthropic_sse =
	"event: message_start\n"
	"data: {\"type\":\"message_start\",\"message\":{\"id\":\"msg_1\",\"model\":\"claude-test-real\",\"usage\":"
	"{\"input_tokens\":25,\"cache_read_input_tokens\":3,\"cache_creation_input_tokens\":0,\"output_tokens\":1}}}\n\n"
	"event: content_block_start\n"
	"data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"thinking\",\"thinking\":\"\","
	"\"signature\":\"\"}}\n\n"
	"event: content_block_delta\n"
	"data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"thinking_delta\",\"thinking\":\"Let me "
	"\"}}\n\n"
	": keep-alive comment\r\n\r\n"
	"event: content_block_delta\r\n"
	"data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"thinking_delta\",\"thinking\":\"think."
	"\"}}\r\n\r\n"
	"event: content_block_delta\n"
	"data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"signature_delta\",\"signature\":"
	"\"SIG==\"}}\n\n"
	"event: content_block_stop\ndata: {\"type\":\"content_block_stop\",\"index\":0}\n\n"
	"event: ping\ndata: {\"type\": \"ping\"}\n\n"
	"event: content_block_start\n"
	"data: {\"type\":\"content_block_start\",\"index\":1,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n"
	"event: content_block_delta\n"
	"data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"text_delta\",\"text\":\"Hel\"}}\n\n"
	"event: content_block_delta\n"
	"data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"text_delta\",\"text\":\"lo \\u2028"
	"w\\u00f6rld\"}}\n\n"
	"event: content_block_stop\ndata: {\"type\":\"content_block_stop\",\"index\":1}\n\n"
	"event: content_block_start\n"
	"data: {\"type\":\"content_block_start\",\"index\":2,\"content_block\":{\"type\":\"tool_use\",\"id\":\"toolu_1\","
	"\"name\":\"bash\",\"input\":{}}}\n\n"
	"event: content_block_delta\n"
	"data: {\"type\":\"content_block_delta\",\"index\":2,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":"
	"\"\"}}\n\n"
	"event: content_block_delta\n"
	"data: {\"type\":\"content_block_delta\",\"index\":2,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":"
	"\"{\\\"cmd\\\": \"}}\n\n"
	"event: content_block_delta\n"
	"data: {\"type\":\"content_block_delta\",\"index\":2,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":"
	"\"\\\"ls -la\\\" }\"}}\n\n"
	"event: content_block_stop\ndata: {\"type\":\"content_block_stop\",\"index\":2}\n\n"
	"event: message_delta\n"
	"data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"tool_use\",\"stop_sequence\":null},\"usage\":"
	"{\"output_tokens\":42}}\n\n"
	"event: message_stop\ndata: {\"type\":\"message_stop\"}\n\n";

static char *sse_resp(const char *body)
{
	st_buf b = {0};
	st_buf_printf(&b, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nTransfer-Encoding: chunked\r\n\r\n");
	/* chunked framing in 97-byte chunks */
	size_t n = strlen(body);
	for (size_t off = 0; off < n; off += 97) {
		size_t k = n - off < 97 ? n - off : 97;
		st_buf_printf(&b, "%zx\r\n", k);
		st_buf_put(&b, body + off, k);
		st_buf_puts(&b, "\r\n");
	}
	st_buf_puts(&b, "0\r\n\r\n");
	return b.p;
}

static void test_anthropic_stream(void)
{
	reset_env();
	setenv("ANTHROPIC_API_KEY", "  test-key\n", 1); /* trimmed */
	char *resp = sse_resp(anthropic_sse);
	fake_server s = {.nresp = 1};
	s.resp[0] = FS(resp, 5, 50, false);
	CHECK(fs_start(&s) == 0);
	set_base("STING_ANTHROPIC_BASE_URL", &s);
	res r = {0};
	run_call(&r, "anthropic/claude-test", true);
	shutdown(s.lfd, SHUT_RDWR);
	pthread_join(s.th, NULL);
	CHECK(r.finished == 1 && !r.err_code[0]);
	CHECK(r.text.p && !strcmp(r.text.p, "Hello \xe2\x80\xa8w\xc3\xb6rld"));
	CHECK(r.thinking.p && !strcmp(r.thinking.p, "Let me think."));
	CHECK(r.n_tools == 1 && r.tools.p && !strcmp(r.tools.p, "toolu_1|bash|{\"cmd\":\"ls -la\"};"));
	CHECK(r.seq.p && !strcmp(r.seq.p, "kkddt")); /* tool only after its block closed */
	CHECK(!strcmp(r.model, "anthropic/claude-test-real") && !strcmp(r.stop, "tool_use"));
	CHECK(r.usage.input_tokens == 25 && r.usage.output_tokens == 42 && r.usage.cache_read_tokens == 3 &&
	      r.usage.cache_write_tokens == 0);
	CHECK(r.parts.p && !strcmp(r.parts.p, "thinking:Let me think.|SIG==|;text:Hello \xe2\x80\xa8w\xc3\xb6rld||;"
					      "tool_call:||{\"cmd\":\"ls -la\"};"));
	const char *req = s.req[0];
	CHECK(req && !strncmp(req, "POST /v1/messages HTTP/1.1\r\n", 28));
	CHECK(req && strstr(req, "x-api-key: test-key\r\n") && strstr(req, "anthropic-version: 2023-06-01\r\n"));
	CHECK(req && !strstr(req, "Authorization"));
	const char *body = req ? strstr(req, "\r\n\r\n") + 4 : "";
	CHECK(!strncmp(body, "{\"model\":\"claude-test\",\"max_tokens\":512,\"messages\":[{\"role\":\"user\",\"content\":"
			     "[{\"type\":\"text\",\"text\":\"hi there\",\"cache_control\":{\"type\":\"ephemeral\"}}]}],"
			     "\"tools\":[{\"name\":\"bash\",\"description\":\"run\",\"input_schema\":{\"type\":\"object\"},"
			     "\"cache_control\":{\"type\":\"ephemeral\"}}],\"stream\":true}",
		       400));
	close(s.lfd);
	for (int i = 0; i < FS_MAX; i++)
		free(s.req[i]);
	free(resp);
	res_free(&r);
}

static void test_anthropic_gating(void)
{
	reset_env();
	setenv("ANTHROPIC_API_KEY", "k", 1);
	const char *sse =
		"event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"model\":\"m\",\"usage\":"
		"{\"input_tokens\":1,\"output_tokens\":1}}}\n\n"
		"event: content_block_start\ndata: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":"
		"{\"type\":\"tool_use\",\"id\":\"t\",\"name\":\"bash\",\"input\":{}}}\n\n"
		"event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":"
		"\"input_json_delta\",\"partial_json\":\"[1,\"}}\n\n"
		"event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":"
		"\"input_json_delta\",\"partial_json\":\"2]\"}}\n\n"
		"event: content_block_stop\ndata: {\"type\":\"content_block_stop\",\"index\":0}\n\n"
		"event: message_stop\ndata: {\"type\":\"message_stop\"}\n\n";
	char *resp = sse_resp(sse);
	fake_server s = {.nresp = 1};
	s.resp[0] = FS(resp, 0, 0, false);
	CHECK(fs_start(&s) == 0);
	set_base("STING_ANTHROPIC_BASE_URL", &s);
	res r = {0};
	run_call(&r, "anthropic/m", true);
	fs_stop(&s);
	CHECK(r.finished == 1 && !strcmp(r.err_code, "tool_args") && !r.retryable);
	CHECK(r.n_tools == 0);
	free(resp);
	res_free(&r);
}

static void test_anthropic_retry_and_errors(void)
{
	reset_env();
	setenv("ANTHROPIC_API_KEY", "k", 1);
	const char *ok_sse = "event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"model\":\"m\","
			     "\"usage\":{\"input_tokens\":2,\"output_tokens\":1}}}\n\n"
			     "event: content_block_start\ndata: {\"type\":\"content_block_start\",\"index\":0,"
			     "\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n"
			     "event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":"
			     "{\"type\":\"text_delta\",\"text\":\"ok\"}}\n\n"
			     "event: content_block_stop\ndata: {\"type\":\"content_block_stop\",\"index\":0}\n\n"
			     "event: message_delta\ndata: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":"
			     "\"end_turn\"},\"usage\":{\"output_tokens\":5}}\n\n"
			     "event: message_stop\ndata: {\"type\":\"message_stop\"}\n\n";
	char *r429 = http_resp("429 Too Many Requests", "retry-after-ms: 30\r\n", "application/json",
			       "{\"type\":\"error\",\"error\":{\"type\":\"rate_limit_error\",\"message\":\"slow down\"}}");
	char *r529 = http_resp("529 Overloaded", "retry-after: 0\r\n", "application/json", "{}");
	char *okr = sse_resp(ok_sse);
	fake_server s = {.nresp = 3};
	s.resp[0] = FS(r429, 0, 0, false);
	s.resp[1] = FS(r529, 0, 0, false);
	s.resp[2] = FS(okr, 0, 0, false);
	CHECK(fs_start(&s) == 0);
	set_base("STING_ANTHROPIC_BASE_URL", &s);
	res r = {0};
	int64_t t0 = st_mono_ns();
	run_call(&r, "anthropic/m", false);
	int64_t took = st_mono_ns() - t0;
	CHECK(r.finished == 1 && !r.err_code[0] && r.text.p && !strcmp(r.text.p, "ok"));
	CHECK(__atomic_load_n(&s.served, __ATOMIC_SEQ_CST) == 3);
	CHECK(took >= 30LL * 1000000); /* honored retry-after-ms */
	CHECK(r.usage.input_tokens == 2 && r.usage.output_tokens == 5 && !strcmp(r.stop, "end_turn"));
	fs_stop(&s);
	res_free(&r);

	/* 400: not retried, provider message surfaced */
	char *r400 = http_resp("400 Bad Request", NULL, "application/json",
			       "{\"type\":\"error\",\"error\":{\"type\":\"invalid_request_error\",\"message\":\"bad\"}}");
	fake_server s2 = {.nresp = 2};
	s2.resp[0] = FS(r400, 0, 0, false);
	s2.resp[1] = FS(okr, 0, 0, false);
	CHECK(fs_start(&s2) == 0);
	set_base("STING_ANTHROPIC_BASE_URL", &s2);
	res r2 = {0};
	run_call(&r2, "anthropic/m", false);
	CHECK(r2.finished == 1 && !strcmp(r2.err_code, "http") && !r2.retryable);
	CHECK(strstr(r2.err_msg, "HTTP 400: invalid_request_error: bad") != NULL);
	CHECK(__atomic_load_n(&s2.served, __ATOMIC_SEQ_CST) == 1);
	fs_stop(&s2);
	res_free(&r2);

	/* 429 four times: retries exhausted -> rate_limit, retryable */
	fake_server s3 = {.nresp = 4};
	for (int i = 0; i < 4; i++)
		s3.resp[i] = FS(r429, 0, 0, false);
	CHECK(fs_start(&s3) == 0);
	set_base("STING_ANTHROPIC_BASE_URL", &s3);
	res r3 = {0};
	run_call(&r3, "anthropic/m", false);
	CHECK(r3.finished == 1 && !strcmp(r3.err_code, "rate_limit") && r3.retryable);
	CHECK(__atomic_load_n(&s3.served, __ATOMIC_SEQ_CST) == 4);
	fs_stop(&s3);
	res_free(&r3);

	/* mid-stream error event: no retry, partial text kept */
	const char *mid = "event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"model\":\"m\"}}\n\n"
			  "event: content_block_start\ndata: {\"type\":\"content_block_start\",\"index\":0,"
			  "\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n"
			  "event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":"
			  "{\"type\":\"text_delta\",\"text\":\"part\"}}\n\n"
			  "event: error\ndata: {\"type\": \"error\", \"error\": {\"type\": \"overloaded_error\", "
			  "\"message\": \"Overloaded\"}}\n\n";
	char *midr = sse_resp(mid);
	/* stream that just stops */
	const char *cut = "event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"model\":\"m\"}}\n\n";
	char *cutr = sse_resp(cut);
	fake_server s4 = {.nresp = 3};
	s4.resp[0] = FS(midr, 0, 0, false);
	s4.resp[1] = FS(cutr, 0, 0, false);
	s4.resp[2] = FS(okr, 0, 0, false);
	CHECK(fs_start(&s4) == 0);
	set_base("STING_ANTHROPIC_BASE_URL", &s4);
	res r4 = {0};
	run_call(&r4, "anthropic/m", false);
	CHECK(r4.finished == 1 && !strcmp(r4.err_code, "overloaded") && !r4.retryable);
	CHECK(strstr(r4.err_msg, "overloaded_error: Overloaded") && r4.text.p && !strcmp(r4.text.p, "part"));
	res r5 = {0};
	run_call(&r5, "anthropic/m", false);
	CHECK(r5.finished == 1 && !strcmp(r5.err_code, "stream") && !r5.retryable);
	CHECK(__atomic_load_n(&s4.served, __ATOMIC_SEQ_CST) == 2);
	fs_stop(&s4);
	res_free(&r4);
	res_free(&r5);
	free(r429);
	free(r529);
	free(r400);
	free(okr);
	free(midr);
	free(cutr);
}

static void test_cancel(void)
{
	reset_env();
	setenv("ANTHROPIC_API_KEY", "k", 1);
	const char *head = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n\r\n"
			   "event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"model\":\"m\"}}\n\n"
			   "event: content_block_start\ndata: {\"type\":\"content_block_start\",\"index\":0,"
			   "\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n"
			   "event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":"
			   "{\"type\":\"text_delta\",\"text\":\"a\"}}\n\n"
			   "event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":"
			   "{\"type\":\"text_delta\",\"text\":\"b\"}}\n\n";
	fake_server s = {.nresp = 1};
	s.resp[0] = FS(head, 0, 0, true);
	CHECK(fs_start(&s) == 0);
	set_base("STING_ANTHROPIC_BASE_URL", &s);
	res r = {.cancel_on_delta = true};
	run_call(&r, "anthropic/m", false);
	CHECK(r.finished == 1 && !strcmp(r.err_code, "cancelled"));
	CHECK(r.text.p && !strcmp(r.text.p, "a")); /* nothing after the cancel */
	fs_stop(&s);
	res_free(&r);
}

static void test_start_errors(void)
{
	reset_env();
	st_loop *l = st_loop_new();
	st_model_request req = {.model = {"anthropic/m", 11}};
	st_llm_handler h = {0};
	CHECK(st_llm_stream(l, &req, &h) == NULL && strstr(st_errmsg(), "no credential for anthropic"));
	req.model = (st_str){"openai/", 7};
	CHECK(st_llm_stream(l, &req, &h) == NULL);
	st_loop_free(l);

	/* nothing listening: connect retried 3 times then network, retryable */
	setenv("ANTHROPIC_API_KEY", "k", 1);
	fake_server s = {.nresp = 0};
	CHECK(fs_start(&s) == 0);
	set_base("STING_ANTHROPIC_BASE_URL", &s);
	fs_stop(&s);
	res r = {0};
	int64_t t0 = st_mono_ns();
	run_call(&r, "anthropic/m", false);
	int64_t took = st_mono_ns() - t0;
	CHECK(r.finished == 1 && !strcmp(r.err_code, "network") && r.retryable);
	CHECK(took >= 3500LL * 1000000); /* 0.5 + 1 + 2 s backoff */
	res_free(&r);
}

/* ---- OpenAI ---- */

static const char *openai_sse =
	"event: response.created\ndata: {\"type\":\"response.created\",\"response\":{\"status\":\"in_progress\"}}\n\n"
	"event: response.output_item.added\ndata: {\"type\":\"response.output_item.added\",\"item\":{\"type\":"
	"\"reasoning\",\"id\":\"rs_1\"}}\n\n"
	"event: response.reasoning_summary_text.delta\ndata: {\"type\":\"response.reasoning_summary_text.delta\","
	"\"item_id\":\"rs_1\",\"summary_index\":0,\"delta\":\"Plan\"}\n\n"
	"event: response.output_item.done\ndata: {\"type\":\"response.output_item.done\",\"item\":{\"type\":"
	"\"reasoning\",\"id\":\"rs_1\",\"summary\":[{\"type\":\"summary_text\",\"text\":\"Plan\"}],"
	"\"encrypted_content\":\"ENC\"}}\n\n"
	"event: response.output_text.delta\ndata: {\"type\":\"response.output_text.delta\",\"item_id\":\"msg_1\","
	"\"delta\":\"Hi\"}\n\n"
	"event: response.output_item.done\ndata: {\"type\":\"response.output_item.done\",\"item\":{\"type\":"
	"\"message\",\"id\":\"msg_1\",\"content\":[{\"type\":\"output_text\",\"text\":\"Hi\"}]}}\n\n"
	"event: response.function_call_arguments.delta\ndata: {\"type\":\"response.function_call_arguments.delta\","
	"\"item_id\":\"fc_1\",\"delta\":\"{\\\"cmd\\\":\"}\n\n"
	"event: response.function_call_arguments.delta\ndata: {\"type\":\"response.function_call_arguments.delta\","
	"\"item_id\":\"fc_1\",\"delta\":\" \\\"pwd\\\"}\"}\n\n"
	"event: response.output_item.done\ndata: {\"type\":\"response.output_item.done\",\"item\":{\"type\":"
	"\"function_call\",\"id\":\"fc_1\",\"call_id\":\"call_9\",\"name\":\"bash\",\"arguments\":\"{\\\"cmd\\\": "
	"\\\"pwd\\\"}\"}}\n\n"
	"event: response.completed\ndata: {\"type\":\"response.completed\",\"response\":{\"model\":\"gpt-test-2\","
	"\"status\":\"completed\",\"usage\":{\"input_tokens\":100,\"input_tokens_details\":{\"cached_tokens\":40},"
	"\"output_tokens\":7,\"output_tokens_details\":{\"reasoning_tokens\":3},\"total_tokens\":107}}}\n\n";

static void test_openai_stream(void)
{
	reset_env();
	setenv("OPENAI_API_KEY", "sk-test", 1);
	char *resp = sse_resp(openai_sse);
	fake_server s = {.nresp = 1};
	s.resp[0] = FS(resp, 13, 20, false);
	CHECK(fs_start(&s) == 0);
	set_base("STING_OPENAI_BASE_URL", &s);
	res r = {0};
	run_call(&r, "openai/gpt-test", true);
	shutdown(s.lfd, SHUT_RDWR);
	pthread_join(s.th, NULL);
	CHECK(r.finished == 1 && !r.err_code[0]);
	CHECK(r.text.p && !strcmp(r.text.p, "Hi") && r.thinking.p && !strcmp(r.thinking.p, "Plan"));
	CHECK(r.n_tools == 1 && r.tools.p && !strcmp(r.tools.p, "call_9|bash|{\"cmd\":\"pwd\"};"));
	CHECK(r.seq.p && !strcmp(r.seq.p, "kdt"));
	CHECK(!strcmp(r.model, "openai/gpt-test-2") && !strcmp(r.stop, "completed"));
	CHECK(r.usage.input_tokens == 60 && r.usage.cache_read_tokens == 40 && r.usage.output_tokens == 7);
	CHECK(r.parts.p && !strcmp(r.parts.p, "thinking:Plan|ENC|;text:Hi||;tool_call:||{\"cmd\":\"pwd\"};"));
	const char *req = s.req[0];
	CHECK(req && !strncmp(req, "POST /v1/responses HTTP/1.1\r\n", 29));
	CHECK(req && strstr(req, "Authorization: Bearer sk-test\r\n") && !strstr(req, "ChatGPT-Account-ID"));
	const char *body = req ? strstr(req, "\r\n\r\n") + 4 : "";
	CHECK(!strcmp(body, "{\"model\":\"gpt-test\",\"input\":[{\"type\":\"message\",\"role\":\"user\",\"content\":"
			    "[{\"type\":\"input_text\",\"text\":\"hi there\"}]}],\"tools\":[{\"type\":\"function\","
			    "\"name\":\"bash\",\"description\":\"run\",\"parameters\":{\"type\":\"object\"},\"strict\":"
			    "false}],\"tool_choice\":\"auto\",\"max_output_tokens\":512,\"include\":"
			    "[\"reasoning.encrypted_content\"],\"prompt_cache_key\":\"753b7e08-3d42-8ebe-961b-c1127d56a480\",\"store\":false,\"stream\":true}"));
	close(s.lfd);
	for (int i = 0; i < FS_MAX; i++)
		free(s.req[i]);
	free(resp);
	res_free(&r);
}

static void test_actual_provider_header(void)
{
	static const struct {
		const char *header, *model;
	} cases[] = {
		{"openai-codex", "openai-codex/gpt-test-2"},
		{"invalid/provider", "openai/gpt-test-2"},
	};
	for (size_t index = 0; index < ST_ARRAY_LEN(cases); index++) {
		reset_env();
		setenv("OPENAI_API_KEY", "sk-test", 1);
		st_buf extra = {0};
		st_buf_printf(&extra, "X-Sting-Provider: %s\r\n", cases[index].header);
		char *resp = http_resp("200 OK", extra.p, "text/event-stream", openai_sse);
		fake_server s = {.nresp = 1};
		s.resp[0] = FS(resp, 13, 20, false);
		CHECK(fs_start(&s) == 0);
		set_base("STING_OPENAI_BASE_URL", &s);
		res r = {0};
		run_call(&r, "openai/gpt-test", true);
		shutdown(s.lfd, SHUT_RDWR);
		pthread_join(s.th, NULL);
		CHECK(r.finished == 1 && !r.err_code[0] && !strcmp(r.model, cases[index].model));
		/* Response attribution must not change the API-key request protocol. */
		const char *req = s.req[0];
		CHECK(req && !strncmp(req, "POST /v1/responses HTTP/1.1\r\n", 29));
		CHECK(req && strstr(req, "Authorization: Bearer sk-test\r\n") &&
		      !strstr(req, "ChatGPT-Account-ID") && !strstr(req, "originator:"));
		const char *body = req ? strstr(req, "\r\n\r\n") + 4 : "";
		CHECK(strstr(body, "\"max_output_tokens\":512") && !strstr(body, "\"instructions\":"));
		close(s.lfd);
		for (int i = 0; i < FS_MAX; i++)
			free(s.req[i]);
		free(resp);
		st_buf_free(&extra);
		res_free(&r);
	}
}

static void test_codex_oauth(void)
{
	reset_env();
	setenv("STING_TEST_AUTH_OPENAI", "[{\"provider\":\"openai-codex\",\"kind\":\"oauth\",\"token\":\"codex-resolved-access\",\"account_id\":\"acct-123\",\"source\":\"codex\",\"credential_id\":\"codex-row\",\"expires_ms\":9999999999999}]", 1);
	char *resp = sse_resp(openai_sse);
	fake_server s = {.nresp = 1};
	s.resp[0] = FS(resp, 0, 0, false);
	CHECK(fs_start(&s) == 0);
	set_base("STING_CODEX_BASE_URL", &s);
	res r = {0};
	run_call(&r, "openai/gpt-test", false);
	shutdown(s.lfd, SHUT_RDWR);
	pthread_join(s.th, NULL);
	CHECK(r.finished == 1 && !r.err_code[0]);
	CHECK(!strcmp(r.model, "openai-codex/gpt-test-2"));
	const char *req = s.req[0];
	CHECK(req && !strncmp(req, "POST /responses HTTP/1.1\r\n", 26) &&
	      strstr(req, "Authorization: Bearer codex-resolved-access\r\n"));
	CHECK(req && strstr(req, "ChatGPT-Account-ID: acct-123\r\n") && strstr(req, "originator: codex_cli_rs\r\n") &&
	      strstr(req, "OpenAI-Beta: responses=experimental\r\n"));
	const char *body = req ? strstr(req, "\r\n\r\n") + 4 : "";
	CHECK(strstr(body, "\"instructions\":\"You are a helpful assistant.\"") && !strstr(body, "max_output_tokens") &&
	      strstr(body, "\"store\":false"));
	close(s.lfd);
	for (int i = 0; i < FS_MAX; i++)
		free(s.req[i]);
	free(resp);
	res_free(&r);
}

static void test_claude_401_refresh(void)
{
	reset_env();
	setenv("STING_TEST_AUTH_ANTHROPIC", "[{\"provider\":\"anthropic\",\"kind\":\"oauth\",\"token\":\"sk-ant-oat-old\",\"source\":\"claude-code\",\"credential_id\":\"claude-row\",\"expires_ms\":9999999999999}]", 1);
	setenv("STING_TEST_AUTH_REJECTED_EXPECT", "sk-ant-oat-old", 1);
	setenv("STING_TEST_AUTH_REFRESH", "[{\"provider\":\"anthropic\",\"kind\":\"oauth\",\"token\":\"sk-ant-oat-new\",\"source\":\"claude-code\",\"credential_id\":\"claude-row\",\"expires_ms\":9999999999999}]", 1);
	char *r401 = http_resp("401 Unauthorized", NULL, "application/json",
			       "{\"type\":\"error\",\"error\":{\"type\":\"authentication_error\",\"message\":\"expired\"}}");
	char *okr = sse_resp("event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"model\":\"m\"}}\n\n"
			     "event: message_stop\ndata: {\"type\":\"message_stop\"}\n\n");
	fake_server s = {.nresp = 2};
	s.resp[0] = FS(r401, 0, 0, false);
	s.resp[1] = FS(okr, 0, 0, false);
	CHECK(fs_start(&s) == 0);
	set_base("STING_ANTHROPIC_BASE_URL", &s);
	res r = {0};
	run_call(&r, "anthropic/claude-haiku-4-5", false);
	shutdown(s.lfd, SHUT_RDWR);
	pthread_join(s.th, NULL);
	CHECK(r.finished == 1 && !r.err_code[0]);
	CHECK(s.req[0] && strstr(s.req[0], "Authorization: Bearer sk-ant-oat-old\r\n"));
	CHECK(s.req[1] && strstr(s.req[1], "Authorization: Bearer sk-ant-oat-new\r\n"));
	CHECK(s.req[1] && strstr(s.req[1], "anthropic-beta: claude-code-20250219,oauth-2025-04-20\r\n") &&
	      strstr(s.req[1], "User-Agent: claude-cli/2.1.280 (external, cli)\r\n") && strstr(s.req[1], "x-app: cli\r\n") &&
	      !strstr(s.req[1], "x-api-key"));
	CHECK(s.req[1] && strstr(s.req[1], "\"system\":[{\"type\":\"text\",\"text\":\"You are Claude Code, Anthropic's "
					   "official CLI for Claude.\",\"cache_control\":{\"type\":\"ephemeral\"}}]"));
	close(s.lfd);
	for (int i = 0; i < FS_MAX; i++)
		free(s.req[i]);
	free(r401);
	free(okr);
	res_free(&r);
}


/* ---- sting proxy (forked child running cmd_proxy) ---- */

int cmd_proxy(int argc, char **argv);

static int free_port(void)
{
	fake_server s = {0};
	fs_listen(&s);
	int port = s.port;
	close(s.lfd);
	return port;
}

/* Blocking request to the proxy; returns the whole response (static). */
static const char *proxy_req(int port, const char *req)
{
	static char buf[65536];
	buf[0] = '\0';
	int fd = st_socket_cloexec(AF_INET, SOCK_STREAM, 0, false);
	struct sockaddr_in sa = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port),
				 .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
	for (int i = 0; i < 100 && connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0; i++) {
		close(fd);
		usleep(50000);
		fd = st_socket_cloexec(AF_INET, SOCK_STREAM, 0, false);
	}
	ssize_t w = send(fd, req, strlen(req), MSG_NOSIGNAL);
	(void)w;
	size_t n = 0;
	ssize_t r;
	while (n < sizeof buf - 1 && (r = read(fd, buf + n, sizeof buf - 1 - n)) > 0)
		n += (size_t)r;
	buf[n] = '\0';
	close(fd);
	return buf;
}

static char *post(const char *path, const char *auth, const char *body)
{
	st_buf b = {0};
	st_buf_printf(&b, "POST %s HTTP/1.1\r\nHost: x\r\nContent-Type: application/json\r\nx-api-key: client-secret\r\n%s"
			  "Content-Length: %zu\r\n\r\n%s",
		      path, auth, strlen(body), body);
	return b.p;
}

typedef struct {
	st_loop *loop;
	st_http *http;
	st_buf body;
	size_t expected;
	int status;
	bool timed_out;
} proxy_stream_capture;

static void proxy_stream_head(void *ud, const st_http_response *response)
{
	proxy_stream_capture *capture = ud;
	capture->status = response->status;
}

static void proxy_stream_body(void *ud, const char *data, size_t n)
{
	proxy_stream_capture *capture = ud;
	st_buf_put(&capture->body, data, n);
	if (capture->body.n >= capture->expected) {
		st_http_cancel(capture->http);
		capture->http = NULL;
		st_loop_stop(capture->loop);
	}
}

static void proxy_stream_done(void *ud, const char *error, st_http_stage stage)
{
	proxy_stream_capture *capture = ud;
	capture->http = NULL;
	CHECK(error == NULL);
	st_loop_stop(capture->loop);
}

static void proxy_stream_timeout(st_loop *loop, void *ud)
{
	proxy_stream_capture *capture = ud;
	capture->timed_out = true;
	if (capture->http)
		st_http_cancel(capture->http);
	capture->http = NULL;
	st_loop_stop(loop);
}

static void check_proxy_stream_bytes(int port, const char *expected)
{
	char url[128];
	snprintf(url, sizeof url, "http://127.0.0.1:%d/v1/messages", port);
	const char *body = "{\"model\":\"m\",\"stream\":true,\"max_tokens\":8,\"messages\":[]}";
	proxy_stream_capture capture = {.loop = st_loop_new(), .expected = strlen(expected)};
	st_http_request request = {
		.method = "POST", .url = url,
		.headers = "Authorization: Bearer sekret\r\nContent-Type: application/json\r\n",
		.body = body, .body_n = strlen(body), .idle_timeout_ns = 5000000000LL,
	};
	st_http_handler handler = {
		.ud = &capture, .on_head = proxy_stream_head, .on_body = proxy_stream_body, .on_done = proxy_stream_done,
	};
	capture.http = st_http_start(capture.loop, &request, &handler);
	CHECK(capture.http != NULL);
	uint64_t timeout = st_loop_timer(capture.loop, 10000000000LL, proxy_stream_timeout, &capture);
	if (capture.http)
		st_loop_run(capture.loop);
	st_loop_cancel_timer(capture.loop, timeout);
	CHECK(!capture.timed_out && capture.status == 200);
	CHECK(capture.body.n == strlen(expected) && capture.body.p && !memcmp(capture.body.p, expected, strlen(expected)));
	st_buf_free(&capture.body);
	st_loop_free(capture.loop);
}

static void test_proxy_env_override(void)
{
	reset_env();
	setenv("STING_ANTHROPIC_API_KEY", "explicit-key", 1);
	setenv("STING_AUTH_HELPER", "/nonexistent/sting-auth", 1);
	char *ok = http_resp("200 OK", NULL, "application/json",
		"{\"type\":\"message\",\"content\":[],\"usage\":{\"input_tokens\":1,\"output_tokens\":1}}");
	fake_server up = {.nresp = 1};
	up.resp[0] = FS(ok, 0, 0, false);
	CHECK(fs_listen(&up) == 0);
	set_base("STING_ANTHROPIC_BASE_URL", &up);
	int port = free_port();
	char listen_arg[64];
	snprintf(listen_arg, sizeof listen_arg, "127.0.0.1:%d", port);
	fflush(stdout);
	pid_t pid = fork();
	if (pid == 0) {
		int devnull = open("/dev/null", O_WRONLY);
		dup2(devnull, STDOUT_FILENO);
		char *argv[] = {"proxy", "--listen", listen_arg, "--token", "sekret", NULL};
		_exit(cmd_proxy(5, argv));
	}
	CHECK(fs_run(&up) == 0);
	const char *body = "{\"model\":\"m\",\"max_tokens\":8,\"messages\":[]}";
	char *request = post("/v1/messages", "Authorization: Bearer sekret\r\n", body);
	const char *response = proxy_req(port, request);
	CHECK(!strncmp(response, "HTTP/1.1 200", 12) &&
	      strstr(response, "X-Sting-Provider: anthropic\r\n") &&
	      strstr(response, "X-Sting-Account: env:STING_ANTHROPIC_API_KEY\r\n"));
	free(request);
	kill(pid, SIGTERM);
	waitpid(pid, NULL, 0);
	shutdown(up.lfd, SHUT_RDWR);
	pthread_join(up.th, NULL);
	CHECK(up.req[0] && strstr(up.req[0], "x-api-key: explicit-key\r\n") &&
	      !strstr(up.req[0], "Authorization: Bearer") && !strstr(up.req[0], "client-secret"));
	const char *forwarded = up.req[0] ? strstr(up.req[0], "\r\n\r\n") : NULL;
	CHECK(forwarded && !strcmp(forwarded + 4, body)); /* no OAuth preamble */
	close(up.lfd);
	for (int i = 0; i < FS_MAX; i++)
		free(up.req[i]);
	free(ok);
	auth_fixture_setup();
}

static void test_proxy(void)
{
	reset_env();
	/* Access-only helper credentials replace the old on-disk OAuth fixtures;
	 * legacy public routes still own native scheduling and wire adaptation. */
	setenv("STING_TEST_AUTH_ANTHROPIC", "[{\"provider\":\"anthropic\",\"kind\":\"oauth\",\"token\":\"k1\",\"source\":\"sting#1\",\"credential_id\":3,\"expires_ms\":9999999999999},{\"provider\":\"anthropic\",\"kind\":\"oauth\",\"token\":\"k2\",\"source\":\"sting#0\",\"credential_id\":1,\"expires_ms\":9999999999999}]", 1);
	char *at = strdup("codex-access");
	setenv("STING_TEST_AUTH_OPENAI", "[{\"provider\":\"openai-codex\",\"kind\":\"oauth\",\"token\":\"codex-access\",\"account_id\":\"acct-9\",\"source\":\"codex\",\"credential_id\":2,\"expires_ms\":9999999999999}]", 1);
	char *r429 = http_resp("429 Too Many Requests", "retry-after: 30\r\n", "application/json",
			       "{\"type\":\"error\",\"error\":{\"type\":\"rate_limit_error\",\"message\":\"slow\"}}");
	char *ok = http_resp("200 OK", "request-id: req_1\r\nx-secret-upstream: no\r\n", "application/json",
			     "{\"type\":\"message\",\"content\":[{\"type\":\"text\",\"text\":\"pong\"}],"
			     "\"usage\":{\"input_tokens\":10,\"output_tokens\":3,\"cache_read_input_tokens\":2}}");
	/* Codex stream for a non-streaming client request: items arrive out of
	 * output_index order; no Content-Type, as the real backend */
	const char *csse =
		"event: response.created\ndata: {\"type\":\"response.created\",\"response\":{\"id\":\"resp_1\"}}\n\n"
		"event: response.output_item.done\ndata: {\"type\":\"response.output_item.done\",\"output_index\":1,"
		"\"item\":{\"type\":\"message\",\"id\":\"msg_1\",\"content\":[{\"type\":\"output_text\",\"text\":\"pong\"}]}}\n\n"
		"event: response.output_item.done\ndata: {\"type\":\"response.output_item.done\",\"output_index\":0,"
		"\"item\": {\"type\": \"reasoning\", \"id\": \"rs_1\", \"summary\": []}}\n\n"
		"event: response.completed\ndata: {\"type\":\"response.completed\",\"response\":{\"id\":\"resp_1\","
		"\"object\":\"response\",\"output\":[],\"usage\":{\"input_tokens\":30,\"input_tokens_details\":"
		"{\"cached_tokens\":10},\"output_tokens\":4},\"status\":\"completed\"}}\n\n";
	st_buf cr = {0};
	st_buf_printf(&cr, "HTTP/1.1 200 OK\r\nx-codex-plan-type: pro\r\nContent-Length: %zu\r\n\r\n%s", strlen(csse), csse);
	const char *fsse = "event: response.failed\ndata: {\"type\":\"response.failed\",\"response\":{\"id\":\"r2\",\"status\":"
			   "\"failed\",\"error\":{\"code\":\"server_error\",\"message\":\"boom\"}}}\n\n";
	st_buf fr = {0};
	st_buf_printf(&fr, "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\n\r\n%s", strlen(fsse), fsse);
	/* Some Codex responses have no item.done events; terminal output is
	 * authoritative and must not be replaced with an empty assembled array. */
	const char *terminal_json =
		"{\"id\":\"resp_terminal\",\"object\":\"response\",\"output\":[{\"type\":\"message\","
		"\"id\":\"msg_terminal\",\"content\":[{\"type\":\"output_text\",\"text\":\"terminal-only\"}]}],"
		"\"status\":\"completed\",\"usage\":{\"input_tokens\":8,\"output_tokens\":2}}";
	st_buf terminal_sse = {0};
	st_buf_printf(&terminal_sse, "event: response.completed\ndata: {\"type\":\"response.completed\",\"response\":%s}\n\n", terminal_json);
	char *terminal = http_resp("200 OK", NULL, "text/event-stream", terminal_sse.p);
	/* a stream whose upstream connection stays open after message_stop */
	const char *held_sse = "event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"model\":\"m\","
			      "\"usage\":{\"input_tokens\":7,\"output_tokens\":1}}}\n\nevent: message_delta\ndata: "
			      "{\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"},\"usage\":"
			      "{\"output_tokens\":2}}\n\nevent: message_stop\ndata: {\"type\":\"message_stop\"}\n\n";
	char *held = sse_resp(held_sse);
	held[strlen(held) - 5] = '\0'; /* drop the final 0-chunk: the body never ends */
	fake_server up = {.nresp = 7};
	up.resp[0] = FS(r429, 0, 0, false);
	up.resp[1] = FS(ok, 0, 0, false);
	up.resp[2] = FS(ok, 0, 0, false);
	up.resp[3] = FS(cr.p, 50, 1000, false);
	up.resp[4] = FS(fr.p, 0, 0, false);
	up.resp[5] = FS(terminal, 50, 1000, false);
	up.resp[6] = FS(held, 0, 0, true);
	CHECK(fs_listen(&up) == 0);
	set_base("STING_ANTHROPIC_BASE_URL", &up);
	set_base("STING_CODEX_BASE_URL", &up);
	int port = free_port();
	char listen_arg[64];
	snprintf(listen_arg, sizeof listen_arg, "127.0.0.1:%d", port);
	fflush(stdout);
	pid_t pid = fork();
	if (pid == 0) {
		int devnull = open("/dev/null", O_WRONLY);
		dup2(devnull, 1);
		char *argv[] = {"proxy", "--listen", listen_arg, "--token", "sekret", "--per-account", "2", NULL};
		_exit(cmd_proxy(7, argv));
	}
	CHECK(fs_run(&up) == 0);
	int64_t t0 = st_now_ns();
	const char *body = "{\"model\":\"m\",\"max_tokens\":8,\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}";
	char *req = post("/v1/messages", "", body);
	const char *resp = proxy_req(port, req); /* no proxy token: 401, not logged */
	CHECK(!strncmp(resp, "HTTP/1.1 401", 12) &&
	      strstr(resp, "{\"type\":\"error\",\"error\":{\"type\":\"authentication_error\""));
	free(req);
	req = post("/v1/messages", "Authorization: Bearer sekret\r\n", body);
	resp = proxy_req(port, req); /* 429 on k1 -> retried on k2 */
	CHECK(!strncmp(resp, "HTTP/1.1 200", 12) && strstr(resp, "request-id: req_1\r\n") &&
	      strstr(resp, "X-Sting-Account: sting#0\r\n") && !strstr(resp, "x-secret-upstream") && strstr(resp, "\"pong\""));
	CHECK(strstr(resp, "X-Sting-Provider: anthropic\r\n") != NULL);
	free(req);
	/* the proxy token may also come as x-api-key (proxy/proxy.go authorized) */
	char tokreq[1024];
	snprintf(tokreq, sizeof tokreq, "POST /v1/messages HTTP/1.1\r\nHost: x\r\nx-api-key: sekret\r\nContent-Length: %zu\r\n\r\n%s",
		 strlen(body), body);
	resp = proxy_req(port, tokreq); /* k1 rests: k2 again */
	CHECK(!strncmp(resp, "HTTP/1.1 200", 12));
	req = post("/v1/responses", "Authorization: Bearer sekret\r\n", "{\"model\":\"gpt-x\",\"input\":\"hi\",\"max_output_tokens\":5}");
	resp = proxy_req(port, req); /* non-streaming request to a Codex account: assembled */
	CHECK(!strncmp(resp, "HTTP/1.1 200", 12) && strstr(resp, "Content-Type: application/json\r\n") &&
	      strstr(resp, "x-codex-plan-type: pro\r\n") && strstr(resp, "X-Sting-Account: codex\r\n"));
	CHECK(strstr(resp, "X-Sting-Provider: openai-codex\r\n") != NULL);
	const char *jb = strstr(resp, "\r\n\r\n");
	CHECK(jb && !strcmp(jb + 4, "{\"id\":\"resp_1\",\"object\":\"response\",\"output\":[{\"type\":\"reasoning\",\"id\":"
				   "\"rs_1\",\"summary\":[]},{\"type\":\"message\",\"id\":\"msg_1\",\"content\":[{\"type\":"
				   "\"output_text\",\"text\":\"pong\"}]}],\"usage\":{\"input_tokens\":30,\"input_tokens_details\":"
				   "{\"cached_tokens\":10},\"output_tokens\":4},\"status\":\"completed\"}"));
	free(req);
	req = post("/v1/responses", "Authorization: Bearer sekret\r\n", "{\"model\":\"gpt-x\",\"input\":[],\"stream\":false}");
	resp = proxy_req(port, req);
	jb = strstr(resp, "\r\n\r\n");
	CHECK(!strncmp(resp, "HTTP/1.1 502", 12) && jb &&
	      !strcmp(jb + 4, "{\"type\":\"error\",\"error\":{\"code\":\"server_error\",\"message\":\"boom\"}}"));
	free(req);
	resp = proxy_req(port, "GET /nope HTTP/1.1\r\nHost: x\r\nAuthorization: Bearer sekret\r\n\r\n");
	jb = strstr(resp, "\r\n\r\n");
	CHECK(!strncmp(resp, "HTTP/1.1 404", 12) && jb &&
	      !strcmp(jb + 4, "{\"type\":\"error\",\"error\":{\"type\":\"not_found_error\",\"message\":\"unknown endpoint GET "
			      "/nope\"}}"));
	req = post("/v1/messages", "Authorization: Bearer sekret\r\n", "[1]");
	resp = proxy_req(port, req); /* logged with its 400 */
	CHECK(!strncmp(resp, "HTTP/1.1 400", 12));
	free(req);
	resp = proxy_req(port, "GET /v1/usage HTTP/1.1\r\nHost: x\r\nAuthorization: Bearer sekret\r\n\r\n");
	jb = strstr(resp, "\r\n\r\n");
	CHECK(jb && !strcmp(jb + 4,
			    "{\"accounts\":[{\"provider\":\"anthropic\",\"account\":\"sting#1\","
			    "\"account_id\":\"\",\"requests\":1,\"errors\":1,\"input_tokens\":0,\"output_tokens\":0,"
			    "\"cache_read_tokens\":0,\"cache_write_tokens\":0},{\"provider\":\"anthropic\",\"account\":"
			    "\"sting#0\",\"account_id\":\"\",\"requests\":2,\"errors\":0,\"input_tokens\":20,\"output_tokens\":6,"
			    "\"cache_read_tokens\":4,\"cache_write_tokens\":0},{\"provider\":\"openai-codex\",\"account\":\"codex\","
			    "\"account_id\":\"acct-9\",\"requests\":2,\"errors\":1,\"input_tokens\":20,\"output_tokens\":4,"
			    "\"cache_read_tokens\":10,\"cache_write_tokens\":0}]}"));
	if (jb && !strstr(jb, "acct-9"))
		fprintf(stderr, "usage: %s\n", jb + 4);
	resp = proxy_req(port, "GET /v1/requests HTTP/1.1\r\nHost: x\r\nAuthorization: Bearer sekret\r\n\r\n");
	st_arena *a = st_arena_new(0);
	jb = strstr(resp, "\r\n\r\n");
	st_json *v = jb ? st_json_parse(a, jb + 4, strlen(jb + 4)) : NULL;
	st_json *list = st_json_get(v, "requests");
	CHECK(list && list->n == 5);
	static const struct { int status; const char *model, *path, *account; int64_t in, out; } want[] = {
		{200, "m", "/v1/messages", "sting#0", 10, 3}, {200, "m", "/v1/messages", "sting#0", 10, 3},
		{200, "gpt-x", "/v1/responses", "codex", 20, 4}, {502, "gpt-x", "/v1/responses", "codex", 0, 0},
		{400, "", "/v1/messages", "", 0, 0}};
	int i = 0;
	for (st_json *e = list ? list->child : NULL; e && i < 5; e = e->next, i++) {
		int64_t seq = 0, st = 0, start = 0, end = 0, fb = 0, in = 0, out = 0;
		st_json_get_int(e, "seq", &seq);
		st_json_get_int(e, "status", &st);
		st_json_get_int(e, "start_ns", &start);
		st_json_get_int(e, "end_ns", &end);
		st_json_get_int(e, "first_byte_ns", &fb);
		st_json_get_int(e, "input_tokens", &in);
		st_json_get_int(e, "output_tokens", &out);
		CHECK(seq == i + 1 && st == want[i].status && start >= t0 && end >= start && fb >= start && fb <= end);
		CHECK(!strcmp(st_json_get_str(e, "model"), want[i].model) && !strcmp(st_json_get_str(e, "path"), want[i].path) &&
		      !strcmp(st_json_get_str(e, "account"), want[i].account) && in == want[i].in && out == want[i].out);
		CHECK(st_json_get(e, "stream")->type == ST_JSON_FALSE);
	}
	st_arena_free(a);
	resp = proxy_req(port, "GET /v1/requests?since=3 HTTP/1.1\r\nHost: x\r\nx-api-key: sekret\r\n\r\n");
	CHECK(strstr(resp, "{\"requests\":[{\"seq\":4,") && strstr(resp, ",{\"seq\":5,") && !strstr(resp, "\"seq\":3"));
	req = post("/v1/responses", "Authorization: Bearer sekret\r\n",
		   "{\"model\":\"gpt-x\",\"input\":[],\"stream\":false}");
	resp = proxy_req(port, req);
	jb = strstr(resp, "\r\n\r\n");
	CHECK(!strncmp(resp, "HTTP/1.1 200", 12) && jb && !strcmp(jb + 4, terminal_json));
	CHECK(strstr(resp, "X-Sting-Provider: openai-codex\r\n") &&
	      strstr(resp, "X-Sting-Account: codex\r\n"));
	free(req);
	/* the client reads up to message_stop and hangs up while the upstream
	 * connection is still open: the tokens still count for the account */
	check_proxy_stream_bytes(port, held_sse);
	usleep(200000);
	resp = proxy_req(port, "GET /v1/usage HTTP/1.1\r\nHost: x\r\nAuthorization: Bearer sekret\r\n\r\n");
	CHECK(strstr(resp, "\"account\":\"sting#0\",\"account_id\":\"\",\"requests\":3,\"errors\":0,\"input_tokens\":27,"
			   "\"output_tokens\":8,") != NULL);
	resp = proxy_req(port, "GET /v1/requests?since=5 HTTP/1.1\r\nHost: x\r\nAuthorization: Bearer sekret\r\n\r\n");
	CHECK(strstr(resp, "\"seq\":6,") && strstr(resp, "\"seq\":7,") &&
	      strstr(resp, "\"stream\":false,\"status\":200,\"input_tokens\":8,\"output_tokens\":2,") &&
	      strstr(resp, "\"stream\":true,\"status\":200,\"input_tokens\":7,\"output_tokens\":2,"));
	kill(pid, SIGTERM);
	waitpid(pid, NULL, 0);
	shutdown(up.lfd, SHUT_RDWR);
	pthread_join(up.th, NULL);
	CHECK(up.req[0] && strstr(up.req[0], "Authorization: Bearer k1\r\n") && !strstr(up.req[0], "client-secret") &&
	      !strstr(up.req[0], "sekret") && !strcasestr(up.req[0], "\r\nx-api-key:"));
	CHECK(up.req[1] && strstr(up.req[1], "Authorization: Bearer k2\r\n") &&
	      strcasestr(up.req[1], "\r\nanthropic-beta:") && strstr(up.req[1], "claude-code-20250219") &&
	      strstr(up.req[1], "oauth-2025-04-20") &&
	      strstr(up.req[1], "User-Agent: claude-cli/2.1.280 (external, cli)\r\n") &&
	      strstr(up.req[1], "x-app: cli\r\n") && !strcasestr(up.req[1], "\r\nx-api-key:"));
	a = st_arena_new(0);
	const char *forwarded = up.req[1] ? strstr(up.req[1], "\r\n\r\n") : NULL;
	v = forwarded ? st_json_parse(a, forwarded + 4, strlen(forwarded + 4)) : NULL;
	st_json *system = st_json_get(v, "system");
	CHECK(system && system->type == ST_JSON_ARRAY && system->n == 1 &&
	      st_json_get_str(system->child, "type") && !strcmp(st_json_get_str(system->child, "type"), "text") &&
	      st_json_get_str(system->child, "text") &&
	      !strcmp(st_json_get_str(system->child, "text"), "You are Claude Code, Anthropic's official CLI for Claude."));
	CHECK(st_json_get_str(v, "model") && !strcmp(st_json_get_str(v, "model"), "m"));
	int64_t max_tokens = 0;
	CHECK(st_json_get_int(v, "max_tokens", &max_tokens) == 0 && max_tokens == 8);
	st_json *messages = st_json_get(v, "messages");
	CHECK(messages && messages->type == ST_JSON_ARRAY && messages->n == 1 &&
	      st_json_get_str(messages->child, "role") && !strcmp(st_json_get_str(messages->child, "role"), "user") &&
	      st_json_get_str(messages->child, "content") && !strcmp(st_json_get_str(messages->child, "content"), "hi"));
	CHECK(up.req[2] && strstr(up.req[2], "Authorization: Bearer k2\r\n") &&
	      !strstr(up.req[2], "sekret") && !strcasestr(up.req[2], "\r\nx-api-key:"));
	char auth_hdr[1200];
	snprintf(auth_hdr, sizeof auth_hdr, "Authorization: Bearer %s\r\n", at);
	CHECK(up.req[3] && !strncmp(up.req[3], "POST /responses HTTP/1.1", 24) && strstr(up.req[3], auth_hdr) &&
	      strstr(up.req[3], "ChatGPT-Account-ID: acct-9\r\n"));
	forwarded = up.req[3] ? strstr(up.req[3], "\r\n\r\n") : NULL;
	v = forwarded ? st_json_parse(a, forwarded + 4, strlen(forwarded + 4)) : NULL;
	CHECK(st_json_get_str(v, "model") && !strcmp(st_json_get_str(v, "model"), "gpt-x"));
	st_json *input = st_json_get(v, "input");
	CHECK(input && input->type == ST_JSON_ARRAY && input->n == 1 &&
	      st_json_get_str(input->child, "role") && !strcmp(st_json_get_str(input->child, "role"), "user") &&
	      st_json_get_str(input->child, "content") && !strcmp(st_json_get_str(input->child, "content"), "hi"));
	CHECK(st_json_true(st_json_get(v, "stream")));
	st_json *store = st_json_get(v, "store");
	CHECK(store && store->type == ST_JSON_FALSE);
	st_arena_free(a);
	CHECK(up.req[5] && strstr(up.req[5], auth_hdr) && strstr(up.req[5], "ChatGPT-Account-ID: acct-9\r\n"));
	close(up.lfd);
	for (int k = 0; k < FS_MAX; k++)
		free(up.req[k]);
	free(r429);
	free(ok);
	free(held);
	free(at);
	st_buf_free(&cr);
	st_buf_free(&fr);
	free(terminal);
	st_buf_free(&terminal_sse);
}


/* ---- prompt caching: golden request bodies shared with the Go adapter ----
 * tests/testdata/ holds copies of worktrees/go/llm/testdata (the *.json files: exact
 * wire bytes + "\n"), produced there by conversation() in llm/cache_test.go. */

typedef struct {
	st_part parts[64];
	st_message msgs[24];
	st_tool_spec tools[2];
	char ids[12][8], sigs[12][16];
	st_model_request req;
} convo;

#define STR(lit) ((st_str){(char *)(lit), sizeof(lit) - 1})

/* Turn n (1-based): the task, then n-1 rounds of thinking + text + tool call
 * and the tool result (llm/cache_test.go conversation). */
static void conversation(convo *c, const char *model, int n)
{
	memset(c, 0, sizeof *c);
	c->tools[0] = (st_tool_spec){STR("bash"), STR("Run a command."),
				     STR("{\"type\":\"object\",\"properties\":{\"cmd\":{\"type\":\"string\"}},\"required\":[\"cmd\"]}")};
	c->tools[1] = (st_tool_spec){STR("done"), STR("Claim completion."),
				     STR("{\"type\":\"object\",\"properties\":{\"summary\":{\"type\":\"string\"}},"
					 "\"required\":[\"summary\"]}")};
	size_t np = 0, nm = 0;
	c->parts[np] = (st_part){.type = STR("text"), .text = STR("Fix calc.py so add returns the sum.")};
	c->msgs[nm++] = (st_message){STR("user"), &c->parts[np++], 1};
	for (int i = 0; i < n - 1; i++) {
		snprintf(c->ids[i], sizeof c->ids[i], "call_%c", 'a' + i);
		snprintf(c->sigs[i], sizeof c->sigs[i], "SIG%s", c->ids[i]);
		st_str id = {c->ids[i], strlen(c->ids[i])};
		c->msgs[nm++] = (st_message){STR("assistant"), &c->parts[np], 3};
		c->parts[np++] = (st_part){.type = STR("thinking"), .text = STR("Look first."),
					   .signature = {c->sigs[i], strlen(c->sigs[i])}};
		c->parts[np++] = (st_part){.type = STR("text"), .text = STR("Checking.")};
		c->parts[np++] = (st_part){.type = STR("tool_call"), .call_id = id, .name = STR("bash"),
					   .args = STR("{\"cmd\":\"cat calc.py\"}")};
		c->msgs[nm++] = (st_message){STR("user"), &c->parts[np], 1};
		c->parts[np++] = (st_part){.type = STR("tool_result"), .call_id = id, .name = STR("bash"),
					   .status = STR("ok"), .text = STR("def add(a, b):\n    return a - b\n")};
	}
	c->req = (st_model_request){.model = {(char *)model, strlen(model)}, .system = STR("You are Sting's agent."),
				    .messages = c->msgs, .n_messages = nm, .tools = c->tools, .n_tools = 2,
				    .max_tokens = 4096};
}

/* Send req to a fake server answering 400 and return the request (head + body). */
static char *capture(const st_model_request *req, const char *base_env)
{
	fake_server s = {.nresp = 1};
	char *r400 = http_resp("400 Bad Request", NULL, "application/json", "{}");
	s.resp[0] = FS(r400, 0, 0, false);
	CHECK(fs_start(&s) == 0);
	set_base(base_env, &s);
	res r = {0};
	r.loop = st_loop_new();
	st_llm_handler h = {.ud = &r, .on_delta = on_delta, .on_tool = on_tool, .on_finish = on_finish};
	r.call = st_llm_stream(r.loop, req, &h);
	CHECK(r.call != NULL);
	if (r.call)
		st_loop_run(r.loop);
	st_loop_free(r.loop);
	shutdown(s.lfd, SHUT_RDWR);
	pthread_join(s.th, NULL);
	close(s.lfd);
	char *got = s.req[0];
	s.req[0] = NULL;
	for (int i = 0; i < FS_MAX; i++)
		free(s.req[i]);
	free(r400);
	res_free(&r);
	return got;
}

static void golden(const char *name, const char *req)
{
	char path[256];
	snprintf(path, sizeof path, "tests/testdata/%s", name);
	FILE *f = fopen(path, "rb");
	CHECK(f != NULL);
	if (!f)
		return;
	static char want[65536];
	size_t n = fread(want, 1, sizeof want - 1, f);
	fclose(f);
	want[n] = '\0';
	CHECK(n && want[n - 1] == '\n');
	want[--n] = '\0';
	const char *body = req ? strstr(req, "\r\n\r\n") : NULL;
	body = body ? body + 4 : "";
	if (strcmp(body, want)) {
		fprintf(stderr, "%s differs from golden:\n got  %s\n want %s\n", name, body, want);
		failures++;
	}
}

static int count_markers(const char *s)
{
	int n = 0;
	while ((s = strstr(s, ",\"cache_control\":{\"type\":\"ephemeral\"}")))
		n++, s++;
	return n;
}

static void test_cache_goldens(void)
{
	reset_env();
	setenv("ANTHROPIC_API_KEY", "tok", 1);
	convo *c = calloc(1, sizeof *c);
	conversation(c, "anthropic/claude-haiku-4-5", 1);
	char *got = capture(&c->req, "STING_ANTHROPIC_BASE_URL");
	golden("anthropic_apikey_turn1.json", got);
	free(got);
	conversation(c, "anthropic/claude-haiku-4-5", 3);
	got = capture(&c->req, "STING_ANTHROPIC_BASE_URL");
	golden("anthropic_apikey_turn3.json", got);
	free(got);

	/* markers: tools + system + the last two user turns, never more than 4;
	 * without the markers turn n is a byte prefix of turn n+1 */
	char *prev = NULL;
	for (int n = 1; n <= 12; n++) {
		conversation(c, "anthropic/claude-sonnet-4-6", n);
		got = capture(&c->req, "STING_ANTHROPIC_BASE_URL");
		char *body = got ? strstr(got, "\r\n\r\n") + 4 : NULL;
		CHECK(body && count_markers(body) == (n + 2 < 4 ? n + 2 : 4));
		/* strip markers, cut at the end of "messages" */
		st_buf b = {0};
		for (const char *p = body ? body : ""; *p;) {
			const char *m = strstr(p, ",\"cache_control\":{\"type\":\"ephemeral\"}");
			size_t k = m ? (size_t)(m - p) : strlen(p);
			st_buf_put(&b, p, k);
			p += k;
			if (m)
				p += strlen(",\"cache_control\":{\"type\":\"ephemeral\"}");
		}
		char *tools = b.p ? strstr(b.p, "],\"tools\":") : NULL;
		if (tools)
			*tools = '\0';
		if (prev)
			CHECK(b.p && !strncmp(b.p, prev, strlen(prev)));
		free(prev);
		prev = b.p;
		free(got);
	}
	free(prev);

	/* OAuth: identity block unmarked, the system block marked */
	unsetenv("ANTHROPIC_API_KEY");
	setenv("STING_TEST_AUTH_ANTHROPIC", "[{\"provider\":\"anthropic\",\"kind\":\"oauth\",\"token\":\"tok\",\"source\":\"claude-code\",\"credential_id\":\"claude-row\",\"expires_ms\":9999999999999}]", 1);
	conversation(c, "anthropic/claude-haiku-4-5", 2);
	got = capture(&c->req, "STING_ANTHROPIC_BASE_URL");
	golden("anthropic_oauth_turn2.json", got);
	free(got);
	/* no_cache (one-shot judge calls): no markers anywhere, nothing else changes */
	c->req.no_cache = true;
	got = capture(&c->req, "STING_ANTHROPIC_BASE_URL");
	golden("anthropic_oauth_nocache_turn2.json", got);
	CHECK(got && !strstr(got, "cache_control"));
	free(got);

	/* OpenAI API key and Codex: prompt_cache_key; Codex also session-id */
	setenv("OPENAI_API_KEY", "tok", 1);
	conversation(c, "openai/gpt-5.5", 2);
	c->parts[1].call_id = STR("rs_1"); /* an OpenAI reasoning item */
	got = capture(&c->req, "STING_OPENAI_BASE_URL");
	golden("openai_apikey_turn2.json", got);
	CHECK(got && !strcasestr(got, "\r\nsession-id:"));
	free(got);
	c->req.no_cache = true;
	got = capture(&c->req, "STING_OPENAI_BASE_URL");
	CHECK(got && !strstr(got, "prompt_cache_key") && strstr(got, "\"max_output_tokens\":4096,\"include\":[\"reasoning.encrypted_content\"],\"store\":false,"));
	free(got);
	c->req.no_cache = false;
	unsetenv("OPENAI_API_KEY");
	setenv("STING_TEST_AUTH_OPENAI", "[{\"provider\":\"openai-codex\",\"kind\":\"oauth\",\"token\":\"tok\",\"account_id\":\"acct\",\"source\":\"codex\",\"credential_id\":\"codex-row\",\"expires_ms\":9999999999999}]", 1);
	got = capture(&c->req, "STING_CODEX_BASE_URL");
	golden("codex_turn2.json", got);
	CHECK(got && strstr(got, "\r\nsession-id: ed483e63-4e6e-8a21-ac2c-f4d910d02ffb\r\n") &&
	      strstr(got, "\r\nChatGPT-Account-ID: acct\r\n"));
	free(got);
	c->req.no_cache = true; /* no prompt_cache_key, no session-id */
	got = capture(&c->req, "STING_CODEX_BASE_URL");
	CHECK(got && !strstr(got, "prompt_cache_key") && !strcasestr(got, "\r\nsession-id:") &&
	      strstr(got, "\"include\":[\"reasoning.encrypted_content\"],\"store\":false,\"stream\":true}"));
	free(got);
	c->req.no_cache = false;
	/* the key is stable across turns and differs between tasks */
	conversation(c, "openai/gpt-5.5", 7);
	got = capture(&c->req, "STING_CODEX_BASE_URL");
	CHECK(got && strstr(got, "\"prompt_cache_key\":\"ed483e63-4e6e-8a21-ac2c-f4d910d02ffb\""));
	free(got);
	conversation(c, "openai/gpt-5.5", 1);
	c->parts[0].text = STR("another task");
	got = capture(&c->req, "STING_CODEX_BASE_URL");
	CHECK(got && strstr(got, "\"prompt_cache_key\":\"") && !strstr(got, "ed483e63-4e6e-8a21-ac2c-f4d910d02ffb"));
	free(got);
	free(c);
}

int main(int argc, char **argv)
{
	if (argc > 1 && getenv("STING_TEST_AUTH_ACTIVE"))
		return auth_fixture_main(argc, argv);
	auth_fixture_setup();
	snprintf(home, sizeof home, "%s/sting-test-llm-XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
	CHECK(mkdtemp(home) != NULL);
	setenv("HOME", home, 1);
	setenv("XDG_CONFIG_DIRS", home, 1); /* no system configuration */
	unsetenv("STING_CONFIG");
	unsetenv("STING_MODEL");
	test_start_errors();
	test_anthropic_stream();
	test_anthropic_gating();
	test_anthropic_retry_and_errors();
	test_cancel();
	test_openai_stream();
	test_actual_provider_header();
	test_codex_oauth();
	test_claude_401_refresh();
	test_proxy();
	test_proxy_env_override();
	test_cache_goldens();
	char cmd[512];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", home);
	CHECK(system(cmd) == 0);
	if (failures) {
		fprintf(stderr, "test_llm: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_llm: ok");
	return 0;
}
