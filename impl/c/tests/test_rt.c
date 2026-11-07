/* test_rt.c - the session runtime (spec/env.md section 8; Go
 * sandbox/rt/rt_test.go): the warm pool (handoff of a parked sandbox with
 * its running shell, refill, another key never served, judge sandboxes
 * never taken), /commit (layer entries, ref, generation reason, parent,
 * the agent keeps its env, new sandboxes get the new one), /env, the
 * judge's result tree, following the ref, and the time to take a parked
 * sandbox. Host mode by default; STING_TEST_SANDBOX_ROOT=env runs on a
 * test env (tests/rttest.h). Never touches the real stores. */
#include "sting/agent.h"
#include "sting/base.h"
#include "sting/config.h"
#include "sting/http.h"
#include "sting/loop.h"
#include "sting/rt.h"
#include "sting/sandbox.h"
#include "sting/shell.h"
#include "sting/store.h"

#include <glob.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "rttest.h"

static int failures;
#define CHECK(c)                                                                          \
	do {                                                                              \
		if (!(c)) {                                                               \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                                       \
		}                                                                         \
	} while (0)

static char tmp[] = "/tmp/sting-rt-test-XXXXXX";
static st_loop *L;
static bool env_mode;
static int seq;

static void sh(const char *fmt, ...) ST_PRINTF(1, 2);
static void sh(const char *fmt, ...)
{
	char cmd[4096];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(cmd, sizeof cmd, fmt, ap);
	va_end(ap);
	if (system(cmd) != 0) {
		fprintf(stderr, "setup failed: %s\n", cmd);
		exit(1);
	}
}

static bool match(const char *re, const char *s)
{
	regex_t rx;
	if (regcomp(&rx, re, REG_EXTENDED | REG_NOSUB) != 0)
		return false;
	bool ok = regexec(&rx, s, 0, NULL, 0) == 0;
	regfree(&rx);
	return ok;
}

/* ---- running the loop until something holds ---- */

static void stop_loop(st_loop *l, void *ud)
{
	(void)ud;
	st_loop_stop(l);
}

struct waiter {
	bool (*cond)(void *ud);
	void *ud;
	int64_t deadline;
	bool ok;
};

static void tick(st_loop *l, void *ud)
{
	struct waiter *w = ud;
	if (w->cond(w->ud)) {
		w->ok = true;
		st_loop_stop(l);
		return;
	}
	if (st_mono_ns() > w->deadline) {
		st_loop_stop(l);
		return;
	}
	st_loop_timer(l, 2000000, tick, w);
}

static bool wait_for(bool (*cond)(void *), void *ud, int64_t ms)
{
	struct waiter w = {cond, ud, st_mono_ns() + ms * 1000000, false};
	if (cond(ud))
		return true;
	st_loop_timer(L, 0, tick, &w);
	st_loop_run(L);
	return w.ok;
}

struct parked_want {
	st_rt *r;
	int n;
};

static bool parked_is(void *ud)
{
	struct parked_want *p = ud;
	return st_rt_parked(p->r) == p->n;
}

static void wait_parked(st_rt *r, int n)
{
	struct parked_want p = {r, n};
	if (!wait_for(parked_is, &p, 20000)) {
		fprintf(stderr, "parked %d, want %d\n", st_rt_parked(r), n);
		failures++;
	}
}

/* ---- shells ---- */

struct cap {
	st_buf out;
	bool done, exited;
};

static void cap_out(void *ud, const char *p, size_t n)
{
	st_buf_put(&((struct cap *)ud)->out, p, n);
}

static void cap_done(void *ud, const st_shell_state *st)
{
	((struct cap *)ud)->done = true;
}

static void cap_exit(void *ud, int status)
{
	((struct cap *)ud)->exited = true;
}

static bool cap_finished(void *ud)
{
	struct cap *c = ud;
	return c->done || c->exited;
}

/* Runs cmd in sh (startup done) and returns its output (malloc'd). */
static char *run(st_shell *s, const char *cmd)
{
	struct cap c = {0};
	st_shell_set_callbacks(s, &c, cap_out, cap_done, cap_exit);
	if (st_shell_run(s, cmd) < 0) {
		fprintf(stderr, "run %s: %s\n", cmd, st_errmsg());
		failures++;
	} else if (!wait_for(cap_finished, &c, 20000)) {
		fprintf(stderr, "run %s: timed out\n", cmd);
		failures++;
	}
	st_shell_set_callbacks(s, NULL, NULL, NULL, NULL);
	char *out = st_xstrndup(c.out.p ? c.out.p : "", c.out.n);
	st_buf_free(&c.out);
	return out;
}

/* A new agent shell in sb, startup done. */
static st_shell *start_shell(st_sandbox *sb)
{
	st_shell_opts o;
	char **env;
	st_agent_shell_opts(sb, &o, &env);
	struct cap c = {0};
	o.ud = &c;
	o.on_done = cap_done;
	o.on_exit = cap_exit;
	st_shell *s = st_shell_start(L, &o);
	st_rt_strv_free(env);
	if (!s) {
		fprintf(stderr, "shell: %s\n", st_errmsg());
		failures++;
		return NULL;
	}
	if (!wait_for(cap_finished, &c, 20000) || c.exited) {
		fprintf(stderr, "shell did not start\n");
		failures++;
	}
	st_shell_set_callbacks(s, NULL, NULL, NULL, NULL);
	return s;
}

/* ---- the runtime ---- */

struct ready {
	bool done;
	int kind;
};

static void on_ready(void *ud, int kind, const char *msg)
{
	struct ready *r = ud;
	r->done = true;
	r->kind = kind;
	if (kind)
		fprintf(stderr, "runtime: %s\n", msg);
}

static bool ready_done(void *ud)
{
	return ((struct ready *)ud)->done;
}

static void warn_line(void *ud, const char *line)
{
	(void)ud;
	(void)line; /* the cgroup warning without a user manager */
}

static st_rt *start(const st_config *conf, const char *dir)
{
	st_rt_opts o = {.project = dir, .shell = st_agent_shell_opts, .warn = warn_line};
	st_rt *r = st_rt_new(L, conf, &o);
	st_rt_begin(r);
	struct ready rd = {0};
	st_rt_when_ready(r, on_ready, &rd);
	if (!wait_for(ready_done, &rd, 120000) || rd.kind) {
		fprintf(stderr, "runtime did not start\n");
		exit(1);
	}
	return r;
}

struct areq {
	st_sandbox *sb;
	st_shell *sh;
	int kind;
	char *msg;
	bool done;
	int64_t t1;
	st_rt *r;
	int live;
	int parked;
};

struct live_want {
	st_rt *r;
	int n;
};

static bool live_is(void *ud)
{
	struct live_want *w = ud;
	return st_rt_live(w->r) == w->n;
}

static void wait_live(st_rt *r, int n)
{
	struct live_want w = {r, n};
	CHECK(wait_for(live_is, &w, 20000));
}

static void on_agent(void *ud, st_sandbox *sb, st_shell *s, int kind, const char *msg)
{
	struct areq *q = ud;
	q->t1 = st_mono_ns();
	q->sb = sb;
	q->sh = s;
	q->kind = kind;
	q->msg = msg ? st_xstrndup(msg, strlen(msg)) : NULL;
	if (q->r) {
		q->live = st_rt_live(q->r);
		q->parked = st_rt_parked(q->r);
	}
	q->done = true;
}

static bool areq_done(void *ud)
{
	return ((struct areq *)ud)->done;
}

/* The agent's sandbox (and shell: the parked one or a new one); *us the
 * time from the request to its answer. */
static st_sandbox *agent(st_rt *r, const char *dir, const st_sandbox_opts *o, st_shell **s, bool *parked,
			 int64_t *us)
{
	struct areq q = {0};
	int64_t t0 = st_mono_ns();
	st_rt_agent(r, dir, o, on_agent, &q);
	if (!wait_for(areq_done, &q, 60000) || !q.sb) {
		fprintf(stderr, "agent sandbox: %s\n", q.msg ? q.msg : "timed out");
		free(q.msg);
		exit(1);
	}
	if (us)
		*us = (q.t1 - t0) / 1000;
	if (parked)
		*parked = q.sh != NULL;
	*s = q.sh ? q.sh : start_shell(q.sb);
	return q.sb;
}

static st_config *new_conf(char old[65])
{
	st_config *c = st_config_defaults();
	c->sandbox.root = env_mode ? "env" : "host";
	if (env_mode) {
		char cache[600];
		snprintf(cache, sizeof cache, "%s/cache%d", tmp, ++seq);
		sh("mkdir -p %s", cache);
		char id[65];
		int rc = rttest_env(c, cache, id);
		if (rc) {
			fprintf(stderr, "no test env\n");
			exit(1);
		}
		if (old)
			memcpy(old, id, 65);
	}
	return c;
}

static char *project(void)
{
	char *d = st_xmalloc(600);
	snprintf(d, 600, "%s/proj%d", tmp, ++seq);
	sh("mkdir -p %s && printf 'project\\n' > %s/f.txt", d, d);
	char *abs = realpath(d, NULL);
	free(d);
	return abs;
}

static st_store *store(void)
{
	st_store_opts so = {.store = "disk", .keep = 5, .index_ttl = 3600};
	st_store *st = st_store_open(&so, stderr);
	if (!st) {
		fprintf(stderr, "store: %s\n", st_errmsg());
		exit(1);
	}
	return st;
}

static void close_agent(st_sandbox *sb, st_shell *s)
{
	if (s)
		st_shell_free(s);
	st_sandbox_free(sb);
}


struct burst_req {
	struct areq a;
	int64_t t0, ready_ns;
	bool ready, exited;
};

struct burst {
	struct burst_req *q;
	int n;
};

static void burst_shell_done(void *ud, const st_shell_state *st)
{
	struct burst_req *q = ud;
	q->ready_ns = st_mono_ns();
	q->ready = true;
}

static void burst_shell_exit(void *ud, int status)
{
	struct burst_req *q = ud;
	q->exited = q->ready = true;
	q->ready_ns = st_mono_ns();
}

/* Use the same public acquisition and shell-start APIs as an agent.
 * Cold starts run concurrently, not sequentially after the burst. */
static void on_burst_agent(void *ud, st_sandbox *sb, st_shell *s, int kind, const char *msg)
{
	struct burst_req *q = ud;
	on_agent(&q->a, sb, s, kind, msg);
	if (!sb || s) {
		q->ready = true;
		q->ready_ns = q->a.t1;
		return;
	}
	st_shell_opts o;
	char **env;
	st_agent_shell_opts(sb, &o, &env);
	o.ud = q;
	o.on_output = NULL;
	o.on_done = burst_shell_done;
	o.on_exit = burst_shell_exit;
	q->a.sh = st_shell_start(L, &o);
	st_rt_strv_free(env);
	if (!q->a.sh) {
		q->a.kind = ST_RT_SANDBOX;
		q->a.msg = st_xstrndup(st_errmsg(), strlen(st_errmsg()));
		q->ready = true;
		q->ready_ns = st_mono_ns();
	}
}

static bool burst_done(void *ud)
{
	struct burst *b = ud;
	for (int i = 0; i < b->n; i++)
		if (!b->q[i].a.done || !b->q[i].ready)
			return false;
	return true;
}

static void pool_bursts(st_rt *r, const char *dir, const st_sandbox_opts *o)
{
	for (int n = 1; n <= 8; n *= 2) {
		wait_parked(r, 2);
		struct burst_req q[8] = {0};
		struct burst b = {q, n};
		for (int i = 0; i < n; i++) {
			q[i].t0 = st_mono_ns();
			st_rt_agent(r, dir, o, on_burst_agent, &q[i]);
		}
		if (!wait_for(burst_done, &b, 60000)) {
			fprintf(stderr, "burst of %d timed out\n", n);
			exit(1);
		}
		for (int i = 0; i < n; i++) {
			CHECK(!q[i].a.kind && q[i].a.sb && q[i].a.sh && !q[i].exited);
			if (q[i].a.sh) {
				CHECK(!st_shell_busy(q[i].a.sh));
				st_shell_set_callbacks(q[i].a.sh, NULL, NULL, NULL, NULL);
				char *out = run(q[i].a.sh, "cat f.txt");
				CHECK(!strcmp(out, "project\n"));
				free(out);
			}
			printf("test_rt_burst,%s,%d,%d,%lld,%lld\n", env_mode ? "env" : "host",
			       n, i, (long long)((q[i].a.t1 - q[i].t0) / 1000),
			       (long long)((q[i].ready_ns - q[i].t0) / 1000));
			close_agent(q[i].a.sb, q[i].a.sh);
			free(q[i].a.msg);
		}
		wait_parked(r, 2);
		wait_live(r, 2);
	}
}

struct cancel_take {
	struct areq *take;
	st_rt_req *cancel;
};

static void on_cancel_take(void *ud, st_sandbox *sb, st_shell *s, int kind, const char *msg)
{
	struct cancel_take *c = ud;
	on_agent(c->take, sb, s, kind, msg);
	st_rt_cancel(c->cancel);
}

/* Cancellation suppresses the callback, preserves parked shells, and
 * reclaims queued or already-running cold work before the next result. */
static void pool_cancel(st_rt *r, const char *dir, const st_sandbox_opts *o)
{
	wait_parked(r, 2);
	struct areq cancelled[8] = {0}, cold = {0}, good = {0}, bad = {0};
	st_sandbox_opts other = *o;
	other.no_net = !other.no_net;
	int64_t t0 = st_mono_ns();
	for (int i = 0; i < 8; i++) {
		st_rt_req *q = st_rt_agent(r, dir, &other, on_agent, &cancelled[i]);
		st_rt_cancel(q);
	}
	/* Its prep precedes the parked take, so the take callback cancels
	 * either queued or already-dequeued J_NEW work, before delivery. */
	st_rt_req *cq = st_rt_agent(r, dir, &other, on_agent, &cold);
	struct cancel_take take = {&good, cq};
	st_rt_agent(r, dir, o, on_cancel_take, &take);
	char file[700];
	snprintf(file, sizeof file, "%s/f.txt", dir);
	st_rt_agent(r, file, o, on_agent, &bad);
	CHECK(wait_for(areq_done, &good, 60000));
	printf("test_rt_transition,%s,cancel_survivor,%lld\n", env_mode ? "env" : "host",
	       (long long)((good.t1 - t0) / 1000));
	CHECK(wait_for(areq_done, &bad, 60000));
	CHECK(good.kind == ST_RT_OK && good.sb && good.sh && !st_shell_busy(good.sh));
	CHECK(bad.kind == ST_RT_SANDBOX && !bad.sb && !bad.sh && bad.msg &&
	      strstr(bad.msg, "is not a directory"));
	wait_parked(r, 2);
	wait_live(r, 3);
	for (int i = 0; i < 8; i++) {
		CHECK(!cancelled[i].done);
		close_agent(cancelled[i].sb, cancelled[i].sh);
		free(cancelled[i].msg);
	}
	close_agent(good.sb, good.sh);
	CHECK(!cold.done);
	close_agent(cold.sb, cold.sh);
	free(cold.msg);
	close_agent(bad.sb, bad.sh);
	free(good.msg);
	free(bad.msg);
	wait_live(r, 2);
}
/* The pool parks sandbox.pool sandboxes with their shell running; taking
 * one hands over the running shell and the pool refills (8.4). */
static void test_pool(void)
{
	st_config *conf = new_conf(NULL);
	conf->sandbox.pool = 2;
	conf->sandbox.size = "64M";
	conf->sandbox.size_bytes = 64 << 20;
	conf->sandbox.size_percent = 0;
	char *dir = project();
	st_rt *r = start(conf, dir);
	wait_parked(r, 2);
	st_sandbox_opts o = {.size_bytes = 64 << 20, .no_net = !conf->sandbox.network};
	st_shell *s;
	bool parked;
	struct areq take = {.r = r};
	int64_t began = st_mono_ns();
	st_rt_agent(r, dir, &o, on_agent, &take);
	if (!wait_for(areq_done, &take, 60000) || !take.sb) {
		fprintf(stderr, "pool take: %s\n", take.msg ? take.msg : "timed out");
		free(take.msg);
		exit(1);
	}
	st_sandbox *sb = take.sb;
	s = take.sh;
	parked = s != NULL;
	int64_t took = (take.t1 - began) / 1000;
	free(take.msg);
	CHECK(parked && s && !st_shell_busy(s));
	/* Assert at delivery, before asynchronous refill can finish while the
	 * 2-ms wait_for timer is pending. Keep the exact one-item take invariant. */
	CHECK(take.parked == 1);
	char *out = run(s, "cat f.txt; echo x > g.txt");
	CHECK(!strcmp(out, "project\n"));
	free(out);
	st_change *ch;
	size_t n;
	CHECK(st_sandbox_diff(sb, &ch, &n) == 0 && n == 1 && !strcmp(ch[0].path.p, "g.txt"));
	st_changes_free(ch, n);
	wait_parked(r, 2);
	/* Another key is never served from the pool. */
	st_sandbox_opts other = o;
	other.no_net = !other.no_net;
	st_shell *s2;
	st_sandbox *sb2 = agent(r, dir, &other, &s2, &parked, NULL);
	CHECK(!parked);
	close_agent(sb2, s2);
	CHECK(st_rt_parked(r) == 2);
	/* The judge's sandboxes never take a parked one (8.7). */
	int kind;
	st_sandbox *jb = st_rt_judge(r, dir, sb, false, &kind);
	CHECK(jb != NULL && kind == ST_RT_OK);
	CHECK(st_rt_parked(r) == 2);
	st_sandbox_free(jb);
	st_sandbox *cold = st_rt_sandbox(r, dir, &o, &kind);
	CHECK(cold != NULL && st_rt_parked(r) == 2);
	st_sandbox_free(cold);
	close_agent(sb, s);

	/* Benchmark: taking a parked sandbox (request to answer, on the loop). */
	int64_t v[7];
	for (int i = 0; i < 7; i++) {
		wait_parked(r, 2);
		st_sandbox *b = agent(r, dir, &o, &s, &parked, &v[i]);
		CHECK(parked);
		close_agent(b, s);
	}
	for (int i = 1; i < 7; i++)
		for (int j = i; j > 0 && v[j - 1] > v[j]; j--) {
			int64_t x = v[j];
			v[j] = v[j - 1];
			v[j - 1] = x;
		}
	printf("test_rt: taking a parked sandbox (%s mode): first %lld us, median of 7 %lld us\n",
	       env_mode ? "env" : "host", (long long)took, (long long)v[3]);
	pool_bursts(r, dir, &o);
	pool_cancel(r, dir, &o);
	st_rt_free(r);
	free(dir);
	st_config_free(conf);
}

struct commit_res {
	char *notice, *err;
	bool done;
};

static void on_commit(void *ud, const char *notice, const char *err)
{
	struct commit_res *c = ud;
	c->notice = notice ? st_xstrndup(notice, strlen(notice)) : NULL;
	c->err = err ? st_xstrndup(err, strlen(err)) : NULL;
	c->done = true;
}

static bool commit_done(void *ud)
{
	return ((struct commit_res *)ud)->done;
}

/* /commit: the agent's root changes become a new env, the ref moves, new
 * sandboxes run on it, the agent keeps its old env (section 9). */
static void test_commit(void)
{
	char old[65] = "";
	st_config *conf = new_conf(old);
	conf->sandbox.pool = 1;
	char *dir = project();
	st_rt *r = start(conf, dir);
	st_sandbox_opts o = {.size_bytes = 64 << 20, .no_net = !conf->sandbox.network};
	st_shell *s;
	st_sandbox *sb = agent(r, dir, &o, &s, NULL, NULL);
	st_rt_register(r, "a1", sb);
	CHECK(st_rt_lookup(r, "a1") == sb && st_rt_lookup(r, "a2") == NULL);
	if (!env_mode) {
		char *notice = NULL;
		CHECK(st_rt_commit_sync(r, sb, "a1", NULL, &notice) < 0);
		CHECK(!strcmp(st_errmsg(), "/commit: a1 does not run in an environment (sandbox.root = \"host\")"));
		st_rt_unregister(r, "a1", sb);
		close_agent(sb, s);
		st_rt_free(r);
		free(dir);
		st_config_free(conf);
		return;
	}
	free(run(s, "umask 022; mkdir -p /opt/tool && echo hi > /opt/tool/run && chmod 755 /opt/tool/run && "
		    "rm /etc/env-marker && echo p > proj.txt && echo t > /tmp/t"));
	struct commit_res cr = {0};
	st_rt_commit(r, sb, "a1", NULL, on_commit, &cr);
	CHECK(wait_for(commit_done, &cr, 60000));
	if (cr.err)
		fprintf(stderr, "commit: %s\n", cr.err);
	CHECK(cr.notice && match("^committed a1 as default [0-9a-f]{64}$", cr.notice));
	char id[65] = "";
	if (cr.notice && strlen(cr.notice) > 64)
		snprintf(id, sizeof id, "%s", cr.notice + strlen(cr.notice) - 64);
	free(cr.notice);
	free(cr.err);
	st_store *st = store();
	char ref[65] = "";
	CHECK(st_store_ref(st, "default", ref) == 1 && !strcmp(ref, id));
	st_env *e = st_store_env(st, id);
	CHECK(e && e->parent && !strcmp(e->parent, old));
	st_generation *gs = NULL;
	size_t ng = 0;
	CHECK(st_store_generations(st, "default", &gs, &ng) == 0 && ng == 2 && gs[1].n == 2 &&
	      !strcmp(gs[1].env_id, id) && !strcmp(gs[1].reason, "commit a1"));
	free(gs);
	st_manifest *layer = e ? st_store_manifest(st, e->layer) : NULL;
	st_buf paths = {0};
	for (size_t i = 0; layer && i < layer->n_ent; i++)
		st_buf_printf(&paths, "%s%c %s", i ? "," : "", layer->ent[i].type, layer->ent[i].path);
	CHECK(paths.p && !strcmp(paths.p, "d etc,w etc/env-marker,d opt,d opt/tool,f opt/tool/run"));
	if (paths.p && strcmp(paths.p, "d etc,w etc/env-marker,d opt,d opt/tool,f opt/tool/run"))
		fprintf(stderr, "layer entries %s\n", paths.p);
	const char *kind = NULL;
	size_t nk = 0;
	const char *const *kv = layer ? st_manifest_get(layer, "kind", &nk) : NULL;
	kind = kv && nk == 1 ? kv[0] : NULL;
	CHECK(kind && !strcmp(kind, "commit"));
	st_buf_free(&paths);
	st_manifest_free(layer);
	st_env_free(e);
	st_store_close(st);
	/* The committing agent keeps its env; a new sandbox gets the new one. */
	char *out = run(s, "cat /etc/env-marker 2>&1 | head -c 4");
	CHECK(!strcmp(out, "cat:"));
	free(out);
	CHECK(strcmp(st_sandbox_env_id(sb), old) == 0);
	st_shell *s2;
	st_sandbox *sb2 = agent(r, dir, &o, &s2, NULL, NULL);
	CHECK(!strcmp(st_sandbox_env_id(sb2), id));
	out = run(s2, "cat /opt/tool/run; test -e /etc/env-marker && echo MARKER; test -e /tmp/t && echo TMP; "
		      "cat proj.txt 2>&1 | head -c 4");
	CHECK(!strcmp(out, "hi\ncat:"));
	free(out);
	/* The pool follows the ref. */
	wait_parked(r, 1);
	char *notice = NULL;
	CHECK(st_rt_commit_sync(r, sb, "a1", "bad/name", &notice) < 0);
	CHECK(!strcmp(st_errmsg(), "\"bad/name\" is not a valid environment name"));
	close_agent(sb2, s2);
	st_rt_unregister(r, "a1", sb);
	CHECK(st_rt_lookup(r, "a1") == NULL);
	close_agent(sb, s);
	st_rt_free(r);
	free(dir);
	st_config_free(conf);
}

/* /env (section 9). */
static void test_status(void)
{
	st_buf b = {0};
	st_rt_status(NULL, &b);
	CHECK(!strcmp(b.p, "env: none (sandbox.enabled = false)\npool: off\n"));
	st_buf_free(&b);
	st_config *conf = new_conf(NULL);
	conf->sandbox.pool = 2;
	conf->sandbox.size = "64M";
	conf->sandbox.size_bytes = 64 << 20;
	conf->sandbox.size_percent = 0;
	char *dir = project();
	/* before the runtime starts */
	st_rt_opts ro = {.project = dir, .shell = st_agent_shell_opts};
	st_rt *r0 = st_rt_new(L, conf, &ro);
	st_rt_status(r0, &b);
	if (env_mode) {
		st_buf want = {0};
		st_buf_printf(&want, "env: default - (not built)\npool: 0 of 2 parked for %s\nmemory: no cgroup limits (no template)\n",
			      dir);
		CHECK(!strcmp(b.p, want.p));
		st_buf_free(&want);
	} else {
		CHECK(!strcmp(b.p, "env: none (sandbox.root = \"host\")\npool: starting\n"));
	}
	st_buf_free(&b);
	st_rt_free(r0);
	st_rt *r = start(conf, dir);
	wait_parked(r, 2);
	st_rt_status(r, &b);
	char pool[700];
	snprintf(pool, sizeof pool, "pool: 2 of 2 parked for %s", dir);
	const char *mem = "^memory: ([0-9]+\\.[0-9] [KMGT]iB|[0-9]+ B) of [0-9]+\\.[0-9] [KMGT]iB in 2 sandboxes$|"
			  "^memory: no cgroup limits \\(.+\\)$";
	char *lines[8] = {0};
	int nl = 0;
	for (char *p = b.p, *e; p && *p && nl < 8; p = e + 1) {
		e = strchr(p, '\n');
		if (!e)
			break;
		*e = '\0';
		lines[nl++] = p;
	}
	if (!env_mode) {
		CHECK(nl == 3 && !strcmp(lines[0], "env: none (sandbox.root = \"host\")") && !strcmp(lines[1], pool) &&
		      match(mem, lines[2]));
	} else {
		st_store *st = store();
		char id[65] = "", l0[100];
		st_store_ref(st, "default", id);
		st_store_close(st);
		snprintf(l0, sizeof l0, "env: default %.12s (disk)", id);
		CHECK(nl == 4 && !strcmp(lines[0], l0) && !strcmp(lines[1], pool) &&
		      match("^store: disk [0-9]+\\.[0-9] [KMGT]iB$", lines[2]) && match(mem, lines[3]));
	}
	if (failures)
		for (int i = 0; i < nl; i++)
			fprintf(stderr, "/env: %s\n", lines[i]);
	st_buf_free(&b);
	st_rt_free(r);
	free(dir);
	st_config_free(conf);
}

static int count_tree_roots(char *last, size_t cap)
{
	const char *cache = getenv("XDG_CACHE_HOME");
	char pat[700];
	snprintf(pat, sizeof pat, "%s/sting/store/roots/*-tree-*", cache);
	glob_t g;
	int n = glob(pat, 0, NULL, &g) == 0 ? (int)g.gl_pathc : 0;
	if (n && last)
		snprintf(last, cap, "%s", g.gl_pathv[n - 1]);
	if (n)
		globfree(&g);
	return n;
}

/* The judge's sandboxes (8.7): pre-change on the agent's env tree,
 * post-change on its result tree held by a temp root while the sandbox
 * lives; no network; never from the pool. */
static void test_judge(void)
{
	st_config *conf = new_conf(NULL);
	conf->sandbox.pool = 1;
	char *dir = project();
	st_rt *r = start(conf, dir);
	wait_parked(r, 1);
	st_sandbox_opts o = {.size_bytes = 64 << 20, .no_net = !conf->sandbox.network};
	st_shell *s;
	st_sandbox *sb = agent(r, dir, &o, &s, NULL, NULL);
	wait_parked(r, 1);
	int kind;
	/* No root change: post-change runs on the agent's own tree. */
	st_sandbox *same = st_rt_judge(r, dir, sb, true, &kind);
	CHECK(same && !strcmp(st_sandbox_tree(same), st_sandbox_tree(sb)));
	st_sandbox_free(same);
	free(run(s, "echo tool > /usr/bin/agent-tool; rm /etc/env-marker"));
	for (int post = 0; post < 2; post++) {
		st_sandbox *tb = st_rt_judge(r, dir, sb, post, &kind);
		CHECK(tb != NULL);
		if (!tb) {
			fprintf(stderr, "judge: %s\n", st_errmsg());
			continue;
		}
		CHECK(st_rt_parked(r) == 1);
		st_shell *js = start_shell(tb);
		char *out = run(js, "cat /usr/bin/agent-tool 2>/dev/null; test -e /etc/env-marker && echo marker; "
				    "tail -n +3 /proc/net/dev | cut -d: -f1 | tr -d ' '");
		CHECK(!strcmp(out, post ? "tool\nlo\n" : "marker\nlo\n"));
		if (strcmp(out, post ? "tool\nlo\n" : "marker\nlo\n"))
			fprintf(stderr, "judge view %d: %s\n", post, out);
		free(out);
		if (post) {
			char last[800] = "";
			const char *tree = strrchr(st_sandbox_tree(tb), '/');
			char suffix[100];
			snprintf(suffix, sizeof suffix, "-tree-%s", tree ? tree + 1 : "");
			CHECK(count_tree_roots(last, sizeof last) == 1 && strlen(last) > strlen(suffix) &&
			      !strcmp(last + strlen(last) - strlen(suffix), suffix));
		}
		st_shell_free(js);
		st_sandbox_free(tb);
	}
	CHECK(count_tree_roots(NULL, 0) == 0);
	st_store *st = store();
	char ref[65] = "";
	CHECK(st_store_ref(st, "default", ref) == 1 && !strcmp(ref, st_sandbox_env_id(sb)));
	st_store_close(st);
	close_agent(sb, s);
	st_rt_free(r);
	free(dir);
	st_config_free(conf);
}

/* A directory of the root upper swapped for a symbolic link to the host
 * while the commit walk reads it must not let host files into the commit
 * or the judge's result tree (Go TestEnvRootChangesSymlinkSwap). */
static char swap_host[700];
static int swaps;

static void swap_hook(const char *path, int upper)
{
	if (strcmp(path, "x/f"))
		return;
	swaps++;
	sh("rm -rf /proc/%d/fd/%d/x && ln -s %s /proc/%d/fd/%d/x", (int)getpid(), upper, swap_host, (int)getpid(),
	   upper);
}

static void test_commit_swap(void)
{
	char old[65];
	st_config *conf = new_conf(old);
	conf->sandbox.pool = 0;
	char *dir = project();
	snprintf(swap_host, sizeof swap_host, "%s/host%d", tmp, ++seq);
	sh("mkdir -p %s && printf 'HOST SECRET\\n' > %s/f", swap_host, swap_host);
	st_rt *r = start(conf, dir);
	st_sandbox_opts o = {.size_bytes = 8 << 20, .no_net = !conf->sandbox.network};
	/* One agent per case: the upper is changed behind its overlay's back. */
	for (int judge = 0; judge < 2; judge++) {
		st_shell *s;
		st_sandbox *sb = agent(r, dir, &o, &s, NULL, NULL);
		free(run(s, "mkdir /x && echo inside > /x/f"));
		st_rt_walk_hook = swap_hook;
		swaps = 0;
		if (judge) {
			int kind;
			st_sandbox *tb = st_rt_judge(r, dir, sb, true, &kind);
			CHECK(tb == NULL);
			st_sandbox_free(tb);
		} else {
			char *notice = NULL;
			CHECK(st_rt_commit_sync(r, sb, "a1", NULL, &notice) < 0);
			free(notice);
		}
		st_rt_walk_hook = NULL;
		CHECK(swaps == 1);
		CHECK(!strcmp(st_errmsg(), "sandbox: commit: openat2 x/f: too many levels of symbolic links"));
		if (strcmp(st_errmsg(), "sandbox: commit: openat2 x/f: too many levels of symbolic links"))
			fprintf(stderr, "swap (%s): %s\n", judge ? "judge" : "commit", st_errmsg());
		close_agent(sb, s);
	}
	/* Nothing from the host was stored, and the ref did not move. */
	st_store *st = store();
	uint8_t sum[32];
	CHECK(st_sha256("HOST SECRET\n", 12, sum) == 0);
	st_tier where;
	CHECK(!st_store_has_object(st, sum, 0644, &where));
	/* in any object, tree or mode */
	char grep[900];
	snprintf(grep, sizeof grep, "grep -rqs 'HOST SECRET' '%s/sting/store' '%s/sting/ram' 2>/dev/null",
		 getenv("XDG_CACHE_HOME"), getenv("XDG_RUNTIME_DIR"));
	CHECK(system(grep) != 0);
	char ref[65] = "";
	CHECK(st_store_ref(st, "default", ref) == 1 && !strcmp(ref, old));
	st_store_close(st);
	st_rt_free(r);
	free(dir);
	st_config_free(conf);
}

/* Ref changes must discard old parked shells before delivering the new
 * agent, preserve existing agents, and fence refill across an A-B-A move. */
static void test_follows_ref(void)
{
	char old[65];
	st_config *conf = new_conf(old);
	conf->sandbox.pool = 2;
	conf->sandbox.size = "64M";
	conf->sandbox.size_bytes = 64 << 20;
	conf->sandbox.size_percent = 0;
	char *dir = project();
	st_rt *r = start(conf, dir);
	wait_parked(r, 2);
	st_sandbox_opts o = {.size_bytes = 64 << 20, .no_net = !conf->sandbox.network};
	int kind;
	st_sandbox *source = st_rt_sandbox(r, dir, &o, &kind);
	CHECK(source && kind == ST_RT_OK);
	if (!source)
		exit(1);
	st_shell *ss = start_shell(source);
	free(run(ss, "printf 'child tree\\n' > /etc/env-marker"));
	char *notice = NULL, child[65] = "";
	CHECK(st_rt_commit_sync(r, source, "other", "other", &notice) == 0);
	if (!notice || strlen(notice) < 64)
		exit(1);
	snprintf(child, sizeof child, "%s", notice + strlen(notice) - 64);
	free(notice);
	char *out = run(ss, "cat /etc/env-marker");
	CHECK(!strcmp(out, "child tree\n"));
	free(out);
	wait_parked(r, 2);
	wait_live(r, 3);

	st_store *st = store();
	int gen;
	bool changed;
	CHECK(st_store_update_ref(st, "default", child, "commit other", &gen, &changed) == 0);
	CHECK(gen == 2 && changed);
	st_store_close(st);
	/* No /env call ahead of this acquisition: the agent request itself
	 * must invalidate the two old parked shells. */
	struct areq first = {.r = r};
	int64_t t0 = st_mono_ns();
	st_rt_agent(r, dir, &o, on_agent, &first);
	CHECK(wait_for(areq_done, &first, 60000));
	printf("test_rt_transition,env,ref_child,%lld\n", (long long)((first.t1 - t0) / 1000));
	CHECK(first.sb && first.kind == ST_RT_OK && first.live <= 3);
	if (!first.sb)
		exit(1);
	CHECK(!strcmp(st_sandbox_env_id(first.sb), child));
	first.sh = first.sh ? first.sh : start_shell(first.sb);
	out = run(first.sh, "cat /etc/env-marker; readlink /proc/$$/exe");
	CHECK(!strcmp(out, "child tree\n/bin/bash\n") || !strncmp(out, "child tree\n/usr/bin/bash", 24));
	free(out);
	wait_parked(r, 2);
	wait_live(r, 4);
	CHECK(!strcmp(st_sandbox_env_id(source), old));

	st = store();
	char rolled[65] = "";
	CHECK(st_store_rollback(st, "default", &gen, rolled) == 0);
	CHECK(gen == 1 && !strcmp(rolled, old));
	st_store_close(st);
	struct areq back = {.r = r};
	t0 = st_mono_ns();
	st_rt_agent(r, dir, &o, on_agent, &back);
	CHECK(wait_for(areq_done, &back, 60000));
	printf("test_rt_transition,env,ref_rollback,%lld\n", (long long)((back.t1 - t0) / 1000));
	CHECK(back.sb && back.kind == ST_RT_OK && back.live <= 4);
	if (!back.sb)
		exit(1);
	CHECK(!strcmp(st_sandbox_env_id(back.sb), old));
	back.sh = back.sh ? back.sh : start_shell(back.sb);
	out = run(back.sh, "cat /etc/env-marker");
	CHECK(!strcmp(out, "from the env tree\n"));
	free(out);
	out = run(first.sh, "cat /etc/env-marker");
	CHECK(!strcmp(out, "child tree\n"));
	free(out);

	/* Move again while the old-key refill can still be in flight.
	 * Cancellation must not publish a shell or keep stale sandboxes. */
	struct areq cancelled = {0};
	st_rt_req *q = st_rt_agent(r, dir, &o, on_agent, &cancelled);
	st_rt_cancel(q);
	st = store();
	CHECK(st_store_update_ref(st, "default", child, "commit other", &gen, &changed) == 0);
	CHECK(gen == 3 && changed);
	st_store_close(st);
	st_buf b = {0};
	st_rt_status(r, &b);
	char want[100];
	snprintf(want, sizeof want, "env: default %.12s ", child);
	CHECK(!strncmp(b.p, want, strlen(want)));
	st_buf_free(&b);
	st_shell *last_sh;
	int64_t us;
	st_sandbox *last = agent(r, dir, &o, &last_sh, NULL, &us);
	printf("test_rt_transition,env,ref_cancel,%lld\n", (long long)us);
	CHECK(!strcmp(st_sandbox_env_id(last), child));
	out = run(last_sh, "cat /etc/env-marker");
	CHECK(!strcmp(out, "child tree\n"));
	free(out);
	wait_parked(r, 2);
	wait_live(r, 6);
	CHECK(!cancelled.done);
	st = store();
	st_generation *gs = NULL;
	size_t ng = 0;
	CHECK(st_store_generations(st, "default", &gs, &ng) == 0 && ng == 4 && gs[2].n == 1 &&
	      !strcmp(gs[2].reason, "rollback") && gs[3].n == 3 && !strcmp(gs[3].env_id, child));
	free(gs);
	st_store_close(st);
	close_agent(cancelled.sb, cancelled.sh);
	free(cancelled.msg);
	close_agent(last, last_sh);
	close_agent(back.sb, back.sh);
	close_agent(first.sb, first.sh);
	close_agent(source, ss);
	free(back.msg);
	free(first.msg);
	wait_live(r, 2);
	st_rt_free(r);
	free(dir);
	st_config_free(conf);
}

int main(void)
{
	if (!mkdtemp(tmp))
		return 1;
	/* Host-mode templates cover $XDG_RUNTIME_DIR: keep projects out of it. */
	char run_dir[600];
	snprintf(run_dir, sizeof run_dir, "%s/run", tmp);
	sh("mkdir -p %s", run_dir);
	setenv("XDG_RUNTIME_DIR", run_dir, 1);
	setenv("XDG_CACHE_HOME", tmp, 1);
	setenv("HOME", tmp, 1);
	env_mode = !strcmp(rttest_mode(), "env");
	if (st_sandbox_supported() < 0) {
		printf("test_rt: skipped (%s)\n", st_errmsg());
		return 0;
	}
	if (env_mode) {
		st_config *c = st_config_defaults();
		char id[65], cache[600];
		snprintf(cache, sizeof cache, "%s/probe", tmp);
		sh("mkdir -p %s", cache);
		int rc = rttest_env(c, cache, id);
		st_config_free(c);
		if (rc == 1) {
			printf("test_rt: skipped (no static busybox or bash for a test env)\n");
			return 0;
		}
		if (rc < 0)
			return 1;
	}
	L = st_loop_new();
	test_pool();
	test_commit();
	test_status();
	if (env_mode) {
		test_judge();
		test_follows_ref();
		test_commit_swap();
	}
	/* Freed shells are reaped by the loop (SIGHUP, SIGKILL after 2 s). */
	st_loop_timer(L, 2500000000LL, stop_loop, NULL);
	st_loop_run(L);
	st_loop_free(L);
	sh("chmod -R u+rwX %s 2>/dev/null; rm -rf %s", tmp, tmp);
	if (failures) {
		fprintf(stderr, "test_rt: %d failures\n", failures);
		return 1;
	}
	printf("test_rt: ok (%s mode)\n", env_mode ? "env" : "host");
	return 0;
}
