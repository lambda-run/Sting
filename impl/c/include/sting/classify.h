/* classify.h - spec/classify.md in C. Implemented in src/classify.c on top
 * of the bash parser port in src/bash/.
 */
#ifndef STING_CLASSIFY_H
#define STING_CLASSIFY_H

#include <stdbool.h>
#include <stddef.h>

#include "sting/base.h"

typedef enum {
	ST_CMD_NONE,
	ST_CMD_KEYWORD,
	ST_CMD_BUILTIN,
	ST_CMD_ALIAS,
	ST_CMD_FUNCTION,
	ST_CMD_FILE
} st_cmd_kind;

/* The environment classify.md calls env. */
typedef struct {
	void *ud;
	st_cmd_kind (*command)(void *ud, const char *name);
	bool (*executable)(void *ud, const char *path);
	bool (*exists)(void *ud, const char *path);
	bool (*glob_matches)(void *ud, const char *pattern);
} st_classify_env;

typedef struct {
	const char *route;     /* "shell" "llm" "more" "none" (static strings) */
	const char *reason;    /* static string per classify.md */
	char *detail;          /* in arena, "" when none */
	char **commands;       /* in arena */
	size_t n_commands;
} st_route;

/* force: NULL/"" to classify, or "shell"/"llm". Results live in arena. */
int st_classify(st_arena *arena, const char *text, size_t n, const char *force,
		const st_classify_env *env, st_route *out);

/* Host environment: keywords/builtins lists, PATH lookup with a cache keyed
 * by PATH and directory mtimes, aliases/functions from the shell state. */
typedef struct st_host_env st_host_env;
st_host_env *st_host_env_new(void);
void st_host_env_update(st_host_env *h, const char *cwd, const char *path,
			const char *const *functions, size_t n_functions,
			const char *const *aliases, size_t n_aliases);
const st_classify_env *st_host_env_iface(st_host_env *h);
void st_host_env_free(st_host_env *h);

#endif
