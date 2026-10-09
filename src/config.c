/* config.c - spec/config.md (include/sting/config.h). Same layers, checks,
 * messages and output as worktrees/go/config. */
#include "sting/config.h"
#include "cmd.h"
#include "sting/alpine.h"
#include "sting/nix.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#include "default_config.h" /* build/gen: st_config_default_toml[] */

const size_t st_config_default_toml_len = sizeof st_config_default_toml;

/* ---- schema ---- */

/* T_STRINGS is an array of strings (T_HOOK is a string or array of them). */
enum { T_STRING, T_INT, T_BOOL, T_HOOK, T_STRINGS };
enum {
	V_NONE,
	V_MODEL,
	V_JUDGE_MODEL,
	V_RANGE,
	V_SIZE,
	V_URL,
	V_LISTEN,
	V_ROOT,   /* env or host */
	V_STORE,  /* ram or disk */
	V_USER,   /* root or self */
	V_ALPINE, /* N.N or edge */
	/* arrays of strings: the whole list, then each element */
	V_REPOS,
	V_PACKAGE,
	V_NIX_KEY,
	V_HOST_PATH,
	V_HOME_FILE,
};

static const struct keydef {
	const char *path;
	int type, check;
	int64_t min, max;
} keydefs[ST_CK_COUNT] = {
	[ST_CK_MODEL] = {"model", T_STRING, V_MODEL, 0, 0},
	[ST_CK_AGENT_MAX_TOKENS] = {"agent.max_tokens", T_INT, V_RANGE, 1, 1000000},
	[ST_CK_AGENT_BASH_TIMEOUT] = {"agent.bash_timeout", T_INT, V_RANGE, 1, 1800},
	[ST_CK_JUDGE_ENABLED] = {"judge.enabled", T_BOOL, V_NONE, 0, 0},
	[ST_CK_JUDGE_MODEL] = {"judge.model", T_STRING, V_JUDGE_MODEL, 0, 0},
	[ST_CK_JUDGE_SPEC_CHECKS] = {"judge.spec_checks", T_BOOL, V_NONE, 0, 0},
	[ST_CK_JUDGE_MAX_FAILURES] = {"judge.max_failures", T_INT, V_RANGE, 1, 100},
	[ST_CK_SANDBOX_ENABLED] = {"sandbox.enabled", T_BOOL, V_NONE, 0, 0},
	[ST_CK_SANDBOX_NETWORK] = {"sandbox.network", T_BOOL, V_NONE, 0, 0},
	[ST_CK_SANDBOX_SIZE] = {"sandbox.size", T_STRING, V_SIZE, 0, 0},
	[ST_CK_SANDBOX_ROOT] = {"sandbox.root", T_STRING, V_ROOT, 0, 0},
	[ST_CK_SANDBOX_POOL] = {"sandbox.pool", T_INT, V_RANGE, 0, 16},
	[ST_CK_SANDBOX_RAM_BUDGET] = {"sandbox.ram_budget", T_STRING, V_SIZE, 0, 0},
	[ST_CK_ENV_ALPINE] = {"env.alpine", T_STRING, V_ALPINE, 0, 0},
	[ST_CK_ENV_MIRROR] = {"env.mirror", T_STRING, V_URL, 0, 0},
	[ST_CK_ENV_REPOSITORIES] = {"env.repositories", T_STRINGS, V_REPOS, 0, 0},
	[ST_CK_ENV_PACKAGES] = {"env.packages", T_STRINGS, V_PACKAGE, 0, 0},
	[ST_CK_ENV_NIX_CACHE] = {"env.nix_cache", T_STRING, V_URL, 0, 0},
	[ST_CK_ENV_NIX_KEYS] = {"env.nix_keys", T_STRINGS, V_NIX_KEY, 0, 0},
	[ST_CK_ENV_STORE] = {"env.store", T_STRING, V_STORE, 0, 0},
	[ST_CK_ENV_RAM_STORE_MAX] = {"env.ram_store_max", T_STRING, V_SIZE, 0, 0},
	[ST_CK_ENV_SCRIPTS] = {"env.scripts", T_BOOL, V_NONE, 0, 0},
	[ST_CK_ENV_HOST_PATHS] = {"env.host_paths", T_STRINGS, V_HOST_PATH, 0, 0},
	[ST_CK_ENV_HOME_FILES] = {"env.home_files", T_STRINGS, V_HOME_FILE, 0, 0},
	[ST_CK_ENV_USER] = {"env.user", T_STRING, V_USER, 0, 0},
	[ST_CK_ENV_KEEP] = {"env.keep", T_INT, V_RANGE, 1, 1000},
	[ST_CK_ENV_INDEX_TTL] = {"env.index_ttl", T_INT, V_RANGE, 0, 604800},
	[ST_CK_ANTHROPIC_BASE_URL] = {"providers.anthropic.base_url", T_STRING, V_URL, 0, 0},
	[ST_CK_OPENAI_BASE_URL] = {"providers.openai.base_url", T_STRING, V_URL, 0, 0},
	[ST_CK_CODEX_BASE_URL] = {"providers.codex.base_url", T_STRING, V_URL, 0, 0},
	[ST_CK_PROXY_LISTEN] = {"proxy.listen", T_STRING, V_LISTEN, 0, 0},
	[ST_CK_PROXY_PER_ACCOUNT] = {"proxy.per_account", T_INT, V_RANGE, 1, 64},
	[ST_CK_HISTORY_SIZE] = {"history.size", T_INT, V_RANGE, 0, 100000},
	[ST_CK_HOOK_F1 + 0] = {"hooks.f1", T_HOOK, V_NONE, 0, 0},
	[ST_CK_HOOK_F1 + 1] = {"hooks.f2", T_HOOK, V_NONE, 0, 0},
	[ST_CK_HOOK_F1 + 2] = {"hooks.f3", T_HOOK, V_NONE, 0, 0},
	[ST_CK_HOOK_F1 + 3] = {"hooks.f4", T_HOOK, V_NONE, 0, 0},
	[ST_CK_HOOK_F1 + 4] = {"hooks.f5", T_HOOK, V_NONE, 0, 0},
	[ST_CK_HOOK_F1 + 5] = {"hooks.f6", T_HOOK, V_NONE, 0, 0},
	[ST_CK_HOOK_F1 + 6] = {"hooks.f7", T_HOOK, V_NONE, 0, 0},
	[ST_CK_HOOK_F1 + 7] = {"hooks.f8", T_HOOK, V_NONE, 0, 0},
	[ST_CK_HOOK_F1 + 8] = {"hooks.f9", T_HOOK, V_NONE, 0, 0},
	[ST_CK_HOOK_F1 + 9] = {"hooks.f10", T_HOOK, V_NONE, 0, 0},
	[ST_CK_HOOK_EVENT + 0] = {"hooks.on.shell.fail", T_HOOK, V_NONE, 0, 0},
	[ST_CK_HOOK_EVENT + 1] = {"hooks.on.shell.done", T_HOOK, V_NONE, 0, 0},
	[ST_CK_HOOK_EVENT + 2] = {"hooks.on.llm.done", T_HOOK, V_NONE, 0, 0},
	[ST_CK_HOOK_EVENT + 3] = {"hooks.on.agent.done", T_HOOK, V_NONE, 0, 0},
	[ST_CK_HOOK_EVENT + 4] = {"hooks.on.agent.failed", T_HOOK, V_NONE, 0, 0},
};

/* Every known path in table order, tables before their first key: the
 * lookup for walking a document and the candidates for "did you mean"
 * (ties go to the first). key is a st_config_key, or -1 for a table. */
#define TABLE (-1)
static const struct known {
	const char *path;
	int key;
} known[] = {
	{"model", ST_CK_MODEL},
	{"agent", TABLE},
	{"agent.max_tokens", ST_CK_AGENT_MAX_TOKENS},
	{"agent.bash_timeout", ST_CK_AGENT_BASH_TIMEOUT},
	{"judge", TABLE},
	{"judge.enabled", ST_CK_JUDGE_ENABLED},
	{"judge.model", ST_CK_JUDGE_MODEL},
	{"judge.spec_checks", ST_CK_JUDGE_SPEC_CHECKS},
	{"judge.max_failures", ST_CK_JUDGE_MAX_FAILURES},
	{"sandbox", TABLE},
	{"sandbox.enabled", ST_CK_SANDBOX_ENABLED},
	{"sandbox.network", ST_CK_SANDBOX_NETWORK},
	{"sandbox.size", ST_CK_SANDBOX_SIZE},
	{"sandbox.root", ST_CK_SANDBOX_ROOT},
	{"sandbox.pool", ST_CK_SANDBOX_POOL},
	{"sandbox.ram_budget", ST_CK_SANDBOX_RAM_BUDGET},
	{"env", TABLE},
	{"env.alpine", ST_CK_ENV_ALPINE},
	{"env.mirror", ST_CK_ENV_MIRROR},
	{"env.repositories", ST_CK_ENV_REPOSITORIES},
	{"env.packages", ST_CK_ENV_PACKAGES},
	{"env.nix_cache", ST_CK_ENV_NIX_CACHE},
	{"env.nix_keys", ST_CK_ENV_NIX_KEYS},
	{"env.store", ST_CK_ENV_STORE},
	{"env.ram_store_max", ST_CK_ENV_RAM_STORE_MAX},
	{"env.scripts", ST_CK_ENV_SCRIPTS},
	{"env.host_paths", ST_CK_ENV_HOST_PATHS},
	{"env.home_files", ST_CK_ENV_HOME_FILES},
	{"env.user", ST_CK_ENV_USER},
	{"env.keep", ST_CK_ENV_KEEP},
	{"env.index_ttl", ST_CK_ENV_INDEX_TTL},
	{"providers", TABLE},
	{"providers.anthropic", TABLE},
	{"providers.anthropic.base_url", ST_CK_ANTHROPIC_BASE_URL},
	{"providers.openai", TABLE},
	{"providers.openai.base_url", ST_CK_OPENAI_BASE_URL},
	{"providers.codex", TABLE},
	{"providers.codex.base_url", ST_CK_CODEX_BASE_URL},
	{"proxy", TABLE},
	{"proxy.listen", ST_CK_PROXY_LISTEN},
	{"proxy.per_account", ST_CK_PROXY_PER_ACCOUNT},
	{"history", TABLE},
	{"history.size", ST_CK_HISTORY_SIZE},
	{"hooks", TABLE},
	{"hooks.f1", ST_CK_HOOK_F1 + 0},
	{"hooks.f2", ST_CK_HOOK_F1 + 1},
	{"hooks.f3", ST_CK_HOOK_F1 + 2},
	{"hooks.f4", ST_CK_HOOK_F1 + 3},
	{"hooks.f5", ST_CK_HOOK_F1 + 4},
	{"hooks.f6", ST_CK_HOOK_F1 + 5},
	{"hooks.f7", ST_CK_HOOK_F1 + 6},
	{"hooks.f8", ST_CK_HOOK_F1 + 7},
	{"hooks.f9", ST_CK_HOOK_F1 + 8},
	{"hooks.f10", ST_CK_HOOK_F1 + 9},
	{"hooks.on", TABLE},
	{"hooks.on.shell", TABLE},
	{"hooks.on.shell.fail", ST_CK_HOOK_EVENT + 0},
	{"hooks.on.shell.done", ST_CK_HOOK_EVENT + 1},
	{"hooks.on.llm", TABLE},
	{"hooks.on.llm.done", ST_CK_HOOK_EVENT + 2},
	{"hooks.on.agent", TABLE},
	{"hooks.on.agent.done", ST_CK_HOOK_EVENT + 3},
	{"hooks.on.agent.failed", ST_CK_HOOK_EVENT + 4},
};

/* The environment layer, in this order. */
static const struct {
	const char *name;
	int key;
} env_keys[] = {
	{"STING_MODEL", ST_CK_MODEL},
	{"STING_ANTHROPIC_BASE_URL", ST_CK_ANTHROPIC_BASE_URL},
	{"STING_OPENAI_BASE_URL", ST_CK_OPENAI_BASE_URL},
	{"STING_CODEX_BASE_URL", ST_CK_CODEX_BASE_URL},
};

/* A key segment of a --set KEY. */
typedef struct {
	const char *p;
	size_t n;
} seg;

/* Known paths are matched by the raw dot-joined key path, so a quoted
 * `"shell.fail" = …` under [hooks.on] is hooks.on.shell.fail. */
static const struct known *lookup(const char *path, size_t n)
{
	for (size_t i = 0; i < ST_ARRAY_LEN(known); i++)
		if (strlen(known[i].path) == n && !memcmp(known[i].path, path, n))
			return &known[i];
	return NULL;
}

/* ---- quoting: config show strings and every quoted value in messages ---- */

/* Length of the valid UTF-8 sequence at s (Go utf8.DecodeRune), 0 when
 * the first byte starts no valid sequence. */
static size_t utf8_len(const unsigned char *s, size_t n, uint32_t *cp)
{
	unsigned char c = s[0];
	if (c < 0x80) {
		*cp = c;
		return 1;
	}
	size_t len;
	unsigned char lo = 0x80, hi = 0xBF;
	if (c >= 0xC2 && c <= 0xDF)
		len = 2;
	else if (c >= 0xE0 && c <= 0xEF) {
		len = 3;
		if (c == 0xE0)
			lo = 0xA0;
		else if (c == 0xED)
			hi = 0x9F;
	} else if (c >= 0xF0 && c <= 0xF4) {
		len = 4;
		if (c == 0xF0)
			lo = 0x90;
		else if (c == 0xF4)
			hi = 0x8F;
	} else
		return 0;
	if (n < len || s[1] < lo || s[1] > hi)
		return 0;
	for (size_t i = 2; i < len; i++)
		if (s[i] < 0x80 || s[i] > 0xBF)
			return 0;
	uint32_t v = c & (len == 2 ? 0x1F : len == 3 ? 0x0F : 0x07);
	for (size_t i = 1; i < len; i++)
		v = v << 6 | (s[i] & 0x3F);
	*cp = v;
	return len;
}

void st_config_quote(st_buf *b, const char *p, size_t n)
{
	st_buf_putc(b, '"');
	const unsigned char *s = (const unsigned char *)p;
	for (size_t i = 0; i < n;) {
		unsigned char c = s[i];
		uint32_t cp;
		size_t l = utf8_len(s + i, n - i, &cp);
		if (!l) {
			st_buf_puts(b, "\xEF\xBF\xBD");
			i++;
			continue;
		}
		if (l > 1) {
			st_buf_put(b, s + i, l);
			i += l;
			continue;
		}
		i++;
		switch (c) {
		case '"': st_buf_puts(b, "\\\""); break;
		case '\\': st_buf_puts(b, "\\\\"); break;
		case '\b': st_buf_puts(b, "\\b"); break;
		case '\t': st_buf_puts(b, "\\t"); break;
		case '\n': st_buf_puts(b, "\\n"); break;
		case '\f': st_buf_puts(b, "\\f"); break;
		case '\r': st_buf_puts(b, "\\r"); break;
		default:
			if (c < 0x20 || c == 0x7F)
				st_buf_printf(b, "\\u%04X", c);
			else
				st_buf_putc(b, (char)c);
		}
	}
	st_buf_putc(b, '"');
}

/* ---- value checks ---- */

bool st_config_valid_model(const char *s)
{
	return (!strncmp(s, "anthropic/", 10) && s[10]) || (!strncmp(s, "openai/", 7) && s[7]);
}

static bool valid_model_n(const char *s, size_t n)
{
	return (n > 10 && !memcmp(s, "anthropic/", 10)) || (n > 7 && !memcmp(s, "openai/", 7));
}

/* Decimal digits only, no sign; -1 when empty or above max. */
static int digits(const char *s, size_t n, int64_t max, int64_t *out)
{
	if (!n)
		return -1;
	int64_t v = 0;
	for (size_t i = 0; i < n; i++) {
		if (s[i] < '0' || s[i] > '9')
			return -1;
		if (v > (max - (s[i] - '0')) / 10)
			return -1;
		v = v * 10 + (s[i] - '0');
	}
	*out = v;
	return 0;
}

static int parse_size_n(const char *s, size_t n, int64_t *bytes, int *percent)
{
	int64_t v;
	if (n && s[n - 1] == '%') {
		if (digits(s, n - 1, INT64_MAX, &v) < 0 || v < 1 || v > 100)
			return -1;
		*bytes = 0;
		*percent = (int)v;
		return 0;
	}
	int shift = 0;
	if (n) {
		switch (s[n - 1]) {
		case 'k': shift = 10; break;
		case 'M': shift = 20; break;
		case 'G': shift = 30; break;
		case 'T': shift = 40; break;
		}
	}
	if (shift)
		n--;
	if (digits(s, n, INT64_MAX >> shift, &v) < 0 || v < 1)
		return -1;
	*bytes = v << shift;
	*percent = 0;
	return 0;
}

int st_config_parse_size(const char *s, int64_t *bytes, int *percent)
{
	return parse_size_n(s, strlen(s), bytes, percent);
}

static bool valid_url(const char *s, size_t n)
{
	return (n >= 7 && !memcmp(s, "http://", 7)) || (n >= 8 && !memcmp(s, "https://", 8));
}

static bool valid_listen(const char *s, size_t n)
{
	const char *colon;
	if (n && s[0] == '[') {
		const char *close = memchr(s, ']', n);
		if (!close || close == s + 1 || memchr(s + 1, '[', (size_t)(close - s - 1)))
			return false;
		colon = close + 1;
		if (colon >= s + n || *colon != ':')
			return false;
	} else {
		colon = memchr(s, ':', n);
		if (!colon || colon == s)
			return false;
		for (const char *p = s; p < colon; p++)
			if (*p == '[' || *p == ']')
				return false;
	}
	const char *port = colon + 1;
	size_t pn = (size_t)(s + n - port);
	int64_t v;
	return pn <= 5 && digits(port, pn, 99999, &v) == 0 && v >= 1 && v <= 65535;
}

/* Only [0-9], at least one; digits() also caps the value, which the
 * parts of "N.N" are not. */
static bool all_digits(const char *s, size_t n)
{
	if (!n)
		return false;
	for (size_t i = 0; i < n; i++)
		if (s[i] < '0' || s[i] > '9')
			return false;
	return true;
}

/* "N.N" (digits on both sides of the first '.') or "edge". */
static bool valid_alpine(const char *s, size_t n)
{
	if (n == 4 && !memcmp(s, "edge", 4))
		return true;
	const char *dot = memchr(s, '.', n);
	return dot && all_digits(s, (size_t)(dot - s)) && all_digits(dot + 1, (size_t)(s + n - dot - 1));
}

/* No empty, "." or ".." component and no trailing '/' (p without its
 * leading '/'). */
static bool clean_components(const char *p, size_t n)
{
	for (size_t i = 0;;) {
		const char *slash = memchr(p + i, '/', n - i);
		size_t l = slash ? (size_t)(slash - (p + i)) : n - i;
		if (l == 0 || (l == 1 && p[i] == '.') || (l == 2 && p[i] == '.' && p[i + 1] == '.'))
			return false;
		if (!slash)
			return true;
		i += l + 1;
	}
}

/* An absolute path other than "/" with clean components. */
static bool valid_host_path(const char *s, size_t n)
{
	return n && s[0] == '/' && clean_components(s + 1, n - 1);
}

/* A non-empty relative path with clean components. */
static bool valid_home_file(const char *s, size_t n)
{
	return !(n && s[0] == '/') && clean_components(s, n);
}

/* "<name>:<standard base64 of 32 bytes>", the name non-empty without ':'.
 * The name's bytes are otherwise free, so NULs in it (which a C string
 * cannot carry to st_nix_key_valid) stand in as 'x'. */
static bool valid_nix_key(const char *s, size_t n)
{
	const char *colon = memchr(s, ':', n);
	if (!colon || memchr(colon, '\0', (size_t)(s + n - colon)))
		return false;
	char *t = st_xstrndup(s, n);
	for (char *q = t; q < t + (colon - s); q++)
		if (!*q)
			*q = 'x';
	bool ok = st_nix_key_valid(t);
	free(t);
	return ok;
}

/* An apk world dependency, nix:<attribute> or nix:/nix/store/<hash>-<name>. */
static bool valid_package(const char *s, size_t n)
{
	bool nix = n >= 4 && !memcmp(s, "nix:", 4);
	if (nix && memchr(s, '\0', n))
		return false; /* no NUL in an attribute or a store path */
	char *t = st_xstrndup(s, n);
	bool ok = nix ? st_nix_spec_parse(t, NULL) : st_alpine_world_dep_ok(t);
	free(t);
	return ok;
}

/* ---- loading ---- */

static const char *type_name(st_toml_type t)
{
	switch (t) {
	case ST_TOML_STRING: return "string";
	case ST_TOML_INTEGER: return "integer";
	case ST_TOML_FLOAT: return "float";
	case ST_TOML_BOOL: return "boolean";
	case ST_TOML_ARRAY: return "array";
	case ST_TOML_TABLE: return "table";
	default: return "datetime";
	}
}

struct diag {
	int line, col; /* 0 for file- or variable-level problems */
	bool warning;
	char *msg;     /* malloc'd */
};

/* One layer being applied. */
typedef struct {
	st_config *c;
	const char *where;  /* path, "$NAME"; NULL for --set */
	const char *source; /* source label for keys of this layer; NULL = "<where>:<line>" */
	struct diag *d;
	size_t n, cap;
} layer;

static void add_diag(layer *L, st_toml_pos pos, bool warning, st_buf *msg)
{
	if (L->n == L->cap) {
		L->cap = L->cap ? 2 * L->cap : 8;
		L->d = st_xrealloc(L->d, L->cap * sizeof *L->d);
	}
	L->d[L->n++] = (struct diag){pos.line, pos.col, warning, msg->p ? msg->p : st_xstrndup("", 0)};
	*msg = (st_buf){0};
}

static size_t to_cps(const char *s, size_t n, uint32_t *out)
{
	size_t k = 0;
	for (size_t i = 0; i < n;) {
		size_t l = utf8_len((const unsigned char *)s + i, n - i, &out[k]);
		if (!l) {
			out[k] = 0xFFFD;
			l = 1;
		}
		k++;
		i += l;
	}
	return k;
}

static size_t levenshtein(const uint32_t *a, size_t an, const uint32_t *b, size_t bn)
{
	size_t *row = st_xmalloc((bn + 1) * sizeof *row);
	for (size_t j = 0; j <= bn; j++)
		row[j] = j;
	for (size_t i = 1; i <= an; i++) {
		size_t diag = row[0];
		row[0] = i;
		for (size_t j = 1; j <= bn; j++) {
			size_t up = row[j];
			size_t best = diag + (a[i - 1] != b[j - 1]);
			if (up + 1 < best)
				best = up + 1;
			if (row[j - 1] + 1 < best)
				best = row[j - 1] + 1;
			row[j] = best;
			diag = up;
		}
	}
	size_t d = row[bn];
	free(row);
	return d;
}

static void unknown_key(layer *L, const char *path, size_t n, st_toml_pos pos)
{
	st_buf m = {0};
	st_buf_puts(&m, "unknown key ");
	st_config_quote(&m, path, n);
	uint32_t *a = st_xmalloc((n + 1) * sizeof *a);
	size_t an = to_cps(path, n, a);
	const char *best = NULL;
	size_t best_d = 3;
	for (size_t i = 0; i < ST_ARRAY_LEN(known); i++) {
		uint32_t b[64];
		size_t bn = to_cps(known[i].path, strlen(known[i].path), b);
		size_t d = levenshtein(a, an, b, bn);
		if (d > 0 && d < best_d) {
			best_d = d;
			best = known[i].path;
		}
	}
	free(a);
	if (best)
		st_buf_printf(&m, " (did you mean \"%s\"?)", best);

	add_diag(L, pos, true, &m);
}

/* The reason one element of an array-of-strings key is bad, or NULL. */
static const char *elem_reason(int check, const char *s, size_t n)
{
	switch (check) {
	case V_PACKAGE:
		return valid_package(s, n) ? NULL
					   : " is not a package (name[@tag][op version], nix:<attribute> or "
					     "nix:/nix/store/<hash>-<name>)";
	case V_NIX_KEY:
		return valid_nix_key(s, n) ? NULL : " is not a Nix public key (name:base64 of 32 bytes)";
	case V_HOST_PATH:
		return valid_host_path(s, n) ? NULL : " is not an absolute path";
	case V_HOME_FILE:
		return valid_home_file(s, n) ? NULL : " is not a path relative to $HOME";
	}
	return NULL;
}

/* uname -m ("" when it fails): APK_ARCH when repositories are expanded. */
static void machine(struct utsname *u)
{
	if (uname(u) < 0)
		u->machine[0] = '\0';
}

/* env.repositories expanded as spec/env.md section 3.1 does, against the
 * env.mirror and env.alpine in effect: element problems, then whole-key
 * ones. */
static bool check_repos(layer *L, const char *path, const st_toml_array *a, st_toml_pos pos)
{
	const st_toml_value *mv = &L->c->keys[ST_CK_ENV_MIRROR].value;
	const st_toml_value *rv = &L->c->keys[ST_CK_ENV_ALPINE].value;
	char *mirror = st_xstrndup(mv->u.str.p, mv->u.str.n);
	char *release = st_xstrndup(rv->u.str.p, rv->u.str.n);
	char **elems = st_xmalloc((a->n ? a->n : 1) * sizeof *elems);
	for (size_t i = 0; i < a->n; i++)
		elems[i] = st_xstrndup(a->items[i].u.str.p, a->items[i].u.str.n);
	struct utsname u;
	machine(&u);
	st_alpine_repo *repos;
	st_alpine_repo_error *errs;
	size_t nrepos, nerrs;
	char *key_err;
	st_alpine_expand_repos((const char *const *)elems, a->n, mirror, release, u.machine, &repos, &nrepos, &errs,
			       &nerrs, &key_err);
	st_buf m = {0};
	for (size_t i = 0; i < nerrs; i++) {
		st_buf_printf(&m, "%s[%zu]: %s", path, errs[i].index, errs[i].msg);
		add_diag(L, pos, false, &m);
	}
	if (key_err) {
		st_buf_printf(&m, "%s: %s", path, key_err);
		add_diag(L, pos, false, &m);
	}
	bool ok = !nerrs && !key_err;
	st_alpine_repos_free(repos, nrepos);
	st_alpine_repo_errors_free(errs, nerrs);
	free(key_err);
	for (size_t i = 0; i < a->n; i++)
		free(elems[i]);
	free(elems);
	free(release);
	free(mirror);
	return ok;
}

/* An array-of-strings key: the type of the value and of every element,
 * then (all strings) the list's own check. */
static bool check_list(layer *L, const struct keydef *k, const st_toml_value *v, st_toml_pos pos)
{
	st_buf m = {0};
	if (v->type != ST_TOML_ARRAY) {
		st_buf_printf(&m, "%s: expected array, got %s", k->path, type_name(v->type));
		add_diag(L, pos, false, &m);
		return false;
	}
	const st_toml_array *a = v->u.arr;
	bool ok = true;
	for (size_t i = 0; i < a->n; i++) {
		if (a->items[i].type != ST_TOML_STRING) {
			st_buf_printf(&m, "%s[%zu]: expected string, got %s", k->path, i, type_name(a->items[i].type));
			add_diag(L, pos, false, &m);
			ok = false;
		}
	}
	if (!ok)
		return false;
	if (k->check == V_REPOS)
		return check_repos(L, k->path, a, pos);
	for (size_t i = 0; i < a->n; i++) {
		const char *s = a->items[i].u.str.p;
		size_t n = a->items[i].u.str.n;
		const char *reason = elem_reason(k->check, s, n);
		if (!reason)
			continue;
		st_buf_printf(&m, "%s[%zu]: ", k->path, i);
		st_config_quote(&m, s, n);
		st_buf_puts(&m, reason);
		add_diag(L, pos, false, &m);
		ok = false;
	}
	return ok;
}

/* Problems of one leaf value, each appended as an error; true when valid. */
static bool check_value(layer *L, int key, const st_toml_value *v, st_toml_pos pos)
{
	const struct keydef *k = &keydefs[key];
	st_buf m = {0};
	static const st_toml_type want[] = {[T_STRING] = ST_TOML_STRING, [T_INT] = ST_TOML_INTEGER,
					    [T_BOOL] = ST_TOML_BOOL};
	if (k->type == T_HOOK) {
		if (v->type == ST_TOML_STRING) {
			st_action a;
			if (st_action_parse_n(v->u.str.p, v->u.str.n, &a) == 0) {
				st_action_free(&a);
				return true;
			}
			st_buf_printf(&m, "%s: %s", k->path, st_errmsg());
			add_diag(L, pos, false, &m);
			return false;
		}
		if (v->type != ST_TOML_ARRAY) {
			st_buf_printf(&m, "%s: expected string or array, got %s", k->path, type_name(v->type));
			add_diag(L, pos, false, &m);
			return false;
		}
		bool ok = true;
		for (size_t i = 0; i < v->u.arr->n; i++) {
			const st_toml_value *e = &v->u.arr->items[i];
			if (e->type != ST_TOML_STRING) {
				st_buf_printf(&m, "%s[%zu]: expected string, got %s", k->path, i, type_name(e->type));
				add_diag(L, pos, false, &m);
				ok = false;
				continue;
			}
			st_action a;
			if (st_action_parse_n(e->u.str.p, e->u.str.n, &a) == 0) {
				st_action_free(&a);
				continue;
			}
			st_buf_printf(&m, "%s[%zu]: %s", k->path, i, st_errmsg());
			add_diag(L, pos, false, &m);
			ok = false;
		}
		return ok;
	}
	if (k->type == T_STRINGS)
		return check_list(L, k, v, pos);
	if (v->type != want[k->type]) {
		st_buf_printf(&m, "%s: expected %s, got %s", k->path, type_name(want[k->type]), type_name(v->type));
		add_diag(L, pos, false, &m);
		return false;
	}
	const char *s = v->u.str.p;
	size_t n = v->u.str.n;
	int64_t bytes;
	int pct;
	const char *reason = NULL;
	switch (k->check) {
	case V_MODEL:
		if (!valid_model_n(s, n))
			reason = " is not anthropic/<id> or openai/<id>";
		break;
	case V_JUDGE_MODEL:
		if (n && !valid_model_n(s, n))
			reason = " is not anthropic/<id> or openai/<id>";
		break;
	case V_SIZE:
		if (parse_size_n(s, n, &bytes, &pct) < 0)
			reason = " is not a size (N%, or bytes with an optional k, M, G or T suffix)";
		break;
	case V_URL:
		if (!valid_url(s, n))
			reason = " is not an http:// or https:// URL";
		break;
	case V_LISTEN:
		if (!valid_listen(s, n))
			reason = " is not host:port";
		break;
	case V_ROOT:
		if (!(n == 3 && !memcmp(s, "env", 3)) && !(n == 4 && !memcmp(s, "host", 4)))
			reason = " is not env or host";
		break;
	case V_STORE:
		if (!(n == 3 && !memcmp(s, "ram", 3)) && !(n == 4 && !memcmp(s, "disk", 4)))
			reason = " is not ram or disk";
		break;
	case V_USER:
		if (!(n == 4 && !memcmp(s, "root", 4)) && !(n == 4 && !memcmp(s, "self", 4)))
			reason = " is not root or self";
		break;
	case V_ALPINE:
		if (!valid_alpine(s, n))
			reason = " is not an Alpine release (N.N or edge)";
		break;
	case V_RANGE:
		if (v->u.i < k->min || v->u.i > k->max) {
			st_buf_printf(&m, "%s: must be between %lld and %lld, got %lld", k->path, (long long)k->min,
				      (long long)k->max, (long long)v->u.i);
			add_diag(L, pos, false, &m);
			return false;
		}
		break;
	}
	if (reason) {
		st_buf_printf(&m, "%s: ", k->path);
		st_config_quote(&m, s, n);
		st_buf_puts(&m, reason);
		add_diag(L, pos, false, &m);
		return false;
	}
	return true;
}

static void set_key(layer *L, int key, const st_toml_value *v, st_toml_pos pos)
{
	if (!check_value(L, key, v, pos))
		return;
	L->c->keys[key].value = *v;
	if (L->source) {
		L->c->keys[key].source = L->source;
	} else {
		char num[24];
		snprintf(num, sizeof num, ":%d", pos.line);
		size_t wl = strlen(L->where), nl = strlen(num);
		char *s = st_arena_alloc(L->c->arena, wl + nl + 1);
		memcpy(s, L->where, wl);
		memcpy(s + wl, num, nl + 1);
		L->c->keys[key].source = s;
	}
}

/* Check every entry of t, whose path is prefix[0..pn) ("" for the root). */
static void walk(layer *L, const st_toml_table *t, const char *prefix, size_t pn)
{
	for (size_t i = 0; i < t->n; i++) {
		const st_toml_kv *kv = &t->items[i];
		st_buf path = {0};
		if (pn) {
			st_buf_put(&path, prefix, pn);
			st_buf_putc(&path, '.');
		}
		st_buf_put(&path, kv->key, kv->key_len);
		const struct known *k = lookup(path.p, path.n);
		if (!k) {
			unknown_key(L, path.p, path.n, kv->key_pos);
		} else if (k->key == TABLE) {
			if (kv->value.type != ST_TOML_TABLE) {
				st_buf m = {0};
				st_buf_printf(&m, "%s: expected table, got %s", k->path, type_name(kv->value.type));
				add_diag(L, kv->key_pos, false, &m);
			} else {
				walk(L, kv->value.u.tab, path.p, path.n);
			}
		} else {
			set_key(L, k->key, &kv->value, kv->key_pos);
		}
		st_buf_free(&path);
	}
}

static int diag_cmp(const void *x, const void *y)
{
	const struct diag *a = x, *b = y;
	if (a->line != b->line)
		return a->line < b->line ? -1 : 1;
	if (a->col != b->col)
		return a->col < b->col ? -1 : 1;
	return 0;
}

/* Sort the layer's diagnostics by position (stable) and append them. */
struct loader {
	st_config *c;
	st_config_diag *diags;
	size_t n_diags, cap_diags;
	struct st_config_file *files;
	size_t n_files, cap_files;
};

static void flush_layer(struct loader *ld, layer *L)
{
	/* insertion sort: stable, and layers are small */
	for (size_t i = 1; i < L->n; i++) {
		struct diag d = L->d[i];
		size_t j = i;
		while (j > 0 && diag_cmp(&L->d[j - 1], &d) > 0) {
			L->d[j] = L->d[j - 1];
			j--;
		}
		L->d[j] = d;
	}
	for (size_t i = 0; i < L->n; i++) {
		st_buf b = {0};
		if (L->d[i].line)
			st_buf_printf(&b, "%s:%d:%d", L->where, L->d[i].line, L->d[i].col);
		else
			st_buf_puts(&b, L->where);
		st_buf_printf(&b, ": %s: %s", L->d[i].warning ? "warning" : "error", L->d[i].msg);
		if (ld->n_diags == ld->cap_diags) {
			ld->cap_diags = ld->cap_diags ? 2 * ld->cap_diags : 8;
			ld->diags = st_xrealloc(ld->diags, ld->cap_diags * sizeof *ld->diags);
		}
		ld->diags[ld->n_diags++] =
		    (st_config_diag){st_arena_strndup(ld->c->arena, b.p, b.n), L->d[i].warning};
		st_buf_free(&b);
		free(L->d[i].msg);
	}
	free(L->d);
	*L = (layer){0};
}

static void add_file(struct loader *ld, const char *lay, const char *path, const char *state)
{
	if (ld->n_files == ld->cap_files) {
		ld->cap_files = ld->cap_files ? 2 * ld->cap_files : 4;
		ld->files = st_xrealloc(ld->files, ld->cap_files * sizeof *ld->files);
	}
	ld->files[ld->n_files++] = (struct st_config_file){lay, path, state};
}

/* Parse a copy of text kept in the arena: bare keys point into the text. */
static int parse_kept(st_arena *a, const char *text, size_t n, st_toml_table **doc, st_toml_error *err)
{
	return st_toml_parse(a, st_arena_strndup(a, text, n), n, doc, err);
}

/* Read a whole file. 0; 1 when missing (ENOENT, ENOTDIR); -1 with errno. */
static int read_file(const char *path, st_buf *out)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return errno == ENOENT || errno == ENOTDIR ? 1 : -1;
	char chunk[8192];
	for (;;) {
		ssize_t r = read(fd, chunk, sizeof chunk);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0) {
			int e = errno;
			close(fd);
			errno = e;
			return -1;
		}
		if (r == 0)
			break;
		st_buf_put(out, chunk, (size_t)r);
	}
	close(fd);
	return 0;
}

/* One file layer: read, parse, walk. explicit: a missing file is an error. */
static void load_file(struct loader *ld, const char *lay, const char *path, bool explicit)
{
	st_config *c = ld->c;
	const char *apath = st_arena_strndup(c->arena, path, strlen(path));
	layer L = {.c = c, .where = apath};
	st_buf text = {0};
	int r = read_file(path, &text);
	st_buf m = {0};
	if (r == 1) {
		add_file(ld, lay, apath, "missing");
		if (explicit) {
			st_buf_puts(&m, "no such file");
			add_diag(&L, (st_toml_pos){0, 0}, false, &m);
		}
	} else if (r < 0) {
		add_file(ld, lay, apath, "invalid");
		const char *e = strerror(errno);
		st_buf_puts(&m, e);
		if (m.n && m.p[0] >= 'A' && m.p[0] <= 'Z')
			m.p[0] = (char)(m.p[0] - 'A' + 'a');
		add_diag(&L, (st_toml_pos){0, 0}, false, &m);
	} else {
		st_toml_table *doc;
		st_toml_error err;
		if (parse_kept(c->arena, text.p ? text.p : "", text.n, &doc, &err) < 0) {
			add_file(ld, lay, apath, "invalid");
			st_buf_puts(&m, err.msg);
			add_diag(&L, (st_toml_pos){err.line, err.col}, false, &m);
		} else {
			add_file(ld, lay, apath, "loaded");
			walk(&L, doc, "", 0);
		}
	}
	st_buf_free(&text);
	flush_layer(ld, &L);
}

/* Go filepath.Join(a, b): joined, then cleaned. malloc'd. */
static char *join_clean(const char *a, const char *b)
{
	st_buf in = {0};
	st_buf_puts(&in, a);
	if (*a && *b)
		st_buf_putc(&in, '/');
	st_buf_puts(&in, b);
	if (!in.n) {
		st_buf_free(&in);
		return st_xstrndup("", 0);
	}
	bool rooted = in.p[0] == '/';
	st_buf out = {0};
	size_t dotdot = 0; /* out[0..dotdot) is ".." segments that cannot be backed over */
	if (rooted) {
		st_buf_putc(&out, '/');
		dotdot = 1;
	}
	for (size_t i = 0; i < in.n;) {
		size_t j = i;
		while (j < in.n && in.p[j] != '/')
			j++;
		size_t l = j - i;
		const char *sg = in.p + i;
		i = j + 1;
		if (l == 0 || (l == 1 && sg[0] == '.'))
			continue;
		if (l == 2 && sg[0] == '.' && sg[1] == '.') {
			if (out.n > dotdot) {
				size_t w = out.n - 1;
				while (w > dotdot && out.p[w] != '/')
					w--;
				out.n = w;
				out.p[w] = '\0';
			} else if (!rooted) {
				if (out.n)
					st_buf_putc(&out, '/');
				st_buf_puts(&out, "..");
				dotdot = out.n;
			}
			continue;
		}
		if ((rooted && out.n != 1) || (!rooted && out.n))
			st_buf_putc(&out, '/');
		st_buf_put(&out, sg, l);
	}
	st_buf_free(&in);
	if (!out.n)
		st_buf_putc(&out, '.');
	return out.p;
}

/* The user layer's path and whether it was named explicitly; NULL when
 * there is none ($HOME unset or empty and nothing else names one). */
static char *user_path(const st_config_opts *o, bool *explicit)
{
	*explicit = true;
	if (o && o->file)
		return st_xstrndup(o->file, strlen(o->file));
	const char *e = getenv("STING_CONFIG");
	if (e && *e)
		return st_xstrndup(e, strlen(e));
	*explicit = false;
	const char *x = getenv("XDG_CONFIG_HOME");
	if (x && x[0] == '/')
		return join_clean(x, "sting/config.toml");
	const char *h = getenv("HOME");
	if (h && *h)
		return join_clean(h, ".config/sting/config.toml");
	return NULL;
}

char *st_config_user_path(const st_config_opts *o)
{
	bool explicit;
	return user_path(o, &explicit);
}

/* Is the document a single chain along segs[0..n) (one entry per level),
 * and the value at its end? */
static const st_toml_kv *chain_end(const st_toml_table *t, const seg *segs, size_t n)
{
	const st_toml_kv *kv = NULL;
	for (size_t i = 0; i < n; i++) {
		if (!t || t->n != 1)
			return NULL;
		kv = &t->items[0];
		if (kv->key_len != segs[i].n || memcmp(kv->key, segs[i].p, segs[i].n))
			return NULL;
		t = i + 1 < n ? (kv->value.type == ST_TOML_TABLE ? kv->value.u.tab : NULL) : NULL;
	}
	return kv;
}

/* KEY's segments from the document "KEY = 0": the single chain down to the
 * non-table value. 0 with *n set, -1 when KEY is not one dotted key. */
static int key_segments(const st_toml_table *t, seg *segs, size_t cap, size_t *n)
{
	*n = 0;
	for (;;) {
		if (t->n != 1 || *n == cap)
			return -1;
		const st_toml_kv *kv = &t->items[0];
		segs[(*n)++] = (seg){kv->key, kv->key_len};
		if (kv->value.type != ST_TOML_TABLE)
			return kv->value.type == ST_TOML_INTEGER ? 0 : -1;
		t = kv->value.u.tab;
	}
}

#define SET_MAX_SEGS 64

/* A --set KEY may hold, outside quoted segments ("…" with \ escaping one
 * character, '…'), only A-Z a-z 0-9 _ - . space and tab. */
static bool key_chars(const char *k, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		char ch = k[i];
		if (ch == '"') {
			for (i++; i < n && k[i] != '"'; i++)
				if (k[i] == '\\')
					i++;
		} else if (ch == '\'') {
			for (i++; i < n && k[i] != '\''; i++)
				;
		} else if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
			     ch == '_' || ch == '-' || ch == '.' || ch == ' ' || ch == '\t')) {
			return false;
		}
	}
	return true;
}

static int apply_set(struct loader *ld, const char *arg)
{
	st_config *c = ld->c;
	const char *eq = strchr(arg, '=');
	st_buf m = {0};
	if (!eq) {
		st_seterr("--set %s: expected KEY=VALUE", arg);
		return -1;
	}
	size_t kn = (size_t)(eq - arg);
	const char *val = eq + 1;
	st_buf src = {0};
	st_toml_table *doc0, *doc1;
	st_toml_error err;
	seg segs[SET_MAX_SEGS];
	size_t n;
	st_buf_put(&src, arg, kn);
	st_buf_puts(&src, " = 0\n");
	if (!key_chars(arg, kn) || parse_kept(c->arena, src.p, src.n, &doc0, &err) < 0 ||
	    key_segments(doc0, segs, SET_MAX_SEGS, &n) < 0) {
		st_config_quote(&m, arg, kn);
		st_seterr("--set %s: invalid key %s", arg, m.p);
		st_buf_free(&m);
		st_buf_free(&src);
		return -1;
	}
	st_buf_reset(&src);
	st_buf_put(&src, arg, kn);
	st_buf_puts(&src, " = ");
	st_buf_puts(&src, val);
	st_buf_putc(&src, '\n');
	const st_toml_table *doc;
	if (parse_kept(c->arena, src.p, src.n, &doc1, &err) == 0 && chain_end(doc1, segs, n)) {
		doc = doc1;
	} else {
		/* not TOML: VALUE verbatim as a string */
		st_toml_kv *leaf = (st_toml_kv *)chain_end(doc0, segs, n);
		size_t vn = strlen(val);
		leaf->value.type = ST_TOML_STRING;
		leaf->value.u.str.p = st_arena_strndup(c->arena, val, vn);
		leaf->value.u.str.n = vn;
		doc = doc0;
	}
	st_buf_free(&src);
	layer L = {.c = c, .where = "--set", .source = "--set"};
	walk(&L, doc, "", 0);
	int rc = 0;
	if (L.n) {
		st_seterr("--set %s: %s", arg, L.d[0].msg);
		rc = -1;
	}
	for (size_t i = 0; i < L.n; i++)
		free(L.d[i].msg);
	free(L.d);
	return rc;
}

enum { LAYER_SYSTEM = 1, LAYER_USER = 2, LAYER_ENV = 4, LAYER_SET = 8, LAYER_ALL = 15 };

static void finish(st_config *c);

static int load(const st_config_opts *o, int layers, st_config **out)
{
	st_config *c = st_xcalloc(1, sizeof *c);
	c->arena = st_arena_new(16384);
	struct loader ld = {.c = c};
	/* defaults */
	{
		st_toml_table *doc;
		st_toml_error err;
		if (st_toml_parse(c->arena, (const char *)st_config_default_toml, st_config_default_toml_len, &doc,
				  &err) < 0)
			st_die("config: default-config.toml:%d:%d: %s", err.line, err.col, err.msg);
		layer L = {.c = c, .where = "default", .source = "default"};
		walk(&L, doc, "", 0);
		if (L.n)
			st_die("config: default-config.toml: %s", L.d[0].msg);
		free(L.d);
		add_file(&ld, "default", "(built in)", "loaded");
	}
	if (layers & LAYER_SYSTEM) {
		const char *dirs = getenv("XDG_CONFIG_DIRS");
		if (!dirs || !*dirs)
			dirs = "/etc/xdg";
		/* the first directory is the most important: apply the last first */
		size_t len = strlen(dirs);
		for (size_t end = len;;) {
			size_t start = end;
			while (start > 0 && dirs[start - 1] != ':')
				start--;
			if (end > start && dirs[start] == '/') {
				char *d = st_xstrndup(dirs + start, end - start);
				char *p = join_clean(d, "sting/config.toml");
				load_file(&ld, "system", p, false);
				free(p);
				free(d);
			}
			if (start == 0)
				break;
			end = start - 1;
		}
	}
	if (layers & LAYER_USER) {
		bool explicit;
		char *p = user_path(o, &explicit);
		if (p)
			load_file(&ld, "user", p, explicit);
		free(p);
	}
	if (layers & LAYER_ENV) {
		for (size_t i = 0; i < ST_ARRAY_LEN(env_keys); i++) {
			const char *v = getenv(env_keys[i].name);
			if (!v || !*v)
				continue;
			char *where = st_arena_alloc(c->arena, strlen(env_keys[i].name) + 2);
			where[0] = '$';
			strcpy(where + 1, env_keys[i].name);
			layer L = {.c = c, .where = where, .source = where};
			size_t vn = strlen(v);
			st_toml_value val = {.type = ST_TOML_STRING};
			val.u.str.p = st_arena_strndup(c->arena, v, vn);
			val.u.str.n = vn;
			set_key(&L, env_keys[i].key, &val, (st_toml_pos){0, 0});
			flush_layer(&ld, &L);
		}
	}
	int rc = 0;
	if ((layers & LAYER_SET) && o) {
		for (size_t i = 0; i < o->n_sets && rc == 0; i++)
			rc = apply_set(&ld, o->sets[i]);
	}
	if (ld.n_diags) {
		st_config_diag *d = st_arena_alloc(c->arena, ld.n_diags * sizeof *d);
		memcpy(d, ld.diags, ld.n_diags * sizeof *d);
		c->diags = d;
		c->n_diags = ld.n_diags;
	}
	struct st_config_file *f = st_arena_alloc(c->arena, ld.n_files * sizeof *f);
	memcpy(f, ld.files, ld.n_files * sizeof *f);
	c->files = f;
	c->n_files = ld.n_files;
	free(ld.diags);
	free(ld.files);
	if (rc < 0) {
		st_config_free(c);
		return -1;
	}
	finish(c);
	*out = c;
	return 0;
}

static const char *str_of(st_config *c, int key)
{
	const st_toml_value *v = &c->keys[key].value;
	return st_arena_strndup(c->arena, v->u.str.p, v->u.str.n);
}

/* A size key (validated on the way in) and its parsed bytes or percent. */
static const char *size_of(st_config *c, int key, int64_t *bytes, int *percent)
{
	const char *s = str_of(c, key);
	if (st_config_parse_size(s, bytes, percent) < 0)
		st_die("config: %s %s", keydefs[key].path, s);
	return s;
}

static void list_of(st_config *c, int key, st_config_list *l)
{
	const st_toml_array *a = c->keys[key].value.u.arr;
	const char **v = st_arena_alloc(c->arena, (a->n ? a->n : 1) * sizeof *v);
	for (size_t i = 0; i < a->n; i++)
		v[i] = st_arena_strndup(c->arena, a->items[i].u.str.p, a->items[i].u.str.n);
	*l = (st_config_list){v, a->n};
}

static void hook_of(st_config *c, int key, st_config_hook *h)
{
	const st_toml_value *v = &c->keys[key].value;
	if (!c->keys[key].source) {
		*h = (st_config_hook){0};
		return;
	}
	if (v->type == ST_TOML_STRING) {
		const char **a = st_arena_alloc(c->arena, sizeof *a);
		a[0] = st_arena_strndup(c->arena, v->u.str.p, v->u.str.n);
		*h = (st_config_hook){true, a, 1};
		return;
	}
	size_t n = v->u.arr->n;
	const char **a = st_arena_alloc(c->arena, (n ? n : 1) * sizeof *a);
	for (size_t i = 0; i < n; i++)
		a[i] = st_arena_strndup(c->arena, v->u.arr->items[i].u.str.p, v->u.arr->items[i].u.str.n);
	*h = (st_config_hook){true, a, n};
}

/* Typed fields from the merged values. */
static void finish(st_config *c)
{
	c->model = str_of(c, ST_CK_MODEL);
	c->agent.max_tokens = c->keys[ST_CK_AGENT_MAX_TOKENS].value.u.i;
	c->agent.bash_timeout = c->keys[ST_CK_AGENT_BASH_TIMEOUT].value.u.i;
	c->judge.enabled = c->keys[ST_CK_JUDGE_ENABLED].value.u.b;
	c->judge.model = str_of(c, ST_CK_JUDGE_MODEL);
	c->judge.spec_checks = c->keys[ST_CK_JUDGE_SPEC_CHECKS].value.u.b;
	c->judge.max_failures = c->keys[ST_CK_JUDGE_MAX_FAILURES].value.u.i;
	c->sandbox.enabled = c->keys[ST_CK_SANDBOX_ENABLED].value.u.b;
	c->sandbox.network = c->keys[ST_CK_SANDBOX_NETWORK].value.u.b;
	c->sandbox.size = size_of(c, ST_CK_SANDBOX_SIZE, &c->sandbox.size_bytes, &c->sandbox.size_percent);
	c->sandbox.root = str_of(c, ST_CK_SANDBOX_ROOT);
	c->sandbox.pool = c->keys[ST_CK_SANDBOX_POOL].value.u.i;
	c->sandbox.ram_budget =
	    size_of(c, ST_CK_SANDBOX_RAM_BUDGET, &c->sandbox.ram_budget_bytes, &c->sandbox.ram_budget_percent);
	c->env.alpine = str_of(c, ST_CK_ENV_ALPINE);
	c->env.mirror = str_of(c, ST_CK_ENV_MIRROR);
	list_of(c, ST_CK_ENV_REPOSITORIES, &c->env.repositories);
	list_of(c, ST_CK_ENV_PACKAGES, &c->env.packages);
	c->env.nix_cache = str_of(c, ST_CK_ENV_NIX_CACHE);
	list_of(c, ST_CK_ENV_NIX_KEYS, &c->env.nix_keys);
	c->env.store = str_of(c, ST_CK_ENV_STORE);
	c->env.ram_store_max =
	    size_of(c, ST_CK_ENV_RAM_STORE_MAX, &c->env.ram_store_max_bytes, &c->env.ram_store_max_percent);
	c->env.scripts = c->keys[ST_CK_ENV_SCRIPTS].value.u.b;
	list_of(c, ST_CK_ENV_HOST_PATHS, &c->env.host_paths);
	list_of(c, ST_CK_ENV_HOME_FILES, &c->env.home_files);
	c->env.user = str_of(c, ST_CK_ENV_USER);
	c->env.keep = c->keys[ST_CK_ENV_KEEP].value.u.i;
	c->env.index_ttl = c->keys[ST_CK_ENV_INDEX_TTL].value.u.i;
	c->providers.anthropic = str_of(c, ST_CK_ANTHROPIC_BASE_URL);
	c->providers.openai = str_of(c, ST_CK_OPENAI_BASE_URL);
	c->providers.codex = str_of(c, ST_CK_CODEX_BASE_URL);
	c->proxy.listen = str_of(c, ST_CK_PROXY_LISTEN);
	c->proxy.per_account = c->keys[ST_CK_PROXY_PER_ACCOUNT].value.u.i;
	c->history.size = c->keys[ST_CK_HISTORY_SIZE].value.u.i;
	for (int i = 0; i < ST_HOOK_SLOTS; i++)
		hook_of(c, ST_CK_HOOK_F1 + i, &c->slots[i]);
	for (int i = 0; i < ST_HOOK_EVENTS; i++)
		hook_of(c, ST_CK_HOOK_EVENT + i, &c->events[i]);
}

int st_config_load(const st_config_opts *o, st_config **out)
{
	return load(o, LAYER_ALL, out);
}

st_config *st_config_defaults(void)
{
	st_config *c;
	if (load(NULL, 0, &c) < 0)
		st_die("config: %s", st_errmsg());
	return c;
}

void st_config_free(st_config *c)
{
	if (!c)
		return;
	st_arena_free(c->arena);
	free(c);
}

/* ---- the process's configuration ---- */

static const st_config *current;
static st_config *defaults_only;
static pthread_once_t defaults_once = PTHREAD_ONCE_INIT;

static void make_defaults(void)
{
	defaults_only = st_config_defaults();
}

void st_config_set_current(const st_config *c)
{
	current = c;
}

const st_config *st_config_current(void)
{
	if (current)
		return current;
	pthread_once(&defaults_once, make_defaults);
	return defaults_only;
}

void st_config_print_diags(const st_config *c, void *file, bool color)
{
	FILE *f = file;
	for (size_t i = 0; i < c->n_diags; i++) {
		if (color)
			fprintf(f, "\x1b[%sm%s\x1b[0m\n", c->diags[i].warning ? "33" : "31", c->diags[i].line);
		else
			fprintf(f, "%s\n", c->diags[i].line);
	}
}

/* ---- global options ---- */

static st_config_opts remembered;

int st_config_args(int argc, char **argv, int *i, st_config_opts *o)
{
	*o = (st_config_opts){0};
	size_t cap = 0;
	while (*i < argc) {
		const char *a = argv[*i], *v;
		bool set;
		if (!strcmp(a, "--config") || !strcmp(a, "--set")) {
			set = a[2] == 's';
			if (*i + 1 >= argc) {
				st_seterr("flag needs an argument: %s", a);
				st_config_opts_free(o);
				return -1;
			}
			v = argv[*i + 1];
			*i += 2;
		} else if (!strncmp(a, "--config=", 9) || !strncmp(a, "--set=", 6)) {
			set = a[2] == 's';
			v = a + (set ? 6 : 9);
			*i += 1;
		} else {
			break;
		}
		if (!set) {
			o->file = v;
			continue;
		}
		if (o->n_sets == cap) {
			cap = cap ? 2 * cap : 4;
			o->sets = st_xrealloc(o->sets, cap * sizeof *o->sets);
		}
		o->sets[o->n_sets++] = v;
	}
	free(remembered.sets);
	remembered = *o;
	remembered.sets = NULL;
	if (o->n_sets) {
		remembered.sets = st_xmalloc(o->n_sets * sizeof *remembered.sets);
		memcpy(remembered.sets, o->sets, o->n_sets * sizeof *o->sets);
	}
	return 0;
}

void st_config_opts_free(st_config_opts *o)
{
	free(o->sets);
	*o = (st_config_opts){0};
}

const st_config_opts *st_config_options(void)
{
	return &remembered;
}

/* ---- sting config ---- */

static void show_value(st_buf *b, const st_toml_value *v)
{
	switch (v->type) {
	case ST_TOML_STRING: st_config_quote(b, v->u.str.p, v->u.str.n); break;
	case ST_TOML_INTEGER: st_buf_printf(b, "%lld", (long long)v->u.i); break;
	case ST_TOML_BOOL: st_buf_puts(b, v->u.b ? "true" : "false"); break;
	case ST_TOML_ARRAY:
		st_buf_putc(b, '[');
		for (size_t i = 0; i < v->u.arr->n; i++) {
			if (i)
				st_buf_puts(b, ", ");
			show_value(b, &v->u.arr->items[i]);
		}
		st_buf_putc(b, ']');
		break;
	default: break; /* no other type passes the checks */
	}
}

static void show_key(st_buf *b, const st_config *c, int key, const char *name)
{
	if (!c->keys[key].source)
		return;
	st_buf_printf(b, "%s = ", name);
	show_value(b, &c->keys[key].value);
	st_buf_printf(b, "  # %s\n", c->keys[key].source);
}

static void show_toml(const st_config *c, st_buf *b)
{
	static const struct {
		const char *header; /* NULL: the root table */
		int first, last;
	} tables[] = {
		{NULL, ST_CK_MODEL, ST_CK_MODEL},
		{"agent", ST_CK_AGENT_MAX_TOKENS, ST_CK_AGENT_BASH_TIMEOUT},
		{"judge", ST_CK_JUDGE_ENABLED, ST_CK_JUDGE_MAX_FAILURES},
		{"sandbox", ST_CK_SANDBOX_ENABLED, ST_CK_SANDBOX_RAM_BUDGET},
		{"env", ST_CK_ENV_ALPINE, ST_CK_ENV_INDEX_TTL},
		{"providers.anthropic", ST_CK_ANTHROPIC_BASE_URL, ST_CK_ANTHROPIC_BASE_URL},
		{"providers.openai", ST_CK_OPENAI_BASE_URL, ST_CK_OPENAI_BASE_URL},
		{"providers.codex", ST_CK_CODEX_BASE_URL, ST_CK_CODEX_BASE_URL},
		{"proxy", ST_CK_PROXY_LISTEN, ST_CK_PROXY_PER_ACCOUNT},
		{"history", ST_CK_HISTORY_SIZE, ST_CK_HISTORY_SIZE},
		{"hooks", ST_CK_HOOK_F1, ST_CK_HOOK_F1 + ST_HOOK_SLOTS - 1},
		{"hooks.on", ST_CK_HOOK_EVENT, ST_CK_HOOK_EVENT + ST_HOOK_EVENTS - 1},
	};
	for (size_t t = 0; t < ST_ARRAY_LEN(tables); t++) {
		if (tables[t].header)
			st_buf_printf(b, "\n[%s]\n", tables[t].header);
		size_t pl = tables[t].header ? strlen(tables[t].header) + 1 : 0;
		for (int k = tables[t].first; k <= tables[t].last; k++)
			show_key(b, c, k, keydefs[k].path + pl);
	}
}

/* The effective configuration as a TOML tree (for the tagged JSON). */
static st_toml_table *tree_table(st_arena *a, st_toml_table *t, const char *name, size_t n)
{
	for (size_t i = 0; i < t->n; i++)
		if (t->items[i].key_len == n && !memcmp(t->items[i].key, name, n))
			return t->items[i].value.u.tab;
	if (t->n == t->cap) {
		size_t cap = t->cap ? 2 * t->cap : 8;
		st_toml_kv *items = st_arena_alloc(a, cap * sizeof *items);
		if (t->n)
			memcpy(items, t->items, t->n * sizeof *items);
		t->items = items;
		t->cap = cap;
	}
	st_toml_kv *kv = &t->items[t->n++];
	kv->key = name;
	kv->key_len = n;
	kv->value.type = ST_TOML_TABLE;
	kv->value.u.tab = st_arena_alloc(a, sizeof(st_toml_table));
	return kv->value.u.tab;
}

static st_toml_table *tree_path(st_arena *a, st_toml_table *root, const char *path, const char **leaf)
{
	st_toml_table *t = root;
	for (;;) {
		size_t l = strcspn(path, ".");
		if (!path[l]) {
			*leaf = path;
			return t;
		}
		t = tree_table(a, t, path, l);
		path += l + 1;
	}
}

static void show_json(const st_config *c, st_buf *b)
{
	st_arena *a = st_arena_new(4096);
	st_toml_table *root = st_arena_alloc(a, sizeof *root);
	const char *leaf;
	static const char *const tables[] = {"agent.x",
					     "judge.x",
					     "sandbox.x",
					     "env.x",
					     "providers.anthropic.x",
					     "providers.openai.x",
					     "providers.codex.x",
					     "proxy.x",
					     "history.x",
					     "hooks.on.x"};
	/* every table of default-config.toml, even when empty */
	for (size_t i = 0; i < ST_ARRAY_LEN(tables); i++)
		tree_path(a, root, tables[i], &leaf);
	for (int k = 0; k < ST_CK_COUNT; k++) {
		if (!c->keys[k].source)
			continue;
		st_toml_table *t = tree_path(a, root, keydefs[k].path, &leaf);
		if (t->n == t->cap) {
			size_t cap = t->cap ? 2 * t->cap : 8;
			st_toml_kv *items = st_arena_alloc(a, cap * sizeof *items);
			if (t->n)
				memcpy(items, t->items, t->n * sizeof *items);
			t->items = items;
			t->cap = cap;
		}
		t->items[t->n++] = (st_toml_kv){leaf, strlen(leaf), {0, 0}, c->keys[k].value};
	}
	st_toml_tagged_json(root, b);
	st_buf_putc(b, '\n');
	st_arena_free(a);
}

static int config_usage(void)
{
	fputs("usage: sting config path|show [--json]|check [FILE]|init\n", stderr);
	return 2;
}

/* Load for a `sting config` subcommand; 2 after printing a --set problem. */
static int config_load(const st_config_opts *o, int layers, st_config **out)
{
	if (load(o, layers, out) < 0) {
		fprintf(stderr, "sting: %s\n", st_errmsg());
		return 2;
	}
	return 0;
}

static int mkdir_all(const char *dir)
{
	struct stat st;
	if (stat(dir, &st) == 0)
		return S_ISDIR(st.st_mode) ? 0 : (errno = ENOTDIR, -1);
	char *parent = st_xstrndup(dir, strlen(dir));
	char *slash = strrchr(parent, '/');
	int rc = 0;
	if (slash && slash != parent) {
		*slash = '\0';
		rc = mkdir_all(parent);
	}
	free(parent);
	if (rc == 0 && mkdir(dir, 0700) < 0 && errno != EEXIST)
		rc = -1;
	return rc;
}

static int config_init(const st_config_opts *o)
{
	st_config *c;
	int rc = config_load(o, LAYER_ALL, &c);
	if (rc)
		return rc;
	st_config_print_diags(c, stderr, false);
	st_config_free(c);
	char *path = st_config_user_path(o);
	if (!path) {
		fputs("sting: no user configuration file: $HOME is not set\n", stderr);
		return 1;
	}
	char *dir = st_xstrndup(path, strlen(path));
	char *slash = strrchr(dir, '/');
	rc = 0;
	if (slash && slash != dir) {
		*slash = '\0';
		if (mkdir_all(dir) < 0) {
			fprintf(stderr, "sting: %s: %s\n", dir, strerror(errno));
			rc = 1;
		}
	}
	free(dir);
	if (rc == 0) {
		int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
		if (fd < 0 && errno == EEXIST) {
			fprintf(stderr, "sting: %s exists\n", path);
			rc = 1;
		} else if (fd < 0) {
			fprintf(stderr, "sting: %s: %s\n", path, strerror(errno));
			rc = 1;
		} else {
			size_t off = 0;
			while (off < st_config_default_toml_len) {
				ssize_t w = write(fd, st_config_default_toml + off, st_config_default_toml_len - off);
				if (w < 0 && errno == EINTR)
					continue;
				if (w < 0)
					break;
				off += (size_t)w;
			}
			if (off < st_config_default_toml_len || close(fd) < 0) {
				fprintf(stderr, "sting: %s: %s\n", path, strerror(errno));
				rc = 1;
			} else {
				printf("%s\n", path);
			}
		}
	}
	free(path);
	return rc;
}

int cmd_config(int argc, char **argv)
{
	const st_config_opts *o = st_config_options();
	if (argc < 2)
		return config_usage();
	const char *sub = argv[1];
	st_config *c;
	int rc;
	if (!strcmp(sub, "path") && argc == 2) {
		if ((rc = config_load(o, LAYER_ALL, &c)))
			return rc;
		st_config_print_diags(c, stderr, false);
		for (size_t i = 0; i < c->n_files; i++)
			printf("%s\t%s\t%s\n", c->files[i].layer, c->files[i].path, c->files[i].state);
		st_config_free(c);
		return 0;
	}
	if (!strcmp(sub, "show") && (argc == 2 || (argc == 3 && !strcmp(argv[2], "--json")))) {
		if ((rc = config_load(o, LAYER_ALL, &c)))
			return rc;
		st_config_print_diags(c, stderr, false);
		st_buf b = {0};
		if (argc == 3)
			show_json(c, &b);
		else
			show_toml(c, &b);
		fwrite(b.p, 1, b.n, stdout);
		st_buf_free(&b);
		st_config_free(c);
		return fflush(stdout) ? 1 : 0;
	}
	if (!strcmp(sub, "check") && argc <= 3) {
		st_config_opts one = *o;
		int layers = LAYER_ALL;
		if (argc == 3) {
			one.file = argv[2];
			layers = LAYER_USER | LAYER_SET;
		}
		if ((rc = config_load(&one, layers, &c)))
			return rc;
		st_config_print_diags(c, stdout, false);
		rc = c->n_diags ? 1 : 0;
		st_config_free(c);
		return rc;
	}
	if (!strcmp(sub, "init") && argc == 2)
		return config_init(o);
	return config_usage();
}
