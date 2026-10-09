/* cmd_env.c - `sting env` (spec/env.md section 9): the dispatcher, usage
 * errors and the store commands ls, show, diff, rollback, gc and verify;
 * build calls the Alpine pipeline (src/alpine_build.c), run, shell and
 * commit the sandbox runtime. A port of the Go cmd/sting/cmd_env.go.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cmd.h"
#include "sting/alpine.h"
#include "sting/base.h"
#include "sting/config.h"
#include "sting/store.h"

static const char env_usage[] = "usage: sting env build [--name N] [PKG...] | ls | show ENV | diff A B | run [ENV] -- "
				"CMD [ARG...] | shell [ENV] | commit AGENT [NAME] | rollback NAME | gc | verify";

/* "sting: env: <message>", exit status 1. */
static int env_err(const char *msg)
{
	fflush(stdout);
	fprintf(stderr, "sting: env: %s\n", msg);
	return 1;
}

static int usage_err(void)
{
	fprintf(stderr, "%s\n", env_usage);
	return 2;
}

/* One line per ref: name, env id, generation, residency. */
static int env_ls(st_store *st, FILE *w)
{
	char **refs;
	size_t n;
	if (st_store_refs(st, &refs, &n) < 0)
		return -1;
	int rc = 0;
	for (size_t i = 0; i < n && rc == 0; i++) {
		char id[65];
		int r = st_store_ref(st, refs[i], id);
		if (r < 0) {
			rc = -1;
			break;
		}
		if (r == 0)
			continue;
		char gen[16] = "-";
		st_generation g;
		r = st_store_current(st, refs[i], &g);
		if (r < 0) {
			rc = -1;
			break;
		}
		if (r > 0)
			snprintf(gen, sizeof gen, "%d", g.n);
		const char *res = "-";
		st_env *e = st_store_env(st, id);
		if (e) {
			if (st_store_resident(st, ST_TIER_RAM, e->tree))
				res = "ram";
			else if (st_store_resident(st, ST_TIER_DISK, e->tree))
				res = "disk";
			st_env_free(e);
		}
		fprintf(w, "%s\t%s\t%s\t%s\n", refs[i], id, gen, res);
	}
	st_store_strv_free(refs, n);
	return rc;
}

/* The env object text, verbatim. */
static int env_show(st_store *st, const char *spec, FILE *w)
{
	char id[65];
	if (st_store_resolve(st, spec, id) < 0)
		return -1;
	char path[4096];
	snprintf(path, sizeof path, "%s/envs/%s", st_store_root(st, ST_TIER_DISK), id);
	FILE *f = fopen(path, "rb");
	if (!f && errno == ENOENT) {
		st_seterr("env %s is missing", id);
		return -1;
	}
	if (!f) {
		char b[128];
		snprintf(b, sizeof b, "%s", strerror(errno));
		for (char *p = b; *p; p++)
			if (*p >= 'A' && *p <= 'Z')
				*p = (char)(*p - 'A' + 'a');
		st_seterr("open %s: %s", path, b);
		return -1;
	}
	char buf[8192];
	size_t r;
	while ((r = fread(buf, 1, sizeof buf, f)) > 0)
		fwrite(buf, 1, r, w);
	fclose(f);
	return 0;
}

static int cmp_str(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

/* The package labels of an env (of its first built ancestor when it was
 * committed), sorted and without duplicates; *n set; NULL on error. */
static char **pkg_labels(st_store *st, const st_env *e0, size_t *n)
{
	st_env *own = NULL;
	const st_env *e = e0;
	while (st_env_committed(e)) {
		st_env *p = st_store_env(st, e->parent);
		st_env_free(own);
		if (!p)
			return NULL;
		own = p;
		e = p;
	}
	char **v = st_xcalloc(e->n_pkgs + 1, sizeof *v);
	size_t k = 0;
	for (size_t i = 0; i < e->n_pkgs; i++)
		v[k++] = st_xstrndup(e->pkgs[i].label, strlen(e->pkgs[i].label));
	st_env_free(own);
	if (k)
		qsort(v, k, sizeof *v, cmp_str);
	size_t u = 0;
	for (size_t i = 0; i < k; i++) {
		if (u && !strcmp(v[u - 1], v[i])) {
			free(v[i]);
			continue;
		}
		v[u++] = v[i];
	}
	*n = u;
	return v;
}

static bool has_label(char **v, size_t n, const char *l)
{
	return bsearch(&l, v, n, sizeof *v, cmp_str) != NULL;
}

/* The package and tree differences of two envs. */
static int env_diff(st_store *st, const char *a, const char *b, FILE *w)
{
	const char *specs[2] = {a, b};
	st_env *envs[2] = {0};
	st_manifest *trees[2] = {0};
	char **labels[2] = {0};
	size_t nl[2] = {0};
	int rc = -1;
	for (int i = 0; i < 2; i++) {
		char id[65];
		if (st_store_resolve(st, specs[i], id) < 0)
			goto out;
		if (!(envs[i] = st_store_env(st, id)))
			goto out;
		if (!(labels[i] = pkg_labels(st, envs[i], &nl[i])))
			goto out;
		if (!(trees[i] = st_store_tree_manifest(st, envs[i]->tree)))
			goto out;
	}
	st_buf out = {0};
	static const char signs[2] = {'-', '+'};
	for (int i = 0; i < 2; i++)
		for (size_t j = 0; j < nl[i]; j++)
			if (!has_label(labels[1 - i], nl[1 - i], labels[i][j]))
				st_buf_printf(&out, "%cpkg %s\n", signs[i], labels[i][j]);
	st_tree_change *c;
	size_t n = st_diff_trees(trees[0], trees[1], &c);
	for (size_t i = 0; i < n; i++) {
		st_buf_putc(&out, c[i].op);
		st_buf_putc(&out, ' ');
		st_esc(&out, c[i].path, strlen(c[i].path));
		st_buf_putc(&out, '\n');
	}
	free(c);
	if (out.n)
		fwrite(out.p, 1, out.n, w);
	st_buf_free(&out);
	rc = 0;
out:
	for (int i = 0; i < 2; i++) {
		st_env_free(envs[i]);
		st_manifest_free(trees[i]);
		if (labels[i])
			st_store_strv_free(labels[i], nl[i]);
	}
	return rc;
}

/* ls, show, diff, rollback, gc and verify on an open store. */
static int store_command(st_store *st, const char *sub, char **args, FILE *w)
{
	int rc = 0;
	if (!strcmp(sub, "ls")) {
		rc = env_ls(st, w);
	} else if (!strcmp(sub, "show")) {
		rc = env_show(st, args[0], w);
	} else if (!strcmp(sub, "diff")) {
		rc = env_diff(st, args[0], args[1], w);
	} else if (!strcmp(sub, "rollback")) {
		int gen;
		char id[65];
		rc = st_store_rollback(st, args[0], &gen, id);
		if (rc == 0)
			fprintf(w, "%s %s (generation %d)\n", args[0], id, gen);
	} else if (!strcmp(sub, "gc")) {
		rc = st_store_gc(st, w);
	} else if (!strcmp(sub, "verify")) {
		int problems = 0;
		rc = st_store_verify(st, w, &problems);
		if (rc == 0 && problems > 0)
			return 1;
	}
	if (rc < 0)
		return env_err(st_errmsg());
	return 0;
}

static int env_build(const st_config *conf, int argc, char **argv)
{
	const char *name = ST_DEFAULT_REF;
	int i = 0;
	if (argc > 0 && (!strcmp(argv[0], "--name") || !strncmp(argv[0], "--name=", 7))) {
		if (argv[0][6] == '=') {
			name = argv[0] + 7;
			i = 1;
		} else {
			if (argc < 2)
				return usage_err();
			name = argv[1];
			i = 2;
		}
	}
	for (int j = i; j < argc; j++)
		if (argv[j][0] == '-')
			return usage_err();
	if (st_valid_ref_name(name) < 0)
		return env_err(st_errmsg());
	st_store_opts o;
	st_store_opts_from_config(conf, &o);
	st_store *st = st_store_open(&o, stderr);
	if (!st)
		return env_err(st_errmsg());
	int status = st_alpine_build(st, conf, name, (const char *const *)(argv + i), (size_t)(argc - i), stdout,
				     stderr);
	fflush(stdout);
	if (st_store_close(st) < 0 && status == 0)
		return env_err(st_errmsg());
	return status;
}

/* Runs a subcommand with the loaded configuration. */
static int dispatch(const st_config *conf, int argc, char **argv)
{
	const char *sub = argv[0];
	char **rest = argv + 1;
	int n = argc - 1;
	if (!strcmp(sub, "build"))
		return env_build(conf, n, rest);
	if (!strcmp(sub, "run")) {
		const char *env = NULL;
		if (n > 0 && strcmp(rest[0], "--")) {
			env = rest[0];
			rest++;
			n--;
		}
		if (n < 2 || strcmp(rest[0], "--"))
			return usage_err();
		if (!st_env_run)
			return env_err("env run is not built into this binary");
		return st_env_run(conf, env, n - 1, rest + 1);
	}
	if (!strcmp(sub, "shell")) {
		if (n > 1)
			return usage_err();
		if (!st_env_shell)
			return env_err("env shell is not built into this binary");
		return st_env_shell(conf, n == 1 ? rest[0] : NULL);
	}
	if (!strcmp(sub, "commit")) {
		if (n < 1 || n > 2)
			return usage_err();
		if (!st_env_commit)
			return env_err("env commit is not built into this binary");
		return st_env_commit(conf, rest[0], n == 2 ? rest[1] : NULL);
	}
	int want;
	if (!strcmp(sub, "ls") || !strcmp(sub, "gc") || !strcmp(sub, "verify"))
		want = 0;
	else if (!strcmp(sub, "show") || !strcmp(sub, "rollback"))
		want = 1;
	else if (!strcmp(sub, "diff"))
		want = 2;
	else
		return usage_err();
	if (n != want)
		return usage_err();
	st_store_opts o;
	st_store_opts_from_config(conf, &o);
	st_store *st = st_store_open(&o, stderr);
	if (!st)
		return env_err(st_errmsg());
	int status = store_command(st, sub, rest, stdout);
	fflush(stdout);
	if (st_store_close(st) < 0 && status == 0)
		return env_err(st_errmsg());
	return status;
}

int cmd_env(int argc, char **argv)
{
	if (argc < 2)
		return usage_err();
	st_config *conf;
	if (st_config_load(st_config_options(), &conf) < 0) {
		fprintf(stderr, "sting: %s\n", st_errmsg());
		return 2;
	}
	st_config_print_diags(conf, stderr, false);
	st_config_set_current(conf);
	int status = dispatch(conf, argc - 1, argv + 1);
	st_config_set_current(NULL);
	st_config_free(conf);
	return status;
}
