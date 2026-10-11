/* rttest.h - an env-mode test configuration without network access (Go
 * sandbox/rt/rttest): a disk-tier store in a temporary $XDG_CACHE_HOME
 * whose ref default names a committed env (never rebuilt, spec/env.md
 * 8.4) holding the host's static busybox with every applet, bash with its
 * libraries, python3 (its standard library a read-only env.host_paths
 * entry) and a minimal /etc. Static functions; include once per test. */
#ifndef STING_TESTS_RTTEST_H
#define STING_TESTS_RTTEST_H

#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "sting/base.h"
#include "sting/config.h"
#include "sting/store.h"

/* "env" when STING_TEST_SANDBOX_ROOT=env asks tests to run their
 * sandboxes on an env, else "host". */
static const char *rttest_mode(void)
{
	const char *m = getenv("STING_TEST_SANDBOX_ROOT");
	return m && !strcmp(m, "env") ? "env" : "host";
}

/* Adds the staging directory's entries below rel to t, storing files. */
static int rttest_walk(st_store *st, st_tree *t, const char *root, const char *rel)
{
	char p[PATH_MAX];
	snprintf(p, sizeof p, "%s%s%s", root, *rel ? "/" : "", rel);
	DIR *d = opendir(p);
	if (!d)
		return -1;
	int rc = 0;
	for (struct dirent *de; rc == 0 && (de = readdir(d));) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		char r2[PATH_MAX], full[PATH_MAX + 8];
		snprintf(r2, sizeof r2, "%s%s%s", rel, *rel ? "/" : "", de->d_name);
		snprintf(full, sizeof full, "%s/%s", root, r2);
		struct stat s;
		if (lstat(full, &s) < 0) {
			rc = -1;
			break;
		}
		st_entry e = {.mode = s.st_mode & 07777, .path = r2};
		char target[PATH_MAX];
		if (S_ISDIR(s.st_mode)) {
			e.type = ST_ENT_DIR;
			st_tree_set(t, &e);
			rc = rttest_walk(st, t, root, r2);
		} else if (S_ISLNK(s.st_mode)) {
			ssize_t n = readlink(full, target, sizeof target - 1);
			if (n < 0) {
				rc = -1;
				break;
			}
			target[n] = '\0';
			e.type = ST_ENT_SYMLINK;
			e.mode = 0777;
			e.target = target;
			st_tree_set(t, &e);
		} else if (S_ISREG(s.st_mode)) {
			int fd = open(full, O_RDONLY | O_CLOEXEC);
			st_object o;
			if (fd < 0 || st_store_put_object_fd(st, ST_TIER_DISK, fd, e.mode, &o) < 0) {
				if (fd >= 0)
					close(fd);
				rc = -1;
				break;
			}
			close(fd);
			e.type = ST_ENT_FILE;
			e.size = o.size;
			memcpy(e.sum, o.sum, sizeof e.sum);
			st_tree_set(t, &e);
		}
	}
	closedir(d);
	return rc;
}

static int rttest_layer(st_store *st, const char *kind, const char *base, char id[65])
{
	st_manifest *m = st_manifest_new(ST_KIND_LAYER);
	const char *k[] = {kind}, *b[] = {base};
	st_manifest_add_meta(m, "kind", k, 1);
	st_manifest_add_meta(m, "base", b, 1);
	int rc = st_store_put_manifest(st, m, id);
	st_manifest_free(m);
	return rc;
}

static const char *rttest_pylib[1];

/* Builds the test store in cache_dir, sets $XDG_CACHE_HOME to it (for the
 * rest of the process) and points conf at it (sandbox.root = "env",
 * env.store = "disk", env.host_paths = the python library). 0 with the
 * committed env's id, 1 when the host lacks a static busybox or bash
 * (skip), -1 with a message on stderr. */
static int rttest_env(st_config *conf, const char *cache_dir, char id[65])
{
	if (system("command -v busybox >/dev/null && command -v bash >/dev/null && "
		   "ldd \"$(command -v busybox)\" 2>&1 | grep -q 'not a dynamic executable'") != 0)
		return 1;
	char stage[PATH_MAX], cmd[8192];
	snprintf(stage, sizeof stage, "%s/rttest-stage", cache_dir);
	/* python3 from the host when /usr/bin/python3 is /usr/bin/python3.X
	 * with /usr/lib/python3.X: the interpreter in the tree, its library a
	 * host path. */
	static char pylib[PATH_MAX];
	pylib[0] = '\0';
	char *py = realpath("/usr/bin/python3", NULL);
	struct stat s;
	if (py && !strncmp(py, "/usr/bin/python3.", 17)) {
		snprintf(pylib, sizeof pylib, "/usr/lib/%s", py + 9);
		if (stat(pylib, &s) < 0 || !S_ISDIR(s.st_mode))
			pylib[0] = '\0';
	}
	snprintf(cmd, sizeof cmd,
		 "set -e; T='%s'; rm -rf \"$T\"; mkdir -p \"$T/etc\" \"$T/bin\"; B=$(command -v busybox);"
		 "cp \"$B\" \"$T/bin/busybox\"; chmod 755 \"$T/bin/busybox\";"
		 "prog() { R=$(readlink -f \"$1\"); mkdir -p \"$T$(dirname \"$R\")\"; cp \"$R\" \"$T$R\"; chmod 755 \"$T$R\";"
		 " for f in $(ldd \"$R\" | grep -o '/[^ ]*'); do mkdir -p \"$T$(dirname \"$f\")\"; cp -L \"$f\" \"$T$f\";"
		 " chmod 755 \"$T$f\"; done; }; "
		 "prog \"$(command -v bash)\"; ln -sf \"$(readlink -f \"$(command -v bash)\")\" \"$T/bin/bash.tmp\";"
		 "for p in $(\"$B\" --list-full); do case $p in bin/busybox|bin/bash|usr/bin/python3) continue;; esac;"
		 " mkdir -p \"$T/$(dirname \"$p\")\"; [ -e \"$T/$p\" ] || [ -L \"$T/$p\" ] || ln -s /bin/busybox \"$T/$p\"; done;"
		 "mv -f \"$T/bin/bash.tmp\" \"$T/bin/bash\";"
		 "if [ -n '%s' ]; then prog '%s'; ln -sf \"$(basename '%s')\" \"$T/usr/bin/python3\"; fi;"
		 "printf 'root:x:0:0:root:/root:/bin/sh\\nnobody:x:65534:65534:nobody:/:/sbin/nologin\\n' > \"$T/etc/passwd\";"
		 "printf 'root:x:0:\\nnogroup:x:65534:\\n' > \"$T/etc/group\";"
		 "printf 'from the env tree\\n' > \"$T/etc/env-marker\"; chmod 644 \"$T\"/etc/*;"
		 "mkdir -p \"$T/root\" \"$T/tmp\" \"$T/var/tmp\" \"$T/home\" \"$T/dev\" \"$T/proc\";"
		 "chmod 700 \"$T/root\"; chmod 1777 \"$T/tmp\" \"$T/var/tmp\"; chmod 755 \"$T/var\" \"$T/home\" \"$T/dev\";"
		 "chmod 555 \"$T/proc\"",
		 stage, pylib[0] ? py : "", py ? py : "", py ? py : "");
	free(py);
	if (system(cmd) != 0) {
		fprintf(stderr, "rttest: staging the test env failed\n");
		return -1;
	}
	setenv("XDG_CACHE_HOME", cache_dir, 1);
	st_store_opts so = {.store = "disk", .keep = 5, .index_ttl = 3600};
	st_store *st = st_store_open(&so, stderr);
	if (!st) {
		fprintf(stderr, "rttest: %s\n", st_errmsg());
		return -1;
	}
	st_store_begin(st);
	st_tree *t = st_tree_new();
	int rc = rttest_walk(st, t, stage, "");
	char tree[65], scripts[65], parent[65], commit[65];
	st_manifest *tm = rc == 0 ? st_tree_manifest(t) : NULL;
	if (tm)
		rc = st_store_put_manifest(st, tm, tree);
	st_manifest_free(tm);
	st_tree_free(t);
	if (rc == 0)
		rc = rttest_layer(st, "scripts", tree, scripts);
	if (rc == 0) {
		const char *world[] = {"bash"};
		st_env e = {.arch = "x86_64", .alpine = "v3.24", .mirror = "https://example.invalid/alpine",
			    .world = world, .n_world = 1, .layer = scripts, .tree = tree};
		rc = st_store_put_env(st, &e, parent);
	}
	if (rc == 0)
		rc = rttest_layer(st, "commit", tree, commit);
	if (rc == 0) {
		st_env e = {.parent = parent, .layer = commit, .tree = tree};
		rc = st_store_put_env(st, &e, id);
	}
	if (rc == 0)
		rc = st_store_materialize(st, tree, ST_TIER_DISK, NULL);
	if (rc == 0) {
		int gen;
		bool changed;
		rc = st_store_update_ref(st, ST_DEFAULT_REF, id, "commit test", &gen, &changed);
	}
	st_store_end(st);
	if (rc < 0)
		fprintf(stderr, "rttest: %s\n", st_errmsg());
	if (st_store_close(st) < 0 && rc == 0) {
		fprintf(stderr, "rttest: %s\n", st_errmsg());
		rc = -1;
	}
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", stage);
	if (system(cmd) != 0)
		rc = -1;
	if (rc < 0)
		return -1;
	conf->sandbox.root = "env";
	conf->env.store = "disk";
	rttest_pylib[0] = pylib;
	conf->env.host_paths = (st_config_list){rttest_pylib, pylib[0] ? 1u : 0u};
	return 0;
}

#endif
