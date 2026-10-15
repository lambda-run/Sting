/* nix_nar.c - the NAR push parser, NAR decoding and verification, and the
 * Nix package manifest (include/sting/nix.h, spec/env.md sections 4.2,
 * 4.3).
 */
#include <stdlib.h>
#include <string.h>

#include "sting/codec.h"
#include "sting/http.h"
#include "sting/nix.h"

/* ---- NAR parser ---- */

#define NAR_MAGIC "nix-archive-1"
#define NAR_MAX_DEPTH 64
#define NAR_MAX_TAG 32
#define NAR_MAX_NAME 255
#define NAR_MAX_TARGET 4095

/* What the next string (or number, or contents) of the stream is. */
typedef enum {
	W_MAGIC,
	W_NODE_OPEN,    /* "(" of a node */
	W_TYPE_KW,      /* "type" */
	W_TYPE,         /* regular, symlink, directory */
	W_REG_TAG,      /* "executable" or "contents" */
	W_EXEC_EMPTY,   /* the empty string after "executable" */
	W_CONTENTS_KW,  /* "contents" after the executable flag */
	W_SIZE,         /* u64 */
	W_DATA,         /* file contents */
	W_DATA_PAD,     /* padding after the contents */
	W_NODE_CLOSE,   /* ")" of a regular or symlink node */
	W_TARGET_KW,    /* "target" */
	W_TARGET,       /* the symlink target */
	W_DIR_TAG,      /* "entry" or ")" */
	W_ENTRY_OPEN,   /* "(" of an entry */
	W_NAME_KW,      /* "name" */
	W_NAME,         /* the entry name */
	W_NODE_KW,      /* "node" */
	W_ENTRY_CLOSE,  /* ")" of an entry */
	W_DONE,
} nar_want;

/* How the bytes are being collected. */
typedef enum {
	P_LEN,  /* 8 bytes of a length or number */
	P_STR,  /* slen bytes */
	P_PAD,  /* padding of a string */
	P_DATA, /* streamed contents */
} nar_phase;

typedef struct {
	char *path; /* malloc'd */
	char *prev; /* last entry name, malloc'd (NULL before the first) */
	size_t prev_n;
	int depth;
} nar_dir;

struct st_nar {
	st_nar_sink sink;
	nar_want want;
	nar_phase phase;
	uint8_t acc[8];
	size_t acc_n;
	uint64_t slen;   /* string length, or file size */
	uint64_t left;   /* contents still to come */
	char str[NAR_MAX_TARGET + 1];
	size_t str_n;
	size_t pad_n;    /* padding bytes still to read */
	int status;      /* sticky error */
	bool trailing;
	char err[128];
	/* the node being parsed */
	char *path;
	int depth;
	uint32_t mode;
	void *file;
	st_digest_ctx *file_sha; /* SHA-256 of the current file, made on first use */
	/* open directories, innermost last */
	nar_dir *dirs;
	size_t n_dirs, cap_dirs;
	st_entry *ent;
	size_t n_ent, cap_ent;
	st_arena *arena;
};

st_nar *st_nar_new(const char *root, const st_nar_sink *sink)
{
	st_nar *p = st_xcalloc(1, sizeof *p);
	p->sink = *sink;
	p->arena = st_arena_new(64 << 10);
	p->path = strdup(root);
	if (!p->path)
		st_die("out of memory");
	p->want = W_MAGIC;
	p->phase = P_LEN;
	return p;
}

void st_nar_free(st_nar *p)
{
	if (!p)
		return;
	if (p->file)
		p->sink.abort(p->sink.ud, p->file);
	st_digest_free(p->file_sha);
	for (size_t i = 0; i < p->n_dirs; i++) {
		free(p->dirs[i].path);
		free(p->dirs[i].prev);
	}
	free(p->dirs);
	free(p->ent);
	free(p->path);
	st_arena_free(p->arena);
	free(p);
}

bool st_nar_done(const st_nar *p)
{
	return p->want == W_DONE;
}

bool st_nar_trailing(const st_nar *p)
{
	return p->trailing;
}

const char *st_nar_error(const st_nar *p)
{
	return p->err;
}

const st_entry *st_nar_entries(const st_nar *p, size_t *n)
{
	*n = p->n_ent;
	return p->ent;
}

static int corrupt(st_nar *p, const char *detail)
{
	snprintf(p->err, sizeof p->err, "%s", detail);
	p->status = ST_NAR_ECORRUPT;
	return p->status;
}

static int expected(st_nar *p, const char *tok)
{
	snprintf(p->err, sizeof p->err, "expected \"%s\"", tok);
	p->status = ST_NAR_ECORRUPT;
	return p->status;
}

static void add_entry(st_nar *p, char type, uint32_t mode, const char *target, size_t target_n, const uint8_t *sum,
		      uint64_t size)
{
	if (p->n_ent == p->cap_ent) {
		p->cap_ent = p->cap_ent ? 2 * p->cap_ent : 64;
		p->ent = st_xrealloc(p->ent, p->cap_ent * sizeof *p->ent);
	}
	st_entry *e = &p->ent[p->n_ent++];
	memset(e, 0, sizeof *e);
	e->type = type;
	e->mode = mode;
	e->path = st_arena_strndup(p->arena, p->path, strlen(p->path));
	if (target)
		e->target = st_arena_strndup(p->arena, target, target_n);
	if (sum)
		memcpy(e->sum, sum, 32);
	e->size = (int64_t)size;
}

/* The maximum length and the too-long detail of the string wanted now. */
static uint64_t str_max(nar_want w, const char **too_long)
{
	switch (w) {
	case W_MAGIC: *too_long = "bad magic"; return sizeof NAR_MAGIC - 1;
	case W_EXEC_EMPTY: *too_long = "executable flag not empty"; return 0;
	case W_TARGET: *too_long = "bad symlink target"; return NAR_MAX_TARGET;
	case W_NAME: *too_long = "name too long"; return NAR_MAX_NAME;
	default: *too_long = "string too long"; return NAR_MAX_TAG;
	}
}

static bool str_is(const st_nar *p, const char *s)
{
	size_t n = strlen(s);
	return p->str_n == n && !memcmp(p->str, s, n);
}

/* A node starts at p->path, p->depth. */
static int node_start(st_nar *p)
{
	if (p->depth >= NAR_MAX_DEPTH)
		return corrupt(p, "too deep");
	p->want = W_NODE_OPEN;
	return 0;
}

/* The node at p->path is complete. */
static void node_end(st_nar *p)
{
	if (p->n_dirs == 0) {
		p->want = W_DONE;
		return;
	}
	/* Back to the innermost open directory: the entry's ")" follows. */
	nar_dir *d = &p->dirs[p->n_dirs - 1];
	free(p->path);
	p->path = strdup(d->path);
	if (!p->path)
		st_die("out of memory");
	p->depth = d->depth;
	p->want = W_ENTRY_CLOSE;
}

static int file_start(st_nar *p, uint64_t size)
{
	if (!p->file_sha)
		p->file_sha = st_digest_new(ST_SHA256);
	if (!p->file_sha || st_digest_reset(p->file_sha) < 0)
		return p->status = ST_NAR_ESINK;
	p->file = p->sink.begin(p->sink.ud, size, p->mode);
	if (!p->file)
		return p->status = ST_NAR_ESINK;
	p->slen = size;
	p->left = size;
	p->want = W_DATA;
	p->phase = P_DATA;
	return 0;
}

static int file_end(st_nar *p)
{
	uint8_t sum[32];
	void *f = p->file;
	p->file = NULL;
	if (st_digest_final(p->file_sha, sum) < 0) {
		p->sink.abort(p->sink.ud, f);
		return p->status = ST_NAR_ESINK;
	}
	if (p->sink.end(p->sink.ud, f, sum) < 0)
		return p->status = ST_NAR_ESINK;
	/* A grammar error later discards every entry, so the file can be
	 * listed before its padding is read. */
	add_entry(p, ST_ENT_FILE, p->mode, NULL, 0, sum, p->slen);
	if (p->slen % 8) {
		p->pad_n = 8 - p->slen % 8;
		p->want = W_DATA_PAD;
		p->phase = P_PAD;
	} else {
		p->want = W_NODE_CLOSE;
		p->phase = P_LEN;
	}
	return 0;
}

/* A complete string (p->str, p->str_n) for p->want. */
static int on_string(st_nar *p)
{
	switch (p->want) {
	case W_MAGIC:
		if (!str_is(p, NAR_MAGIC))
			return corrupt(p, "bad magic");
		return node_start(p);
	case W_NODE_OPEN:
		if (!str_is(p, "("))
			return expected(p, "(");
		p->want = W_TYPE_KW;
		return 0;
	case W_TYPE_KW:
		if (!str_is(p, "type"))
			return expected(p, "type");
		p->want = W_TYPE;
		return 0;
	case W_TYPE:
		if (str_is(p, "regular")) {
			p->mode = 0444;
			p->want = W_REG_TAG;
			return 0;
		}
		if (str_is(p, "symlink")) {
			p->want = W_TARGET_KW;
			return 0;
		}
		if (str_is(p, "directory")) {
			add_entry(p, ST_ENT_DIR, 0555, NULL, 0, NULL, 0);
			if (p->n_dirs == p->cap_dirs) {
				p->cap_dirs = p->cap_dirs ? 2 * p->cap_dirs : 16;
				p->dirs = st_xrealloc(p->dirs, p->cap_dirs * sizeof *p->dirs);
			}
			nar_dir *d = &p->dirs[p->n_dirs++];
			d->path = strdup(p->path);
			if (!d->path)
				st_die("out of memory");
			d->prev = NULL;
			d->prev_n = 0;
			d->depth = p->depth;
			p->want = W_DIR_TAG;
			return 0;
		}
		{
			st_buf b = {0};
			st_buf_puts(&b, "unknown node type \"");
			st_esc(&b, p->str, p->str_n);
			st_buf_putc(&b, '"');
			snprintf(p->err, sizeof p->err, "%s", b.p);
			st_buf_free(&b);
			p->status = ST_NAR_ECORRUPT;
			return p->status;
		}
	case W_REG_TAG:
		if (str_is(p, "executable")) {
			p->want = W_EXEC_EMPTY;
			return 0;
		}
		if (!str_is(p, "contents"))
			return expected(p, "contents");
		p->want = W_SIZE;
		return 0;
	case W_EXEC_EMPTY:
		p->mode = 0555;
		p->want = W_CONTENTS_KW;
		return 0;
	case W_CONTENTS_KW:
		if (!str_is(p, "contents"))
			return expected(p, "contents");
		p->want = W_SIZE;
		return 0;
	case W_NODE_CLOSE:
		if (!str_is(p, ")"))
			return expected(p, ")");
		node_end(p);
		return 0;
	case W_TARGET_KW:
		if (!str_is(p, "target"))
			return expected(p, "target");
		p->want = W_TARGET;
		return 0;
	case W_TARGET:
		if (p->str_n == 0 || memchr(p->str, 0, p->str_n))
			return corrupt(p, "bad symlink target");
		add_entry(p, ST_ENT_SYMLINK, 0777, p->str, p->str_n, NULL, 0);
		p->want = W_NODE_CLOSE;
		return 0;
	case W_DIR_TAG:
		if (str_is(p, ")")) {
			nar_dir *d = &p->dirs[--p->n_dirs];
			free(d->path);
			free(d->prev);
			node_end(p);
			return 0;
		}
		if (!str_is(p, "entry"))
			return corrupt(p, "expected \"entry\" or \")\"");
		p->want = W_ENTRY_OPEN;
		return 0;
	case W_ENTRY_OPEN:
		if (!str_is(p, "("))
			return expected(p, "(");
		p->want = W_NAME_KW;
		return 0;
	case W_NAME_KW:
		if (!str_is(p, "name"))
			return expected(p, "name");
		p->want = W_NAME;
		return 0;
	case W_NAME: {
		if (p->str_n == 0 || str_is(p, ".") || str_is(p, "..") || memchr(p->str, '/', p->str_n) ||
		    memchr(p->str, 0, p->str_n))
			return corrupt(p, "bad entry name");
		nar_dir *d = &p->dirs[p->n_dirs - 1];
		if (d->prev) {
			size_t m = d->prev_n < p->str_n ? d->prev_n : p->str_n;
			int c = memcmp(p->str, d->prev, m);
			if (c < 0 || (c == 0 && p->str_n <= d->prev_n))
				return corrupt(p, "entries not sorted");
		}
		free(d->prev);
		d->prev = st_xstrndup(p->str, p->str_n);
		d->prev_n = p->str_n;
		size_t pn = strlen(d->path);
		char *path = st_xmalloc(pn + 1 + p->str_n + 1);
		memcpy(path, d->path, pn);
		path[pn] = '/';
		memcpy(path + pn + 1, p->str, p->str_n);
		path[pn + 1 + p->str_n] = 0;
		free(p->path);
		p->path = path;
		p->want = W_NODE_KW;
		return 0;
	}
	case W_NODE_KW:
		if (!str_is(p, "node"))
			return expected(p, "node");
		p->depth = p->dirs[p->n_dirs - 1].depth + 1;
		return node_start(p);
	case W_ENTRY_CLOSE:
		if (!str_is(p, ")"))
			return expected(p, ")");
		p->want = W_DIR_TAG;
		return 0;
	default: return corrupt(p, "unexpected end");
	}
}

/* A complete 8-byte little-endian number for p->want. */
static int on_number(st_nar *p, uint64_t v)
{
	if (p->want == W_SIZE) {
		if (v > (uint64_t)1 << 62)
			return corrupt(p, "unexpected end");
		int r = file_start(p, v);
		if (r)
			return r;
		if (v == 0)
			return file_end(p);
		return 0;
	}
	/* The length of a string. */
	const char *too_long;
	uint64_t max = str_max(p->want, &too_long);
	if (v > max)
		return corrupt(p, too_long);
	p->slen = v;
	p->str_n = 0;
	p->pad_n = v % 8 ? 8 - v % 8 : 0;
	if (v == 0)
		return on_string(p);
	p->phase = P_STR;
	return 0;
}

int st_nar_feed(st_nar *p, const void *data, size_t n)
{
	const uint8_t *in = data;
	if (p->status)
		return p->status;
	while (n > 0) {
		if (p->want == W_DONE) {
			p->trailing = true;
			return corrupt(p, "trailing data");
		}
		switch (p->phase) {
		case P_LEN: {
			size_t k = 8 - p->acc_n;
			if (k > n)
				k = n;
			memcpy(p->acc + p->acc_n, in, k);
			p->acc_n += k;
			in += k;
			n -= k;
			if (p->acc_n < 8)
				break;
			p->acc_n = 0;
			uint64_t v = 0;
			for (int i = 7; i >= 0; i--)
				v = v << 8 | p->acc[i];
			int r = on_number(p, v);
			if (r)
				return r;
			break;
		}
		case P_STR: {
			size_t k = (size_t)(p->slen - p->str_n);
			if (k > n)
				k = n;
			memcpy(p->str + p->str_n, in, k);
			p->str_n += k;
			in += k;
			n -= k;
			if (p->str_n < p->slen)
				break;
			if (p->pad_n) {
				p->phase = P_PAD;
				break;
			}
			p->phase = P_LEN;
			int r = on_string(p);
			if (r)
				return r;
			break;
		}
		case P_PAD: {
			while (n > 0 && p->pad_n > 0) {
				if (*in)
					return corrupt(p, "bad padding");
				in++;
				n--;
				p->pad_n--;
			}
			if (p->pad_n)
				break;
			p->phase = P_LEN;
			if (p->want == W_DATA_PAD) {
				p->want = W_NODE_CLOSE;
				break;
			}
			int r = on_string(p);
			if (r)
				return r;
			break;
		}
		case P_DATA: {
			size_t k = p->left < n ? (size_t)p->left : n;
			st_digest_update(p->file_sha, in, k);
			if (p->sink.write(p->sink.ud, p->file, in, k) < 0)
				return p->status = ST_NAR_ESINK;
			in += k;
			n -= k;
			p->left -= k;
			if (p->left)
				break;
			int r = file_end(p);
			if (r)
				return r;
			break;
		}
		}
	}
	return 0;
}

int st_nar_finish(st_nar *p)
{
	if (p->status)
		return p->status;
	if (p->want != W_DONE)
		return corrupt(p, "unexpected end");
	return 0;
}

/* ---- decoding and verification of one NAR body ---- */

#define OUT_CHUNK (256u << 10)

typedef enum {
	S_NONE,
	S_CODEC,    /* the decoder failed: codec_err */
	S_NARSIZE,  /* the stream passed NarSize */
} stream_err;

struct st_nix_unpack {
	const st_narinfo *ni;
	st_nar *nar;
	st_nar_sink sink;
	bool use_codec;
	st_codec codec;
	uint8_t *out;
	st_sha256_ctx *file_hash; /* NULL without FileHash */
	st_sha256_ctx *nar_hash;
	uint64_t file_n;
	uint64_t nar_n;     /* decompressed bytes the parser saw (at most NarSize) */
	uint64_t nar_total; /* the decompressed stream's length */
	bool failed;
};

static int unpack_fail(st_nix_unpack *u, const char *fmt, const char *arg)
{
	u->failed = true;
	st_seterr("%s/%s: %s%s%s", ST_NIX_STORE_DIR, u->ni->base, fmt, arg ? arg : "", arg ? ")" : "");
	return -1;
}

st_nix_unpack *st_nix_unpack_new(const st_narinfo *ni, const st_nar_sink *sink)
{
	st_nix_unpack *u = st_xcalloc(1, sizeof *u);
	u->ni = ni;
	st_buf root = {0};
	st_buf_puts(&root, "nix/store/");
	st_buf_puts(&root, ni->base);
	u->sink = *sink;
	u->nar = st_nar_new(root.p, sink);
	st_buf_free(&root);
	if (strcmp(ni->compression, "none")) {
		st_codec_format f;
		if (st_codec_format_parse(ni->compression, &f) < 0 || f == ST_CODEC_GZIP) {
			st_seterr("%s/%s: unsupported compression \"%s\"", ST_NIX_STORE_DIR, ni->base, ni->compression);
			st_nix_unpack_free(u);
			return NULL;
		}
		st_codec_init(&u->codec, f);
		u->use_codec = true;
		u->out = st_xmalloc(OUT_CHUNK);
	}
	u->nar_hash = st_sha256_new();
	if (!u->nar_hash || (ni->has_file_hash && !(u->file_hash = st_sha256_new()))) {
		st_nix_unpack_free(u);
		return NULL;
	}
	return u;
}

void st_nix_unpack_free(st_nix_unpack *u)
{
	if (!u)
		return;
	st_nar_free(u->nar);
	if (u->use_codec)
		st_codec_end(&u->codec);
	free(u->out);
	st_sha256_free(u->file_hash);
	st_sha256_free(u->nar_hash);
	free(u);
}

const st_entry *st_nix_unpack_entries(const st_nix_unpack *u, size_t *n)
{
	return st_nar_entries(u->nar, n);
}

uint64_t st_nix_unpack_file_bytes(const st_nix_unpack *u)
{
	return u->file_n;
}

/* Decompressed bytes: hashed, counted, the first NarSize parsed. Beyond
 * NarSize the stream is only counted, unless the parser still wants
 * bytes: then it is "NarSize mismatch" at once. */
static int nar_bytes(st_nix_unpack *u, const uint8_t *p, size_t n)
{
	uint64_t room = u->ni->nar_size - u->nar_n;
	size_t k = n > room ? (size_t)room : n;
	u->nar_total += n;
	if (k) {
		st_sha256_update(u->nar_hash, p, k);
		u->nar_n += k;
		if (!st_nar_trailing(u->nar)) {
			int r = st_nar_feed(u->nar, p, k);
			if (r == ST_NAR_ESINK) {
				u->failed = true;
				return -1;
			}
			if (r == ST_NAR_ECORRUPT && !st_nar_trailing(u->nar))
				return unpack_fail(u, "corrupt NAR (", st_nar_error(u->nar));
		}
	}
	if (k < n && !st_nar_done(u->nar))
		return unpack_fail(u, "NarSize mismatch", NULL);
	return 0;
}

/* Runs the decoder over its current input; flushes output. */
static int decode(st_nix_unpack *u)
{
	for (;;) {
		u->codec.next_out = u->out;
		u->codec.avail_out = OUT_CHUNK;
		st_codec_status s = st_codec_decode(&u->codec);
		size_t got = OUT_CHUNK - u->codec.avail_out;
		if (got && nar_bytes(u, u->out, got) < 0)
			return -1;
		switch (s) {
		case ST_CODEC_NEED_OUTPUT:
		case ST_CODEC_MEMBER_END: continue;
		case ST_CODEC_NEED_INPUT:
		case ST_CODEC_DONE: return 0;
		case ST_CODEC_ERROR:
			if (u->codec.error == ST_CODEC_ESYSTEM) {
				u->failed = true;
				return -1;
			}
			{
				char msg[96];
				snprintf(msg, sizeof msg, "%s: %s", u->ni->compression, st_codec_strerror(u->codec.error));
				return unpack_fail(u, "corrupt NAR (", msg);
			}
		}
	}
}

int st_nix_unpack_feed(st_nix_unpack *u, const void *p, size_t n)
{
	if (u->failed)
		return -1;
	u->file_n += n;
	if (u->file_hash)
		st_sha256_update(u->file_hash, p, n);
	if (!u->use_codec)
		return nar_bytes(u, p, n);
	u->codec.next_in = p;
	u->codec.avail_in = n;
	return decode(u);
}

int st_nix_unpack_finish(st_nix_unpack *u)
{
	if (u->failed)
		return -1;
	if (u->use_codec) {
		u->codec.next_in = NULL;
		u->codec.avail_in = 0;
		u->codec.in_end = true;
		if (decode(u) < 0)
			return -1;
	}
	if (!st_nar_done(u->nar)) {
		int r = st_nar_finish(u->nar);
		if (r == ST_NAR_ESINK) {
			u->failed = true;
			return -1;
		}
		return unpack_fail(u, "corrupt NAR (", st_nar_error(u->nar));
	}
	if (u->sink.flush && u->sink.flush(u->sink.ud) < 0) {
		u->failed = true;
		return -1;
	}
	const st_narinfo *ni = u->ni;
	if (ni->has_file_size && u->file_n != ni->file_size)
		return unpack_fail(u, "file size mismatch", NULL);
	uint8_t sum[32];
	if (u->file_hash) {
		if (st_sha256_final(u->file_hash, sum) < 0) {
			u->failed = true;
			return -1;
		}
		if (memcmp(sum, ni->file_hash, 32))
			return unpack_fail(u, "file hash mismatch", NULL);
	}
	if (u->nar_total != ni->nar_size)
		return unpack_fail(u, "NarSize mismatch", NULL);
	if (st_sha256_final(u->nar_hash, sum) < 0) {
		u->failed = true;
		return -1;
	}
	if (memcmp(sum, ni->nar_sha256, 32))
		return unpack_fail(u, "NarHash mismatch", NULL);
	if (st_nar_trailing(u->nar))
		return unpack_fail(u, "corrupt NAR (trailing data)", NULL);
	return 0;
}

/* ---- Nix package manifest ---- */

st_manifest *st_nix_manifest(const st_narinfo *ni, const st_entry *ent, size_t n)
{
	st_manifest *m = st_manifest_new(ST_KIND_PKG);
	const char *f[1];
	f[0] = "nix";
	st_manifest_add_meta(m, "source", f, 1);
	f[0] = ni->store_path;
	st_manifest_add_meta(m, "path", f, 1);
	f[0] = ni->nar_hash;
	st_manifest_add_meta(m, "narhash", f, 1);
	char size[24];
	snprintf(size, sizeof size, "%llu", (unsigned long long)ni->nar_size);
	f[0] = size;
	st_manifest_add_meta(m, "narsize", f, 1);
	for (size_t i = 0; i < ni->n_refs; i++) {
		f[0] = ni->refs[i];
		st_manifest_add_meta(m, "reference", f, 1);
	}
	for (size_t i = 0; i < n; i++)
		st_manifest_add(m, &ent[i]);
	st_manifest_sort(m);
	return m;
}
