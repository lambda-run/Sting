/* agent.h - the agent actor (spec/protocol.md section 8). Implemented in
 * src/agent.c; mirrors the Go package agent.
 *
 * An agent owns a RAM sandbox (sandbox.h) over its project directory, an
 * agent shell inside it (shell.h, pipe mode), a conversation and a model
 * (llm.h). It handles:
 *   agent.ask       start a task (rejected while one runs)
 *   sandbox.diff    -> sandbox.changes
 *   sandbox.apply   -> sandbox.applied
 *   control         cancel (current operation) / stop (the actor)
 * and publishes llm.delta, llm.tool, tool.result, llm.done, op.state,
 * agent.state, judge.verdict, sandbox.*, error and `tokens` (burn rate,
 * sent from "tokens", once a second while model calls run plus a final
 * sample when the last one ends).
 *
 * Tools: bash, read, write, edit, done - validated against their JSON
 * Schemas before anything runs. `done` never ends the task by itself: the
 * judge (judge.h) decides, after a separate verifier call has written
 * specification checks that run against the result in a throwaway sandbox;
 * a failed verdict (with the failing checks) goes back to the model as the
 * tool result; judge.max_failures failed verdicts (spec/config.md) end the
 * task in state failed.
 */
#ifndef STING_AGENT_H
#define STING_AGENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sting/actor.h"
#include "sting/config.h"
#include "sting/judge.h"
#include "sting/loop.h"
#include "sting/sandbox.h"
#include "sting/shell.h"
#include "sting/types.h"

#define ST_AGENT_OUTPUT_CAP (64 << 10) /* per tool result: head and tail kept */

/* The agent's tunables come from the configuration: model (default),
 * agent.max_tokens, agent.bash_timeout, judge.* and sandbox.*. A command's
 * flags are applied to a copy of the configuration (spec/config.md layer
 * 6) before it is passed here; everything is copied at spawn. */
typedef struct st_rt st_rt;

typedef struct {
	const char *name;       /* actor name (default "agent") */
	const char *model;      /* provider/<id>, literal model ID; NULL = conf->model */
	const char *dir;        /* project directory (default: cwd) */
	const st_config *conf;  /* NULL = st_config_current(); must outlive the agent */
	/* The session's sandbox runtime (rt.h): the agent takes its sandbox
	 * from it and registers it for /commit. NULL = a runtime of the
	 * agent's own, started when the first task needs the sandbox. */
	st_rt *rt;
} st_agent_config;

/* How an agent shell starts in sb (Go agent.ShellOptions): pipe shell in
 * the project, no user rc, the harness's API keys removed, and in env mode
 * the env's /bin/bash with the environment of spec/env.md 8.2 (*env: NULL
 * or an array to free with st_rt_strv_free after st_shell_start). */
void st_agent_shell_opts(st_sandbox *sb, st_shell_opts *o, char ***env);

/* Spawn the agent actor. The sandbox and shell are created on the first
 * agent.ask (failures are reported as error + agent.state{failed}). */
st_actor *st_agent_spawn(st_system *sys, const st_agent_config *cfg);

/* The tool definitions offered to agent models (static storage). */
const st_tool_spec *st_agent_tools(size_t *n);
/* Check a call's arguments against its tool schema: 0, or -1 with every
 * violation (joined by "; ") in st_err. */
int st_agent_validate(const char *tool, const char *args, size_t n);

/* ---- specification checks (Go agent/checks.go) ---- */

/* Runner bounds: each run of a check gets ST_AGENT_CHECK_TIMEOUT_NS and
 * keeps at most ST_AGENT_CHECK_OUTPUT_CAP bytes of stdout (head and tail)
 * and ST_AGENT_CHECK_STDERR_CAP of stderr; all runs on one tree share
 * ST_AGENT_CHECKS_BUDGET_NS (the pre-change and post-change trees each
 * have their own budget and run concurrently). */
#define ST_AGENT_CHECK_TIMEOUT_NS (20LL * 1000000000)
#define ST_AGENT_CHECKS_BUDGET_NS (120LL * 1000000000)
#define ST_AGENT_CHECK_OUTPUT_CAP (4 << 10)
#define ST_AGENT_CHECK_STDERR_CAP (1 << 10)

typedef struct st_check_run st_check_run;
/* runs[0..n): one run per check, in order; owned by the callee (free
 * each with st_check_outcome_free, then the array). */
typedef void (*st_check_run_cb)(void *ud, st_check_outcome *runs, size_t n);
/* Turns a fresh throwaway into the tree to test: root is an O_PATH fd of
 * the project inside it, view the host path of the same directory. 0, or
 * -1 with st_err. */
/* st_root confines file tools to the project: a host directory descriptor
 * for a host sandbox, or a guest st_sandbox whose workspace ops run over the
 * v2 wire for the Darwin guest backend. */
typedef struct st_root {
	struct st_sandbox *gsb; /* guest backend: path ops run via execs; NULL = host fd */
	int fd;                 /* host: a confined directory descriptor (-1 = none) */
} st_root;
typedef int (*st_check_tree_fn)(void *ud, st_root root, const char *view);
/* Makes a fresh throwaway over the project (the judge's sandboxes of
 * spec/env.md 8.7); NULL with st_err. */
typedef st_sandbox *(*st_check_sandbox_fn)(void *ud);

/* Run checks[0..n) (copied) on one tree of dir: each in a fresh
 * non-interactive pipe shell (no user rc, harness API keys removed,
 * PYTHONDONTWRITEBYTECODE=1) started in dir inside a throwaway sandbox
 * without network over dir, made by make (NULL: st_sandbox_new over dir)
 * and prepared by tree (NULL: dir as it is). A check that changes project
 * files is invalid and the throwaway is rebuilt. timeout_ns bounds one
 * run, budget_ns all of them. cb runs exactly once unless cancelled,
 * never from inside this call. */
st_check_run *st_agent_run_checks(st_loop *loop, const char *dir, const st_check *checks, size_t n,
				  st_check_sandbox_fn make, void *make_ud, st_check_tree_fn tree,
				  void *tree_ud, int64_t timeout_ns, int64_t budget_ns, st_check_run_cb cb,
				  void *ud);
/* Stop a run: processes and the throwaway go; cb is not called. */
void st_check_run_cancel(st_check_run *r);

#endif
