/* nix.h - the Nix source of agent environments (spec/env.md section 4).
 * Implemented in src/nix.c; mirrors the Go packages env/nix and
 * env/nix/storepath.
 *
 * Leaf parts (nix32, store path base names, `nix:` world entries, Nix
 * public keys) need nothing but libc; the narinfo, signature, NAR and
 * closure parts use the store (include/sting/store.h), the fetcher
 * (include/sting/fetch.h) and the decoders (include/sting/codec.h).
 *
 * Errors follow base.h: -1 (or NULL) after st_seterr().
 */
#ifndef STING_NIX_H
#define STING_NIX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "sting/base.h"
#include "sting/store.h"

/* PATH of every process in an env sandbox (section 4.3). */
#define ST_NIX_PATH "/nix/profile/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"
#define ST_NIX_STORE_DIR "/nix/store"
#define ST_NIX_HASH_LEN 32

/* ---- nix32 (section 4.1) ---- */

/* Length of the nix32 text of n bytes: ceil(8n/5). */
size_t st_nix32_len(size_t n);
/* Writes st_nix32_len(n) characters and a NUL to out. */
void st_nix32_encode(const uint8_t *p, size_t n, char *out);
/* Decodes s[0..n) into out (at least 5n/8 bytes), *outn = byte count.
 * NULL on success, else the reason: "invalid length", "invalid
 * character" or "non-zero carry". */
const char *st_nix32_decode(const char *s, size_t n, uint8_t *out, size_t *outn);

/* ---- store paths and world entries ---- */

/* `<32 nix32>-<name>` per NX/src/libstore/path.cc. */
bool st_nix_valid_base(const char *base, size_t n);
/* [A-Za-z0-9_][A-Za-z0-9_.+-]* */
bool st_nix_valid_attr(const char *attr, size_t n);

/* One `nix:` world entry; pointers into the entry. attr_len is 0 for a
 * store path, base_len 0 for an attribute. */
typedef struct {
	const char *attr;
	size_t attr_len;
	const char *base;
	size_t base_len;
} st_nix_spec;

/* `nix:<attr>` or `nix:/nix/store/<base>`; false otherwise (out may be
 * NULL). */
bool st_nix_spec_parse(const char *entry, st_nix_spec *out);
/* An env.nix_keys entry: `<non-empty name>:<standard padded base64 of 32
 * bytes>` without CR or LF. */
bool st_nix_key_valid(const char *v);

/* Strict standard padded base64 (no whitespace, zero padding bits):
 * decoded length, or -1 (no st_err). out holds at least 3*(n/4) bytes. */
long st_nix_b64_decode(const char *s, size_t n, uint8_t *out);

/* ---- narinfo and signatures (section 4.2) ---- */

typedef struct {
	const char *name;
	uint8_t *data;
	size_t n;
} st_nix_sig;

typedef struct {
	const char *store_path; /* "/nix/store/<base>" */
	const char *base;       /* points into store_path */
	const char *url;
	const char *compression; /* "bzip2" when absent or empty */
	bool has_file_hash, has_file_size;
	uint8_t file_hash[32];
	uint64_t file_size;
	const char *nar_hash; /* "sha256:<52 nix32>" */
	uint8_t nar_sha256[32];
	uint64_t nar_size; /* never 0 */
	const char **refs; /* bases, sorted by bytes, distinct */
	size_t n_refs;
	st_nix_sig *sigs; /* file order */
	size_t n_sigs;
	/* private */
	st_arena *arena;
} st_narinfo;

/* Parses narinfo text whose StorePath must be /nix/store/<base>. NULL with
 * st_err = the detail of `<path>: corrupt narinfo (<detail>)`. */
st_narinfo *st_narinfo_parse(const char *text, size_t n, const char *base);
void st_narinfo_free(st_narinfo *ni);
/* Appends the fingerprint (NX/src/libstore/path-info.cc:49-56). */
void st_narinfo_fingerprint(const st_narinfo *ni, st_buf *out);

typedef struct st_nix_keys st_nix_keys;
/* env.nix_keys; NULL (no st_err) when an entry is not a key. */
st_nix_keys *st_nix_keys_parse(const char *const *entries, size_t n);
void st_nix_keys_free(st_nix_keys *k);
/* 1 when a Sig of a trusted key's name verifies over the fingerprint, 0
 * when none does, -1 with st_err when libcrypto is unusable. */
int st_narinfo_verify(const st_narinfo *ni, const st_nix_keys *k);

/* "none", "zstd", "xz", "bzip2". */
bool st_nix_compression_supported(const char *c);

/* ---- NAR (section 4.3) ----
 * A push parser of one NAR (NX/doc/manual/source/protocols/nix-archive,
 * the limits of NX/src/libutil/archive.cc). Entries are placed under root
 * ("nix/store/<base>"): directories d 0555, files f 0444 (0555 when
 * executable), symlinks l 0777. The parser computes each regular file's
 * SHA-256; the contents stream through the sink, which stores them. */
typedef struct {
	void *ud;
	/* A file of size bytes with mode starts; returns its handle, NULL
	 * with st_err. */
	void *(*begin)(void *ud, uint64_t size, uint32_t mode);
	int (*write)(void *ud, void *f, const void *p, size_t n);
	/* All size bytes were written (sum is their SHA-256); releases f. The
	 * sink may store the content later (see flush). */
	int (*end)(void *ud, void *f, const uint8_t sum[32]);
	void (*abort)(void *ud, void *f);
	/* Optional: st_nix_unpack_finish calls it once the whole stream was
	 * read, before the size and hash checks; it waits for deferred stores
	 * and returns the first of their errors (-1 with st_err). */
	int (*flush)(void *ud);
} st_nar_sink;

typedef struct st_nar st_nar;

/* Return values of st_nar_feed / st_nar_finish. */
#define ST_NAR_OK 0
#define ST_NAR_ESINK (-1)   /* the sink failed: st_errmsg() */
#define ST_NAR_ECORRUPT 1   /* grammar violation: st_nar_error() */

st_nar *st_nar_new(const char *root, const st_nar_sink *sink);
void st_nar_free(st_nar *p); /* aborts an open file */
/* Feeds bytes. After the root node, a further byte is ST_NAR_ECORRUPT
 * with "trailing data" and st_nar_trailing() true. Errors are sticky. */
int st_nar_feed(st_nar *p, const void *data, size_t n);
/* End of input: "unexpected end" unless the root node is complete. */
int st_nar_finish(st_nar *p);
bool st_nar_done(const st_nar *p);     /* the root node is complete */
bool st_nar_trailing(const st_nar *p);
/* The detail of `corrupt NAR (<detail>)`. */
const char *st_nar_error(const st_nar *p);
/* Entries in NAR order; paths and targets live as long as p. */
const st_entry *st_nar_entries(const st_nar *p, size_t *n);

/* Decoding, verification and parsing of one compressed NAR body for the
 * narinfo ni (section 4.2): feed the body as it arrives, then finish.
 * Every error is final and its st_err text is the full message
 * `/nix/store/<base>: <detail>` (decoder errors `corrupt NAR (<FORMAT>:
 * <MESSAGE>)`, grammar `corrupt NAR (<detail>)`, `NarSize mismatch` when
 * the stream passes NarSize while the parser wants more; at the end, after
 * the whole stream was read, `file size mismatch`,
 * `file hash mismatch`, `NarSize mismatch`, `NarHash mismatch`, `corrupt
 * NAR (trailing data)` in this order), except sink errors, passed as
 * they are. ni must outlive u. */
typedef struct st_nix_unpack st_nix_unpack;
st_nix_unpack *st_nix_unpack_new(const st_narinfo *ni, const st_nar_sink *sink); /* NULL with st_err */
int st_nix_unpack_feed(st_nix_unpack *u, const void *p, size_t n);
int st_nix_unpack_finish(st_nix_unpack *u);
void st_nix_unpack_free(st_nix_unpack *u);
const st_entry *st_nix_unpack_entries(const st_nix_unpack *u, size_t *n);
uint64_t st_nix_unpack_file_bytes(const st_nix_unpack *u); /* compressed bytes fed */

/* The Nix package manifest of a verified path (section 2.4), entries
 * copied and sorted. */
st_manifest *st_nix_manifest(const st_narinfo *ni, const st_entry *ent, size_t n);

/* ---- the source: Hydra, binary cache, closures (sections 4.1-4.3) ----
 * Every function may run on any thread; one source serves one build. */

typedef struct {
	const char *cache;            /* env.nix_cache, as configured */
	const char *const *keys;      /* env.nix_keys */
	size_t n_keys;
	const char *arch;             /* "x86_64" or "aarch64" */
	int64_t ttl;                  /* env.index_ttl, seconds */
} st_nix_config;

typedef struct st_nix_source st_nix_source;

/* warn receives `sting: env: <msg>` lines (stale answers used after a
 * failed request). NULL with st_err "env.nix_keys: not <name>:<base64 of
 * 32 bytes>" for a bad key. Strings are copied. */
st_nix_source *st_nix_source_new(st_store *st, const st_nix_config *cfg, FILE *warn);
void st_nix_source_free(st_nix_source *s);
/* Makes running and later network operations of s fail soon (the build
 * failed elsewhere); their errors are then "canceled". */
void st_nix_cancel(st_nix_source *s);

/* The store path "/nix/store/<base>" (malloc'd) of the cached Hydra answer
 * for nix:<attr>, without network access; NULL unless the answer and its
 * .meta exist, are younger than the TTL and name an out path. */
char *st_nix_fresh_hydra(st_nix_source *s, const char *attr);

typedef struct st_nix_closure st_nix_closure;

/* Resolves the `nix:` entries of world (others are ignored) through Hydra
 * and walks their closure over References in parallel; paths whose
 * keys/nix-<hash> exists are read from their manifests. The error is that
 * of the first failing Hydra lookup in world order, else that of the
 * failing path whose base sorts first. */
st_nix_closure *st_nix_resolve(st_nix_source *s, const char *const *world, size_t n);
void st_nix_closure_free(st_nix_closure *c);
size_t st_nix_closure_paths(const st_nix_closure *c);
/* Σ NarSize of the paths without a package manifest (section 2.8). */
int64_t st_nix_closure_need(const st_nix_closure *c);
/* When every path has its package manifest: true and the refs sorted by
 * base (owned by c, labels "/nix/store/<base>"). */
bool st_nix_closure_known(const st_nix_closure *c, const st_pkgref **refs, size_t *n);

typedef struct {
	const st_pkgref *pkgs;   /* every path, sorted by base */
	size_t n_pkgs;
	const st_entry *profile; /* the scripts-layer entries of section 4.3 */
	size_t n_profile;
	int downloaded;          /* NARs fetched */
	int64_t bytes;           /* their compressed size */
	int64_t start_ns, end_ns; /* st_mono_ns() bounds of the nix phase */
} st_nix_result;

/* Downloads, verifies and extracts (objects into tier t) every path
 * without a package manifest, in parallel, then publishes their manifests
 * and keys/nix-<hash>. The result is owned by c. Errors: the failing path
 * whose base sorts first. */
int st_nix_fetch(st_nix_closure *c, st_tier t, st_nix_result *out);
/* The nix line's detail: "<p> paths, <k> downloaded, <fmtsize>". */
void st_nix_result_detail(const st_nix_result *r, st_buf *out);

/* Registers the re-fetcher of source "nix" with the store (section 2.8):
 * the path's narinfo (cache/narinfo or env.nix_cache) must name the
 * manifest's NarHash and NarSize; its NAR is fetched, verified and
 * unpacked into the tier. Idempotent; runs at program start (a
 * constructor in src/nix_source.c). */
void st_nix_register(void);
/* Tests: the Hydra job prefix (default
 * "https://hydra.nixos.org/job/nixpkgs/trunk/"). */
void st_nix_source_set_hydra(st_nix_source *s, const char *url);

#endif
