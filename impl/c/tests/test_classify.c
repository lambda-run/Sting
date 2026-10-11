/* test_classify - every vector of spec/vectors/classify.tsv against
 * st_classify with the static environment declared by the file's "#!"
 * header (commands, aliases, functions, files). Run from the worktree root.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "sting/bash.h"
#include "sting/classify.h"

#define MAXN 256

typedef struct {
	char *commands[MAXN], *aliases[MAXN], *functions[MAXN];
	size_t nc, na, nf;
	char *paths[MAXN]; /* cleaned path */
	bool is_dir[MAXN], is_exec[MAXN];
	size_t np;
} static_env;

static bool has(char *const *l, size_t n, const char *s)
{
	for (size_t i = 0; i < n; i++)
		if (!strcmp(l[i], s))
			return true;
	return false;
}

/* path.Clean for the relative paths used by the vectors */
static void clean(const char *in, char *out, size_t cap)
{
	char tmp[1024];
	snprintf(tmp, sizeof tmp, "%s", in);
	char *parts[128];
	size_t np = 0;
	bool abs = tmp[0] == '/';
	char *sv;
	for (char *t = strtok_r(tmp, "/", &sv); t && np < 128; t = strtok_r(NULL, "/", &sv)) {
		if (!strcmp(t, "."))
			continue;
		if (!strcmp(t, "..") && np > 0 && strcmp(parts[np - 1], "..")) {
			np--;
			continue;
		}
		parts[np++] = t;
	}
	size_t o = 0;
	out[0] = 0;
	if (abs)
		o += (size_t)snprintf(out + o, cap - o, "/");
	for (size_t i = 0; i < np; i++)
		o += (size_t)snprintf(out + o, cap - o, "%s%s", i ? "/" : "", parts[i]);
	if (!out[0])
		snprintf(out, cap, ".");
}

static int find_path(const static_env *e, const char *p)
{
	char c[1024];
	clean(p, c, sizeof c);
	for (size_t i = 0; i < e->np; i++)
		if (!strcmp(e->paths[i], c))
			return (int)i;
	return -1;
}

static const char *const kw[] = {"!", "[[", "]]", "{", "}", "case", "coproc", "do", "done", "elif", "else",
				 "esac", "fi", "for", "function", "if", "in", "select", "then", "time",
				 "until", "while"};
static const char *const bi[] = {
	".", ":", "[", "alias", "bg", "bind", "break", "builtin", "caller", "cd", "command", "compgen",
	"complete", "compopt", "continue", "declare", "dirs", "disown", "echo", "enable", "eval", "exec",
	"exit", "export", "false", "fc", "fg", "getopts", "hash", "help", "history", "jobs", "kill", "let",
	"local", "logout", "mapfile", "popd", "printf", "pushd", "pwd", "read", "readarray", "readonly",
	"return", "set", "shift", "shopt", "source", "suspend", "test", "times", "trap", "true", "type",
	"typeset", "ulimit", "umask", "unalias", "unset", "wait"};

static st_cmd_kind s_command(void *ud, const char *name)
{
	static_env *e = ud;
	if (has(e->aliases, e->na, name))
		return ST_CMD_ALIAS;
	if (has((char *const *)kw, ST_ARRAY_LEN(kw), name))
		return ST_CMD_KEYWORD;
	if (has(e->functions, e->nf, name))
		return ST_CMD_FUNCTION;
	if (has((char *const *)bi, ST_ARRAY_LEN(bi), name))
		return ST_CMD_BUILTIN;
	if (has(e->commands, e->nc, name))
		return ST_CMD_FILE;
	return ST_CMD_NONE;
}

static bool s_executable(void *ud, const char *p)
{
	static_env *e = ud;
	int i = find_path(e, p);
	return i >= 0 && e->is_exec[i];
}

static void s_stat(void *ud, const char *p, bool *exists, bool *is_dir)
{
	static_env *e = ud;
	char c[1024];
	clean(p, c, sizeof c);
	if (!strcmp(c, ".")) {
		*exists = *is_dir = true;
		return;
	}
	int i = find_path(e, c);
	*exists = i >= 0;
	*is_dir = i >= 0 && e->is_dir[i];
}

static bool s_exists(void *ud, const char *p)
{
	bool ex, d;
	s_stat(ud, p, &ex, &d);
	return ex;
}

static void s_names(void *ud, const char *dir, bool (*each)(void *arg, const char *name), void *arg)
{
	static_env *e = ud;
	char d[1024];
	clean(*dir ? dir : ".", d, sizeof d);
	for (size_t i = 0; i < e->np; i++) {
		const char *p = e->paths[i];
		const char *slash = strrchr(p, '/');
		bool match = slash ? (strlen(d) == (size_t)(slash - p) && !strncmp(p, d, (size_t)(slash - p)))
				   : !strcmp(d, ".");
		if (match && !each(arg, slash ? slash + 1 : p))
			return;
	}
}

static bool s_glob(void *ud, const char *pattern)
{
	st_glob_fs fs = {ud, s_names, s_stat};
	return st_glob_matches(&fs, pattern);
}

static void split_into(char *val, char **dst, size_t *n)
{
	for (char *t = strtok(val, " "); t && *n < MAXN; t = strtok(NULL, " "))
		dst[(*n)++] = strdup(t);
}

static char *unescape(const char *s)
{
	char *o = malloc(strlen(s) + 1), *w = o;
	for (; *s; s++) {
		if (*s == '\\' && (s[1] == '\\' || s[1] == 'n' || s[1] == 't')) {
			s++;
			*w++ = *s == 'n' ? '\n' : *s == 't' ? '\t' : '\\';
		} else {
			*w++ = *s;
		}
	}
	*w = 0;
	return o;
}

/* Host env PATH cache: misses are cached, a new executable becomes visible
 * after st_host_env_update (forced re-stat) and the 4096-name cache wraps
 * without losing correctness. */
static int test_host_env(void)
{
	char dir[] = "/tmp/sting-classify-XXXXXX";
	if (!mkdtemp(dir)) {
		perror("mkdtemp");
		return 1;
	}
	int fails = 0;
	st_host_env *h = st_host_env_new();
	const char *fn[] = {"myfunc"}, *al[] = {"ll"};
	st_host_env_update(h, "/", dir, fn, 1, al, 1);
	const st_classify_env *e = st_host_env_iface(h);
#define CHECK(cond, what)                                                   \
	do {                                                                \
		if (!(cond)) {                                              \
			fprintf(stderr, "host env: %s\n", what);            \
			fails++;                                            \
		}                                                           \
	} while (0)
	CHECK(e->command(e->ud, "ll") == ST_CMD_ALIAS, "alias");
	CHECK(e->command(e->ud, "myfunc") == ST_CMD_FUNCTION, "function");
	CHECK(e->command(e->ud, "if") == ST_CMD_KEYWORD, "keyword");
	CHECK(e->command(e->ud, "cd") == ST_CMD_BUILTIN, "builtin");
	CHECK(e->command(e->ud, "frobtool") == ST_CMD_NONE, "missing before create");
	char path[256];
	snprintf(path, sizeof path, "%s/frobtool", dir);
	/* directory mtimes come from the coarse kernel clock: let it tick so the
	 * create is visible as a changed mtime */
	usleep(30000);
	FILE *f = fopen(path, "w");
	fputs("#!/bin/sh\n", f);
	fclose(f);
	chmod(path, 0755);
	/* within the stat interval the cached miss stands */
	CHECK(e->command(e->ud, "frobtool") == ST_CMD_NONE, "cached miss within interval");
	st_host_env_update(h, "/", dir, NULL, 0, NULL, 0);
	CHECK(e->command(e->ud, "frobtool") == ST_CMD_FILE, "found after update");
	CHECK(e->command(e->ud, "myfunc") == ST_CMD_NONE, "function dropped by update");
	/* overflow the name cache: every answer stays right */
	char name[32];
	for (int i = 0; i < 5000; i++) {
		snprintf(name, sizeof name, "nope%d", i);
		if (e->command(e->ud, name) != ST_CMD_NONE) {
			CHECK(0, "overflow miss");
			break;
		}
	}
	CHECK(e->command(e->ud, "frobtool") == ST_CMD_FILE, "found after cache wrap");
	snprintf(path, sizeof path, "%s/plain", dir);
	f = fopen(path, "w");
	fclose(f);
	CHECK(e->command(e->ud, "plain") == ST_CMD_NONE, "non-executable file");
	CHECK(e->exists(e->ud, path), "exists");
	CHECK(e->executable(e->ud, "frobtool") == false, "relative executable resolves against cwd /");
	snprintf(path, sizeof path, "%s/frobtool", dir);
	CHECK(e->executable(e->ud, path), "absolute executable");
	snprintf(path, sizeof path, "%s/frob*", dir);
	CHECK(e->glob_matches(e->ud, path), "glob match");
	snprintf(path, sizeof path, "%s/zz?", dir);
	CHECK(!e->glob_matches(e->ud, path), "glob no match");
#undef CHECK
	st_host_env_free(h);
	snprintf(path, sizeof path, "%s/frobtool", dir);
	unlink(path);
	snprintf(path, sizeof path, "%s/plain", dir);
	unlink(path);
	rmdir(dir);
	printf("host env: %s\n", fails ? "FAIL" : "ok");
	return fails != 0;
}

int main(void)
{
	if (test_host_env())
		return 1;
	FILE *f = fopen("../../spec/vectors/classify.tsv", "r");
	if (!f) {
		perror("../../spec/vectors/classify.tsv");
		return 1;
	}
	static static_env env;
	st_classify_env iface = {&env, s_command, s_executable, s_exists, s_glob};
	char *line = NULL;
	size_t cap = 0;
	ssize_t got;
	int lineno = 0, total = 0, failed = 0;
	while ((got = getline(&line, &cap, f)) >= 0) {
		lineno++;
		if (got && line[got - 1] == '\n')
			line[--got] = 0;
		if (!strncmp(line, "#!", 2)) {
			char *tab = strchr(line, '\t');
			if (!tab)
				continue;
			*tab = 0;
			char *key = line + 2, *val = tab + 1;
			if (!strcmp(key, "commands")) {
				split_into(val, env.commands, &env.nc);
			} else if (!strcmp(key, "aliases")) {
				split_into(val, env.aliases, &env.na);
			} else if (!strcmp(key, "functions")) {
				split_into(val, env.functions, &env.nf);
			} else if (!strcmp(key, "files")) {
				for (char *t = strtok(val, " "); t && env.np < MAXN; t = strtok(NULL, " ")) {
					size_t n = strlen(t);
					bool d = n && t[n - 1] == '/', x = n && t[n - 1] == '*';
					while (n && (t[n - 1] == '/' || t[n - 1] == '*'))
						t[--n] = 0;
					char c[1024];
					clean(t, c, sizeof c);
					env.paths[env.np] = strdup(c);
					env.is_dir[env.np] = d;
					env.is_exec[env.np] = x;
					env.np++;
				}
			} else {
				fprintf(stderr, "line %d: unknown header %s\n", lineno, key);
				return 1;
			}
			continue;
		}
		if (line[0] == '#' || line[0] == 0)
			continue;
		char *cols[5];
		int nc = 0;
		char *p = line;
		for (;;) {
			if (nc == 5)
				break;
			cols[nc++] = p;
			char *t = strchr(p, '\t');
			if (!t)
				break;
			*t = 0;
			p = t + 1;
		}
		if (nc != 4) {
			fprintf(stderr, "classify.tsv:%d: %d columns\n", lineno, nc);
			return 1;
		}
		char *in = unescape(cols[0]);
		st_arena *a = st_arena_new(1 << 14);
		st_route r;
		st_classify(a, in, strlen(in), NULL, &iface, &r);
		bool ok = !strcmp(r.route, cols[1]) && !strcmp(r.reason, cols[2]) &&
			  (!strcmp(cols[3], "*") || !strcmp(r.detail, cols[3]));
		total++;
		if (!ok) {
			failed++;
			fprintf(stderr, "classify.tsv:%d %s = %s/%s \"%s\", want %s/%s \"%s\"\n", lineno, cols[0], r.route,
				r.reason, r.detail, cols[1], cols[2], cols[3]);
		}
		st_arena_free(a);
		free(in);
	}
	free(line);
	fclose(f);
	printf("classify.tsv: %d/%d vectors pass\n", total - failed, total);
	if (total < 80) {
		fprintf(stderr, "only %d vectors\n", total);
		return 1;
	}
	return failed != 0;
}
