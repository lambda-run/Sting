/* session.h - multiplayer sessions on a Unix socket (spec/protocol.md
 * section 3). Implemented in src/session.c; mirrors worktrees/go/session.
 *
 * The server subscribes to the actor bus and broadcasts every event to
 * every member as JSON Lines through a bounded per-member queue; a member
 * whose queue overflows gets error{slow_consumer} and is disconnected.
 * Envelopes a member sends are stamped with its principal and routed to
 * env.to.actor (default "ui"). Everything runs on the event loop.
 */
#ifndef STING_SESSION_H
#define STING_SESSION_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#include "sting/actor.h"
#include "sting/loop.h"
#include "sting/types.h"

#define ST_SESSION_VERSION "1"
#define ST_SESSION_QUEUE 4096           /* per-member envelopes */
#define ST_SESSION_DEFAULT_TARGET "ui"  /* inbound envelopes naming no actor */
#define ST_SESSION_HELLO_NS (10LL * 1000000000)
#define ST_SESSION_SLOW_GRACE_NS (2LL * 1000000000)

/* $XDG_RUNTIME_DIR/sting/<session>.sock, else /tmp/sting-<uid>/<session>.sock
 * (malloc'd). */
char *st_session_socket_path(const char *session);
/* Kernel-authenticated Unix peer: Linux SO_PEERCRED / Darwin audit token. */
int st_peer_cred(int fd, uid_t *uid, pid_t *pid);
#if defined(__linux__)
/* 0 when /proc/<peer>/ns/user equals /proc/self/ns/user; -1 with st_err
 * otherwise, or when either cannot be read (spec section 9 Containment).
 * The server refuses such peers with error{code:"foreign_namespace"}. */
int st_session_same_userns(pid_t peer);
#endif
/* 0 when peer == owner, else -1 with st_err. */
int st_session_authorize(uid_t peer, uid_t owner);
/* "human:<name>" or "agent:<name>", no control characters. */
int st_principal_valid(const char *p, size_t n);

typedef struct st_session st_session;

/* Listen at path (directory created 0700 and checked; a stale socket is
 * replaced, a live one is an error) and serve until st_session_close.
 * local = principal of the terminal in this process (NULL or "" when
 * headless): listed as a member and taken when principals are assigned
 * (a duplicate hello principal gets "#N", reported in welcome.principal).
 * queue = per-member queue length (0 = ST_SESSION_QUEUE). */
st_session *st_session_serve(st_system *sys, const char *path, const char *session, const char *cwd,
			     const char *local, size_t queue);
size_t st_session_member_count(const st_session *s);
/* Disconnect every member, unlink the socket. */
void st_session_close(st_session *s);

/* ---- client ---- */

typedef struct st_client st_client;
/* env == NULL: the connection ended (st_errmsg() says why). The envelope
 * is borrowed for the duration of the call. */
typedef void (*st_client_fn)(void *ud, const st_envelope *env);

/* Connect and run the hello/welcome handshake (blocking, 10 s timeout).
 * *welcome receives the welcome envelope (caller destroys it). The
 * connection then runs on the loop, delivering envelopes to fn. */
st_client *st_client_dial(st_loop *loop, const char *path, const st_hello *hello, st_envelope **welcome,
			  st_client_fn fn, void *ud);
/* Queue env (ownership taken). -1 with st_err when the connection is gone
 * or its outbound buffer exceeds 8 MiB. */
int st_client_send(st_client *c, st_envelope *env);
void st_client_close(st_client *c);

#endif
