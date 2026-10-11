/* store.h - the content-addressed environment store (spec/env.md section
 * 2). Implemented in src/store.c; mirrors the Go package env/store, and
 * the on-disk format is shared with the Go build.
 *
 * Objects, package/layer/tree manifests, env objects, lookup keys, refs
 * with generations, materialized hardlink farms, the RAM and disk tiers,
 * temp roots, write-behind, gc and verify. Every st_store function is
 * safe to call from several threads at once.
 *
 * Errors follow base.h: -1 (or NULL) after st_seterr(). Functions that
 * look something up return 1 found, 0 absent, -1 error.
 */
#ifndef STING_STORE_H
#define STING_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "sting/base.h"

/* ---- text helpers (section 2.4 and the notation of spec/env.md) ---- */

#define ST_FMT_MAX 32
/* fmtsize(n): "n B" below 1024, else one truncated decimal of the largest
 * unit (KiB, MiB, GiB, TiB) not exceeding n. Returns out. */
const char *st_fmtsize(int64_t n, char out[ST_FMT_MAX]);
/* Microseconds as "<ms>.<d> ms" (truncated). Returns out. */
const char *st_fmtduration(int64_t us, char out[ST_FMT_MAX]);

/* esc(): appends s[0..n) with every byte <= 0x20, 0x7f and '%' as %XX
 * (uppercase hex). */
void st_esc(st_buf *b, const char *s, size_t n);
/* Reverses st_esc, accepting only its canonical output; appends to b.
 * -1 (no st_err) when s is not canonical. */
int st_unesc(st_buf *b, const char *s, size_t n);

/* Lowercase hex of p[0..n) into out (2n+1 bytes, NUL-terminated). */
void st_hex(const uint8_t *p, size_t n, char *out);
/* Id = lowercase hex SHA-256 of text (dies if libcrypto is unusable). */
void st_text_id(const void *text, size_t n, char out[65]);
/* 64 lowercase hex digits. */
bool st_valid_id(const char *s);
/* A manifest PATH: not empty, no leading or trailing '/', no empty, "."
 * or ".." component. */
bool st_valid_path(const char *p);
/* Ref names (section 2.9): -1 with st_err `"<name>" is not a valid
 * environment name`. */
int st_valid_ref_name(const char *name);
/* <D> of section 2.1: 16 hex of SHA-256(disk tier path). */
void st_ram_name(const char *disk_dir, char out[17]);
/* "<64 hex>-<MODE>" (MODE 4 octal digits). */
#define ST_OBJNAME_MAX 70
void st_object_name(const uint8_t sum[32], uint32_t mode, char out[ST_OBJNAME_MAX]);

/* ---- manifests (sections 2.4, 2.5) ---- */

typedef enum {
	ST_KIND_PKG,
	ST_KIND_LAYER,
	ST_KIND_TREE,
} st_manifest_kind;

#define ST_ENT_DIR 'd'
#define ST_ENT_FILE 'f'
#define ST_ENT_SYMLINK 'l'
#define ST_ENT_WHITEOUT 'w'
#define ST_ENT_OPAQUE 'o'

/* One entry line; path and target unescaped, NUL-terminated. size and
 * sum are used by 'f' entries only, target by 'l' entries only. */
typedef struct {
	char type;
	uint32_t mode;
	int64_t size;
	uint8_t sum[32];
	const char *path;
	const char *target;
} st_entry;

/* One metadata line: key, then unescaped fields. */
typedef struct {
	const char *key;
	const char **fields;
	size_t n;
} st_meta;

/* A package, layer or tree manifest. Strings live in the manifest's
 * arena; read the arrays directly, add through the functions below. */
typedef struct {
	st_manifest_kind kind;
	st_meta *meta;
	size_t n_meta;
	st_entry *ent;
	size_t n_ent;
	/* private */
	size_t cap_meta, cap_ent;
	st_arena *arena;
} st_manifest;

st_manifest *st_manifest_new(st_manifest_kind kind);
void st_manifest_free(st_manifest *m);
/* Copies key and fields. */
void st_manifest_add_meta(st_manifest *m, const char *key, const char *const *fields, size_t n);
/* Copies e (path and target into the arena); returns the stored entry
 * (valid until the next add). */
st_entry *st_manifest_add(st_manifest *m, const st_entry *e);
/* Fields of the first metadata line with key; NULL when absent. */
const char *const *st_manifest_get(const st_manifest *m, const char *key, size_t *n);
/* Stable sort of the entries by path bytes. */
void st_manifest_sort(st_manifest *m);
/* Sorts, checks the rules of section 2.4 and appends the canonical text. */
int st_manifest_encode(st_manifest *m, st_buf *out);
/* Encodes and computes the id (out[65]); text optional (may be NULL). */
int st_manifest_id(st_manifest *m, char id[65]);
/* Parses canonical text; NULL with st_err otherwise. */
st_manifest *st_manifest_parse(const char *text, size_t n);

/* The distinct objects of a manifest (its 'f' entries, then for package
 * manifests its script objects as mode 0755) in order; *n set; free()
 * the array (entries point into m). */
st_entry *st_manifest_objects(const st_manifest *m, size_t *n);

/* A root held as entries: manifests are applied to it (section 2.5). */
typedef struct st_tree st_tree;
st_tree *st_tree_new(void);
st_tree *st_tree_from_manifest(const st_manifest *m); /* NULL with st_err */
void st_tree_free(st_tree *t);
size_t st_tree_len(const st_tree *t);                   /* root not counted */
const st_entry *st_tree_get(const st_tree *t, const char *path);
/* Sets a d, f or l entry: replaces whatever was there (a subtree when the
 * type changes; a directory staying a directory keeps its contents and
 * takes the new mode); missing ancestors become d 0755. */
void st_tree_set(st_tree *t, const st_entry *e);
void st_tree_remove(st_tree *t, const char *path);     /* path and subtree */
/* w removes, o empties and sets a directory, d/f/l set (entry order). */
int st_tree_apply(st_tree *t, const st_manifest *m);
/* The complete tree manifest, sorted. */
st_manifest *st_tree_manifest(const st_tree *t);

/* A tree difference line: 'A' (only in b), 'D' (only in a), 'M'. */
typedef struct {
	char op;
	const char *path; /* points into a or b */
} st_tree_change;
/* Compares two sorted tree manifests; *out malloc'd (free()). */
size_t st_diff_trees(const st_manifest *a, const st_manifest *b, st_tree_change **out);

/* ---- env objects ---- */

typedef struct {
	const char *tag;  /* "@tag" or "-" */
	const char *type; /* "v2" or "ndx" */
	const char *url;
} st_env_repo;

typedef struct {
	const char *id;
	const char *label;
} st_pkgref;

/* A built env has no parent; a committed env has only parent, layer and
 * tree. Fields are borrowed when the caller fills the struct; a parsed
 * env owns them (st_env_free). */
typedef struct {
	const char *arch, *alpine, *mirror;
	const st_env_repo *repos;
	size_t n_repos;
	const char *const *world;
	size_t n_world;
	bool scripts;
	const char *nix_cache; /* NULL or "" = no nix-cache line */
	const st_pkgref *pkgs;
	size_t n_pkgs;
	const char *parent; /* NULL or "" = built */
	const char *layer, *tree;
	/* private */
	st_arena *arena;
} st_env;

bool st_env_committed(const st_env *e);
/* Appends the env text; -1 when layer/tree/parent/pkg ids are invalid. */
int st_env_encode(const st_env *e, st_buf *out);
/* Build key: SHA-256 of the text without layer and tree (section 2.6). */
void st_env_build_key(const st_env *e, char out[65]);
st_env *st_env_parse(const char *text, size_t n); /* canonical only */
void st_env_free(st_env *e);

/* ---- the store ---- */

typedef enum {
	ST_TIER_DISK = 0,
	ST_TIER_RAM = 1,
} st_tier;

const char *st_tier_name(st_tier t); /* "disk", "ram" */

/* The [env] values the store uses. Strings are copied by st_store_open. */
typedef struct {
	const char *store;            /* "ram" or "disk" */
	int64_t ram_store_max_bytes;  /* env.ram_store_max: bytes, or */
	int ram_store_max_percent;    /* a percentage of MemTotal */
	int keep;                     /* generations per ref kept by gc */
	int index_ttl;                /* seconds a cache/ entry is kept by gc */
	const char *nix_cache;
	const char *const *nix_keys;
	size_t n_nix_keys;
} st_store_opts;

typedef struct st_store st_store;

/* $XDG_CACHE_HOME/sting/store (else $HOME/.cache/...), appended to out.
 * -1 with st_err "$HOME is not set". */
int st_store_disk_dir(st_buf *out);
/* The RAM tier for disk_dir (section 2.1): 0 with out filled, or -1 with
 * the two reasons (static strings) why neither location is usable. */
int st_store_ram_dir(const char *disk_dir, st_buf *out, const char **why_run, const char **why_shm);
/* MemTotal of /proc/meminfo in bytes. */
int st_mem_total(int64_t *out);

/* Opens (creating) the tiers. With store = "ram" and no usable tmpfs it
 * prints the notice of section 2.1 on warn once per process. */
st_store *st_store_open(const st_store_opts *o, FILE *warn);
/* Waits for the write-behind, releases everything; returns the first
 * write-behind error (-1 with st_err) or 0. */
int st_store_close(st_store *s);

bool st_store_has_ram(const st_store *s);
struct st_config;
/* The store's options from the [env] table (Go rt.StoreOptions); the
 * strings stay owned by c. */
void st_store_opts_from_config(const struct st_config *c, st_store_opts *o);

const char *st_store_root(const st_store *s, st_tier t); /* NULL when absent */
st_tier st_store_write_tier(const st_store *s);          /* RAM when present */
const st_store_opts *st_store_options(const st_store *s);
/* The objects/ directory fd of a tier (-1 when absent); owned by s. */
int st_store_objects_fd(const st_store *s, st_tier t);

/* Shared store lock of every tier, refcounted within the process: hold it
 * across a multi-step publish so gc cannot sweep what is not referenced
 * yet. */
void st_store_begin(st_store *s);
void st_store_end(st_store *s);

/* The disk tier's cache/ directory. */
const char *st_store_cache_dir(const st_store *s);
/* Writes cache/<rel> through tmp/ (fsync, atomic rename replacing an
 * older version); missing parent directories are created. */
int st_store_write_cache(st_store *s, const char *rel, const void *data, size_t n);
/* A fresh (not created) staging path "<tier>/tmp/<pid>-<starttime>-<16
 * hex>[-<purpose>]" (malloc'd). */
char *st_store_temp_path(st_store *s, st_tier t, const char *purpose);
/* logs/<env id>.log in the disk tier (malloc'd). */
char *st_store_log_path(st_store *s, const char *env_id);
/* Moves tmp (written in the disk tier's tmp/) to logs/<env id>.log; an
 * existing log is kept. */
int st_store_publish_log(st_store *s, const char *env_id, const char *tmp);

/* objects/<2 hex>/<62 hex>-<MODE> of a tier (malloc'd). */
char *st_store_object_path(st_store *s, st_tier t, const uint8_t sum[32], uint32_t mode);
/* Whether some tier has the object; *where = the tier (RAM first). */
bool st_store_has_object(st_store *s, const uint8_t sum[32], uint32_t mode, st_tier *where);

/* A stored object: content SHA-256, size, mode, and whether this call
 * created it in the tier. */
typedef struct {
	uint8_t sum[32];
	int64_t size;
	uint32_t mode;
	bool created;
} st_object;

/* Streaming object writer: content is hashed as it is written; commit
 * places it with RENAME_NOREPLACE (an existing object is kept) and queues
 * a new RAM object for write-behind. A disk-tier object is durable when
 * commit returns: one syncfs, shared with every disk-tier writer that
 * queued meanwhile, precedes the rename (no fsync per object). Writers
 * are independent: several threads may each use their own. */
typedef struct st_objw st_objw;
st_objw *st_objw_begin(st_store *s, st_tier t, uint32_t mode); /* NULL with st_err */
int st_objw_write(st_objw *w, const void *p, size_t n);
int st_objw_commit(st_objw *w, st_object *out); /* frees w */
void st_objw_abort(st_objw *w);                  /* frees w */
/* One-call forms: in-memory content, or everything readable from fd. */
int st_store_put_object(st_store *s, st_tier t, const void *p, size_t n, uint32_t mode, st_object *out);
int st_store_put_object_fd(st_store *s, st_tier t, int fd, uint32_t mode, st_object *out);

/* A batch of object writes into one tier, published together: in the
 * disk tier its objects stay in tmp/ until st_batch_commit, which makes
 * them durable with one (shared) syncfs and renames them, so a package
 * costs one syncfs instead of one fsync per file; manifests naming them
 * must be published after the commit. In the RAM tier objects are
 * published at once. A batch holds the shared store lock until commit or
 * abort; several threads may put into one batch. Puts report created =
 * false; the commit counts the objects (and bytes) the batch created. */
typedef struct st_batch st_batch;
st_batch *st_store_batch(st_store *s, st_tier t); /* NULL with st_err */
st_objw *st_batch_objw(st_batch *b, uint32_t mode); /* commit stages into b */
int st_batch_put(st_batch *b, const void *p, size_t n, uint32_t mode, st_object *out);
int st_batch_put_fd(st_batch *b, int fd, uint32_t mode, st_object *out);
/* Publishes and frees b; a failed syncfs removes every staged copy. */
int st_batch_commit(st_batch *b, int *created, int64_t *bytes);
void st_batch_abort(st_batch *b); /* removes the staged copies, frees b */

/* Publishes a manifest (sorting its entries): pkgs/<id> for package and
 * layer manifests, trees/<id>.manifest for tree manifests. */
int st_store_put_manifest(st_store *s, st_manifest *m, char id[65]);
/* Reads pkgs/<id> or trees/<id>.manifest; NULL with st_err ("manifest
 * <id> is missing", ...). */
st_manifest *st_store_manifest(st_store *s, const char *id);
/* Reads trees/<id>.manifest ("tree <id> is missing", ...). */
st_manifest *st_store_tree_manifest(st_store *s, const char *id);
int st_store_put_env(st_store *s, const st_env *e, char id[65]);
st_env *st_store_env(st_store *s, const char *id); /* "env <id> is missing" */

/* keys/<name> ("apk-<hex>", "nix-<hash>", "build-<key>", "resolve-<key>"):
 * 1 with id when the key and what it names exist, 0 when not. */
int st_store_key(st_store *s, const char *name, char id[65]);
/* Writes keys/<name> = id unless it already names an existing target. */
int st_store_set_key(st_store *s, const char *name, const char *id);

/* ---- refs and generations (section 2.9) ---- */

#define ST_DEFAULT_REF "default"

typedef struct {
	int n;
	char env_id[65];
	int64_t time;
	const char *reason; /* stored in the same allocation as the array */
} st_generation;

int st_store_ref(st_store *s, const char *name, char id[65]);
/* Every ref name sorted by bytes; *names malloc'd, each name and the
 * array freed by st_store_strv_free. */
int st_store_refs(st_store *s, char ***names, size_t *n);
void st_store_strv_free(char **v, size_t n);
/* refs/<name>.log in file order; *out is one allocation (free()). */
int st_store_generations(st_store *s, const char *name, st_generation **out, size_t *n);
/* The last log line: 1 with *g, 0 without a log. */
int st_store_current(st_store *s, const char *name, st_generation *g);
/* Points ref name at env_id with reason ("build", "commit <agent>"):
 * generation 1 + the largest N; unchanged when it already names env_id. */
int st_store_update_ref(st_store *s, const char *name, const char *env_id, const char *reason, int *gen,
			bool *changed);
int st_store_rollback(st_store *s, const char *name, int *gen, char env_id[65]);
/* ENV of section 9 -> env id: a ref name, else a unique >= 8 hex prefix;
 * NULL/"" = "default". */
int st_store_resolve(st_store *s, const char *spec, char id[65]);

/* ---- trees, materialization, loading (sections 2.7, 2.8) ---- */

#define ST_STORE_WORKERS 8

char *st_store_tree_path(st_store *s, st_tier t, const char *id); /* malloc'd */
bool st_store_resident(st_store *s, st_tier t, const char *id);
/* Builds trees/<id> in tier t from that tier's objects (all must be
 * present) unless it exists; *path malloc'd when path is not NULL. */
int st_store_materialize(st_store *s, const char *id, st_tier t, char **path);
/* Creates the entries of a complete tree manifest under the existing
 * directory root: 8 threads split by directory, directories 0700 then
 * their recorded mode (root 0755), files linkat of objfd's objects
 * (copied on EMLINK), symlinks. */
int st_farm(const st_manifest *m, int objfd, const char *root);

/* Re-fetcher for package manifests whose "source" line is name ("alpine",
 * "nix"): writes the package's objects into tier t again. env is the
 * built env whose pkg lines list the package (the nearest built ancestor
 * of a committed env): its repository lines say where to fetch from. */
typedef int (*st_refetch_fn)(st_store *s, st_tier t, const st_env *env, const st_manifest *pkg, void *ud);
void st_store_register_source(const char *name, st_refetch_fn fn, void *ud);

/* A loaded env: its tree materialized in tier at path, held by a temp
 * root until st_use_release. */
typedef struct {
	st_env *env;
	char env_id[65];
	char tree_id[65];
	char *path;
	st_tier tier;
	/* private */
	st_store *s;
	char *root;
} st_use;

/* The RAM tree when resident; else, when it fits, the missing objects
 * copied into RAM and the tree materialized there; else the disk tier.
 * Takes roots/<pid>-<starttime>-<env id>. */
st_use *st_store_load(st_store *s, const char *env_id);
/* The same for a published tree that belongs to no env (a result tree,
 * spec/env.md 8.7), held by roots/<pid>-<starttime>-tree-<tree id>;
 * env_id names the env whose packages re-fetch missing objects (and the
 * use's env and env_id). */
st_use *st_store_load_tree(st_store *s, const char *tree_id, const char *env_id);
void st_use_release(st_use *u); /* removes the temp root, frees u */

/* Σ ⌈size/4096⌉×4096 over m's objects absent from the RAM tier. */
int64_t st_store_need(st_store *s, const st_manifest *m);
/* The fit rule with eviction; *fits. */
int st_store_make_room(st_store *s, int64_t need, bool *fits);
/* U and the capacity of the RAM tier (for /env); 0 and 0 without one. */
void st_store_ram_usage(st_store *s, int64_t *used, int64_t *capacity);
/* Σ st_blocks × 512 over every inode under the disk tier, each once
 * (the /env disk figure). */
int64_t st_store_disk_usage(st_store *s);
/* Waits for the write-behind queue; objects and bytes copied since open
 * (either may be NULL); -1 with the first copy error. */
int st_store_flush(st_store *s, int *objects, int64_t *bytes);

/* ---- gc and verify (sections 2.10, 9) ---- */

/* `sting env gc`: prints one line per tier on w. */
int st_store_gc(st_store *s, FILE *w);
/* `sting env verify`: prints the problems and the summary on w; *problems. */
int st_store_verify(st_store *s, FILE *w, int *problems);

#endif
