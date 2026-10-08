/* actor.h - actors on the event loop (spec/protocol.md section 2).
 * Implemented in src/actor.c.
 *
 * Ownership: st_send/st_publish take ownership of *env (the caller must not
 * touch it afterwards, even on error). A handler borrows the envelope it
 * receives; it is freed after the handler returns. Handlers copy what they
 * keep.
 */
#ifndef STING_ACTOR_H
#define STING_ACTOR_H

#include <stddef.h>
#include <stdint.h>

#include "sting/loop.h"
#include "sting/types.h"

typedef struct st_system st_system;
typedef struct st_actor st_actor;

typedef void (*st_receive_fn)(st_actor *self, const st_envelope *env);
/* Called once when the actor stops (state cleanup). May be NULL. */
typedef void (*st_stop_fn)(st_actor *self);

typedef struct {
	size_t mailbox_count; /* default 1024 */
	size_t mailbox_bytes; /* default 1 MiB, measured as encoded size */
	int restart;          /* restart on st_actor_fail: up to 3 times in 10 s */
} st_actor_opts;

st_system *st_system_new(st_loop *loop);
void st_system_free(st_system *s);
st_loop *st_system_loop(st_system *s);

/* state is passed to the handler via st_actor_state(). */
st_actor *st_actor_spawn(st_system *s, const char *name, st_receive_fn fn, st_stop_fn stop,
			 void *state, const st_actor_opts *opts);
void *st_actor_state(st_actor *a);
st_address st_actor_address(st_actor *a); /* name + current incarnation (borrowed name) */
st_system *st_actor_system(st_actor *a);
/* Report a handler failure: restarts per opts or stops the actor. */
void st_actor_fail(st_actor *a, const char *why);
void st_actor_stop(st_actor *a);
/* Answer env, whose kind the actor does not handle, with error{unsupported}
 * to its sender (spec/protocol.md section 2); errors are never answered. */
void st_actor_unsupported(st_actor *a, const st_envelope *env);

/* Deliver env to env->to.actor. Control kinds use the control lane.
 * Returns 0, or -1 with st_err "full", "stale", "no actor" or "failed"
 * (the recipient used up its restarts, like Go's actor.ErrFailed). */
int st_send(st_system *s, st_envelope *env);
/* Deliver env to every subscriber. Never blocks; a subscriber whose queue
 * is full gets its overflow callback instead. */
void st_publish(st_system *s, st_envelope *env);

typedef void (*st_sub_fn)(void *ud, const st_envelope *env);
typedef void (*st_overflow_fn)(void *ud);
uint64_t st_subscribe(st_system *s, size_t queue, st_sub_fn fn, st_overflow_fn overflow, void *ud);
void st_unsubscribe(st_system *s, uint64_t id);

#endif
