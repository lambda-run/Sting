/* apk_dep.c - dependency syntax of apk-tools v3.0.8: ctype classes
 * (src/ctype.c), the blob pullers of src/blob.c, apk_dep_parse,
 * apk_blob_pull_dep(s), apk_dep_is_provided/materialized, apk_dep_analyze
 * and the dependency printers of src/package.c; port of
 * go/env/alpine/dep.go. */
#include <stdlib.h>

#include "apk_internal.h"

const char *st_apk_strerror(int err)
{
	switch (err) {
	case ST_APK_OK: return "ok";
	case ST_APK_EDEPFORMAT: return "dependency format is invalid";
	case ST_APK_EPKGVERSION: return "package version is invalid";
	case ST_APK_EV2DB:
	case ST_APK_ETOOOLD: return "v2 database format error";
	}
	return "unknown error";
}

static bool ctype_is(unsigned char c, int cls)
{
	switch (cls) {
	case CTYPE_HEXDIGIT: return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
	case CTYPE_VERSION_SUFFIX: return c >= 'a' && c <= 'z';
	case CTYPE_DEPENDENCY_COMPARER: return c == '<' || c == '=' || c == '>' || c == '~';
	case CTYPE_DEPENDENCY_SEPARATOR: return c == ' ' || c == '\n';
	}
	return false;
}

/* apk_blob_spn: returns the leading run of class characters, b the rest. */
apk_blob apk_blob_spn(apk_blob *b, int cls)
{
	size_t i = 0;
	while (i < b->n && ctype_is((unsigned char)b->p[i], cls))
		i++;
	apk_blob r = {b->p, i};
	b->p += i, b->n -= i;
	return r;
}

apk_blob apk_blob_cspn(apk_blob *b, int cls)
{
	size_t i = 0;
	while (i < b->n && !ctype_is((unsigned char)b->p[i], cls))
		i++;
	apk_blob r = {b->p, i};
	b->p += i, b->n -= i;
	return r;
}

static int dx(unsigned char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	if (c == '+')
		return 0x3e;
	return 0xff;
}

uint64_t apk_blob_pull_uint(apk_blob *b, int radix)
{
	uint64_t val = 0;
	while (b->n > 0 && b->p[0] != 0) {
		int ch = dx((unsigned char)b->p[0]);
		if (ch >= radix)
			break;
		val = val * (uint64_t)radix + (uint64_t)ch;
		b->p++, b->n--;
	}
	return val;
}

static uint8_t b64_decode(unsigned char c)
{
	if (c >= 'A' && c <= 'Z')
		return (uint8_t)(c - 'A');
	if (c >= 'a' && c <= 'z')
		return (uint8_t)(c - 'a' + 26);
	if (c >= '0' && c <= '9')
		return (uint8_t)(c - '0' + 52);
	if (c == '+')
		return 0x3e;
	if (c == '/')
		return 0x3f;
	if (c == '=')
		return 0;
	return 0xff;
}

static bool pull_base64(apk_blob *b, uint8_t *dst, size_t n)
{
	size_t needed = ((n + 2) / 3) * 4;
	if (b->n < needed)
		return false;
	const unsigned char *s = (const unsigned char *)b->p;
	uint8_t r = 0;
	size_t src = 0, d = 0;
	for (; d + 2 < n; src += 4, d += 3) {
		uint8_t t0 = b64_decode(s[src]), t1 = b64_decode(s[src + 1]), t2 = b64_decode(s[src + 2]),
			t3 = b64_decode(s[src + 3]);
		r |= t0 | t1 | t2 | t3;
		dst[d] = (uint8_t)(t0 << 2 | t1 >> 4);
		dst[d + 1] = (uint8_t)(t1 << 4 | t2 >> 2);
		dst[d + 2] = (uint8_t)(((t2 << 6) & 0xc0) | t3);
	}
	if (r == 0xff)
		return false;
	if (d != n) {
		uint8_t tmp[4], rr = 0;
		for (int i = 0; i < 4; i++) {
			tmp[i] = b64_decode(s[src + (size_t)i]);
			rr |= tmp[i];
		}
		if (rr == 0xff)
			return false;
		size_t left = n - d;
		dst[d] = (uint8_t)(tmp[0] << 2 | tmp[1] >> 4);
		if (left > 1)
			dst[d + 1] = (uint8_t)(tmp[1] << 4 | tmp[2] >> 2);
		else if (s[src + 2] != '=')
			return false;
		if (left > 2)
			dst[d + 2] = (uint8_t)(((tmp[2] << 6) & 0xc0) | tmp[3]);
		else if (s[src + 3] != '=')
			return false;
	}
	b->p += needed, b->n -= needed;
	return true;
}

static bool pull_hexdump(apk_blob *b, uint8_t *dst, size_t n)
{
	if (n * 2 > b->n)
		return false;
	int r = 0;
	for (size_t i = 0; i < n; i++) {
		int r1 = dx((unsigned char)b->p[2 * i]), r2 = dx((unsigned char)b->p[2 * i + 1]);
		r |= r1 | r2;
		dst[i] = (uint8_t)((r1 << 4) + r2);
	}
	if (r == 0xff)
		return false;
	b->p += 2 * n, b->n -= 2 * n;
	return true;
}

static size_t digest_len(int alg)
{
	switch (alg) {
	case ST_APK_DIGEST_SHA1:
	case ST_APK_DIGEST_SHA256_160: return 20;
	case ST_APK_DIGEST_SHA256: return 32;
	}
	return 0;
}

/* apk_blob_pull_digest; false is a NULL blob (d->len set as far as Go's). */
bool apk_pull_digest(apk_blob *b, struct apk_digest *d)
{
	memset(d, 0, sizeof *d);
	if (b->n < 2)
		return false;
	char encoding = b->p[0];
	switch (b->p[1]) {
	case '1': d->alg = ST_APK_DIGEST_SHA1; break;
	case '2': d->alg = ST_APK_DIGEST_SHA256; break;
	default: d->alg = ST_APK_DIGEST_NONE; return false;
	}
	b->p += 2, b->n -= 2;
	bool b64;
	size_t tail;
	if (encoding == 'X')
		b64 = false, tail = 24;
	else if (encoding == 'Q')
		b64 = true, tail = 16;
	else {
		d->alg = ST_APK_DIGEST_NONE;
		return false;
	}
	size_t n = digest_len(d->alg);
	bool ok = b64 ? pull_base64(b, d->data, n) : pull_hexdump(b, d->data, n);
	if (!ok) {
		d->alg = ST_APK_DIGEST_NONE;
		return false;
	}
	d->len = (uint8_t)n;
	if (d->alg == ST_APK_DIGEST_SHA1 && b->n == tail &&
	    (b64 ? b64_decode((unsigned char)b->p[0]) != 0xff : dx((unsigned char)b->p[0]) != 0xff)) {
		d->alg = ST_APK_DIGEST_SHA256;
		d->len = 32;
		memset(d->data + 20, 0, 12);
		return b64 ? pull_base64(b, d->data + 20, 12) : pull_hexdump(b, d->data + 20, 12);
	}
	return true;
}

static const char b64_alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

void apk_push_hash(const uint8_t *h, size_t n, st_buf *out)
{
	if (n != 20)
		return;
	st_buf_puts(out, "Q1");
	for (size_t i = 0; i < n; i += 3) {
		uint32_t v = 0;
		size_t k = n - i < 3 ? n - i : 3;
		for (size_t j = 0; j < k; j++)
			v |= (uint32_t)h[i + j] << (16 - 8 * j);
		for (size_t j = 0; j < 4; j++)
			st_buf_putc(out, j <= k ? b64_alphabet[(v >> (18 - 6 * j)) & 0x3f] : '=');
	}
}

/* apk_dep_parse. */
static bool dep_parse(apk_blob spec, apk_blob *name, int *op, apk_blob *version)
{
	*op = 0;
	if (spec.n > 0 && spec.p[0] == '!') {
		spec.p++, spec.n--;
		*op |= ST_APK_VERSION_CONFLICT;
	}
	apk_blob n = apk_blob_cspn(&spec, CTYPE_DEPENDENCY_COMPARER);
	if (spec.n > 0) {
		apk_blob bop = apk_blob_spn(&spec, CTYPE_DEPENDENCY_COMPARER);
		if (spec.n == 0)
			return false;
		*op |= apk_version_result_mask(bop);
		if ((*op & ~ST_APK_VERSION_CONFLICT) == 0)
			return false;
		*name = n;
		*version = spec;
		return true;
	}
	*name = n;
	*op |= ST_APK_DEPMASK_ANY;
	*version = (apk_blob){"", 0};
	return true;
}

/* apk_blob_pull_dep; false means the blob became NULL. */
bool apk_pull_dep(st_apk_db *db, apk_blob *b, bool allow_tag, st_apk_dep *dep)
{
	memset(dep, 0, sizeof *dep);
	apk_blob bdep = apk_blob_cspn(b, CTYPE_DEPENDENCY_SEPARATOR);
	apk_blob_spn(b, CTYPE_DEPENDENCY_SEPARATOR);
	apk_blob bname, bver;
	int op;
	if (!dep_parse(bdep, &bname, &op, &bver))
		return false;
	bool broken = (op & ST_APK_DEPMASK_CHECKSUM) != ST_APK_DEPMASK_CHECKSUM && !apk_version_validate_blob(bver);
	int tag = 0;
	const char *at = bname.n ? memchr(bname.p, '@', bname.n) : NULL;
	if (at) {
		if (!allow_tag)
			return false;
		apk_blob btag = {at + 1, bname.n - (size_t)(at + 1 - bname.p)};
		bname.n = (size_t)(at - bname.p);
		tag = apk_db_get_tag_id(db, btag);
	}
	dep->name = apk_db_get_name(db, bname.p, bname.n);
	dep->version = apk_db_strdup(db, bver.p, bver.n);
	dep->repository_tag = tag;
	dep->op = op;
	dep->broken = broken;
	return true;
}

void apk_dep_vec_push(st_apk_db *db, struct apk_dep_vec *v, const st_apk_dep *d)
{
	if (v->n == v->cap) {
		size_t nc = v->cap ? 2 * v->cap : 4;
		v->v = apk_arena_grow(db, v->v, v->n, nc, sizeof *v->v);
		v->cap = nc;
	}
	v->v[v->n++] = *d;
}

/* apk_blob_pull_deps, appending to deps. */
int apk_pull_deps(st_apk_db *db, apk_blob b, struct apk_dep_vec *deps, bool allow_tag)
{
	int rc = ST_APK_OK;
	size_t n = 0;
	while (b.n > 0) {
		st_apk_dep dep;
		if (!apk_pull_dep(db, &b, allow_tag, &dep)) {
			b.p = NULL, b.n = 0;
			rc = ST_APK_EDEPFORMAT;
			continue;
		}
		if (dep.broken)
			rc = ST_APK_EPKGVERSION;
		if (n == db->scratch_cap) {
			db->scratch_cap = db->scratch_cap ? 2 * db->scratch_cap : 64;
			db->scratch = st_xrealloc(db->scratch, db->scratch_cap * sizeof *db->scratch);
		}
		db->scratch[n++] = dep;
	}
	if (n == 0)
		return rc;
	if (deps->n + n > deps->cap) {
		size_t nc = deps->n + n;
		deps->v = apk_arena_grow(db, deps->v, deps->n, nc, sizeof *deps->v);
		deps->cap = nc;
	}
	memcpy(deps->v + deps->n, db->scratch, n * sizeof *db->scratch);
	deps->n += n;
	return rc;
}

bool st_apk_db_parse_dep(st_apk_db *db, const char *s, bool allow_tag, st_apk_dep *dep)
{
	apk_blob b = apk_blob_str(s);
	bool ok = apk_pull_dep(db, &b, allow_tag, dep);
	return ok && b.n == 0 && !dep->broken;
}

int st_apk_db_parse_deps(st_apk_db *db, const char *s, size_t len, st_apk_dep **deps, size_t *n)
{
	struct apk_dep_vec v = {0};
	int rc = apk_pull_deps(db, (apk_blob){s, len}, &v, false);
	*deps = v.v;
	*n = v.n;
	return rc;
}

int st_apk_parse_world_dep(const char *s)
{
	if (!*s)
		return ST_APK_EDEPFORMAT; /* spec/env.md 3.5: the empty entry is rejected */
	st_apk_db *db = st_apk_db_new("");
	st_apk_dep dep;
	bool ok = st_apk_db_parse_dep(db, s, true, &dep);
	st_apk_db_free(db);
	return ok ? ST_APK_OK : ST_APK_EDEPFORMAT;
}

void apk_deps_add(st_apk_db *db, struct apk_dep_vec *v, const st_apk_dep *d)
{
	for (size_t i = 0; i < v->n; i++) {
		if (v->v[i].name == d->name) {
			v->v[i] = *d;
			return;
		}
	}
	apk_dep_vec_push(db, v, d);
}

void apk_deps_del(struct apk_dep_vec *v, st_apk_name *name)
{
	for (size_t i = 0; i < v->n; i++) {
		if (v->v[i].name != name)
			continue;
		v->v[i] = v->v[v->n - 1];
		v->n--;
		return;
	}
}

static const uint8_t *pkg_hash(const st_apk_pkg *p, size_t *n)
{
	*n = p->id.len < 20 ? p->id.len : 20;
	return p->id.data;
}

static bool dep_match_checksum(const st_apk_dep *dep, const st_apk_pkg *pkg)
{
	struct apk_digest d;
	apk_blob b = apk_blob_str(dep->version);
	apk_pull_digest(&b, &d);
	size_t hn;
	const uint8_t *h = pkg_hash(pkg, &hn);
	return d.len == hn && !memcmp(d.data, h, hn);
}

bool apk_dep_is_provided(const st_apk_pkg *deppkg, const st_apk_dep *dep, const struct apk_provider *p)
{
	if (!p || !p->pkg)
		return apk_dep_conflict(dep);
	if (apk_dep_conflict(dep) && deppkg == p->pkg)
		return true;
	if (dep->op == ST_APK_DEPMASK_CHECKSUM)
		return dep_match_checksum(dep, p->pkg);
	return apk_version_match_blob(apk_blob_str(p->version), dep->op, apk_blob_str(dep->version));
}

bool apk_dep_is_materialized(const st_apk_dep *dep, const st_apk_pkg *pkg)
{
	if (!pkg || dep->name != pkg->name)
		return apk_dep_conflict(dep);
	if (dep->op == ST_APK_DEPMASK_CHECKSUM)
		return dep_match_checksum(dep, pkg);
	return apk_version_match_blob(apk_blob_str(pkg->version), dep->op, apk_blob_str(dep->version));
}

bool st_apk_dep_is_materialized(const st_apk_dep *dep, const st_apk_pkg *pkg)
{
	return apk_dep_is_materialized(dep, pkg);
}

int apk_dep_analyze(const st_apk_pkg *deppkg, const st_apk_dep *dep, const st_apk_pkg *pkg)
{
	if (!pkg)
		return APK_DEP_IRRELEVANT;
	if (dep->name == pkg->name)
		return apk_dep_is_materialized(dep, pkg) ? APK_DEP_SATISFIES : APK_DEP_CONFLICTS;
	for (size_t i = 0; i < pkg->provides.n; i++) {
		const st_apk_dep *p = &pkg->provides.v[i];
		if (p->name != dep->name)
			continue;
		struct apk_provider pr = {(st_apk_pkg *)pkg, p->version};
		return apk_dep_is_provided(deppkg, dep, &pr) ? APK_DEP_SATISFIES : APK_DEP_CONFLICTS;
	}
	return APK_DEP_IRRELEVANT;
}

void st_apk_dep_string(const st_apk_dep *d, st_buf *out)
{
	if (apk_dep_conflict(d))
		st_buf_putc(out, '!');
	st_buf_put(out, d->name->name, d->name->len);
	st_buf_puts(out, st_apk_version_op_string(d->op));
	st_buf_puts(out, d->version);
}

void st_apk_push_dep(const st_apk_db *db, const st_apk_dep *d, st_buf *out)
{
	if (apk_dep_conflict(d))
		st_buf_putc(out, '!');
	st_buf_put(out, d->name->name, d->name->len);
	if (d->repository_tag != 0 && db)
		st_buf_puts(out, db->repo_tags[d->repository_tag].tag);
	st_buf_puts(out, st_apk_version_op_string(d->op));
	st_buf_puts(out, d->version);
}

void st_apk_push_deps(const st_apk_db *db, const st_apk_dep *deps, size_t n, st_buf *out)
{
	for (size_t i = 0; i < n; i++) {
		if (i)
			st_buf_putc(out, ' ');
		st_apk_push_dep(db, &deps[i], out);
	}
}

static int strcase_cmp(const char *a, size_t na, const char *b, size_t nb)
{
	size_t n = na < nb ? na : nb;
	for (size_t i = 0; i < n; i++) {
		unsigned char ca = (unsigned char)a[i], cb = (unsigned char)b[i];
		if (ca >= 'A' && ca <= 'Z')
			ca = (unsigned char)(ca + 'a' - 'A');
		if (cb >= 'A' && cb <= 'Z')
			cb = (unsigned char)(cb + 'a' - 'A');
		if (ca != cb)
			return (int)ca - (int)cb;
	}
	return na < nb ? -1 : na > nb;
}

int apk_name_cmp_display(const st_apk_name *a, const st_apk_name *b)
{
	int r = strcase_cmp(a->name, a->len, b->name, b->len);
	if (r)
		return r;
	size_t n = a->len < b->len ? a->len : b->len;
	r = memcmp(a->name, b->name, n);
	if (r)
		return r;
	return a->len < b->len ? -1 : a->len > b->len;
}

/* sort.SliceStable by apk_name_cmp_display (stable insertion/merge). */
void apk_sort_deps_by_name(st_apk_dep *deps, size_t n)
{
	for (size_t i = 1; i < n; i++) {
		st_apk_dep t = deps[i];
		size_t j = i;
		while (j > 0 && apk_name_cmp_display(t.name, deps[j - 1].name) < 0) {
			deps[j] = deps[j - 1];
			j--;
		}
		deps[j] = t;
	}
}

char *st_apk_write_world(const st_apk_db *db, const st_apk_dep *deps, size_t n)
{
	st_apk_dep *sorted = st_xmalloc((n ? n : 1) * sizeof *sorted);
	if (n)
		memcpy(sorted, deps, n * sizeof *sorted);
	apk_sort_deps_by_name(sorted, n);
	st_buf sb = {0};
	int k = 0;
	for (size_t i = 0; i < n; i++) {
		if (sorted[i].layer != 0)
			continue;
		if (k++ > 0)
			st_buf_putc(&sb, '\n');
		st_apk_push_dep(db, &sorted[i], &sb);
	}
	st_buf_putc(&sb, '\n');
	free(sorted);
	return sb.p;
}
