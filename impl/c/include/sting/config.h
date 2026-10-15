/* config.h - layered TOML configuration (spec/config.md). Implemented in
 * src/config.c; mirrors the Go package config.
 *
 * Layers, lowest first: the embedded spec/default-config.toml, the system
 * files ($XDG_CONFIG_DIRS, last directory first), the user file (--config,
 * else $STING_CONFIG, else $XDG_CONFIG_HOME/sting/config.toml), the
 * environment (STING_MODEL, STING_*_BASE_URL), then --set in order. The
 * running command's own flags are the top layer: it copies the loaded
 * configuration and overwrites fields.
 *
 * Problems never stop the load: the bad part is skipped and reported as a
 * diagnostic line "<where>: <severity>: <message>". Only a --set problem is
 * a hard error.
 */
#ifndef STING_CONFIG_H
#define STING_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sting/base.h"
#include "sting/hooks.h"
#include "sting/toml.h"

/* Every key of spec/config.md, in the order of default-config.toml. */
typedef enum {
	ST_CK_MODEL,
	ST_CK_AGENT_MAX_TOKENS,
	ST_CK_AGENT_BASH_TIMEOUT,
	ST_CK_JUDGE_ENABLED,
	ST_CK_JUDGE_MODEL,
	ST_CK_JUDGE_SPEC_CHECKS,
	ST_CK_JUDGE_MAX_FAILURES,
	ST_CK_SANDBOX_ENABLED,
	ST_CK_SANDBOX_NETWORK,
	ST_CK_SANDBOX_SIZE,
	ST_CK_SANDBOX_ROOT,
	ST_CK_SANDBOX_POOL,
	ST_CK_SANDBOX_RAM_BUDGET,
	ST_CK_ENV_ALPINE,
	ST_CK_ENV_MIRROR,
	ST_CK_ENV_REPOSITORIES,
	ST_CK_ENV_PACKAGES,
	ST_CK_ENV_NIX_CACHE,
	ST_CK_ENV_NIX_KEYS,
	ST_CK_ENV_STORE,
	ST_CK_ENV_RAM_STORE_MAX,
	ST_CK_ENV_SCRIPTS,
	ST_CK_ENV_HOST_PATHS,
	ST_CK_ENV_HOME_FILES,
	ST_CK_ENV_USER,
	ST_CK_ENV_KEEP,
	ST_CK_ENV_INDEX_TTL,
	ST_CK_ANTHROPIC_BASE_URL,
	ST_CK_OPENAI_BASE_URL,
	ST_CK_CODEX_BASE_URL,
	ST_CK_PROXY_LISTEN,
	ST_CK_PROXY_PER_ACCOUNT,
	ST_CK_HISTORY_SIZE,
	ST_CK_HOOK_F1, /* .. ST_CK_HOOK_F1 + 9 = f10 */
	ST_CK_HOOK_EVENT = ST_CK_HOOK_F1 + ST_HOOK_SLOTS, /* + st_hook_events index */
	ST_CK_COUNT = ST_CK_HOOK_EVENT + ST_HOOK_EVENTS,
} st_config_key;

/* A hook key's value: the stack bottom to top. */
typedef struct {
	bool set; /* absent keys (unset event hooks, f7..f9 by default) are not */
	const char *const *v;
	size_t n;
} st_config_hook;

/* An array-of-strings key's value, in order. */
typedef struct {
	const char *const *v;
	size_t n;
} st_config_list;

/* A diagnostic: line is "<where>: <severity>: <message>" (no newline). */
typedef struct {
	const char *line;
	bool warning; /* else error */
} st_config_diag;

/* The effective configuration. Strings live in the arena of the load (or
 * are static); a plain struct copy shares them, so a command copies the
 * loaded value and overwrites fields for its flag layer. */
typedef struct st_config {
	const char *model;
	struct {
		int64_t max_tokens;
		int64_t bash_timeout;
	} agent;
	struct {
		bool enabled;
		const char *model; /* "" = the agent's model */
		bool spec_checks;
		int64_t max_failures;
	} judge;
	struct {
		bool enabled;
		bool network;
		const char *size;   /* as configured, e.g. "50%" */
		int64_t size_bytes; /* parsed: bytes, or 0 with size_percent */
		int size_percent;   /* 1..100 of MemAvailable when size_bytes is 0 */
		const char *root;   /* "env" or "host" */
		int64_t pool;       /* parked sandboxes, 0..16 */
		const char *ram_budget;   /* as configured, e.g. "50%" */
		int64_t ram_budget_bytes; /* parsed: bytes, or 0 with ram_budget_percent */
		int ram_budget_percent;   /* 1..100 of MemTotal when ram_budget_bytes is 0 */
	} sandbox;
	/* The [env] table (spec/env.md). */
	struct {
		const char *alpine;          /* "N.N" or "edge" */
		const char *mirror;          /* http:// or https:// URL */
		st_config_list repositories; /* names or apk repositories lines */
		st_config_list packages;     /* world entries, nix: entries */
		const char *nix_cache;       /* http:// or https:// URL */
		st_config_list nix_keys;     /* name:base64 of 32 bytes */
		const char *store;           /* "ram" or "disk" */
		const char *ram_store_max;   /* as configured, e.g. "25%" */
		int64_t ram_store_max_bytes; /* parsed: bytes, or 0 with ram_store_max_percent */
		int ram_store_max_percent;   /* 1..100 of MemTotal when ram_store_max_bytes is 0 */
		bool scripts;
		st_config_list host_paths; /* absolute paths */
		st_config_list home_files; /* paths relative to $HOME */
		const char *user;          /* "root" or "self" */
		int64_t keep;              /* generations kept per ref, 1..1000 */
		int64_t index_ttl;         /* seconds, 0..604800 */
	} env;
	struct {
		const char *anthropic, *openai, *codex; /* base URLs */
	} providers;
	struct {
		const char *listen;
		int64_t per_account;
	} proxy;
	struct {
		int64_t size;
	} history;
	st_config_hook slots[ST_HOOK_SLOTS]; /* f1..f10 */
	st_config_hook events[ST_HOOK_EVENTS];

	/* Load results: per-key value as decoded and its source ("default",
	 * "<path>:<line>", "$NAME" or "--set"), the diagnostics, and the file
	 * layers for `sting config path`. */
	struct {
		st_toml_value value;
		const char *source;
	} keys[ST_CK_COUNT];
	const st_config_diag *diags;
	size_t n_diags;
	struct st_config_file {
		const char *layer; /* "default", "system", "user" */
		const char *path;  /* "(built in)" for the defaults */
		const char *state; /* "loaded", "missing", "invalid" */
	} const *files;
	size_t n_files;
	st_arena *arena;
} st_config;

/* Global options (spec/config.md "Commands"). */
typedef struct {
	const char *file;  /* --config FILE, NULL when not given */
	const char **sets; /* --set arguments in command-line order (borrowed) */
	size_t n_sets;
} st_config_opts;

/* Take the leading --config FILE, --config=FILE, --set KEY=VALUE and
 * --set=KEY=VALUE from argv[*i..argc) into *o (*o zeroed first; o->sets is
 * malloc'd, free it with st_config_opts_free), advancing *i past them. The
 * options are also remembered for `sting config` (st_config_options). 0, or
 * -1 with st_err "flag needs an argument: --config" (or --set) when an
 * option lacks its value. A repeated --config: the last one wins. */
int st_config_args(int argc, char **argv, int *i, st_config_opts *o);
void st_config_opts_free(st_config_opts *o);
/* The options last taken by st_config_args (all empty before). */
const st_config_opts *st_config_options(void);

/* Load every layer. 0 with *out set (free with st_config_free), or -1 with
 * st_err "--set <arg>: <message>" (the caller prints "sting: " st_errmsg()
 * and exits 2). Diagnostics are in (*out)->diags. */
int st_config_load(const st_config_opts *o, st_config **out);
/* The defaults alone (no files, no environment). */
st_config *st_config_defaults(void);
void st_config_free(st_config *c);

/* The configuration the process runs with: set once at startup (main.c);
 * before that, and in tests that never set it, the defaults alone. The
 * pointer stays owned by the caller of st_config_set_current. */
void st_config_set_current(const st_config *c);
const st_config *st_config_current(void);

/* Write the diagnostics, one per line, to f (errors red and warnings
 * yellow when color). */
void st_config_print_diags(const st_config *c, void *file, bool color);

/* sandbox.size grammar: "N%" (1..100) or N bytes with an optional k, M, G
 * or T suffix (1024-based), N >= 1. 0, or -1 when s is not a size. */
int st_config_parse_size(const char *s, int64_t *bytes, int *percent);
/* model grammar: provider/<id>, both nonempty; the model ID is literal. */
bool st_config_valid_model(const char *s);

/* s as a TOML basic string, appended to b: `"` and `\` escaped, \b \t \n
 * \f \r, other controls and DEL as \u00XX, invalid UTF-8 bytes as U+FFFD.
 * Every quoted value in a diagnostic uses it. */
void st_config_quote(st_buf *b, const char *s, size_t n);

/* The user layer's path as `sting config init` writes it (malloc'd). */
char *st_config_user_path(const st_config_opts *o);

/* spec/default-config.toml, verbatim. */
extern const unsigned char st_config_default_toml[];
extern const size_t st_config_default_toml_len;

#endif
