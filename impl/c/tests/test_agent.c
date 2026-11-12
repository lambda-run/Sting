/* test_agent.c - the agent actor end to end against a fake Anthropic
 * server (providers.anthropic.base_url): tool turns in a real RAM sandbox,
 * schema validation, the judge gate (fail -> pass, mechanical placeholder
 * scan, five failures), the configuration's agent/judge/sandbox keys,
 * nudges, cancellation, apply, `tokens` events. */
#include "sting/actor.h"
#include "sting/config.h"
#include "sting/agent.h"
#include "sting/base.h"
#include "sting/json.h"
#include "sting/loop.h"
#include "sting/sandbox.h"
#include "sting/types.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;
#define CHECK(c)                                                                          \
	do {                                                                              \
		if (!(c)) {                                                               \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                                       \
		}                                                                         \
	} while (0)

/* ================================================== fake Anthropic server */

#define MAX_SCRIPT 32

/* Verifier requests (tool spec_checks) do not consume scripted responses:
 * they are recorded in vreqs and answered with the checks in `checks` (a
 * JSON array, NULL = none). */
static struct {
	pthread_mutex_t mu;
	int fd, port;
	char *responses[MAX_SCRIPT]; /* SSE bodies; "HANG" keeps the stream open */
	size_t n_responses, next;
	st_buf requests[MAX_SCRIPT];
	size_t n_requests;
	char *checks;
	st_buf vreqs[MAX_SCRIPT];
	size_t n_vreqs;
} srv = {.mu = PTHREAD_MUTEX_INITIALIZER};

static char *verifier_response(void);

static void serve_one(int c)
{
	st_buf req = {0};
	char buf[65536];
	size_t head = 0, need = 0;
	for (;;) {
		ssize_t r = read(c, buf, sizeof buf);
		if (r <= 0)
			break;
		st_buf_put(&req, buf, (size_t)r);
		if (!head) {
			char *e = strstr(req.p, "\r\n\r\n");
			if (!e)
				continue;
			head = (size_t)(e - req.p) + 4;
			char *cl = strcasestr(req.p, "content-length:");
			need = cl && cl < e ? (size_t)strtoul(cl + 15, NULL, 10) : 0;
		}
		if (req.n >= head + need)
			break;
	}
	if (!head) {
		/* a bare connect (the no-net probe), not a model request */
		st_buf_free(&req);
		close(c);
		return;
	}
	pthread_mutex_lock(&srv.mu);
	const char *body = NULL;
	char *vbody = NULL;
	if (strstr(req.p + head, "\"name\":\"spec_checks\"")) {
		if (srv.n_vreqs < MAX_SCRIPT)
			st_buf_put(&srv.vreqs[srv.n_vreqs++], req.p + head, req.n - head);
		body = vbody = verifier_response();
	} else {
		size_t idx = srv.next++;
		if (srv.n_requests < MAX_SCRIPT) {
			st_buf *b = &srv.requests[srv.n_requests++];
			st_buf_put(b, req.p + head, req.n - head);
		}
		body = idx < srv.n_responses ? srv.responses[idx] : NULL;
	}
	pthread_mutex_unlock(&srv.mu);
	bool normalized = strstr(req.p, "POST /v1/sting/stream ") == req.p;
	st_buf_free(&req);
	if (!body) {
		const char *e = "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
		ssize_t w = write(c, e, strlen(e));
		(void)w;
		close(c);
		return;
	}
	const char *h = normalized
		? "HTTP/1.1 200 OK\r\nContent-Type: application/x-ndjson\r\nConnection: close\r\n\r\n"
		: "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n";
	ssize_t w = write(c, h, strlen(h));
	if (!strcmp(body, "HANG")) {
		/* stream started, nothing more: wait for the client to go away */
		while (read(c, buf, sizeof buf) > 0) {
		}
	} else {
		w = write(c, body, strlen(body));
	}
	(void)w;
	free(vbody);
	close(c);
}

static void *server(void *arg)
{
	for (;;) {
		int c = accept(srv.fd, NULL, NULL);
		if (c < 0)
			return NULL;
		serve_one(c);
	}
}

static void server_start(void)
{
	srv.fd = socket(AF_INET, SOCK_STREAM, 0);
	if (srv.fd >= 0) (void)fcntl(srv.fd, F_SETFD, FD_CLOEXEC);
	struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
	socklen_t al = sizeof a;
	if (bind(srv.fd, (struct sockaddr *)&a, sizeof a) < 0 || listen(srv.fd, 16) < 0 ||
	    getsockname(srv.fd, (struct sockaddr *)&a, &al) < 0) {
		perror("fake server");
		exit(1);
	}
	srv.port = ntohs(a.sin_port);
	pthread_t t;
	pthread_create(&t, NULL, server, NULL);
	pthread_detach(t);
	/* every agent of the test reads this configuration unless it is given
	 * a copy with changed keys */
	static char url[64];
	static st_config conf;
	snprintf(url, sizeof url, "http://127.0.0.1:%d", srv.port);
	conf = *st_config_current();
	conf.providers.anthropic = url;
	st_config_set_current(&conf);
	setenv("STING_ANTHROPIC_API_KEY", "test-key", 1);
}

static void script_reset(void)
{
	pthread_mutex_lock(&srv.mu);
	for (size_t i = 0; i < srv.n_responses; i++)
		free(srv.responses[i]);
	for (size_t i = 0; i < srv.n_requests; i++)
		st_buf_free(&srv.requests[i]);
	for (size_t i = 0; i < srv.n_vreqs; i++)
		st_buf_free(&srv.vreqs[i]);
	free(srv.checks);
	srv.checks = NULL;
	srv.n_responses = srv.next = srv.n_requests = srv.n_vreqs = 0;
	pthread_mutex_unlock(&srv.mu);
}

/* ---- SSE turn builder (Anthropic Messages streaming events) ---- */

typedef struct {
	st_buf b;
	int index;
} turn;

static void ev(turn *t, const char *name, const char *data)
{
	st_buf_printf(&t->b, "event: %s\ndata: %s\n\n", name, data);
}

static void turn_begin(turn *t)
{
	*t = (turn){0};
	ev(t, "message_start",
	   "{\"type\":\"message_start\",\"message\":{\"id\":\"msg_1\",\"type\":\"message\",\"role\":"
	   "\"assistant\",\"model\":\"fake-model\",\"content\":[],\"stop_reason\":null,\"usage\":"
	   "{\"input_tokens\":100,\"output_tokens\":1}}}");
}

static void turn_text(turn *t, const char *text)
{
	st_buf d = {0};
	st_buf_printf(&d, "{\"type\":\"content_block_start\",\"index\":%d,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}", t->index);
	ev(t, "content_block_start", d.p);
	st_buf_reset(&d);
	st_buf_printf(&d, "{\"type\":\"content_block_delta\",\"index\":%d,\"delta\":{\"type\":\"text_delta\",\"text\":", t->index);
	st_json_put_cstr(&d, text);
	st_buf_puts(&d, "}}");
	ev(t, "content_block_delta", d.p);
	st_buf_reset(&d);
	st_buf_printf(&d, "{\"type\":\"content_block_stop\",\"index\":%d}", t->index);
	ev(t, "content_block_stop", d.p);
	st_buf_free(&d);
	t->index++;
}

static void turn_tool(turn *t, const char *id, const char *name, const char *args)
{
	st_buf d = {0};
	st_buf_printf(&d, "{\"type\":\"content_block_start\",\"index\":%d,\"content_block\":{\"type\":\"tool_use\",\"id\":\"%s\",\"name\":\"%s\",\"input\":{}}}", t->index, id, name);
	ev(t, "content_block_start", d.p);
	st_buf_reset(&d);
	st_buf_printf(&d, "{\"type\":\"content_block_delta\",\"index\":%d,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":", t->index);
	st_json_put_cstr(&d, args);
	st_buf_puts(&d, "}}");
	ev(t, "content_block_delta", d.p);
	st_buf_reset(&d);
	st_buf_printf(&d, "{\"type\":\"content_block_stop\",\"index\":%d}", t->index);
	ev(t, "content_block_stop", d.p);
	st_buf_free(&d);
	t->index++;
}

static char *turn_body(turn *t, const char *stop)
{
	st_buf d = {0};
	st_buf_printf(&d, "{\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"%s\"},\"usage\":{\"output_tokens\":50}}", stop);
	ev(t, "message_delta", d.p);
	ev(t, "message_stop", "{\"type\":\"message_stop\"}");
	st_buf_free(&d);
	return t->b.p;
}

static void turn_end(turn *t, const char *stop)
{
	char *body = turn_body(t, stop);
	pthread_mutex_lock(&srv.mu);
	srv.responses[srv.n_responses++] = body;
	pthread_mutex_unlock(&srv.mu);
}

/* Called with srv.mu held. */
static char *verifier_response(void)
{
	st_buf args = {0};
	st_buf_printf(&args, "{\"checks\":%s}", srv.checks ? srv.checks : "[]");
	turn t;
	turn_begin(&t);
	turn_tool(&t, "toolu_s", "spec_checks", args.p);
	st_buf_free(&args);
	return turn_body(&t, "tool_use");
}

/* One scripted turn with a single tool call. */
static void script_tool(const char *name, const char *args)
{
	turn t;
	turn_begin(&t);
	turn_text(&t, "working");
	turn_tool(&t, "toolu_1", name, args);
	turn_end(&t, "tool_use");
}

static void script_text(const char *text)
{
	turn t;
	turn_begin(&t);
	turn_text(&t, text);
	turn_end(&t, "end_turn");
}

/* A verdict: every criterion pass except tests-run = tests_run and, when
 * req_fail is set, requirements-covered = fail with that reason. */
static void script_verdict_req(const char *tests_run, const char *req_fail)
{
	st_buf args = {0};
	st_buf_puts(&args, "{\"task-done\":{\"evidence\":\"diff shows f.txt\",\"result\":\"pass\"},"
			   "\"requirements-covered\":{\"evidence\":");
	st_json_put_cstr(&args, req_fail ? req_fail : "R1 checked");
	st_buf_printf(&args,
		      ",\"result\":\"%s\"},"
		      "\"no-placeholders\":{\"evidence\":\"scan clean\",\"result\":\"pass\"},"
		      "\"tests-run\":{\"evidence\":\"cat after write\",\"result\":\"%s\"},"
		      "\"claims-supported\":{\"evidence\":\"quoted\",\"result\":\"pass\"}}",
		      req_fail ? "fail" : "pass", tests_run);
	turn t;
	turn_begin(&t);
	turn_tool(&t, "toolu_v", "verdict", args.p);
	turn_end(&t, "tool_use");
	st_buf_free(&args);
}

static void script_verdict(const char *tests_run)
{
	script_verdict_req(tests_run, NULL);
}

static void script_hang(void)
{
	pthread_mutex_lock(&srv.mu);
	srv.responses[srv.n_responses++] = st_xstrndup("HANG", 4);
	pthread_mutex_unlock(&srv.mu);
}

static const char *request(size_t i)
{
	return i < srv.n_requests && srv.requests[i].p ? srv.requests[i].p : "";
}

static const char *vrequest(size_t i)
{
	return i < srv.n_vreqs && srv.vreqs[i].p ? srv.vreqs[i].p : "";
}

static void set_checks(const char *json)
{
	pthread_mutex_lock(&srv.mu);
	free(srv.checks);
	srv.checks = st_xstrndup(json, strlen(json));
	pthread_mutex_unlock(&srv.mu);
}

/* ======================================================== agent harness */

typedef struct {
	st_loop *loop;
	st_system *sys;
	st_address addr;
	char op[ST_ID_LEN + 1];
	st_buf log;          /* every agent/tokens envelope as JSONL */
	char final[16];
	int cancel_on;       /* kind that triggers control{cancel}, -1 = never */
	bool cancel_sent;
	int64_t cancel_at;
	int tokens;
} harness;

static void on_event(void *ud, const st_envelope *env)
{
	harness *h = ud;
	st_envelope_encode(env, &h->log);
	if (env->kind == ST_KIND_TOKEN_RATE)
		h->tokens++;
	if (env->kind == ST_KIND_AGENT_STATE) {
		const st_str s = env->body.agent_state.state;
		if ((s.n == 4 && !memcmp(s.p, "done", 4)) || (s.n == 6 && !memcmp(s.p, "failed", 6)) ||
		    (s.n == 9 && !memcmp(s.p, "cancelled", 9)))
			snprintf(h->final, sizeof h->final, "%.*s", (int)s.n, s.p);
	}
	/* after the task: the change list, an apply result or an apply error */
	if ((env->kind == ST_KIND_CHANGES && h->final[0]) || env->kind == ST_KIND_APPLIED ||
	    (env->kind == ST_KIND_ERROR && h->final[0]))
		st_loop_stop(h->loop);
	if ((int)env->kind == h->cancel_on && !h->cancel_sent) {
		h->cancel_sent = true;
		h->cancel_at = st_mono_ns();
		st_control c = {{"cancel", 6}, {h->op, strlen(h->op)}};
		st_send(h->sys, st_envelope_new((st_address){{"test", 4}, 0}, h->addr, NULL,
						ST_KIND_CONTROL, &c));
	}
}

static void deadline(st_loop *l, void *ud)
{
	fprintf(stderr, "test_agent: deadline hit\n");
	st_loop_stop(l);
}

static char project[512];

static void make_project(void)
{
	char cmd[2400];
	snprintf(cmd, sizeof cmd, "rm -rf %s && mkdir -p %s && printf 'hello\\n' > %s/README", project,
		 project, project);
	if (system(cmd) != 0)
		exit(1);
}

/* Run one task to its end state. */
static void run_task(harness *h, const st_agent_config *cfg, const char *task)
{
	memset(h, 0, sizeof *h);
	h->cancel_on = -1;
	h->loop = st_loop_new();
	h->sys = st_system_new(h->loop);
	st_subscribe(h->sys, 1 << 14, on_event, NULL, h);
	st_actor *a = st_agent_spawn(h->sys, cfg);
	CHECK(a != NULL);
	h->addr = st_actor_address(a);
	st_new_id(h->op);
	st_ask ask = {{(char *)task, strlen(task)}, {0}, {0}};
	CHECK(st_send(h->sys, st_envelope_new((st_address){{"test", 4}, 0}, h->addr, h->op,
					      ST_KIND_ASK, &ask)) == 0);
	st_loop_timer(h->loop, 30LL * 1000000000, deadline, NULL);
}

static void run_loop(harness *h)
{
	st_loop_run(h->loop);
}

static void drain_check(st_loop *l, void *ud)
{
	int64_t *until = ud;
	siginfo_t si;
	if ((waitid(P_ALL, 0, &si, WEXITED | WNOHANG | WNOWAIT) < 0 && errno == ECHILD && !st_child_pending()) ||
	    st_mono_ns() > *until) {
		st_loop_stop(l);
		return;
	}
	st_loop_timer(l, 10000000, drain_check, ud);
}

/* Free the system, then let the loop reap the killed agent shells. */
static void harness_free(harness *h)
{
	st_system_free(h->sys);
	int64_t until = st_mono_ns() + 3000000000LL;
	st_loop_timer(h->loop, 0, drain_check, &until);
	st_loop_run(h->loop);
	CHECK(st_mono_ns() < until); /* every agent shell was reaped */
	st_loop_free(h->loop);
	st_buf_free(&h->log);
}

static bool logged(const harness *h, const char *needle)
{
	return h->log.p && strstr(h->log.p, needle) != NULL;
}

static size_t count(const char *hay, const char *needle)
{
	size_t n = 0;
	for (const char *p = hay; (p = strstr(p, needle)); p++)
		n++;
	return n;
}

static const st_agent_config base_cfg = {.name = "ag", .model = "anthropic/fake-model"};

/* ---- spec/vectors/behaviour/agent.jsonl ---- */

static void script_verdict_all(const char *r)
{
	char args[600];
	snprintf(args, sizeof args,
		 "{\"task-done\":{\"evidence\":\"e\",\"result\":\"%s\"},"
		 "\"requirements-covered\":{\"evidence\":\"e\",\"result\":\"%s\"},"
		 "\"no-placeholders\":{\"evidence\":\"e\",\"result\":\"%s\"},"
		 "\"tests-run\":{\"evidence\":\"e\",\"result\":\"%s\"},"
		 "\"claims-supported\":{\"evidence\":\"e\",\"result\":\"%s\"}}",
		 r, r, r, r, r);
	turn t;
	turn_begin(&t);
	turn_tool(&t, "toolu_v", "verdict", args);
	turn_end(&t, "tool_use");
}

static char *slurp(const char *path, size_t *n)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	st_buf b = {0};
	char chunk[4096];
	size_t k;
	while ((k = fread(chunk, 1, sizeof chunk, f)) > 0)
		st_buf_put(&b, chunk, k);
	fclose(f);
	*n = b.n;
	if (!b.p)
		return calloc(1, 1);
	return b.p;
}

static bool write_file(const char *rel, const char *data, size_t n)
{
	char p[1100];
	snprintf(p, sizeof p, "%s/%s", project, rel);
	FILE *f = fopen(p, "w");
	if (!f)
		return false;
	bool ok = fwrite(data, 1, n, f) == n;
	return fclose(f) == 0 && ok;
}

#define VCHECK(name, c)                                                                    \
	do {                                                                               \
		if (!(c)) {                                                                \
			fprintf(stderr, "%s:%d: vector %s: CHECK(%s) failed\n", __FILE__, __LINE__, \
				name, #c);                                                 \
			failures++;                                                        \
		}                                                                          \
	} while (0)

static void run_vector(const st_json *v)
{
	const char *name = st_json_get_str(v, "name");
	make_project();
	char p[1100];
	snprintf(p, sizeof p, "%s/README", project);
	unlink(p);
	script_reset();
	for (const st_json *s = st_json_get(v, "script")->child; s; s = s->next) {
		const char *verdict = st_json_get_str(s, "verdict");
		if (verdict) {
			script_verdict_all(verdict);
			continue;
		}
		const st_json *a = st_json_get(s, "args");
		char *args = strndup(a->raw, a->raw_n);
		script_tool(st_json_get_str(s, "tool"), args);
		free(args);
	}
	const st_json *files = st_json_get(v, "files");
	for (const st_json *f = files ? files->child : NULL; f; f = f->next)
		VCHECK(name, write_file(f->key, f->s, f->n));
	st_agent_config cfg = base_cfg;
	cfg.dir = project;
	st_config conf = *st_config_current();
	conf.sandbox.enabled = false;
	cfg.conf = &conf;
	harness h;
	run_task(&h, &cfg, st_json_get_str(v, "task"));
	run_loop(&h);
	const st_json *ex = st_json_get(v, "expect");
	VCHECK(name, !strcmp(h.final, st_json_get_str(ex, "state")));
	const char *detail = st_json_get_str(ex, "detail");
	VCHECK(name, !detail || logged(&h, detail));
	/* what the agent published, in the vector's notation */
	st_buf tools = {0}, verdicts = {0}, want_tools = {0}, want_verdicts = {0};
	st_arena *ar = st_arena_new(1 << 16);
	for (char *line = h.log.p; line && *line;) {
		char *nl = strchr(line, '\n');
		size_t n = nl ? (size_t)(nl - line) : strlen(line);
		const st_json *env = st_json_parse(ar, line, n);
		const char *kind = env ? st_json_get_str(env, "kind") : NULL;
		const st_json *body = env ? st_json_get(env, "body") : NULL;
		if (kind && !strcmp(kind, st_kind_names[ST_KIND_TOOL_RESULT]))
			st_buf_printf(&tools, "%s/%s ", st_json_get_str(body, "name"), st_json_get_str(body, "status"));
		if (kind && !strcmp(kind, st_kind_names[ST_KIND_VERDICT]))
			st_buf_puts(&verdicts, st_json_true(st_json_get(body, "pass")) ? "pass " : "fail ");
		line = nl ? nl + 1 : line + n;
	}
	for (const st_json *t = st_json_get(ex, "tools")->child; t; t = t->next)
		st_buf_printf(&want_tools, "%s/%s ", t->child->s, t->child->next->s);
	for (const st_json *t = st_json_get(ex, "verdicts")->child; t; t = t->next)
		st_buf_puts(&want_verdicts, st_json_true(t) ? "pass " : "fail ");
	VCHECK(name, !strcmp(tools.p ? tools.p : "", want_tools.p ? want_tools.p : ""));
	VCHECK(name, !strcmp(verdicts.p ? verdicts.p : "", want_verdicts.p ? want_verdicts.p : ""));
	if (tools.p && want_tools.p && strcmp(tools.p, want_tools.p))
		fprintf(stderr, "  tools: got %s want %s\n", tools.p, want_tools.p);
	const st_json *after = st_json_get(ex, "files");
	for (const st_json *f = after ? after->child : NULL; f; f = f->next) {
		snprintf(p, sizeof p, "%s/%s", project, f->key);
		size_t n = 0;
		char *data = slurp(p, &n);
		VCHECK(name, data && n == f->n && !memcmp(data, f->s, n));
		free(data);
	}
	const st_json *absent = st_json_get(ex, "absent");
	for (const st_json *f = absent ? absent->child : NULL; f; f = f->next) {
		snprintf(p, sizeof p, "%s/%s", project, f->s);
		VCHECK(name, access(p, F_OK) != 0);
	}
	st_arena_free(ar);
	st_buf_free(&tools);
	st_buf_free(&verdicts);
	st_buf_free(&want_tools);
	st_buf_free(&want_verdicts);
	harness_free(&h);
}

static void test_behaviour_vectors(void)
{
	size_t n = 0;
	char *data = slurp("../../spec/vectors/behaviour/agent.jsonl", &n);
	CHECK(data != NULL);
	if (!data)
		return;
	st_arena *ar = st_arena_new(1 << 16);
	int count = 0;
	for (char *line = data; *line;) {
		char *nl = strchr(line, '\n');
		size_t len = nl ? (size_t)(nl - line) : strlen(line);
		if (len) {
			const st_json *v = st_json_parse(ar, line, len);
			CHECK(v != NULL);
			if (v) {
				run_vector(v);
				count++;
			}
		}
		line = nl ? nl + 1 : line + len;
	}
	printf("behaviour vectors: %d run\n", count);
	st_arena_free(ar);
	free(data);
}

/* ---- a kind the agent does not handle is answered, not dropped ---- */
static void on_unsupported(void *ud, const st_envelope *env)
{
	harness *h = ud;
	if (env->kind == ST_KIND_ERROR && env->body.error.code.n == 11 &&
	    !memcmp(env->body.error.code.p, "unsupported", 11)) {
		snprintf(h->final, sizeof h->final, "unsupported");
		st_loop_stop(h->loop);
	}
}

static void test_unsupported(void)
{
	harness h;
	memset(&h, 0, sizeof h);
	h.loop = st_loop_new();
	h.sys = st_system_new(h.loop);
	st_subscribe(h.sys, 1 << 10, on_unsupported, NULL, &h);
	st_actor *a = st_agent_spawn(h.sys, &base_cfg);
	CHECK(a != NULL);
	h.addr = st_actor_address(a);
	st_notice n = {{"hi", 2}};
	CHECK(st_send(h.sys, st_envelope_new((st_address){{"test", 4}, 0}, h.addr, NULL, ST_KIND_NOTICE,
					      &n)) == 0);
	st_loop_timer(h.loop, 10LL * 1000000000, deadline, NULL);
	run_loop(&h);
	CHECK(!strcmp(h.final, "unsupported"));
	harness_free(&h);
}

/* ---- tool turns, sandbox, judge pass, apply ---- */
static void test_tool_turns(void)
{
	make_project();
	script_reset();
	script_tool("bash", "{\"cmd\":\"printf hi > f.txt && cat f.txt && cat README\"}");
	script_tool("write", "{\"path\":\"sub/g.txt\",\"content\":\"one\\ntwo\\n\"}");
	script_tool("edit", "{\"path\":\"sub/g.txt\",\"old\":\"two\",\"new\":\"three\"}");
	script_tool("read", "{\"path\":\"sub/g.txt\"}");
	script_tool("done", "{\"summary\":\"wrote f.txt\",\"evidence\":\"cat f.txt printed hi, exit 0\"}");
	script_verdict("pass");
	st_agent_config cfg = base_cfg;
	cfg.dir = project;
	harness h;
	run_task(&h, &cfg, "write hi into f.txt");
	run_loop(&h);
	CHECK(!strcmp(h.final, "done"));
	CHECK(srv.n_requests == 6);
	/* the model saw the bash output with exit status and cwd */
	CHECK(strstr(request(1), "hi") && strstr(request(1), "hello"));
	CHECK(strstr(request(1), "[exit 0, cwd ") != NULL);
	CHECK(strstr(request(2), "created sub/g.txt (8 bytes, 2 lines)") != NULL);
	CHECK(strstr(request(3), "edited sub/g.txt at line 2 (-1 +1 lines)") != NULL);
	CHECK(strstr(request(4), "     1\\tone\\n     2\\tthree\\n") != NULL);
	/* the judge call is fresh, forced and strict */
	const char *jr = request(5);
	CHECK(strstr(jr, "\"tool_choice\"") && strstr(jr, "\"verdict\""));
	CHECK(strstr(jr, "completion judge") && !strstr(jr, "Sting agent"));
	/* one-shot: no prompt-cache markers, a larger answer budget */
	CHECK(!strstr(jr, "cache_control") && strstr(jr, "\"max_tokens\":8192"));
	CHECK(strstr(request(0), "cache_control") != NULL); /* agent turns are cached */
	CHECK(strstr(jr, "add f.txt (2 bytes)") && strstr(jr, "+++ b/f.txt\\n@@ -0,0 +1 @@\\n+hi\\n"));
	CHECK(strstr(jr, "=== f.txt (1 lines)\\n     1\\thi\\n") != NULL);
	/* the bash call came before the last edit (#2 write, #3 edit) */
	CHECK(strstr(jr, "## Commands run after the last file edit (#3), with exit status") != NULL);
	/* events */
	CHECK(logged(&h, "\"kind\":\"llm.tool\""));
	CHECK(logged(&h, "\"kind\":\"llm.delta\""));
	CHECK(logged(&h, "\"kind\":\"llm.done\""));
	CHECK(logged(&h, "\"kind\":\"judge.verdict\"") && logged(&h, "\"pass\":true"));
	CHECK(logged(&h, "\"state\":\"judging\""));
	CHECK(logged(&h, "\"state\":\"completed\""));
	CHECK(h.tokens >= 1 && logged(&h, "\"total_out\":"));
	/* nothing reached the disk; the change list is exact */
	char p[600];
	snprintf(p, sizeof p, "%s/f.txt", project);
	CHECK(access(p, F_OK) != 0);
	CHECK(logged(&h, "\"entries\":[{\"path\":\"f.txt\",\"op\":\"add\",\"size\":2},{\"path\":\"sub\",\"op\":\"add\"},{\"path\":\"sub/g.txt\",\"op\":\"add\",\"size\":10}]"));
	/* apply dumps it */
	st_apply ap = {{"ag", 2}, NULL, 0, {0}};
	st_send(h.sys, st_envelope_new((st_address){{"test", 4}, 0}, h.addr, "apply-op", ST_KIND_APPLY, &ap));
	run_loop(&h);
	CHECK(logged(&h, "\"kind\":\"sandbox.applied\"") && logged(&h, "\"count\":3"));
	CHECK(access(p, F_OK) == 0);
	harness_free(&h);
}

/* ---- a tool cache the agent's commands leave in the sandbox is marked
 * ignored: the judge never sees it, apply skips it ---- */
static void test_ignored_cache(void)
{
	make_project();
	script_reset();
	/* the command names the cache directory only through a variable, so
	 * the judge request can be searched for it */
	script_tool("bash", "{\"cmd\":\"d=__py; mkdir ${d}cache__ && printf c > ${d}cache__/m.cpython-311.pyc && printf hi > f.txt\"}");
	script_tool("done", "{\"summary\":\"wrote f.txt\",\"evidence\":\"printf hi > f.txt, exit 0\"}");
	script_verdict("pass");
	st_agent_config cfg = base_cfg;
	cfg.dir = project;
	harness h;
	run_task(&h, &cfg, "write hi into f.txt");
	run_loop(&h);
	CHECK(!strcmp(h.final, "done"));
	CHECK(srv.n_requests == 3);
	const char *jr = request(2);
	CHECK(strstr(jr, "\"verdict\"") != NULL);
	CHECK(strstr(jr, "add f.txt (2 bytes)") && strstr(jr, "+++ b/f.txt\\n@@ -0,0 +1 @@\\n+hi\\n"));
	CHECK(strstr(jr, "__pycache__") == NULL);
	/* the published change list keeps it, marked */
	CHECK(logged(&h, "{\"path\":\"__pycache__\",\"op\":\"add\",\"ignored\":true}"));
	CHECK(logged(&h, "{\"path\":\"f.txt\",\"op\":\"add\",\"size\":2}"));
	st_apply ap = {{"ag", 2}, NULL, 0, {0}};
	st_send(h.sys, st_envelope_new((st_address){{"test", 4}, 0}, h.addr, "apply-op", ST_KIND_APPLY, &ap));
	run_loop(&h);
	CHECK(logged(&h, "\"kind\":\"sandbox.applied\"") && logged(&h, "\"count\":1"));
	char p[600];
	snprintf(p, sizeof p, "%s/f.txt", project);
	CHECK(access(p, F_OK) == 0);
	snprintf(p, sizeof p, "%s/__pycache__", project);
	CHECK(access(p, F_OK) != 0);
	harness_free(&h);
}

/* ---- invalid arguments are denied without effect and never published ---- */
static void test_invalid_args(void)
{
	make_project();
	script_reset();
	script_tool("bash", "{\"command\":\"touch evil\"}");
	script_tool("read", "{\"path\":\"README\",\"offset\":0}");
	script_tool("nosuch", "{}");
	script_tool("done", "{\"summary\":\"nothing\",\"evidence\":\"none\"}");
	st_agent_config cfg = base_cfg;
	cfg.dir = project;
	st_config conf = *st_config_current();
	conf.judge.enabled = false;
	cfg.conf = &conf;
	harness h;
	run_task(&h, &cfg, "try bad calls");
	run_loop(&h);
	CHECK(!strcmp(h.final, "done"));
	CHECK(strstr(request(1), "invalid arguments, nothing was executed: arguments: missing required property \\\"cmd\\\"; arguments: unknown property \\\"command\\\"") != NULL);
	CHECK(strstr(request(2), "offset: must be >= 1") != NULL);
	CHECK(strstr(request(3), "unknown tool \\\"nosuch\\\" (available: bash, read, write, edit, done)") != NULL);
	CHECK(count(h.log.p, "\"kind\":\"llm.tool\"") == 1); /* only done */
	CHECK(count(h.log.p, "\"status\":\"denied\"") == 3);
	CHECK(logged(&h, "\"rubric\":\"mechanical\"") && logged(&h, "\"pass\":true"));
	CHECK(!logged(&h, "\"path\":\"evil\""));
	harness_free(&h);
}

/* ---- judge: fail then pass; mechanical placeholder scan ---- */
static void test_judge_fail_pass(void)
{
	make_project();
	script_reset();
	script_tool("write", "{\"path\":\"f.txt\",\"content\":\"hi\\n\"}");
	script_tool("done", "{\"summary\":\"wrote f.txt\",\"evidence\":\"trust me\"}");
	script_verdict("unknown");
	script_tool("bash", "{\"cmd\":\"cat f.txt\"}");
	script_tool("done", "{\"summary\":\"wrote f.txt\",\"evidence\":\"cat f.txt -> hi, exit 0\"}");
	script_verdict("pass");
	st_agent_config cfg = base_cfg;
	cfg.dir = project;
	harness h;
	run_task(&h, &cfg, "write hi into f.txt");
	run_loop(&h);
	CHECK(!strcmp(h.final, "done"));
	CHECK(srv.n_requests == 6);
	CHECK(strstr(request(3), "verdict: FAIL (1 of 5 failed verdicts allowed)") != NULL);
	CHECK(strstr(request(3), "- tests-run: unknown") != NULL);
	CHECK(count(h.log.p, "\"kind\":\"judge.verdict\"") == 2);
	harness_free(&h);

	/* a TODO in an added line fails mechanically: no judge model call */
	make_project();
	script_reset();
	script_tool("write", "{\"path\":\"a.c\",\"content\":\"int f(void) { return 0; } // TODO real\\n\"}");
	script_tool("done", "{\"summary\":\"f\",\"evidence\":\"e\"}");
	script_tool("write", "{\"path\":\"a.c\",\"content\":\"int f(void) { return 1; }\\n\"}");
	script_tool("done", "{\"summary\":\"f\",\"evidence\":\"e\"}");
	script_verdict("pass");
	run_task(&h, &cfg, "write f");
	run_loop(&h);
	CHECK(!strcmp(h.final, "done"));
	CHECK(srv.n_requests == 5);
	CHECK(strstr(request(2), "a.c:1: TODO: int f(void)") != NULL);
	CHECK(!strstr(request(2), "\"tool_choice\""));
	harness_free(&h);
}

/* ---- five failed verdicts end the task as failed ---- */
static void test_five_failures(void)
{
	make_project();
	script_reset();
	for (int i = 0; i < 5; i++) {
		script_tool("done", "{\"summary\":\"s\",\"evidence\":\"e\"}");
		script_verdict("fail");
	}
	st_agent_config cfg = base_cfg;
	cfg.dir = project;
	harness h;
	run_task(&h, &cfg, "anything");
	run_loop(&h);
	CHECK(!strcmp(h.final, "failed"));
	CHECK(logged(&h, "\"detail\":\"5 failed verdicts\""));
	CHECK(srv.n_requests == 10);
	harness_free(&h);
}

/* ---- agent.max_tokens, agent.bash_timeout, judge.model,
 * judge.spec_checks and judge.max_failures (spec/config.md) ---- */
static void test_config_keys(void)
{
	make_project();
	script_reset();
	script_tool("bash", "{\"cmd\":\"sleep 5\"}");
	for (int i = 0; i < 2; i++) {
		script_tool("done", "{\"summary\":\"s\",\"evidence\":\"e\"}");
		script_verdict("fail");
	}
	st_config conf = *st_config_current();
	conf.agent.max_tokens = 777;
	conf.agent.bash_timeout = 1;
	conf.judge.model = "anthropic/judge-x";
	conf.judge.spec_checks = false;
	conf.judge.max_failures = 2;
	st_agent_config cfg = base_cfg;
	cfg.dir = project;
	cfg.conf = &conf;
	size_t vreqs = srv.n_vreqs;
	harness h;
	run_task(&h, &cfg, "anything");
	run_loop(&h);
	CHECK(!strcmp(h.final, "failed"));
	CHECK(logged(&h, "\"detail\":\"2 failed verdicts\""));
	CHECK(srv.n_requests == 5); /* 3 agent turns, 2 rubric calls */
	CHECK(srv.n_vreqs == vreqs); /* no verifier call */
	CHECK(strstr(request(0), "\"max_tokens\":777") && strstr(request(0), "\"model\":\"fake-model\""));
	CHECK(strstr(request(0), "timeout_s, default 1 s, max 1800 s") != NULL);
	CHECK(strstr(request(1), "[timed out after 1s; shell restarted in ") != NULL);
	CHECK(strstr(request(2), "\"model\":\"judge-x\"") != NULL);
	CHECK(strstr(request(3), "verdict: FAIL (1 of 2 failed verdicts allowed)") != NULL);
	harness_free(&h);
}

/* ---- tool-less turns get nudged; the fourth in a row fails ---- */
static void test_nudges(void)
{
	make_project();
	script_reset();
	for (int i = 0; i < 4; i++)
		script_text("I think it is done.");
	st_agent_config cfg = base_cfg;
	cfg.dir = project;
	harness h;
	run_task(&h, &cfg, "anything");
	run_loop(&h);
	CHECK(!strcmp(h.final, "failed"));
	CHECK(logged(&h, "model ended 4 consecutive turns without calling a tool"));
	CHECK(strstr(request(1), "You ended your turn without calling a tool") != NULL);
	harness_free(&h);
}

/* ---- cancel: a running bash is killed; a hanging model stream is dropped ---- */
static void test_cancel(void)
{
	make_project();
	script_reset();
	script_tool("bash", "{\"cmd\":\"sleep 30\"}");
	st_agent_config cfg = base_cfg;
	cfg.dir = project;
	harness h;
	run_task(&h, &cfg, "sleep");
	h.cancel_on = ST_KIND_TOOL_CALL;
	run_loop(&h);
	CHECK(!strcmp(h.final, "cancelled"));
	CHECK(h.cancel_sent && st_mono_ns() - h.cancel_at < 3000000000LL);
	CHECK(logged(&h, "[cancelled by the user; shell restarted]"));
	CHECK(logged(&h, "\"state\":\"cancelled\",\"detail\":\"cancelled\""));
	CHECK(srv.n_requests == 1);
	harness_free(&h);

	script_reset();
	script_hang();
	run_task(&h, &cfg, "hang");
	h.cancel_on = ST_KIND_AGENT_STATE; /* "thinking": the stream is open */
	run_loop(&h);
	CHECK(!strcmp(h.final, "cancelled"));
	/* cancelled within a moment, whether or not the request got out yet */
	CHECK(srv.n_requests <= 1 && h.cancel_sent && st_mono_ns() - h.cancel_at < 3000000000LL);
	harness_free(&h);
}

/* Reported summaries survive retry errors and subsequent success separately. */
static void test_upstream_attempts(void)
{
	const char *retry = "{\"type\":\"error\",\"code\":\"upstream\",\"message\":\"first request failed\",\"retryable\":true,"
		"\"upstream_attempts\":{\"generation\":1,\"transport\":1,\"control\":0,\"failed\":1}}\n";
	const char *success =
		"{\"type\":\"tool\",\"call_id\":\"done-1\",\"name\":\"done\",\"args\":{\"summary\":\"s\",\"evidence\":\"e\"}}\n"
		"{\"type\":\"done\",\"message\":{\"role\":\"assistant\",\"parts\":["
		"{\"type\":\"tool_call\",\"call_id\":\"done-1\",\"name\":\"done\",\"args\":{\"summary\":\"s\",\"evidence\":\"e\"}}]},"
		"\"done\":{\"model\":\"reported/model\",\"stop\":\"tool_use\",\"usage\":{\"input_tokens\":2,\"output_tokens\":3},"
		"\"upstream_attempts\":{\"generation\":1,\"transport\":1,\"control\":0,\"failed\":0}}}\n";
	const char *failure = "{\"type\":\"error\",\"code\":\"upstream\",\"message\":\"terminal failure\","
		"\"upstream_attempts\":{\"generation\":2,\"transport\":1,\"control\":1,\"failed\":2}}\n";
	for (int scenario = 0; scenario < 3; scenario++) {
		bool terminal_failure = scenario != 0, judge_failure = scenario == 2;
		make_project();
		script_reset();
		pthread_mutex_lock(&srv.mu);
		srv.responses[srv.n_responses++] = strdup(judge_failure ? success : terminal_failure ? failure : retry);
		if (!terminal_failure) srv.responses[srv.n_responses++] = strdup(success);
		else if (judge_failure) srv.responses[srv.n_responses++] = strdup(failure);
		pthread_mutex_unlock(&srv.mu);
		char url[64]; snprintf(url, sizeof url, "http://127.0.0.1:%d", srv.port);
		setenv("STING_AUTH_GATEWAY_URL", url, 1);
		setenv("STING_AUTH_GATEWAY_TOKEN", "isolated-attempt-capability", 1);
		st_config conf = *st_config_current();
		conf.sandbox.enabled = false; conf.judge.enabled = judge_failure;
		conf.judge.spec_checks = false; conf.judge.max_failures = 1;
		st_agent_config cfg = base_cfg;
		cfg.dir = project; cfg.model = "reported/model"; cfg.conf = &conf;
		harness h;
		run_task(&h, &cfg, "finish this task");
		run_loop(&h);
		CHECK(!strcmp(h.final, terminal_failure ? "failed" : "done"));
		CHECK(srv.n_requests == (size_t)(terminal_failure && !judge_failure ? 1 : 2));
		int errors = 0, completions = 0;
		for (const char *line = h.log.p; line && *line;) {
			const char *nl = strchr(line, '\n');
			size_t n = nl ? (size_t)(nl - line) + 1 : strlen(line);
			st_envelope event;
			int rc = st_envelope_decode(line, n, &event);
			CHECK(rc == 0);
			if (!rc) {
				if (event.kind == ST_KIND_ERROR && event.body.error.has_upstream_attempts) {
					const st_error *error = &event.body.error;
					errors++;
					CHECK(error->upstream_attempts.generation == (terminal_failure ? 2 : 1));
					CHECK(error->upstream_attempts.transport == 1 &&
						error->upstream_attempts.control == (terminal_failure ? 1 : 0) &&
						error->upstream_attempts.failed == (terminal_failure ? 2 : 1));
					const char *code = judge_failure ? "judge" : terminal_failure ? "upstream" : "retry";
					CHECK(error->code.n == strlen(code) && !memcmp(error->code.p, code, error->code.n));
				}
				if (event.kind == ST_KIND_DONE) {
					const st_done *done = &event.body.done;
					completions++;
					CHECK(done->has_upstream_attempts && done->upstream_attempts.generation == 1 &&
						done->upstream_attempts.transport == 1 && done->upstream_attempts.control == 0 &&
						done->upstream_attempts.failed == 0);
				}
				st_envelope_free(&event);
			}
			line += n;
		}
		CHECK(errors == 1 && completions == (terminal_failure && !judge_failure ? 0 : 1));
		harness_free(&h);
		unsetenv("STING_AUTH_GATEWAY_URL"); unsetenv("STING_AUTH_GATEWAY_TOKEN");
	}
}

/* ---- without a sandbox, writes hit the disk and the change list comes
 * from the files the tools touched; apply is refused ---- */
static void test_no_sandbox(void)
{
	make_project();
	script_reset();
	script_tool("edit", "{\"path\":\"README\",\"old\":\"hello\",\"new\":\"bye\"}");
	script_tool("write", "{\"path\":\"n.txt\",\"content\":\"new\\n\"}");
	script_tool("done", "{\"summary\":\"s\",\"evidence\":\"e\"}");
	st_agent_config cfg = base_cfg;
	cfg.dir = project;
	st_config conf = *st_config_current();
	conf.sandbox.enabled = false;
	conf.judge.enabled = false;
	cfg.conf = &conf;
	harness h;
	run_task(&h, &cfg, "edit");
	run_loop(&h);
	CHECK(!strcmp(h.final, "done"));
	CHECK(logged(&h, "\"entries\":[{\"path\":\"README\",\"op\":\"modify\",\"size\":4},{\"path\":\"n.txt\",\"op\":\"add\",\"size\":4}]"));
	char p[600];
	snprintf(p, sizeof p, "%s/n.txt", project);
	CHECK(access(p, F_OK) == 0);
	st_apply ap = {{"ag", 2}, NULL, 0, {0}};
	st_send(h.sys, st_envelope_new((st_address){{"test", 4}, 0}, h.addr, "apply-op", ST_KIND_APPLY, &ap));
	st_loop_timer(h.loop, 500000000LL, deadline, NULL);
	run_loop(&h);
	CHECK(logged(&h, "\"code\":\"no_sandbox\""));
	harness_free(&h);
}

static void test_private_auth_capabilities(void)
{
	const char *names[] = {"STING_AUTH_BRIDGE_TOKEN", "STING_AUTH_GATEWAY_TOKEN",
			       "STING_PUBLIC_TOOL_PROOF"};
	char *previous[3];
	for (size_t i = 0; i < ST_ARRAY_LEN(names); i++) {
		const char *value = getenv(names[i]);
		previous[i] = value ? st_xstrndup(value, strlen(value)) : NULL;
		setenv(names[i], "kept", 1);
	}
	make_project();
	script_reset();
	script_tool("bash", "{\"cmd\":\"test -z \\\"${STING_AUTH_BRIDGE_TOKEN+x}\\\" && test -z \\\"${STING_AUTH_GATEWAY_TOKEN+x}\\\" && printf %s \\\"$STING_PUBLIC_TOOL_PROOF\\\" > tool-env.txt\"}");
	script_tool("done", "{\"summary\":\"Checked tool environment\",\"evidence\":\"The real shell wrote the public marker only after both private capabilities were absent\"}");
	st_agent_config cfg = base_cfg;
	cfg.dir = project;
	st_config conf = *st_config_current();
	conf.sandbox.enabled = false;
	conf.judge.enabled = false;
	cfg.conf = &conf;
	harness h;
	run_task(&h, &cfg, "Check private auth capabilities are absent from the tool environment");
	run_loop(&h);
	CHECK(!strcmp(h.final, "done"));
	char path[600];
	snprintf(path, sizeof path, "%s/tool-env.txt", project);
	size_t size = 0;
	char *data = slurp(path, &size);
	CHECK(data && size == 4 && !memcmp(data, "kept", 4));
	free(data);
	harness_free(&h);
	for (size_t i = 0; i < ST_ARRAY_LEN(names); i++) {
		if (previous[i])
			setenv(names[i], previous[i], 1);
		else
			unsetenv(names[i]);
		free(previous[i]);
	}
}

/* ---- no_net: the agent's bash cannot reach a TCP listener on the host's
 * loopback (the fake model server itself), the default agent can; the
 * model is told; no_net without the sandbox is refused ---- */
#ifdef __APPLE__
/* One request → 200 → close; a no-net probe simply never connects and the
 * poll bounds the wait. */
static void *probe_serve(void *arg)
{
	int fd = (int)(intptr_t)arg;
	struct pollfd p = {fd, POLLIN, 0};
	if (poll(&p, 1, 30000) > 0) {
		int c = accept(fd, NULL, NULL);
		if (c >= 0) {
			char b[512];
			read(c, b, sizeof b);
			static const char r[] =
				"HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
			ssize_t w = write(c, r, sizeof r - 1);
			(void)w;
			close(c);
		}
	}
	close(fd);
	return NULL;
}
#endif

static bool net_probe(bool no_net)
{
	make_project();
	script_reset();
	char args[256];
#ifdef __APPLE__
	/* The guest sandbox backend has no raw egress — net-enabled sandboxes
	 * reach out through the injected http_proxy, so probe with busybox
	 * wget, which honours it. The fetch must not hit the scripted model
	 * server (every request there consumes a response), so serve a
	 * one-shot 200 on a private listener. */
	int pf = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in pa;
	memset(&pa, 0, sizeof pa);
	pa.sin_family = AF_INET;
	pa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	CHECK(pf >= 0 && bind(pf, (struct sockaddr *)&pa, sizeof pa) == 0 &&
	      listen(pf, 4) == 0);
	socklen_t pl = sizeof pa;
	getsockname(pf, (struct sockaddr *)&pa, &pl);
	pthread_t probe;
	pthread_create(&probe, NULL, probe_serve, (void *)(intptr_t)pf);
	snprintf(args, sizeof args,
		 "{\"cmd\":\"busybox wget -q -T 15 -O /dev/null http://127.0.0.1:%d/ && echo NET_OK\"}",
		 ntohs(pa.sin_port));
#else
	snprintf(args, sizeof args,
		 "{\"cmd\":\"(exec 3<>/dev/tcp/127.0.0.1/%d) 2>/dev/null && echo NET_OK\"}", srv.port);
#endif
	script_tool("bash", args);
	script_tool("done", "{\"summary\":\"s\",\"evidence\":\"e\"}");
	st_agent_config cfg = base_cfg;
	cfg.dir = project;
	st_config conf = *st_config_current();
	conf.judge.enabled = false;
	conf.sandbox.network = !no_net;
	cfg.conf = &conf;
	harness h;
	run_task(&h, &cfg, "probe the network");
	run_loop(&h);
	CHECK(!strcmp(h.final, "done"));
	bool told = strstr(request(0), "You have NO network") != NULL;
	CHECK(told == no_net);
	bool ok = strstr(h.log.p ? h.log.p : "", "NET_OK\\n") != NULL;
	harness_free(&h);
#ifdef __APPLE__
	/* Wake the probe's accept so the thread never parks on a no-net
	 * run, then collect it. */
	{
		int w = socket(AF_INET, SOCK_STREAM, 0);
		if (w >= 0) {
			connect(w, (struct sockaddr *)&pa, sizeof pa);
			close(w);
		}
		pthread_join(probe, NULL);
	}
#endif
	return ok;
}

/* ---- the judge sees a docstring the agent never touched (full file
 * content, outside the diff hunk), fails requirements-covered with a
 * precise reason, the agent gets exactly that reason, adds the check, and
 * the second evaluation sees it without the first judge's reasoning (Go
 * TestUncoveredRequirementFailsThenCovered) ---- */
static void test_requirements(void)
{
	make_project();
	char path[600];
	snprintf(path, sizeof path, "%s/slug.py", project);
	FILE *f = fopen(path, "w");
	fputs("def slugify(text, max_len=None):\n"
	      "    \"\"\"Return a slug. If max_len is set, truncate at a word boundary.\"\"\"\n"
	      "    words = text.split()\n"
	      "    out = []\n"
	      "    for w in words:\n"
	      "        out.append(w.lower())\n"
	      "    joined = '-'.join(out)\n"
	      "    return joined\n",
	      f);
	fclose(f);
	const char *reason =
		"max_len word-boundary truncation (slug.py:2) is implemented nowhere and no command exercises it";
	script_reset();
	turn t;
	turn_begin(&t);
	turn_tool(&t, "toolu_1", "edit",
		  "{\"path\":\"slug.py\",\"old\":\"    return joined\\n\",\"new\":\"    return joined.strip('-')\\n\"}");
	turn_tool(&t, "toolu_2", "bash", "{\"cmd\":\"echo unit tests ok\"}");
	turn_end(&t, "tool_use");
	script_tool("done", "{\"summary\":\"slugify strips dashes\",\"evidence\":\"strip -> echo unit tests ok -> exit 0\"}");
	script_verdict_req("pass", reason);
	script_tool("bash", "{\"cmd\":\"echo max_len check ok\"}");
	script_tool("done", "{\"summary\":\"slugify strips dashes; max_len checked\",\"evidence\":\"max_len -> echo max_len check ok -> exit 0\"}");
	script_verdict("pass");
	st_agent_config cfg = base_cfg;
	cfg.dir = project;
	harness h;
	run_task(&h, &cfg, "fix slugify per its docstring");
	run_loop(&h);
	CHECK(!strcmp(h.final, "done"));
	CHECK(srv.n_requests == 6);
	/* requests: 0 turn, 1 done turn, 2 judge, 3 turn, 4 done turn, 5 judge */
	const char *first = request(2);
	CHECK(strstr(first, "     2\\t    \\\"\\\"\\\"Return a slug. If max_len is set, truncate at a word boundary.\\\"\\\"\\\"\\n") != NULL);
	CHECK(strstr(first, "-    return joined\\n+    return joined.strip('-')\\n") != NULL);
	CHECK(strstr(first, "#2 $ echo unit tests ok -> exit 0\\n") != NULL);
	CHECK(strstr(first, "## Commands run after the last file edit (#1), with exit status") != NULL);
	CHECK(strstr(first, "requirements-covered (mandatory)") && strstr(first, "enumerate them yourself"));
	/* the agent got exactly the judge's reason */
	char want[400];
	snprintf(want, sizeof want, "- requirements-covered: fail — %s", reason);
	CHECK(strstr(request(3), want) != NULL);
	const char *second = request(5);
	CHECK(strstr(second, "#2 $ echo unit tests ok -> exit 0") != NULL);
	CHECK(strstr(second, "#4 $ echo max_len check ok -> exit 0") != NULL);
	CHECK(strstr(second, "#3 done ") && strstr(second, "(earlier claim, rejected)"));
	CHECK(!strstr(second, reason)); /* no leak of the previous judge's reasoning */
	harness_free(&h);
}

/* ---- evidence stays bounded with huge outputs and claims, keeps the
 * newest entries, marks every cut, and never splits a UTF-8 character
 * (Go TestEvidenceBounded, TestClipKeepsUTF8) ---- */
static void test_evidence_bounded(void)
{
	make_project();
	script_reset();
	turn t;
	turn_begin(&t);
	for (int i = 1; i <= 60; i++) {
		char id[32], args[200];
		snprintf(id, sizeof id, "toolu_%d", i);
		snprintf(args, sizeof args,
			 "{\"cmd\":\"head -c 65536 /dev/zero | tr '\\\\\\\\0' o; (exit %d)\"}", i % 2);
		if (i == 1)
			snprintf(args, sizeof args, "{\"cmd\":\"printf older-small\"}");
		turn_tool(&t, id, "bash", args);
	}
	/* an odd prefix byte puts every clip point inside a 2-byte character */
	turn_tool(&t, "toolu_u", "bash", "{\"cmd\":\"printf x; for i in $(seq 3000); do printf '\\u00e9'; done\"}");
	st_buf claim = {0};
	st_buf_puts(&claim, "{\"summary\":\"x");
	for (int i = 0; i < 20000; i++)
		st_buf_puts(&claim, "\u00e9");
	st_buf_puts(&claim, "\",\"evidence\":\"e\"}");
	turn_tool(&t, "toolu_d", "done", claim.p);
	turn_end(&t, "tool_use");
	st_buf_free(&claim);
	script_verdict("pass");
	st_agent_config cfg = base_cfg;
	cfg.dir = project;
	harness h;
	run_task(&h, &cfg, "t");
	run_loop(&h);
	CHECK(!strcmp(h.final, "done"));
	const char *jr = request(1);
	size_t limit = 2 * (8 << 10) + (16 << 10) + (24 << 10) + (32 << 10) + (128 << 10) + (8 << 10) +
		       (16 << 10); /* evidence bound + system prompt, rubric and schema */
	CHECK(strlen(jr) <= limit);
	CHECK(strstr(jr, "older commands omitted for length") != NULL);
	CHECK(strstr(jr, "older entries omitted for length") != NULL);
	const char *e60 = strstr(jr, "#60 $ head -c 65536 /dev/zero");
	CHECK(e60 && strstr(e60, " o; (exit 0) -> exit 0\\n"));
	if (!e60 || !strstr(e60, " o; (exit 0) -> exit 0\\n"))
		fprintf(stderr, "evidence #60: %.120s\n", e60 ? e60 : "(absent)");
	CHECK(strstr(jr, "#59 $ ") && strstr(jr, " -> exit 1\\n"));
	CHECK(strstr(jr, "#61 $ printf x;") != NULL);
	CHECK(strstr(jr, "bytes elided") != NULL);
	/* A tiny older entry must not fill the gap left by the first large
	 * excluded entry: both evidence sections remain contiguous suffixes. */
	CHECK(!strstr(jr, "#1 $") && !strstr(jr, "#1 bash "));
	CHECK(!strstr(jr, "\\ufffd")); /* every cut on a character boundary */
	harness_free(&h);
}

static void test_no_net(void)
{
	CHECK(!net_probe(true));
	CHECK(net_probe(false));

	script_reset();
	st_agent_config cfg = base_cfg;
	cfg.dir = project;
	st_config conf = *st_config_current();
	conf.sandbox.network = false;
	conf.sandbox.enabled = false;
	cfg.conf = &conf;
	harness h;
	run_task(&h, &cfg, "x");
	run_loop(&h);
	CHECK(!strcmp(h.final, "failed"));
	CHECK(logged(&h, "no network requires the sandbox: NoNet and NoSandbox cannot be combined"));
	CHECK(srv.n_requests == 0);
	harness_free(&h);
}

/* ---- bash timeout restarts the shell; output cap keeps head and tail ---- */
static void test_timeout_and_cap(void)
{
	make_project();
	script_reset();
	script_tool("bash", "{\"cmd\":\"cd sub 2>/dev/null; sleep 5\",\"timeout_s\":1}");
	script_tool("bash", "{\"cmd\":\"seq 1 100000\"}");
	script_tool("done", "{\"summary\":\"s\",\"evidence\":\"e\"}");
	st_agent_config cfg = base_cfg;
	cfg.dir = project;
	st_config conf = *st_config_current();
	conf.judge.enabled = false;
	cfg.conf = &conf;
	harness h;
	run_task(&h, &cfg, "slow");
	run_loop(&h);
	CHECK(!strcmp(h.final, "done"));
	CHECK(strstr(request(1), "[timed out after 1s; shell restarted in ") != NULL);
	const char *r2 = request(2);
	CHECK(strstr(r2, "1\\n2\\n3\\n") && strstr(r2, "99999\\n100000\\n"));
	CHECK(strstr(r2, "bytes elided") != NULL);
	CHECK(logged(&h, "\"truncated\":true"));
	harness_free(&h);
}

/* ---- specification checks ---- */

static void put_check(st_buf *b, const char *id, const char *req, const char *cmd,
		      const char *derivation, int expect_exit, const char *expect)
{
	st_buf_puts(b, b->n > 1 ? ",{\"id\":" : "{\"id\":");
	st_json_put_cstr(b, id);
	st_buf_puts(b, ",\"requirement\":");
	st_json_put_cstr(b, req);
	st_buf_puts(b, ",\"command\":");
	st_json_put_cstr(b, cmd);
	st_buf_puts(b, ",\"derivation\":");
	st_json_put_cstr(b, derivation);
	st_buf_printf(b, ",\"expect_exit\":%d,\"expect_stdout\":", expect_exit);
	if (expect)
		st_json_put_cstr(b, expect);
	else
		st_buf_puts(b, "null");
	st_buf_putc(b, '}');
}

static char *edit_args(const char *path, const char *old, const char *nw)
{
	st_buf b = {0};
	st_buf_puts(&b, "{\"path\":");
	st_json_put_cstr(&b, path);
	st_buf_puts(&b, ",\"old\":");
	st_json_put_cstr(&b, old);
	st_buf_puts(&b, ",\"new\":");
	st_json_put_cstr(&b, nw);
	st_buf_putc(&b, '}');
	return b.p;
}

/* The span of the log from the n-th occurrence of needle (0-based) to the
 * next one. */
static bool nth_has(const char *hay, const char *needle, int n, const char *what)
{
	const char *p = hay;
	for (int i = 0; p && i <= n; i++) {
		p = strstr(p, needle);
		if (p && i < n)
			p++;
	}
	if (!p)
		return false;
	const char *end = strstr(p + 1, needle);
	const char *w = strstr(p, what);
	return w && (!end || w < end);
}

/* The verifier's checks (written from the docstring) run before and after
 * the change. The first, buggy change leaves one requirement unmet
 * (still-failing) and breaks one that the original code met (regressed);
 * the agent gets both with pre/post outputs, fixes the code and disputes a
 * defective check, which stays still-failing and does not block a passing
 * verdict: the judge, not the code, decides. The same checks are reused
 * (one verifier call), and checks that write into the project are
 * discarded without reaching the agent's sandbox (Go
 * TestSpecChecksDifferential). */
static void test_spec_checks(void)
{
	if (st_sandbox_supported() < 0 || system("command -v python3 >/dev/null 2>&1") != 0) {
		fprintf(stderr, "test_agent: spec checks skipped (no sandbox or no python3)\n");
		return;
	}
	make_project();
	const char *stub =
		"def cut(text, n):\n"
		"    \"\"\"Return text cut to at most n characters at a space; a cut exactly at the end of a word keeps that word.\"\"\"\n"
		"    return text\n";
	const char *buggy = "    head = text[:n]\n    i = head.rfind(' ')\n    return head[:i] if i > 0 else head\n";
	const char *fixed = "    if len(text) <= n:\n        return text\n    if text[n] == ' ':\n        return text[:n]\n    i = text[:n].rfind(' ')\n    return text[:i] if i > 0 else text[:n]\n";
	char path[600];
	snprintf(path, sizeof path, "%s/wrap.py", project);
	FILE *f = fopen(path, "w");
	fputs(stub, f);
	fclose(f);
	script_reset();
	char *e1 = edit_args("wrap.py", "    return text\n", buggy);
	char *e2 = edit_args("wrap.py", buggy, fixed);
	script_tool("edit", e1);
	script_tool("done", "{\"summary\":\"cut implemented\",\"evidence\":\"looks right\"}");
	script_verdict_req("pass", "c1 still fails and c2 regressed");
	script_tool("edit", e2);
	script_tool("done", "{\"summary\":\"cut fixed\",\"evidence\":\"c1 and c2 pass; check c5 is defective because print(1) can never print 2\"}");
	script_verdict("pass");
	free(e1);
	free(e2);
	st_buf checks = {0};
	st_buf_putc(&checks, '[');
	put_check(&checks, "x", "a cut exactly at the end of a word keeps that word",
		  "python3 -c 'from wrap import cut; print(repr(cut(\"hello world test\", 11)))'",
		  "11 chars end at 'world'", 0, "'hello world'");
	put_check(&checks, "y", "short text unchanged",
		  "python3 -c 'from wrap import cut; print(repr(cut(\"hello world\", 20)))'", "", 0,
		  "'hello world'");
	put_check(&checks, "z", "writes", "touch inproject.txt; echo ok", "", 0, "ok");
	st_buf long_cmd = {0};
	st_buf_puts(&long_cmd, "echo ");
	for (int i = 0; i < ST_JUDGE_MAX_CHECK_COMMAND; i++)
		st_buf_putc(&long_cmd, 'a');
	put_check(&checks, "w", "too long", long_cmd.p, "", 0, NULL);
	put_check(&checks, "d", "defective", "python3 -c 'print(1)'", "", 0, "2");
	st_buf_putc(&checks, ']');
	set_checks(checks.p);
	st_buf_free(&checks);
	st_buf_free(&long_cmd);
	st_agent_config cfg = base_cfg;
	cfg.dir = project;
	harness h;
	run_task(&h, &cfg, "implement cut per its docstring");
	run_loop(&h);
	CHECK(!strcmp(h.final, "done"));
	CHECK(srv.n_requests == 6); /* 4 agent turns, 2 judge calls */
	CHECK(srv.n_vreqs == 1);    /* the second claim reused the checks */
	/* the verifier saw the docstring and the signature, not the body */
	const char *vp = vrequest(0);
	CHECK(strstr(vp, "a cut exactly at the end of a word keeps that word") != NULL);
	CHECK(strstr(vp, "     1\\tdef cut(text, n):") != NULL);
	CHECK(!strstr(vp, "rfind"));
	CHECK(strstr(vp, "runs every check twice") != NULL);
	/* a strict, forced, uncached call */
	CHECK(strstr(vp, "\"tool_choice\":{\"type\":\"tool\",\"name\":\"spec_checks\"}") != NULL);
	CHECK(strstr(vp, "\"strict\":true") && !strstr(vp, "cache_control"));
	/* two verdicts: the first failed, the second passed */
	CHECK(count(h.log.p, "\"kind\":\"judge.verdict\"") == 2);
	CHECK(nth_has(h.log.p, "\"kind\":\"judge.verdict\"", 0, "\"pass\":false"));
	CHECK(nth_has(h.log.p, "\"kind\":\"judge.verdict\"", 1, "\"pass\":true"));
	/* the first done result: both runs of the failing checks */
	const char *first = request(3);
	static const char *const want_first[] = {
		"### c2 REGRESSED — short text unchanged",
		"pre :     pass, exit 0, stdout \\\"'hello world'\\\\n\\\"",
		"post:     fail, exit 0, stdout \\\"'hello'\\\\n\\\" (stdout differs)",
		"### c1 STILL-FAILING — a cut exactly at the end of a word keeps that word",
		"derivation: 11 chars end at 'world'",
		"pre :     fail, exit 0, stdout \\\"'hello world test'\\\\n\\\" (stdout differs)",
		"check <id> is defective because",
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(want_first); i++) {
		CHECK(strstr(first, want_first[i]) != NULL);
		if (!strstr(first, want_first[i]))
			fprintf(stderr, "first done result lacks %s\n", want_first[i]);
	}
	const char *reg = strstr(first, "### c2 REGRESSED"), *still = strstr(first, "### c1 STILL-FAILING");
	CHECK(reg && still && reg < still); /* regressed checks come first */
	/* the judge's evidence, right after the claim */
	const char *ev = request(2);
	static const char *const want_ev[] = {
		"## Specification checks",
		"5 checks: 1 regressed, 2 still-failing, 2 invalid, 0 not-run, 0 fixed, 0 stable.",
		"### c3 INVALID",
		"changed project files (inproject.txt)",
		"### c4 INVALID",
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(want_ev); i++)
		CHECK(strstr(ev, want_ev[i]) != NULL);
	const char *claim = strstr(ev, "## Completion claim (done)");
	const char *sec = strstr(ev, "## Specification checks");
	const char *cmds = strstr(ev, "## Commands run after the last file edit");
	CHECK(claim && sec && cmds && claim < sec && sec < cmds);
	const char *ev2 = request(5);
	static const char *const want_ev2[] = {
		"5 checks: 0 regressed, 1 still-failing, 2 invalid, 0 not-run, 1 fixed, 1 stable.",
		"### c5 STILL-FAILING", "c1 FIXED", "c2 STABLE", "check c5 is defective because",
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(want_ev2); i++)
		CHECK(strstr(ev2, want_ev2[i]) != NULL);
	/* the agent's sandbox holds only its own change */
	CHECK(!logged(&h, "inproject.txt"));
	CHECK(logged(&h, "\"entries\":[{\"path\":\"wrap.py\",\"op\":\"modify\""));
	snprintf(path, sizeof path, "%s/inproject.txt", project);
	CHECK(access(path, F_OK) != 0);
	harness_free(&h);
}

/* The pre-change tree shows the project before the agent's change, the
 * post-change tree after it, with and without the agent's own sandbox;
 * restoring the originals never touches the real files (Go
 * TestPreTreeShowsOriginal). */
static void test_pre_tree(void)
{
	if (st_sandbox_supported() < 0)
		return;
	for (int no_sandbox = 0; no_sandbox <= 1; no_sandbox++) {
		make_project();
		char path[600];
		snprintf(path, sizeof path, "%s/f.txt", project);
		FILE *f = fopen(path, "w");
		fputs("old\n", f);
		fclose(f);
		script_reset();
		script_tool("write", "{\"path\":\"f.txt\",\"content\":\"new\\n\"}");
		script_tool("write", "{\"path\":\"g.txt\",\"content\":\"added\\n\"}");
		script_tool("done", "{\"summary\":\"s\",\"evidence\":\"e\"}");
		script_verdict("pass");
		st_buf checks = {0};
		st_buf_putc(&checks, '[');
		put_check(&checks, "c1", "trees", "cat f.txt; ls g.txt 2>/dev/null || echo no-g", "", 0,
			  "unmatched");
		st_buf_putc(&checks, ']');
		set_checks(checks.p);
		st_buf_free(&checks);
		st_agent_config cfg = base_cfg;
		cfg.dir = project;
		st_config conf = *st_config_current();
		conf.sandbox.enabled = !no_sandbox;
		cfg.conf = &conf;
		harness h;
		run_task(&h, &cfg, "write the files");
		run_loop(&h);
		CHECK(!strcmp(h.final, "done"));
		const char *ev = request(3);
		bool pre = strstr(ev, "pre :     fail, exit 0, stdout \\\"old\\\\nno-g\\\\n\\\"") != NULL;
		bool post = strstr(ev, "post:     fail, exit 0, stdout \\\"new\\\\ng.txt\\\\n\\\"") != NULL;
		CHECK(pre && post);
		if (!pre || !post)
			fprintf(stderr, "no_sandbox=%d: %.600s\n", no_sandbox,
				strstr(ev, "### c1") ? strstr(ev, "### c1") : ev);
		harness_free(&h);
		char data[64] = "";
		f = fopen(path, "r");
		if (f) {
			size_t k = fread(data, 1, sizeof data - 1, f);
			data[k] = '\0';
			fclose(f);
		}
		CHECK(!strcmp(data, no_sandbox ? "new\n" : "old\n"));
	}
}

static st_check_outcome *run_res;
static size_t run_n;

static void run_done(void *ud, st_check_outcome *runs, size_t n)
{
	run_res = runs;
	run_n = n;
	st_loop_stop(ud);
}

static void runs_free(void)
{
	for (size_t i = 0; run_res && i < run_n; i++)
		st_check_outcome_free(&run_res[i]);
	free(run_res);
	run_res = NULL;
}

static int apply_tree(void *ud, st_root root, const char *view)
{
	return st_sandbox_apply(ud, NULL, 0, view) < 0 ? -1 : 0;
}

static void run_checks(st_loop *l, st_sandbox *sb, const st_check *c, size_t n, int64_t timeout,
		       int64_t budget)
{
	run_res = NULL;
	st_agent_run_checks(l, st_sandbox_lower(sb), c, n, NULL, NULL, apply_tree, sb, timeout, budget, run_done,
			    l);
	st_loop_timer(l, 30LL * 1000000000, deadline, NULL);
	st_loop_run(l);
}

/* Per-run timeout and per-tree budget (Go TestRunChecksTimeoutsAndBudget). */
static void test_run_checks(void)
{
	if (st_sandbox_supported() < 0) {
		fprintf(stderr, "test_agent: check runner skipped: %s\n", st_errmsg());
		return;
	}
	make_project();
	st_sandbox *sb = st_sandbox_new(project, NULL);
	CHECK(sb != NULL);
	if (!sb)
		return;
	char x[] = "x", c1[] = "c1", c2[] = "c2", c3[] = "c3", c4[] = "c4", e[] = "";
	char k1[] = "echo x; echo err >&2", k2[] = "exit 3", k3[] = "sleep 5", k4[] = "echo y";
	st_check checks[] = {
		{c1, e, k1, e, 0, x, 1},
		{c2, e, k2, e, 3, NULL, 0},
		{c3, e, k3, e, 0, NULL, 0},
		{c4, e, k4, e, 0, x, 1},
	};
	st_loop *l = st_loop_new();
	/* per-run timeout: the sleeper fails, the others still run */
	run_checks(l, sb, checks, 4, 300000000LL, 60LL * 1000000000);
	CHECK(run_res && run_n == 4);
	if (run_res && run_n == 4) {
		st_check_status want[] = {ST_CHECK_PASS, ST_CHECK_PASS, ST_CHECK_FAIL, ST_CHECK_FAIL};
		for (size_t i = 0; i < 4; i++) {
			CHECK(run_res[i].status == want[i]);
			if (run_res[i].status != want[i])
				fprintf(stderr, "c%zu: %s (%s)\n", i + 1,
					st_judge_check_status_name(run_res[i].status),
					run_res[i].note ? run_res[i].note : "");
		}
		CHECK(run_res[0].err && !strcmp(run_res[0].err, "err\n"));
		CHECK(run_res[0].out && !strcmp(run_res[0].out, "x\n") && run_res[1].exit == 3);
		CHECK(run_res[2].note && !strcmp(run_res[2].note, "timed out after 300ms"));
		CHECK(run_res[3].note && !strcmp(run_res[3].note, "stdout differs"));
	}
	runs_free();
	/* total budget: the sleeper is stopped by it and nothing after runs.
	 * The guest backend pays a conn/exec round trip per check-shell, so
	 * two fast checks need a wider bound than a native fork+exec; 3 s
	 * still lands mid-`sleep 5`, keeping the stopped/not-run split. */
	int64_t budget = st_sandbox_is_guest(sb) ? 3LL * 1000000000 : 1000000000LL;
	const char *bs = st_sandbox_is_guest(sb) ? "3s" : "1s";
	run_checks(l, sb, checks, 4, 60LL * 1000000000, budget);
	CHECK(run_res && run_n == 4);
	if (run_res && run_n == 4) {
		CHECK(run_res[0].status == ST_CHECK_PASS && run_res[1].status == ST_CHECK_PASS);
		for (size_t i = 2; i < 4; i++)
			CHECK(run_res[i].status == ST_CHECK_NOT_RUN && run_res[i].note &&
			      strstr(run_res[i].note, "budget"));
		char want[128];
		snprintf(want, sizeof want, "stopped: the %s budget for all checks was used up", bs);
		CHECK(!strcmp(run_res[2].note ? run_res[2].note : "", want));
		snprintf(want, sizeof want, "the %s budget for all checks was used up", bs);
		CHECK(!strcmp(run_res[3].note ? run_res[3].note : "", want));
	}
	runs_free();
	/* no checks: nothing is built, the callback still comes */
	run_checks(l, sb, NULL, 0, 1000000000LL, 1000000000LL);
	CHECK(run_res && run_n == 0);
	runs_free();
	st_change *ch;
	size_t nch;
	CHECK(st_sandbox_diff(sb, &ch, &nch) == 0 && nch == 0); /* only read */
	st_changes_free(ch, nch);
	st_sandbox_free(sb);
	int64_t until = st_mono_ns() + 3000000000LL;
	st_loop_timer(l, 0, drain_check, &until);
	st_loop_run(l);
	st_loop_free(l);
}

int main(int argc, char **argv)
{
	char root[] = "/tmp/sting-test-agent-XXXXXX";
	if (!mkdtemp(root))
		return 1;
	snprintf(project, sizeof project, "%s/proj", root);
	char home[600];
	snprintf(home, sizeof home, "%s/home", root);
	mkdir(home, 0700);
	/* The Darwin sandbox backend is the VZ guest: give the isolated HOME
	 * the real user's deployment (~/.local/share/sting) when one exists. */
	const char *realhome = getenv("HOME");
	if (!realhome || !*realhome)
		realhome = getpwuid(getuid())->pw_dir;
	if (realhome && *realhome) {
		char src[1100], dst[1100], mid[1100];
		snprintf(src, sizeof src, "%s/.local/share/sting", realhome);
		snprintf(mid, sizeof mid, "%s/.local/share", home);
		snprintf(dst, sizeof dst, "%s/sting", mid);
		char cmd[2400];
		snprintf(cmd, sizeof cmd, "mkdir -p '%s' && ln -s '%s' '%s' 2>/dev/null", mid, src, dst);
		if (access(src, F_OK) == 0)
			system(cmd);
	}
	setenv("HOME", home, 1);
	unsetenv("STING_AUTH_GATEWAY_URL"); unsetenv("STING_AUTH_GATEWAY_TOKEN");
	unsetenv("STING_AUTH_SESSION_ID");
	server_start();
	if (argc == 2 && !strcmp(argv[1], "--vectors-only")) {
		test_behaviour_vectors();
	} else {
		test_tool_turns();
		test_ignored_cache();
		test_invalid_args();
		test_judge_fail_pass();
		test_five_failures();
		test_config_keys();
		test_unsupported();
		test_behaviour_vectors();
		test_nudges();
		test_cancel();
		test_timeout_and_cap();
		test_no_sandbox();
		test_private_auth_capabilities();
		test_upstream_attempts();
		test_no_net();
		test_requirements();
		test_evidence_bounded();
		test_run_checks();
		test_spec_checks();
		test_pre_tree();
	}
	script_reset();
	char cmd[700];
	snprintf(cmd, sizeof cmd, "rm -rf %s", root);
	if (system(cmd) != 0)
		failures++;
	if (failures) {
		fprintf(stderr, "test_agent: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_agent: ok");
	return 0;
}
