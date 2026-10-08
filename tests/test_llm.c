/* test_llm.c - Anthropic and OpenAI streaming adapters and credential
 * handling against scripted loopback servers, with a temporary HOME (the
 * real credential stores are never touched): fragmented SSE, thinking
 * signatures, tool-call gating, usage, 429-before-stream retry, mid-stream
 * errors, cancel, Codex OAuth headers, 401 -> refresh -> retry with atomic
 * write-back, expiry refresh, single-flight refresh, source priority. */
#include "sting/auth.h"
#include "sting/config.h"
#include "sting/json.h"
#include "sting/llm.h"
#include "sting/loop.h"

#include <dirent.h>
#include <signal.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>

#include "fake_server.h"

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

static void write_file(const char *path, const char *data, mode_t mode)
{
	char dir[512];
	snprintf(dir, sizeof dir, "%s", path);
	for (char *p = dir + 1; *p; p++)
		if (*p == '/') {
			*p = '\0';
			mkdir(dir, 0700);
			*p = '/';
		}
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
	ssize_t w = write(fd, data, strlen(data));
	(void)w;
	fchmod(fd, mode);
	close(fd);
}

static char *slurp(const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f)
		return NULL;
	static char buf[65536];
	size_t n = fread(buf, 1, sizeof buf - 1, f);
	buf[n] = '\0';
	fclose(f);
	return buf;
}

static int count_dir_entries(const char *dir)
{
	DIR *d = opendir(dir);
	int n = 0;
	struct dirent *e;
	while (d && (e = readdir(d)))
		if (e->d_name[0] != '.' || (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")))
			n++;
	if (d)
		closedir(d);
	return n;
}

static void b64url(st_buf *b, const char *s)
{
	size_t start = b->n;
	st_b64_encode(b, (const uint8_t *)s, strlen(s));
	while (b->n > start && b->p[b->n - 1] == '=')
		b->n--;
	b->p[b->n] = '\0';
	for (size_t i = start; i < b->n; i++)
		b->p[i] = b->p[i] == '+' ? '-' : b->p[i] == '/' ? '_' : b->p[i];
}

/* header.payload.sig with the given payload JSON */
static char *jwt(const char *payload)
{
	st_buf b = {0};
	b64url(&b, "{\"alg\":\"none\"}");
	st_buf_putc(&b, '.');
	b64url(&b, payload);
	st_buf_puts(&b, ".sig");
	return b.p;
}

static void reset_env(void)
{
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
	req.model = (st_str){"mistral/x", 9};
	CHECK(st_llm_stream(l, &req, &h) == NULL && strstr(st_errmsg(), "bad_request"));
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

static void test_codex_oauth_and_expiry_refresh(void)
{
	reset_env();
	int64_t now = st_now_ns() / 1000000000;
	char payload[256];
	snprintf(payload, sizeof payload,
		 "{\"exp\":%lld,\"https://api.openai.com/auth\":{\"chatgpt_account_id\":\"acct-from-jwt\"}}",
		 (long long)(now - 60));
	char *expired = jwt(payload);
	snprintf(payload, sizeof payload, "{\"exp\":%lld,\"https://api.openai.com/auth\":{\"chatgpt_account_id\":"
					  "\"acct-from-jwt\"}}",
		 (long long)(now + 3600));
	char *fresh = jwt(payload);
	char path[512], file[8192];
	snprintf(path, sizeof path, "%s/.codex/auth.json", home);
	snprintf(file, sizeof file,
		 "{\n  \"OPENAI_API_KEY\": null,\n  \"tokens\": {\n    \"id_token\": \"old.id.tok\",\n    "
		 "\"access_token\": \"%s\",\n    \"refresh_token\": \"rt-1\",\n    \"account_id\": \"acct-123\"\n  },\n  "
		 "\"last_refresh\": \"2026-01-01T00:00:00Z\",\n  \"extra\": [1, {\"a\": \"<&>\"}]\n}",
		 expired);
	write_file(path, file, 0600);
	st_buf tok = {0};
	st_buf_printf(&tok, "{\"access_token\":\"%s\",\"refresh_token\":\"rt-2\",\"id_token\":\"new.id.tok\"}", fresh);
	char *tokr = http_resp("200 OK", NULL, "application/json", tok.p);
	fake_server ts = {.nresp = 1};
	ts.resp[0] = FS(tokr, 0, 0, false);
	CHECK(fs_start(&ts) == 0);
	char turl[64];
	snprintf(turl, sizeof turl, "http://127.0.0.1:%d/oauth/token", ts.port);
	st_auth_set_token_url("openai", turl);

	char *resp = sse_resp(openai_sse);
	fake_server s = {.nresp = 1};
	s.resp[0] = FS(resp, 0, 0, false);
	CHECK(fs_start(&s) == 0);
	set_base("STING_CODEX_BASE_URL", &s);
	res r = {0};
	run_call(&r, "openai/gpt-test", false);
	shutdown(s.lfd, SHUT_RDWR);
	pthread_join(s.th, NULL);
	shutdown(ts.lfd, SHUT_RDWR);
	pthread_join(ts.th, NULL);
	CHECK(r.finished == 1 && !r.err_code[0]);
	/* refresh request: codex-rs JSON, sorted keys */
	CHECK(ts.req[0] && strstr(ts.req[0], "POST /oauth/token HTTP/1.1\r\n") &&
	      strstr(ts.req[0], "{\"client_id\":\"app_EMoamEEZ73f0CkXaXp7hrann\",\"grant_type\":\"refresh_token\","
				"\"refresh_token\":\"rt-1\"}"));
	/* the call used the refreshed token and Codex headers */
	const char *req = s.req[0];
	char want[1024];
	snprintf(want, sizeof want, "Authorization: Bearer %s\r\n", fresh);
	CHECK(req && !strncmp(req, "POST /responses HTTP/1.1\r\n", 26) && strstr(req, want));
	CHECK(req && strstr(req, "ChatGPT-Account-ID: acct-123\r\n") && strstr(req, "originator: codex_cli_rs\r\n") &&
	      strstr(req, "OpenAI-Beta: responses=experimental\r\n"));
	const char *body = req ? strstr(req, "\r\n\r\n") + 4 : "";
	CHECK(strstr(body, "\"instructions\":\"You are a helpful assistant.\"") && !strstr(body, "max_output_tokens") &&
	      strstr(body, "\"store\":false"));
	/* write-back: tokens replaced, last_refresh stamped, everything else kept,
	 * still pretty, same mode */
	char *after = slurp(path);
	CHECK(after && strstr(after, "\"refresh_token\": \"rt-2\"") && strstr(after, "\"id_token\": \"new.id.tok\"") &&
	      strstr(after, fresh));
	CHECK(after && strstr(after, "\"account_id\": \"acct-123\"") && strstr(after, "\"OPENAI_API_KEY\": null") &&
	      strstr(after, "\"a\": \"<&>\"") && !strstr(after, "2026-01-01T00:00:00Z") &&
	      strstr(after, "\"last_refresh\": \"20"));
	CHECK(after && !strncmp(after, "{\n  \"OPENAI_API_KEY\"", 20));
	struct stat sb;
	CHECK(stat(path, &sb) == 0 && (sb.st_mode & 0777) == 0600);
	char dir[512];
	snprintf(dir, sizeof dir, "%s/.codex", home);
	CHECK(count_dir_entries(dir) == 1); /* no temp files left */
	close(s.lfd);
	close(ts.lfd);
	for (int i = 0; i < FS_MAX; i++) {
		free(s.req[i]);
		free(ts.req[i]);
	}
	st_auth_set_token_url("openai", NULL);
	free(resp);
	free(tokr);
	st_buf_free(&tok);
	free(expired);
	free(fresh);
	res_free(&r);
}

static void test_claude_401_refresh(void)
{
	reset_env();
	char path[512];
	snprintf(path, sizeof path, "%s/.claude/.credentials.json", home);
	long long future = (long long)(st_now_ns() / 1000000) + 3600000;
	char file[1024];
	snprintf(file, sizeof file,
		 "{\"claudeAiOauth\":{\"accessToken\":\"sk-ant-oat-old\",\"refreshToken\":\"sk-ant-ort-old\","
		 "\"expiresAt\":%lld,\"scopes\":[\"user:inference\",\"user:profile\"],\"subscriptionType\":\"max\"},"
		 "\"mcpOAuth\":{\"x\":1}}",
		 future);
	write_file(path, file, 0600);
	char *tokr = http_resp("200 OK", NULL, "application/json",
			       "{\"access_token\":\"sk-ant-oat-new\",\"refresh_token\":\"sk-ant-ort-new\",\"expires_in\":7200,"
			       "\"account\":{\"uuid\":\"u\",\"email_address\":\"e@x\"}}");
	fake_server ts = {.nresp = 1};
	ts.resp[0] = FS(tokr, 0, 0, false);
	CHECK(fs_start(&ts) == 0);
	char turl[64];
	snprintf(turl, sizeof turl, "http://127.0.0.1:%d/v1/oauth/token", ts.port);
	st_auth_set_token_url("anthropic", turl);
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
	int64_t t0 = st_now_ns() / 1000000;
	run_call(&r, "anthropic/claude-haiku-4-5", false);
	shutdown(s.lfd, SHUT_RDWR);
	pthread_join(s.th, NULL);
	shutdown(ts.lfd, SHUT_RDWR);
	pthread_join(ts.th, NULL);
	CHECK(r.finished == 1 && !r.err_code[0]);
	CHECK(s.req[0] && strstr(s.req[0], "Authorization: Bearer sk-ant-oat-old\r\n"));
	CHECK(s.req[1] && strstr(s.req[1], "Authorization: Bearer sk-ant-oat-new\r\n"));
	CHECK(s.req[1] && strstr(s.req[1], "anthropic-beta: claude-code-20250219,oauth-2025-04-20\r\n") &&
	      strstr(s.req[1], "User-Agent: claude-cli/2.1.280 (external, cli)\r\n") && strstr(s.req[1], "x-app: cli\r\n") &&
	      !strstr(s.req[1], "x-api-key"));
	CHECK(s.req[1] && strstr(s.req[1], "\"system\":[{\"type\":\"text\",\"text\":\"You are Claude Code, Anthropic's "
					   "official CLI for Claude.\",\"cache_control\":{\"type\":\"ephemeral\"}}]"));
	CHECK(ts.req[0] && strstr(ts.req[0], "{\"grant_type\":\"refresh_token\",\"client_id\":"
					     "\"9d1c250a-e61b-44d9-88ed-5944d1962f5e\",\"refresh_token\":\"sk-ant-ort-old\"}") &&
	      strstr(ts.req[0], "anthropic-beta: oauth-2025-04-20\r\n") &&
	      strstr(ts.req[0], "User-Agent: anthropic-sdk-typescript/0.112.1 userOAuthProvider\r\n"));
	char *after = slurp(path);
	CHECK(after && strstr(after, "\"accessToken\":\"sk-ant-oat-new\"") &&
	      strstr(after, "\"refreshToken\":\"sk-ant-ort-new\"") &&
	      strstr(after, "\"scopes\":[\"user:inference\",\"user:profile\"]") && strstr(after, "\"mcpOAuth\":{\"x\":1}"));
	st_arena *a = st_arena_new(0);
	st_json *v = after ? st_json_parse(a, after, strlen(after)) : NULL;
	int64_t exp = 0;
	CHECK(st_json_get_int(st_json_get(v, "claudeAiOauth"), "expiresAt", &exp) == 0 && exp >= t0 + 7200000 &&
	      exp < t0 + 7300000);
	st_arena_free(a);
	struct stat sb;
	CHECK(stat(path, &sb) == 0 && (sb.st_mode & 0777) == 0600);
	close(s.lfd);
	close(ts.lfd);
	for (int i = 0; i < FS_MAX; i++) {
		free(s.req[i]);
		free(ts.req[i]);
	}
	st_auth_set_token_url("anthropic", NULL);
	free(tokr);
	free(r401);
	free(okr);
	res_free(&r);
}

/* ---- auth: sources and single-flight refresh ---- */

typedef struct {
	int calls;
	char token[64];
	char err[256];
	st_loop *loop;
	int *pending;
} refresh_res;

static void refresh_cb(void *ud, const st_cred *fresh, const char *err)
{
	refresh_res *r = ud;
	r->calls++;
	if (fresh)
		snprintf(r->token, sizeof r->token, "%s", fresh->token);
	if (err)
		snprintf(r->err, sizeof r->err, "%s", err);
	if (--*r->pending == 0)
		st_loop_stop(r->loop);
}

static void test_sources_and_single_flight(void)
{
	reset_env();
	char cfg[300], path[512];
	snprintf(cfg, sizeof cfg, "%s/xdg", home);
	setenv("XDG_CONFIG_HOME", cfg, 1);
	snprintf(path, sizeof path, "%s/sting/auth.json", cfg);
	write_file(path,
		   "{\"anthropic\":[{\"kind\":\"oauth\",\"access\":\"a0\",\"refresh\":\"r0\",\"expires\":1},"
		   "{\"kind\":\"api_key\",\"access\":\"a1\"}],\"openai\":[]}\n",
		   0600);
	char cpath[512];
	snprintf(cpath, sizeof cpath, "%s/.claude/.credentials.json", home);
	write_file(cpath, "{\"claudeAiOauth\":{\"accessToken\":\"cc\",\"refreshToken\":\"ccr\",\"expiresAt\":9999999999999}}",
		   0600);
	setenv("STING_ANTHROPIC_API_KEY", "envkey", 1);
	st_cred *v;
	size_t n;
	CHECK(st_auth_sources("anthropic", &v, &n) == 0 && n == 4);
	if (n == 4) {
		CHECK(!strcmp(v[0].source, "env:STING_ANTHROPIC_API_KEY") && !strcmp(v[0].kind, "api_key"));
		CHECK(!strcmp(v[1].source, "sting#0") && !strcmp(v[1].kind, "oauth") && st_cred_expired(&v[1], 2));
		CHECK(!strcmp(v[2].source, "sting#1") && !strcmp(v[2].kind, "api_key") && !st_cred_expired(&v[2], 2));
		CHECK(!strcmp(v[3].source, "claude-code") && !strcmp(v[3].token, "cc") &&
		      !st_cred_expired(&v[3], st_now_ns() / 1000000));
	}
	/* two refreshes of sting#0 share one token request */
	char *tokr = http_resp("200 OK", NULL, "application/json", "{\"access_token\":\"a0-new\",\"expires_in\":60}");
	fake_server ts = {.nresp = 2};
	ts.resp[0] = FS(tokr, 0, 20000, false);
	ts.resp[1] = FS(tokr, 0, 0, false);
	CHECK(fs_start(&ts) == 0);
	char turl[64];
	snprintf(turl, sizeof turl, "http://127.0.0.1:%d/t", ts.port);
	st_auth_set_token_url("anthropic", turl);
	st_loop *l = st_loop_new();
	int pending = 2;
	refresh_res r1 = {.loop = l, .pending = &pending}, r2 = {.loop = l, .pending = &pending};
	if (n == 4) {
		st_auth_refresh(l, &v[1], refresh_cb, &r1);
		st_auth_refresh(l, &v[1], refresh_cb, &r2);
		st_loop_run(l);
	}
	CHECK(r1.calls == 1 && r2.calls == 1 && !strcmp(r1.token, "a0-new") && !strcmp(r2.token, "a0-new"));
	CHECK(__atomic_load_n(&ts.served, __ATOMIC_SEQ_CST) == 1);
	char *after = slurp(path);
	CHECK(after && strstr(after, "\"access\":\"a0-new\"") && strstr(after, "\"refresh\":\"r0\"") &&
	      strstr(after, "{\"kind\":\"api_key\",\"access\":\"a1\"}") && after[strlen(after) - 1] == '\n');
	/* api keys cannot be refreshed: error delivered asynchronously */
	pending = 1;
	refresh_res r3 = {.loop = l, .pending = &pending};
	if (n == 4) {
		st_auth_refresh(l, &v[2], refresh_cb, &r3);
		CHECK(r3.calls == 0);
		st_loop_run(l);
	}
	CHECK(r3.calls == 1 && strstr(r3.err, "no refresh token"));
	st_loop_free(l);
	fs_stop(&ts);
	st_auth_set_token_url("anthropic", NULL);
	st_creds_free(v, n);
	/* a corrupt store is an error, not silently skipped */
	write_file(path, "{\"anthropic\":", 0600);
	CHECK(st_auth_sources("anthropic", &v, &n) < 0 && strstr(st_errmsg(), "auth.json"));
	free(tokr);

	/* JWT claims */
	st_arena *a = st_arena_new(0);
	char *t = jwt("{\"exp\":5,\"https://api.openai.com/auth\":{\"chatgpt_account_id\":\"z\"}}");
	st_json *c = st_jwt_claims(a, t);
	int64_t e = 0;
	CHECK(c && st_json_get_int(c, "exp", &e) == 0 && e == 5);
	CHECK(st_jwt_claims(a, "not-a-jwt") == NULL && st_jwt_claims(a, "a.b.c.d") == NULL);
	free(t);
	st_arena_free(a);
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
	int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	struct sockaddr_in sa = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port),
				 .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
	for (int i = 0; i < 100 && connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0; i++) {
		close(fd);
		usleep(50000);
		fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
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

static void test_proxy(void)
{
	reset_env();
	char cfg[300], path[512];
	snprintf(cfg, sizeof cfg, "%s/xdg", home);
	setenv("XDG_CONFIG_HOME", cfg, 1);
	snprintf(path, sizeof path, "%s/sting/auth.json", cfg);
	write_file(path, "{\"anthropic\":[{\"kind\":\"api_key\",\"access\":\"k2\"}]}", 0600);
	setenv("STING_ANTHROPIC_API_KEY", "k1", 1);
	char payload[256];
	snprintf(payload, sizeof payload, "{\"exp\":%lld,\"https://api.openai.com/auth\":{\"chatgpt_account_id\":\"acct-9\"}}",
		 (long long)(st_now_ns() / 1000000000 + 3600));
	char *at = jwt(payload), codex[2048], cpath[512];
	snprintf(cpath, sizeof cpath, "%s/.codex/auth.json", home);
	snprintf(codex, sizeof codex, "{\"OPENAI_API_KEY\":null,\"tokens\":{\"access_token\":\"%s\",\"refresh_token\":\"r\","
				      "\"account_id\":\"acct-9\"},\"last_refresh\":\"2026-10-08T00:00:00Z\"}",
		 at);
	write_file(cpath, codex, 0600);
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
	/* a stream whose upstream connection stays open after message_stop */
	char *held = sse_resp("event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"model\":\"m\","
			      "\"usage\":{\"input_tokens\":7,\"output_tokens\":1}}}\n\nevent: message_delta\ndata: "
			      "{\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"},\"usage\":"
			      "{\"output_tokens\":2}}\n\nevent: message_stop\ndata: {\"type\":\"message_stop\"}\n\n");
	held[strlen(held) - 5] = '\0'; /* drop the final 0-chunk: the body never ends */
	fake_server up = {.nresp = 6};
	up.resp[0] = FS(r429, 0, 0, false);
	up.resp[1] = FS(ok, 0, 0, false);
	up.resp[2] = FS(ok, 0, 0, false);
	up.resp[3] = FS(cr.p, 50, 1000, false);
	up.resp[4] = FS(fr.p, 0, 0, false);
	up.resp[5] = FS(held, 0, 0, true);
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
			    "{\"accounts\":[{\"provider\":\"anthropic\",\"account\":\"env:STING_ANTHROPIC_API_KEY\","
			    "\"account_id\":\"\",\"requests\":1,\"errors\":1,\"input_tokens\":0,\"output_tokens\":0,"
			    "\"cache_read_tokens\":0,\"cache_write_tokens\":0},{\"provider\":\"anthropic\",\"account\":"
			    "\"sting#0\",\"account_id\":\"\",\"requests\":2,\"errors\":0,\"input_tokens\":20,\"output_tokens\":6,"
			    "\"cache_read_tokens\":4,\"cache_write_tokens\":0},{\"provider\":\"openai\",\"account\":\"codex\","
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
	CHECK(list && list->child && !strncmp(list->child->raw, "{\"seq\":1,\"start_ns\":", 20) &&
	      strstr(list->child->raw, "\"first_byte_ns\":") < strstr(list->child->raw, "\"provider\":\"anthropic\",\"account\":"
										 "\"sting#0\",\"model\":\"m\",\"path\":"
										 "\"/v1/messages\",\"stream\":false,\"status\":200,"
										 "\"input_tokens\":10,\"output_tokens\":3,"
										 "\"cache_read_tokens\":2,\"cache_write_tokens\":0}"));
	st_arena_free(a);
	resp = proxy_req(port, "GET /v1/requests?since=3 HTTP/1.1\r\nHost: x\r\nx-api-key: sekret\r\n\r\n");
	CHECK(strstr(resp, "{\"requests\":[{\"seq\":4,") && strstr(resp, ",{\"seq\":5,") && !strstr(resp, "\"seq\":3"));
	/* the client reads up to message_stop and hangs up while the upstream
	 * connection is still open: the tokens still count for the account */
	req = post("/v1/messages", "Authorization: Bearer sekret\r\n",
		   "{\"model\":\"m\",\"stream\":true,\"max_tokens\":8,\"messages\":[]}");
	{
		int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
		struct sockaddr_in sa = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port),
					 .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
		CHECK(connect(fd, (struct sockaddr *)&sa, sizeof sa) == 0);
		ssize_t w = send(fd, req, strlen(req), MSG_NOSIGNAL);
		(void)w;
		static char got[8192];
		size_t gn = 0;
		ssize_t r;
		while (gn < sizeof got - 1 && (r = read(fd, got + gn, sizeof got - 1 - gn)) > 0) {
			gn += (size_t)r;
			got[gn] = '\0';
			if (strstr(got, "message_stop"))
				break;
		}
		CHECK(strstr(got, "message_stop") != NULL);
		close(fd);
	}
	free(req);
	usleep(200000);
	resp = proxy_req(port, "GET /v1/usage HTTP/1.1\r\nHost: x\r\nAuthorization: Bearer sekret\r\n\r\n");
	CHECK(strstr(resp, "\"account\":\"sting#0\",\"account_id\":\"\",\"requests\":3,\"errors\":0,\"input_tokens\":27,"
			   "\"output_tokens\":8,") != NULL);
	resp = proxy_req(port, "GET /v1/requests?since=5 HTTP/1.1\r\nHost: x\r\nAuthorization: Bearer sekret\r\n\r\n");
	CHECK(strstr(resp, "\"seq\":6,") && strstr(resp, "\"stream\":true,\"status\":200,\"input_tokens\":7,\"output_tokens\":2,"));
	kill(pid, SIGTERM);
	waitpid(pid, NULL, 0);
	shutdown(up.lfd, SHUT_RDWR);
	pthread_join(up.th, NULL);
	CHECK(up.req[0] && strstr(up.req[0], "x-api-key: k1\r\n") && !strstr(up.req[0], "client-secret") &&
	      !strstr(up.req[0], "sekret"));
	CHECK(up.req[1] && strstr(up.req[1], "x-api-key: k2\r\n") && strstr(up.req[1], body));
	CHECK(up.req[2] && strstr(up.req[2], "x-api-key: k2\r\n") && !strstr(up.req[2], "sekret"));
	char auth_hdr[1200];
	snprintf(auth_hdr, sizeof auth_hdr, "Authorization: Bearer %s\r\n", at);
	CHECK(up.req[3] && !strncmp(up.req[3], "POST /responses HTTP/1.1", 24) && strstr(up.req[3], auth_hdr) &&
	      strstr(up.req[3], "ChatGPT-Account-ID: acct-9\r\n"));
	CHECK(up.req[3] && strstr(up.req[3], "{\"instructions\":\"You are a helpful assistant.\",\"model\":\"gpt-x\","
					     "\"input\":[{\"role\":\"user\",\"content\":\"hi\"}],\"stream\":true,"
					     "\"store\":false}"));
	close(up.lfd);
	for (int k = 0; k < FS_MAX; k++)
		free(up.req[k]);
	free(r429);
	free(ok);
	free(held);
	free(at);
	st_buf_free(&cr);
	st_buf_free(&fr);
}

int cmd_login(int argc, char **argv);

/* sting login claude with a pasted bare code: JSON exchange, account stored
 * in the Sting store (0600), a second login of the same account replaces it. */
static void test_login(void)
{
	reset_env();
	char cfg[300], path[512];
	snprintf(cfg, sizeof cfg, "%s/xdg", home);
	setenv("XDG_CONFIG_HOME", cfg, 1);
	snprintf(path, sizeof path, "%s/sting/auth.json", cfg);
	char *tokr = http_resp("200 OK", NULL, "application/json",
			       "{\"access_token\":\"at-1\",\"refresh_token\":\"rt-1\",\"expires_in\":3600,"
			       "\"account\":{\"uuid\":\"acct-u\",\"email_address\":\"me@example.com\"}}");
	fake_server ts = {.nresp = 2};
	ts.resp[0] = FS(tokr, 0, 0, false);
	ts.resp[1] = FS(tokr, 0, 0, false);
	CHECK(fs_listen(&ts) == 0);
	char turl[64];
	snprintf(turl, sizeof turl, "http://127.0.0.1:%d/v1/oauth/token", ts.port);
	fflush(stdout);
	pid_t pids[2];
	for (int k = 0; k < 2; k++) {
		int in[2];
		CHECK(pipe(in) == 0);
		pids[k] = fork();
		if (pids[k] == 0) {
			dup2(in[0], 0);
			close(in[1]);
			int devnull = open("/dev/null", O_WRONLY);
			dup2(devnull, 1);
			st_auth_set_token_url("anthropic", turl);
			char *argv[] = {"login", "claude", NULL};
			_exit(cmd_login(2, argv));
		}
		close(in[0]);
		ssize_t w = write(in[1], "the-code\n", 9);
		(void)w;
		if (k == 0)
			CHECK(fs_run(&ts) == 0);
		int st = -1;
		waitpid(pids[k], &st, 0);
		CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
		close(in[1]);
	}
	shutdown(ts.lfd, SHUT_RDWR);
	pthread_join(ts.th, NULL);
	CHECK(ts.req[0] && strstr(ts.req[0], "{\"grant_type\":\"authorization_code\",\"client_id\":"
					     "\"9d1c250a-e61b-44d9-88ed-5944d1962f5e\",\"code\":\"the-code\","
					     "\"redirect_uri\":\"http://localhost:54545/callback\",\"code_verifier\":\""));
	CHECK(ts.req[0] && strstr(ts.req[0], "\"state\":\""));
	char *after = slurp(path);
	CHECK(after && !strncmp(after, "{\"anthropic\":[{\"kind\":\"oauth\",\"access\":\"at-1\",\"refresh\":\"rt-1\","
				       "\"expires\":", 58));
	CHECK(after && strstr(after, "\"account_id\":\"acct-u\",\"email\":\"me@example.com\"}]}") &&
	      !strstr(after, "},{")); /* replaced, not duplicated */
	struct stat sb;
	CHECK(stat(path, &sb) == 0 && (sb.st_mode & 0777) == 0600);
	st_cred *v;
	size_t n;
	CHECK(st_auth_sources("anthropic", &v, &n) == 0 && n == 1 && !strcmp(v[0].source, "sting#0") &&
	      !strcmp(v[0].token, "at-1") && !st_cred_expired(&v[0], st_now_ns() / 1000000));
	st_creds_free(v, n);
	close(ts.lfd);
	for (int i = 0; i < FS_MAX; i++)
		free(ts.req[i]);
	free(tokr);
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
	char cpath[512], file[256];
	snprintf(cpath, sizeof cpath, "%s/.claude/.credentials.json", home);
	snprintf(file, sizeof file, "{\"claudeAiOauth\":{\"accessToken\":\"tok\",\"refreshToken\":\"r\",\"expiresAt\":%lld}}",
		 (long long)(st_now_ns() / 1000000) + 3600000);
	write_file(cpath, file, 0600);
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
	snprintf(cpath, sizeof cpath, "%s/.codex/auth.json", home);
	write_file(cpath, "{\"tokens\":{\"access_token\":\"tok\",\"refresh_token\":\"r\",\"account_id\":\"acct\"}}", 0600);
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

int main(void)
{
	snprintf(home, sizeof home, "/tmp/sting-test-llm-XXXXXX");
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
	test_codex_oauth_and_expiry_refresh();
	test_claude_401_refresh();
	test_sources_and_single_flight();
	test_proxy();
	test_login();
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
