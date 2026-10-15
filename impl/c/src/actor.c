/* actor.c - actors on the event loop (spec/protocol.md section 2,
 * include/sting/actor.h). Mirrors worktrees/go/actor/actor.go.
 *
 * Every actor has a ring-buffer mailbox bounded by count and encoded bytes
 * and a control lane drained first. Delivery happens from one cancellable
 * zero-delay "pump" timer per system that walks a ready list round-robin,
 * at most PUMP_BATCH envelopes per actor (or subscriber) per pass, so a
 * chatty actor cannot starve the loop. Everything runs on the loop thread.
 */
#include "sting/actor.h"
#include "sting/base.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEFAULT_COUNT 1024
#define DEFAULT_BYTES (1u << 20)
#define CONTROL_CAP 32
#define MAX_RESTARTS 3
#define RESTART_WINDOW_NS (10LL * 1000000000)
#define PUMP_BATCH 64

struct entry {
	st_envelope *env;
	size_t size;
	char *merged; /* coalesced payload (owned) when the body was merged */
	size_t merged_cap;
};

struct st_actor {
	st_system *sys;
	char *name;
	uint64_t inc;
	st_receive_fn fn;
	st_stop_fn stop_fn;
	void *state;
	st_actor_opts opts;

	struct entry *ring; /* mailbox */
	size_t cap, head, n, bytes;
	st_envelope **ctrl; /* control lane, FIFO */
	size_t nctrl, capctrl;

	int64_t restarts[MAX_RESTARTS];
	size_t nrestarts;

	bool busy, stopped, failed, stop_pending, ready;
	st_actor *next;       /* registry */
	st_actor *next_ready; /* ready list */
};

struct pub {
	st_envelope *env;
	size_t refs;
};

struct sub {
	uint64_t id;
	st_sub_fn fn;
	st_overflow_fn overflow;
	void *ud;
	struct pub **q; /* ring of cap */
	size_t cap, head, n;
	bool dead, overflowed, ready, busy;
	struct sub *next, *next_ready;
};

struct st_system {
	st_loop *loop;
	st_actor *actors;
	struct sub *subs;
	uint64_t next_sub;
	st_actor *ready_a, *ready_a_tail;
	struct sub *ready_s, *ready_s_tail;
	uint64_t pump_timer;
	st_buf scratch; /* encode buffer for sizing */
	int publishing; /* depth of st_publish; dead subs are swept at 0 */
	bool freeing;
};

static void pump(st_loop *l, void *ud);

static void schedule(st_system *s)
{
	if (!s->pump_timer && !s->freeing)
		s->pump_timer = st_loop_timer(s->loop, 0, pump, s);
}

static void ready_actor(st_actor *a)
{
	if (a->ready)
		return;
	a->ready = true;
	a->next_ready = NULL;
	st_system *s = a->sys;
	if (s->ready_a_tail)
		s->ready_a_tail->next_ready = a;
	else
		s->ready_a = a;
	s->ready_a_tail = a;
	schedule(s);
}

static void ready_sub(st_system *s, struct sub *b)
{
	if (b->ready)
		return;
	b->ready = true;
	b->next_ready = NULL;
	if (s->ready_s_tail)
		s->ready_s_tail->next_ready = b;
	else
		s->ready_s = b;
	s->ready_s_tail = b;
	schedule(s);
}

st_system *st_system_new(st_loop *loop)
{
	st_system *s = st_xcalloc(1, sizeof *s);
	s->loop = loop;
	return s;
}

st_loop *st_system_loop(st_system *s)
{
	return s->loop;
}

static st_actor *lookup(st_system *s, const char *name, size_t n)
{
	for (st_actor *a = s->actors; a; a = a->next)
		if (strlen(a->name) == n && memcmp(a->name, name, n) == 0)
			return a;
	return NULL;
}

static void unlink_actor(st_system *s, st_actor *a)
{
	for (st_actor **p = &s->actors; *p; p = &(*p)->next) {
		if (*p == a) {
			*p = a->next;
			return;
		}
	}
}

/* ---- envelope helpers ---- */

static size_t encoded_size(st_system *s, const st_envelope *env, int *err)
{
	st_buf_reset(&s->scratch);
	if (st_envelope_encode(env, &s->scratch) < 0) {
		*err = 1;
		return 0;
	}
	size_t n = s->scratch.n;
	/* Keep the scratch buffer from pinning a 4 MiB peak forever. */
	if (s->scratch.cap > 64 * 1024)
		st_buf_free(&s->scratch);
	return n;
}

static st_address addr(const char *name, uint64_t inc)
{
	return (st_address){{(char *)name, name ? strlen(name) : 0}, inc};
}

static st_envelope *error_env(st_address from, st_address to, const st_str *op, const st_str *cause,
			      const char *code, const char *msg)
{
	st_error e = {.code = {(char *)code, strlen(code)}, .message = {(char *)msg, strlen(msg)}};
	char opbuf[ST_ID_LEN * 4 + 1];
	const char *ops = NULL;
	if (op && op->n && op->n < sizeof opbuf) {
		memcpy(opbuf, op->p, op->n);
		opbuf[op->n] = '\0';
		ops = opbuf;
	}
	st_envelope *r = st_envelope_new(from, to, ops, ST_KIND_ERROR, &e);
	if (cause && cause->n)
		r->cause = (st_str){st_arena_strndup(r->arena, cause->p, cause->n), cause->n};
	return r;
}

static void entry_free(struct entry *e)
{
	st_envelope_destroy(e->env);
	free(e->merged);
	*e = (struct entry){0};
}

static size_t drop_queues(st_actor *a)
{
	size_t dropped = a->n;
	while (a->n) {
		entry_free(&a->ring[a->head]);
		a->head = (a->head + 1) % a->cap;
		a->n--;
	}
	a->head = 0;
	a->bytes = 0;
	for (size_t i = 0; i < a->nctrl; i++)
		st_envelope_destroy(a->ctrl[i]);
	a->nctrl = 0;
	return dropped;
}

/* Stale reply (Go replyStale): to the sender actor if it exists, else
 * published. Errors are never answered with errors. */
static void reply_stale(st_system *s, const st_envelope *env, uint64_t cur)
{
	if (env->kind == ST_KIND_ERROR)
		return;
	char msg[256];
	snprintf(msg, sizeof msg, "%s for %.*s incarnation %llu rejected; live incarnation is %llu",
		 st_kind_names[env->kind], (int)env->to.actor.n, env->to.actor.p,
		 (unsigned long long)env->to.inc, (unsigned long long)cur);
	char name[128];
	size_t nn = env->to.actor.n < sizeof name - 1 ? env->to.actor.n : sizeof name - 1;
	memcpy(name, env->to.actor.p, nn);
	name[nn] = '\0';
	st_address to = env->from;
	if (env->from.actor.n) {
		to.inc = 0;
		st_envelope *r = error_env(addr(name, cur), to, &env->op, &env->id, "stale", msg);
		if (st_send(s, r) == 0)
			return;
	}
	st_publish(s, error_env(addr(name, cur), env->from, &env->op, &env->id, "stale", msg));
}

void st_actor_unsupported(st_actor *a, const st_envelope *env)
{
	if (env->kind == ST_KIND_ERROR)
		return;
	char msg[256];
	snprintf(msg, sizeof msg, "%s does not handle %s", a->name, st_kind_names[env->kind]);
	st_address to = env->from;
	if (env->from.actor.n) {
		to.inc = 0;
		st_envelope *r = error_env(addr(a->name, a->inc), to, &env->op, &env->id, "unsupported", msg);
		if (st_send(a->sys, r) == 0)
			return;
	}
	st_publish(a->sys, error_env(addr(a->name, a->inc), env->from, &env->op, &env->id, "unsupported", msg));
}

static void finish_stop(st_actor *a)
{
	st_stop_fn fn = a->stop_fn;
	a->stop_fn = NULL;
	a->stop_pending = false;
	if (fn)
		fn(a);
}

static void actor_free(st_actor *a)
{
	free(a->ring);
	free(a->ctrl);
	free(a->name);
	free(a);
}

/* ---- spawn / stop ---- */

st_actor *st_actor_spawn(st_system *s, const char *name, st_receive_fn fn, st_stop_fn stop,
			 void *state, const st_actor_opts *opts)
{
	if (!name || !*name) {
		st_seterr("actor: empty name");
		return NULL;
	}
	if (lookup(s, name, strlen(name))) {
		st_seterr("actor: name already in use: \"%s\"", name);
		return NULL;
	}
	st_actor *a = st_xcalloc(1, sizeof *a);
	a->sys = s;
	a->name = st_xstrndup(name, strlen(name));
	a->inc = 1;
	a->fn = fn;
	a->stop_fn = stop;
	a->state = state;
	if (opts)
		a->opts = *opts;
	if (!a->opts.mailbox_count)
		a->opts.mailbox_count = DEFAULT_COUNT;
	if (!a->opts.mailbox_bytes)
		a->opts.mailbox_bytes = DEFAULT_BYTES;
	a->next = s->actors;
	s->actors = a;
	return a;
}

void *st_actor_state(st_actor *a)
{
	return a->state;
}

st_address st_actor_address(st_actor *a)
{
	return addr(a->name, a->inc);
}

st_system *st_actor_system(st_actor *a)
{
	return a->sys;
}

void st_actor_stop(st_actor *a)
{
	if (a->stopped)
		return;
	a->stopped = true;
	st_system *s = a->sys;
	unlink_actor(s, a);
	size_t dropped = drop_queues(a);
	if (dropped && !s->freeing) {
		char msg[256];
		snprintf(msg, sizeof msg, "%s stopped with %zu queued envelopes discarded", a->name, dropped);
		st_publish(s, error_env(addr(a->name, a->inc), addr(NULL, 0), NULL, NULL, "stopped", msg));
	}
	if (a->busy) {
		a->stop_pending = true; /* the stop fn runs after the handler returns */
		return;
	}
	finish_stop(a);
	if (!a->ready)
		actor_free(a);
	/* else freed by the pump when it reaches the ready entry */
}

void st_actor_fail(st_actor *a, const char *why)
{
	if (a->stopped || a->failed)
		return;
	st_system *s = a->sys;
	int64_t now = st_mono_ns();
	size_t keep = 0;
	for (size_t i = 0; i < a->nrestarts; i++)
		if (now - a->restarts[i] < RESTART_WINDOW_NS)
			a->restarts[keep++] = a->restarts[i];
	a->nrestarts = keep;
	uint64_t old = a->inc;
	char msg[512];
	if (!a->opts.restart || a->nrestarts >= MAX_RESTARTS) {
		a->failed = true;
		drop_queues(a);
		snprintf(msg, sizeof msg, "%s", why ? why : "failed");
		st_publish(s, error_env(addr(a->name, old), addr(NULL, 0), NULL, NULL, "crash", msg));
		st_agent_state as = {{a->name, strlen(a->name)}, {"failed", 6}, {msg, strlen(msg)}};
		st_publish(s, st_envelope_new(addr(a->name, old), addr(NULL, 0), NULL, ST_KIND_AGENT_STATE, &as));
		if (a->busy)
			a->stop_pending = true;
		else
			finish_stop(a);
		return;
	}
	a->restarts[a->nrestarts++] = now;
	a->inc++;
	snprintf(msg, sizeof msg, "%s; restarted as incarnation %llu", why ? why : "failed",
		 (unsigned long long)a->inc);
	st_publish(s, error_env(addr(a->name, old), addr(NULL, 0), NULL, NULL, "crash", msg));
}

/* ---- send ---- */

static void push_control(st_actor *a, st_envelope *env)
{
	const st_control *c = &env->body.control;
	for (size_t i = 0; i < a->nctrl; i++) {
		const st_control *q = &a->ctrl[i]->body.control;
		if (q->action.n == c->action.n && q->target.n == c->target.n &&
		    !memcmp(q->action.p, c->action.p, c->action.n) &&
		    !memcmp(q->target.p, c->target.p, c->target.n)) {
			st_envelope_destroy(a->ctrl[i]);
			a->ctrl[i] = env; /* same information: replace in place */
			return;
		}
	}
	if (a->nctrl < CONTROL_CAP) {
		if (a->nctrl == a->capctrl) {
			a->capctrl = a->capctrl ? a->capctrl * 2 : 4;
			a->ctrl = st_xrealloc(a->ctrl, a->capctrl * sizeof *a->ctrl);
		}
		a->ctrl[a->nctrl++] = env;
		return;
	}
	/* Full: evict the oldest entry with the same action, else the oldest. */
	size_t victim = 0;
	for (size_t i = 0; i < a->nctrl; i++) {
		const st_control *q = &a->ctrl[i]->body.control;
		if (q->action.n == c->action.n && !memcmp(q->action.p, c->action.p, c->action.n)) {
			victim = i;
			break;
		}
	}
	st_envelope_destroy(a->ctrl[victim]);
	memmove(a->ctrl + victim, a->ctrl + victim + 1, (a->nctrl - victim - 1) * sizeof *a->ctrl);
	a->ctrl[a->nctrl - 1] = env;
}

static bool str_eq(st_str a, st_str b)
{
	return a.n == b.n && (a.n == 0 || !memcmp(a.p, b.p, a.n));
}

static size_t b64len(size_t n)
{
	return (n + 2) / 3 * 4;
}

/* Append data to the entry's merged payload buffer (amortized doubling). */
static char *merge_bytes(struct entry *q, const void *old, size_t oldn, const void *add, size_t addn)
{
	size_t need = oldn + addn + 1;
	if (!q->merged || q->merged_cap < need) {
		size_t cap = q->merged_cap ? q->merged_cap : 256;
		while (cap < need)
			cap *= 2;
		char *m = st_xmalloc(cap);
		memcpy(m, old, oldn);
		free(q->merged);
		q->merged = m;
		q->merged_cap = cap;
	}
	memcpy(q->merged + oldn, add, addn);
	q->merged[oldn + addn] = '\0';
	return q->merged;
}

/* Coalesce a stream chunk into the sender's most recent queued envelope
 * when it is the same stream (kind, op, to; channel for deltas). */
static bool coalesce(st_actor *a, st_envelope *env, size_t size)
{
	if (env->kind != ST_KIND_PTY_OUTPUT && env->kind != ST_KIND_DELTA && env->kind != ST_KIND_TOKEN_RATE)
		return false;
	for (size_t k = a->n; k-- > 0;) {
		struct entry *q = &a->ring[(a->head + k) % a->cap];
		if (!str_eq(q->env->from.actor, env->from.actor))
			continue;
		if (q->env->kind != env->kind || !str_eq(q->env->op, env->op) ||
		    !str_eq(q->env->to.actor, env->to.actor) || q->env->to.inc != env->to.inc)
			return false;
		switch (env->kind) {
		case ST_KIND_TOKEN_RATE:
			a->bytes = a->bytes - q->size + size;
			st_envelope_destroy(q->env);
			q->env = env;
			q->size = size;
			return true;
		case ST_KIND_PTY_OUTPUT: {
			st_bytes *o = &q->env->body.pty_output.data;
			const st_bytes *b = &env->body.pty_output.data;
			size_t grown = q->size - b64len(o->n) + b64len(o->n + b->n);
			if (a->bytes - q->size + grown > a->opts.mailbox_bytes)
				return false;
			o->p = (uint8_t *)merge_bytes(q, o->p, o->n, b->p, b->n);
			o->n += b->n;
			a->bytes = a->bytes - q->size + grown;
			q->size = grown;
			st_envelope_destroy(env);
			return true;
		}
		default: {
			st_delta *o = &q->env->body.delta;
			const st_delta *b = &env->body.delta;
			if (!str_eq(o->channel, b->channel))
				return false;
			size_t grown = q->size + b->text.n;
			if (a->bytes - q->size + grown > a->opts.mailbox_bytes)
				return false;
			o->text.p = merge_bytes(q, o->text.p, o->text.n, b->text.p, b->text.n);
			o->text.n += b->text.n;
			a->bytes = a->bytes - q->size + grown;
			q->size = grown;
			st_envelope_destroy(env);
			return true;
		}
		}
	}
	return false;
}

static int push_mail(st_actor *a, st_envelope *env, size_t size)
{
	if (a->n < a->opts.mailbox_count && a->bytes + size <= a->opts.mailbox_bytes) {
		if (a->n == a->cap) {
			size_t cap = a->cap ? a->cap * 2 : 16;
			struct entry *r = st_xmalloc(cap * sizeof *r);
			for (size_t i = 0; i < a->n; i++)
				r[i] = a->ring[(a->head + i) % a->cap];
			free(a->ring);
			a->ring = r;
			a->cap = cap;
			a->head = 0;
		}
		a->ring[(a->head + a->n) % a->cap] = (struct entry){env, size, NULL, 0};
		a->n++;
		a->bytes += size;
		return 0;
	}
	if (coalesce(a, env, size))
		return 0;
	st_seterr("full: \"%s\" holds %zu envelopes / %zu bytes (limits %zu / %zu)", a->name, a->n, a->bytes,
		  a->opts.mailbox_count, a->opts.mailbox_bytes);
	st_envelope_destroy(env);
	return -1;
}

int st_send(st_system *s, st_envelope *env)
{
	st_actor *a = lookup(s, env->to.actor.p, env->to.actor.n);
	if (!a || a->stopped || s->freeing) {
		st_seterr("no actor: \"%.*s\"", (int)env->to.actor.n, env->to.actor.p);
		st_envelope_destroy(env);
		return -1;
	}
	if (a->failed) {
		st_seterr("failed: \"%s\"", a->name);
		st_envelope_destroy(env);
		return -1;
	}
	if (env->to.inc && env->to.inc != a->inc) {
		uint64_t cur = a->inc;
		char msg[256];
		snprintf(msg, sizeof msg, "stale: \"%s\" incarnation %llu, live %llu", a->name,
			 (unsigned long long)env->to.inc, (unsigned long long)cur);
		reply_stale(s, env, cur);
		st_envelope_destroy(env);
		st_seterr("%s", msg);
		return -1;
	}
	if (env->kind == ST_KIND_CONTROL) {
		push_control(a, env);
		ready_actor(a);
		return 0;
	}
	int err = 0;
	size_t size = encoded_size(s, env, &err);
	if (err) {
		char msg[512];
		snprintf(msg, sizeof msg, "%s", st_errmsg());
		st_envelope_destroy(env);
		st_seterr("encode: %s", msg);
		return -1;
	}
	if (push_mail(a, env, size) < 0)
		return -1;
	ready_actor(a);
	return 0;
}

/* ---- publish / subscribe ---- */

static void pub_unref(struct pub *p)
{
	if (--p->refs == 0) {
		st_envelope_destroy(p->env);
		free(p);
	}
}

static void sub_drop_queue(struct sub *b)
{
	while (b->n) {
		pub_unref(b->q[b->head]);
		b->head = (b->head + 1) % b->cap;
		b->n--;
	}
}

static void sweep_subs(st_system *s)
{
	for (struct sub **p = &s->subs; *p;) {
		struct sub *b = *p;
		if (b->dead && !b->ready && !b->busy) {
			*p = b->next;
			sub_drop_queue(b);
			free(b->q);
			free(b);
			continue;
		}
		p = &b->next;
	}
}

uint64_t st_subscribe(st_system *s, size_t queue, st_sub_fn fn, st_overflow_fn overflow, void *ud)
{
	struct sub *b = st_xcalloc(1, sizeof *b);
	b->id = ++s->next_sub;
	b->fn = fn;
	b->overflow = overflow;
	b->ud = ud;
	b->cap = queue ? queue : 1024;
	b->q = st_xmalloc(b->cap * sizeof *b->q);
	/* Append: subscribers see events in subscription order. */
	struct sub **p = &s->subs;
	while (*p)
		p = &(*p)->next;
	*p = b;
	return b->id;
}

void st_unsubscribe(st_system *s, uint64_t id)
{
	for (struct sub *b = s->subs; b; b = b->next) {
		if (b->id == id && !b->dead) {
			b->dead = true;
			sub_drop_queue(b);
			break;
		}
	}
	if (!s->publishing)
		sweep_subs(s);
}

void st_publish(st_system *s, st_envelope *env)
{
	if (s->freeing) {
		st_envelope_destroy(env);
		return;
	}
	struct pub *p = st_xmalloc(sizeof *p);
	p->env = env;
	p->refs = 1; /* held by this call until every subscriber was offered it */
	s->publishing++;
	for (struct sub *b = s->subs; b; b = b->next) {
		if (b->dead)
			continue;
		if (b->n == b->cap) {
			/* One overflow callback per episode; it re-arms once drained. */
			if (!b->overflowed) {
				b->overflowed = true;
				if (b->overflow)
					b->overflow(b->ud);
			}
			continue;
		}
		p->refs++;
		b->q[(b->head + b->n) % b->cap] = p;
		b->n++;
		ready_sub(s, b);
	}
	s->publishing--;
	pub_unref(p);
	if (!s->publishing)
		sweep_subs(s);
}

/* ---- delivery ---- */

/* Deliver up to PUMP_BATCH envelopes; true when more remain. */
static bool run_actor(st_actor *a)
{
	st_system *s = a->sys;
	for (int done = 0; done < PUMP_BATCH; done++) {
		if (a->stopped || a->failed)
			return false;
		struct entry e = {0};
		if (a->nctrl) {
			e.env = a->ctrl[0];
			memmove(a->ctrl, a->ctrl + 1, (a->nctrl - 1) * sizeof *a->ctrl);
			a->nctrl--;
		} else if (a->n) {
			e = a->ring[a->head];
			a->head = (a->head + 1) % a->cap;
			a->n--;
			a->bytes -= e.size;
		} else {
			return false;
		}
		if (e.env->to.inc && e.env->to.inc != a->inc) {
			reply_stale(s, e.env, a->inc); /* restarted after it was queued */
			entry_free(&e);
			continue;
		}
		a->busy = true;
		a->fn(a, e.env);
		a->busy = false;
		entry_free(&e);
		if (a->stop_pending)
			finish_stop(a);
	}
	return !a->stopped && !a->failed && (a->nctrl || a->n);
}

static bool run_sub(st_system *s, struct sub *b)
{
	for (int done = 0; done < PUMP_BATCH && b->n && !b->dead; done++) {
		struct pub *p = b->q[b->head];
		b->head = (b->head + 1) % b->cap;
		b->n--;
		b->busy = true;
		b->fn(b->ud, p->env);
		b->busy = false;
		pub_unref(p);
	}
	if (!b->n)
		b->overflowed = false;
	return b->n && !b->dead;
}

static void pump(st_loop *l, void *ud)
{
	st_system *s = ud;
	s->pump_timer = 0;
	/* Snapshot both ready lists; entries readied meanwhile go to new lists. */
	st_actor *a = s->ready_a;
	s->ready_a = s->ready_a_tail = NULL;
	struct sub *b = s->ready_s;
	s->ready_s = s->ready_s_tail = NULL;
	while (a) {
		st_actor *next = a->next_ready;
		a->ready = false;
		if (a->stopped) {
			actor_free(a);
		} else if (run_actor(a)) {
			ready_actor(a);
		} else if (a->stopped) {
			actor_free(a);
		}
		a = next;
	}
	s->publishing++;
	while (b) {
		struct sub *next = b->next_ready;
		b->ready = false;
		if (run_sub(s, b))
			ready_sub(s, b);
		b = next;
	}
	s->publishing--;
	sweep_subs(s);
}

void st_system_free(st_system *s)
{
	if (!s)
		return;
	s->freeing = true;
	if (s->pump_timer)
		st_loop_cancel_timer(s->loop, s->pump_timer);
	s->pump_timer = 0;
	while (s->actors)
		st_actor_stop(s->actors);
	/* Stopped actors still on the ready list were not freed by stop. */
	for (st_actor *a = s->ready_a; a;) {
		st_actor *next = a->next_ready;
		actor_free(a);
		a = next;
	}
	for (struct sub *b = s->subs; b;) {
		struct sub *next = b->next;
		sub_drop_queue(b);
		free(b->q);
		free(b);
		b = next;
	}
	st_buf_free(&s->scratch);
	free(s);
}
