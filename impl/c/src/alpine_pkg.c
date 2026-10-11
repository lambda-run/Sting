/* alpine_pkg.c - Alpine package verification and extraction into the
 * store (spec/env.md sections 3.3, 3.4). */
#include "alpine_internal.h"

#include <stdlib.h>
#include <string.h>

/* ---- string map ---- */

static uint64_t str_hash(const char *s)
{
	uint64_t h = 1469598103934665603ull;
	for (; *s; s++)
		h = (h ^ (unsigned char)*s) * 1099511628211ull;
	return h;
}

static size_t map_slot(const alp_map *m, const char *key)
{
	size_t i = (size_t)str_hash(key) & (m->cap - 1);
	while (m->keys[i] && strcmp(m->keys[i], key) != 0)
		i = (i + 1) & (m->cap - 1);
	return i;
}

void *alp_map_get(const alp_map *m, const char *key)
{
	if (!m->cap)
		return NULL;
	size_t i = map_slot(m, key);
	return m->keys[i] ? m->vals[i] : NULL;
}

void alp_map_put(alp_map *m, const char *key, void *val)
{
	if ((m->n + 1) * 2 > m->cap) {
		alp_map old = *m;
		m->cap = old.cap ? old.cap * 2 : 64;
		m->keys = st_xcalloc(m->cap, sizeof *m->keys);
		m->vals = st_xcalloc(m->cap, sizeof *m->vals);
		m->n = 0;
		for (size_t i = 0; i < old.cap; i++)
			if (old.keys[i]) {
				size_t j = map_slot(m, old.keys[i]);
				m->keys[j] = old.keys[i];
				m->vals[j] = old.vals[i];
				m->n++;
			}
		free(old.keys);
		free(old.vals);
	}
	size_t i = map_slot(m, key);
	if (!m->keys[i]) {
		m->keys[i] = key;
		m->n++;
	}
	m->vals[i] = val;
}

void alp_map_free(alp_map *m)
{
	free(m->keys);
	free(m->vals);
	memset(m, 0, sizeof *m);
}

/* ---- identities ---- */

const char *const alp_script_types[7] = {"pre-install", "post-install", "pre-deinstall", "post-deinstall",
					 "pre-upgrade", "post-upgrade", "trigger"};

#define MAX_SCRIPT 262144

static int b64val(char c)
{
	if (c >= 'A' && c <= 'Z')
		return c - 'A';
	if (c >= 'a' && c <= 'z')
		return c - 'a' + 26;
	if (c >= '0' && c <= '9')
		return c - '0' + 52;
	if (c == '+')
		return 62;
	if (c == '/')
		return 63;
	return -1;
}

/* base64.StdEncoding.DecodeString: '\r' and '\n' ignored, padding
 * required, at most cap bytes; -1 when invalid or longer. */
static int b64_decode(const char *s, uint8_t *out, size_t cap, size_t *n)
{
	char q[4];
	size_t qn = 0, o = 0;
	bool done = false;
	for (;; s++) {
		if (*s == '\r' || *s == '\n')
			continue;
		if (!*s)
			break;
		if (done)
			return -1;
		q[qn++] = *s;
		if (qn < 4)
			continue;
		qn = 0;
		int v[4], pad = 0;
		for (int i = 0; i < 4; i++) {
			if (q[i] == '=') {
				if (i < 2)
					return -1;
				pad++;
				v[i] = 0;
				continue;
			}
			if (pad)
				return -1;
			v[i] = b64val(q[i]);
			if (v[i] < 0)
				return -1;
		}
		uint8_t b[3] = {(uint8_t)(v[0] << 2 | v[1] >> 4), (uint8_t)(v[1] << 4 | v[2] >> 2),
				(uint8_t)(v[2] << 6 | v[3])};
		for (int i = 0; i < 3 - pad; i++) {
			if (o == cap)
				return -1;
			out[o++] = b[i];
		}
		if (pad)
			done = true;
	}
	if (qn)
		return -1;
	*n = o;
	return 0;
}

static int hexv(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

static int hex_decode(const char *s, size_t sn, uint8_t *out, size_t cap, size_t *n)
{
	if (sn % 2 || sn / 2 > cap)
		return -1;
	for (size_t i = 0; i < sn / 2; i++) {
		int a = hexv(s[2 * i]), b = hexv(s[2 * i + 1]);
		if (a < 0 || b < 0)
			return -1;
		out[i] = (uint8_t)(a << 4 | b);
	}
	*n = sn / 2;
	return 0;
}

bool alp_parse_identity(const char *c, alp_identity *id)
{
	memset(id, 0, sizeof *id);
	if (strlen(c) < 2)
		return false;
	size_t size;
	if (c[1] == '1')
		size = 20;
	else if (c[1] == '2')
		size = 32;
	else
		return false;
	size_t n;
	if (c[0] == 'Q') {
		if (b64_decode(c + 2, id->sum, sizeof id->sum, &n) < 0)
			return false;
	} else if (c[0] == 'X') {
		if (hex_decode(c + 2, strlen(c + 2), id->sum, sizeof id->sum, &n) < 0)
			return false;
	} else {
		return false;
	}
	if (n != size)
		return false;
	id->len = n;
	id->sha1 = size == 20;
	return true;
}

void alp_identity_hex(const alp_identity *id, char out[65])
{
	st_hex(id->sum, id->len, out);
}

/* ---- extraction ---- */

typedef struct {
	uint32_t mode;
	int64_t size;
	uint8_t sum[32];
	char sha1[41];
} pkg_file;

typedef struct {
	st_store *st;
	st_tier t;
	st_manifest *man;
	alp_extract_stats *stats;
	alp_map files;   /* path -> pkg_file* */
	alp_map entries; /* path -> index + 1 */
	pkg_file **owned;
	size_t n_owned;
} ex;

static int pkg_fail(alp_gzm *m, bool *pkg_err)
{
	st_buf d = {0};
	if (alp_gzm_detail(m, &d)) {
		st_seterr("corrupt package (%s)", d.p);
		*pkg_err = true;
	} else {
		st_seterr("%s", d.p);
	}
	st_buf_free(&d);
	return -1;
}

static int corrupt(bool *pkg_err, const char *detail)
{
	st_seterr("corrupt package (%s)", detail);
	*pkg_err = true;
	return -1;
}

static void meta(st_manifest *m, const char *key, const char *const *f, size_t n)
{
	st_manifest_add_meta(m, key, f, n);
}

static void add_entry(ex *x, const st_entry *e)
{
	uintptr_t i = (uintptr_t)alp_map_get(&x->entries, e->path);
	if (i) {
		st_entry *cur = &x->man->ent[i - 1];
		const char *path = cur->path;
		*cur = *e;
		cur->path = path;
		if (e->target)
			cur->target = st_arena_strndup(x->man->arena, e->target, strlen(e->target));
		return;
	}
	st_entry *s = st_manifest_add(x->man, e);
	(void)s;
	alp_map_put(&x->entries, x->man->ent[x->man->n_ent - 1].path, (void *)(uintptr_t)x->man->n_ent);
}

static void tar_meta(ex *x, char t, const alp_tar_entry *e, const char *sha1, const char *path)
{
	char tt[2] = {t, 0}, uid[24], gid[24];
	snprintf(uid, sizeof uid, "%lld", (long long)e->uid);
	snprintf(gid, sizeof gid, "%lld", (long long)e->gid);
	const char *f[7] = {tt, e->uname, e->gname, uid, gid, sha1, path};
	meta(x->man, "tar", f, 7);
}

int alp_extract(st_store *st, st_tier t, alp_src src, const alp_pkginfo *p, st_manifest **out,
		alp_extract_stats *stats, bool *pkg_err)
{
	*pkg_err = false;
	*out = NULL;
	memset(stats, 0, sizeof *stats);
	alp_identity id;
	if (!alp_parse_identity(p->identity, &id)) {
		st_seterr("identity mismatch");
		*pkg_err = true;
		return -1;
	}
	alp_gzm m;
	alp_gzm_init(&m, src);
	alp_tar tr;
	alp_tar_init(&tr, &m);
	ex x = {st, t, st_manifest_new(ST_KIND_PKG), stats, {0}, {0}, NULL, 0};
	st_digest_ctx *ih = NULL, *dh = NULL, *s1 = NULL;
	st_buf pkginfo = {0}, scripts[7] = {{0}};
	bool have_script[7] = {0}, have_pkginfo = false;
	char **info_lines = NULL;
	size_t n_info = 0;
	int ret = -1;
	/* the package's objects are published together after every check
	 * (one shared syncfs in the disk tier, spec/env.md 2.7); the caller
	 * publishes the manifest afterwards */
	st_batch *batch = st_store_batch(st, t);
	if (!batch) {
		alp_tar_free(&tr);
		alp_gzm_free(&m);
		st_manifest_free(x.man);
		return -1;
	}

	if (alp_gzm_next(&m, NULL) < 0 || alp_gzm_skip(&m) < 0) {
		pkg_fail(&m, pkg_err);
		goto out;
	}
	ih = st_digest_new(id.sha1 ? ST_SHA1 : ST_SHA256);
	if (!ih)
		goto out;
	int r = alp_gzm_next(&m, ih);
	if (r < 0) {
		pkg_fail(&m, pkg_err);
		goto out;
	}
	if (r == 0) {
		corrupt(pkg_err, "expected 3 gzip members, found 1");
		goto out;
	}
	for (;;) {
		alp_tar_entry *e;
		r = alp_tar_next(&tr, &e);
		if (r < 0) {
			pkg_fail(&m, pkg_err);
			goto out;
		}
		if (r == 0)
			break;
		const char *name = e->name;
		if (!*name || name[0] != '.' || strchr(name, '/')) {
			corrupt(pkg_err, "data entry in control member");
			goto out;
		}
		if (!strcmp(name, ".PKGINFO")) {
			st_buf_reset(&pkginfo);
			if (alp_tar_read_all(&tr, &pkginfo) < 0) {
				pkg_fail(&m, pkg_err);
				goto out;
			}
			have_pkginfo = true;
		} else if (!strcmp(name, ".INSTALL")) {
			corrupt(pkg_err, ".INSTALL is not supported");
			goto out;
		} else {
			for (int k = 0; k < 7; k++) {
				if (strcmp(name + 1, alp_script_types[k]) != 0)
					continue;
				if (e->size > MAX_SCRIPT) {
					corrupt(pkg_err, "script larger than 262144 bytes");
					goto out;
				}
				st_buf_reset(&scripts[k]);
				if (alp_tar_read_all(&tr, &scripts[k]) < 0) {
					pkg_fail(&m, pkg_err);
					goto out;
				}
				have_script[k] = true;
			}
		}
	}
	if (alp_gzm_skip(&m) < 0) {
		pkg_fail(&m, pkg_err);
		goto out;
	}
	uint8_t isum[32];
	if (st_digest_final(ih, isum) < 0)
		goto out;
	if (memcmp(isum, id.sum, id.len) != 0) {
		st_seterr("identity mismatch");
		*pkg_err = true;
		goto out;
	}
	if (!have_pkginfo) {
		corrupt(pkg_err, "no .PKGINFO");
		goto out;
	}
	uint8_t datahash[32];
	bool have_datahash = false;
	/* bufio.Scanner lines: split on \n, a final \r dropped. */
	for (size_t i = 0; i < pkginfo.n;) {
		const char *nl = memchr(pkginfo.p + i, '\n', pkginfo.n - i);
		size_t e = nl ? (size_t)(nl - pkginfo.p) : pkginfo.n;
		const char *l = pkginfo.p + i;
		size_t ln = e - i;
		if (ln > 0 && l[ln - 1] == '\r')
			ln--;
		i = e + 1;
		if (ln == 0 || l[0] == '#')
			continue;
		const char *sep = memmem(l, ln, " = ", 3);
		if (!sep)
			continue;
		size_t kn = (size_t)(sep - l);
		const char *v = sep + 3;
		size_t vn = ln - kn - 3;
		if ((kn == 8 && !memcmp(l, "replaces", 8)) || (kn == 17 && !memcmp(l, "replaces_priority", 17)) ||
		    (kn == 8 && !memcmp(l, "triggers", 8))) {
			info_lines = st_xrealloc(info_lines, (n_info + 1) * sizeof *info_lines);
			info_lines[n_info++] = st_xstrndup(l, ln);
		} else if (kn == 8 && !memcmp(l, "datahash", 8)) {
			size_t dn;
			uint8_t d[32];
			if (hex_decode(v, vn < 64 ? vn : 64, d, sizeof d, &dn) == 0 && dn == 32) {
				memcpy(datahash, d, 32);
				have_datahash = true;
			}
		}
	}
	if (!have_datahash) {
		corrupt(pkg_err, "no datahash");
		goto out;
	}
	{
		const char *f1[1];
		f1[0] = "alpine";
		meta(x.man, "source", f1, 1);
		f1[0] = p->name;
		meta(x.man, "name", f1, 1);
		f1[0] = p->version;
		meta(x.man, "version", f1, 1);
		f1[0] = p->arch;
		meta(x.man, "arch", f1, 1);
		f1[0] = p->identity;
		meta(x.man, "identity", f1, 1);
		char dhex[65];
		st_hex(datahash, 32, dhex);
		f1[0] = dhex;
		meta(x.man, "datahash", f1, 1);
		for (size_t i = 0; i < p->n_index; i++) {
			f1[0] = p->index[i];
			meta(x.man, "index", f1, 1);
		}
		for (size_t i = 0; i < n_info; i++) {
			f1[0] = info_lines[i];
			meta(x.man, "pkginfo", f1, 1);
		}
		for (int k = 0; k < 7; k++) {
			if (!have_script[k])
				continue;
			st_object o;
			if (st_batch_put(batch, scripts[k].p ? scripts[k].p : "", scripts[k].n, 0755, &o) < 0)
				goto out;
			char hex[65], size[24];
			st_hex(o.sum, 32, hex);
			snprintf(size, sizeof size, "%lld", (long long)o.size);
			const char *f3[3] = {alp_script_types[k], hex, size};
			meta(x.man, "script", f3, 3);
		}
	}

	dh = st_digest_new(ST_SHA256);
	s1 = st_digest_new(ST_SHA1);
	if (!dh || !s1)
		goto out;
	r = alp_gzm_next(&m, dh);
	if (r < 0) {
		pkg_fail(&m, pkg_err);
		goto out;
	}
	if (r == 0) {
		corrupt(pkg_err, "expected 3 gzip members, found 2");
		goto out;
	}
	alp_tar_free(&tr);
	alp_tar_init(&tr, &m);
	uint8_t buf[65536];
	for (;;) {
		alp_tar_entry *e;
		r = alp_tar_next(&tr, &e);
		if (r < 0) {
			pkg_fail(&m, pkg_err);
			goto out;
		}
		if (r == 0)
			break;
		if (e->name[0] == '.')
			continue;
		size_t pn = strlen(e->name);
		while (pn > 0 && e->name[pn - 1] == '/')
			pn--;
		char *path = st_arena_strndup(x.man->arena, e->name, pn);
		if (alp_malicious_path(path)) {
			st_buf d = {0};
			st_buf_printf(&d, "%s: invalid path", path);
			corrupt(pkg_err, d.p);
			st_buf_free(&d);
			goto out;
		}
		switch (e->type) {
		case '5': {
			st_entry en = {.type = ST_ENT_DIR, .mode = e->mode, .path = path};
			add_entry(&x, &en);
			tar_meta(&x, 'd', e, "-", path);
			break;
		}
		case '0': {
			st_objw *w = st_batch_objw(batch, e->mode);
			if (!w)
				goto out;
			bool need_sha1 = !e->has_sha1;
			if (need_sha1)
				st_digest_reset(s1);
			for (;;) {
				ssize_t n = alp_tar_read(&tr, buf, sizeof buf);
				if (n < 0) {
					st_objw_abort(w);
					pkg_fail(&m, pkg_err);
					goto out;
				}
				if (n == 0)
					break;
				if (need_sha1)
					st_digest_update(s1, buf, (size_t)n);
				if (st_objw_write(w, buf, (size_t)n) < 0) {
					st_objw_abort(w);
					goto out;
				}
			}
			st_object o;
			if (st_objw_commit(w, &o) < 0)
				goto out;
			stats->files++;
			uint8_t sum1[20];
			if (need_sha1) {
				if (st_digest_final(s1, sum1) < 0)
					goto out;
			} else {
				memcpy(sum1, e->sha1, 20);
			}
			pkg_file *f = st_xcalloc(1, sizeof *f);
			x.owned = st_xrealloc(x.owned, (x.n_owned + 1) * sizeof *x.owned);
			x.owned[x.n_owned++] = f;
			f->mode = e->mode;
			f->size = o.size;
			memcpy(f->sum, o.sum, 32);
			st_hex(sum1, 20, f->sha1);
			alp_map_put(&x.files, path, f);
			st_entry en = {.type = ST_ENT_FILE, .mode = e->mode, .size = o.size, .path = path};
			memcpy(en.sum, o.sum, 32);
			add_entry(&x, &en);
			tar_meta(&x, 'f', e, f->sha1, path);
			break;
		}
		case '1': {
			size_t ln = strlen(e->link);
			while (ln > 0 && e->link[ln - 1] == '/')
				ln--;
			char *target = st_xstrndup(e->link, ln);
			pkg_file *f = alp_map_get(&x.files, target);
			free(target);
			if (!f) {
				st_buf d = {0};
				st_buf_printf(&d, "%s: hardlink to a missing entry", path);
				corrupt(pkg_err, d.p);
				st_buf_free(&d);
				goto out;
			}
			alp_map_put(&x.files, path, f);
			stats->files++;
			st_entry en = {.type = ST_ENT_FILE, .mode = f->mode, .size = f->size, .path = path};
			memcpy(en.sum, f->sum, 32);
			add_entry(&x, &en);
			tar_meta(&x, 'h', e, f->sha1, path);
			break;
		}
		case '2': {
			if (!*e->link) {
				st_buf d = {0};
				st_buf_printf(&d, "%s: empty symlink target", path);
				corrupt(pkg_err, d.p);
				st_buf_free(&d);
				goto out;
			}
			uint8_t sum1[20];
			if (e->has_sha1)
				memcpy(sum1, e->sha1, 20);
			else if (st_digest(ST_SHA1, e->link, strlen(e->link), sum1) < 0)
				goto out;
			char hex[41];
			st_hex(sum1, 20, hex);
			st_entry en = {.type = ST_ENT_SYMLINK, .mode = 0777, .path = path, .target = e->link};
			add_entry(&x, &en);
			tar_meta(&x, 'l', e, hex, path);
			break;
		}
		}
	}
	if (alp_gzm_skip(&m) < 0) {
		pkg_fail(&m, pkg_err);
		goto out;
	}
	uint8_t got[32];
	if (st_digest_final(dh, got) < 0)
		goto out;
	int count;
	if (alp_gzm_drain(&m, &count) < 0) {
		pkg_fail(&m, pkg_err);
		goto out;
	}
	if (count != 3) {
		st_buf d = {0};
		st_buf_printf(&d, "expected 3 gzip members, found %d", count);
		corrupt(pkg_err, d.p);
		st_buf_free(&d);
		goto out;
	}
	if (memcmp(got, datahash, 32) != 0) {
		st_seterr("datahash mismatch");
		*pkg_err = true;
		goto out;
	}
	{
		int created;
		int64_t written;
		st_batch *b = batch;
		batch = NULL;
		if (st_batch_commit(b, &created, &written) < 0)
			goto out;
		stats->new_objects += created;
		stats->written += written;
	}
	*out = x.man;
	x.man = NULL;
	ret = 0;
out:
	st_batch_abort(batch);
	st_manifest_free(x.man);
	for (size_t i = 0; i < x.n_owned; i++)
		free(x.owned[i]);
	free(x.owned);
	alp_map_free(&x.files);
	alp_map_free(&x.entries);
	for (size_t i = 0; i < n_info; i++)
		free(info_lines[i]);
	free(info_lines);
	st_buf_free(&pkginfo);
	for (int k = 0; k < 7; k++)
		st_buf_free(&scripts[k]);
	st_digest_free(ih);
	st_digest_free(dh);
	st_digest_free(s1);
	alp_tar_free(&tr);
	alp_gzm_free(&m);
	return ret;
}
