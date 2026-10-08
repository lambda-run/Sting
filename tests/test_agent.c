/* test_agent.c - the agent actor end to end against a fake Anthropic
 * server (STING_ANTHROPIC_BASE_URL): tool turns in a real RAM sandbox,
 * schema validation, the judge gate (fail -> pass, mechanical placeholder
 * scan, five failures), nudges, cancellation, apply, `tokens` events. */
#include "sting/actor.h"
#include "sting/agent.h"
#include "sting/base.h"
#include "sting/json.h"
#include "sting/loop.h"
#include "sting/sandbox.h"
#include "sting/types.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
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

static struct {
	pthread_mutex_t mu;
	int fd, port;
	char *responses[MAX_SCRIPT]; /* SSE bodies; "HANG" keeps the stream open */
	size_t n_responses, next;
	st_buf requests[MAX_SCRIPT];
	size_t n_requests;
} srv = {.mu = PTHREAD_MUTEX_INITIALIZER};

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
	size_t idx = srv.next++;
	if (srv.n_requests < MAX_SCRIPT) {
		st_buf *b = &srv.requests[srv.n_requests++];
		st_buf_put(b, req.p + head, req.n - head);
	}
	const char *body = idx < srv.n_responses ? srv.responses[idx] : NULL;
	pthread_mutex_unlock(&srv.mu);
	st_buf_free(&req);
	if (!body) {
		const char *e = "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
		ssize_t w = write(c, e, strlen(e));
		(void)w;
		close(c);
		return;
	}
	const char *h = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n";
	ssize_t w = write(c, h, strlen(h));
	if (!strcmp(body, "HANG")) {
		/* stream started, nothing more: wait for the client to go away */
		while (read(c, buf, sizeof buf) > 0) {
		}
	} else {
		w = write(c, body, strlen(body));
	}
	(void)w;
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
	srv.fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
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
	char url[64];
	snprintf(url, sizeof url, "http://127.0.0.1:%d", srv.port);
	setenv("STING_ANTHROPIC_BASE_URL", url, 1);
	setenv("STING_ANTHROPIC_API_KEY", "test-key", 1);
}

static void script_reset(void)
{
	pthread_mutex_lock(&srv.mu);
	for (size_t i = 0; i < srv.n_responses; i++)
		free(srv.responses[i]);
	for (size_t i = 0; i < srv.n_requests; i++)
		st_buf_free(&srv.requests[i]);
	srv.n_responses = srv.next = srv.n_requests = 0;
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

static void turn_end(turn *t, const char *stop)
{
	st_buf d = {0};
	st_buf_printf(&d, "{\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"%s\"},\"usage\":{\"output_tokens\":50}}", stop);
	ev(t, "message_delta", d.p);
	ev(t, "message_stop", "{\"type\":\"message_stop\"}");
	st_buf_free(&d);
	pthread_mutex_lock(&srv.mu);
	srv.responses[srv.n_responses++] = t->b.p;
	pthread_mutex_unlock(&srv.mu);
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
	if ((waitid(P_ALL, 0, &si, WEXITED | WNOHANG | WNOWAIT) < 0 && errno == ECHILD) ||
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
	cfg.no_judge = true;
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
	cfg.no_sandbox = true;
	cfg.no_judge = true;
	harness h;
	run_task(&h, &cfg, "edit");
	run_loop(&h);
	CHECK(!strcmp(h.final, "done"));
	CHECK(logged(&h, "\"entries\":[{\"path\":\"README\",\"op\":\"modify\",\"size\":4},{\"path\":\"n.txt\",\"op\":\"add\",\"size\":4}]"));
	CHECK(logged(&h, "\"evidence\":\"2 added lines scanned: no placeholder markers\""));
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

/* ---- no_net: the agent's bash cannot reach a TCP listener on the host's
 * loopback (the fake model server itself), the default agent can; the
 * model is told; no_net without the sandbox is refused ---- */
static bool net_probe(bool no_net)
{
	make_project();
	script_reset();
	char args[256];
	snprintf(args, sizeof args,
		 "{\"cmd\":\"(exec 3<>/dev/tcp/127.0.0.1/%d) 2>/dev/null && echo NET_OK\"}", srv.port);
	script_tool("bash", args);
	script_tool("done", "{\"summary\":\"s\",\"evidence\":\"e\"}");
	st_agent_config cfg = base_cfg;
	cfg.dir = project;
	cfg.no_judge = true;
	cfg.no_net = no_net;
	harness h;
	run_task(&h, &cfg, "probe the network");
	run_loop(&h);
	CHECK(!strcmp(h.final, "done"));
	bool told = strstr(request(0), "You have NO network") != NULL;
	CHECK(told == no_net);
	bool ok = strstr(h.log.p ? h.log.p : "", "NET_OK\\n") != NULL;
	harness_free(&h);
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
	cfg.no_net = true;
	cfg.no_sandbox = true;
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
	cfg.no_judge = true;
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

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "__sandbox-init"))
		return st_sandbox_init_main(argc - 1, argv + 1);
	char root[] = "/tmp/sting-test-agent-XXXXXX";
	if (!mkdtemp(root))
		return 1;
	snprintf(project, sizeof project, "%s/proj", root);
	char home[600];
	snprintf(home, sizeof home, "%s/home", root);
	mkdir(home, 0700);
	setenv("HOME", home, 1);
	server_start();
	test_tool_turns();
	test_invalid_args();
	test_judge_fail_pass();
	test_five_failures();
	test_nudges();
	test_cancel();
	test_timeout_and_cap();
	test_no_sandbox();
	test_no_net();
	test_requirements();
	test_evidence_bounded();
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
