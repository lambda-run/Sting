/* Isolated gateway transport/ownership regressions. Self-exec stands in for
 * the embedded helper; no real credentials, helper build or upstream network. */
#include "sting/auth_helper.h"
#include "sting/json.h"
#include "sting/llm.h"
#include "sting/config.h"
#include "host.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <sys/wait.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#include "fake_server.h"

static const char *self_exe(void)
{
#if defined(__APPLE__)
	static char path[4096];
	uint32_t n = sizeof path;
	if (_NSGetExecutablePath(path, &n) < 0)
		return "/nonexistent/helper";
	return path;
#else
	return self_exe();
#endif
}

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); failures++; } } while (0)
static const char success[] =
	"{\"type\":\"delta\",\"channel\":\"thinking\",\"text\":\"reason\"}\n"
	"{\"type\":\"delta\",\"channel\":\"text\",\"text\":\"answer\"}\n"
	"{\"type\":\"tool\",\"call_id\":\"call-1\",\"name\":\"lookup\",\"args\":{\"q\":1}}\n"
	"{\"type\":\"done\",\"message\":{\"role\":\"assistant\",\"parts\":["
	"{\"type\":\"thinking\",\"text\":\"reason\",\"signature\":\"opaque+signature/==\"},"
	"{\"type\":\"text\",\"text\":\"answer\",\"signature\":\"sting-auth:content-v1:text-final\"},"
	"{\"type\":\"tool_call\",\"call_id\":\"call-1\",\"name\":\"lookup\",\"args\":{\"q\":1},"
	"\"signature\":\"sting-auth:content-v1:tool-final\"}]},"
	"\"done\":{\"model\":\"actual-provider/organization/actual-model\",\"stop\":\"tool_use\","
	"\"usage\":{\"input_tokens\":11,\"output_tokens\":7,\"cache_read_tokens\":3,\"cache_write_tokens\":2}}}\n";

static char *response(const char *body)
{
	st_buf b = {0};
	st_buf_printf(&b, "HTTP/1.1 200 OK\r\nContent-Type: application/x-ndjson\r\nContent-Length: %zu\r\n\r\n%s", strlen(body), body);
	return b.p;
}

/* Invoked only after st_auth_helper_exec/posix_spawn, not by the test runner. */
static int fixture(int argc, char **argv)
{
	const char *import = getenv("STING_AUTH_IMPORT_LEGACY");
	if (!import || strcmp(import, "1")) return 90;
	if (!strcmp(argv[1], "providers")) { puts("[\"custom-provider\"]"); return 0; }
	if (!strcmp(argv[1], "empty")) { puts("[]"); return 3; }
	if (!strcmp(argv[1], "invalid")) { puts("not-json"); return 0; }
	if (!strcmp(argv[1], "oversize")) {
		char b[4096]; memset(b, 'x', sizeof b);
		for (size_t i = 0; i < (9u << 20) / sizeof b; i++)
			if (write(1, b, sizeof b) < 0) break;
		return 0;
	}
	if (!strcmp(argv[1], "interactive")) return 7;
	if ((argc != 13 && argc != 15) || strcmp(argv[1], "serve") || strcmp(argv[2], "--listen") ||
	    strcmp(argv[3], "127.0.0.1:0") || strcmp(argv[4], "--token-env") ||
	    strcmp(argv[5], "STING_AUTH_GATEWAY_TOKEN") || strcmp(argv[6], "--stdio-lifetime")) return 91;
	if (strcmp(argv[7], "--base") || strncmp(argv[8], "anthropic=", 10) ||
	    strcmp(argv[9], "--base") || strncmp(argv[10], "openai=", 7) ||
	    strcmp(argv[11], "--base") || strncmp(argv[12], "openai-codex=", 13)) return 94;
	if (argc == 15 && (strcmp(argv[13], "--per-account") || strcmp(argv[14], "3"))) return 95;
	const char *token = getenv("STING_AUTH_GATEWAY_TOKEN");
	if (!token || strlen(token) != 64 || !strcmp(token, "inherited-stale-capability")) return 92;
	fake_server s = {.nresp = 1};
	char *reply = response(success);
	s.resp[0] = FS(reply, 11, 50, false);
	if (fs_start(&s) < 0) return 93;
	printf("{\"url\":\"http://127.0.0.1:%d\"}\n", s.port); fflush(stdout);
	char b;
	while (read(0, &b, 1) > 0) {}
	fs_stop(&s); free(reply);
	return 0;
}

typedef struct {
	st_loop *loop;
	st_llm_call *call;
	int finished, tools, deltas;
	bool cancel, timed_out;
	char model[256], error[128], signature[128];
	st_usage usage;
	st_upstream_attempts upstream_attempts;
	bool has_upstream_attempts;
} run;
static void delta(void *ud, const char *channel, const char *text, size_t n)
{
	run *r = ud; r->deltas++;
	if (r->cancel) st_llm_cancel(r->call);
	(void)channel; (void)text; (void)n;
}
static void tool(void *ud, const st_tool_call *t)
{
	run *r = ud; r->tools++;
	CHECK(t->args.n == 7 && !memcmp(t->args.p, "{\"q\":1}", 7));
}
static void finish(void *ud, const st_done *d, const st_message *m, const st_error *e)
{
	run *r = ud; r->finished++; r->call = NULL;
	r->has_upstream_attempts = e ? e->has_upstream_attempts : d->has_upstream_attempts;
	r->upstream_attempts = e ? e->upstream_attempts : d->upstream_attempts;
	if (e && e->has_upstream_attempts) {
		CHECK(d && d->has_upstream_attempts);
		if (d) CHECK(d->upstream_attempts.generation == e->upstream_attempts.generation);
	}
	if (e) snprintf(r->error, sizeof r->error, "%.*s", (int)e->code.n, e->code.p);
	else {
		snprintf(r->model, sizeof r->model, "%.*s", (int)d->model.n, d->model.p);
		r->usage = d->usage;
		CHECK(m->n_parts == 3);
		if (m->n_parts) snprintf(r->signature, sizeof r->signature, "%.*s", (int)m->parts[0].signature.n, m->parts[0].signature.p);
		if (m->n_parts == 3) {
			st_str text = m->parts[1].signature, tool_signature = m->parts[2].signature;
			CHECK(text.n == strlen("sting-auth:content-v1:text-final") &&
				!memcmp(text.p, "sting-auth:content-v1:text-final", text.n));
			CHECK(tool_signature.n == strlen("sting-auth:content-v1:tool-final") &&
				!memcmp(tool_signature.p, "sting-auth:content-v1:tool-final", tool_signature.n));
		}
	}
	st_loop_stop(r->loop);
}
static void guard(st_loop *loop, void *ud)
{
	run *r = ud; r->timed_out = true;
	if (r->call) st_llm_cancel(r->call);
	else st_loop_stop(loop);
}
static void invoke(run *r, const char *model)
{
	r->loop = st_loop_new();
	st_part parts[] = {
		{.type = S("thinking"), .text = S("prior reasoning"), .signature = S("opaque-input-signature")},
		{.type = S("text"), .text = S("prior text"), .signature = S("sting-auth:content-v1:text-input")},
		{.type = S("tool_call"), .call_id = S("prior-call"), .name = S("lookup"), .args = S("{\"q\":0}"),
		 .signature = S("sting-auth:content-v1:tool-input")}
	};
	st_message m = {.role = S("assistant"), .parts = parts, .n_parts = ST_ARRAY_LEN(parts)};
	st_tool_spec t = {.name = S("lookup"), .description = S("lookup a value"), .schema = S("{\"type\":\"object\"}")};
	st_model_request req = {.model = S(model), .system = S("system"), .messages = &m, .n_messages = 1,
		.tools = &t, .n_tools = 1, .force_tool = S("lookup"), .strict = true, .max_tokens = 91, .thinking = true, .no_cache = true};
	st_llm_handler h = {.ud = r, .on_delta = delta, .on_tool = tool, .on_finish = finish};
	r->call = st_llm_stream(r->loop, &req, &h);
	CHECK(r->call != NULL);
	uint64_t timer = st_loop_timer(r->loop, 10LL*1000000000, guard, r);
	if (r->call) st_loop_run(r->loop);
	st_loop_cancel_timer(r->loop, timer);
	CHECK(!r->timed_out && r->finished == 1);
	st_loop_free(r->loop);
}
static void assert_reaped(void)
{
	int status;
	errno = 0;
	CHECK(waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD);
}
static void test_commands(void)
{
	setenv("STING_AUTH_IMPORT_LEGACY", "0", 1);
	char *out = NULL;
	const char *args[] = {"providers", "--json"};
	CHECK(st_auth_helper_json(2, args, &out) == 0);
	CHECK(out && !strcmp(out, "[\"custom-provider\"]\n")); free(out);
	args[0] = "empty"; out = NULL;
	CHECK(st_auth_helper_json(2, args, &out) == 3 && out && !strcmp(out, "[]\n")); free(out);
	args[0] = "invalid"; CHECK(st_auth_helper_json(2, args, &out) == -1 && !out);
	args[0] = "oversize"; CHECK(st_auth_helper_json(2, args, &out) == -1 && !out);
	pid_t pid = fork();
	if (!pid) { const char *a[] = {"interactive"}; st_auth_helper_exec(1, a); _exit(99); }
	int status = 0; CHECK(pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 7);
	assert_reaped();
}
static void test_local(void)
{
	setenv("STING_AUTH_GATEWAY_TOKEN", "inherited-stale-capability", 1);
	run r = {0};
	invoke(&r, "a-provider-name-longer-than-twelve-bytes/organization/model");
	CHECK(!r.error[0] && r.tools == 1 && r.deltas == 2);
	CHECK(!strcmp(r.model, "actual-provider/organization/actual-model"));
	CHECK(!strcmp(r.signature, "opaque+signature/=="));
	CHECK(r.usage.input_tokens == 11 && r.usage.output_tokens == 7 && r.usage.cache_read_tokens == 3 && r.usage.cache_write_tokens == 2);
	assert_reaped();
	r = (run){.cancel = true};
	invoke(&r, "custom/model");
	CHECK(!strcmp(r.error, "cancelled"));
	assert_reaped();
	st_auth_gateway *g = st_auth_gateway_open(3);
	CHECK(g != NULL);
	st_auth_gateway_close(g);
	assert_reaped();
	unsetenv("STING_AUTH_GATEWAY_TOKEN");
}
static void remote(fake_server *s, const char *body, bool hold)
{
	memset(s, 0, sizeof *s); s->nresp = 1;
	s->resp[0] = FS(response(body), 13, 100, hold);
	if (strlen(body) > 4096) { s->resp[0].chunk = 0; s->resp[0].pause_us = 0; }
	CHECK(fs_start(s) == 0);
	char url[128]; snprintf(url, sizeof url, "http://127.0.0.1:%d/auth", s->port);
	setenv("STING_AUTH_GATEWAY_URL", url, 1); setenv("STING_AUTH_GATEWAY_TOKEN", "remote-capability", 1);
	/* Remote mode must not even attempt to execute a local helper. */
	setenv("STING_AUTH_HELPER", "/nonexistent/helper", 1);
}
static void remote_stop(fake_server *s)
{
	const char *response_data = s->resp[0].data;
	fs_stop(s); free((void *)response_data);
	unsetenv("STING_AUTH_GATEWAY_URL"); unsetenv("STING_AUTH_GATEWAY_TOKEN");
	setenv("STING_AUTH_HELPER", self_exe(), 1);
}
static void test_remote(void)
{
	fake_server s;
	setenv("STING_AUTH_SESSION_ID", "normalized-session", 1);
	remote(&s, success, false);
	run r = {0}; invoke(&r, "anthropic/native-model-through-remote");
	CHECK(!r.error[0] && !strcmp(r.model, "actual-provider/organization/actual-model"));
	CHECK(!r.has_upstream_attempts);
	CHECK(s.req[0] && strstr(s.req[0], "POST /auth/v1/sting/stream HTTP/1.1\r\n"));
	CHECK(s.req[0] && strstr(s.req[0], "Authorization: Bearer remote-capability\r\n"));
	CHECK(s.req[0] && strstr(s.req[0], "x-session-id: normalized-session\r\n"));
	CHECK(s.req[0] && !strstr(s.req[0], "Origin:"));
	if (s.req[0]) {
		const char *body = strstr(s.req[0], "\r\n\r\n");
		st_arena *a = st_arena_new(0);
		st_json *v = body ? st_json_parse(a, body+4, strlen(body+4)) : NULL;
		CHECK(v && !strcmp(st_json_get_str(v, "model"), "anthropic/native-model-through-remote"));
		CHECK(st_json_true(st_json_get(v, "strict")) && st_json_true(st_json_get(v, "thinking")) && st_json_true(st_json_get(v, "no_cache")));
		CHECK(strstr(body, "opaque-input-signature") && strstr(body, "\"schema\":{\"type\":\"object\"}"));
		CHECK(strstr(body, "sting-auth:content-v1:text-input") && strstr(body, "sting-auth:content-v1:tool-input"));
		st_arena_free(a);
	}
	remote_stop(&s);
	unsetenv("STING_AUTH_SESSION_ID");
	const char *bad[] = {
		"{\"type\":\"tool\",\"call_id\":\"x\",\"name\":\"lookup\",\"args\":[]}\n",
		"{\"type\":\"tool\",\"call_id\":\"x\",\"name\":\"lookup\",\"args\":\"{}\"}\n",
		"{\"type\":\"delta\",\"channel\":\"text\",\"text\":\"partial\"}\n",
		"{bad-json}\n"
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(bad); i++) {
		remote(&s, bad[i], false); r = (run){0}; invoke(&r, "custom/model");
		CHECK(!strcmp(r.error, "stream") && !r.tools); remote_stop(&s);
	}
	remote(&s, "{\"type\":\"error\",\"code\":\"auth\",\"message\":\"relogin\",\"status\":401}\n", false);
	r = (run){0}; invoke(&r, "custom/model"); CHECK(!strcmp(r.error, "auth")); remote_stop(&s);
	remote(&s, "{\"type\":\"delta\",\"channel\":\"text\",\"text\":\"cancel now\"}\n", true);
	r = (run){.cancel = true}; invoke(&r, "custom/model"); CHECK(!strcmp(r.error, "cancelled")); remote_stop(&s);
	assert_reaped();
}
static void test_upstream_attempts(void)
{
	const char *terminal = strstr(success, "{\"type\":\"done\"");
	CHECK(terminal != NULL);
	if (!terminal) return;
	const char *reports[] = {
		"{\"generation\":3,\"transport\":2,\"control\":1,\"failed\":1}",
		"{\"generation\":0,\"transport\":0,\"control\":0,\"failed\":0}"
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(reports); i++) {
		st_arena *arena = st_arena_new(0);
		st_json *event = st_json_parse(arena, terminal, strlen(terminal));
		st_json *done = st_json_get(event, "done");
		st_json *summary = st_json_parse(arena, reports[i], strlen(reports[i]));
		CHECK(done && summary);
		if (!done || !summary) { st_arena_free(arena); continue; }
		summary->key = "upstream_attempts"; summary->key_n = strlen(summary->key);
		summary->next = done->child; done->child = summary; done->n++;
		st_buf body = {0};
		st_buf_put(&body, success, (size_t)(terminal - success));
		st_json_write(&body, event); st_buf_putc(&body, '\n');
		fake_server server;
		remote(&server, body.p, false);
		run r = {0}; invoke(&r, "custom/provider literal model #fragment/inside");
		CHECK(!r.error[0] && r.has_upstream_attempts);
		CHECK(r.upstream_attempts.generation == (i ? 0 : 3) && r.upstream_attempts.transport == (i ? 0 : 2) &&
			r.upstream_attempts.control == (i ? 0 : 1) && r.upstream_attempts.failed == (i ? 0 : 1));
		CHECK(server.req[0] && strstr(server.req[0], "custom/provider literal model #fragment/inside"));
		remote_stop(&server); st_buf_free(&body); st_arena_free(arena);
	}
	fake_server server;
	remote(&server, "{\"type\":\"error\",\"code\":\"http\",\"message\":\"upstream failed\",\"status\":500,"
		"\"upstream_attempts\":{\"generation\":2,\"transport\":1,\"control\":1,\"failed\":2}}\n", false);
	run r = {0}; invoke(&r, "custom/model");
	CHECK(!strcmp(r.error, "http") && r.has_upstream_attempts);
	CHECK(r.upstream_attempts.generation == 2 && r.upstream_attempts.transport == 1 &&
		r.upstream_attempts.control == 1 && r.upstream_attempts.failed == 2);
	remote_stop(&server);
	remote(&server, "{\"type\":\"error\",\"code\":\"http\",\"message\":\"bad metadata\","
		"\"upstream_attempts\":{\"generation\":\"unknown\",\"transport\":1,\"control\":0,\"failed\":1}}\n", false);
	r = (run){0}; invoke(&r, "custom/model");
	CHECK(!strcmp(r.error, "stream") && !r.has_upstream_attempts);
	remote_stop(&server);
}

static void test_tool_limit(void)
{
	st_buf b = {0}; st_buf_puts(&b, "{\"type\":\"tool\",\"call_id\":\"x\",\"name\":\"lookup\",\"args\":{\"q\":\"");
	for (size_t i = 0; i < (1u << 20); i++) st_buf_putc(&b, 'x');
	st_buf_puts(&b, "\"}}\n");
	fake_server s; remote(&s, b.p, false);
	run r = {0}; invoke(&r, "custom/model"); CHECK(!strcmp(r.error, "tool_args") && !r.tools);
	remote_stop(&s); st_buf_free(&b);
}
int cmd_proxy(int argc, char **argv);
static char *proxy_request(int port, const char *path, const char *origin, const char *method)
{
	int fd = -1;
	struct sockaddr_in sa = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port),
		.sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
	for (int i = 0; i < 100; i++) {
		fd = socket(AF_INET, SOCK_STREAM, 0);
				if (fd >= 0)
					fcntl(fd, F_SETFD, FD_CLOEXEC);
		if (connect(fd, (struct sockaddr *)&sa, sizeof sa) == 0) break;
		close(fd); fd = -1; usleep(10000);
	}
	if (fd < 0) return NULL;
	struct timeval timeout = {.tv_sec = 10};
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
	const char *body = "{\"model\":\"a-very-long-custom-provider/organization/model\",\"messages\":[],\"stream\":false}";
	st_buf request = {0}, result = {0};
	st_buf_printf(&request, "%s %s HTTP/1.1\r\nHost: localhost\r\nAuthorization: Bearer client-secret\r\n"
		"Content-Type: application/json\r\n%sContent-Length: %zu\r\n\r\n%s",
		method, path, origin, strlen(body), body);
	size_t off = 0;
	while (off < request.n) {
		ssize_t n = send(fd, request.p + off, request.n - off, MSG_NOSIGNAL);
		if (n <= 0) break;
		off += (size_t)n;
	}
	char b[4096]; ssize_t n;
	while ((n = read(fd, b, sizeof b)) > 0) st_buf_put(&result, b, (size_t)n);
	close(fd); st_buf_free(&request);
	return result.p;
}

static void test_proxy_gateway(void)
{
	fake_server upstream = {.nresp = 5}, reserve = {0};
	const char *bodies[] = {
		"{\"ok\":true,\"usage\":{\"prompt_tokens\":14,\"completion_tokens\":5,\"prompt_tokens_details\":{\"cached_tokens\":2}}}",
		"{\"ok\":true,\"usage\":{\"input_tokens\":12,\"output_tokens\":5,\"cache_read_input_tokens\":2}}",
		"{\"ok\":true,\"usage\":{\"input_tokens\":14,\"output_tokens\":5,\"input_tokens_details\":{\"cached_tokens\":2}}}",
		"{\"type\":\"done\",\"message\":{\"role\":\"assistant\",\"parts\":[]},\"done\":{"
		"\"model\":\"actual-long-upstream-provider/actual-model\",\"stop\":\"end_turn\","
		"\"usage\":{\"input_tokens\":11,\"output_tokens\":7,\"cache_read_tokens\":3,\"cache_write_tokens\":2},"
		"\"upstream_attempts\":{\"generation\":3,\"transport\":2,\"control\":1,\"failed\":1}}}\n",
		"{\"type\":\"error\",\"code\":\"http\",\"message\":\"failed without usage\",\"status\":500,"
		"\"upstream_attempts\":{\"generation\":2,\"transport\":1,\"control\":1,\"failed\":2}}\n"
	};
	st_buf replies[5] = {0};
	for (size_t i = 0; i < ST_ARRAY_LEN(bodies); i++) {
		st_buf_printf(&replies[i], "HTTP/1.1 200 OK\r\nContent-Type: %s\r\n"
			"X-Sting-Provider: actual-long-upstream-provider\r\nX-Sting-Account: selected-account\r\n"
			"X-Sting-Upstream-Attempts: {\"generation\":999,\"transport\":999,\"control\":999,\"failed\":999}\r\n"
			"Content-Length: %zu\r\n\r\n%s", i >= 3 ? "application/x-ndjson" : "application/json",
			strlen(bodies[i]), bodies[i]);
		upstream.resp[i] = FS(replies[i].p, 7, 50, false);
	}
	CHECK(fs_listen(&upstream) == 0 && fs_listen(&reserve) == 0);
	int port = reserve.port; close(reserve.lfd);
	char url[128]; snprintf(url, sizeof url, "http://127.0.0.1:%d/auth", upstream.port);
	setenv("STING_AUTH_GATEWAY_URL", url, 1);
	setenv("STING_AUTH_GATEWAY_TOKEN", "remote-capability", 1);
	setenv("STING_AUTH_HELPER", "/nonexistent/helper", 1);
	setenv("STING_AUTH_SESSION_ID", "proxy-session", 1);
	fflush(stdout);
	pid_t pid = fork();
	if (!pid) {
		int null = open("/dev/null", O_WRONLY);
		dup2(null, 1); close(null);
		char listen[64]; snprintf(listen, sizeof listen, "127.0.0.1:%d", port);
		char *args[] = {"proxy", "--listen", listen, "--token", "client-secret", NULL};
		_exit(cmd_proxy(5, args));
	}
	CHECK(pid > 0);
	CHECK(fs_run(&upstream) == 0);
	char *response_text = proxy_request(port, "/v1/chat/completions", "Origin: https://untrusted.example\r\n", "POST");
	CHECK(response_text && strstr(response_text, "403 Forbidden")); free(response_text);
	const char *paths[] = {"/v1/chat/completions", "/v1/messages", "/v1/responses", "/v1/sting/stream", "/v1/sting/stream"};
	for (size_t i = 0; i < ST_ARRAY_LEN(paths); i++) {
		response_text = proxy_request(port, paths[i], "", "POST");
		CHECK(response_text && strstr(response_text, "200 OK") &&
			strstr(response_text, i == 4 ? "failed without usage" : i == 3 ? "actual-long-upstream-provider/actual-model" : "\"ok\":true"));
		CHECK(response_text && strstr(response_text, "X-Sting-Provider: actual-long-upstream-provider\r\n"));
		CHECK(response_text && strstr(response_text, "X-Sting-Account: selected-account\r\n"));
		free(response_text);
		CHECK(upstream.req[i] && strstr(upstream.req[i], "Authorization: Bearer remote-capability\r\n"));
		CHECK(upstream.req[i] && strstr(upstream.req[i], "x-session-id: proxy-session\r\n"));
		CHECK(upstream.req[i] && !strstr(upstream.req[i], "client-secret") && !strstr(upstream.req[i], "Origin:"));
		CHECK(upstream.req[i] && strstr(upstream.req[i], "a-very-long-custom-provider/organization/model"));
		st_buf expected = {0}; st_buf_printf(&expected, "POST /auth%s HTTP/1.1\r\n", paths[i]);
		CHECK(upstream.req[i] && strstr(upstream.req[i], expected.p)); st_buf_free(&expected);
	}
	response_text = proxy_request(port, "/v1/usage", "", "GET");
	CHECK(response_text && strstr(response_text, "\"provider\":\"actual-long-upstream-provider\"") &&
		strstr(response_text, "\"account\":\"selected-account\"") && strstr(response_text, "\"requests\":5") &&
		strstr(response_text, "\"input_tokens\":47") && strstr(response_text, "\"output_tokens\":22") &&
		strstr(response_text, "\"cache_read_tokens\":9") && strstr(response_text, "\"cache_write_tokens\":2"));
	free(response_text);
	response_text = proxy_request(port, "/v1/requests", "", "GET");
	CHECK(response_text && strstr(response_text, "\"provider\":\"actual-long-upstream-provider\"") &&
		strstr(response_text, "\"account\":\"selected-account\"") && strstr(response_text, "\"input_tokens\":12"));
	if (response_text) {
		const char *body = strstr(response_text, "\r\n\r\n");
		st_arena *arena = st_arena_new(0);
		st_json *root = body ? st_json_parse(arena, body + 4, strlen(body + 4)) : NULL;
		st_json *requests = st_json_get(root, "requests");
		CHECK(requests && requests->n == 5);
		size_t index = 0;
		for (st_json *entry = requests ? requests->child : NULL; entry; entry = entry->next, index++) {
			st_json *summary = st_json_get(entry, "upstream_attempts");
			if (index < 3) CHECK(!summary); /* accepted header snapshots are not final facts */
			else {
				int64_t generation = -1, failed = -1;
				CHECK(summary && st_json_get_int(summary, "generation", &generation) == 0 &&
					st_json_get_int(summary, "failed", &failed) == 0);
				CHECK(generation == (index == 3 ? 3 : 2) && failed == (index == 3 ? 1 : 2));
			}
		}
		st_arena_free(arena);
	}
	free(response_text);
	if (pid > 0) { kill(pid, SIGTERM); int status; while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {} }
	fs_stop(&upstream);
	for (size_t i = 0; i < ST_ARRAY_LEN(replies); i++) st_buf_free(&replies[i]);
	unsetenv("STING_AUTH_SESSION_ID");
	unsetenv("STING_AUTH_GATEWAY_URL"); unsetenv("STING_AUTH_GATEWAY_TOKEN");
	setenv("STING_AUTH_HELPER", self_exe(), 1);
	assert_reaped();
}

static void test_remote_validation(void)
{
	const char *bad[] = {"http://public.example/auth", "http://8.8.8.8/auth", "file:///tmp/socket",
		"http://127.0.0.1/auth?query", "http://127.0.0.1/auth#fragment", "http://127.0.0.1/auth\r\nInjected: x"};
	setenv("STING_AUTH_GATEWAY_TOKEN", "capability", 1);
	for (size_t i = 0; i < ST_ARRAY_LEN(bad); i++) {
		setenv("STING_AUTH_GATEWAY_URL", bad[i], 1);
		st_auth_gateway *g = st_auth_gateway_open(0); CHECK(!g); st_auth_gateway_close(g);
	}
	setenv("STING_AUTH_GATEWAY_URL", "http://192.168.127.254:8788/auth", 1);
	st_auth_gateway *g = st_auth_gateway_open(0); CHECK(g != NULL);
	if (g) {
		setenv("STING_AUTH_SESSION_ID", "session\r\nInjected: x", 1);
		st_loop *loop = st_loop_new();
		st_http_handler handler = {0};
		st_http *http = st_auth_gateway_request(g, loop, "/v1/sting/stream", "{}", 2, &handler, true);
		CHECK(!http);
		if (http) st_http_cancel(http);
		st_loop_free(loop);
		unsetenv("STING_AUTH_SESSION_ID");
		st_auth_gateway_close(g);
	}
	setenv("STING_AUTH_GATEWAY_TOKEN", "capability\r\nInjected: x", 1);
	g = st_auth_gateway_open(0); CHECK(!g); st_auth_gateway_close(g);
	unsetenv("STING_AUTH_GATEWAY_TOKEN");
	g = st_auth_gateway_open(0); CHECK(!g); st_auth_gateway_close(g);
	unsetenv("STING_AUTH_GATEWAY_URL");
}

static void test_meta(void)
{
	const char *lines[] = {"/providers", "/accounts", "/logout custom --account abc", "/usage", "/check custom", "/login", "/login custom --headless"};
	for (size_t i = 0; i < ST_ARRAY_LEN(lines); i++) {
		meta_cmd m; CHECK(parse_meta(lines[i], strlen(lines[i]), &m)); meta_free(&m);
	}
}
int main(int argc, char **argv)
{
	if (argc > 1) return fixture(argc, argv);
	unsetenv("STING_AUTH_GATEWAY_URL"); unsetenv("STING_AUTH_GATEWAY_TOKEN");
	unsetenv("STING_AUTH_SESSION_ID");
	setenv("STING_AUTH_HELPER", self_exe(), 1);
	test_commands(); test_local(); test_remote(); test_upstream_attempts(); test_tool_limit(); test_proxy_gateway(); test_remote_validation(); test_meta();
	if (failures) fprintf(stderr, "%d gateway failures\n", failures);
	return failures ? 1 : 0;
}
