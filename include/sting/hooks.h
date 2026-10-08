/* hooks.h - hotkey slots and event hooks (spec/protocol.md section 5).
 * Implemented in src/hooks.c; mirrors worktrees/go/hooks/hooks.go.
 *
 * Ten slots (F1..F10, Alt-1..Alt-0), each a stack whose top action fires,
 * plus stacks for the event hooks. Configured from ~/.config/sting/hooks.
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

/* "builtin:<name>", "shell:<cmd>", "llm:<prompt>" (whitespace trimmed). */
int st_action_parse(const char *s, st_action *out);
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

st_hooks *st_hooks_new(void);      /* empty */
st_hooks *st_hooks_defaults(void); /* F1 help, F2 diff, F3 apply, F4 judge, F5 agents, F6 explain, F10 stop */
/* "<trigger> = <action>" lines, '#' comments; NULL with st_err "line N: ..." */
st_hooks *st_hooks_parse(const char *text, size_t n);
/* Reads path; defaults when it does not exist. NULL with st_err. */
st_hooks *st_hooks_load(const char *path);
/* ~/.config/sting/hooks, malloc'd. */
char *st_hooks_default_path(void);
void st_hooks_free(st_hooks *h);

/* Push takes ownership of a. */
void st_hooks_push(st_hooks *h, st_hook_target t, st_action a);
/* Pop moves the top action to *out (caller frees); -1 with st_err when empty. */
int st_hooks_pop(st_hooks *h, st_hook_target t, st_action *out);
const st_action *st_hooks_top(const st_hooks *h, st_hook_target t);
/* Bottom first; borrowed until the next push/pop. */
const st_action *st_hooks_stack(const st_hooks *h, st_hook_target t, size_t *n);

/* The F6 default action. */
#define ST_HOOK_DEFAULT_EXPLAIN \
	"llm:Explain what happened in the last command and its output, and how to fix any problem:\n{last}"

#endif
