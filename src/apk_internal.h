/* apk_internal.h - the in-memory apk database shared by src/apk_*.c
 * (port of go/env/alpine/{index,dep,version,solver,commit,apktest}.go,
 * themselves literal ports of apk-tools v3.0.8). */
#ifndef STING_APK_INTERNAL_H
#define STING_APK_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "sting/apk.h"
#include "sting/base.h"

#define APK_NAME_HASH_BUCKETS 20000
#define APK_MAX_REPO_TAGS 16
#define APK_REPO_DB_INSTALLED (-1)
#define APK_REPO_CACHE_INSTALLED (-2)
#define APK_DEFAULT_PINNING_MASK 1

/* Solver flags (apk_solver.h). */
enum {
	APK_SOLVERF_UPGRADE = 0x0001,
	APK_SOLVERF_AVAILABLE = 0x0002,
	APK_SOLVERF_REINSTALL = 0x0004,
	APK_SOLVERF_LATEST = 0x0008,
	APK_SOLVERF_IGNORE_CONFLICT = 0x0010,
	APK_SOLVERF_INSTALLED = 0x0020,
	APK_SOLVERF_REMOVE = 0x0040,
};

/* apk_dep_analyze results and foreach match bits. */
enum {
	APK_DEP_IRRELEVANT = 0x01,
	APK_DEP_SATISFIES = 0x02,
	APK_DEP_CONFLICTS = 0x04,
	APK_FOREACH_NO_CONFLICTS = 0x08,
	APK_FOREACH_INSTALLED = 0x10,
	APK_FOREACH_MARKED = 0x20,
	APK_FOREACH_DEP = 0x80,
};
#define APK_FOREACH_GENID_MASK 0xffffff00u

/* A byte range (apk_blob_t); p == NULL is APK_BLOB_NULL. */
typedef struct {
	const char *p;
	size_t n;
} apk_blob;

static inline apk_blob apk_blob_str(const char *s) { return (apk_blob){s, strlen(s)}; }
static inline bool apk_blob_eq(apk_blob a, apk_blob b) { return a.n == b.n && (a.n == 0 || !memcmp(a.p, b.p, a.n)); }

struct apk_provider {
	st_apk_pkg *pkg;
	const char *version; /* "" = apk_atom_null */
};

struct apk_prov_vec {
	struct apk_provider *v;
	uint32_t n, cap;
};

struct apk_name_vec {
	st_apk_name **v;
	uint32_t n, cap;
};

/* Dependency arrays live in the database arena. */
struct apk_dep_vec {
	st_apk_dep *v;
	size_t n, cap;
};

struct apk_list_node {
	struct apk_list_node *prev, *next;
	st_apk_name *name;
};

struct apk_name_state {
	struct apk_provider chosen;
	struct apk_list_node dirty_list;
	struct apk_list_node unresolved_list;
	st_apk_name *installed_name;
	st_apk_pkg *installed_pkg;
	int32_t order_id;
	uint16_t requirers;
	int merge_depends;
	int merge_provides;
	bool seen, locked, changeset_processed, changeset_removed;
	bool reevaluate_deps, reevaluate_iif, has_iif, no_iif, has_options;
	bool reverse_deps_done, has_virtual_provides, has_auto_selectable;
	bool iif_needed, resolvenow;
};

struct apk_pkg_state {
	int conflicts;
	uint16_t pinning_allowed, pinning_preferred;
	uint16_t solver_flags, solver_flags_inheritable;
	bool seen, pkg_available, pkg_selectable, tag_ok, tag_preferred;
	bool dependencies_used, dependencies_merged, in_changeset;
	bool iif_triggered, iif_failed, error;
};

struct st_apk_name {
	const char *name;
	size_t len;
	st_apk_db *db;
	struct apk_prov_vec providers;

	struct apk_name_vec rdeps, riifs;
	bool rdeps_done, riifs_done;
	st_apk_pkg **rev_dep, **rev_iif;
	uint32_t nrev_dep, nrev_iif;

	bool is_dependency, solver_flags_set, has_repository_providers;
	int state_int;
	struct apk_name_state ss;

	uint32_t hash, hash_bucket, seq;
	int32_t hash_pos;
};

struct apk_ipkg {
	st_apk_pkg *pkg;
	int repository_tag;
	struct apk_dep_vec replaces;
	uint64_t replaces_priority;
	bool broken_files, broken_script, broken_xattr, sha256_160;
};

struct apk_digest {
	int alg;
	uint8_t len;
	uint8_t data[32];
};

struct st_apk_pkg {
	st_apk_name *name;
	const char *version, *arch, *license, *origin, *maintainer, *url, *description, *commit;
	const char *id_text;
	struct apk_dep_vec depends, install_if, provides;
	const char **tags;
	size_t ntags;
	uint64_t installed_size, size, build_time, provider_priority;
	uint32_t repos;
	struct apk_digest id;
	struct apk_ipkg *ipkg;
	/* Record: nrecord NUL-separated lines starting at record. */
	const char *record;
	uint32_t nrecord;

	bool uninstallable, cached_non_repository, cached;
	int layer;
	int filename_ndx;
	bool marked;
	uint32_t foreach_genid;
	int state_int;
	struct apk_pkg_state ss;
};

struct apk_repo {
	char *url;
	uint32_t tag_mask;
	bool is_remote;
};

struct apk_repo_tag {
	uint32_t allowed_repos;
	char *tag; /* with "@", "" for tag 0 */
};

/* Open-addressing string map (names, installed files and directories). */
struct apk_strmap_ent {
	const char *key;
	size_t len;
	uint32_t hash;
	void *val;
};
struct apk_strmap {
	struct apk_strmap_ent *v;
	size_t n, cap;
};

struct apk_pkgmap {
	st_apk_pkg **v;
	size_t n, cap;
};

struct st_apk_db {
	st_arena *arena;
	st_apk_name **names;
	size_t nnames, names_cap;
	struct apk_strmap name_index;
	struct apk_pkgmap packages;
	st_apk_pkg **pkgs;
	size_t npkgs, pkgs_cap;

	st_apk_dep *scratch;
	size_t scratch_cap;

	st_apk_name **by_pos;
	uint64_t *pos_bits;

	struct apk_ipkg **installed;
	size_t ninstalled, installed_cap;
	uint64_t installed_bytes;
	int installed_pkgs;
	struct apk_strmap dirs, files, dir_owners;

	struct apk_repo repos[32];
	int nrepos;
	struct apk_repo_tag repo_tags[APK_MAX_REPO_TAGS];
	int ntags;
	uint32_t available_repos, local_repos;
	char *arch;
	uint32_t active_layers;

	struct apk_dep_vec world;

	bool open_complete, compat_newfeatures, compat_notinstallable, compat_depversions;
	bool performing_preupgrade, force_broken_world, cache_active, permanent;
	uint32_t genid;
};

/* apk_out with apk_indent (print.c); out and err may be the same buffer. */
typedef struct {
	int verbosity;
	st_buf *out, *err;
	int width;
} apk_out;

void apk_msg(apk_out *o, const char *fmt, ...) ST_PRINTF(2, 3);
void apk_print(apk_out *o, const char *fmt, ...) ST_PRINTF(2, 3);
void apk_err(apk_out *o, const char *fmt, ...) ST_PRINTF(2, 3);
void apk_warn(apk_out *o, const char *fmt, ...) ST_PRINTF(2, 3);

struct apk_changeset {
	int num_install, num_remove, num_adjust, num_total_changes;
	st_apk_change *v;
	size_t n, cap;
};

/* ---- version.c ---- */
int apk_version_compare_blob(apk_blob a, apk_blob b, bool fuzzy);
int apk_version_result_mask(apk_blob op);
bool apk_version_validate_blob(apk_blob ver);
bool apk_version_match_blob(apk_blob a, int op, apk_blob b);

/* ---- dep.c ---- */
enum { CTYPE_HEXDIGIT, CTYPE_VERSION_SUFFIX, CTYPE_DEPENDENCY_COMPARER, CTYPE_DEPENDENCY_SEPARATOR };
apk_blob apk_blob_spn(apk_blob *b, int cls);
apk_blob apk_blob_cspn(apk_blob *b, int cls);
uint64_t apk_blob_pull_uint(apk_blob *b, int radix);
bool apk_pull_digest(apk_blob *b, struct apk_digest *d);
void apk_push_hash(const uint8_t *h, size_t n, st_buf *out);
bool apk_pull_dep(st_apk_db *db, apk_blob *b, bool allow_tag, st_apk_dep *dep);
int apk_pull_deps(st_apk_db *db, apk_blob b, struct apk_dep_vec *deps, bool allow_tag);
void apk_dep_vec_push(st_apk_db *db, struct apk_dep_vec *v, const st_apk_dep *d);
void apk_deps_add(st_apk_db *db, struct apk_dep_vec *v, const st_apk_dep *d);
void apk_deps_del(struct apk_dep_vec *v, st_apk_name *name);
static inline bool apk_dep_conflict(const st_apk_dep *d) { return d->op & ST_APK_VERSION_CONFLICT; }
bool apk_dep_is_provided(const st_apk_pkg *deppkg, const st_apk_dep *dep, const struct apk_provider *p);
bool apk_dep_is_materialized(const st_apk_dep *dep, const st_apk_pkg *pkg);
int apk_dep_analyze(const st_apk_pkg *deppkg, const st_apk_dep *dep, const st_apk_pkg *pkg);
void apk_sort_deps_by_name(st_apk_dep *deps, size_t n);
int apk_name_cmp_display(const st_apk_name *a, const st_apk_name *b);

/* ---- db.c ---- */
st_apk_name *apk_db_get_name(st_apk_db *db, const char *s, size_t n);
st_apk_name *apk_db_query_name(const st_apk_db *db, const char *s, size_t n);
int apk_db_get_tag_id(st_apk_db *db, apk_blob tag);
void apk_db_open_repository(st_apk_db *db, int i, bool network);
int apk_db_fdb_read(st_apk_db *db, const char *text, size_t len, int repo, int layer);
struct apk_name_vec *apk_name_rdepends(st_apk_name *n);
struct apk_name_vec *apk_name_rinstall_if(st_apk_name *n);
bool apk_db_arch_compatible(const st_apk_db *db, const char *arch);
void apk_pkg_tmpl_reset(st_apk_pkg *p, int layer);
struct apk_tmpl {
	st_apk_pkg pkg;
	bool has_name, has_version;
};
st_apk_pkg *apk_db_pkg_add(st_apk_db *db, struct apk_tmpl *t);
void *apk_arena_grow(st_apk_db *db, void *old, size_t oldn, size_t newn, size_t elem);
const char *apk_db_strdup(st_apk_db *db, const char *s, size_t n);
void *apk_strmap_get(const struct apk_strmap *m, const char *key, size_t len);
static inline uint32_t apk_pkg_available(const st_apk_db *db, const st_apk_pkg *p) { return p->repos & db->available_repos; }

/* ---- solver.c ---- */
void apk_solver_set_name_flags(st_apk_name *name, uint16_t flags, uint16_t inheritable);
int apk_solver_solve(st_apk_db *db, uint16_t flags, st_apk_dep *world, size_t nworld, struct apk_changeset *cs);
uint32_t apk_db_pinning_mask_repos(const st_apk_db *db, uint16_t mask);
uint32_t apk_foreach_genid(st_apk_db *db);
bool apk_pkg_match_genid(st_apk_pkg *pkg, uint32_t match);
typedef void (*apk_foreach_cb)(void *ctx, st_apk_pkg *pkg0, st_apk_dep *dep0, st_apk_pkg *pkg);
void apk_pkg_foreach_matching_dependency(st_apk_pkg *pkg, st_apk_dep *deps, size_t n, uint32_t match,
					 st_apk_pkg *mpkg, apk_foreach_cb cb, void *ctx);
void apk_pkg_foreach_reverse_dependency(st_apk_pkg *pkg, uint32_t match, apk_foreach_cb cb, void *ctx);
st_apk_pkg *apk_pkg_get_installed(st_apk_name *name);
int apk_pkg_version_compare(const st_apk_pkg *a, const st_apk_pkg *b);
int apk_pkg_cmp_display(const st_apk_pkg *a, const st_apk_pkg *b);
void apk_changeset_free(struct apk_changeset *cs);

/* ---- commit.c ---- */
int apk_db_check_world(st_apk_db *db, apk_out *out, st_apk_dep *world, size_t n);
int apk_commit_changeset(st_apk_db *db, apk_out *out, struct apk_changeset *cs, st_apk_dep *world, size_t n);
int apk_solver_commit(st_apk_db *db, apk_out *out, uint16_t flags, st_apk_dep *world, size_t n);
void apk_print_errors(st_apk_db *db, apk_out *out, struct apk_changeset *cs, st_apk_dep *world, size_t n);
/* PKG_VER_FMT into out. */
void apk_pkg_str(const st_apk_pkg *p, st_buf *out);

struct apk_indent {
	apk_out *out;
	bool err;
	int x, indent;
};
void apk_indent_group(struct apk_indent *i, int ind, const char *s);
void apk_indent_item(struct apk_indent *i, const char *s, size_t n);
void apk_indent_end(struct apk_indent *i);

#endif
