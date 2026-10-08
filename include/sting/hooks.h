/* hooks.h - hotkey slots and event hooks (spec/protocol.md section 5).
 * Implemented in src/hooks.c; mirrors worktrees/go/hooks/hooks.go.
 *
 * Ten slots (F1..F10, Alt-1..Alt-0), each a stack whose top action fires,
 * plus stacks for the event hooks. Configured by the [hooks] table of the
 * configuration (config.h, spec/config.md).
 */
#ifndef STING_HOOKS_H
#define STING_HOOKS_H

#include <stdbool.h>
#include <stddef.h>

#define ST_HOOK_SLOTS 10
#define ST_HOOK_LAST_CAP (8u << 10) /* {last} expansion cap */
#define ST_HOOK_EVENTS 5

/* "shell.fail" "shell.done" "llm.done" "agent.done" "agent.failed" */
extern const char *const st_hook_events[ST_HOOK_EVENTS];
/* "help" "diff" "apply" "judge" "agents" "stop" "spawn" "last-output" */
extern const char *const st_hook_builtins[8];

typedef enum { ST_ACTION_BUILTIN, ST_ACTION_SHELL, ST_ACTION_LLM } st_action_kind;

typedef struct {
	st_action_kind kind;
	char *arg; /* owned (malloc) */
} st_action;

/* A stack: slot 1..10 (event -1), or an event hook (slot 0, event index). */
typedef struct {
	int slot;
	int event;
} st_hook_target;

/* "builtin:<name>", "shell:<cmd>", "llm:<prompt>" (whitespace trimmed).
 * -1 with st_err: `unknown builtin "<name>"`, `empty shell command`,
 * `empty prompt` or `action must start with builtin:, shell: or llm:`. */
int st_action_parse(const char *s, st_action *out);
int st_action_parse_n(const char *s, size_t n, st_action *out);
/* "<kind>:<arg>", malloc'd. */
char *st_action_string(const st_action *a);
void st_action_free(st_action *a);

/* "F1".."F10", "alt-1".."alt-0" (alt-0 = 10), "1".."10" or an event name,
 * case-insensitive. */
int st_hook_target_parse(const char *s, st_hook_target *out);
/* "F<n>" or the event name. */
void st_hook_target_name(st_hook_target t, char *buf, size_t n);

/* prompt with every {last} replaced by last, keeping only the final
 * ST_HOOK_LAST_CAP bytes of last (cut on a UTF-8 boundary). malloc'd. */
char *st_hook_expand(const char *prompt, const char *last, size_t nlast);

typedef struct st_hooks st_hooks;

struct st_config;

st_hooks *st_hooks_new(void); /* empty */
/* The slot and event stacks of the configuration's [hooks] table. */
st_hooks *st_hooks_from_config(const struct st_config *c);
void st_hooks_free(st_hooks *h);

/* Push takes ownership of a. */
void st_hooks_push(st_hooks *h, st_hook_target t, st_action a);
/* Pop moves the top action to *out (caller frees); -1 with st_err when empty. */
int st_hooks_pop(st_hooks *h, st_hook_target t, st_action *out);
const st_action *st_hooks_top(const st_hooks *h, st_hook_target t);
/* Bottom first; borrowed until the next push/pop. */
const st_action *st_hooks_stack(const st_hooks *h, st_hook_target t, size_t *n);

#endif
