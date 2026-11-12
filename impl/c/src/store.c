/* store.c - the content-addressed environment store (spec/env.md section
 * 2); see include/sting/store.h. A port of the Go package env/store: the
 * on-disk format, ids, texts and command output are identical.
 */
#include "sting/store.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <libproc.h>
#include <sys/mount.h>
#include <sys/sysctl.h>
#else
#include <sys/random.h>
#include <sys/sendfile.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#endif

#include "sting/config.h"
#include "sting/http.h"

#define TMPFS_MAGIC_ 0x01021994
#define SMALL_OBJECT (64 << 10)

/* Darwin has no tmpfs RAM tier, /proc, sendfile, renameat2 or syncfs: the
 * host store still builds and materializes env trees for the guest install;
 * the durable-publish steps degrade to renameatx_np + fsync. */
#ifdef __APPLE__
#define st_mtim st_mtimespec
#ifndef RENAME_EXCL
#define RENAME_EXCL 0x00000004
#endif
extern int renameatx_np(int, const char *, int, const char *, unsigned int);
static int noreplace_rename(int ofd, const char *o, int nfd, const char *n)
{
	return renameatx_np(ofd, o, nfd, n, RENAME_EXCL);
}
static int sync_fs(int fd) { return fsync(fd); }
#else
static int noreplace_rename(int ofd, const char *o, int nfd, const char *n)
{
	return renameat2(ofd, o, nfd, n, RENAME_NOREPLACE);
}
static int sync_fs(int fd) { return syscall(SYS_syncfs, fd); }
#endif

/* ------------------------------------------------------------------ */
/* errors                                                              */

/* errno text as Go prints it: lowercase ("no such file or directory"). */
static const char *errtext(int e, char *buf, size_t n)
{
	snprintf(buf, n, "%s", strerror(e));
	for (char *p = buf; *p; p++)
		if (*p >= 'A' && *p <= 'Z')
			*p = (char)(*p - 'A' + 'a');
	return buf;
}

/* "<op> <path>: <errno text>" (Go's *os.PathError). Returns -1. */
static int path_err(const char *op, const char *path, int e)
{
	char b[128];
	st_seterr("%s %s: %s", op, path, errtext(e, b, sizeof b));
	return -1;
}

/* "rename <old> <new>: <errno text>" (Go's *os.LinkError). Returns -1. */
static int link_err(const char *op, const char *oldp, const char *newp, int e)
{
	char b[128];
	st_seterr("%s %s %s: %s", op, oldp, newp, errtext(e, b, sizeof b));
	return -1;
}

/* Go's strconv.Quote, for messages: printable UTF-8 kept, \a \b \f \n \r
 * \t \v, other control bytes and invalid bytes as \xNN. */
static void go_quote(st_buf *b, const char *s)
{
	const unsigned char *p = (const unsigned char *)s;
	st_buf_putc(b, '"');
	while (*p) {
		unsigned char c = *p;
		size_t l = 0;
		if (c >= 0xc2 && c <= 0xdf)
			l = 2;
		else if (c >= 0xe0 && c <= 0xef)
			l = 3;
		else if (c >= 0xf0 && c <= 0xf4)
			l = 4;
		if (l) {
			size_t i = 1;
			while (i < l && (p[i] & 0xc0) == 0x80)
				i++;
			if (i == l) {
				st_buf_put(b, p, l);
				p += l;
				continue;
			}
		}
		p++;
		switch (c) {
		case '"': st_buf_puts(b, "\\\""); break;
		case '\\': st_buf_puts(b, "\\\\"); break;
		case '\a': st_buf_puts(b, "\\a"); break;
		case '\b': st_buf_puts(b, "\\b"); break;
		case '\f': st_buf_puts(b, "\\f"); break;
		case '\n': st_buf_puts(b, "\\n"); break;
		case '\r': st_buf_puts(b, "\\r"); break;
		case '\t': st_buf_puts(b, "\\t"); break;
		case '\v': st_buf_puts(b, "\\v"); break;
		default:
			if (c < 0x20 || c >= 0x7f)
				st_buf_printf(b, "\\x%02x", c);
			else
				st_buf_putc(b, (char)c);
		}
	}
	st_buf_putc(b, '"');
}

/* st_seterr(prefix + go_quote(s) + suffix). Returns -1. */
static int quoted_err(const char *prefix, const char *s, const char *suffix)
{
	st_buf b = {0};
	go_quote(&b, s);
	st_seterr("%s%s%s", prefix, b.p, suffix);
	st_buf_free(&b);
	return -1;
}

/* TOML-quoted (toml.Quote, as the Go build's ref messages use). */
static int toml_quoted_err(const char *prefix, const char *s, const char *suffix)
{
	st_buf b = {0};
	st_config_quote(&b, s, strlen(s));
	st_seterr("%s%s%s", prefix, b.p, suffix);
	st_buf_free(&b);
	return -1;
}

/* ------------------------------------------------------------------ */
/* text helpers                                                        */

const char *st_fmtsize(int64_t n, char out[ST_FMT_MAX])
{
	if (n < 1024) {
		snprintf(out, ST_FMT_MAX, "%lld B", (long long)n);
		return out;
	}
	static const char *const units[] = {"KiB", "MiB", "GiB", "TiB"};
	int64_t unit = 1024;
	int i = 0;
	while (i + 1 < 4 && n >= unit * 1024) {
		unit *= 1024;
		i++;
	}
	int64_t d = n / unit * 10 + n % unit * 10 / unit;
	snprintf(out, ST_FMT_MAX, "%lld.%lld %s", (long long)(d / 10), (long long)(d % 10), units[i]);
	return out;
}

const char *st_fmtduration(int64_t us, char out[ST_FMT_MAX])
{
	snprintf(out, ST_FMT_MAX, "%lld.%lld ms", (long long)(us / 1000), (long long)(us % 1000 / 100));
	return out;
}

static inline bool needs_esc(unsigned char c)
{
	return c <= 0x20 || c == 0x7f || c == '%';
}

static const char upper_hex[] = "0123456789ABCDEF";
static const char lower_hex[] = "0123456789abcdef";

void st_esc(st_buf *b, const char *s, size_t n)
{
	size_t start = 0;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)s[i];
		if (!needs_esc(c))
			continue;
		if (i > start)
			st_buf_put(b, s + start, i - start);
		char e[3] = {'%', upper_hex[c >> 4], upper_hex[c & 15]};
		st_buf_put(b, e, 3);
		start = i + 1;
	}
	if (n > start)
		st_buf_put(b, s + start, n - start);
	else
		st_buf_put(b, "", 0);
}

static int unhex_upper(unsigned char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

int st_unesc(st_buf *b, const char *s, size_t n)
{
	st_buf_put(b, "", 0);
	size_t start = 0;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)s[i];
		if (c != '%') {
			if (needs_esc(c))
				return -1;
			continue;
		}
		if (i + 2 >= n)
			return -1;
		int hi = unhex_upper((unsigned char)s[i + 1]), lo = unhex_upper((unsigned char)s[i + 2]);
		if (hi < 0 || lo < 0)
			return -1;
		unsigned char v = (unsigned char)(hi << 4 | lo);
		if (!needs_esc(v))
			return -1;
		st_buf_put(b, s + start, i - start);
		st_buf_putc(b, (char)v);
		i += 2;
		start = i + 1;
	}
	if (n > start)
		st_buf_put(b, s + start, n - start);
	return 0;
}

void st_hex(const uint8_t *p, size_t n, char *out)
{
	for (size_t i = 0; i < n; i++) {
		out[2 * i] = lower_hex[p[i] >> 4];
		out[2 * i + 1] = lower_hex[p[i] & 15];
	}
	out[2 * n] = 0;
}

static void sha256_or_die(const void *p, size_t n, uint8_t out[32])
{
	if (st_sha256(p, n, out) < 0)
		st_die("sha256: %s", st_errmsg());
}

void st_text_id(const void *text, size_t n, char out[65])
{
	uint8_t sum[32];
	sha256_or_die(text, n, sum);
	st_hex(sum, 32, out);
}

bool st_valid_id(const char *s)
{
	size_t i = 0;
	for (; s[i]; i++) {
		char c = s[i];
		if (i >= 64 || !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
			return false;
	}
	return i == 64;
}

static bool is_hex_lower(const char *s)
{
	for (; *s; s++)
		if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f')))
			return false;
	return true;
}

static int unhex_lower(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	return -1;
}

/* 64 lowercase hex -> sum. */
static bool parse_sum(const char *s, size_t n, uint8_t sum[32])
{
	if (n != 64)
		return false;
	for (size_t i = 0; i < 32; i++) {
		int hi = unhex_lower(s[2 * i]), lo = unhex_lower(s[2 * i + 1]);
		if (hi < 0 || lo < 0)
			return false;
		sum[i] = (uint8_t)(hi << 4 | lo);
	}
	return true;
}

/* 4 octal digits. */
static bool parse_mode(const char *s, size_t n, uint32_t *mode)
{
	if (n != 4)
		return false;
	uint32_t m = 0;
	for (size_t i = 0; i < 4; i++) {
		if (s[i] < '0' || s[i] > '7')
			return false;
		m = m << 3 | (uint32_t)(s[i] - '0');
	}
	*mode = m;
	return true;
}

static void put_mode(char *p, uint32_t mode)
{
	p[0] = (char)('0' + (mode >> 9 & 7));
	p[1] = (char)('0' + (mode >> 6 & 7));
	p[2] = (char)('0' + (mode >> 3 & 7));
	p[3] = (char)('0' + (mode & 7));
}

bool st_valid_path(const char *p)
{
	if (!*p)
		return false;
	for (;;) {
		const char *e = strchr(p, '/');
		size_t n = e ? (size_t)(e - p) : strlen(p);
		if (n == 0 || (n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.'))
			return false;
		if (!e)
			return true;
		p = e + 1;
	}
}

int st_valid_ref_name(const char *name)
{
	size_t n = strlen(name);
	bool ok = n >= 1 && n <= 64 && !(n >= 4 && !strcmp(name + n - 4, ".log"));
	for (size_t i = 0; ok && i < n; i++) {
		char c = name[i];
		bool alnum = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
		ok = alnum || (i > 0 && (c == '.' || c == '_' || c == '-'));
	}
	if (!ok)
		return toml_quoted_err("", name, " is not a valid environment name");
	return 0;
}

void st_ram_name(const char *disk_dir, char out[17])
{
	char id[65];
	st_text_id(disk_dir, strlen(disk_dir), id);
	memcpy(out, id, 16);
	out[16] = 0;
}

void st_object_name(const uint8_t sum[32], uint32_t mode, char out[ST_OBJNAME_MAX])
{
	st_hex(sum, 32, out);
	out[64] = '-';
	put_mode(out + 65, mode);
	out[69] = 0;
}

/* objects/-relative name "<2 hex>/<62 hex>-<MODE>" (72 bytes + NUL). */
#define OBJREL_MAX 73
static void obj_rel(const uint8_t sum[32], uint32_t mode, char out[OBJREL_MAX])
{
	out[0] = lower_hex[sum[0] >> 4];
	out[1] = lower_hex[sum[0] & 15];
	out[2] = '/';
	st_hex(sum + 1, 31, out + 3);
	out[65] = '-';
	put_mode(out + 66, mode);
	out[70] = 0;
}

/* ------------------------------------------------------------------ */
/* string -> int32 hash map over (pointer, length) keys that stay valid */

typedef struct {
	const char *k;
	uint32_t len;
	int32_t v;
	uint64_t h;
} smap_slot;

typedef struct {
	smap_slot *s;
	size_t cap, n, used; /* used counts tombstones too */
} smap;

/* Pointer identity must not alias a pooled empty string literal. */
static char smap_tomb[1];

static uint64_t hash_bytes(const char *p, size_t n)
{
	uint64_t h = 1469598103934665603ULL;
	for (size_t i = 0; i < n; i++) {
		h ^= (unsigned char)p[i];
		h *= 1099511628211ULL;
	}
	return h ^ (h >> 29);
}

static void smap_free(smap *m)
{
	free(m->s);
	memset(m, 0, sizeof *m);
}

static void smap_rehash(smap *m, size_t cap)
{
	smap_slot *old = m->s;
	size_t ocap = m->cap;
	m->s = st_xcalloc(cap, sizeof *m->s);
	m->cap = cap;
	m->used = m->n;
	for (size_t i = 0; i < ocap; i++) {
		if (!old[i].k || old[i].k == smap_tomb)
			continue;
		size_t j = old[i].h & (cap - 1);
		while (m->s[j].k)
			j = (j + 1) & (cap - 1);
		m->s[j] = old[i];
	}
	free(old);
}

static smap_slot *smap_find(const smap *m, const char *k, size_t len, uint64_t h)
{
	if (!m->cap)
		return NULL;
	for (size_t j = h & (m->cap - 1);; j = (j + 1) & (m->cap - 1)) {
		smap_slot *s = &m->s[j];
		if (!s->k)
			return NULL;
		if (s->k != smap_tomb && s->h == h && s->len == len && !memcmp(s->k, k, len))
			return s;
	}
}

static int32_t smap_get(const smap *m, const char *k, size_t len)
{
	smap_slot *s = smap_find(m, k, len, hash_bytes(k, len));
	return s ? s->v : -1;
}

static void smap_put(smap *m, const char *k, size_t len, int32_t v)
{
	uint64_t h = hash_bytes(k, len);
	smap_slot *s = smap_find(m, k, len, h);
	if (s) {
		s->v = v;
		return;
	}
	if ((m->used + 1) * 4 >= m->cap * 3)
		smap_rehash(m, m->cap ? (m->n * 2 >= m->cap / 2 ? m->cap * 2 : m->cap) : 64);
	size_t j = h & (m->cap - 1);
	while (m->s[j].k && m->s[j].k != smap_tomb)
		j = (j + 1) & (m->cap - 1);
	if (!m->s[j].k)
		m->used++;
	m->s[j] = (smap_slot){k, (uint32_t)len, v, h};
	m->n++;
}

static void smap_del(smap *m, const char *k, size_t len)
{
	smap_slot *s = smap_find(m, k, len, hash_bytes(k, len));
	if (s) {
		s->k = smap_tomb;
		m->n--;
	}
}

/* ------------------------------------------------------------------ */
/* manifests                                                           */

static const char *const kind_names[] = {"pkg", "layer", "tree"};

st_manifest *st_manifest_new(st_manifest_kind kind)
{
	st_manifest *m = st_xcalloc(1, sizeof *m);
	m->kind = kind;
	m->arena = st_arena_new(16 << 10);
	return m;
}

void st_manifest_free(st_manifest *m)
{
	if (!m)
		return;
	free(m->meta);
	free(m->ent);
	st_arena_free(m->arena);
	free(m);
}

void st_manifest_add_meta(st_manifest *m, const char *key, const char *const *fields, size_t n)
{
	if (m->n_meta == m->cap_meta) {
		m->cap_meta = m->cap_meta ? m->cap_meta * 2 : 8;
		m->meta = st_xrealloc(m->meta, m->cap_meta * sizeof *m->meta);
	}
	st_meta *me = &m->meta[m->n_meta++];
	me->key = st_arena_strndup(m->arena, key, strlen(key));
	me->n = n;
	me->fields = n ? st_arena_alloc(m->arena, n * sizeof *me->fields) : NULL;
	for (size_t i = 0; i < n; i++)
		me->fields[i] = st_arena_strndup(m->arena, fields[i], strlen(fields[i]));
}

static st_entry *add_entry_raw(st_manifest *m)
{
	if (m->n_ent == m->cap_ent) {
		m->cap_ent = m->cap_ent ? m->cap_ent * 2 : 64;
		m->ent = st_xrealloc(m->ent, m->cap_ent * sizeof *m->ent);
	}
	return &m->ent[m->n_ent++];
}

st_entry *st_manifest_add(st_manifest *m, const st_entry *e)
{
	st_entry *d = add_entry_raw(m);
	*d = *e;
	d->path = st_arena_strndup(m->arena, e->path, strlen(e->path));
	d->target = e->target ? st_arena_strndup(m->arena, e->target, strlen(e->target)) : NULL;
	return d;
}

const char *const *st_manifest_get(const st_manifest *m, const char *key, size_t *n)
{
	for (size_t i = 0; i < m->n_meta; i++)
		if (!strcmp(m->meta[i].key, key)) {
			if (n)
				*n = m->meta[i].n;
			return m->meta[i].fields ? (const char *const *)m->meta[i].fields : (const char *const *)"";
		}
	if (n)
		*n = 0;
	return NULL;
}

static int ent_cmp(const void *a, const void *b)
{
	return strcmp(((const st_entry *)a)->path, ((const st_entry *)b)->path);
}

void st_manifest_sort(st_manifest *m)
{
	for (size_t i = 1; i < m->n_ent; i++)
		if (strcmp(m->ent[i - 1].path, m->ent[i].path) > 0) {
			qsort(m->ent, m->n_ent, sizeof *m->ent, ent_cmp);
			return;
		}
}

static bool valid_key(const char *k)
{
	if (!*k)
		return false;
	for (; *k; k++)
		if (needs_esc((unsigned char)*k))
			return false;
	return true;
}

static size_t parent_len(const char *p, size_t n)
{
	while (n > 0 && p[n - 1] != '/')
		n--;
	return n ? n - 1 : 0;
}

/* The rules of section 2.4 on a sorted manifest. */
static int manifest_check(const st_manifest *m)
{
	for (size_t i = 0; i < m->n_meta; i++)
		if (!valid_key(m->meta[i].key))
			return quoted_err("invalid metadata key ", m->meta[i].key, "");
	if (m->kind == ST_KIND_LAYER) {
		const st_meta *a = m->meta, *b = m->meta + 1;
		if (m->n_meta != 2 || strcmp(a->key, "kind") || a->n != 1 ||
		    (strcmp(a->fields[0], "scripts") && strcmp(a->fields[0], "commit")) || strcmp(b->key, "base") ||
		    b->n != 1 || !st_valid_id(b->fields[0])) {
			st_seterr("a layer manifest has exactly the lines kind scripts|commit and base <tree id>");
			return -1;
		}
	}
	if (m->kind == ST_KIND_TREE && m->n_meta) {
		st_seterr("a tree manifest has no metadata lines");
		return -1;
	}
	smap dirs = {0};
	int rc = -1;
	for (size_t i = 0; i < m->n_ent; i++) {
		const st_entry *e = &m->ent[i];
		if (!st_valid_path(e->path)) {
			quoted_err("invalid path ", e->path, "");
			goto out;
		}
		if (i > 0 && !strcmp(m->ent[i - 1].path, e->path)) {
			quoted_err("path listed twice: ", e->path, "");
			goto out;
		}
		if (e->mode > 07777) {
			quoted_err("invalid mode at ", e->path, "");
			goto out;
		}
		switch (e->type) {
		case ST_ENT_DIR: break;
		case ST_ENT_FILE:
			if (e->size < 0) {
				quoted_err("negative size at ", e->path, "");
				goto out;
			}
			break;
		case ST_ENT_SYMLINK:
			if (e->mode != 0777 || !e->target || !*e->target) {
				quoted_err("a symlink is l 0777 with a non-empty target: ", e->path, "");
				goto out;
			}
			break;
		case ST_ENT_WHITEOUT:
		case ST_ENT_OPAQUE:
			if (m->kind != ST_KIND_LAYER) {
				quoted_err("w and o entries are only allowed in layers: ", e->path, "");
				goto out;
			}
			if (e->type == ST_ENT_WHITEOUT && e->mode != 0) {
				quoted_err("a whiteout is w 0000: ", e->path, "");
				goto out;
			}
			break;
		default: quoted_err("invalid entry type at ", e->path, ""); goto out;
		}
		if (m->kind == ST_KIND_TREE) {
			size_t n = strlen(e->path), pl = parent_len(e->path, n);
			if (pl && smap_get(&dirs, e->path, pl) < 0) {
				quoted_err("tree manifest lacks the parent directory of ", e->path, "");
				goto out;
			}
			if (e->type == ST_ENT_DIR)
				smap_put(&dirs, e->path, n, 1);
		}
	}
	rc = 0;
out:
	smap_free(&dirs);
	return rc;
}

static void put_meta_lines(st_buf *b, const st_meta *meta, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		st_buf_puts(b, meta[i].key);
		for (size_t j = 0; j < meta[i].n; j++) {
			st_buf_putc(b, ' ');
			st_esc(b, meta[i].fields[j], strlen(meta[i].fields[j]));
		}
		st_buf_putc(b, '\n');
	}
}

static void put_entry(st_buf *b, const st_entry *e)
{
	char line[96];
	size_t n = 0;
	line[n++] = e->type;
	line[n++] = ' ';
	put_mode(line + n, e->mode);
	n += 4;
	if (e->type == ST_ENT_FILE) {
		n += (size_t)snprintf(line + n, sizeof line - n, " %lld ", (long long)e->size);
		st_hex(e->sum, 32, line + n);
		n += 64;
		line[n++] = ' ';
	} else {
		memcpy(line + n, " - - ", 5);
		n += 5;
	}
	st_buf_put(b, line, n);
	st_esc(b, e->path, strlen(e->path));
	if (e->type == ST_ENT_SYMLINK) {
		st_buf_putc(b, ' ');
		st_esc(b, e->target, strlen(e->target));
	}
	st_buf_putc(b, '\n');
}

int st_manifest_encode(st_manifest *m, st_buf *out)
{
	if ((unsigned)m->kind > ST_KIND_TREE) {
		st_seterr("unknown manifest kind");
		return -1;
	}
	st_manifest_sort(m);
	if (manifest_check(m) < 0)
		return -1;
	st_buf_grow(out, 16 + m->n_ent * 96);
	st_buf_printf(out, "sting-%s-v1\n", kind_names[m->kind]);
	put_meta_lines(out, m->meta, m->n_meta);
	st_buf_putc(out, '\n');
	for (size_t i = 0; i < m->n_ent; i++)
		put_entry(out, &m->ent[i]);
	return 0;
}

int st_manifest_id(st_manifest *m, char id[65])
{
	st_buf b = {0};
	int rc = st_manifest_encode(m, &b);
	if (rc == 0)
		st_text_id(b.p, b.n, id);
	st_buf_free(&b);
	return rc;
}

/* Splits [p, end) at ' ' into at most max fields; returns the count, or
 * max + 1 when there are more. */
static size_t split_fields(const char *p, const char *end, const char **f, size_t *fl, size_t max)
{
	size_t n = 0;
	for (;;) {
		const char *sp = memchr(p, ' ', (size_t)(end - p));
		const char *fe = sp ? sp : end;
		if (n == max)
			return max + 1;
		f[n] = p;
		fl[n] = (size_t)(fe - p);
		n++;
		if (!sp)
			return n;
		p = sp + 1;
	}
}

/* Unescapes into the arena; NULL when not canonical or holding a NUL. */
static char *unesc_dup(st_arena *a, st_buf *tmp, const char *s, size_t n)
{
	st_buf_reset(tmp);
	if (st_unesc(tmp, s, n) < 0 || memchr(tmp->p, 0, tmp->n))
		return NULL;
	return st_arena_strndup(a, tmp->p, tmp->n);
}

/* A metadata line into m (or, with m NULL, only checked). */
static int parse_meta_line(st_arena *a, st_buf *tmp, const char *l, const char *end, st_meta *out)
{
	size_t nf = 1;
	for (const char *q = l; q < end; q++)
		nf += *q == ' ';
	const char **f = st_xmalloc(nf * sizeof *f);
	size_t *fl = st_xmalloc(nf * sizeof *fl);
	split_fields(l, end, f, fl, nf);
	int rc = -1;
	char *key = st_arena_strndup(a, f[0], fl[0]);
	if (!valid_key(key) || memchr(f[0], 0, fl[0])) {
		st_seterr("invalid metadata line");
		goto out;
	}
	out->key = key;
	out->n = nf - 1;
	out->fields = out->n ? st_arena_alloc(a, out->n * sizeof *out->fields) : NULL;
	for (size_t i = 1; i < nf; i++) {
		out->fields[i - 1] = unesc_dup(a, tmp, f[i], fl[i]);
		if (!out->fields[i - 1]) {
			st_buf q = {0};
			char *line = st_xstrndup(l, (size_t)(end - l));
			go_quote(&q, line);
			st_seterr("invalid escape in metadata line %s", q.p);
			free(line);
			st_buf_free(&q);
			goto out;
		}
	}
	rc = 0;
out:
	free(f);
	free(fl);
	return rc;
}

static int parse_entry_line(st_arena *a, st_buf *tmp, const char *l, const char *end, st_entry *e)
{
	const char *f[7];
	size_t fl[7];
	size_t n = split_fields(l, end, f, fl, 6);
	memset(e, 0, sizeof *e);
	if (n < 5 || fl[0] != 1) {
		st_seterr("invalid entry");
		return -1;
	}
	e->type = f[0][0];
	if (!parse_mode(f[1], fl[1], &e->mode)) {
		st_seterr("invalid mode");
		return -1;
	}
	size_t want = e->type == ST_ENT_SYMLINK ? 6 : 5;
	if (n != want) {
		st_seterr("invalid entry");
		return -1;
	}
	if (e->type == ST_ENT_FILE) {
		/* canonical decimal: no sign, no leading zeros, within int64 */
		bool ok = fl[2] > 0 && fl[2] <= 19 && !(fl[2] > 1 && f[2][0] == '0');
		int64_t v = 0;
		for (size_t i = 0; ok && i < fl[2]; i++) {
			char c = f[2][i];
			if (c < '0' || c > '9' || v > (INT64_MAX - (c - '0')) / 10)
				ok = false;
			else
				v = v * 10 + (c - '0');
		}
		if (!ok) {
			st_seterr("invalid size");
			return -1;
		}
		e->size = v;
		if (!parse_sum(f[3], fl[3], e->sum)) {
			st_seterr("invalid sha256");
			return -1;
		}
	} else if (fl[2] != 1 || f[2][0] != '-' || fl[3] != 1 || f[3][0] != '-') {
		st_seterr("invalid entry");
		return -1;
	}
	e->path = unesc_dup(a, tmp, f[4], fl[4]);
	if (!e->path) {
		st_seterr("invalid escape in path");
		return -1;
	}
	if (n == 6) { /* Only symlinks have a sixth field (checked above). */
		e->target = unesc_dup(a, tmp, f[5], fl[5]);
		if (!e->target) {
			st_seterr("invalid escape in target");
			return -1;
		}
	}
	return 0;
}

st_manifest *st_manifest_parse(const char *text, size_t n)
{
	if (!n || text[n - 1] != '\n') {
		st_seterr("manifest does not end in a newline");
		return NULL;
	}
	const char *end = text + n - 1; /* lines are [p, end) split at '\n' */
	const char *nl = memchr(text, '\n', n);
	size_t l0 = (size_t)(nl - text);
	st_manifest_kind kind;
	if (l0 == 12 && !memcmp(text, "sting-pkg-v1", 12))
		kind = ST_KIND_PKG;
	else if (l0 == 14 && !memcmp(text, "sting-layer-v1", 14))
		kind = ST_KIND_LAYER;
	else if (l0 == 13 && !memcmp(text, "sting-tree-v1", 13))
		kind = ST_KIND_TREE;
	else {
		st_seterr("not a manifest");
		return NULL;
	}
	st_manifest *m = st_manifest_new(kind);
	st_buf tmp = {0};
	const char *p = nl + 1;
	bool blank = false;
	/* metadata until the empty line */
	while (p <= end) {
		const char *le = memchr(p, '\n', (size_t)(end - p) + 1);
		if (le == p) {
			blank = true;
			p = le + 1;
			break;
		}
		if (m->n_meta == m->cap_meta) {
			m->cap_meta = m->cap_meta ? m->cap_meta * 2 : 8;
			m->meta = st_xrealloc(m->meta, m->cap_meta * sizeof *m->meta);
		}
		if (parse_meta_line(m->arena, &tmp, p, le, &m->meta[m->n_meta]) < 0)
			goto fail;
		m->n_meta++;
		p = le + 1;
	}
	if (!blank) {
		st_seterr("manifest lacks the empty line before its entries");
		goto fail;
	}
	size_t line = 2 + m->n_meta + 1;
	while (p <= end) {
		const char *le = memchr(p, '\n', (size_t)(end - p) + 1);
		st_entry *e = add_entry_raw(m);
		if (parse_entry_line(m->arena, &tmp, p, le, e) < 0) {
			st_seterr("line %zu: %s", line, st_errmsg());
			goto fail;
		}
		line++;
		p = le + 1;
	}
	for (size_t j = 1; j < m->n_ent; j++)
		if (strcmp(m->ent[j - 1].path, m->ent[j].path) >= 0) {
			st_seterr("entries are not sorted by path");
			goto fail;
		}
	if (manifest_check(m) < 0)
		goto fail;
	st_buf_free(&tmp);
	return m;
fail:
	st_buf_free(&tmp);
	st_manifest_free(m);
	return NULL;
}

/* Object identity for dedup: sum and mode. */
static uint64_t obj_hash(const uint8_t sum[32], uint32_t mode)
{
	uint64_t h;
	memcpy(&h, sum, 8);
	return h ^ (uint64_t)mode * 0x9e3779b97f4a7c15ULL;
}

st_entry *st_manifest_objects(const st_manifest *m, size_t *n)
{
	size_t cap = 16;
	while (cap < (m->n_ent + m->n_meta) * 2)
		cap *= 2;
	const st_entry **set = st_xcalloc(cap, sizeof *set);
	st_entry *out = st_xmalloc((m->n_ent + m->n_meta + 1) * sizeof *out);
	size_t k = 0;
	/* script lines are converted into entries stored after the real ones */
	for (size_t pass = 0; pass < 2; pass++) {
		size_t count = pass ? m->n_meta : m->n_ent;
		for (size_t i = 0; i < count; i++) {
			st_entry tmp;
			const st_entry *e;
			if (!pass) {
				e = &m->ent[i];
				if (e->type != ST_ENT_FILE)
					continue;
			} else {
				const st_meta *me = &m->meta[i];
				if (strcmp(me->key, "script") || me->n != 3)
					continue;
				memset(&tmp, 0, sizeof tmp);
				if (!parse_sum(me->fields[1], strlen(me->fields[1]), tmp.sum))
					continue;
				tmp.type = ST_ENT_FILE;
				tmp.mode = 0755;
				tmp.size = strtoll(me->fields[2], NULL, 10);
				tmp.path = me->fields[0];
				e = &tmp;
			}
			size_t j = obj_hash(e->sum, e->mode) & (cap - 1);
			bool dup = false;
			while (set[j]) {
				if (set[j]->mode == e->mode && !memcmp(set[j]->sum, e->sum, 32)) {
					dup = true;
					break;
				}
				j = (j + 1) & (cap - 1);
			}
			if (dup)
				continue;
			out[k] = *e;
			set[j] = &out[k];
			k++;
		}
	}
	free(set);
	*n = k;
	return out;
}

/* ------------------------------------------------------------------ */
/* trees (section 2.5)                                                 */

struct tnode {
	st_entry e;
	int32_t parent, first, next, prev;
	bool alive;
};

struct st_tree {
	struct tnode *n;
	size_t nn, cap;
	smap map;
	st_arena *arena;
	size_t live; /* entries, the root not counted */
};

static int32_t tree_node(st_tree *t, const st_entry *e, const char *path, size_t len)
{
	if (t->nn == t->cap) {
		t->cap = t->cap ? t->cap * 2 : 256;
		t->n = st_xrealloc(t->n, t->cap * sizeof *t->n);
	}
	int32_t i = (int32_t)t->nn++;
	struct tnode *n = &t->n[i];
	n->e = *e;
	n->e.path = st_arena_strndup(t->arena, path, len);
	n->e.target = e->type == ST_ENT_SYMLINK && e->target ? st_arena_strndup(t->arena, e->target, strlen(e->target))
							     : NULL;
	n->parent = n->first = n->next = n->prev = -1;
	n->alive = true;
	return i;
}

st_tree *st_tree_new(void)
{
	st_tree *t = st_xcalloc(1, sizeof *t);
	t->arena = st_arena_new(64 << 10);
	st_entry root = {.type = ST_ENT_DIR, .mode = 0755, .path = ""};
	int32_t r = tree_node(t, &root, "", 0);
	smap_put(&t->map, t->n[r].e.path, 0, r);
	return t;
}

void st_tree_free(st_tree *t)
{
	if (!t)
		return;
	free(t->n);
	smap_free(&t->map);
	st_arena_free(t->arena);
	free(t);
}

size_t st_tree_len(const st_tree *t)
{
	return t->live;
}

const st_entry *st_tree_get(const st_tree *t, const char *path)
{
	if (!*path)
		return NULL;
	int32_t i = smap_get(&t->map, path, strlen(path));
	return i < 0 ? NULL : &t->n[i].e;
}

static void tree_link(st_tree *t, int32_t parent, int32_t c)
{
	struct tnode *p = &t->n[parent], *n = &t->n[c];
	n->parent = parent;
	n->prev = -1;
	n->next = p->first;
	if (p->first >= 0)
		t->n[p->first].prev = c;
	p->first = c;
}

static void tree_unlink(st_tree *t, int32_t c)
{
	struct tnode *n = &t->n[c];
	if (n->prev >= 0)
		t->n[n->prev].next = n->next;
	else if (n->parent >= 0)
		t->n[n->parent].first = n->next;
	if (n->next >= 0)
		t->n[n->next].prev = n->prev;
	n->parent = n->next = n->prev = -1;
}

static void tree_remove_kids(st_tree *t, int32_t i)
{
	for (int32_t c = t->n[i].first; c >= 0;) {
		int32_t next = t->n[c].next;
		if (t->n[c].first >= 0)
			tree_remove_kids(t, c);
		smap_del(&t->map, t->n[c].e.path, strlen(t->n[c].e.path));
		t->n[c].alive = false;
		t->live--;
		c = next;
	}
	t->n[i].first = -1;
}

static void tree_remove_node(st_tree *t, int32_t i)
{
	tree_remove_kids(t, i);
	tree_unlink(t, i);
	smap_del(&t->map, t->n[i].e.path, strlen(t->n[i].e.path));
	t->n[i].alive = false;
	t->live--;
}

void st_tree_remove(st_tree *t, const char *path)
{
	if (!*path)
		return;
	int32_t i = smap_get(&t->map, path, strlen(path));
	if (i > 0)
		tree_remove_node(t, i);
}

/* Makes path[0..len) a directory, creating ancestors as d 0755. */
static int32_t tree_ensure_dir(st_tree *t, const char *path, size_t len)
{
	int32_t i = smap_get(&t->map, path, len);
	if (i >= 0 && t->n[i].e.type == ST_ENT_DIR)
		return i;
	if (i > 0)
		tree_remove_node(t, i);
	int32_t p = tree_ensure_dir(t, path, parent_len(path, len));
	st_entry d = {.type = ST_ENT_DIR, .mode = 0755};
	i = tree_node(t, &d, path, len);
	smap_put(&t->map, t->n[i].e.path, len, i);
	tree_link(t, p, i);
	t->live++;
	return i;
}

void st_tree_set(st_tree *t, const st_entry *e)
{
	size_t len = strlen(e->path);
	int32_t i = smap_get(&t->map, e->path, len);
	if (i > 0 && t->n[i].e.type == ST_ENT_DIR && e->type == ST_ENT_DIR) {
		const char *p = t->n[i].e.path;
		t->n[i].e = *e;
		t->n[i].e.path = p;
		t->n[i].e.target = NULL;
		return;
	}
	if (i > 0)
		tree_remove_node(t, i);
	int32_t p = tree_ensure_dir(t, e->path, parent_len(e->path, len));
	i = tree_node(t, e, e->path, len);
	smap_put(&t->map, t->n[i].e.path, len, i);
	tree_link(t, p, i);
	t->live++;
}

int st_tree_apply(st_tree *t, const st_manifest *m)
{
	for (size_t k = 0; k < m->n_ent; k++) {
		st_entry e = m->ent[k];
		switch (e.type) {
		case ST_ENT_WHITEOUT: st_tree_remove(t, e.path); break;
		case ST_ENT_OPAQUE: {
			int32_t i = smap_get(&t->map, e.path, strlen(e.path));
			if (i > 0 && t->n[i].e.type == ST_ENT_DIR)
				tree_remove_kids(t, i);
			e.type = ST_ENT_DIR;
			st_tree_set(t, &e);
			break;
		}
		case ST_ENT_DIR:
		case ST_ENT_FILE:
		case ST_ENT_SYMLINK: st_tree_set(t, &e); break;
		default: return quoted_err("invalid entry type at ", e.path, "");
		}
	}
	return 0;
}

st_tree *st_tree_from_manifest(const st_manifest *m)
{
	if (m->kind != ST_KIND_TREE) {
		st_seterr("not a tree manifest");
		return NULL;
	}
	st_tree *t = st_tree_new();
	for (size_t i = 0; i < m->n_ent; i++)
		st_tree_set(t, &m->ent[i]);
	return t;
}

static const st_tree *sort_tree;
static int node_cmp(const void *a, const void *b)
{
	return strcmp(sort_tree->n[*(const int32_t *)a].e.path, sort_tree->n[*(const int32_t *)b].e.path);
}

static pthread_mutex_t sort_mu = PTHREAD_MUTEX_INITIALIZER;

st_manifest *st_tree_manifest(const st_tree *t)
{
	int32_t *idx = st_xmalloc((t->live + 1) * sizeof *idx);
	size_t k = 0;
	for (size_t i = 1; i < t->nn; i++)
		if (t->n[i].alive)
			idx[k++] = (int32_t)i;
	pthread_mutex_lock(&sort_mu);
	sort_tree = t;
	qsort(idx, k, sizeof *idx, node_cmp);
	pthread_mutex_unlock(&sort_mu);
	st_manifest *m = st_manifest_new(ST_KIND_TREE);
	m->cap_ent = k ? k : 1;
	m->ent = st_xmalloc(m->cap_ent * sizeof *m->ent);
	for (size_t i = 0; i < k; i++)
		st_manifest_add(m, &t->n[idx[i]].e);
	free(idx);
	return m;
}

static bool same_entry(const st_entry *x, const st_entry *y)
{
	if (x->type != y->type || x->mode != y->mode || x->size != y->size || memcmp(x->sum, y->sum, 32))
		return false;
	const char *a = x->target ? x->target : "", *b = y->target ? y->target : "";
	return !strcmp(a, b);
}

size_t st_diff_trees(const st_manifest *a, const st_manifest *b, st_tree_change **out)
{
	size_t cap = 16, n = 0, i = 0, j = 0;
	st_tree_change *c = st_xmalloc(cap * sizeof *c);
	while (i < a->n_ent || j < b->n_ent) {
		if (n + 1 > cap) {
			cap *= 2;
			c = st_xrealloc(c, cap * sizeof *c);
		}
		if (j == b->n_ent || (i < a->n_ent && strcmp(a->ent[i].path, b->ent[j].path) < 0)) {
			c[n++] = (st_tree_change){'D', a->ent[i++].path};
		} else if (i == a->n_ent || strcmp(b->ent[j].path, a->ent[i].path) < 0) {
			c[n++] = (st_tree_change){'A', b->ent[j++].path};
		} else {
			if (!same_entry(&a->ent[i], &b->ent[j]))
				c[n++] = (st_tree_change){'M', a->ent[i].path};
			i++;
			j++;
		}
	}
	*out = c;
	return n;
}

/* ------------------------------------------------------------------ */
/* env objects                                                         */

bool st_env_committed(const st_env *e)
{
	return e->parent && *e->parent;
}

static void meta_line(st_buf *b, const char *key, int n, ...)
{
	va_list ap;
	va_start(ap, n);
	st_buf_puts(b, key);
	for (int i = 0; i < n; i++) {
		const char *f = va_arg(ap, const char *);
		st_buf_putc(b, ' ');
		st_esc(b, f, strlen(f));
	}
	va_end(ap);
	st_buf_putc(b, '\n');
}

static void env_text(const st_env *e, bool layer_tree, st_buf *b)
{
	st_buf_puts(b, "sting-env-v1\n");
	if (st_env_committed(e)) {
		meta_line(b, "parent", 1, e->parent);
	} else {
		meta_line(b, "arch", 1, e->arch ? e->arch : "");
		meta_line(b, "alpine", 1, e->alpine ? e->alpine : "");
		meta_line(b, "mirror", 1, e->mirror ? e->mirror : "");
		for (size_t i = 0; i < e->n_repos; i++)
			meta_line(b, "repository", 3, e->repos[i].tag, e->repos[i].type, e->repos[i].url);
		for (size_t i = 0; i < e->n_world; i++)
			meta_line(b, "world", 1, e->world[i]);
		meta_line(b, "scripts", 1, e->scripts ? "true" : "false");
		if (e->nix_cache && *e->nix_cache)
			meta_line(b, "nix-cache", 1, e->nix_cache);
		for (size_t i = 0; i < e->n_pkgs; i++)
			meta_line(b, "pkg", 2, e->pkgs[i].id, e->pkgs[i].label);
	}
	if (layer_tree) {
		meta_line(b, "layer", 1, e->layer ? e->layer : "");
		meta_line(b, "tree", 1, e->tree ? e->tree : "");
	}
}

int st_env_encode(const st_env *e, st_buf *out)
{
	if (!e->layer || !st_valid_id(e->layer) || !e->tree || !st_valid_id(e->tree) ||
	    (st_env_committed(e) && !st_valid_id(e->parent))) {
		st_seterr("env object needs layer and tree ids");
		return -1;
	}
	for (size_t i = 0; i < e->n_pkgs; i++)
		if (!st_valid_id(e->pkgs[i].id))
			return quoted_err("invalid package manifest id ", e->pkgs[i].id, "");
	env_text(e, true, out);
	return 0;
}

void st_env_build_key(const st_env *e, char out[65])
{
	st_buf b = {0};
	env_text(e, false, &b);
	st_text_id(b.p, b.n, out);
	st_buf_free(&b);
}

void st_env_free(st_env *e)
{
	if (!e)
		return;
	free((void *)e->repos);
	free((void *)e->world);
	free((void *)e->pkgs);
	st_arena_free(e->arena);
	free(e);
}

st_env *st_env_parse(const char *text, size_t n)
{
	static const char head[] = "sting-env-v1\n";
	if (!n || text[n - 1] != '\n' || n < sizeof head - 1 || memcmp(text, head, sizeof head - 1)) {
		st_seterr("not an env object");
		return NULL;
	}
	st_env *e = st_xcalloc(1, sizeof *e);
	e->arena = st_arena_new(4096);
	st_env_repo *repos = NULL;
	const char **world = NULL;
	st_pkgref *pkgs = NULL;
	size_t cr = 0, cw = 0, cp = 0;
	st_buf tmp = {0};
	const char *end = text + n - 1;
	const char *p = text + sizeof head - 1;
	/* Go splits the text without its final newline at '\n' and skips the
	 * first line: "sting-env-v1\n" alone leaves one empty line. */
	bool any = false;
	for (;;) {
		const char *le = p <= end ? memchr(p, '\n', (size_t)(end - p) + 1) : NULL;
		if (!le) {
			if (any || p > end)
				break;
			le = end;
		}
		if (p > end)
			break;
		any = true;
		st_meta m;
		if (parse_meta_line(e->arena, &tmp, p, le, &m) < 0)
			goto fail;
		bool one = m.n == 1;
		if (!strcmp(m.key, "parent") && one)
			e->parent = m.fields[0];
		else if (!strcmp(m.key, "arch") && one)
			e->arch = m.fields[0];
		else if (!strcmp(m.key, "alpine") && one)
			e->alpine = m.fields[0];
		else if (!strcmp(m.key, "mirror") && one)
			e->mirror = m.fields[0];
		else if (!strcmp(m.key, "repository") && m.n == 3) {
			if (e->n_repos == cr)
				repos = st_xrealloc(repos, (cr = cr ? cr * 2 : 4) * sizeof *repos);
			repos[e->n_repos++] = (st_env_repo){m.fields[0], m.fields[1], m.fields[2]};
		} else if (!strcmp(m.key, "world") && one) {
			if (e->n_world == cw)
				world = st_xrealloc(world, (cw = cw ? cw * 2 : 8) * sizeof *world);
			world[e->n_world++] = m.fields[0];
		} else if (!strcmp(m.key, "scripts") && one &&
			   (!strcmp(m.fields[0], "true") || !strcmp(m.fields[0], "false")))
			e->scripts = !strcmp(m.fields[0], "true");
		else if (!strcmp(m.key, "nix-cache") && one)
			e->nix_cache = m.fields[0];
		else if (!strcmp(m.key, "pkg") && m.n == 2) {
			if (e->n_pkgs == cp)
				pkgs = st_xrealloc(pkgs, (cp = cp ? cp * 2 : 16) * sizeof *pkgs);
			pkgs[e->n_pkgs++] = (st_pkgref){m.fields[0], m.fields[1]};
		} else if (!strcmp(m.key, "layer") && one)
			e->layer = m.fields[0];
		else if (!strcmp(m.key, "tree") && one)
			e->tree = m.fields[0];
		else {
			st_seterr("invalid env object");
			goto fail;
		}
		p = le + 1;
	}
	e->repos = repos;
	e->world = world;
	e->pkgs = pkgs;
	repos = NULL;
	world = NULL;
	pkgs = NULL;
	st_buf_reset(&tmp);
	if (st_env_encode(e, &tmp) < 0 || tmp.n != n || memcmp(tmp.p, text, n)) {
		st_seterr("invalid env object");
		goto fail;
	}
	st_buf_free(&tmp);
	return e;
fail:
	st_buf_free(&tmp);
	free(repos);
	free(world);
	free(pkgs);
	st_env_free(e);
	return NULL;
}

/* ------------------------------------------------------------------ */
/* paths and processes                                                 */

static char *xasprintf(const char *fmt, ...) ST_PRINTF(1, 2);
static char *xasprintf(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	char *s = NULL;
	int n = vasprintf(&s, fmt, ap);
	va_end(ap);
	if (n < 0 || !s)
		st_die("out of memory");
	return s;
}

/* Go's filepath.Clean (Unix), malloc'd. */
static char *path_clean(const char *p)
{
	size_t n = strlen(p);
	if (!n)
		return st_xstrndup(".", 1);
	bool rooted = p[0] == '/';
	char *out = st_xmalloc(n + 2);
	size_t r = 0, w = 0, dotdot = 0;
	if (rooted) {
		out[w++] = '/';
		r = dotdot = 1;
	}
	while (r < n) {
		if (p[r] == '/')
			r++;
		else if (p[r] == '.' && (r + 1 == n || p[r + 1] == '/'))
			r++;
		else if (p[r] == '.' && p[r + 1] == '.' && (r + 2 == n || p[r + 2] == '/')) {
			r += 2;
			if (w > dotdot) {
				w--;
				while (w > dotdot && out[w] != '/')
					w--;
			} else if (!rooted) {
				if (w > 0)
					out[w++] = '/';
				out[w++] = '.';
				out[w++] = '.';
				dotdot = w;
			}
		} else {
			if ((rooted && w != 1) || (!rooted && w != 0))
				out[w++] = '/';
			for (; r < n && p[r] != '/'; r++)
				out[w++] = p[r];
		}
	}
	if (!w)
		out[w++] = '.';
	out[w] = 0;
	return out;
}

/* mkdir -p with mode; -1 with a Go-style error. */
static int mkdir_all(const char *path, mode_t mode)
{
	struct stat st;
	if (stat(path, &st) == 0) {
		if (S_ISDIR(st.st_mode))
			return 0;
		return path_err("mkdir", path, ENOTDIR);
	}
	char *p = st_xstrndup(path, strlen(path));
	size_t n = strlen(p);
	while (n > 1 && p[n - 1] == '/')
		p[--n] = 0;
	char *slash = strrchr(p, '/');
	if (slash && slash != p) {
		*slash = 0;
		if (mkdir_all(p, mode) < 0) {
			free(p);
			return -1;
		}
		*slash = '/';
	}
	if (mkdir(p, mode) < 0) {
		int e = errno;
		if (!(lstat(p, &st) == 0 && S_ISDIR(st.st_mode))) {
			path_err("mkdir", p, e);
			free(p);
			return -1;
		}
	}
	free(p);
	return 0;
}

/* The process start time (boot-relative, unique per boot) into out; false
 * when unreadable. Field 22 of /proc/<pid>/stat on Linux, proc_pidinfo's
 * pbi_start_tvsec on Darwin. */
static bool proc_start(long pid, char *out, size_t cap)
{
#ifdef __APPLE__
	struct proc_bsdinfo bi;
	if (proc_pidinfo((int)pid, PROC_PIDTBSDINFO, 0, &bi, sizeof bi) != (int)sizeof bi)
		return false;
	snprintf(out, cap, "%llu", (unsigned long long)bi.pbi_start_tvsec);
	return true;
#else
	char path[64], buf[1024];
	snprintf(path, sizeof path, "/proc/%ld/stat", pid);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	ssize_t n = read(fd, buf, sizeof buf - 1);
	close(fd);
	if (n <= 0)
		return false;
	buf[n] = 0;
	char *p = strrchr(buf, ')');
	if (!p)
		return false;
	p++;
	/* fields after ")" start at field 3; field 22 is the 20th */
	for (int f = 0; f < 20; f++) {
		while (*p == ' ' || *p == '\n' || *p == '\t')
			p++;
		if (!*p)
			return false;
		char *s = p;
		while (*p && *p != ' ' && *p != '\n' && *p != '\t')
			p++;
		if (f == 19) {
			size_t l = (size_t)(p - s);
			if (l + 1 > cap)
				return false;
			memcpy(out, s, l);
			out[l] = 0;
			return true;
		}
	}
	return false;
#endif
}

/* "<pid>-<starttime>" of this process (recomputed after a fork). */
static pthread_mutex_t self_mu = PTHREAD_MUTEX_INITIALIZER;
static pid_t self_pid;
static char self_id[64];

static void self_name(char out[64])
{
	pthread_mutex_lock(&self_mu);
	pid_t pid = getpid();
	if (pid != self_pid) {
		char st[32] = "";
		proc_start(pid, st, sizeof st);
		snprintf(self_id, sizeof self_id, "%ld-%s", (long)pid, st);
		self_pid = pid;
	}
	memcpy(out, self_id, 64);
	pthread_mutex_unlock(&self_mu);
}

/* Whether the "<pid>-<starttime>" prefix of name is a running process. */
static bool alive(const char *name)
{
	const char *d = strchr(name, '-');
	if (!d || d == name)
		return false;
	long pid = 0;
	for (const char *p = name; p < d; p++) {
		if (*p < '0' || *p > '9' || pid > 1000000000)
			return false;
		pid = pid * 10 + (*p - '0');
	}
	if (pid <= 0)
		return false;
	const char *s = d + 1, *e = strchr(s, '-');
	size_t sl = e ? (size_t)(e - s) : strlen(s);
	char st[32];
	return proc_start(pid, st, sizeof st) && strlen(st) == sl && !memcmp(st, s, sl);
}

/* "<pid>-<starttime>-<16 random hex>[-<purpose>]" */
static void tmp_name(st_buf *b, const char *purpose)
{
	char self[64], hex[17];
	uint8_t r[8] = {0};
	self_name(self);
#ifdef __APPLE__
	arc4random_buf(r, sizeof r);
#else
	for (size_t got = 0; got < sizeof r;) {
		ssize_t n = getrandom(r + got, sizeof r - got, 0);
		if (n < 0 && errno != EINTR)
			st_die("getrandom: %s", strerror(errno));
		if (n > 0)
			got += (size_t)n;
	}
#endif
	st_hex(r, 8, hex);
	st_buf_printf(b, "%s-%s", self, hex);
	if (purpose && *purpose)
		st_buf_printf(b, "-%s", purpose);
}

static bool is_tmpfs(const char *path)
{
#ifdef __APPLE__
	(void)path;
	return false; /* no tmpfs RAM tier off Linux */
#else
	struct statfs st;
	return statfs(path, &st) == 0 && (uint32_t)st.f_type == TMPFS_MAGIC_;
#endif
}

static int write_all(int fd, const void *p, size_t n)
{
	const char *c = p;
	while (n) {
		ssize_t w = write(fd, c, n);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		c += w;
		n -= (size_t)w;
	}
	return 0;
}

/* Copies the rest of src to dst; *copied bytes. -1 with errno. */
static int copy_fd(int src, int dst, int64_t *copied)
{
	int64_t total = 0;
#ifndef __APPLE__
	for (;;) {
		ssize_t n = sendfile(dst, src, NULL, 1 << 30);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && (errno == EINVAL || errno == ENOSYS) && total == 0)
			break;
		if (n < 0)
			return -1;
		if (n == 0) {
			*copied = total;
			return 0;
		}
		total += n;
	}
#endif
	char *buf = st_xmalloc(128 << 10);
	for (;;) {
		ssize_t n = read(src, buf, 128 << 10);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 || (n > 0 && write_all(dst, buf, (size_t)n) < 0)) {
			int e = errno;
			free(buf);
			errno = e;
			return -1;
		}
		if (n == 0)
			break;
		total += n;
	}
	free(buf);
	*copied = total;
	return 0;
}

static int read_file(const char *path, st_buf *out)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	struct stat st;
	if (fstat(fd, &st) == 0 && st.st_size > 0)
		st_buf_grow(out, (size_t)st.st_size + 1);
	char buf[16 << 10];
	for (;;) {
		ssize_t n = read(fd, buf, sizeof buf);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0) {
			int e = errno;
			close(fd);
			errno = e;
			return -1;
		}
		if (n == 0)
			break;
		st_buf_put(out, buf, (size_t)n);
	}
	st_buf_put(out, "", 0);
	close(fd);
	return 0;
}

/* Opens (dirfd, path) for reading; an object without the owner's read
 * bit (e.g. 4111) is made readable for the open and restored. */
static int open_read(int dirfd, const char *path)
{
	int fd = openat(dirfd, path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd >= 0 || errno != EACCES)
		return fd;
	struct stat st;
	if (fstatat(dirfd, path, &st, AT_SYMLINK_NOFOLLOW) < 0)
		return -1;
	if (!S_ISREG(st.st_mode) || (st.st_mode & 0400)) {
		errno = EACCES;
		return -1;
	}
	mode_t mode = st.st_mode & 07777;
	if (fchmodat(dirfd, path, mode | 0400, 0) < 0)
		return -1;
	fd = openat(dirfd, path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	int e = errno;
	if (fchmodat(dirfd, path, mode, 0) < 0 && fd >= 0) {
		e = errno;
		close(fd);
		fd = -1;
	}
	errno = e;
	return fd;
}

static int cmp_str(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

/* A directory's entry names sorted (none on errors). */
static char **list_names(const char *dir, size_t *n)
{
	*n = 0;
	DIR *d = opendir(dir);
	if (!d)
		return NULL;
	size_t cap = 0;
	char **v = NULL;
	struct dirent *de;
	while ((de = readdir(d))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		if (*n == cap)
			v = st_xrealloc(v, (cap = cap ? cap * 2 : 32) * sizeof *v);
		v[(*n)++] = st_xstrndup(de->d_name, strlen(de->d_name));
	}
	closedir(d);
	if (*n)
		qsort(v, *n, sizeof *v, cmp_str);
	return v;
}

void st_store_strv_free(char **v, size_t n)
{
	for (size_t i = 0; i < n; i++)
		free(v[i]);
	free(v);
}

/* Runs fn(i, ud) for i in [0, n) on up to ST_STORE_WORKERS threads. */
struct par {
	void (*fn)(size_t i, void *ud);
	void *ud;
	size_t n;
	atomic_size_t next;
};

static void *par_main(void *arg)
{
	struct par *p = arg;
	for (;;) {
		size_t i = atomic_fetch_add(&p->next, 1);
		if (i >= p->n)
			return NULL;
		p->fn(i, p->ud);
	}
}

static void parallel(size_t n, void (*fn)(size_t i, void *ud), void *ud)
{
	struct par p = {fn, ud, n, 0};
	size_t k = n < ST_STORE_WORKERS ? n : ST_STORE_WORKERS;
	pthread_t th[ST_STORE_WORKERS];
	size_t started = 0;
	for (size_t i = 1; i < k; i++)
		if (pthread_create(&th[started], NULL, par_main, &p) == 0)
			started++;
	par_main(&p);
	for (size_t i = 0; i < started; i++)
		pthread_join(th[i], NULL);
}

/* ------------------------------------------------------------------ */
/* the store                                                           */

struct wb_item {
	uint8_t sum[32];
	uint32_t mode;
};

struct root_use {
	char *path;
	int n;
};

struct st_store {
	st_store_opts opts;
	st_arena *arena;
	char *root[2];
	char *cache_dir;
	int objfd[2];
	int lockfd[2];
	pthread_mutex_t lock_mu;
	int lock_n;
	int64_t ram_max;
	/* write-behind */
	pthread_mutex_t wb_mu;
	pthread_cond_t wb_cond;
	struct wb_item *wb_q;
	size_t wb_n, wb_cap, wb_pending;
	bool wb_running, wb_stopped, wb_thread_valid;
	pthread_t wb_thread;
	int wb_objects;
	int64_t wb_bytes;
	char *wb_err;
	/* temp roots of this process */
	pthread_mutex_t roots_mu;
	struct root_use *roots;
	size_t n_roots, cap_roots;
	pthread_mutex_t fit_mu;
	/* group commit of disk-tier object writes */
	pthread_mutex_t gc_mu;
	pthread_cond_t gc_cv;
	struct commit_req *gc_head, *gc_tail;
	bool gc_running;
};

static const char *const disk_dirs[] = {"objects", "pkgs", "trees", "envs", "refs",
					"keys",    "cache", "logs",  "roots", "tmp"};
static const char *const ram_dirs[] = {"objects", "trees", "roots", "tmp"};

const char *st_tier_name(st_tier t)
{
	return t == ST_TIER_RAM ? "ram" : "disk";
}

int st_store_disk_dir(st_buf *out)
{
	const char *c = getenv("XDG_CACHE_HOME");
	char *base;
	if (!c || !*c || c[0] != '/') {
		const char *h = getenv("HOME");
		if (!h || !*h) {
			st_seterr("$HOME is not set");
			return -1;
		}
		base = xasprintf("%s/.cache/sting/store", h);
	} else {
		base = xasprintf("%s/sting/store", c);
	}
	if (base[0] != '/') {
		char cwd[PATH_MAX];
		if (!getcwd(cwd, sizeof cwd)) {
			char b[128];
			st_seterr("getwd: %s", errtext(errno, b, sizeof b));
			free(base);
			return -1;
		}
		char *abs = xasprintf("%s/%s", cwd, base);
		free(base);
		base = abs;
	}
	char *clean = path_clean(base);
	free(base);
	st_buf_puts(out, clean);
	free(clean);
	return 0;
}

/* With create false, /dev/shm/sting-<euid> is only checked, not made. */
static int ram_dir(const char *disk_dir, st_buf *out, const char **why_run, const char **why_shm, bool create)
{
	char name[17];
	st_ram_name(disk_dir, name);
	*why_run = *why_shm = NULL;
	const char *r = getenv("XDG_RUNTIME_DIR");
	struct stat st;
	if (!r || !*r)
		*why_run = "is not set";
	else if (r[0] != '/')
		*why_run = "is not absolute";
	else if (stat(r, &st) < 0 || !S_ISDIR(st.st_mode))
		*why_run = "is not a directory";
	else if (!is_tmpfs(r))
		*why_run = "is not a tmpfs";
	else {
		char *j = xasprintf("%s/sting/%s", r, name);
		char *c = path_clean(j);
		st_buf_puts(out, c);
		free(j);
		free(c);
		return 0;
	}
	if (!is_tmpfs("/dev/shm")) {
		*why_shm = "is not a tmpfs";
		return -1;
	}
	char d[64];
	snprintf(d, sizeof d, "/dev/shm/sting-%ld", (long)geteuid());
	if (create && mkdir(d, 0700) < 0 && errno != EEXIST) {
		*why_shm = "is not usable";
		return -1;
	}
	if (lstat(d, &st) < 0 || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 07777) != 0700) {
		*why_shm = "is not usable";
		return -1;
	}
	st_buf_printf(out, "%s/%s", d, name);
	*why_run = *why_run ? *why_run : "";
	return 0;
}

int st_store_ram_dir(const char *disk_dir, st_buf *out, const char **why_run, const char **why_shm)
{
	return ram_dir(disk_dir, out, why_run, why_shm, true);
}

int st_mem_total(int64_t *out)
{
#ifdef __APPLE__
	int64_t v = 0;
	size_t n = sizeof v;
	if (sysctlbyname("hw.memsize", &v, &n, NULL, 0) == 0) {
		*out = v;
		return 0;
	}
	return path_err("sysctlbyname", "hw.memsize", errno);
#else
	FILE *f = fopen("/proc/meminfo", "re");
	if (!f)
		return path_err("open", "/proc/meminfo", errno);
	char line[256];
	while (fgets(line, sizeof line, f)) {
		if (strncmp(line, "MemTotal:", 9))
			continue;
		long long kb = 0;
		char *p = line + 9;
		while (*p == ' ' || *p == '\t')
			p++;
		char *end;
		kb = strtoll(p, &end, 10);
		if (end == p)
			break;
		fclose(f);
		*out = (int64_t)kb * 1024;
		return 0;
	}
	fclose(f);
	st_seterr("/proc/meminfo has no MemTotal");
	return -1;
#endif
}

static atomic_bool notice_done;

static void close_fds(st_store *s)
{
	for (int t = 0; t < 2; t++) {
		if (s->objfd[t] >= 0)
			close(s->objfd[t]);
		if (s->lockfd[t] >= 0)
			close(s->lockfd[t]);
		s->objfd[t] = s->lockfd[t] = -1;
	}
}

static int open_tier(st_store *s, st_tier t)
{
	const char *r = s->root[t];
	if (mkdir_all(r, 0700) < 0)
		return -1;
	const char *const *dirs = t == ST_TIER_RAM ? ram_dirs : disk_dirs;
	size_t n = t == ST_TIER_RAM ? ST_ARRAY_LEN(ram_dirs) : ST_ARRAY_LEN(disk_dirs);
	for (size_t i = 0; i < n; i++) {
		char *p = xasprintf("%s/%s", r, dirs[i]);
		if (mkdir(p, 0700) < 0 && errno != EEXIST) {
			path_err("mkdir", p, errno);
			free(p);
			return -1;
		}
		free(p);
	}
	char *p = xasprintf("%s/lock", r);
	s->lockfd[t] = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (s->lockfd[t] < 0) {
		path_err("open", p, errno);
		free(p);
		return -1;
	}
	free(p);
	p = xasprintf("%s/objects", r);
	s->objfd[t] = open(p, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (s->objfd[t] < 0) {
		path_err("open", p, errno);
		free(p);
		return -1;
	}
	free(p);
	return 0;
}

static int force_remove(const char *path, int64_t *freed);

/* Records the disk tier in the RAM tier's `disk` file (spec/env.md 2.1)
 * unless it exists; written through tmp/ and renamed. */
static int write_disk_file(st_store *s)
{
	const char *r = s->root[ST_TIER_RAM];
	char *dst = xasprintf("%s/disk", r);
	char b[128];
	struct stat st;
	int le = lstat(dst, &st) == 0 ? 0 : errno;
	if (le != ENOENT) {
		int rc = le ? path_err("lstat", dst, le) : 0;
		free(dst);
		return rc;
	}
	char *tmp = st_store_temp_path(s, ST_TIER_RAM, NULL);
	int rc = -1;
	int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
	if (fd < 0) {
		st_seterr("write %s: open %s: %s", dst, tmp, errtext(errno, b, sizeof b));
		goto out;
	}
	char *line = xasprintf("%s\n", s->root[ST_TIER_DISK]);
	int w = write_all(fd, line, strlen(line));
	int e = errno;
	free(line);
	if (close(fd) < 0 && w == 0) {
		w = -1;
		e = errno;
	}
	if (w < 0) {
		st_seterr("write %s: write %s: %s", dst, tmp, errtext(e, b, sizeof b));
		unlink(tmp);
		goto out;
	}
	if (noreplace_rename(AT_FDCWD, tmp, AT_FDCWD, dst) < 0) {
		int re = errno;
		unlink(tmp);
		if (re != EEXIST) { /* EEXIST: a concurrent opener wrote it */
			st_seterr("write %s: %s", dst, errtext(re, b, sizeof b));
			goto out;
		}
	}
	rc = 0;
out:
	free(tmp);
	free(dst);
	return rc;
}

static bool is_ram_name(const char *n)
{
	size_t i = 0;
	for (; n[i]; i++)
		if (i >= 16 || !((n[i] >= '0' && n[i] <= '9') || (n[i] >= 'a' && n[i] <= 'f')))
			return false;
	return i == 16;
}

/* Whether a sibling RAM tier still has its disk tier: its `disk` file
 * ends in "\n" and the bytes before it, a non-empty absolute path, name
 * something that exists (symlinks followed). */
static bool sibling_has_disk(const char *dir)
{
	char *p = xasprintf("%s/disk", dir);
	st_buf b = {0};
	bool ok = read_file(p, &b) == 0 && b.n >= 2 && b.p[b.n - 1] == '\n' && b.p[0] == '/' &&
		  !memchr(b.p, 0, b.n);
	free(p);
	if (ok) {
		b.p[b.n - 1] = 0;
		struct stat st;
		ok = stat(b.p, &st) == 0;
	}
	st_buf_free(&b);
	return ok;
}

/* Whether a sibling RAM tier must be kept for its roots: one of its
 * roots/ entries is live (2.9), or roots/ exists but cannot be read. */
static bool sibling_has_live_root(const char *dir)
{
	char *p = xasprintf("%s/roots", dir);
	DIR *d = opendir(p);
	free(p);
	if (!d)
		return errno != ENOENT;
	bool keep = false;
	struct dirent *de;
	errno = 0;
	while (!keep && (de = readdir(d)))
		keep = strcmp(de->d_name, ".") && strcmp(de->d_name, "..") && alive(de->d_name);
	if (!keep && errno)
		keep = true;
	closedir(d);
	return keep;
}

/* Removes every sibling RAM tier whose disk tier is gone, unless one of
 * its roots is live or its lock is held (spec/env.md 2.1). Best effort:
 * a sibling that cannot be checked or removed is left alone. */
static void sweep_ram_siblings(st_store *s)
{
	const char *r = s->root[ST_TIER_RAM];
	char *parent = st_xstrndup(r, strlen(r));
	char *slash = strrchr(parent, '/');
	if (!slash || slash == parent) {
		free(parent);
		return;
	}
	*slash = 0;
	const char *own = slash + 1;
	size_t n;
	char **names = list_names(parent, &n);
	for (size_t i = 0; i < n; i++) {
		if (!is_ram_name(names[i]) || !strcmp(names[i], own))
			continue;
		char *dir = xasprintf("%s/%s", parent, names[i]);
		struct stat st;
		if (lstat(dir, &st) < 0 || !S_ISDIR(st.st_mode) || sibling_has_disk(dir) || sibling_has_live_root(dir)) {
			free(dir);
			continue;
		}
		char *lp = xasprintf("%s/lock", dir);
		int fd = open(lp, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
		free(lp);
		bool takable = fd < 0 ? errno == ENOENT : flock(fd, LOCK_EX | LOCK_NB) == 0;
		if (takable)
			force_remove(dir, NULL);
		if (fd >= 0)
			close(fd);
		free(dir);
	}
	st_store_strv_free(names, n);
	free(parent);
}

static char *arena_dup(st_arena *a, const char *s)
{
	return s ? st_arena_strndup(a, s, strlen(s)) : NULL;
}

static void store_free(st_store *s)
{
	close_fds(s);
	free(s->root[0]);
	free(s->root[1]);
	free(s->cache_dir);
	free(s->wb_q);
	free(s->wb_err);
	for (size_t i = 0; i < s->n_roots; i++)
		free(s->roots[i].path);
	free(s->roots);
	pthread_mutex_destroy(&s->lock_mu);
	pthread_mutex_destroy(&s->wb_mu);
	pthread_cond_destroy(&s->wb_cond);
	pthread_mutex_destroy(&s->roots_mu);
	pthread_mutex_destroy(&s->fit_mu);
	pthread_mutex_destroy(&s->gc_mu);
	pthread_cond_destroy(&s->gc_cv);
	st_arena_free(s->arena);
	free(s);
}

st_store *st_store_open(const st_store_opts *o, FILE *warn)
{
	st_store *s = st_xcalloc(1, sizeof *s);
	s->objfd[0] = s->objfd[1] = s->lockfd[0] = s->lockfd[1] = -1;
	pthread_mutex_init(&s->lock_mu, NULL);
	pthread_mutex_init(&s->wb_mu, NULL);
	pthread_cond_init(&s->wb_cond, NULL);
	pthread_mutex_init(&s->roots_mu, NULL);
	pthread_mutex_init(&s->fit_mu, NULL);
	pthread_mutex_init(&s->gc_mu, NULL);
	pthread_cond_init(&s->gc_cv, NULL);
	s->arena = st_arena_new(4096);
	s->opts = *o;
	s->opts.store = arena_dup(s->arena, o->store ? o->store : "ram");
	s->opts.nix_cache = arena_dup(s->arena, o->nix_cache ? o->nix_cache : "");
	const char **keys = o->n_nix_keys ? st_arena_alloc(s->arena, o->n_nix_keys * sizeof *keys) : NULL;
	for (size_t i = 0; i < o->n_nix_keys; i++)
		keys[i] = arena_dup(s->arena, o->nix_keys[i]);
	s->opts.nix_keys = keys;
	st_buf d = {0};
	if (st_store_disk_dir(&d) < 0) {
		store_free(s);
		return NULL;
	}
	s->root[ST_TIER_DISK] = d.p;
	s->cache_dir = xasprintf("%s/cache", d.p);
	if (strcmp(s->opts.store, "disk")) {
		st_buf r = {0};
		const char *why_run, *why_shm;
		if (st_store_ram_dir(d.p, &r, &why_run, &why_shm) < 0) {
			st_buf_free(&r);
			if (!atomic_exchange(&notice_done, true) && warn) {
				fprintf(warn,
					"sting: env: no tmpfs for the RAM store ($XDG_RUNTIME_DIR %s, /dev/shm %s); using "
					"the disk store\n",
					why_run ? why_run : "", why_shm ? why_shm : "");
				fflush(warn);
			}
		} else {
			s->root[ST_TIER_RAM] = r.p;
		}
	}
	if (s->root[ST_TIER_RAM]) {
		s->ram_max = o->ram_store_max_bytes;
		if (o->ram_store_max_percent) {
			int64_t mt;
			if (st_mem_total(&mt) < 0) {
				store_free(s);
				return NULL;
			}
			s->ram_max = mt * o->ram_store_max_percent / 100;
		}
	}
	for (int t = 0; t < 2; t++)
		if (s->root[t] && open_tier(s, (st_tier)t) < 0) {
			store_free(s);
			return NULL;
		}
	if (s->root[ST_TIER_RAM]) {
		if (write_disk_file(s) < 0) {
			store_free(s);
			return NULL;
		}
		sweep_ram_siblings(s);
	}
	return s;
}

void st_store_opts_from_config(const struct st_config *c, st_store_opts *o)
{
	memset(o, 0, sizeof *o);
	o->store = c->env.store;
	o->ram_store_max_bytes = c->env.ram_store_max_bytes;
	o->ram_store_max_percent = c->env.ram_store_max_percent;
	o->keep = (int)c->env.keep;
	o->index_ttl = (int)c->env.index_ttl;
	o->nix_cache = c->env.nix_cache;
	o->nix_keys = c->env.nix_keys.v;
	o->n_nix_keys = c->env.nix_keys.n;
}

bool st_store_has_ram(const st_store *s)
{
	return s->root[ST_TIER_RAM] != NULL;
}

const char *st_store_root(const st_store *s, st_tier t)
{
	return s->root[t];
}

st_tier st_store_write_tier(const st_store *s)
{
	return st_store_has_ram(s) ? ST_TIER_RAM : ST_TIER_DISK;
}

const st_store_opts *st_store_options(const st_store *s)
{
	return &s->opts;
}

int st_store_objects_fd(const st_store *s, st_tier t)
{
	return s->objfd[t];
}

const char *st_store_cache_dir(const st_store *s)
{
	return s->cache_dir;
}

static void flock_retry(int fd, int op)
{
	while (flock(fd, op) < 0 && errno == EINTR) {
	}
}

void st_store_begin(st_store *s)
{
	pthread_mutex_lock(&s->lock_mu);
	if (s->lock_n == 0)
		for (int t = 0; t < 2; t++)
			if (s->lockfd[t] >= 0)
				flock_retry(s->lockfd[t], LOCK_SH);
	s->lock_n++;
	pthread_mutex_unlock(&s->lock_mu);
}

void st_store_end(st_store *s)
{
	pthread_mutex_lock(&s->lock_mu);
	if (--s->lock_n == 0)
		for (int t = 0; t < 2; t++)
			if (s->lockfd[t] >= 0)
				flock(s->lockfd[t], LOCK_UN);
	pthread_mutex_unlock(&s->lock_mu);
}

char *st_store_temp_path(st_store *s, st_tier t, const char *purpose)
{
	st_buf b = {0};
	st_buf_printf(&b, "%s/tmp/", s->root[t]);
	tmp_name(&b, purpose);
	return b.p;
}

char *st_store_log_path(st_store *s, const char *env_id)
{
	return xasprintf("%s/logs/%s.log", s->root[ST_TIER_DISK], env_id);
}

static bool has_object_rel(const st_store *s, st_tier t, const char *rel)
{
	struct stat st;
	return s->objfd[t] >= 0 && fstatat(s->objfd[t], rel, &st, AT_SYMLINK_NOFOLLOW) == 0;
}

char *st_store_object_path(st_store *s, st_tier t, const uint8_t sum[32], uint32_t mode)
{
	char rel[OBJREL_MAX];
	obj_rel(sum, mode, rel);
	return xasprintf("%s/objects/%s", s->root[t], rel);
}

bool st_store_has_object(st_store *s, const uint8_t sum[32], uint32_t mode, st_tier *where)
{
	char rel[OBJREL_MAX];
	obj_rel(sum, mode, rel);
	if (has_object_rel(s, ST_TIER_RAM, rel)) {
		if (where)
			*where = ST_TIER_RAM;
		return true;
	}
	if (where)
		*where = ST_TIER_DISK;
	return has_object_rel(s, ST_TIER_DISK, rel);
}

int st_store_publish_log(st_store *s, const char *env_id, const char *tmp)
{
	if (!st_valid_id(env_id))
		return quoted_err("invalid env id ", env_id, "");
	st_store_begin(s);
	int rc = -1;
	char *dst = st_store_log_path(s, env_id);
	int fd = open(tmp, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		path_err("open", tmp, errno);
		goto out;
	}
	if (fsync(fd) < 0) {
		path_err("sync", tmp, errno);
		close(fd);
		goto out;
	}
	close(fd);
	if (noreplace_rename(AT_FDCWD, tmp, AT_FDCWD, dst) < 0) {
		if (errno == EEXIST) {
			if (unlink(tmp) < 0) {
				path_err("remove", tmp, errno);
				goto out;
			}
		} else {
			link_err("rename", tmp, dst, errno);
			goto out;
		}
	}
	rc = 0;
out:
	free(dst);
	st_store_end(s);
	return rc;
}

/* ------------------------------------------------------------------ */
/* string sets (keys copied into an arena)                             */

typedef struct {
	smap m;
	st_arena *a;
} strset;

static void strset_init(strset *s)
{
	memset(s, 0, sizeof *s);
	s->a = st_arena_new(16 << 10);
}

static void strset_free(strset *s)
{
	smap_free(&s->m);
	st_arena_free(s->a);
}

static bool strset_has(const strset *s, const char *k)
{
	return smap_get(&s->m, k, strlen(k)) >= 0;
}

/* Adds k; false when it was already there. */
static bool strset_add(strset *s, const char *k)
{
	size_t n = strlen(k);
	if (smap_get(&s->m, k, n) >= 0)
		return false;
	smap_put(&s->m, st_arena_strndup(s->a, k, n), n, 1);
	return true;
}

/* ---- objects ---- */

/* Gives a written temp object its mode and closes fd (always); disk
 * durability comes from the syncfs of publish(). */
static int finish_object(int fd, const char *tmp, uint32_t mode)
{
	if (fchmod(fd, (mode_t)mode) < 0) {
		path_err("chmod", tmp, errno);
		close(fd);
		return -1;
	}
	if (close(fd) < 0)
		return path_err("close", tmp, errno);
	return 0;
}

/* Renames a finished temp file to objects/<rel> without replacing: 1
 * placed, 0 existed (tmp removed), -1 error (tmp removed). */
static int place_object(st_store *s, st_tier t, const char *tmp, const char *rel)
{
	int fd = s->objfd[t];
	int r = noreplace_rename(AT_FDCWD, tmp, fd, rel);
	if (r < 0 && errno == ENOENT) {
		char sub[3] = {rel[0], rel[1], 0};
		if (mkdirat(fd, sub, 0700) < 0 && errno != EEXIST) {
			int e = errno;
			unlink(tmp);
			char *p = xasprintf("%s/objects/%s", s->root[t], sub);
			path_err("mkdir", p, e);
			free(p);
			return -1;
		}
		r = noreplace_rename(AT_FDCWD, tmp, fd, rel);
	}
	if (r < 0 && errno == EEXIST) {
		unlink(tmp);
		return 0;
	}
	if (r < 0) {
		int e = errno;
		unlink(tmp);
		char *p = xasprintf("%s/objects/%s", s->root[t], rel);
		link_err("rename", tmp, p, e);
		free(p);
		return -1;
	}
	return 1;
}

/* An object written into a tier's tmp/, waiting for its rename (and in
 * the disk tier for the syncfs that makes it durable). */
struct pending {
	char *tmp;
	char rel[OBJREL_MAX];
	int64_t size;
	bool created; /* set by the rename */
};

static void pending_free(struct pending *p)
{
	if (!p)
		return;
	free(p->tmp);
	free(p);
}

/* Renames staged objects into place (an existing object keeps its name
 * and the copy is discarded). With sync_err set nothing is renamed and
 * every copy is removed. Returns NULL or the first error (malloc'd). */
static char *rename_all(st_store *s, st_tier t, struct pending **items, size_t n, const char *sync_err)
{
	if (sync_err) {
		for (size_t i = 0; i < n; i++)
			unlink(items[i]->tmp);
		return st_xstrndup(sync_err, strlen(sync_err));
	}
	char *first = NULL;
	for (size_t i = 0; i < n; i++) {
		int c = place_object(s, t, items[i]->tmp, items[i]->rel);
		items[i]->created = c > 0;
		if (c < 0 && !first)
			first = st_xstrndup(st_errmsg(), strlen(st_errmsg()));
	}
	return first;
}

/* A publish waiting for the disk tier's next syncfs. */
struct commit_req {
	struct pending **items;
	size_t n;
	char *err;
	bool done;
	struct commit_req *next;
};

/* Renames staged objects of tier t into objects/. In the disk tier one
 * syncfs precedes the renames, shared with every publisher that queued
 * while the previous syncfs ran (spec/env.md 2.7: one syncfs per batch,
 * after every file of the batch is written and before any is renamed). */
static int publish(st_store *s, st_tier t, struct pending **items, size_t n)
{
	if (!n)
		return 0;
	char *err;
	if (t != ST_TIER_DISK) {
		err = rename_all(s, t, items, n, NULL);
	} else {
		struct commit_req req = {items, n, NULL, false, NULL};
		pthread_mutex_lock(&s->gc_mu);
		if (s->gc_tail)
			s->gc_tail->next = &req;
		else
			s->gc_head = &req;
		s->gc_tail = &req;
		if (s->gc_running) {
			while (!req.done)
				pthread_cond_wait(&s->gc_cv, &s->gc_mu);
		} else {
			s->gc_running = true;
			while (s->gc_head) {
				struct commit_req *r = s->gc_head;
				s->gc_head = s->gc_tail = NULL;
				pthread_mutex_unlock(&s->gc_mu);
				char *sync_err = NULL;
				if (sync_fs(s->objfd[ST_TIER_DISK]) < 0) {
					char b[128];
					sync_err = xasprintf("syncfs %s: %s", s->root[ST_TIER_DISK],
							     errtext(errno, b, sizeof b));
				}
				for (struct commit_req *q = r; q; q = q->next)
					q->err = rename_all(s, ST_TIER_DISK, q->items, q->n, sync_err);
				free(sync_err);
				pthread_mutex_lock(&s->gc_mu);
				/* a waiter may free its request once done is set */
				while (r) {
					struct commit_req *next = r->next;
					r->done = true;
					r = next;
				}
				pthread_cond_broadcast(&s->gc_cv);
			}
			s->gc_running = false;
		}
		pthread_mutex_unlock(&s->gc_mu);
		err = req.err;
	}
	if (err) {
		st_seterr("%s", err);
		free(err);
		return -1;
	}
	return 0;
}

/* Writes content (memory p/n, or the rest of src_fd when p is NULL) as
 * object (sum, mode) of tier `to`, durable on return: 1 created, 0
 * existed, -1 error. */
static int copy_into(st_store *s, st_tier to, const void *p, size_t n, int src_fd, const uint8_t sum[32],
		     uint32_t mode, int64_t *size)
{
	char *tmp = st_store_temp_path(s, to, NULL);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (fd < 0) {
		path_err("open", tmp, errno);
		free(tmp);
		return -1;
	}
	int64_t copied = (int64_t)n;
	int r = p ? write_all(fd, p, n) : copy_fd(src_fd, fd, &copied);
	if (r < 0) {
		path_err("write", tmp, errno);
		close(fd);
		unlink(tmp);
		free(tmp);
		return -1;
	}
	if (finish_object(fd, tmp, mode) < 0) {
		unlink(tmp);
		free(tmp);
		return -1;
	}
	struct pending pd = {.tmp = tmp, .size = copied};
	obj_rel(sum, mode, pd.rel);
	struct pending *one = &pd;
	r = publish(s, to, &one, 1);
	free(tmp);
	if (size)
		*size = copied;
	return r < 0 ? -1 : pd.created;
}

static void wb_add(st_store *s, const uint8_t sum[32], uint32_t mode);
static void wb_count(st_store *s, int64_t n);

/* Copies an object from tier `from` to `to`: 1 created, 0 present. */
static int copy_object(st_store *s, st_tier from, st_tier to, const uint8_t sum[32], uint32_t mode, int64_t *size)
{
	char rel[OBJREL_MAX];
	obj_rel(sum, mode, rel);
	if (has_object_rel(s, to, rel))
		return 0;
	if (s->objfd[from] < 0) {
		st_seterr("no %s tier", st_tier_name(from));
		return -1;
	}
	int src = open_read(s->objfd[from], rel);
	if (src < 0)
		return path_err("open", rel, errno);
	int r = copy_into(s, to, NULL, 0, src, sum, mode, size);
	close(src);
	return r;
}

struct st_batch {
	st_store *s;
	st_tier t;
	pthread_mutex_t mu;
	struct pending **items;
	size_t n, cap;
	strset staged;
	int created;
	int64_t bytes;
};

struct st_objw {
	st_store *s;
	st_tier t;
	uint32_t mode;
	char *buf;
	size_t n, cap;
	int fd;
	char *tmp;
	st_sha256_ctx *h;
	int64_t size;
	st_batch *batch; /* commit stages into it */
};

st_objw *st_objw_begin(st_store *s, st_tier t, uint32_t mode)
{
	if (mode > 07777) {
		st_seterr("invalid object mode %o", mode);
		return NULL;
	}
	if (!s->root[t]) {
		st_seterr("no %s tier", st_tier_name(t));
		return NULL;
	}
	st_store_begin(s);
	st_objw *w = st_xcalloc(1, sizeof *w);
	w->s = s;
	w->t = t;
	w->mode = mode;
	w->fd = -1;
	return w;
}

static void objw_free(st_objw *w)
{
	if (w->fd >= 0)
		close(w->fd);
	if (w->tmp) {
		unlink(w->tmp);
		free(w->tmp);
	}
	if (w->h)
		st_sha256_free(w->h);
	free(w->buf);
	st_store_end(w->s);
	free(w);
}

void st_objw_abort(st_objw *w)
{
	if (w)
		objw_free(w);
}

/* Starts the temp file with the buffered head. */
static int objw_spill(st_objw *w, bool hash)
{
	w->tmp = st_store_temp_path(w->s, w->t, NULL);
	w->fd = open(w->tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (w->fd < 0) {
		path_err("open", w->tmp, errno);
		free(w->tmp);
		w->tmp = NULL;
		return -1;
	}
	if (hash) {
		w->h = st_sha256_new();
		if (!w->h)
			return -1;
		if (w->n)
			st_sha256_update(w->h, w->buf, w->n);
	}
	if (w->n && write_all(w->fd, w->buf, w->n) < 0)
		return path_err("write", w->tmp, errno);
	w->size = (int64_t)w->n;
	free(w->buf);
	w->buf = NULL;
	w->n = w->cap = 0;
	return 0;
}

int st_objw_write(st_objw *w, const void *p, size_t n)
{
	if (!n)
		return 0;
	if (w->fd < 0) {
		if (n < SMALL_OBJECT - w->n) {
			size_t need = w->n + n;
			if (need > w->cap) {
				size_t cap = w->cap * 2;
				if (cap < need)
					cap = need;
				if (cap > SMALL_OBJECT)
					cap = SMALL_OBJECT;
				w->buf = st_xrealloc(w->buf, cap);
				w->cap = cap;
			}
			memcpy(w->buf + w->n, p, n);
			w->n += n;
			return 0;
		}
		if (objw_spill(w, true) < 0)
			return -1;
	}
	st_sha256_update(w->h, p, n);
	if (write_all(w->fd, p, n) < 0)
		return path_err("write", w->tmp, errno);
	w->size += (int64_t)n;
	return 0;
}

/* Copies the owner-readable temp copy of a RAM object whose MODE lacks
 * owner read to the disk tier now (write-behind could not open it). */
static int persist_now(st_objw *w, const st_object *o)
{
	int src = open(w->tmp, O_RDONLY | O_CLOEXEC);
	if (src < 0)
		return path_err("open", w->tmp, errno);
	int64_t size;
	int c = copy_into(w->s, ST_TIER_DISK, NULL, 0, src, o->sum, o->mode, &size);
	close(src);
	if (c > 0)
		wb_count(w->s, size);
	return c < 0 ? -1 : 0;
}

/* Hashes w and writes its content into the tier's tmp/ with its mode,
 * not renamed nor synced: *pp is NULL when the tier already has the
 * object (a RAM object lacking its disk copy then gets one). */
static int objw_stage(st_objw *w, st_object *o, struct pending **pp)
{
	st_store *s = w->s;
	st_tier t = w->t;
	char rel[OBJREL_MAX];
	*pp = NULL;
	if (w->fd < 0) {
		const char *head = w->buf ? w->buf : "";
		sha256_or_die(head, w->n, o->sum);
		o->size = (int64_t)w->n;
		obj_rel(o->sum, o->mode, rel);
		if (has_object_rel(s, t, rel)) {
			/* An earlier process may have died before its write-behind:
			 * the disk tier must still get every RAM object. */
			if (t == ST_TIER_RAM && !has_object_rel(s, ST_TIER_DISK, rel)) {
				int64_t size;
				int c = copy_into(s, ST_TIER_DISK, head, w->n, -1, o->sum, o->mode, &size);
				if (c < 0)
					return -1;
				if (c > 0)
					wb_count(s, size);
			}
			return 0;
		}
		if (objw_spill(w, false) < 0)
			return -1;
	} else {
		if (st_sha256_final(w->h, o->sum) < 0)
			return -1;
		o->size = w->size;
		obj_rel(o->sum, o->mode, rel);
		if (has_object_rel(s, t, rel)) {
			/* present already: the copy is discarded unsynced */
			if (t == ST_TIER_RAM && !has_object_rel(s, ST_TIER_DISK, rel)) {
				if (o->mode & 0400)
					wb_add(s, o->sum, o->mode);
				else if (persist_now(w, o) < 0)
					return -1;
			}
			return 0;
		}
	}
	if (t == ST_TIER_RAM && !(o->mode & 0400) && !has_object_rel(s, ST_TIER_DISK, rel) && persist_now(w, o) < 0)
		return -1;
	int fd = w->fd;
	w->fd = -1;
	if (finish_object(fd, w->tmp, o->mode) < 0)
		return -1;
	struct pending *p = st_xcalloc(1, sizeof *p);
	p->tmp = w->tmp;
	w->tmp = NULL;
	memcpy(p->rel, rel, OBJREL_MAX);
	p->size = o->size;
	*pp = p;
	return 0;
}

/* A RAM object to persist: queued for write-behind unless it lacks owner
 * read (then it was copied at once) or the disk tier has it. */
static void ram_published(st_store *s, const st_object *o, const char *rel)
{
	if ((o->mode & 0400) && (o->created || !has_object_rel(s, ST_TIER_DISK, rel)))
		wb_add(s, o->sum, o->mode);
}

static void batch_add(st_batch *b, struct pending *p);

int st_objw_commit(st_objw *w, st_object *out)
{
	st_store *s = w->s;
	st_tier t = w->t;
	st_batch *b = w->batch;
	st_object o = {.mode = w->mode};
	struct pending *p = NULL;
	int rc = objw_stage(w, &o, &p);
	if (rc == 0 && p && b && t == ST_TIER_DISK) {
		batch_add(b, p); /* published by st_batch_commit */
		p = NULL;
	} else if (rc == 0 && p) {
		rc = publish(s, t, &p, 1);
		if (rc == 0) {
			o.created = p->created;
			if (t == ST_TIER_RAM)
				ram_published(s, &o, p->rel);
			if (b && o.created) {
				pthread_mutex_lock(&b->mu);
				b->created++;
				b->bytes += o.size;
				pthread_mutex_unlock(&b->mu);
			}
		}
	}
	pending_free(p);
	if (b)
		o.created = false; /* a batch counts what it created */
	if (out)
		*out = o;
	objw_free(w);
	return rc;
}

int st_store_put_object(st_store *s, st_tier t, const void *p, size_t n, uint32_t mode, st_object *out)
{
	st_objw *w = st_objw_begin(s, t, mode);
	if (!w)
		return -1;
	if (st_objw_write(w, p, n) < 0) {
		st_objw_abort(w);
		return -1;
	}
	return st_objw_commit(w, out);
}

/* Writes everything readable from fd into w, then commits it. */
static int objw_from_fd(st_objw *w, int fd, st_object *out)
{
	char *buf = st_xmalloc(128 << 10);
	for (;;) {
		ssize_t n = read(fd, buf, 128 << 10);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0) {
			char b[128];
			st_seterr("read: %s", errtext(errno, b, sizeof b));
			free(buf);
			st_objw_abort(w);
			return -1;
		}
		if (n == 0)
			break;
		if (st_objw_write(w, buf, (size_t)n) < 0) {
			free(buf);
			st_objw_abort(w);
			return -1;
		}
	}
	free(buf);
	return st_objw_commit(w, out);
}

int st_store_put_object_fd(st_store *s, st_tier t, int fd, uint32_t mode, st_object *out)
{
	st_objw *w = st_objw_begin(s, t, mode);
	if (!w)
		return -1;
	return objw_from_fd(w, fd, out);
}

/* ---- batches ---- */

st_batch *st_store_batch(st_store *s, st_tier t)
{
	if (!s->root[t]) {
		st_seterr("no %s tier", st_tier_name(t));
		return NULL;
	}
	st_store_begin(s);
	st_batch *b = st_xcalloc(1, sizeof *b);
	b->s = s;
	b->t = t;
	pthread_mutex_init(&b->mu, NULL);
	strset_init(&b->staged);
	return b;
}

/* Adds a staged disk object; a second copy of one (sum, mode) is
 * discarded. */
static void batch_add(st_batch *b, struct pending *p)
{
	pthread_mutex_lock(&b->mu);
	if (!strset_add(&b->staged, p->rel)) {
		pthread_mutex_unlock(&b->mu);
		unlink(p->tmp);
		pending_free(p);
		return;
	}
	if (b->n == b->cap)
		b->items = st_xrealloc(b->items, (b->cap = b->cap ? b->cap * 2 : 64) * sizeof *b->items);
	b->items[b->n++] = p;
	pthread_mutex_unlock(&b->mu);
}

st_objw *st_batch_objw(st_batch *b, uint32_t mode)
{
	st_objw *w = st_objw_begin(b->s, b->t, mode);
	if (w)
		w->batch = b;
	return w;
}

int st_batch_put(st_batch *b, const void *p, size_t n, uint32_t mode, st_object *out)
{
	st_objw *w = st_batch_objw(b, mode);
	if (!w)
		return -1;
	if (st_objw_write(w, p, n) < 0) {
		st_objw_abort(w);
		return -1;
	}
	return st_objw_commit(w, out);
}

int st_batch_put_fd(st_batch *b, int fd, uint32_t mode, st_object *out)
{
	st_objw *w = st_batch_objw(b, mode);
	if (!w)
		return -1;
	return objw_from_fd(w, fd, out);
}

static void batch_free(st_batch *b)
{
	for (size_t i = 0; i < b->n; i++)
		pending_free(b->items[i]);
	free(b->items);
	strset_free(&b->staged);
	pthread_mutex_destroy(&b->mu);
	st_store_end(b->s);
	free(b);
}

int st_batch_commit(st_batch *b, int *created, int64_t *bytes)
{
	int rc = publish(b->s, b->t, b->items, b->n);
	for (size_t i = 0; i < b->n; i++)
		if (b->items[i]->created) {
			b->created++;
			b->bytes += b->items[i]->size;
		}
	if (created)
		*created = b->created;
	if (bytes)
		*bytes = b->bytes;
	char err[512];
	if (rc < 0)
		snprintf(err, sizeof err, "%s", st_errmsg());
	batch_free(b);
	if (rc < 0)
		st_seterr("%s", err);
	return rc;
}

void st_batch_abort(st_batch *b)
{
	if (!b)
		return;
	for (size_t i = 0; i < b->n; i++)
		unlink(b->items[i]->tmp);
	batch_free(b);
}

/* ---- texts ---- */

/* Writes a disk-tier file through tmp/ (fsync, then rename). Without
 * replace an existing file is kept. 1 written, 0 kept, -1 error. */
static int write_text(st_store *s, const char *rel, const void *text, size_t n, bool replace)
{
	char *tmp = st_store_temp_path(s, ST_TIER_DISK, NULL);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
	if (fd < 0) {
		path_err("open", tmp, errno);
		free(tmp);
		return -1;
	}
	int rc = -1;
	char *dst = NULL;
	if (write_all(fd, text, n) < 0) {
		path_err("write", tmp, errno);
		close(fd);
		goto fail;
	}
	if (fsync(fd) < 0) {
		path_err("sync", tmp, errno);
		close(fd);
		goto fail;
	}
	if (close(fd) < 0) {
		path_err("close", tmp, errno);
		goto fail;
	}
	dst = xasprintf("%s/%s", s->root[ST_TIER_DISK], rel);
	if (replace) {
		if (rename(tmp, dst) < 0) {
			link_err("rename", tmp, dst, errno);
			goto fail;
		}
		rc = 1;
	} else if (noreplace_rename(AT_FDCWD, tmp, AT_FDCWD, dst) < 0) {
		if (errno != EEXIST) {
			link_err("rename", tmp, dst, errno);
			goto fail;
		}
		unlink(tmp);
		rc = 0;
	} else {
		rc = 1;
	}
	free(tmp);
	free(dst);
	return rc;
fail:
	unlink(tmp);
	free(tmp);
	free(dst);
	return -1;
}

int st_store_write_cache(st_store *s, const char *rel, const void *data, size_t n)
{
	char *clean = path_clean(rel);
	bool bad = !*rel || rel[0] == '/' || strcmp(clean, rel) || !strncmp(clean, "..", 2);
	free(clean);
	if (bad)
		return quoted_err("invalid cache path ", rel, "");
	char *dir = xasprintf("%s/cache/%s", s->root[ST_TIER_DISK], rel);
	*strrchr(dir, '/') = 0;
	int rc = mkdir_all(dir, 0700);
	free(dir);
	if (rc < 0)
		return -1;
	char *r = xasprintf("cache/%s", rel);
	st_store_begin(s);
	rc = write_text(s, r, data, n, true);
	st_store_end(s);
	free(r);
	return rc < 0 ? -1 : 0;
}

int st_store_put_manifest(st_store *s, st_manifest *m, char id[65])
{
	st_buf b = {0};
	if (st_manifest_encode(m, &b) < 0) {
		st_buf_free(&b);
		return -1;
	}
	st_text_id(b.p, b.n, id);
	char *rel = m->kind == ST_KIND_TREE ? xasprintf("trees/%s.manifest", id) : xasprintf("pkgs/%s", id);
	st_store_begin(s);
	int rc = write_text(s, rel, b.p, b.n, false);
	st_store_end(s);
	free(rel);
	st_buf_free(&b);
	return rc < 0 ? -1 : 0;
}

st_manifest *st_store_manifest(st_store *s, const char *id)
{
	if (!st_valid_id(id)) {
		quoted_err("invalid manifest id ", id, "");
		return NULL;
	}
	st_buf b = {0};
	char *p = xasprintf("%s/pkgs/%s", s->root[ST_TIER_DISK], id);
	int r = read_file(p, &b);
	if (r < 0 && errno == ENOENT) {
		free(p);
		p = xasprintf("%s/trees/%s.manifest", s->root[ST_TIER_DISK], id);
		r = read_file(p, &b);
	}
	st_manifest *m = NULL;
	if (r < 0 && errno == ENOENT)
		st_seterr("manifest %s is missing", id);
	else if (r < 0)
		path_err("open", p, errno);
	else if (!(m = st_manifest_parse(b.p, b.n)))
		st_seterr("manifest %s: %s", id, st_errmsg());
	free(p);
	st_buf_free(&b);
	return m;
}

st_manifest *st_store_tree_manifest(st_store *s, const char *id)
{
	if (!st_valid_id(id)) {
		st_seterr("invalid tree id %s", id);
		return NULL;
	}
	st_buf b = {0};
	char *p = xasprintf("%s/trees/%s.manifest", s->root[ST_TIER_DISK], id);
	int r = read_file(p, &b);
	st_manifest *m = NULL;
	if (r < 0 && errno == ENOENT)
		st_seterr("tree %s is missing", id);
	else if (r < 0)
		path_err("open", p, errno);
	else {
		m = st_manifest_parse(b.p, b.n);
		if (m && m->kind != ST_KIND_TREE) {
			st_manifest_free(m);
			m = NULL;
			st_seterr("not a tree manifest");
		}
		if (!m)
			st_seterr("tree %s: %s", id, st_errmsg());
	}
	free(p);
	st_buf_free(&b);
	return m;
}

int st_store_put_env(st_store *s, const st_env *e, char id[65])
{
	st_buf b = {0};
	if (st_env_encode(e, &b) < 0) {
		st_buf_free(&b);
		return -1;
	}
	st_text_id(b.p, b.n, id);
	char *rel = xasprintf("envs/%s", id);
	st_store_begin(s);
	int rc = write_text(s, rel, b.p, b.n, false);
	st_store_end(s);
	free(rel);
	st_buf_free(&b);
	return rc < 0 ? -1 : 0;
}

st_env *st_store_env(st_store *s, const char *id)
{
	if (!st_valid_id(id)) {
		quoted_err("invalid env id ", id, "");
		return NULL;
	}
	st_buf b = {0};
	char *p = xasprintf("%s/envs/%s", s->root[ST_TIER_DISK], id);
	st_env *e = NULL;
	if (read_file(p, &b) < 0) {
		if (errno == ENOENT)
			st_seterr("env %s is missing", id);
		else
			path_err("open", p, errno);
	} else if (!(e = st_env_parse(b.p, b.n))) {
		st_seterr("env %s: %s", id, st_errmsg());
	}
	free(p);
	st_buf_free(&b);
	return e;
}

/* ---- keys ---- */

static bool valid_key_name(const char *name)
{
	const char *d = strchr(name, '-');
	if (!d || !d[1])
		return false;
	size_t kl = (size_t)(d - name);
	if (!((kl == 3 && !memcmp(name, "apk", 3)) || (kl == 3 && !memcmp(name, "nix", 3)) ||
	      (kl == 5 && !memcmp(name, "build", 5)) || (kl == 7 && !memcmp(name, "resolve", 7))))
		return false;
	for (const char *p = d + 1; *p; p++)
		if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'z')))
			return false;
	return true;
}

int st_store_key(st_store *s, const char *name, char id[65])
{
	if (!valid_key_name(name))
		return quoted_err("invalid key name ", name, "");
	st_buf b = {0};
	char *p = xasprintf("%s/keys/%s", s->root[ST_TIER_DISK], name);
	int r = read_file(p, &b);
	if (r < 0) {
		int e = errno;
		st_buf_free(&b);
		if (e == ENOENT) {
			free(p);
			return 0;
		}
		path_err("open", p, e);
		free(p);
		return -1;
	}
	free(p);
	if (b.n != 65 || b.p[64] != '\n') {
		st_buf_free(&b);
		return 0;
	}
	b.p[64] = 0;
	if (!st_valid_id(b.p)) {
		st_buf_free(&b);
		return 0;
	}
	char got[65];
	memcpy(got, b.p, 65);
	st_buf_free(&b);
	if (!strncmp(name, "resolve-", 8)) {
		/* a resolve key names a build key; it holds while that does */
		char bk[80], tmp[65];
		snprintf(bk, sizeof bk, "build-%s", got);
		int r2 = st_store_key(s, bk, tmp);
		if (r2 <= 0)
			return r2;
		memcpy(id, got, 65);
		return 1;
	}
	char *target = !strncmp(name, "build-", 6) ? xasprintf("%s/envs/%s", s->root[ST_TIER_DISK], got)
						    : xasprintf("%s/pkgs/%s", s->root[ST_TIER_DISK], got);
	struct stat st;
	r = stat(target, &st);
	free(target);
	if (r < 0)
		return 0;
	memcpy(id, got, 65);
	return 1;
}

int st_store_set_key(st_store *s, const char *name, const char *id)
{
	if (!st_valid_id(id))
		return quoted_err("invalid id ", id, "");
	char cur[65];
	int r = st_store_key(s, name, cur);
	if (r != 0)
		return r < 0 ? -1 : 0;
	char line[66], *rel = xasprintf("keys/%s", name);
	memcpy(line, id, 64);
	line[64] = '\n';
	st_store_begin(s);
	r = write_text(s, rel, line, 65, true);
	st_store_end(s);
	free(rel);
	return r < 0 ? -1 : 0;
}

/* ---- refs (section 2.9) ---- */

static int no_env(const char *x)
{
	return toml_quoted_err("no environment named ", x, "");
}

int st_store_ref(st_store *s, const char *name, char id[65])
{
	if (st_valid_ref_name(name) < 0)
		return -1;
	st_buf b = {0};
	char *p = xasprintf("%s/refs/%s", s->root[ST_TIER_DISK], name);
	int r = read_file(p, &b);
	if (r < 0) {
		int e = errno;
		st_buf_free(&b);
		if (e == ENOENT) {
			free(p);
			return 0;
		}
		path_err("open", p, e);
		free(p);
		return -1;
	}
	free(p);
	bool ok = b.n == 65 && b.p[64] == '\n';
	if (ok) {
		b.p[64] = 0;
		ok = st_valid_id(b.p);
	}
	if (!ok) {
		st_buf_free(&b);
		st_seterr("refs/%s is corrupt", name);
		return -1;
	}
	memcpy(id, b.p, 65);
	st_buf_free(&b);
	return 1;
}

int st_store_refs(st_store *s, char ***names, size_t *n)
{
	char *dir = xasprintf("%s/refs", s->root[ST_TIER_DISK]);
	DIR *d = opendir(dir);
	if (!d) {
		path_err("open", dir, errno);
		free(dir);
		return -1;
	}
	size_t cap = 0, k = 0;
	char **v = NULL;
	struct dirent *de;
	while ((de = readdir(d))) {
		bool reg = de->d_type == DT_REG;
		if (de->d_type == DT_UNKNOWN) {
			struct stat st;
			reg = fstatat(dirfd(d), de->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(st.st_mode);
		}
		if (!reg || st_valid_ref_name(de->d_name) < 0)
			continue;
		if (k == cap)
			v = st_xrealloc(v, (cap = cap ? cap * 2 : 8) * sizeof *v);
		v[k++] = st_xstrndup(de->d_name, strlen(de->d_name));
	}
	closedir(d);
	free(dir);
	if (k)
		qsort(v, k, sizeof *v, cmp_str);
	*names = v;
	*n = k;
	return 0;
}

/* Parses log lines "<N> <env id> <unix seconds> <reason>" (bad lines
 * skipped) into one allocation. */
static st_generation *parse_log(const char *p, size_t len, size_t *count)
{
	size_t lines = 1;
	for (size_t i = 0; i < len; i++)
		lines += p[i] == '\n';
	st_generation *g = st_xmalloc(lines * sizeof *g + len + 1);
	char *strs = (char *)(g + lines);
	size_t k = 0;
	const char *end = p + len;
	while (p <= end) {
		const char *le = memchr(p, '\n', (size_t)(end - p));
		if (!le)
			le = end;
		/* four fields: the reason is the rest of the line */
		const char *f[4];
		size_t fl[4];
		const char *q = p;
		int nf = 0;
		for (; nf < 3; nf++) {
			const char *sp = memchr(q, ' ', (size_t)(le - q));
			if (!sp)
				break;
			f[nf] = q;
			fl[nf] = (size_t)(sp - q);
			q = sp + 1;
		}
		if (nf == 3) {
			f[3] = q;
			fl[3] = (size_t)(le - q);
			/* Go's strconv.Atoi / ParseInt: optional sign, decimal digits */
			long long nv = 0, tv = 0;
			bool ok = true;
			for (int fi = 0; fi < 3 && ok; fi += 2) {
				const char *s = f[fi];
				size_t sl = fl[fi], i = 0;
				bool neg = false;
				if (sl && (s[0] == '+' || s[0] == '-')) {
					neg = s[0] == '-';
					i = 1;
				}
				if (i == sl)
					ok = false;
				long long v = 0;
				for (; ok && i < sl; i++) {
					if (s[i] < '0' || s[i] > '9' || v > (LLONG_MAX - (s[i] - '0')) / 10)
						ok = false;
					else
						v = v * 10 + (s[i] - '0');
				}
				if (neg)
					v = -v;
				if (fi == 0)
					nv = v;
				else
					tv = v;
			}
			char id[65];
			if (ok && fl[1] == 64) {
				memcpy(id, f[1], 64);
				id[64] = 0;
			}
			if (ok && nv >= 1 && nv <= INT_MAX && fl[1] == 64 && st_valid_id(id)) {
				g[k].n = (int)nv;
				memcpy(g[k].env_id, id, 65);
				g[k].time = tv;
				memcpy(strs, f[3], fl[3]);
				strs[fl[3]] = 0;
				g[k].reason = strs;
				strs += fl[3] + 1;
				k++;
			}
		}
		if (le == end)
			break;
		p = le + 1;
	}
	*count = k;
	return g;
}

int st_store_generations(st_store *s, const char *name, st_generation **out, size_t *n)
{
	*out = NULL;
	*n = 0;
	if (st_valid_ref_name(name) < 0)
		return -1;
	st_buf b = {0};
	char *p = xasprintf("%s/refs/%s.log", s->root[ST_TIER_DISK], name);
	if (read_file(p, &b) < 0) {
		int e = errno;
		st_buf_free(&b);
		if (e == ENOENT) {
			free(p);
			return 0;
		}
		path_err("open", p, e);
		free(p);
		return -1;
	}
	free(p);
	*out = parse_log(b.p, b.n, n);
	st_buf_free(&b);
	return 0;
}

int st_store_current(st_store *s, const char *name, st_generation *g)
{
	st_generation *gs;
	size_t n;
	if (st_store_generations(s, name, &gs, &n) < 0)
		return -1;
	if (!n) {
		free(gs);
		return 0;
	}
	*g = gs[n - 1];
	g->reason = NULL; /* lives in gs */
	free(gs);
	return 1;
}

/* Opens refs/<name>.log locked exclusively and reads its lines. */
static int lock_log(st_store *s, const char *name, st_generation **gs, size_t *n)
{
	char *p = xasprintf("%s/refs/%s.log", s->root[ST_TIER_DISK], name);
	int fd = open(p, O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
	if (fd < 0) {
		path_err("open", p, errno);
		free(p);
		return -1;
	}
	flock_retry(fd, LOCK_EX);
	st_buf b = {0};
	st_buf_put(&b, "", 0);
	char buf[8192];
	off_t off = 0;
	for (;;) {
		ssize_t r = pread(fd, buf, sizeof buf, off);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0) {
			path_err("read", p, errno);
			close(fd);
			free(p);
			st_buf_free(&b);
			return -1;
		}
		if (r == 0)
			break;
		st_buf_put(&b, buf, (size_t)r);
		off += r;
	}
	free(p);
	*gs = parse_log(b.p, b.n, n);
	st_buf_free(&b);
	return fd;
}

/* Writes the ref through tmp/ and appends the log line. */
static int set_ref(st_store *s, int logfd, const char *name, int n, const char *env_id, const char *reason)
{
	char *rel = xasprintf("refs/%s", name);
	char line[66];
	memcpy(line, env_id, 64);
	line[64] = '\n';
	int r = write_text(s, rel, line, 65, true);
	free(rel);
	if (r < 0)
		return -1;
	char *l = xasprintf("%d %s %lld %s\n", n, env_id, (long long)time(NULL), reason);
	char *p = xasprintf("%s/refs/%s.log", s->root[ST_TIER_DISK], name);
	int rc = 0;
	if (write_all(logfd, l, strlen(l)) < 0)
		rc = path_err("write", p, errno);
	else if (fsync(logfd) < 0)
		rc = path_err("sync", p, errno);
	free(l);
	free(p);
	return rc;
}

int st_store_update_ref(st_store *s, const char *name, const char *env_id, const char *reason, int *gen,
			bool *changed)
{
	if (gen)
		*gen = 0;
	if (changed)
		*changed = false;
	if (st_valid_ref_name(name) < 0)
		return -1;
	if (!st_valid_id(env_id))
		return quoted_err("invalid env id ", env_id, "");
	st_store_begin(s);
	st_generation *gs = NULL;
	size_t n = 0;
	int rc = -1;
	int fd = lock_log(s, name, &gs, &n);
	if (fd < 0)
		goto out;
	char cur[65];
	int r = st_store_ref(s, name, cur);
	if (r < 0)
		goto out;
	if (r > 0 && !strcmp(cur, env_id) && n > 0) {
		if (gen)
			*gen = gs[n - 1].n;
		rc = 0;
		goto out;
	}
	int max = 0;
	for (size_t i = 0; i < n; i++)
		if (gs[i].n > max)
			max = gs[i].n;
	if (gen)
		*gen = max + 1;
	if (changed)
		*changed = true;
	rc = set_ref(s, fd, name, max + 1, env_id, reason);
out:
	if (fd >= 0)
		close(fd);
	free(gs);
	st_store_end(s);
	return rc;
}

int st_store_rollback(st_store *s, const char *name, int *gen, char env_id[65])
{
	if (st_valid_ref_name(name) < 0)
		return -1;
	st_store_begin(s);
	st_generation *gs = NULL;
	size_t n = 0;
	int fd = -1, rc = -1;
	char cur[65];
	int r = st_store_ref(s, name, cur);
	if (r < 0)
		goto out;
	if (r == 0) {
		no_env(name);
		goto out;
	}
	fd = lock_log(s, name, &gs, &n);
	if (fd < 0)
		goto out;
	if (!n) {
		st_seterr("%s has no generation before 1", name);
		goto out;
	}
	int curn = gs[n - 1].n;
	const st_generation *target = NULL;
	for (size_t i = 0; i < n; i++)
		if (gs[i].n < curn && (!target || gs[i].n > target->n))
			target = &gs[i];
	if (!target) {
		st_seterr("%s has no generation before %d", name, curn);
		goto out;
	}
	{
		char *ep = xasprintf("%s/envs/%s", s->root[ST_TIER_DISK], target->env_id);
		struct stat st;
		bool there = stat(ep, &st) == 0;
		free(ep);
		if (!there) {
			st_seterr("env %s is missing", target->env_id);
			goto out;
		}
	}
	*gen = target->n;
	memcpy(env_id, target->env_id, 65);
	rc = set_ref(s, fd, name, target->n, target->env_id, "rollback");
out:
	if (fd >= 0)
		close(fd);
	free(gs);
	st_store_end(s);
	return rc;
}

int st_store_resolve(st_store *s, const char *spec, char id[65])
{
	if (!spec || !*spec)
		spec = ST_DEFAULT_REF;
	if (st_valid_ref_name(spec) == 0) {
		int r = st_store_ref(s, spec, id);
		if (r < 0)
			return -1;
		if (r > 0)
			return 0;
	}
	size_t n = strlen(spec);
	if (n < 8 || n > 64 || !is_hex_lower(spec))
		return no_env(spec);
	char *dir = xasprintf("%s/envs", s->root[ST_TIER_DISK]);
	DIR *d = opendir(dir);
	if (!d) {
		path_err("open", dir, errno);
		free(dir);
		return -1;
	}
	free(dir);
	size_t k = 0;
	char **names = NULL;
	struct dirent *de;
	while ((de = readdir(d)))
		if (st_valid_id(de->d_name) && !strncmp(de->d_name, spec, n)) {
			names = st_xrealloc(names, (k + 1) * sizeof *names);
			names[k++] = st_xstrndup(de->d_name, 64);
		}
	closedir(d);
	int rc;
	if (k > 1)
		rc = toml_quoted_err("", spec, " matches several environments");
	else if (k == 0)
		rc = no_env(spec);
	else {
		memcpy(id, names[0], 65);
		rc = 0;
	}
	st_store_strv_free(names, k);
	return rc;
}

/* ------------------------------------------------------------------ */
/* write-behind (section 2.8)                                          */

static void wb_count(st_store *s, int64_t n)
{
	pthread_mutex_lock(&s->wb_mu);
	s->wb_objects++;
	s->wb_bytes += n;
	pthread_mutex_unlock(&s->wb_mu);
}

struct staged {
	char *tmp;
	char rel[OBJREL_MAX];
	int64_t size;
	char *err;
};

struct stage_ctx {
	st_store *s;
	const struct wb_item *batch;
	struct staged *out;
};

/* Copies a RAM object into the disk tier's tmp/ with its mode, without
 * syncing; tmp stays NULL when the disk tier already has it. */
static void stage_one(size_t i, void *ud)
{
	struct stage_ctx *c = ud;
	st_store *s = c->s;
	struct staged *o = &c->out[i];
	obj_rel(c->batch[i].sum, c->batch[i].mode, o->rel);
	if (has_object_rel(s, ST_TIER_DISK, o->rel))
		return;
	int src = open_read(s->objfd[ST_TIER_RAM], o->rel);
	if (src < 0) {
		path_err("open", o->rel, errno);
		o->err = st_xstrndup(st_errmsg(), strlen(st_errmsg()));
		return;
	}
	char *tmp = st_store_temp_path(s, ST_TIER_DISK, NULL);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	int64_t n = 0;
	if (fd < 0) {
		path_err("open", tmp, errno);
	} else if (copy_fd(src, fd, &n) < 0) {
		path_err("write", tmp, errno);
		close(fd);
		fd = -1;
		unlink(tmp);
	} else if (finish_object(fd, tmp, c->batch[i].mode) < 0) { /* chmod, close; syncfs follows */
		fd = -1;
		unlink(tmp);
	} else {
		o->tmp = tmp;
		o->size = n;
		close(src);
		return;
	}
	close(src);
	free(tmp);
	o->err = st_xstrndup(st_errmsg(), strlen(st_errmsg()));
}

/* One batch: staged on the workers, one syncfs, then renamed. */
static int persist_batch(st_store *s, const struct wb_item *batch, size_t n, int *objects, int64_t *bytes,
			 char **err)
{
	st_store_begin(s);
	struct staged *out = st_xcalloc(n, sizeof *out);
	struct stage_ctx c = {s, batch, out};
	parallel(n, stage_one, &c);
	*objects = 0;
	*bytes = 0;
	bool dirty = false;
	for (size_t i = 0; i < n; i++) {
		if (out[i].err && !*err)
			*err = st_xstrndup(out[i].err, strlen(out[i].err));
		dirty |= out[i].tmp != NULL;
	}
	if (dirty && sync_fs(s->objfd[ST_TIER_DISK]) < 0) {
		char b[128];
		free(*err);
		*err = xasprintf("syncfs %s: %s", s->root[ST_TIER_DISK], errtext(errno, b, sizeof b));
		for (size_t i = 0; i < n; i++)
			if (out[i].tmp)
				unlink(out[i].tmp);
	} else {
		for (size_t i = 0; i < n; i++) {
			if (!out[i].tmp)
				continue;
			int c2 = place_object(s, ST_TIER_DISK, out[i].tmp, out[i].rel);
			if (c2 < 0 && !*err)
				*err = st_xstrndup(st_errmsg(), strlen(st_errmsg()));
			if (c2 > 0) {
				(*objects)++;
				*bytes += out[i].size;
			}
		}
	}
	for (size_t i = 0; i < n; i++) {
		free(out[i].tmp);
		free(out[i].err);
	}
	free(out);
	st_store_end(s);
	return 0;
}

static void *wb_main(void *arg)
{
	st_store *s = arg;
	for (;;) {
		pthread_mutex_lock(&s->wb_mu);
		size_t n = s->wb_n;
		struct wb_item *batch = s->wb_q;
		if (!n) {
			s->wb_running = false;
			pthread_cond_broadcast(&s->wb_cond);
			pthread_mutex_unlock(&s->wb_mu);
			return NULL;
		}
		s->wb_q = NULL;
		s->wb_n = s->wb_cap = 0;
		pthread_mutex_unlock(&s->wb_mu);
		int objects;
		int64_t bytes;
		char *err = NULL;
		persist_batch(s, batch, n, &objects, &bytes, &err);
		free(batch);
		pthread_mutex_lock(&s->wb_mu);
		s->wb_objects += objects;
		s->wb_bytes += bytes;
		if (err && !s->wb_err)
			s->wb_err = xasprintf("write-behind: %s", err);
		free(err);
		s->wb_pending -= n;
		pthread_cond_broadcast(&s->wb_cond);
		pthread_mutex_unlock(&s->wb_mu);
	}
}

static void wb_add(st_store *s, const uint8_t sum[32], uint32_t mode)
{
	pthread_mutex_lock(&s->wb_mu);
	if (s->wb_stopped) {
		pthread_mutex_unlock(&s->wb_mu);
		return;
	}
	if (s->wb_n == s->wb_cap)
		s->wb_q = st_xrealloc(s->wb_q, (s->wb_cap = s->wb_cap ? s->wb_cap * 2 : 256) * sizeof *s->wb_q);
	memcpy(s->wb_q[s->wb_n].sum, sum, 32);
	s->wb_q[s->wb_n].mode = mode;
	s->wb_n++;
	s->wb_pending++;
	if (!s->wb_running) {
		if (s->wb_thread_valid)
			pthread_join(s->wb_thread, NULL); /* it has left its loop */
		s->wb_thread_valid = false;
		if (pthread_create(&s->wb_thread, NULL, wb_main, s) == 0) {
			s->wb_running = true;
			s->wb_thread_valid = true;
		} else {
			/* no thread: copy synchronously */
			struct wb_item *batch = s->wb_q;
			size_t n = s->wb_n;
			s->wb_q = NULL;
			s->wb_n = s->wb_cap = 0;
			pthread_mutex_unlock(&s->wb_mu);
			int objects;
			int64_t bytes;
			char *err = NULL;
			persist_batch(s, batch, n, &objects, &bytes, &err);
			free(batch);
			pthread_mutex_lock(&s->wb_mu);
			s->wb_objects += objects;
			s->wb_bytes += bytes;
			if (err && !s->wb_err)
				s->wb_err = xasprintf("write-behind: %s", err);
			free(err);
			s->wb_pending -= n;
			pthread_cond_broadcast(&s->wb_cond);
		}
	}
	pthread_mutex_unlock(&s->wb_mu);
}

int st_store_flush(st_store *s, int *objects, int64_t *bytes)
{
	pthread_mutex_lock(&s->wb_mu);
	while (s->wb_pending > 0)
		pthread_cond_wait(&s->wb_cond, &s->wb_mu);
	if (objects)
		*objects = s->wb_objects;
	if (bytes)
		*bytes = s->wb_bytes;
	int rc = 0;
	if (s->wb_err) {
		st_seterr("%s", s->wb_err);
		rc = -1;
	}
	pthread_mutex_unlock(&s->wb_mu);
	return rc;
}

int st_store_close(st_store *s)
{
	if (!s)
		return 0;
	int rc = st_store_flush(s, NULL, NULL);
	char err[512];
	snprintf(err, sizeof err, "%s", rc < 0 ? st_errmsg() : "");
	pthread_mutex_lock(&s->wb_mu);
	s->wb_stopped = true;
	while (s->wb_running)
		pthread_cond_wait(&s->wb_cond, &s->wb_mu);
	bool join = s->wb_thread_valid;
	s->wb_thread_valid = false;
	pthread_mutex_unlock(&s->wb_mu);
	if (join)
		pthread_join(s->wb_thread, NULL);
	store_free(s);
	if (rc < 0)
		st_seterr("%s", err);
	return rc;
}

/* ------------------------------------------------------------------ */
/* removal                                                             */

/* Removes (dirfd, name) and everything below it, making directories
 * writable first; *freed += st_blocks*512 of every inode whose last link
 * it removed. path is the display path (grown and restored). */
static int force_remove_at(int dirfd, const char *name, st_buf *path, int64_t *freed)
{
	struct stat st;
	if (fstatat(dirfd, name, &st, AT_SYMLINK_NOFOLLOW) < 0) {
		if (errno == ENOENT)
			return 0;
		return path_err("lstat", path->p, errno);
	}
	if (!S_ISDIR(st.st_mode)) {
		if (unlinkat(dirfd, name, 0) < 0)
			return path_err("unlink", path->p, errno);
		if (st.st_nlink <= 1)
			*freed += (int64_t)st.st_blocks * 512;
		return 0;
	}
	if ((st.st_mode & 0700) != 0700 && fchmodat(dirfd, name, 0700, 0) < 0)
		return path_err("chmod", path->p, errno);
	int fd = openat(dirfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return path_err("open", path->p, errno);
	DIR *d = fdopendir(fd);
	if (!d) {
		close(fd);
		return path_err("open", path->p, errno);
	}
	/* collect names first: removing while reading is fine on Linux, but
	 * a stable list keeps the error order deterministic */
	char **names = NULL;
	size_t n = 0, cap = 0;
	struct dirent *de;
	while ((de = readdir(d))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		if (n == cap)
			names = st_xrealloc(names, (cap = cap ? cap * 2 : 16) * sizeof *names);
		names[n++] = st_xstrndup(de->d_name, strlen(de->d_name));
	}
	if (n)
		qsort(names, n, sizeof *names, cmp_str);
	int rc = 0;
	size_t keep = path->n;
	for (size_t i = 0; i < n && rc == 0; i++) {
		st_buf_putc(path, '/');
		st_buf_puts(path, names[i]);
		rc = force_remove_at(fd, names[i], path, freed);
		path->n = keep;
		path->p[keep] = 0;
	}
	st_store_strv_free(names, n);
	closedir(d);
	if (rc < 0)
		return -1;
	if (unlinkat(dirfd, name, AT_REMOVEDIR) < 0)
		return path_err("rmdir", path->p, errno);
	*freed += (int64_t)st.st_blocks * 512;
	return 0;
}

static int force_remove(const char *path, int64_t *freed)
{
	st_buf p = {0};
	st_buf_puts(&p, path);
	int64_t f = 0;
	int rc = force_remove_at(AT_FDCWD, path, &p, &f);
	st_buf_free(&p);
	if (freed)
		*freed = f;
	return rc;
}

/* ------------------------------------------------------------------ */
/* materialization (section 2.7)                                       */

struct farm {
	const st_manifest *m;
	int objfd;
	int32_t *dirs;   /* entry index per directory; dirs[0] = -1 (root) */
	size_t ndirs;
	int32_t *dir_of; /* directory index per entry (directories only) */
	int32_t *kid_off, *kids;
	int *fds;
	int32_t *queue;
	size_t qhead, qtail, left;
	pthread_mutex_t mu;
	pthread_cond_t cv;
	atomic_bool failed;
	char *err;
	bool missing; /* the first error is a missing object */
};

static void farm_fail(struct farm *f, bool missing, const char *fmt, ...) ST_PRINTF(3, 4);
static void farm_fail(struct farm *f, bool missing, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	char buf[1024];
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	pthread_mutex_lock(&f->mu);
	if (!f->err) {
		f->err = st_xstrndup(buf, strlen(buf));
		f->missing = missing;
	}
	atomic_store(&f->failed, true);
	pthread_mutex_unlock(&f->mu);
}

/* Copies object rel to (dirfd, name) with mode (the EMLINK case). */
static int copy_at(int objfd, const char *rel, int dirfd, const char *name, uint32_t mode, int *err_is_path)
{
	int src = open_read(objfd, rel);
	if (src < 0) {
		*err_is_path = 1;
		return -1;
	}
	*err_is_path = 0;
	int dfd = openat(dirfd, name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (dfd < 0) {
		int e = errno;
		close(src);
		errno = e;
		return -1;
	}
	int64_t n;
	int rc = copy_fd(src, dfd, &n);
	int e = errno;
	if (rc == 0 && fchmod(dfd, (mode_t)mode) < 0) {
		rc = -1;
		e = errno;
	}
	if (close(dfd) < 0 && rc == 0) {
		rc = -1;
		e = errno;
	}
	close(src);
	errno = e;
	return rc;
}

static void farm_dir(struct farm *f, int32_t d)
{
	int fd = f->fds[d];
	char rel[OBJREL_MAX], eb[128];
	if (!atomic_load(&f->failed)) {
		for (int32_t k = f->kid_off[d]; k < f->kid_off[d + 1]; k++) {
			const st_entry *e = &f->m->ent[f->kids[k]];
			const char *slash = strrchr(e->path, '/');
			const char *name = slash ? slash + 1 : e->path;
			if (e->type == ST_ENT_DIR) {
				if (mkdirat(fd, name, 0700) < 0) {
					farm_fail(f, false, "materialize %s: %s", e->path, errtext(errno, eb, sizeof eb));
					break;
				}
				int nfd = openat(fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
				if (nfd < 0) {
					farm_fail(f, false, "materialize %s: %s", e->path, errtext(errno, eb, sizeof eb));
					break;
				}
				int32_t c = f->dir_of[f->kids[k]];
				pthread_mutex_lock(&f->mu);
				f->fds[c] = nfd;
				f->left++;
				f->queue[f->qtail++] = c;
				pthread_cond_signal(&f->cv);
				pthread_mutex_unlock(&f->mu);
			} else if (e->type == ST_ENT_FILE) {
				obj_rel(e->sum, e->mode, rel);
				if (linkat(f->objfd, rel, fd, name, 0) == 0)
					continue;
				int err = errno, is_path = 0;
				if (err == EMLINK) {
					if (copy_at(f->objfd, rel, fd, name, e->mode, &is_path) == 0)
						continue;
					err = errno;
					if (is_path && err != ENOENT) {
						farm_fail(f, false, "open %s: %s", rel, errtext(err, eb, sizeof eb));
						break;
					}
				}
				if (err == ENOENT) {
					char on[ST_OBJNAME_MAX];
					st_object_name(e->sum, e->mode, on);
					farm_fail(f, true, "object %s is missing", on);
				} else {
					farm_fail(f, false, "materialize %s: %s", e->path, errtext(err, eb, sizeof eb));
				}
				break;
			} else if (e->type == ST_ENT_SYMLINK) {
				if (symlinkat(e->target, fd, name) < 0) {
					farm_fail(f, false, "materialize %s: %s", e->path, errtext(errno, eb, sizeof eb));
					break;
				}
			}
		}
	}
	uint32_t mode = d == 0 ? 0755 : f->m->ent[f->dirs[d]].mode;
	if (mode != 0700 && !atomic_load(&f->failed) && fchmod(fd, (mode_t)mode) < 0)
		farm_fail(f, false, "chmod %s: %s", d == 0 ? "." : f->m->ent[f->dirs[d]].path,
			  errtext(errno, eb, sizeof eb));
	close(fd);
	pthread_mutex_lock(&f->mu);
	if (--f->left == 0)
		pthread_cond_broadcast(&f->cv);
	pthread_mutex_unlock(&f->mu);
}

static void *farm_main(void *arg)
{
	struct farm *f = arg;
	for (;;) {
		pthread_mutex_lock(&f->mu);
		while (f->qhead == f->qtail && f->left > 0)
			pthread_cond_wait(&f->cv, &f->mu);
		if (f->qhead == f->qtail) {
			pthread_mutex_unlock(&f->mu);
			return NULL;
		}
		int32_t d = f->queue[f->qhead++];
		pthread_mutex_unlock(&f->mu);
		farm_dir(f, d);
	}
}

static pthread_once_t nofile_once = PTHREAD_ONCE_INIT;

/* Every queued directory keeps an fd open: lift the soft limit. */
static void raise_nofile(void)
{
	struct rlimit r;
	if (getrlimit(RLIMIT_NOFILE, &r) == 0 && r.rlim_cur < r.rlim_max) {
		r.rlim_cur = r.rlim_max;
		setrlimit(RLIMIT_NOFILE, &r);
	}
}

/* st_farm with the missing-object flag. */
static int farm_run(const st_manifest *m, int objfd, const char *root, bool *missing)
{
	*missing = false;
	pthread_once(&nofile_once, raise_nofile);
	struct farm f = {.m = m, .objfd = objfd};
	size_t n = m->n_ent;
	f.dir_of = st_xmalloc((n + 1) * sizeof *f.dir_of);
	f.dirs = st_xmalloc((n + 1) * sizeof *f.dirs);
	smap index = {0};
	smap_put(&index, "", 0, 0);
	f.dirs[f.ndirs++] = -1;
	for (size_t i = 0; i < n; i++)
		if (m->ent[i].type == ST_ENT_DIR) {
			f.dir_of[i] = (int32_t)f.ndirs;
			smap_put(&index, m->ent[i].path, strlen(m->ent[i].path), (int32_t)f.ndirs);
			f.dirs[f.ndirs++] = (int32_t)i;
		}
	int32_t *parent = st_xmalloc((n + 1) * sizeof *parent);
	f.kid_off = st_xcalloc(f.ndirs + 1, sizeof *f.kid_off);
	int rc = -1;
	for (size_t i = 0; i < n; i++) {
		const char *p = m->ent[i].path;
		int32_t d = smap_get(&index, p, parent_len(p, strlen(p)));
		if (d < 0) {
			st_seterr("tree manifest lacks the parent directory of %s", p);
			smap_free(&index);
			free(parent);
			goto out;
		}
		parent[i] = d;
		f.kid_off[d + 1]++;
	}
	smap_free(&index);
	for (size_t d = 0; d < f.ndirs; d++)
		f.kid_off[d + 1] += f.kid_off[d];
	f.kids = st_xmalloc((n + 1) * sizeof *f.kids);
	{
		int32_t *fill = st_xmalloc((f.ndirs + 1) * sizeof *fill);
		memcpy(fill, f.kid_off, f.ndirs * sizeof *fill);
		for (size_t i = 0; i < n; i++)
			f.kids[fill[parent[i]]++] = (int32_t)i;
		free(fill);
	}
	free(parent);
	f.fds = st_xmalloc(f.ndirs * sizeof *f.fds);
	f.queue = st_xmalloc(f.ndirs * sizeof *f.queue);
	int fd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0) {
		path_err("open", root, errno);
		goto out;
	}
	f.fds[0] = fd;
	f.queue[f.qtail++] = 0;
	f.left = 1;
	pthread_mutex_init(&f.mu, NULL);
	pthread_cond_init(&f.cv, NULL);
	pthread_t th[ST_STORE_WORKERS];
	size_t started = 0;
	size_t want = f.ndirs < ST_STORE_WORKERS ? f.ndirs : ST_STORE_WORKERS;
	for (size_t i = 1; i < want; i++)
		if (pthread_create(&th[started], NULL, farm_main, &f) == 0)
			started++;
	farm_main(&f);
	for (size_t i = 0; i < started; i++)
		pthread_join(th[i], NULL);
	pthread_mutex_destroy(&f.mu);
	pthread_cond_destroy(&f.cv);
	if (f.err) {
		st_seterr("%s", f.err);
		*missing = f.missing;
		free(f.err);
	} else {
		rc = 0;
	}
out:
	free(f.dir_of);
	free(f.dirs);
	free(f.kid_off);
	free(f.kids);
	free(f.fds);
	free(f.queue);
	return rc;
}

int st_farm(const st_manifest *m, int objfd, const char *root)
{
	bool missing;
	return farm_run(m, objfd, root, &missing);
}

char *st_store_tree_path(st_store *s, st_tier t, const char *id)
{
	return xasprintf("%s/trees/%s", s->root[t], id);
}

bool st_store_resident(st_store *s, st_tier t, const char *id)
{
	if (!s->root[t])
		return false;
	char *p = st_store_tree_path(s, t, id);
	struct stat st;
	bool ok = lstat(p, &st) == 0 && S_ISDIR(st.st_mode);
	free(p);
	return ok;
}

/* Builds dst from m in tier t through tmp/; keeps a concurrent winner. */
static int materialize_at(st_store *s, const st_manifest *m, st_tier t, const char *dst, bool *missing)
{
	*missing = false;
	char *tmp = st_store_temp_path(s, t, "tree");
	if (mkdir(tmp, 0700) < 0) {
		path_err("mkdir", tmp, errno);
		free(tmp);
		return -1;
	}
	int rc = farm_run(m, s->objfd[t], tmp, missing);
	if (rc == 0 && t == ST_TIER_DISK && sync_fs(s->objfd[t]) < 0)
		rc = path_err("syncfs", s->root[t], errno);
	if (rc == 0) {
		if (noreplace_rename(AT_FDCWD, tmp, AT_FDCWD, dst) < 0) {
			if (errno == EEXIST) {
				rc = force_remove(tmp, NULL);
				free(tmp);
				return rc;
			}
			rc = link_err("rename", tmp, dst, errno);
		}
	}
	if (rc < 0) {
		char err[512];
		snprintf(err, sizeof err, "%s", st_errmsg());
		force_remove(tmp, NULL);
		st_seterr("%s", err);
	}
	free(tmp);
	return rc;
}

/* Materialize for a caller holding the manifest. */
static int materialize_manifest(st_store *s, const char *id, const st_manifest *m, st_tier t, bool *missing)
{
	*missing = false;
	if (st_store_resident(s, t, id))
		return 0;
	char *dst = st_store_tree_path(s, t, id);
	st_store_begin(s);
	int rc = materialize_at(s, m, t, dst, missing);
	st_store_end(s);
	free(dst);
	return rc;
}

int st_store_materialize(st_store *s, const char *id, st_tier t, char **path)
{
	if (path)
		*path = NULL;
	if (!s->root[t]) {
		st_seterr("no %s tier", st_tier_name(t));
		return -1;
	}
	if (!st_store_resident(s, t, id)) {
		st_manifest *m = st_store_tree_manifest(s, id);
		if (!m)
			return -1;
		bool missing;
		int rc = materialize_manifest(s, id, m, t, &missing);
		st_manifest_free(m);
		if (rc < 0)
			return -1;
	}
	if (path)
		*path = st_store_tree_path(s, t, id);
	return 0;
}

/* ------------------------------------------------------------------ */
/* refetch sources                                                     */

static pthread_mutex_t sources_mu = PTHREAD_MUTEX_INITIALIZER;
static struct source {
	char name[32];
	st_refetch_fn fn;
	void *ud;
} sources[8];
static size_t n_sources;

void st_store_register_source(const char *name, st_refetch_fn fn, void *ud)
{
	pthread_mutex_lock(&sources_mu);
	size_t i = 0;
	while (i < n_sources && strcmp(sources[i].name, name))
		i++;
	if (i == n_sources && n_sources < ST_ARRAY_LEN(sources))
		n_sources++;
	if (i < n_sources) {
		snprintf(sources[i].name, sizeof sources[i].name, "%s", name);
		sources[i].fn = fn;
		sources[i].ud = ud;
	}
	pthread_mutex_unlock(&sources_mu);
}

static bool source_of(const char *name, st_refetch_fn *fn, void **ud)
{
	pthread_mutex_lock(&sources_mu);
	bool ok = false;
	for (size_t i = 0; i < n_sources; i++)
		if (!strcmp(sources[i].name, name) && sources[i].fn) {
			*fn = sources[i].fn;
			*ud = sources[i].ud;
			ok = true;
		}
	pthread_mutex_unlock(&sources_mu);
	return ok;
}

/* ------------------------------------------------------------------ */
/* RAM usage, fit and eviction (section 2.8)                           */

enum { INO_SHARDS = 32 };

struct inoset {
	uint64_t *v;
	size_t cap, n;
	int64_t total;
};

struct inoshard {
	_Alignas(64) pthread_mutex_t mu;
	struct inoset set;
};

struct usage {
	/* A completed earlier phase of this scan, never a persistent cache. */
	const struct usage *known;
	struct inoshard shard[INO_SHARDS];
};

static uint64_t ino_hash(uint64_t key)
{
	return key * 0x9e3779b97f4a7c15ULL >> 20;
}

/* Marks ino after a successful stat and charges its blocks exactly once. */
static bool ino_add(struct inoset *u, uint64_t key, uint64_t hash, int64_t blocks)
{
	if ((u->n + 1) * 2 > u->cap) {
		size_t ncap = u->cap ? u->cap * 2 : 128;
		uint64_t *nv = st_xcalloc(ncap, sizeof *nv);
		for (size_t i = 0; i < u->cap; i++)
			if (u->v[i]) {
				size_t j = ino_hash(u->v[i]) / INO_SHARDS & (ncap - 1);
				while (nv[j])
					j = (j + 1) & (ncap - 1);
				nv[j] = u->v[i];
			}
		free(u->v);
		u->v = nv;
		u->cap = ncap;
	}
	size_t j = hash / INO_SHARDS & (u->cap - 1);
	while (u->v[j]) {
		if (u->v[j] == key)
			return false;
		j = (j + 1) & (u->cap - 1);
	}
	u->v[j] = key;
	u->n++;
	u->total += blocks;
	return true;
}

/* Only the completed phase is probed without a lock. In particular, the
 * usual object hardlinks in trees need neither a stat nor a mutex. */
static bool usage_known(const struct usage *u, uint64_t ino)
{
	if (!u->known)
		return false;
	uint64_t key = ino + 1; /* 0 marks an empty slot */
	uint64_t hash = ino_hash(key);
	const struct inoset *set = &u->known->shard[hash & (INO_SHARDS - 1)].set;
	if (!set->cap)
		return false;
	size_t j = hash / INO_SHARDS & (set->cap - 1);
	while (set->v[j]) {
		if (set->v[j] == key)
			return true;
		j = (j + 1) & (set->cap - 1);
	}
	return false;
}

static bool usage_add(struct usage *u, const struct stat *st)
{
	if (usage_known(u, st->st_ino))
		return false;
	uint64_t key = (uint64_t)st->st_ino + 1;
	uint64_t hash = ino_hash(key);
	struct inoshard *shard = &u->shard[hash & (INO_SHARDS - 1)];
	pthread_mutex_lock(&shard->mu);
	bool fresh = ino_add(&shard->set, key, hash, (int64_t)st->st_blocks * 512);
	pthread_mutex_unlock(&shard->mu);
	return fresh;
}

static void usage_init(struct usage *u, const struct usage *known)
{
	u->known = known;
	for (size_t i = 0; i < INO_SHARDS; i++)
		pthread_mutex_init(&u->shard[i].mu, NULL);
}

/* All workers have joined before their phase is freed or its total read. */
static int64_t usage_free(struct usage *u)
{
	int64_t total = 0;
	for (size_t i = 0; i < INO_SHARDS; i++) {
		total += u->shard[i].set.total;
		free(u->shard[i].set.v);
		pthread_mutex_destroy(&u->shard[i].mu);
	}
	return total;
}

/* Counts the entries of the open directory fd (closed on return). */
static void usage_dir(struct usage *u, int fd)
{
	DIR *d = fdopendir(fd);
	if (!d) {
		close(fd);
		return;
	}
	struct dirent *de;
	while ((de = readdir(d))) {
		if (!de->d_ino || !strcmp(de->d_name, ".") || !strcmp(de->d_name, "..") || usage_known(u, de->d_ino))
			continue;
		struct stat st;
		if (fstatat(dirfd(d), de->d_name, &st, AT_SYMLINK_NOFOLLOW) < 0 || !usage_add(u, &st))
			continue;
		if (S_ISDIR(st.st_mode)) {
			int cfd = openat(dirfd(d), de->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
			if (cfd >= 0)
				usage_dir(u, cfd);
		}
	}
	closedir(d);
}

/* One path: counted, and with recurse, its contents. */
static void usage_path(struct usage *u, const char *p, bool recurse)
{
	struct stat st;
	if (lstat(p, &st) < 0 || !usage_add(u, &st))
		return;
	if (!recurse || !S_ISDIR(st.st_mode))
		return;
	int fd = open(p, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (fd >= 0)
		usage_dir(u, fd);
}

struct usage_scan {
	struct usage *u;
	const char *dir;
	char **names;
};

static void usage_one(size_t i, void *ud)
{
	struct usage_scan *c = ud;
	char *p = xasprintf("%s/%s", c->dir, c->names[i]);
	usage_path(c->u, p, true);
	free(p);
}

static void usage_scan_dir(struct usage *u, const char *dir)
{
	size_t n;
	char **names = list_names(dir, &n);
	struct usage_scan c = {u, dir, names};
	parallel(n, usage_one, &c);
	st_store_strv_free(names, n);
}

/* U: Σ st_blocks × 512 over the tier's files, each inode once. Each call
 * starts a fresh scan, including after every eviction. Freeze objects
 * and metadata before scanning trees, so their common hardlinks do not
 * contend with the workers discovering directories and EMLINK copies. */
static int64_t tier_usage(const char *r)
{
	struct usage u = {0}, tree_usage = {0};
	usage_init(&u, NULL);
	char *objs = xasprintf("%s/objects", r), *trees = xasprintf("%s/trees", r);
	usage_path(&u, r, false);
	usage_path(&u, objs, false);
	usage_scan_dir(&u, objs);
	usage_path(&u, trees, false);
	size_t n;
	char **names = list_names(r, &n);
	for (size_t i = 0; i < n; i++)
		if (strcmp(names[i], "objects") && strcmp(names[i], "trees")) {
			char *p = xasprintf("%s/%s", r, names[i]);
			usage_path(&u, p, true);
			free(p);
		}
	st_store_strv_free(names, n);
	usage_init(&tree_usage, &u);
	usage_scan_dir(&tree_usage, trees);
	free(objs);
	free(trees);
	int64_t total = usage_free(&tree_usage);
	return total + usage_free(&u);
}

static int64_t ram_usage(st_store *s)
{
	return tier_usage(s->root[ST_TIER_RAM]);
}

int64_t st_store_disk_usage(st_store *s)
{
	return tier_usage(s->root[ST_TIER_DISK]);
}

static int64_t capacity(st_store *s, int64_t u)
{
	int64_t c = s->ram_max;
	struct statfs st;
	if (statfs(s->root[ST_TIER_RAM], &st) == 0) {
		int64_t free_ = u + (int64_t)st.f_bavail * (int64_t)st.f_bsize;
		if (free_ < c)
			c = free_;
	}
	return c;
}

void st_store_ram_usage(st_store *s, int64_t *used, int64_t *cap)
{
	if (!st_store_has_ram(s)) {
		*used = *cap = 0;
		return;
	}
	int64_t u = ram_usage(s);
	*used = u;
	*cap = capacity(s, u);
}

/* A temp root name "<pid>-<starttime>-<id>": 'e' with an env id, 't'
 * with "tree-<tree id>", 0 for anything else; *id points into name. */
static char root_kind(const char *name, const char **id)
{
	const char *a = strchr(name, '-');
	const char *b = a ? strchr(a + 1, '-') : NULL;
	if (!a || a == name || !b)
		return 0;
	const char *rest = b + 1;
	if (!strncmp(rest, "tree-", 5) && st_valid_id(rest + 5)) {
		*id = rest + 5;
		return 't';
	}
	if (st_valid_id(rest)) {
		*id = rest;
		return 'e';
	}
	return 0;
}

/* The live temp roots under a tier root: "e<env id>" for an env's root,
 * "t<tree id>" for a tree root ("<pid>-<starttime>-tree-<tree id>"). */
static char **live_roots(const char *tier_root, size_t *count)
{
	char *dir = xasprintf("%s/roots", tier_root);
	size_t n;
	char **names = list_names(dir, &n);
	free(dir);
	size_t k = 0;
	for (size_t i = 0; i < n; i++) {
		const char *rid;
		char kind = root_kind(names[i], &rid);
		char *id = kind && alive(names[i]) ? xasprintf("%c%s", kind, rid) : NULL;
		free(names[i]);
		if (id)
			names[k++] = id;
	}
	*count = k;
	return names;
}

/* The trees of a tier's live roots. */
static void held_trees(st_store *s, st_tier t, strset *held)
{
	size_t n;
	char **ids = live_roots(s->root[t], &n);
	for (size_t i = 0; i < n; i++) {
		if (ids[i][0] == 't') {
			strset_add(held, ids[i] + 1);
			continue;
		}
		st_env *e = st_store_env(s, ids[i] + 1);
		if (e)
			strset_add(held, e->tree);
		st_env_free(e);
	}
	st_store_strv_free(ids, n);
}

/* Deletes RAM objects with st_nlink == 1 whose disk copy exists. */
static void drop_single_objects(st_store *s)
{
	char *dir = xasprintf("%s/objects", s->root[ST_TIER_RAM]);
	size_t ns;
	char **subs = list_names(dir, &ns);
	for (size_t i = 0; i < ns; i++) {
		char *sd = xasprintf("%s/%s", dir, subs[i]);
		size_t no;
		char **objs = list_names(sd, &no);
		for (size_t j = 0; j < no; j++) {
			char *rel = xasprintf("%s/%s", subs[i], objs[j]);
			struct stat st;
			if (fstatat(s->objfd[ST_TIER_RAM], rel, &st, AT_SYMLINK_NOFOLLOW) == 0 && st.st_nlink == 1 &&
			    has_object_rel(s, ST_TIER_DISK, rel))
				unlinkat(s->objfd[ST_TIER_RAM], rel, 0);
			free(rel);
		}
		st_store_strv_free(objs, no);
		free(sd);
	}
	st_store_strv_free(subs, ns);
	free(dir);
}

struct cand {
	char *id;
	int64_t mtime;
};

static int cand_cmp(const void *a, const void *b)
{
	const struct cand *x = a, *y = b;
	return x->mtime < y->mtime ? -1 : x->mtime > y->mtime;
}

/* The fit rule with eviction; need() is recomputed at every check. */
static int make_room(st_store *s, int64_t (*need)(void *), void *ud, bool *fits)
{
	*fits = false;
	if (!st_store_has_ram(s))
		return 0;
	pthread_mutex_lock(&s->fit_mu);
	int64_t u = ram_usage(s);
	if (u + need(ud) <= capacity(s, u)) {
		*fits = true;
		pthread_mutex_unlock(&s->fit_mu);
		return 0;
	}
	strset held;
	strset_init(&held);
	held_trees(s, ST_TIER_RAM, &held);
	char *dir = xasprintf("%s/trees", s->root[ST_TIER_RAM]);
	size_t n;
	char **names = list_names(dir, &n);
	struct cand *c = st_xmalloc((n + 1) * sizeof *c);
	size_t k = 0;
	for (size_t i = 0; i < n; i++) {
		if (!st_valid_id(names[i]) || strset_has(&held, names[i]))
			continue;
		char *p = xasprintf("%s/%s", dir, names[i]);
		struct stat st;
		if (lstat(p, &st) == 0 && S_ISDIR(st.st_mode))
			c[k++] = (struct cand){names[i], (int64_t)st.st_mtim.tv_sec * 1000000000 + st.st_mtim.tv_nsec};
		free(p);
	}
	qsort(c, k, sizeof *c, cand_cmp);
	int rc = 0;
	for (size_t i = 0;; i++) {
		if (i < k) {
			char *p = st_store_tree_path(s, ST_TIER_RAM, c[i].id);
			int r = force_remove(p, NULL);
			free(p);
			if (r < 0) {
				rc = -1;
				break;
			}
		}
		drop_single_objects(s);
		u = ram_usage(s);
		if (u + need(ud) <= capacity(s, u)) {
			*fits = true;
			break;
		}
		if (k == 0 || i >= k - 1)
			break;
	}
	free(c);
	st_store_strv_free(names, n);
	free(dir);
	strset_free(&held);
	pthread_mutex_unlock(&s->fit_mu);
	return rc;
}

static int64_t blocks4k(int64_t n)
{
	return (n + 4095) / 4096 * 4096;
}

struct absent_ctx {
	st_store *s;
	st_tier t;
	const st_entry *objs;
	bool *miss;
};

static void absent_one(size_t i, void *ud)
{
	struct absent_ctx *c = ud;
	char rel[OBJREL_MAX];
	obj_rel(c->objs[i].sum, c->objs[i].mode, rel);
	c->miss[i] = !has_object_rel(c->s, c->t, rel);
}

/* The objects of objs missing from tier t, in order (malloc'd). */
static st_entry *absent(st_store *s, st_tier t, const st_entry *objs, size_t n, size_t *out_n)
{
	st_entry *out = st_xmalloc((n + 1) * sizeof *out);
	if (s->objfd[t] < 0) {
		memcpy(out, objs, n * sizeof *out);
		*out_n = n;
		return out;
	}
	bool *miss = st_xcalloc(n + 1, sizeof *miss);
	struct absent_ctx c = {s, t, objs, miss};
	if (n > 256)
		parallel(n, absent_one, &c);
	else
		for (size_t i = 0; i < n; i++)
			absent_one(i, &c);
	size_t k = 0;
	for (size_t i = 0; i < n; i++)
		if (miss[i])
			out[k++] = objs[i];
	free(miss);
	*out_n = k;
	return out;
}

static int64_t need_of(const st_entry *objs, size_t n)
{
	int64_t t = 0;
	for (size_t i = 0; i < n; i++)
		t += blocks4k(objs[i].size);
	return t;
}

int64_t st_store_need(st_store *s, const st_manifest *m)
{
	size_t n, k;
	st_entry *objs = st_manifest_objects(m, &n);
	st_entry *miss = absent(s, ST_TIER_RAM, objs, n, &k);
	int64_t need = need_of(miss, k);
	free(miss);
	free(objs);
	return need;
}

static int64_t fixed_need(void *ud)
{
	return *(int64_t *)ud;
}

int st_store_make_room(st_store *s, int64_t need, bool *fits)
{
	return make_room(s, fixed_need, &need, fits);
}

/* ---- temp roots and loading ---- */

static char *take_root(st_store *s, st_tier t, const char *env_id)
{
	char self[64];
	self_name(self);
	char *p = xasprintf("%s/roots/%s-%s", s->root[t], self, env_id);
	pthread_mutex_lock(&s->roots_mu);
	size_t i = 0;
	while (i < s->n_roots && strcmp(s->roots[i].path, p))
		i++;
	if (i == s->n_roots) {
		int fd = open(p, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
		if (fd < 0) {
			path_err("open", p, errno);
			pthread_mutex_unlock(&s->roots_mu);
			free(p);
			return NULL;
		}
		close(fd);
		if (s->n_roots == s->cap_roots)
			s->roots = st_xrealloc(s->roots, (s->cap_roots = s->cap_roots ? s->cap_roots * 2 : 4) *
								 sizeof *s->roots);
		s->roots[s->n_roots++] = (struct root_use){st_xstrndup(p, strlen(p)), 0};
	}
	s->roots[i].n++;
	pthread_mutex_unlock(&s->roots_mu);
	return p;
}

static void drop_root(st_store *s, const char *p)
{
	pthread_mutex_lock(&s->roots_mu);
	for (size_t i = 0; i < s->n_roots; i++)
		if (!strcmp(s->roots[i].path, p)) {
			if (--s->roots[i].n <= 0) {
				unlink(p);
				free(s->roots[i].path);
				s->roots[i] = s->roots[--s->n_roots];
			}
			break;
		}
	pthread_mutex_unlock(&s->roots_mu);
}

void st_use_release(st_use *u)
{
	if (!u)
		return;
	if (u->root) {
		drop_root(u->s, u->root);
		free(u->root);
	}
	st_env_free(u->env);
	free(u->path);
	free(u);
}

/* The package manifests of an env: its own, or for a committed env those
 * of its nearest built ancestor. *built is that env; *owned (to free) is
 * set when it was read here. */
static st_manifest **pkg_manifests(st_store *s, const st_env *e0, size_t *count, const st_env **built,
				   st_env **owned)
{
	st_env *own = NULL;
	const st_env *e = e0;
	*owned = NULL;
	for (int depth = 0; st_env_committed(e); depth++) {
		if (depth > 1 << 16) {
			st_env_free(own);
			st_seterr("env parent chain does not end");
			return NULL;
		}
		st_env *p = st_store_env(s, e->parent);
		st_env_free(own);
		if (!p)
			return NULL;
		own = p;
		e = p;
	}
	st_manifest **ms = st_xcalloc(e->n_pkgs + 1, sizeof *ms);
	for (size_t i = 0; i < e->n_pkgs; i++) {
		ms[i] = st_store_manifest(s, e->pkgs[i].id);
		if (!ms[i]) {
			for (size_t j = 0; j < i; j++)
				st_manifest_free(ms[j]);
			free(ms);
			st_env_free(own);
			return NULL;
		}
	}
	*count = e->n_pkgs;
	*built = e;
	*owned = own;
	return ms;
}

static int missing_err(const st_entry *o, const char *env_id)
{
	char on[ST_OBJNAME_MAX];
	st_object_name(o->sum, o->mode, on);
	st_seterr("object %s is missing (needed by env %s)", on, env_id);
	return -1;
}

static void obj_key(const st_entry *o, char out[ST_OBJNAME_MAX])
{
	st_object_name(o->sum, o->mode, out);
}

/* Re-fetches the packages that hold the missing objects. */
static int refetch(st_store *s, const st_env *e, const char *env_id, const st_entry *missing, size_t nmiss,
		   st_tier t)
{
	size_t np = 0;
	const st_env *built = NULL;
	st_env *owned = NULL;
	st_manifest **pkgs = pkg_manifests(s, e, &np, &built, &owned);
	if (!pkgs)
		return -1;
	int rc = -1;
	strset want;
	strset_init(&want);
	char key[ST_OBJNAME_MAX];
	for (size_t i = 0; i < nmiss; i++) {
		obj_key(&missing[i], key);
		strset_add(&want, key);
	}
	bool *todo = st_xcalloc(np + 1, sizeof *todo);
	for (size_t i = 0; i < np; i++) {
		size_t no;
		st_entry *objs = st_manifest_objects(pkgs[i], &no);
		for (size_t j = 0; j < no; j++) {
			obj_key(&objs[j], key);
			if (strset_has(&want, key)) {
				todo[i] = true;
				smap_del(&want.m, key, strlen(key));
			}
		}
		free(objs);
	}
	for (size_t i = 0; i < nmiss; i++) {
		obj_key(&missing[i], key);
		if (strset_has(&want, key)) {
			missing_err(&missing[i], env_id);
			goto out;
		}
	}
	for (size_t i = 0; i < np; i++) {
		if (!todo[i])
			continue;
		size_t nf;
		const char *const *src = st_manifest_get(pkgs[i], "source", &nf);
		st_refetch_fn fn = NULL;
		void *ud = NULL;
		if (!src || nf != 1 || !source_of(src[0], &fn, &ud)) {
			size_t no;
			st_entry *objs = st_manifest_objects(pkgs[i], &no);
			for (size_t j = 0; j < no; j++)
				if (!st_store_has_object(s, objs[j].sum, objs[j].mode, NULL)) {
					missing_err(&objs[j], env_id);
					free(objs);
					goto out;
				}
			free(objs);
			continue;
		}
		if (fn(s, t, built, pkgs[i], ud) < 0)
			goto out;
	}
	st_tier other = t == ST_TIER_DISK ? ST_TIER_RAM : ST_TIER_DISK;
	for (size_t i = 0; i < nmiss; i++) {
		char rel[OBJREL_MAX];
		obj_rel(missing[i].sum, missing[i].mode, rel);
		if (has_object_rel(s, t, rel))
			continue;
		if (!has_object_rel(s, other, rel)) {
			missing_err(&missing[i], env_id);
			goto out;
		}
		if (copy_object(s, other, t, missing[i].sum, missing[i].mode, NULL) < 0)
			goto out;
	}
	rc = 0;
out:
	free(todo);
	strset_free(&want);
	for (size_t i = 0; i < np; i++)
		st_manifest_free(pkgs[i]);
	free(pkgs);
	st_env_free(owned);
	return rc;
}

struct copy_ctx {
	st_store *s;
	st_tier from, to;
	const st_entry *list;
	atomic_bool failed;
	pthread_mutex_t mu;
	char *err;
};

static void copy_one(size_t i, void *ud)
{
	struct copy_ctx *c = ud;
	if (atomic_load(&c->failed))
		return;
	if (copy_object(c->s, c->from, c->to, c->list[i].sum, c->list[i].mode, NULL) < 0) {
		pthread_mutex_lock(&c->mu);
		if (!c->err)
			c->err = st_xstrndup(st_errmsg(), strlen(st_errmsg()));
		atomic_store(&c->failed, true);
		pthread_mutex_unlock(&c->mu);
	}
}

/* Copies objects between tiers on the workers. */
static int copy_all(st_store *s, st_tier from, st_tier to, const st_entry *list, size_t n)
{
	if (!n)
		return 0;
	struct copy_ctx c = {.s = s, .from = from, .to = to, .list = list};
	pthread_mutex_init(&c.mu, NULL);
	parallel(n, copy_one, &c);
	pthread_mutex_destroy(&c.mu);
	if (c.err) {
		st_seterr("%s", c.err);
		free(c.err);
		return -1;
	}
	return 0;
}

/* Puts the objects miss (absent from tier t) into t: copied from the
 * other tier, or re-fetched from their package's source. */
static int ensure_objects(st_store *s, const st_env *e, const char *env_id, const st_entry *miss, size_t nmiss,
			  st_tier t)
{
	if (!nmiss)
		return 0;
	st_tier other = t == ST_TIER_DISK ? ST_TIER_RAM : ST_TIER_DISK;
	size_t nn;
	st_entry *nowhere = absent(s, other, miss, nmiss, &nn);
	if (nn && refetch(s, e, env_id, nowhere, nn, t) < 0) {
		free(nowhere);
		return -1;
	}
	strset gone;
	strset_init(&gone);
	char key[ST_OBJNAME_MAX];
	for (size_t i = 0; i < nn; i++) {
		obj_key(&nowhere[i], key);
		strset_add(&gone, key);
	}
	st_entry *list = st_xmalloc((nmiss + 1) * sizeof *list);
	size_t k = 0;
	for (size_t i = 0; i < nmiss; i++) {
		obj_key(&miss[i], key);
		if (!strset_has(&gone, key))
			list[k++] = miss[i];
	}
	strset_free(&gone);
	free(nowhere);
	int rc = copy_all(s, other, t, list, k);
	free(list);
	return rc;
}

/* Puts the missing objects into tier t and materializes the tree there,
 * once more when an object vanished in between. */
static int fill(st_store *s, const st_env *e, const char *env_id, const char *tree_id, const st_manifest *m,
		const st_entry *objs, size_t nobjs, st_entry *miss, size_t nmiss, st_tier t)
{
	int rc = -1;
	st_entry *cur = miss;
	for (int round = 0; round < 2; round++) {
		rc = ensure_objects(s, e, env_id, cur, nmiss, t);
		if (rc < 0)
			break;
		bool missing;
		rc = materialize_manifest(s, tree_id, m, t, &missing);
		if (rc == 0 || !missing)
			break;
		if (cur != miss)
			free(cur);
		cur = absent(s, t, objs, nobjs, &nmiss);
	}
	if (cur != miss)
		free(cur);
	return rc;
}

static void use_tier(st_store *s, st_use *u, st_tier t)
{
	u->tier = t;
	u->path = st_store_tree_path(s, t, u->tree_id);
	utimensat(AT_FDCWD, u->path, NULL, 0);
}

struct need_ctx {
	st_store *s;
	const st_entry *objs;
	size_t nobjs;
	st_entry *miss;
	size_t nmiss;
	bool checked;
};

static int64_t need_fn(void *ud)
{
	struct need_ctx *c = ud;
	if (c->checked) {
		free(c->miss);
		c->miss = absent(c->s, ST_TIER_RAM, c->objs, c->nobjs, &c->nmiss);
	}
	c->checked = true;
	return need_of(c->miss, c->nmiss);
}

/* Load of section 2.8: tree_id held by the root named root_name (the env
 * id, or "tree-<tree id>"); e (owned by the use) re-fetches. */
static st_use *load(st_store *s, st_env *e, const char *env_id, const char *tree_id, const char *root_name)
{
	st_store_begin(s);
	st_use *u = st_xcalloc(1, sizeof *u);
	u->s = s;
	u->env = e;
	snprintf(u->env_id, sizeof u->env_id, "%s", env_id);
	snprintf(u->tree_id, sizeof u->tree_id, "%s", tree_id);
	st_manifest *m = NULL;
	st_entry *objs = NULL;
	size_t nobjs = 0;
	if (st_store_has_ram(s)) {
		u->root = take_root(s, ST_TIER_RAM, root_name);
		if (!u->root)
			goto fail;
		if (st_store_resident(s, ST_TIER_RAM, tree_id)) {
			use_tier(s, u, ST_TIER_RAM);
			goto done;
		}
		m = st_store_tree_manifest(s, tree_id);
		if (!m)
			goto fail;
		objs = st_manifest_objects(m, &nobjs);
		struct need_ctx nc = {s, objs, nobjs, NULL, 0, false};
		nc.miss = absent(s, ST_TIER_RAM, objs, nobjs, &nc.nmiss);
		bool fits;
		int r = make_room(s, need_fn, &nc, &fits);
		if (r == 0 && fits) {
			r = fill(s, e, env_id, tree_id, m, objs, nobjs, nc.miss, nc.nmiss, ST_TIER_RAM);
			free(nc.miss);
			if (r < 0)
				goto fail;
			use_tier(s, u, ST_TIER_RAM);
			goto done;
		}
		free(nc.miss);
		drop_root(s, u->root);
		free(u->root);
		u->root = NULL;
		if (r < 0)
			goto fail;
	}
	u->root = take_root(s, ST_TIER_DISK, root_name);
	if (!u->root)
		goto fail;
	if (!st_store_resident(s, ST_TIER_DISK, tree_id)) {
		if (!m && !(m = st_store_tree_manifest(s, tree_id)))
			goto fail;
		if (!objs)
			objs = st_manifest_objects(m, &nobjs);
		size_t nm;
		st_entry *miss = absent(s, ST_TIER_DISK, objs, nobjs, &nm);
		int r = fill(s, e, env_id, tree_id, m, objs, nobjs, miss, nm, ST_TIER_DISK);
		free(miss);
		if (r < 0)
			goto fail;
	}
	use_tier(s, u, ST_TIER_DISK);
done:
	free(objs);
	st_manifest_free(m);
	st_store_end(s);
	return u;
fail:;
	char err[512];
	snprintf(err, sizeof err, "%s", st_errmsg());
	free(objs);
	st_manifest_free(m);
	st_use_release(u);
	st_store_end(s);
	st_seterr("%s", err);
	return NULL;
}

st_use *st_store_load(st_store *s, const char *env_id)
{
	st_env *e = st_store_env(s, env_id);
	if (!e)
		return NULL;
	char tree[65];
	snprintf(tree, sizeof tree, "%s", e->tree);
	return load(s, e, env_id, tree, env_id);
}

st_use *st_store_load_tree(st_store *s, const char *tree_id, const char *env_id)
{
	if (!st_valid_id(tree_id)) {
		st_seterr("invalid tree id %s", tree_id);
		return NULL;
	}
	st_env *e = st_store_env(s, env_id);
	if (!e)
		return NULL;
	char root[80];
	snprintf(root, sizeof root, "tree-%s", tree_id);
	return load(s, e, env_id, tree_id, root);
}

/* ------------------------------------------------------------------ */
/* gc (section 2.10)                                                   */

struct marks {
	strset envs, manifests, objects;
};

/* A mark-phase failure: "gc: <path>: <message>" (gc then deletes
 * nothing). Returns -1. */
static int gc_err(const char *path, const char *msg)
{
	st_seterr("gc: %s: %s", path, msg);
	return -1;
}

static int gc_errno(const char *path, int e)
{
	char b[128];
	return gc_err(path, errtext(e, b, sizeof b));
}

/* Reads a file gc marks from: 1 read, 0 absent (ENOENT), -1 gc error. */
static int read_mark(const char *path, st_buf *out)
{
	st_buf_reset(out);
	if (read_file(path, out) == 0)
		return 1;
	return errno == ENOENT ? 0 : gc_errno(path, errno);
}

/* Lists a directory gc marks from, sorted: absent gives none; any other
 * failure is a gc error. */
static int list_mark(const char *dir, char ***names, size_t *n)
{
	*names = NULL;
	*n = 0;
	DIR *d = opendir(dir);
	if (!d)
		return errno == ENOENT ? 0 : gc_errno(dir, errno);
	size_t cap = 0;
	char **v = NULL;
	struct dirent *de;
	errno = 0;
	while ((de = readdir(d))) {
		if (strcmp(de->d_name, ".") && strcmp(de->d_name, "..")) {
			if (*n == cap)
				v = st_xrealloc(v, (cap = cap ? cap * 2 : 16) * sizeof *v);
			v[(*n)++] = st_xstrndup(de->d_name, strlen(de->d_name));
		}
		errno = 0;
	}
	int e = errno;
	closedir(d);
	if (e) {
		st_store_strv_free(v, *n);
		*n = 0;
		return gc_errno(dir, e);
	}
	if (*n)
		qsort(v, *n, sizeof *v, cmp_str);
	*names = v;
	return 0;
}

static int mark_manifest(st_store *s, struct marks *mk, const char *id, bool tree)
{
	if (!strset_add(&mk->manifests, id))
		return 0;
	char *p = tree ? xasprintf("%s/trees/%s.manifest", s->root[ST_TIER_DISK], id)
		       : xasprintf("%s/pkgs/%s", s->root[ST_TIER_DISK], id);
	st_buf b = {0};
	int r = read_mark(p, &b);
	if (r <= 0) {
		free(p);
		st_buf_free(&b);
		return r;
	}
	st_manifest *m = st_manifest_parse(b.p ? b.p : "", b.n);
	st_buf_free(&b);
	if (!m || (m->kind == ST_KIND_TREE) != tree) {
		st_manifest_free(m);
		gc_err(p, "corrupt manifest");
		free(p);
		return -1;
	}
	free(p);
	size_t n;
	st_entry *objs = st_manifest_objects(m, &n);
	char rel[OBJREL_MAX];
	for (size_t i = 0; i < n; i++) {
		obj_rel(objs[i].sum, objs[i].mode, rel);
		strset_add(&mk->objects, rel);
	}
	free(objs);
	st_manifest_free(m);
	return 0;
}

static int mark_env(st_store *s, struct marks *mk, const char *id0)
{
	char id[65];
	snprintf(id, sizeof id, "%s", id0);
	while (*id && strset_add(&mk->envs, id)) {
		char *p = xasprintf("%s/envs/%s", s->root[ST_TIER_DISK], id);
		st_buf b = {0};
		int r = read_mark(p, &b);
		if (r <= 0) {
			free(p);
			st_buf_free(&b);
			return r;
		}
		st_env *e = st_env_parse(b.p ? b.p : "", b.n);
		st_buf_free(&b);
		if (!e) {
			gc_err(p, "corrupt env object");
			free(p);
			return -1;
		}
		free(p);
		int rc = 0;
		for (size_t i = 0; rc == 0 && i < e->n_pkgs; i++)
			rc = mark_manifest(s, mk, e->pkgs[i].id, false);
		if (rc == 0)
			rc = mark_manifest(s, mk, e->layer, false);
		if (rc == 0)
			rc = mark_manifest(s, mk, e->tree, true);
		snprintf(id, sizeof id, "%s", e->parent ? e->parent : "");
		st_env_free(e);
		if (rc < 0)
			return -1;
	}
	return 0;
}

static int cmp_int_desc(const void *a, const void *b)
{
	int x = *(const int *)a, y = *(const int *)b;
	return x > y ? -1 : x < y;
}

/* The roots/ directories gc honours besides the disk tier's: the RAM
 * tier's, or with env.store = "disk" those of this disk tier's RAM tier
 * locations that exist as directories (nothing created). */
static size_t ram_root_dirs(st_store *s, char *out[2])
{
	if (s->root[ST_TIER_RAM]) {
		out[0] = xasprintf("%s/roots", s->root[ST_TIER_RAM]);
		return 1;
	}
	char name[17];
	st_ram_name(s->root[ST_TIER_DISK], name);
	char *cands[2];
	size_t nc = 0, n = 0;
	const char *r = getenv("XDG_RUNTIME_DIR");
	if (r && r[0] == '/') {
		char *j = xasprintf("%s/sting/%s/roots", r, name);
		cands[nc++] = path_clean(j);
		free(j);
	}
	cands[nc++] = xasprintf("/dev/shm/sting-%ld/%s/roots", (long)geteuid(), name);
	for (size_t i = 0; i < nc; i++) {
		struct stat st;
		if (stat(cands[i], &st) == 0 && S_ISDIR(st.st_mode))
			out[n++] = cands[i];
		else
			free(cands[i]);
	}
	return n;
}

static void add_root(char ***v, size_t *n, size_t *cap, const char *id)
{
	if (*n == *cap)
		*v = st_xrealloc(*v, (*cap = *cap ? *cap * 2 : 16) * sizeof **v);
	(*v)[(*n)++] = st_xstrndup(id, 64);
}

/* The mark phase of 2.10; -1 with st_err "gc: <path>: <message>". */
static int mark(st_store *s, struct marks *mk)
{
	char **roots = NULL; /* env ids to mark, in order */
	size_t nroots = 0, caproots = 0;
	int rc = -1;
	char *refs_dir = xasprintf("%s/refs", s->root[ST_TIER_DISK]);
	char **refs = NULL, *dirs[3] = {0};
	size_t nrefs = 0, ndirs = 0;
	st_buf b = {0};
	if (list_mark(refs_dir, &refs, &nrefs) < 0)
		goto out;
	for (size_t r = 0; r < nrefs; r++) {
		if (st_valid_ref_name(refs[r]) < 0)
			continue;
		char *p = xasprintf("%s/%s", refs_dir, refs[r]);
		int got = read_mark(p, &b);
		if (got < 0) {
			free(p);
			goto out;
		}
		if (got > 0) {
			bool ok = b.n == 65 && b.p[64] == '\n';
			if (ok) {
				b.p[64] = 0;
				ok = st_valid_id(b.p);
			}
			if (!ok) {
				gc_err(p, "corrupt ref");
				free(p);
				goto out;
			}
			add_root(&roots, &nroots, &caproots, b.p);
		}
		char *lp = xasprintf("%s.log", p);
		free(p);
		got = read_mark(lp, &b);
		free(lp);
		if (got < 0)
			goto out;
		size_t n = 0;
		st_generation *gs = parse_log(got > 0 && b.p ? b.p : "", got > 0 ? b.n : 0, &n);
		int *ns = st_xmalloc((n + 1) * sizeof *ns);
		for (size_t i = 0; i < n; i++)
			ns[i] = gs[i].n;
		qsort(ns, n, sizeof *ns, cmp_int_desc);
		/* the env.keep highest distinct generation numbers */
		size_t distinct = 0;
		int lowest = INT_MAX;
		for (size_t i = 0; i < n && distinct < (size_t)(s->opts.keep > 0 ? s->opts.keep : 0); i++)
			if (i == 0 || ns[i] != ns[i - 1]) {
				distinct++;
				lowest = ns[i];
			}
		for (size_t i = 0; i < n; i++)
			if (distinct && gs[i].n >= lowest)
				add_root(&roots, &nroots, &caproots, gs[i].env_id);
		free(ns);
		free(gs);
	}
	/* live roots: the disk tier's, then the RAM tier's; tree roots mark
	 * their tree at once, env roots follow the ref envs */
	dirs[ndirs++] = xasprintf("%s/roots", s->root[ST_TIER_DISK]);
	ndirs += ram_root_dirs(s, dirs + 1);
	for (size_t k = 0; k < ndirs; k++) {
		char **names;
		size_t n;
		if (list_mark(dirs[k], &names, &n) < 0)
			goto out;
		int err = 0;
		for (size_t i = 0; i < n && !err; i++) {
			const char *id;
			char kind = root_kind(names[i], &id);
			if (!kind || !alive(names[i]))
				continue;
			if (kind == 't')
				err = mark_manifest(s, mk, id, true);
			else
				add_root(&roots, &nroots, &caproots, id);
		}
		st_store_strv_free(names, n);
		if (err)
			goto out;
	}
	for (size_t i = 0; i < nroots; i++)
		if (mark_env(s, mk, roots[i]) < 0)
			goto out;
	rc = 0;
out:
	st_buf_free(&b);
	st_store_strv_free(refs, nrefs);
	st_store_strv_free(roots, nroots);
	for (size_t k = 0; k < ndirs; k++)
		free(dirs[k]);
	free(refs_dir);
	return rc;
}

struct gc_count {
	int envs, manifests, trees, objects;
	int64_t freed;
};

static bool gc_rm(struct gc_count *c, const char *path)
{
	int64_t f = 0;
	st_buf p = {0};
	st_buf_puts(&p, path);
	int r = force_remove_at(AT_FDCWD, path, &p, &f);
	st_buf_free(&p);
	c->freed += f;
	return r == 0;
}

/* Removes cache/ files last modified before cutoff. */
static void sweep_cache(struct gc_count *c, const char *dir, time_t cutoff_s, long cutoff_ns)
{
	size_t n;
	char **names = list_names(dir, &n);
	for (size_t i = 0; i < n; i++) {
		char *p = xasprintf("%s/%s", dir, names[i]);
		struct stat st;
		if (lstat(p, &st) == 0) {
			if (S_ISDIR(st.st_mode))
				sweep_cache(c, p, cutoff_s, cutoff_ns);
			else if (st.st_mtim.tv_sec < cutoff_s ||
				 (st.st_mtim.tv_sec == cutoff_s && st.st_mtim.tv_nsec < cutoff_ns))
				gc_rm(c, p);
		}
		free(p);
	}
	st_store_strv_free(names, n);
}

static bool has_suffix(const char *s, const char *suf)
{
	size_t n = strlen(s), m = strlen(suf);
	return n >= m && !strcmp(s + n - m, suf);
}

int st_store_gc(st_store *s, FILE *w)
{
	pthread_mutex_lock(&s->lock_mu);
	for (int t = 0; t < 2; t++)
		if (s->lockfd[t] >= 0)
			flock_retry(s->lockfd[t], LOCK_EX);
	struct marks mk;
	strset_init(&mk.envs);
	strset_init(&mk.manifests);
	strset_init(&mk.objects);
	if (mark(s, &mk) < 0) {
		char err[1024];
		snprintf(err, sizeof err, "%s", st_errmsg());
		strset_free(&mk.envs);
		strset_free(&mk.manifests);
		strset_free(&mk.objects);
		for (int t = 0; t < 2; t++)
			if (s->lockfd[t] >= 0)
				flock(s->lockfd[t], LOCK_UN);
		pthread_mutex_unlock(&s->lock_mu);
		st_seterr("%s", err);
		return -1;
	}
	struct gc_count counts[2] = {{0}};
	const char *d = s->root[ST_TIER_DISK];
	struct gc_count *c = &counts[ST_TIER_DISK];
	size_t n;
	char *dir = xasprintf("%s/envs", d);
	char **names = list_names(dir, &n);
	for (size_t i = 0; i < n; i++) {
		char *p = xasprintf("%s/%s", dir, names[i]);
		if (!strset_has(&mk.envs, names[i]) && gc_rm(c, p))
			c->envs++;
		free(p);
	}
	st_store_strv_free(names, n);
	free(dir);
	dir = xasprintf("%s/pkgs", d);
	names = list_names(dir, &n);
	for (size_t i = 0; i < n; i++) {
		char *p = xasprintf("%s/%s", dir, names[i]);
		if (!strset_has(&mk.manifests, names[i]) && gc_rm(c, p))
			c->manifests++;
		free(p);
	}
	st_store_strv_free(names, n);
	free(dir);
	dir = xasprintf("%s/keys", d);
	names = list_names(dir, &n);
	for (size_t i = 0; i < n; i++) {
		char *p = xasprintf("%s/%s", dir, names[i]);
		st_buf b = {0};
		int r = read_file(p, &b);
		if (r == 0) {
			if (b.n && b.p[b.n - 1] == '\n')
				b.p[--b.n] = 0;
			const char *id = b.p ? b.p : "";
			bool live = strset_has(&mk.manifests, id);
			if (!strncmp(names[i], "build-", 6))
				live = strset_has(&mk.envs, id);
			else if (!strncmp(names[i], "resolve-", 8)) {
				/* names sort build- before resolve-: build keys are swept */
				char *bk = xasprintf("%s/build-%s", dir, id);
				struct stat st;
				live = lstat(bk, &st) == 0;
				free(bk);
			}
			if (!live)
				gc_rm(c, p);
		}
		st_buf_free(&b);
		free(p);
	}
	st_store_strv_free(names, n);
	free(dir);
	dir = xasprintf("%s/logs", d);
	names = list_names(dir, &n);
	for (size_t i = 0; i < n; i++) {
		size_t l = strlen(names[i]);
		if (l < 4 || strcmp(names[i] + l - 4, ".log"))
			continue;
		names[i][l - 4] = 0;
		bool live = strset_has(&mk.envs, names[i]);
		names[i][l - 4] = '.';
		if (!live) {
			char *p = xasprintf("%s/%s", dir, names[i]);
			gc_rm(c, p);
			free(p);
		}
	}
	st_store_strv_free(names, n);
	free(dir);
	{
		struct timespec now;
		clock_gettime(CLOCK_REALTIME, &now);
		char *cd = xasprintf("%s/cache", d);
		sweep_cache(c, cd, now.tv_sec - s->opts.index_ttl, now.tv_nsec);
		free(cd);
	}
	for (int t = 0; t < 2; t++) {
		const char *r = s->root[t];
		if (!r)
			continue;
		c = &counts[t];
		dir = xasprintf("%s/trees", r);
		names = list_names(dir, &n);
		for (size_t i = 0; i < n; i++) {
			bool is_manifest = has_suffix(names[i], ".manifest");
			char *id = st_xstrndup(names[i], strlen(names[i]) - (is_manifest ? 9 : 0));
			bool live = strset_has(&mk.manifests, id);
			free(id);
			if (live)
				continue;
			char *p = xasprintf("%s/%s", dir, names[i]);
			if (gc_rm(c, p)) {
				if (is_manifest)
					c->manifests++;
				else
					c->trees++;
			}
			free(p);
		}
		st_store_strv_free(names, n);
		free(dir);
		dir = xasprintf("%s/objects", r);
		size_t ns;
		char **subs = list_names(dir, &ns);
		for (size_t i = 0; i < ns; i++) {
			char *sd = xasprintf("%s/%s", dir, subs[i]);
			names = list_names(sd, &n);
			for (size_t j = 0; j < n; j++) {
				char *rel = xasprintf("%s/%s", subs[i], names[j]);
				if (!strset_has(&mk.objects, rel)) {
					char *p = xasprintf("%s/%s", sd, names[j]);
					if (gc_rm(c, p))
						c->objects++;
					free(p);
				}
				free(rel);
			}
			st_store_strv_free(names, n);
			free(sd);
		}
		st_store_strv_free(subs, ns);
		free(dir);
		static const char *const dead[] = {"roots", "tmp"};
		for (size_t k = 0; k < 2; k++) {
			dir = xasprintf("%s/%s", r, dead[k]);
			names = list_names(dir, &n);
			for (size_t i = 0; i < n; i++)
				if (!alive(names[i])) {
					char *p = xasprintf("%s/%s", dir, names[i]);
					gc_rm(c, p);
					free(p);
				}
			st_store_strv_free(names, n);
			free(dir);
		}
	}
	strset_free(&mk.envs);
	strset_free(&mk.manifests);
	strset_free(&mk.objects);
	int rc = 0;
	for (int t = 0; t < 2; t++) {
		if (!s->root[t])
			continue;
		char fs[ST_FMT_MAX];
		c = &counts[t];
		if (fprintf(w, "%s: removed %d envs, %d manifests, %d trees, %d objects, %s freed\n",
			    st_tier_name((st_tier)t), c->envs, c->manifests, c->trees, c->objects,
			    st_fmtsize(c->freed, fs)) < 0) {
			char b[128];
			st_seterr("write: %s", errtext(errno, b, sizeof b));
			rc = -1;
			break;
		}
	}
	for (int t = 0; t < 2; t++)
		if (s->lockfd[t] >= 0)
			flock(s->lockfd[t], LOCK_UN);
	pthread_mutex_unlock(&s->lock_mu);
	return rc;
}

/* ------------------------------------------------------------------ */
/* verify (section 9)                                                  */

struct problem {
	char *rel, *msg;
	size_t seq;
};

struct problems {
	struct problem *v;
	size_t n, cap;
};

static void add_problem(struct problems *ps, char *rel, char *msg)
{
	if (ps->n == ps->cap)
		ps->v = st_xrealloc(ps->v, (ps->cap = ps->cap ? ps->cap * 2 : 16) * sizeof *ps->v);
	ps->v[ps->n] = (struct problem){rel, msg, ps->n};
	ps->n++;
}

static int problem_cmp(const void *a, const void *b)
{
	const struct problem *x = a, *y = b;
	int c = strcmp(x->rel, y->rel);
	if (c)
		return c;
	return x->seq < y->seq ? -1 : x->seq > y->seq;
}

/* SHA-256 and fstat of a regular file; -1 on any failure. */
static int hash_file(int dirfd, const char *path, uint8_t sum[32], struct stat *st)
{
	int fd = open_read(dirfd, path);
	if (fd < 0)
		return -1;
	int rc = -1;
	if (fstat(fd, st) < 0 || !S_ISREG(st->st_mode))
		goto out;
	st_sha256_ctx *h = st_sha256_new();
	if (!h)
		goto out;
	char *buf = st_xmalloc(256 << 10);
	for (;;) {
		ssize_t n = read(fd, buf, 256 << 10);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0) {
			free(buf);
			st_sha256_free(h);
			goto out;
		}
		if (n == 0)
			break;
		st_sha256_update(h, buf, (size_t)n);
	}
	free(buf);
	rc = st_sha256_final(h, sum);
	st_sha256_free(h);
out:
	close(fd);
	return rc;
}

struct vobj_ctx {
	const char *dir;
	char **rels;
	const char **results;
};

static void verify_object(size_t i, void *ud)
{
	struct vobj_ctx *c = ud;
	const char *rel = c->rels[i];
	const char *slash = strchr(rel, '/'), *dash = slash ? strchr(slash + 1, '-') : NULL;
	uint8_t want[32], got[32];
	uint32_t mode;
	char hex[65];
	bool ok = slash && dash && slash - rel == 2 && (size_t)(dash - slash - 1) == 62;
	if (ok) {
		memcpy(hex, rel, 2);
		memcpy(hex + 2, slash + 1, 62);
		ok = parse_sum(hex, 64, want) && parse_mode(dash + 1, strlen(dash + 1), &mode);
	}
	c->results[i] = NULL;
	if (!ok) {
		c->results[i] = "content does not match its id";
		return;
	}
	char *p = xasprintf("%s/%s", c->dir, rel);
	struct stat st;
	if (hash_file(AT_FDCWD, p, got, &st) < 0 || memcmp(got, want, 32))
		c->results[i] = "content does not match its id";
	else if ((st.st_mode & 07777) != mode)
		c->results[i] = "mode does not match its name";
	free(p);
}

/* Re-hashes a tier's objects; returns their count. */
static size_t verify_objects(st_store *s, st_tier t, struct problems *ps)
{
	char *dir = xasprintf("%s/objects", s->root[t]);
	size_t ns, nr = 0, cap = 0;
	char **subs = list_names(dir, &ns), **rels = NULL;
	for (size_t i = 0; i < ns; i++) {
		char *sd = xasprintf("%s/%s", dir, subs[i]);
		size_t n;
		char **names = list_names(sd, &n);
		for (size_t j = 0; j < n; j++) {
			if (nr == cap)
				rels = st_xrealloc(rels, (cap = cap ? cap * 2 : 1024) * sizeof *rels);
			rels[nr++] = xasprintf("%s/%s", subs[i], names[j]);
		}
		st_store_strv_free(names, n);
		free(sd);
	}
	st_store_strv_free(subs, ns);
	const char **results = st_xcalloc(nr + 1, sizeof *results);
	struct vobj_ctx c = {dir, rels, results};
	parallel(nr, verify_object, &c);
	for (size_t i = 0; i < nr; i++)
		if (results[i])
			add_problem(ps, xasprintf("objects/%s", rels[i]), st_xstrndup(results[i], strlen(results[i])));
	free(results);
	st_store_strv_free(rels, nr);
	free(dir);
	return nr;
}

/* verify_tree's view of the materialized tree. */
enum { V_HAVE = 1, V_UNKNOWN = 2, V_LISTED = 4, V_SEEN = 8 };

struct vnode {
	char *path;
	struct stat st;
	int flags;
};

struct vtree {
	const char *root;
	struct vnode *v;
	size_t n, cap;
	smap map;
	bool root_listed;
};

static struct vnode *vnode_get(struct vtree *vt, const char *p, bool create)
{
	int32_t i = smap_get(&vt->map, p, strlen(p));
	if (i >= 0)
		return &vt->v[i];
	if (!create)
		return NULL;
	if (vt->n == vt->cap) {
		/* keys point at the paths, which do not move */
		vt->v = st_xrealloc(vt->v, (vt->cap = vt->cap ? vt->cap * 2 : 1024) * sizeof *vt->v);
	}
	struct vnode *nd = &vt->v[vt->n];
	nd->path = st_xstrndup(p, strlen(p));
	nd->flags = 0;
	smap_put(&vt->map, nd->path, strlen(nd->path), (int32_t)vt->n);
	vt->n++;
	return nd;
}

static void vt_walk(struct vtree *vt, const char *rel);

static void vt_stat(struct vtree *vt, const char *p)
{
	char *full = xasprintf("%s/%s", vt->root, p);
	struct stat st;
	int r = lstat(full, &st);
	int e = errno;
	free(full);
	if (r == 0) {
		struct vnode *nd = vnode_get(vt, p, true);
		nd->st = st;
		nd->flags |= V_HAVE;
		if (S_ISDIR(st.st_mode))
			vt_walk(vt, p);
	} else if (e == EACCES) {
		vnode_get(vt, p, true)->flags |= V_UNKNOWN;
	}
}

static void vt_walk(struct vtree *vt, const char *rel)
{
	char *full = *rel ? xasprintf("%s/%s", vt->root, rel) : xasprintf("%s", vt->root);
	DIR *d = opendir(full);
	free(full);
	if (!d)
		return;
	char **names = NULL;
	size_t n = 0, cap = 0;
	struct dirent *de;
	errno = 0;
	while ((de = readdir(d))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		if (n == cap)
			names = st_xrealloc(names, (cap = cap ? cap * 2 : 16) * sizeof *names);
		names[n++] = st_xstrndup(de->d_name, strlen(de->d_name));
	}
	bool failed = errno != 0;
	closedir(d);
	if (failed) {
		st_store_strv_free(names, n);
		return;
	}
	if (*rel) {
		vnode_get(vt, rel, true)->flags |= V_LISTED;
	} else {
		vt->root_listed = true;
	}
	for (size_t i = 0; i < n; i++) {
		char *p = *rel ? xasprintf("%s/%s", rel, names[i]) : xasprintf("%s", names[i]);
		vt_stat(vt, p);
		free(p);
	}
	st_store_strv_free(names, n);
}

static bool entry_matches(st_store *s, st_tier t, const char *root, const st_entry *e, const struct stat *st)
{
	switch (e->type) {
	case ST_ENT_DIR: return S_ISDIR(st->st_mode) && (uint32_t)(st->st_mode & 07777) == e->mode;
	case ST_ENT_SYMLINK: {
		if (!S_ISLNK(st->st_mode))
			return false;
		/* a symlink target is at most PATH_MAX - 1 bytes on Linux */
		size_t tl = strlen(e->target);
		if (tl >= PATH_MAX)
			return false;
		char *p = xasprintf("%s/%s", root, e->path);
		char buf[PATH_MAX + 1];
		ssize_t n = readlink(p, buf, sizeof buf);
		free(p);
		return n >= 0 && (size_t)n == tl && !memcmp(buf, e->target, tl);
	}
	case ST_ENT_FILE: {
		if (!S_ISREG(st->st_mode) || (uint32_t)(st->st_mode & 07777) != e->mode || st->st_size != e->size)
			return false;
		char rel[OBJREL_MAX];
		obj_rel(e->sum, e->mode, rel);
		struct stat ost;
		if (fstatat(s->objfd[t], rel, &ost, AT_SYMLINK_NOFOLLOW) == 0 && ost.st_dev == st->st_dev &&
		    ost.st_ino == st->st_ino)
			return true;
		char *p = xasprintf("%s/%s", root, e->path);
		uint8_t sum[32];
		struct stat hst;
		bool ok = hash_file(AT_FDCWD, p, sum, &hst) == 0 && !memcmp(sum, e->sum, 32);
		free(p);
		return ok;
	}
	}
	return false;
}

/* The paths where trees/<id> of tier t differs from its manifest. */
static void verify_tree(st_store *s, st_tier t, const char *id, struct problems *ps)
{
	char *root = xasprintf("%s/trees/%s", s->root[t], id);
	st_manifest *m = st_store_tree_manifest(s, id);
	struct vtree vt = {.root = root};
	vt_walk(&vt, "");
	char **bad = NULL;
	size_t nb = 0, cb = 0;
#define BAD(p)                                                                                                         \
	do {                                                                                                           \
		if (nb == cb)                                                                                          \
			bad = st_xrealloc(bad, (cb = cb ? cb * 2 : 16) * sizeof *bad);                                 \
		bad[nb++] = st_xstrndup((p), strlen(p));                                                               \
	} while (0)
	for (size_t i = 0; m && i < m->n_ent; i++) {
		const st_entry *e = &m->ent[i];
		struct vnode *nd = vnode_get(&vt, e->path, false);
		if (!nd || !(nd->flags & (V_HAVE | V_UNKNOWN))) {
			size_t pl = parent_len(e->path, strlen(e->path));
			bool listed;
			if (!pl) {
				listed = vt.root_listed;
			} else {
				char *pp = st_xstrndup(e->path, pl);
				struct vnode *pn = vnode_get(&vt, pp, false);
				listed = pn && (pn->flags & V_LISTED);
				free(pp);
			}
			if (!listed)
				vt_stat(&vt, e->path);
		}
		nd = vnode_get(&vt, e->path, true);
		nd->flags |= V_SEEN;
		if (nd->flags & V_UNKNOWN)
			continue;
		if (!(nd->flags & V_HAVE) || !entry_matches(s, t, root, e, &nd->st))
			BAD(e->path);
	}
	for (size_t i = 0; i < vt.n; i++)
		if ((vt.v[i].flags & (V_HAVE | V_UNKNOWN)) && !(vt.v[i].flags & V_SEEN))
			BAD(vt.v[i].path);
#undef BAD
	if (nb)
		qsort(bad, nb, sizeof *bad, cmp_str);
	for (size_t i = 0; i < nb; i++) {
		if (i > 0 && !strcmp(bad[i], bad[i - 1]))
			continue;
		st_buf msg = {0};
		st_buf_puts(&msg, "differs from its manifest at ");
		st_esc(&msg, bad[i], strlen(bad[i]));
		add_problem(ps, xasprintf("trees/%s", id), msg.p);
	}
	st_store_strv_free(bad, nb);
	for (size_t i = 0; i < vt.n; i++)
		free(vt.v[i].path);
	free(vt.v);
	smap_free(&vt.map);
	st_manifest_free(m);
	free(root);
}

int st_store_verify(st_store *s, FILE *w, int *problems)
{
	st_store_begin(s);
	size_t n_objects = 0, n_manifests = 0, n_trees = 0, n_problems = 0;
	int rc = 0;
	for (int t = 0; t < 2 && rc == 0; t++) {
		const char *r = s->root[t];
		if (!r)
			continue;
		struct problems ps = {0};
		n_objects += verify_objects(s, (st_tier)t, &ps);
		if (t == ST_TIER_DISK) {
			static const char *const dirs[] = {"envs", "pkgs", "trees"};
			for (size_t k = 0; k < 3; k++) {
				char *dir = xasprintf("%s/%s", r, dirs[k]);
				size_t n;
				char **names = list_names(dir, &n);
				for (size_t i = 0; i < n; i++) {
					bool is_manifest = has_suffix(names[i], ".manifest");
					if (k == 2 && !is_manifest)
						continue;
					char *id = st_xstrndup(names[i], strlen(names[i]) - (is_manifest ? 9 : 0));
					char *rel = xasprintf("%s/%s", dirs[k], names[i]);
					char *p = xasprintf("%s/%s", r, rel);
					st_buf b = {0};
					int rr = read_file(p, &b);
					n_manifests++;
					char got[65] = "";
					if (rr == 0)
						st_text_id(b.p ? b.p : "", b.n, got);
					if (rr < 0 || strcmp(got, id))
						add_problem(&ps, xasprintf("%s", rel),
							    xasprintf("text does not match its id"));
					if (k != 0 && rr == 0) {
						st_manifest *m = st_manifest_parse(b.p ? b.p : "", b.n);
						if (m) {
							size_t no;
							st_entry *objs = st_manifest_objects(m, &no);
							for (size_t j = 0; j < no; j++)
								if (!st_store_has_object(s, objs[j].sum, objs[j].mode,
											 NULL)) {
									char on[ST_OBJNAME_MAX];
									st_object_name(objs[j].sum, objs[j].mode, on);
									add_problem(&ps, xasprintf("%s", rel),
										    xasprintf("missing object %s", on));
								}
							free(objs);
							st_manifest_free(m);
						}
					}
					st_buf_free(&b);
					free(p);
					free(rel);
					free(id);
				}
				st_store_strv_free(names, n);
				free(dir);
			}
		}
		char *dir = xasprintf("%s/trees", r);
		size_t n;
		char **names = list_names(dir, &n);
		for (size_t i = 0; i < n; i++) {
			if (has_suffix(names[i], ".manifest"))
				continue;
			n_trees++;
			char *mp = xasprintf("%s/trees/%s.manifest", s->root[ST_TIER_DISK], names[i]);
			struct stat st;
			bool none = lstat(mp, &st) < 0 && errno == ENOENT;
			free(mp);
			if (none) {
				add_problem(&ps, xasprintf("trees/%s", names[i]), xasprintf("no manifest"));
				continue;
			}
			verify_tree(s, (st_tier)t, names[i], &ps);
		}
		st_store_strv_free(names, n);
		free(dir);
		if (ps.n)
			qsort(ps.v, ps.n, sizeof *ps.v, problem_cmp);
		for (size_t i = 0; i < ps.n; i++) {
			if (rc == 0 && fprintf(w, "%s: %s: %s\n", st_tier_name((st_tier)t), ps.v[i].rel, ps.v[i].msg) < 0) {
				char b[128];
				st_seterr("write: %s", errtext(errno, b, sizeof b));
				rc = -1;
			}
			free(ps.v[i].rel);
			free(ps.v[i].msg);
		}
		n_problems += ps.n;
		free(ps.v);
	}
	if (rc == 0 && fprintf(w, "checked %zu objects, %zu manifests, %zu trees: %zu problems\n", n_objects,
			       n_manifests, n_trees, n_problems) < 0) {
		char b[128];
		st_seterr("write: %s", errtext(errno, b, sizeof b));
		rc = -1;
	}
	st_store_end(s);
	if (problems)
		*problems = rc == 0 ? (int)n_problems : 0;
	return rc;
}
