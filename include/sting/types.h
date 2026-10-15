/* types.h - the one file to read when debugging Sting (C mirror).
 *
 * Field-for-field mirror of types/types.go on the go branch. Every message
 * that crosses an actor, process or client boundary is an st_envelope whose
 * body is one of the payload structs below. JSON field names (in comments)
 * and declaration order define the wire format; src/types.c must round-trip
 * spec/vectors/envelopes.jsonl byte for byte (spec/protocol.md section 1).
 *
 * Memory: a decoded envelope owns all of its strings, byte buffers and
 * arrays through env->arena; st_envelope_free() releases everything at once.
 * Envelopes built by hand may point at any memory that outlives the encode
 * call and leave arena NULL.
 */
#ifndef STING_TYPES_H
#define STING_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sting/base.h"

/* String with explicit length; p is NUL-terminated when owned by an arena. */
typedef struct { char *p; size_t n; } st_str;
/* Raw bytes; base64 on the wire. */
typedef struct { uint8_t *p; size_t n; } st_bytes;

#define ST_ID_LEN 24 /* 16 hex of Unix ns + 8 hex random */

typedef struct { st_str actor; /* "actor" */ uint64_t inc; /* "inc", omitempty */ } st_address;

typedef enum {
	ST_KIND_HELLO,       /* "hello" */
	ST_KIND_WELCOME,     /* "welcome" */
	ST_KIND_MEMBER,      /* "member" */
	ST_KIND_SESSION,     /* "session.state" */
	ST_KIND_INPUT,       /* "input" */
	ST_KIND_ROUTE,       /* "route" */
	ST_KIND_SHELL_RUN,   /* "shell.run" */
	ST_KIND_SHELL_START, /* "shell.start" */
	ST_KIND_PTY_INPUT,   /* "pty.in" */
	ST_KIND_PTY_OUTPUT,  /* "pty.out" */
	ST_KIND_RESIZE,      /* "pty.resize" */
	ST_KIND_SHELL_DONE,  /* "shell.done" */
	ST_KIND_ASK,         /* "agent.ask" */
	ST_KIND_SPAWN,       /* "agent.spawn" */
	ST_KIND_AGENT_STATE, /* "agent.state" */
	ST_KIND_DELTA,       /* "llm.delta" */
	ST_KIND_TOOL_CALL,   /* "llm.tool" */
	ST_KIND_TOOL_RESULT, /* "tool.result" */
	ST_KIND_DONE,        /* "llm.done" */
	ST_KIND_OP_STATE,    /* "op.state" */
	ST_KIND_TOKEN_RATE,  /* "tokens" */
	ST_KIND_JUDGE_REQ,   /* "judge.req" */
	ST_KIND_VERDICT,     /* "judge.verdict" */
	ST_KIND_DIFF,        /* "sandbox.diff" */
	ST_KIND_CHANGES,     /* "sandbox.changes" */
	ST_KIND_APPLY,       /* "sandbox.apply" */
	ST_KIND_APPLIED,     /* "sandbox.applied" */
	ST_KIND_HOOK_FIRE,   /* "hook.fire" */
	ST_KIND_HOOK_STACK,  /* "hook.stack" */
	ST_KIND_CONTROL,     /* "control" */
	ST_KIND_ERROR,       /* "error" */
	ST_KIND_NOTICE,      /* "notice" */
	ST_KIND__COUNT
} st_kind;

/* Wire names indexed by st_kind. */
extern const char *const st_kind_names[ST_KIND__COUNT];

/* ---- session / multiplayer ---- */

typedef struct { st_str principal; /* "principal" */ st_str client; /* "client" */ } st_member;

typedef struct {
	st_str principal; /* "principal" */
	st_str client;    /* "client" */
	st_str version;   /* "version" */
	st_str token;     /* "token", omitempty */
} st_hello;

typedef struct {
	st_str session;      /* "session" */
	st_str cwd;          /* "cwd" */
	st_member *members;  /* "members" (null when NULL) */
	size_t n_members;
	st_str principal;    /* "principal": assigned to this connection, unique in the session */
} st_welcome;

typedef struct { st_member member; /* "member" */ bool joined; /* "joined" */ } st_member_event;

/* Session-wide state every terminal renders (status-bar model, indicator
 * classifier environment): sent after welcome, broadcast on change. */
typedef struct {
	st_str model;         /* "model" */
	st_str cwd;           /* "cwd" */
	st_str path;          /* "path" */
	st_str *functions;    /* "functions", omitempty */
	size_t n_functions;
	st_str *aliases;      /* "aliases", omitempty */
	size_t n_aliases;
} st_session_state;

/* ---- input routing ---- */

/* Route values: "shell" "llm" "more" "none" (and "" for Input.force unset). */
typedef struct { st_str text; /* "text" */ st_str force; /* "force", omitempty */ } st_input;

typedef struct {
	st_str text;       /* "text" */
	st_str route;      /* "route" */
	st_str reason;     /* "reason" */
	st_str detail;     /* "detail", omitempty */
	st_str *commands;  /* "commands", omitempty */
	size_t n_commands;
} st_routed;

/* ---- interactive shell ---- */

/* _body suffix: st_shell_run()/st_shell_start() are functions in shell.h. */
typedef struct { st_str cmd; /* "cmd" */ } st_shell_run_body;
typedef struct { st_str cmd; /* "cmd" */ } st_shell_start_body;
typedef struct { st_bytes data; /* "data" */ } st_pty_input;
typedef struct { st_bytes data; /* "data" */ } st_pty_output;
typedef struct { uint16_t rows; /* "rows" */ uint16_t cols; /* "cols" */ } st_resize;
typedef struct { int64_t status; /* "status" */ st_str cwd; /* "cwd" */ } st_shell_done;

/* ---- agents and models ---- */

typedef struct {
	st_str text;  /* "text" */
	st_str agent; /* "agent", omitempty */
	st_str model; /* "model", omitempty */
} st_ask;

typedef struct {
	int64_t count; /* "count" */
	st_str task;   /* "task" */
	st_str model;  /* "model", omitempty */
} st_spawn;

/* AgentStatus: "idle" "thinking" "tool" "judging" "done" "failed" "cancelled" */
typedef struct {
	st_str agent;  /* "agent" */
	st_str state;  /* "state" */
	st_str detail; /* "detail", omitempty */
} st_agent_state;

/* Channel: "text" "thinking" */
typedef struct { st_str channel; /* "channel" */ st_str text; /* "text" */ } st_delta;

typedef struct {
	st_str call_id; /* "call_id" */
	st_str name;    /* "name" */
	st_str args;    /* "args": compact JSON object, embedded raw */
} st_tool_call;

/* ToolStatus: "ok" "error" "denied" "cancelled" */
typedef struct {
	st_str call_id;  /* "call_id" */
	st_str name;     /* "name" */
	st_str status;   /* "status" */
	st_str output;   /* "output" */
	bool truncated;  /* "truncated", omitempty */
} st_tool_result;

typedef struct {
	int64_t input_tokens;       /* "input_tokens" */
	int64_t output_tokens;      /* "output_tokens" */
	int64_t cache_read_tokens;  /* "cache_read_tokens", omitempty */
	int64_t cache_write_tokens; /* "cache_write_tokens", omitempty */
} st_usage;

/* Actual upstream attempt summary reported by the auth engine, not inferred
 * from native retries or token usage. Presence is explicit even for all zeros. */
typedef struct {
	int64_t generation; /* "generation" */
	int64_t transport;  /* "transport" */
	int64_t control;    /* "control" */
	int64_t failed;     /* "failed" */
} st_upstream_attempts;

typedef struct {
	st_str model;   /* "model" */
	st_str stop;    /* "stop" */
	st_usage usage; /* "usage" */
	st_upstream_attempts upstream_attempts; /* "upstream_attempts", optional */
	bool has_upstream_attempts;
} st_done;

/* OpState: "received" "accepted" "running" "completed" "rejected" "cancelled" "unknown" */
typedef struct { st_str state; /* "state" */ st_str detail; /* "detail", omitempty */ } st_op_update;

typedef struct {
	int64_t window_ms;    /* "window_ms" */
	int64_t in_milli_ps;  /* "in_milli_ps" */
	int64_t out_milli_ps; /* "out_milli_ps" */
	int64_t total_in;     /* "total_in" */
	int64_t total_out;    /* "total_out" */
	int64_t active_calls; /* "active_calls" */
} st_token_rate;

/* ---- model conversation (provider-neutral; not envelope bodies) ---- */

/* Role: "user" "assistant". PartType: "text" "thinking" "tool_call" "tool_result". */
typedef struct {
	st_str type;      /* "type" */
	st_str text;      /* "text", omitempty */
	st_str call_id;   /* "call_id", omitempty */
	st_str name;      /* "name", omitempty */
	st_str args;      /* "args", omitempty, raw JSON */
	st_str status;    /* "status", omitempty */
	st_str signature; /* "signature", omitempty */
} st_part;

typedef struct { st_str role; /* "role" */ st_part *parts; /* "parts" */ size_t n_parts; } st_message;

typedef struct {
	st_str name;        /* "name" */
	st_str description; /* "description" */
	st_str schema;      /* "schema", raw JSON Schema object */
} st_tool_spec;

typedef struct {
	st_str model;          /* "model": provider/<id>, both nonempty; <id> is literal (spaces/# included) */
	st_str system;         /* "system" */
	st_message *messages;  /* "messages" */
	size_t n_messages;
	st_tool_spec *tools;   /* "tools", omitempty */
	size_t n_tools;
	st_str force_tool;     /* "force_tool", omitempty */
	bool strict;           /* "strict", omitempty */
	int64_t max_tokens;    /* "max_tokens" */
	bool thinking;         /* "thinking", omitempty */
	bool no_cache;         /* "no_cache", omitempty: no cache markers/keys (one-shot calls like the judge) */
} st_model_request;

/* ---- judge ---- */

typedef struct {
	st_str id;          /* "id" */
	st_str requirement; /* "requirement" */
	st_str evidence;    /* "evidence" */
	bool mandatory;     /* "mandatory" */
} st_criterion;

typedef struct { st_str name; /* "name" */ st_criterion *criteria; /* "criteria" */ size_t n_criteria; } st_rubric;

typedef struct {
	st_rubric rubric; /* "rubric" */
	st_str task;      /* "task" */
	st_str evidence;  /* "evidence" */
} st_judge_request;

/* Tri: "pass" "fail" "unknown" */
typedef struct { st_str id; /* "id" */ st_str result; /* "result" */ st_str evidence; /* "evidence" */ } st_criterion_result;

typedef struct {
	st_str rubric;                  /* "rubric" */
	bool pass;                      /* "pass" */
	st_criterion_result *criteria;  /* "criteria" */
	size_t n_criteria;
	st_str model;                   /* "model", omitempty */
} st_verdict;

/* ---- RAM sandbox ---- */

/* ChangeOp: "add" "modify" "delete" "opaque" */
typedef struct {
	st_str path;   /* "path" */
	st_str op;     /* "op" */
	int64_t size;  /* "size", omitempty */
	bool ignored;  /* "ignored", omitempty: matches the project's ignore rules */
} st_change;

typedef struct { st_str agent; /* "agent" */ } st_diff_request;
typedef struct { st_str agent; /* "agent" */ st_change *entries; /* "entries" */ size_t n_entries; } st_changes;

typedef struct {
	st_str agent;   /* "agent" */
	st_str *paths;  /* "paths", omitempty */
	size_t n_paths;
	st_str dest;    /* "dest", omitempty */
} st_apply;

typedef struct { st_str agent; /* "agent" */ int64_t count; /* "count" */ st_str dest; /* "dest" */ } st_applied;

/* ---- hooks and hotkeys ---- */

typedef struct {
	int64_t slot;   /* "slot" */
	st_str trigger; /* "trigger" */
	st_str action;  /* "action" */
} st_hook_fire;

typedef struct { int64_t slot; /* "slot" */ st_str *actions; /* "actions" */ size_t n_actions; } st_hook_stack;

/* ---- control lane ---- */

/* ControlAction: "cancel" "stop" "pause" "resume" "quit" */
typedef struct { st_str action; /* "action" */ st_str target; /* "target", omitempty */ } st_control;

typedef struct {
	st_str code;     /* "code" */
	st_str message;  /* "message" */
	bool retryable;  /* "retryable", omitempty */
	st_upstream_attempts upstream_attempts; /* "upstream_attempts", optional */
	bool has_upstream_attempts;
} st_error;

/* Informational output of a meta-command (/agents, /model, /hook list);
 * every terminal shows it. */
typedef struct { st_str text; /* "text" */ } st_notice;

/* ---- envelope ---- */

typedef struct st_envelope {
	st_str id;          /* "id" */
	st_str op;          /* "op", omitempty */
	st_str cause;       /* "cause", omitempty */
	st_address from;    /* "from" */
	st_address to;      /* "to" */
	st_str principal;   /* "principal", omitempty */
	int64_t time;       /* "time": Unix nanoseconds */
	st_kind kind;       /* "kind" */
	union {             /* "body" */
		st_hello hello;
		st_welcome welcome;
		st_member_event member;
		st_session_state session;
		st_input input;
		st_routed route;
		st_shell_run_body shell_run;
		st_shell_start_body shell_start;
		st_pty_input pty_input;
		st_pty_output pty_output;
		st_resize resize;
		st_shell_done shell_done;
		st_ask ask;
		st_spawn spawn;
		st_agent_state agent_state;
		st_delta delta;
		st_tool_call tool_call;
		st_tool_result tool_result;
		st_done done;
		st_op_update op_state;
		st_token_rate token_rate;
		st_judge_request judge_req;
		st_verdict verdict;
		st_diff_request diff;
		st_changes changes;
		st_apply apply;
		st_applied applied;
		st_hook_fire hook_fire;
		st_hook_stack hook_stack;
		st_control control;
		st_error error;
		st_notice notice;
	} body;
	st_arena *arena; /* owns decoded memory; NULL for hand-built envelopes */
} st_envelope;

/* Max encoded line, as in Go's types.MaxLine. */
#define ST_MAX_LINE (4u << 20)

/* Implemented in src/types.c. */
void st_new_id(char out[ST_ID_LEN + 1]);
int st_kind_parse(const char *s, size_t n, st_kind *out);
/* Append one JSON line ("\n"-terminated) to out. 0 on success, -1 with st_err set. */
int st_envelope_encode(const st_envelope *env, st_buf *out);
/* Parse one line (trailing "\n" allowed). Rejects unknown fields and kinds. */
int st_envelope_decode(const char *line, size_t n, st_envelope *out);
/* Frees what env->arena owns and resets *env (does not free env itself). */
void st_envelope_free(st_envelope *env);

/* Heap envelope with a fresh id and the current time; the body (a pointer
 * to the payload struct matching kind) and op are deep-copied into the new
 * envelope's own arena. op may be NULL. Release with st_envelope_destroy. */
st_envelope *st_envelope_new(st_address from, st_address to, const char *op, st_kind kind,
			     const void *body);
st_envelope *st_envelope_clone(const st_envelope *env);
void st_envelope_destroy(st_envelope *env); /* st_envelope_free + free(env) */

#endif
