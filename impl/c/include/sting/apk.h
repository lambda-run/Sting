/* apk.h - apk-tools v3.0.8 package database, dependency syntax, version
 * comparison, solver and simulated commit (spec/env.md 3.5): a literal port
 * of AT/src/{version,package,database,solver,commit}.c as far as resolving
 * an Alpine world needs, plus the hidden conformance commands
 * `sting __apk-version` and `sting __apk-test FILE`.
 *
 * Every name, package and dependency array belongs to its database and
 * lives until st_apk_db_free(). Strings are NUL-terminated; a dependency or
 * provider without a version has version "" (apk_atom_null).
 */
#ifndef STING_APK_H
#define STING_APK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sting/base.h"

/* Version comparison results and dependency operator bits (apk_version.h). */
enum {
	ST_APK_VERSION_UNKNOWN = 0,
	ST_APK_VERSION_EQUAL = 1,
	ST_APK_VERSION_LESS = 2,
	ST_APK_VERSION_GREATER = 4,
	ST_APK_VERSION_FUZZY = 8,
	ST_APK_VERSION_CONFLICT = 16,
	ST_APK_DEPMASK_ANY = 7,
	ST_APK_DEPMASK_CHECKSUM = 6,
};

/* Error results of the dependency and index parsers (apk's error texts via
 * st_apk_strerror). */
enum {
	ST_APK_OK = 0,
	ST_APK_EDEPFORMAT = -1,   /* "dependency format is invalid" */
	ST_APK_EPKGVERSION = -2,  /* "package version is invalid" */
	ST_APK_EV2DB = -3,        /* "v2 database format error" */
	ST_APK_ETOOOLD = -4,      /* installed database field unknown (same text as EV2DB) */
};
const char *st_apk_strerror(int err);

/* Digest algorithms of a package identity (apk_crypto.h). */
enum { ST_APK_DIGEST_NONE, ST_APK_DIGEST_SHA1, ST_APK_DIGEST_SHA256, ST_APK_DIGEST_SHA256_160 };

typedef struct st_apk_db st_apk_db;
typedef struct st_apk_name st_apk_name;
typedef struct st_apk_pkg st_apk_pkg;

/* struct apk_dependency. */
typedef struct {
	st_apk_name *name;
	const char *version; /* "" = no version */
	int op;
	int repository_tag;
	int layer;
	bool broken;
} st_apk_dep;

/* ---- versions (AT/src/version.c) ---- */
int st_apk_version_compare(const char *a, const char *b); /* LESS, EQUAL or GREATER */
bool st_apk_version_match(const char *a, int op, const char *b);
bool st_apk_version_validate(const char *ver);
const char *st_apk_version_op_string(int op);
/* version_test_one of AT/test/unit/version_test.c on one line; the line
 * as reported is its first *trimmed_len bytes. */
bool st_apk_version_test_line(const char *line, size_t len, size_t *trimmed_len);

/* ---- database ---- */
st_apk_db *st_apk_db_new(const char *arch);
void st_apk_db_free(st_apk_db *db);
/* AddRepository: url with tag ("@x", "x", NULL or "" untagged); a URL
 * already present only gains the tag. Repository index, -1 beyond 32. */
int st_apk_db_add_repo(st_apk_db *db, const char *url, const char *tag, bool remote);
/* LoadRepositoryIndex: the APKINDEX text of repository repo (copied).
 * 0, or -1 with *err (malloc'd, may be NULL) = "v2 database format error". */
int st_apk_db_load_index(st_apk_db *db, int repo, const char *text, size_t len, char **err);

/* NUL-terminated lines, malloc'd as one block per element; free with
 * st_apk_lines_free. */
typedef struct {
	char **v;
	size_t n;
} st_apk_lines;
void st_apk_lines_free(st_apk_lines *l);

/* FinishOpen: reverse dependencies, open_complete; apk's warnings without
 * the "WARNING: " prefix. */
st_apk_lines st_apk_db_finish_open(st_apk_db *db);

/* TagName: "@name", "" for tag 0 or an unknown tag. */
const char *st_apk_db_tag_name(const st_apk_db *db, int tag);
/* The name record for s, NULL when no record mentions it. */
st_apk_name *st_apk_db_name(const st_apk_db *db, const char *s);
const char *st_apk_name_str(const st_apk_name *n);

/* struct apk_change. */
typedef struct {
	st_apk_pkg *old_pkg;
	st_apk_pkg *new_pkg;
	int old_repository_tag;
	int new_repository_tag;
	bool reinstall;
} st_apk_change;

typedef struct {
	st_apk_change *changes; /* install order; malloc'd */
	size_t nchanges;
	st_apk_dep *world;      /* world as apk writes it (sorted, tags); malloc'd */
	size_t nworld;
	st_apk_lines out;       /* apk's stdout, one line per element */
	st_apk_lines err;       /* apk's stderr */
	bool ok;
} st_apk_install_result;

/* InstallWorld: `apk add --initdb --no-cache WORLD...` into an empty root
 * over the repositories loaded into db (after st_apk_db_finish_open). */
void st_apk_install_world(st_apk_db *db, const char *const *world, size_t n, st_apk_install_result *res);
void st_apk_install_result_free(st_apk_install_result *res);

/* ---- dependencies ---- */
/* ParseDeps (apk_blob_pull_deps, no tags): *deps lives in db. Returns
 * ST_APK_OK, ST_APK_EDEPFORMAT or ST_APK_EPKGVERSION (deps still set). */
int st_apk_db_parse_deps(st_apk_db *db, const char *s, size_t len, st_apk_dep **deps, size_t *n);
/* ParseDep: exactly one dependency, nothing following, version valid. */
bool st_apk_db_parse_dep(st_apk_db *db, const char *s, bool allow_tag, st_apk_dep *dep);
/* ParseWorldDep: ST_APK_OK or ST_APK_EDEPFORMAT (also for "", spec/env.md 3.5). */
int st_apk_parse_world_dep(const char *s);
/* PushDep / PushDeps (apk_blob_push_dep[s]); db NULL omits tags. Appends. */
void st_apk_push_dep(const st_apk_db *db, const st_apk_dep *d, st_buf *out);
void st_apk_push_deps(const st_apk_db *db, const st_apk_dep *deps, size_t n, st_buf *out);
/* DEP_FMT: [!]name[op version]. Appends. */
void st_apk_dep_string(const st_apk_dep *d, st_buf *out);
/* WriteWorld: apk_deps_write_layer for the root layer (sorted by name,
 * one per line with tags, final "\n"). malloc'd. */
char *st_apk_write_world(const st_apk_db *db, const st_apk_dep *deps, size_t n);

/* DepIsMaterialized (apk_dep_is_materialized); pkg may be NULL. */
bool st_apk_dep_is_materialized(const st_apk_dep *dep, const st_apk_pkg *pkg);
/* murmur3_32 of AT/src/blob.c (apk's hash; names use seed 5381). */
uint32_t st_apk_murmur3(const char *s, size_t n, uint32_t seed);

/* ---- packages ---- */
const st_apk_name *st_apk_pkg_name(const st_apk_pkg *p);
const char *st_apk_pkg_name_str(const st_apk_pkg *p);
const char *st_apk_pkg_version(const st_apk_pkg *p);
const char *st_apk_pkg_arch(const st_apk_pkg *p);
const char *st_apk_pkg_origin(const st_apk_pkg *p);
const char *st_apk_pkg_description(const st_apk_pkg *p);
const char *st_apk_pkg_url(const st_apk_pkg *p);
const char *st_apk_pkg_license(const st_apk_pkg *p);
const char *st_apk_pkg_maintainer(const st_apk_pkg *p);
const char *st_apk_pkg_commit(const st_apk_pkg *p);
/* Identity: digest bytes (20 or 32) and algorithm; the raw C: value. */
const uint8_t *st_apk_pkg_identity(const st_apk_pkg *p, size_t *len, int *alg);
const char *st_apk_pkg_identity_text(const st_apk_pkg *p);
uint64_t st_apk_pkg_installed_size(const st_apk_pkg *p);
uint64_t st_apk_pkg_size(const st_apk_pkg *p);
uint64_t st_apk_pkg_build_time(const st_apk_pkg *p);
uint64_t st_apk_pkg_provider_priority(const st_apk_pkg *p);
uint32_t st_apk_pkg_repos(const st_apk_pkg *p);
const st_apk_dep *st_apk_pkg_depends(const st_apk_pkg *p, size_t *n);
const st_apk_dep *st_apk_pkg_provides(const st_apk_pkg *p, size_t *n);
const st_apk_dep *st_apk_pkg_install_if(const st_apk_pkg *p, size_t *n);
/* The raw index record lines in order (first record seen for the
 * identity): count, then iterate with prev = NULL for the first line. */
size_t st_apk_pkg_record_count(const st_apk_pkg *p);
const char *st_apk_pkg_record_next(const st_apk_pkg *p, const char *prev);

/* ParseRecord: one APKINDEX record's lines (no trailing empty line) as a
 * package of a private database; NULL when not a package. Free with
 * st_apk_record_free. */
st_apk_pkg *st_apk_parse_record(const char *const *lines, size_t n);
void st_apk_record_free(st_apk_pkg *p);
/* IndexHeader: apk_pkg_write_index_header plus the g: line. Appends. */
void st_apk_index_header(const st_apk_pkg *p, st_buf *out);

/* ---- hidden commands (go/cmd/sting/cmd_apk.go) ---- */
/* `sting __apk-test FILE`: prints apk's output on stdout; 0, 1, or 2 with
 * "sting: __apk-test: ..." on stderr. */
int st_apk_test_main(const char *file);
/* `sting __apk-version`: stdin lines; 0, 1, 2. */
int st_apk_version_main(void);

#endif
