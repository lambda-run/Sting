/* alpine_internal.h - shared parts of the Alpine source (src/alpine_*.c):
 * gzip members with per-member hashing, apk's tar dialect, index and
 * package verification, extraction and installation. */
#ifndef STING_ALPINE_INTERNAL_H
#define STING_ALPINE_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

#include "sting/alpine.h"
#include "sting/apk.h"
#include "sting/base.h"
#include "sting/codec.h"
#include "sting/http.h"
#include "sting/store.h"

/* ---- byte sources ---- */
typedef struct {
	/* >0 bytes, 0 at the end, -1 with st_err (a system error text). */
	ssize_t (*read)(void *ud, void *buf, size_t n);
	void *ud;
} alp_src;

typedef struct {
	const uint8_t *p;
	size_t n, off;
} alp_mem;
alp_src alp_mem_src(alp_mem *m);

/* ---- errors of the readers (sticky in alp_gzm) ---- */
enum {
	ALP_OK,
	ALP_ECODEC,    /* gzip decoder error: "gzip: <message>" */
	ALP_ETARFMT,   /* "invalid tar header" */
	ALP_ENAMELONG, /* "name too long" */
	ALP_ESYS,      /* the source failed: msg */
};

/* ---- string-keyed hash map (keys borrowed, values opaque) ---- */
typedef struct {
	const char **keys;
	void **vals;
	size_t cap, n;
} alp_map;
void *alp_map_get(const alp_map *m, const char *key);
/* Sets key (borrowed; must outlive the map) to val. */
void alp_map_put(alp_map *m, const char *key, void *val);
void alp_map_free(alp_map *m);

/* gzip members read one at a time; the compressed bytes of each member
 * (header to trailer) go to the hash given to alp_gzm_next. */
typedef struct {
	alp_src src;
	st_codec c;
	uint8_t *in;
	bool src_eof;
	st_digest_ctx *h;
	int count; /* members started */
	bool in_body;
	int err;
	st_codec_error cerr;
	char msg[512];
} alp_gzm;

void alp_gzm_init(alp_gzm *m, alp_src src);
void alp_gzm_free(alp_gzm *m);
/* Finishes the current member and starts the next one, hashed into h
 * (NULL: not hashed): 1 started, 0 clean end of input (after at least one
 * member), -1 error. */
int alp_gzm_next(alp_gzm *m, st_digest_ctx *h);
/* Decompressed bytes of the current member: >0, 0 at its end (trailer
 * checked, every compressed byte hashed), -1 error. */
ssize_t alp_gzm_read(alp_gzm *m, void *buf, size_t n);
/* Reads the rest of the current member. */
int alp_gzm_skip(alp_gzm *m);
/* Decodes the rest and every following member; *count = members. */
int alp_gzm_drain(alp_gzm *m, int *count);
/* The error as a corrupt-index/package detail ("gzip: ...", "invalid tar
 * header", "name too long"): true; a source error: false, its text in out. */
bool alp_gzm_detail(const alp_gzm *m, st_buf *out);
void alp_gzm_fail(alp_gzm *m, int kind);

/* ---- apk's tar dialect (AT/src/tar.c) ---- */
typedef struct {
	char *name, *link; /* owned by the reader, valid until the next entry */
	char type;         /* '0' (also '7'), '1', '2', '3', '4', '5', '6' */
	uint32_t mode;
	int64_t size, mtime, uid, gid;
	char uname[33], gname[33];
	uint8_t sha1[20];
	bool has_sha1;
} alp_tar_entry;

typedef struct {
	alp_gzm *m;
	int64_t left, pad;
	uint8_t *pax;
	size_t paxn;
	bool has_pax;
	char *longname;
	bool has_long, ended;
	uint8_t hdr[512];
	alp_tar_entry e;
} alp_tar;

void alp_tar_init(alp_tar *t, alp_gzm *m);
void alp_tar_free(alp_tar *t);
/* 1 with *e, 0 at the end of the archive, -1 error (in t->m). */
int alp_tar_next(alp_tar *t, alp_tar_entry **e);
/* The current entry's data: >0, 0 at its end, -1 error. */
ssize_t alp_tar_read(alp_tar *t, void *buf, size_t n);
/* The whole entry (at most max bytes; more is not read) into b. */
int alp_tar_read_all(alp_tar *t, st_buf *b);
/* apk_fs_is_malicious_pathname on a name without trailing '/'. */
bool alp_malicious_path(const char *p);

/* apk_tar_write_entry of a root-owned regular file, and the end. */
void alp_tar_write_entry(st_buf *b, const char *name, uint32_t mode, uint64_t mtime, const void *data, size_t n);
void alp_tar_end(st_buf *b);
/* The deterministic stored-block gzip of lib/apk/db/scripts.tar.gz. */
void alp_stored_gzip(st_buf *out, const void *data, size_t n);

/* ---- keys and index verification (sections 3.1, 3.2) ---- */
typedef struct {
	const char *arch, *name;
	const char *data;
	size_t len;
} alp_key;
/* The embedded keys of arch, sorted by name; *n set. */
const alp_key *alp_keys(const char *arch, size_t *n);

/* Verifies a signed APKINDEX.tar.gz; *text malloc'd. -1 with st_err the
 * message after "<url>: "; *verify_err true for a verification failure
 * (as opposed to a failure of the source). */
int alp_verify_index(alp_src src, const char *arch, st_buf *text, bool *verify_err);

typedef struct {
	char *url;      /* index url */
	char sha256[65];
	bool downloaded, fresh;
	char *path;     /* the cached (or local) index file */
	st_buf text;    /* APKINDEX when already verified (text.p non-NULL) */
	const char *arch;
} alp_index_state;

/* RefreshIndex: -1 with st_err the full message. */
int alp_refresh_index(st_store *st, const st_alpine_repo *r, const char *arch, int64_t ttl, int64_t now,
		      FILE *warn, alp_index_state *s);
int alp_index_text(alp_index_state *s);
void alp_index_state_free(alp_index_state *s);
/* "<n>s", "<n>m", "<n>h" or "<n>d". */
void alp_fmt_age(st_buf *b, int64_t sec);
/* Fetch errors: "HTTP <status>" or the system error text. */

/* ---- packages (sections 3.3, 3.4) ---- */
extern const char *const alp_script_types[7];

typedef struct {
	uint8_t sum[32];
	size_t len;
	bool sha1;
} alp_identity;
bool alp_parse_identity(const char *c, alp_identity *id);
void alp_identity_hex(const alp_identity *id, char out[65]);

typedef struct {
	const char *name, *version, *arch;
	const char *identity;     /* the C: value */
	const char *const *index; /* the record's lines */
	size_t n_index;
} alp_pkginfo;

typedef struct {
	int files, new_objects;
	int64_t written;
} alp_extract_stats;

/* Verifies a package stream and writes its files as objects into tier t;
 * *out = its package manifest. -1 with st_err = the message after
 * "<P>-<V>: "; *pkg_err true for a verification failure. */
int alp_extract(st_store *st, st_tier t, alp_src src, const alp_pkginfo *p, st_manifest **out,
		alp_extract_stats *stats, bool *pkg_err);

/* ---- installation (sections 3.6-3.8) ---- */
typedef struct {
	int scripts, triggers, failed;
	int entries;
	int64_t size;
	int64_t scripts_us, tree_us;
	char env_id[65], build_key[65];
} alp_assembled;

typedef struct {
	const char *arch, *alpine, *mirror;
	const char *const *repositories;
	size_t n_repositories;
	bool scripts;
} alp_install_opts;

/* Steps 7-8 of section 7: install the changes, Sting's files, the nix
 * manifests and profile, the layer, tree, env object and build key.
 * env is the env text without packages, layer and tree. */
int alp_assemble(st_store *st, st_tier tier, st_apk_db *db, const alp_install_opts *o,
		 const st_apk_install_result *res, char *const *pkg_ids, const st_pkgref *nix_pkgs, size_t n_nix,
		 const st_entry *profile, size_t n_profile, const st_env *env, FILE *warn, alp_assembled *a);

/* fnmatch with FNM_PATHNAME (musl semantics). */
bool alp_fnmatch(const char *pat, const char *s);
/* dirs in apk_hash_foreach order of db->installed.dirs; *out malloc'd. */
void alp_dir_hash_order(char *const *created, size_t n, const char ***out);
/* errno text as Go words it (strerror with a lowercase first letter);
 * thread-local buffer. */
const char *alp_errstr(int e);
/* The world of section 3.5 (malloc'd strings and array); -1 with st_err. */
int alp_world(const char *const *pkgs, size_t np, const char *const *args, size_t na, char ***out, size_t *n);

#endif
