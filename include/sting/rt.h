/* rt.h - the sandbox runtime of a session or a one-shot command
 * (spec/env.md section 8; Go sandbox/rt): the env the sandboxes run on
 * (built on demand and loaded from the store), the template they are
 * cloned from, the warm pool of parked agent sandboxes, /commit, the
 * judge's result tree and /env. Implemented in src/rt.c, which also holds
 * `sting sandbox` and `sting env run|shell|commit`.
 *
 * Threads: the runtime belongs to its loop's thread; blocking work (the
 * store, an on-demand build, cloning sandboxes, the commit walk) runs on
 * helper threads and every callback runs on the loop's thread. Without a
 * loop (one-shot commands) st_rt_begin starts the runtime on the calling
 * thread and only the blocking calls may be used.
 *
 * Errors carry a kind: ST_RT_ENV for the env (`error{code:"env"}`,
 * `sting: env: <message>`), ST_RT_SANDBOX for everything else; messages
 * are Go's error texts (sandbox errors start with "sandbox: ").
 */
#ifndef STING_RT_H
#define STING_RT_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "sting/config.h"
#include "sting/loop.h"
#include "sting/sandbox.h"
#include "sting/shell.h"

enum { ST_RT_OK = 0, ST_RT_ENV = 1, ST_RT_SANDBOX = 2 };

typedef struct st_rt st_rt;

/* How an agent shell starts in sb (Go agent.ShellOptions): fills o's
 * spawn, spawn_ud, dir, no_user_rc, bash and env (*env: NULL or an array
 * to free with st_rt_strv_free once the shell started). */
typedef void (*st_rt_shell_fn)(st_sandbox *sb, st_shell_opts *o, char ***env);

typedef struct {
	const char *env;      /* ENV of section 9; NULL/"" = the ref default, built on demand */
	const char *project;  /* the pool key's directory; NULL = no pool */
	FILE *report;         /* section 7 report of an on-demand build; NULL = none */
	/* A once-per-runtime warning line (no newline): store notices and
	 * the cgroup warning. On the loop's thread; NULL = stderr. */
	void (*warn)(void *ud, const char *line);
	void *warn_ud;
	/* Agent shells for parked sandboxes; NULL = no pool. */
	st_rt_shell_fn shell;
} st_rt_opts;

/* conf (and its strings) must outlive the runtime. loop NULL: one-shot. */
st_rt *st_rt_new(st_loop *loop, const st_config *conf, const st_rt_opts *o);
/* Starts the runtime (store, env, template, then the pool) in the
 * background; only the first call counts. Without a loop it runs here. */
void st_rt_begin(st_rt *r);
/* Begins and blocks until started: ST_RT_OK, or the kind with st_err. */
int st_rt_wait(st_rt *r);
/* fn(ud, kind, msg) on the loop once started (msg NULL when OK). */
typedef void (*st_rt_ready_fn)(void *ud, int kind, const char *msg);
void st_rt_when_ready(st_rt *r, st_rt_ready_fn fn, void *ud);
bool st_rt_is_env(const st_rt *r);
/* Destroys the parked sandboxes and ends the template (sandboxes still in
 * use die with it); the store closes after its write-behind. NULL ok. */
void st_rt_free(st_rt *r);

/* ---- sandboxes ---- */

/* The agent's sandbox: a parked one of the same key with its agent shell
 * (startup done: !st_shell_busy) when there is one, else a new one
 * (sh NULL). The pool refills in the background. Exactly one call of cb
 * unless cancelled; on failure sb is NULL and kind/msg say why. */
typedef void (*st_rt_agent_cb)(void *ud, st_sandbox *sb, st_shell *sh, int kind, const char *msg);
typedef struct st_rt_req st_rt_req;
st_rt_req *st_rt_agent(st_rt *r, const char *dir, const st_sandbox_opts *o, st_rt_agent_cb cb, void *ud);
void st_rt_cancel(st_rt_req *q);

/* A cold sandbox without a shell, blocking (one-shot commands, the
 * judge): over dir on the session's env, or on tree/env_id when o->tree
 * is set. NULL with st_err (*kind set). */
st_sandbox *st_rt_sandbox(st_rt *r, const char *dir, const st_sandbox_opts *o, int *kind);

/* Parked sandboxes of the pool's key (for /env and tests). */
int st_rt_parked(st_rt *r);
/* Live sandboxes cloned from the template (parked and judge ones too). */
int st_rt_live(st_rt *r);

/* /commit's registry: name's sandbox. */
void st_rt_register(st_rt *r, const char *name, st_sandbox *sb);
void st_rt_unregister(st_rt *r, const char *name, st_sandbox *sb);
st_sandbox *st_rt_lookup(st_rt *r, const char *name);

/* ---- /commit, the judge, /env ---- */

/* /commit AGENT [NAME] of sb (spec/env.md section 9) in the background:
 * cb(ud, notice, NULL) with "committed <agent> as <ref> <env id>" or
 * cb(ud, NULL, message). name NULL = the session's ref. A commit still
 * running when the runtime is freed finishes without its callback. */
typedef void (*st_rt_commit_cb)(void *ud, const char *notice, const char *err);
void st_rt_commit(st_rt *r, st_sandbox *sb, const char *agent, const char *name, st_rt_commit_cb cb,
		  void *ud);
/* The same, blocking. 0 with *notice (malloc'd), or -1 with st_err. */
int st_rt_commit_sync(st_rt *r, st_sandbox *sb, const char *agent, const char *name, char **notice);

/* A sandbox for the judge's checks over dir (spec/env.md 8.7), blocking:
 * no network, the size sandbox.size, never from the pool. With agent (its
 * sandbox, may be NULL) in env mode a pre-change sandbox runs on the
 * agent's env tree and a post-change one (post) on its result tree, held
 * until the sandbox is freed. NULL with st_err (*kind set). */
st_sandbox *st_rt_judge(st_rt *r, const char *dir, st_sandbox *agent, bool post, int *kind);

/* The /env notice (every line ends in "\n"); r NULL = sandboxes off. */
void st_rt_status(st_rt *r, st_buf *out);

/* sandbox out of memory message for sb (no newline). */
void st_rt_oom_message(st_sandbox *sb, st_buf *out);

/* B of spec/env.md 8.5. 0, or -1 with st_err. */
int st_rt_budget(const st_config *conf, int64_t *out);

void st_rt_strv_free(char **v);

/* Seam, for tests: called by the commit walk (/commit and the judge's
 * result tree) just before it opens the regular file path (relative to
 * the root upper) below upper, the walk's descriptor of the upper. */
extern void (*st_rt_walk_hook)(const char *path, int upper);

/* ---- commands (Go cmd_sandbox.go, cmd_env_sandbox.go) ---- */

int st_env_run(const st_config *conf, const char *env, int argc, char **argv);
int st_env_shell(const st_config *conf, const char *env);
int st_env_commit(const st_config *conf, const char *agent, const char *name);

#endif
