/* test_actor.c - spec/protocol.md section 2 semantics on the C runtime. */
#include "sting/actor.h"
#include "sting/base.h"
#include "sting/loop.h"
#include "sting/types.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c)                                                                  \
	do {                                                                      \
		if (!(c)) {                                                       \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                               \
		}                                                                 \
	} while (0)

static st_address A(const char *name, uint64_t inc)
{
	return (st_address){{(char *)name, strlen(name)}, inc};
}

static st_str S(const char *s)
{
	return (st_str){(char *)s, strlen(s)};
}

static st_envelope *run_env(const char *from, const char *to, uint64_t inc, const char *cmd)
{
	st_shell_run_body b = {S(cmd)};
	return st_envelope_new(A(from, 0), A(to, inc), NULL, ST_KIND_SHELL_RUN, &b);
}

static st_envelope *pty_env(const char *from, const char *to, const char *data)
{
	st_pty_output b = {{(uint8_t *)data, strlen(data)}};
	return st_envelope_new(A(from, 0), A(to, 0), NULL, ST_KIND_PTY_OUTPUT, &b);
}

static st_envelope *delta_env(const char *from, const char *to, const char *ch, const char *text)
{
	st_delta b = {S(ch), S(text)};
	return st_envelope_new(A(from, 0), A(to, 0), NULL, ST_KIND_DELTA, &b);
}

static st_envelope *ctl_env(const char *from, const char *to, const char *action, const char *target)
{
	st_control b = {S(action), S(target)};
	return st_envelope_new(A(from, 0), A(to, 0), NULL, ST_KIND_CONTROL, &b);
}

/* A recording actor: appends a short description of each envelope. */
struct rec {
	st_buf log;
	int count;
	int stops;
	int fail_on; /* fail when receiving shell.run "boom" */
	int stop_self;
	st_loop *loop;
	int stop_loop_at;
};

static void rec_recv(st_actor *self, const st_envelope *env)
{
	struct rec *r = st_actor_state(self);
	r->count++;
	switch (env->kind) {
	case ST_KIND_SHELL_RUN:
		st_buf_printf(&r->log, "run:%.*s;", (int)env->body.shell_run.cmd.n, env->body.shell_run.cmd.p);
		if (r->fail_on && !strcmp(env->body.shell_run.cmd.p, "boom"))
			st_actor_fail(self, "boom");
		if (r->stop_self && !strcmp(env->body.shell_run.cmd.p, "stop"))
			st_actor_stop(self);
		break;
	case ST_KIND_PTY_OUTPUT:
		st_buf_printf(&r->log, "pty:%.*s:%.*s;", (int)env->from.actor.n, env->from.actor.p,
			      (int)env->body.pty_output.data.n, (const char *)env->body.pty_output.data.p);
		break;
	case ST_KIND_DELTA:
		st_buf_printf(&r->log, "delta:%.*s:%.*s;", (int)env->body.delta.channel.n,
			      env->body.delta.channel.p, (int)env->body.delta.text.n, env->body.delta.text.p);
		break;
	case ST_KIND_TOKEN_RATE:
		st_buf_printf(&r->log, "tokens:%lld;", (long long)env->body.token_rate.total_out);
		break;
	case ST_KIND_CONTROL:
		st_buf_printf(&r->log, "ctl:%.*s:%.*s;", (int)env->body.control.action.n,
			      env->body.control.action.p, (int)env->body.control.target.n,
			      env->body.control.target.p);
		break;
	case ST_KIND_ERROR:
		st_buf_printf(&r->log, "err:%.*s:cause=%d;", (int)env->body.error.code.n, env->body.error.code.p,
			      env->cause.n > 0);
		break;
	default:
		st_buf_printf(&r->log, "%s;", st_kind_names[env->kind]);
	}
	if (r->stop_loop_at && r->count == r->stop_loop_at)
		st_loop_stop(r->loop);
}

static void rec_stop(st_actor *self)
{
	struct rec *r = st_actor_state(self);
	r->stops++;
}

static void stop_soon(st_loop *l, void *ud)
{
	st_loop_stop(l);
}

/* Run the loop until idle (a 20 ms timer stops it). */
static void drain(st_loop *l)
{
	st_loop_timer(l, 20 * 1000000, stop_soon, NULL);
	st_loop_run(l);
}

static void test_bounds_and_coalesce(void)
{
	st_loop *l = st_loop_new();
	st_system *s = st_system_new(l);
	struct rec r = {0};
	st_actor_opts o = {.mailbox_count = 3};
	st_actor *a = st_actor_spawn(s, "rx", rec_recv, rec_stop, &r, &o);
	CHECK(a != NULL);
	CHECK(st_actor_spawn(s, "rx", rec_recv, rec_stop, &r, &o) == NULL); /* duplicate */
	CHECK(st_send(s, run_env("u", "rx", 0, "one")) == 0);
	CHECK(st_send(s, pty_env("p", "rx", "ab")) == 0);
	CHECK(st_send(s, pty_env("q", "rx", "zz")) == 0);
	/* Full by count: a command fails immediately, never blocks. */
	CHECK(st_send(s, run_env("u", "rx", 0, "two")) == -1);
	CHECK(strncmp(st_errmsg(), "full", 4) == 0);
	/* A chunk from p merges into p's last queued envelope, past q's. */
	CHECK(st_send(s, pty_env("p", "rx", "cd")) == 0);
	/* A delta cannot merge into p's pty.out. */
	CHECK(st_send(s, delta_env("p", "rx", "text", "x")) == -1);
	drain(l);
	CHECK(!strcmp(r.log.p, "run:one;pty:p:abcd;pty:q:zz;"));
	st_system_free(s);
	CHECK(r.stops == 1);
	st_buf_free(&r.log);
	st_loop_free(l);
}

static void test_delta_and_tokens(void)
{
	st_loop *l = st_loop_new();
	st_system *s = st_system_new(l);
	struct rec r = {0};
	st_actor_opts o = {.mailbox_count = 2};
	st_actor_spawn(s, "rx", rec_recv, NULL, &r, &o);
	CHECK(st_send(s, delta_env("m", "rx", "text", "he")) == 0);
	st_token_rate t1 = {.total_out = 1};
	CHECK(st_send(s, st_envelope_new(A("m", 0), A("rx", 0), NULL, ST_KIND_TOKEN_RATE, &t1)) == 0);
	st_token_rate t2 = {.total_out = 2};
	CHECK(st_send(s, st_envelope_new(A("m", 0), A("rx", 0), NULL, ST_KIND_TOKEN_RATE, &t2)) == 0);
	/* m's last queued is tokens: a delta from m can't merge now. */
	CHECK(st_send(s, delta_env("m", "rx", "text", "llo")) == -1);
	drain(l);
	CHECK(!strcmp(r.log.p, "delta:text:he;tokens:2;"));
	/* Delta chain: channel must match; merged text is complete and ordered. */
	st_buf_reset(&r.log);
	CHECK(st_send(s, delta_env("m", "rx", "thinking", "a")) == 0);
	CHECK(st_send(s, delta_env("m", "rx", "text", "h")) == 0);
	for (int i = 0; i < 1000; i++)
		CHECK(st_send(s, delta_env("m", "rx", "text", "x")) == 0);
	CHECK(st_send(s, delta_env("m", "rx", "thinking", "b")) == -1);
	drain(l);
	CHECK(r.log.n == strlen("delta:thinking:a;delta:text:h;") + 1000);
	st_system_free(s);
	st_buf_free(&r.log);
	st_loop_free(l);
}

static void test_byte_bound(void)
{
	st_loop *l = st_loop_new();
	st_system *s = st_system_new(l);
	struct rec r = {0};
	st_actor_opts o = {.mailbox_bytes = 700};
	st_actor_spawn(s, "rx", rec_recv, NULL, &r, &o);
	char big[400];
	memset(big, 'a', sizeof big - 1);
	big[sizeof big - 1] = '\0';
	CHECK(st_send(s, run_env("u", "rx", 0, big)) == 0);
	CHECK(st_send(s, run_env("u", "rx", 0, big)) == -1); /* bytes, not count */
	CHECK(st_send(s, run_env("u", "rx", 0, "small")) == 0);
	drain(l);
	CHECK(r.count == 2);
	st_system_free(s);
	st_buf_free(&r.log);
	st_loop_free(l);
}

static void test_control_lane(void)
{
	st_loop *l = st_loop_new();
	st_system *s = st_system_new(l);
	struct rec r = {0};
	st_actor_opts o = {.mailbox_count = 1};
	st_actor_spawn(s, "rx", rec_recv, NULL, &r, &o);
	CHECK(st_send(s, run_env("u", "rx", 0, "busy")) == 0);
	CHECK(st_send(s, run_env("u", "rx", 0, "more")) == -1); /* mailbox full */
	/* Control always gets through, ahead of the mailbox. */
	CHECK(st_send(s, ctl_env("u", "rx", "cancel", "op1")) == 0);
	CHECK(st_send(s, ctl_env("u", "rx", "stop", "")) == 0);
	CHECK(st_send(s, ctl_env("u", "rx", "cancel", "op1")) == 0); /* replaces in place */
	drain(l);
	CHECK(!strcmp(r.log.p, "ctl:cancel:op1;ctl:stop:;run:busy;"));
	/* Full lane (32): evicts the oldest entry with the same action. */
	st_buf_reset(&r.log);
	CHECK(st_send(s, ctl_env("u", "rx", "pause", "")) == 0);
	char t[8];
	for (int i = 0; i < 31; i++) {
		snprintf(t, sizeof t, "t%d", i);
		CHECK(st_send(s, ctl_env("u", "rx", "cancel", t)) == 0);
	}
	CHECK(st_send(s, ctl_env("u", "rx", "cancel", "new")) == 0);
	drain(l);
	CHECK(r.count == 3 + 32);
	CHECK(!strncmp(r.log.p, "ctl:pause:;ctl:cancel:t1;", 25));
	CHECK(strstr(r.log.p, "ctl:cancel:t0;") == NULL);
	CHECK(r.log.n > 18 && !strcmp(r.log.p + r.log.n - 15, "ctl:cancel:new;"));
	st_system_free(s);
	st_buf_free(&r.log);
	st_loop_free(l);
}

/* Subscriber recording kinds. */
struct subrec {
	st_buf log;
	int n, overflows;
	st_system *sys;
	uint64_t id;
	int unsub_after;
};

static void sub_fn(void *ud, const st_envelope *env)
{
	struct subrec *b = ud;
	b->n++;
	if (env->kind == ST_KIND_AGENT_STATE)
		st_buf_printf(&b->log, "state:%.*s;", (int)env->body.agent_state.state.n,
			      env->body.agent_state.state.p);
	else if (env->kind == ST_KIND_ERROR)
		st_buf_printf(&b->log, "err:%.*s;", (int)env->body.error.code.n, env->body.error.code.p);
	else
		st_buf_printf(&b->log, "%s;", st_kind_names[env->kind]);
	if (b->unsub_after && b->n == b->unsub_after)
		st_unsubscribe(b->sys, b->id);
}

static void sub_overflow(void *ud)
{
	((struct subrec *)ud)->overflows++;
}

static void test_restart_and_stale(void)
{
	st_loop *l = st_loop_new();
	st_system *s = st_system_new(l);
	struct subrec events = {0};
	st_subscribe(s, 64, sub_fn, sub_overflow, &events);
	struct rec r = {.fail_on = 1}, sender = {0};
	st_actor_opts o = {.restart = 1};
	st_actor *a = st_actor_spawn(s, "rx", rec_recv, rec_stop, &r, &o);
	st_actor_spawn(s, "tx", rec_recv, NULL, &sender, NULL);
	CHECK(st_actor_address(a).inc == 1);
	CHECK(st_send(s, run_env("tx", "rx", 1, "boom")) == 0);
	/* Queued for incarnation 1 behind the crash: rejected at delivery. */
	CHECK(st_send(s, run_env("tx", "rx", 1, "late")) == 0);
	drain(l);
	CHECK(st_actor_address(a).inc == 2);
	CHECK(!strcmp(r.log.p, "run:boom;"));
	CHECK(!strcmp(sender.log.p, "err:stale:cause=1;"));
	/* Sending to the old incarnation fails synchronously, too. */
	CHECK(st_send(s, run_env("tx", "rx", 1, "old")) == -1);
	CHECK(!strncmp(st_errmsg(), "stale", 5));
	CHECK(st_send(s, run_env("tx", "rx", 2, "boom")) == 0);
	CHECK(st_send(s, run_env("tx", "rx", 0, "boom")) == 0);
	drain(l);
	CHECK(st_actor_address(a).inc == 4); /* three restarts used */
	CHECK(st_send(s, run_env("tx", "rx", 0, "boom")) == 0);
	drain(l);
	/* Fourth crash in 10 s: stays failed, agent.state{failed}, stop fn ran. */
	CHECK(r.stops == 1);
	CHECK(st_send(s, run_env("tx", "rx", 0, "x")) == -1);
	CHECK(!strncmp(st_errmsg(), "failed", 6));
	CHECK(strstr(events.log.p, "err:crash;err:crash;err:crash;err:crash;state:failed;") != NULL);
	/* Stale replies to an unknown sender are published instead. */
	st_actor_stop(a);
	CHECK(st_send(s, run_env("tx", "rx", 0, "x")) == -1);
	CHECK(!strncmp(st_errmsg(), "no actor", 8));
	st_system_free(s);
	CHECK(r.stops == 1);
	st_buf_free(&r.log);
	st_buf_free(&sender.log);
	st_buf_free(&events.log);
	st_loop_free(l);
}

static void test_stop_in_handler(void)
{
	st_loop *l = st_loop_new();
	st_system *s = st_system_new(l);
	struct subrec events = {0};
	st_subscribe(s, 64, sub_fn, NULL, &events);
	struct rec r = {.stop_self = 1};
	st_actor_spawn(s, "rx", rec_recv, rec_stop, &r, NULL);
	CHECK(st_send(s, run_env("u", "rx", 0, "stop")) == 0);
	CHECK(st_send(s, run_env("u", "rx", 0, "after")) == 0);
	drain(l);
	CHECK(!strcmp(r.log.p, "run:stop;"));
	CHECK(r.stops == 1);
	CHECK(!strcmp(events.log.p, "err:stopped;")); /* one discarded envelope reported */
	CHECK(st_send(s, run_env("u", "rx", 0, "x")) == -1);
	/* The name is free again. */
	CHECK(st_actor_spawn(s, "rx", rec_recv, NULL, &r, NULL) != NULL);
	st_system_free(s);
	st_buf_free(&r.log);
	st_buf_free(&events.log);
	st_loop_free(l);
}

/* Per-pair FIFO with two senders interleaved through a relay actor. */
struct fifo {
	int next[2];
	int bad;
	int total;
};

static void fifo_recv(st_actor *self, const st_envelope *env)
{
	struct fifo *f = st_actor_state(self);
	int who = env->from.actor.p[0] - 'a';
	int v = atoi(env->body.shell_run.cmd.p);
	if (v != f->next[who])
		f->bad++;
	f->next[who] = v + 1;
	f->total++;
}

static void test_fifo(void)
{
	st_loop *l = st_loop_new();
	st_system *s = st_system_new(l);
	struct fifo f = {0};
	st_actor_spawn(s, "rx", fifo_recv, NULL, &f, NULL);
	char num[16];
	for (int i = 0; i < 1000; i++) {
		snprintf(num, sizeof num, "%d", i);
		CHECK(st_send(s, run_env("a", "rx", 0, num)) == 0);
		CHECK(st_send(s, run_env("b", "rx", 0, num)) == 0);
		if (i % 100 == 99)
			drain(l);
	}
	drain(l);
	CHECK(f.total == 2000 && f.bad == 0);
	st_system_free(s);
	st_loop_free(l);
}

static void test_pubsub(void)
{
	st_loop *l = st_loop_new();
	st_system *s = st_system_new(l);
	struct subrec small = {0}, big = {0}, quitter = {0};
	small.id = st_subscribe(s, 2, sub_fn, sub_overflow, &small);
	big.id = st_subscribe(s, 100, sub_fn, sub_overflow, &big);
	quitter.sys = s;
	quitter.unsub_after = 1;
	quitter.id = st_subscribe(s, 100, sub_fn, sub_overflow, &quitter);
	for (int i = 0; i < 5; i++)
		st_publish(s, run_env("u", "", 0, "x"));
	drain(l);
	CHECK(small.n == 2 && small.overflows == 1); /* one callback per episode */
	CHECK(big.n == 5 && big.overflows == 0);
	CHECK(quitter.n == 1);
	/* Drained: overflow re-arms. */
	for (int i = 0; i < 3; i++)
		st_publish(s, run_env("u", "", 0, "x"));
	CHECK(small.overflows == 2);
	st_unsubscribe(s, small.id);
	drain(l);
	CHECK(small.n == 2);
	CHECK(big.n == 8);
	st_system_free(s);
	st_buf_free(&small.log);
	st_buf_free(&big.log);
	st_buf_free(&quitter.log);
	st_loop_free(l);
}

int main(void)
{
	test_bounds_and_coalesce();
	test_delta_and_tokens();
	test_byte_bound();
	test_control_lane();
	test_restart_and_stale();
	test_stop_in_handler();
	test_fifo();
	test_pubsub();
	if (failures) {
		fprintf(stderr, "test_actor: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_actor: ok");
	return 0;
}
