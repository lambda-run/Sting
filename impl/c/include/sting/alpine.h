/* alpine.h - the Alpine source of agent environments (spec/env.md
 * sections 3 and 7): repositories, index cache and verification, package
 * fetch, verification and extraction, installation and the build
 * pipeline. The apk database, dependency syntax, versions and solver are
 * in sting/apk.h. */
#ifndef STING_ALPINE_H
#define STING_ALPINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "sting/base.h"
#include "sting/config.h"
#include "sting/store.h"

#define ST_ALPINE_MAX_REPOS 32 /* APK_MAX_REPOS */
#define ST_ALPINE_MAX_TAGS 15  /* APK_MAX_TAGS - 1 */

/* ---- repositories (section 3.1) ---- */
typedef struct {
	char *tag; /* "@name", or NULL when untagged */
	bool ndx;  /* ndx: url is the index url; else v2: url is the base url */
	char *url; /* no trailing '/' */
} st_alpine_repo;

typedef struct {
	size_t index; /* element of env.repositories */
	char *msg;    /* spec/config.md wording, without the key path */
} st_alpine_repo_error;

/* Expands env.repositories into repositories in index order. Every bad
 * element is reported in *errs (then *repos is NULL); a whole-key problem
 * (count of repositories or tags) is *key_err. All outputs are malloc'd
 * and NULL/0 when absent; free with st_alpine_repos_free and
 * st_alpine_repo_errors_free / free(). */
void st_alpine_expand_repos(const char *const *elems, size_t n, const char *mirror, const char *release,
			    const char *arch, st_alpine_repo **repos, size_t *nrepos, st_alpine_repo_error **errs,
			    size_t *nerrs, char **key_err);
void st_alpine_repos_free(st_alpine_repo *r, size_t n);
void st_alpine_repo_errors_free(st_alpine_repo_error *e, size_t n);

/* A single word [a-z0-9][a-z0-9._-]* other than set, v2, v3, ndx. */
bool st_alpine_is_repo_name(const char *elem);
/* "v3.24" or "edge". */
void st_alpine_release_dir(st_buf *b, const char *release);
bool st_alpine_repo_local(const st_alpine_repo *r); /* file:// or absolute path */
void st_alpine_repo_index_url(st_buf *b, const st_alpine_repo *r, const char *arch);
void st_alpine_repo_package_url(st_buf *b, const st_alpine_repo *r, const char *arch, const char *name,
				const char *version);
/* etc/apk/repositories (section 3.7). */
void st_alpine_repositories_file(st_buf *b, const char *const *elems, size_t n, const char *mirror,
				 const char *release);
/* uname -m -> arch: 0, or -1 with st_err `unsupported architecture "m" (...)`. */
int st_alpine_arch(const char *machine, const char **arch);

/* Exactly one apk world dependency [!]name[@tag][op version]
 * (apk_blob_pull_dep with tags allowed), as `apk add` accepts it. */
bool st_alpine_world_dep_ok(const char *spec);

/* ---- the build pipeline (section 7) ---- */

/* `sting env build [PKG...]`: builds the world (env.packages + pkgs),
 * points ref at it and prints the report on out; errors on err
 * ("sting: env: <message>", or apk's solver output verbatim). Exit status
 * 0 or 1. */
int st_alpine_build(st_store *st, const st_config *conf, const char *ref, const char *const *pkgs, size_t npkgs,
		    FILE *out, FILE *err);
/* The env ref names, building it (report on report when not NULL) when
 * the ref is missing or its built env's inputs differ from conf (section
 * 8.4); an env with a parent is never rebuilt. 0 with id, or -1 with
 * st_err. */
int st_alpine_ensure(st_store *st, const st_config *conf, const char *ref, FILE *report, char id[65]);
/* Registers the "alpine" (and "nix") re-fetchers with the store (section
 * 2.8); idempotent. Call before loading or verifying envs. */
void st_alpine_register(void);

#endif
