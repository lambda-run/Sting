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
 * judge (judge.h) decides; a failed verdict goes back to the model as the
 * tool result; five failed verdicts end the task in state failed.
 */
#ifndef STING_AGENT_H
#define STING_AGENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sting/actor.h"
#include "sting/types.h"

#define ST_AGENT_OUTPUT_CAP (64 << 10) /* per tool result: head and tail kept */
#define ST_AGENT_MAX_VERDICTS 5        /* failed verdicts before state failed */

typedef struct {
	const char *name;        /* actor name (default "agent") */
	const char *model;       /* "anthropic/<id>" or "openai/<id>" */
	const char *judge_model; /* NULL = model */
	const char *dir;         /* project directory (default: cwd) */
	bool no_judge;           /* done is accepted unjudged (sting ask --no-judge) */
	bool no_sandbox;         /* run on the real filesystem (tests, explicit opt-out) */
	bool no_net;             /* sandbox without network (needs the sandbox) */
	int64_t sandbox_size;    /* 0 = 50% of MemAvailable */
} st_agent_config;

/* Spawn the agent actor. The sandbox and shell are created on the first
 * agent.ask (failures are reported as error + agent.state{failed}). */
st_actor *st_agent_spawn(st_system *sys, const st_agent_config *cfg);

/* The tool definitions offered to agent models (static storage). */
const st_tool_spec *st_agent_tools(size_t *n);
/* Check a call's arguments against its tool schema: 0, or -1 with every
 * violation (joined by "; ") in st_err. */
int st_agent_validate(const char *tool, const char *args, size_t n);

#endif
