/* apk_db.c - the parts of apk-tools v3.0.8 src/database.c and
 * src/package.c the solver needs: names in apk's murmur3 name hash order
 * (which fixes the order of reverse dependency lists), packages keyed by
 * identity, repositories and tags, the installed database and the
 * APKINDEX / installed text parser (apk_db_fdb_read with
 * apk_pkgtmpl_add_info); port of go/env/alpine/index.go. */
#include <stdio.h>
#include <stdlib.h>

#include "apk_internal.h"

/* ---- allocation ---- */

void *apk_arena_grow(st_apk_db *db, void *old, size_t oldn, size_t newn, size_t elem)
{
	void *p = st_arena_alloc(db->arena, newn * elem);
	if (oldn)
		memcpy(p, old, oldn * elem);
	return p;
}

const char *apk_db_strdup(st_apk_db *db, const char *s, size_t n)
{
	if (n == 0)
		return "";
	return st_arena_strndup(db->arena, s, n);
}

/* ---- murmur3_32 of src/blob.c ---- */

static uint32_t rotl32(uint32_t x, int r) { return (x << r) | (x >> (32 - r)); }

static uint32_t murmur3(const char *key, size_t len, uint32_t seed)
{
	const uint32_t c1 = 0xcc9e2d51, c2 = 0x1b873593;
	const unsigned char *d = (const unsigned char *)key;
	uint32_t h = seed;
	size_t nb = len / 4;
	for (size_t i = 0; i < nb; i++) {
		const unsigned char *b = d + 4 * i;
		uint32_t k = (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
		k *= c1;
		k = rotl32(k, 15);
		k *= c2;
		h ^= k;
		h = rotl32(h, 13) * 5 + 0xe6546b64;
	}
	const unsigned char *tail = d + 4 * nb;
	uint32_t k = 0;
	switch (len & 3) {
	case 3: k ^= (uint32_t)tail[2] << 16; /* fallthrough */
	case 2: k ^= (uint32_t)tail[1] << 8;  /* fallthrough */
	case 1:
		k ^= tail[0];
		k *= c1;
		k = rotl32(k, 15);
		k *= c2;
		h ^= k;
	}
	h ^= (uint32_t)len;
	h ^= h >> 16;
	h *= 0x85ebca6b;
	h ^= h >> 13;
	h *= 0xc2b2ae35;
	h ^= h >> 16;
	return h;
}

uint32_t st_apk_murmur3(const char *s, size_t n, uint32_t seed) { return murmur3(s, n, seed); }

/* ---- string map ---- */

static struct apk_strmap_ent *strmap_slot(const struct apk_strmap *m, const char *key, size_t len, uint32_t h)
{
	size_t mask = m->cap - 1;
	for (size_t i = h & mask;; i = (i + 1) & mask) {
		struct apk_strmap_ent *e = &m->v[i];
		if (!e->key || (e->hash == h && e->len == len && !memcmp(e->key, key, len)))
			return e;
	}
}

void *apk_strmap_get(const struct apk_strmap *m, const char *key, size_t len)
{
	if (!m->cap)
		return NULL;
	struct apk_strmap_ent *e = strmap_slot(m, key, len, murmur3(key, len, 5381));
	return e->key ? e->val : NULL;
}

static void strmap_grow(struct apk_strmap *m, size_t want)
{
	size_t cap = m->cap ? m->cap : 64;
	while (cap < want * 2)
		cap *= 2;
	if (cap == m->cap)
		return;
	struct apk_strmap old = *m;
	m->v = st_xcalloc(cap, sizeof *m->v);
	m->cap = cap;
	for (size_t i = 0; i < old.cap; i++)
		if (old.v[i].key)
			*strmap_slot(m, old.v[i].key, old.v[i].len, old.v[i].hash) = old.v[i];
	free(old.v);
}

/* Returns the entry for key; a new entry has val NULL and key unset until
 * the caller stores a stable key pointer. */
static struct apk_strmap_ent *strmap_put(struct apk_strmap *m, const char *key, size_t len, uint32_t h)
{
	if ((m->n + 1) * 2 > m->cap)
		strmap_grow(m, m->n + 1);
	struct apk_strmap_ent *e = strmap_slot(m, key, len, h);
	if (!e->key) {
		e->hash = h;
		e->len = len;
		m->n++;
	}
	return e;
}

/* ---- names ---- */

st_apk_name *apk_db_query_name(const st_apk_db *db, const char *s, size_t n)
{
	return apk_strmap_get(&db->name_index, s, n);
}

st_apk_name *st_apk_db_name(const st_apk_db *db, const char *s) { return apk_db_query_name(db, s, strlen(s)); }
const char *st_apk_name_str(const st_apk_name *n) { return n->name; }

st_apk_name *apk_db_get_name(st_apk_db *db, const char *s, size_t n)
{
	uint32_t h = murmur3(s, n, 5381);
	struct apk_strmap_ent *e = strmap_put(&db->name_index, s, n, h);
	if (e->key)
		return e->val;
	st_apk_name *nm = st_arena_alloc(db->arena, sizeof *nm);
	nm->name = st_arena_strndup(db->arena, s, n);
	nm->len = n;
	nm->db = db;
	nm->hash = h;
	nm->hash_bucket = h % APK_NAME_HASH_BUCKETS;
	nm->seq = (uint32_t)db->nnames;
	nm->ss.chosen.version = ""; /* apk_atom_null, never NULL */
	e->key = nm->name;
	e->val = nm;
	if (db->nnames == db->names_cap) {
		db->names_cap = db->names_cap ? 2 * db->names_cap : 1024;
		db->names = st_xrealloc(db->names, db->names_cap * sizeof *db->names);
	}
	db->names[db->nnames++] = nm;
	return nm;
}

/* Every name in apk's hash iteration order (20000 buckets, insertion at
 * the head of a bucket). malloc'd. */
static st_apk_name **names_hash_order(st_apk_db *db)
{
	int32_t *start = st_xcalloc(APK_NAME_HASH_BUCKETS + 1, sizeof *start);
	for (size_t i = 0; i < db->nnames; i++)
		start[db->names[i]->hash_bucket + 1]++;
	for (int b = 1; b <= APK_NAME_HASH_BUCKETS; b++)
		start[b] += start[b - 1];
	st_apk_name **out = st_xmalloc((db->nnames ? db->nnames : 1) * sizeof *out);
	for (size_t i = db->nnames; i-- > 0;) {
		st_apk_name *n = db->names[i];
		out[start[n->hash_bucket]++] = n;
	}
	free(start);
	return out;
}

/* ---- packages by identity ---- */

static uint64_t id_hash(const uint8_t *k)
{
	uint64_t h;
	memcpy(&h, k, 8);
	return h;
}

static st_apk_pkg **pkgmap_slot(const struct apk_pkgmap *m, const uint8_t *key)
{
	size_t mask = m->cap - 1;
	for (size_t i = (size_t)id_hash(key) & mask;; i = (i + 1) & mask) {
		st_apk_pkg **e = &m->v[i];
		if (!*e || !memcmp((*e)->id.data, key, 20))
			return e;
	}
}

static void pkgmap_reserve(struct apk_pkgmap *m, size_t want)
{
	size_t cap = m->cap ? m->cap : 256;
	while (cap < want * 2)
		cap *= 2;
	if (cap == m->cap)
		return;
	struct apk_pkgmap old = *m;
	m->v = st_xcalloc(cap, sizeof *m->v);
	m->cap = cap;
	for (size_t i = 0; i < old.cap; i++)
		if (old.v[i])
			*pkgmap_slot(m, old.v[i]->id.data) = old.v[i];
	free(old.v);
}

/* ---- database ---- */

st_apk_db *st_apk_db_new(const char *arch)
{
	st_apk_db *db = st_xcalloc(1, sizeof *db);
	db->arena = st_arena_new(1 << 20);
	db->repo_tags[0].tag = st_arena_strndup(db->arena, "", 0);
	db->ntags = 1;
	db->arch = st_arena_strndup(db->arena, arch ? arch : "", arch ? strlen(arch) : 0);
	db->active_layers = 1;
	db->permanent = true;
	return db;
}

void st_apk_db_free(st_apk_db *db)
{
	if (!db)
		return;
	free(db->names);
	free(db->name_index.v);
	free(db->packages.v);
	free(db->pkgs);
	free(db->scratch);
	free(db->by_pos);
	free(db->pos_bits);
	free(db->installed);
	free(db->dirs.v);
	free(db->files.v);
	free(db->dir_owners.v);
	for (int i = 0; i < db->nrepos; i++)
		free(db->repos[i].url);
	st_arena_free(db->arena);
	free(db);
}

/* apk_db_get_tag_id for a non-NULL tag (with or without "@"). */
int apk_db_get_tag_id(st_apk_db *db, apk_blob tag)
{
	int i = 1;
	if (tag.n > 0 && tag.p[0] == '@') {
		for (; i < db->ntags; i++)
			if (apk_blob_eq(apk_blob_str(db->repo_tags[i].tag), tag))
				return i;
	} else {
		for (; i < db->ntags; i++)
			if (apk_blob_eq(apk_blob_str(db->repo_tags[i].tag + 1), tag))
				return i;
	}
	if (i >= APK_MAX_REPO_TAGS)
		return -1;
	char *t;
	if (tag.n > 0 && tag.p[0] == '@') {
		t = st_arena_strndup(db->arena, tag.p, tag.n);
	} else {
		t = st_arena_alloc(db->arena, tag.n + 2);
		t[0] = '@';
		memcpy(t + 1, tag.p, tag.n);
	}
	db->repo_tags[i].tag = t;
	db->repo_tags[i].allowed_repos = 0;
	db->ntags++;
	return i;
}

const char *st_apk_db_tag_name(const st_apk_db *db, int tag)
{
	if (tag < 0 || tag >= db->ntags)
		return "";
	return db->repo_tags[tag].tag;
}

int st_apk_db_add_repo(st_apk_db *db, const char *url, const char *tag, bool remote)
{
	int tag_id = 0;
	if (tag && *tag)
		tag_id = apk_db_get_tag_id(db, apk_blob_str(tag));
	uint32_t bit = (uint32_t)1 << ((unsigned)tag_id & 31); /* Go: 1 << uint(-1) is 0 */
	if (tag_id < 0)
		bit = 0;
	for (int i = 0; i < db->nrepos; i++) {
		if (!strcmp(db->repos[i].url, url)) {
			db->repos[i].tag_mask |= bit;
			return i;
		}
	}
	if (db->nrepos >= 32)
		return -1;
	struct apk_repo *r = &db->repos[db->nrepos];
	r->url = st_xstrndup(url, strlen(url));
	r->tag_mask = bit;
	r->is_remote = remote;
	return db->nrepos++;
}

void apk_db_open_repository(st_apk_db *db, int i, bool network)
{
	struct apk_repo *repo = &db->repos[i];
	uint32_t mask = (uint32_t)1 << i;
	uint32_t available = network ? mask : 0;
	if (!repo->is_remote) {
		available = mask;
		db->local_repos |= mask;
	}
	db->available_repos |= available;
	int tag_id = 0;
	for (uint32_t m = repo->tag_mask; m != 0; m >>= 1, tag_id++)
		if (m & 1)
			db->repo_tags[tag_id].allowed_repos |= mask;
}

int st_apk_db_load_index(st_apk_db *db, int repo, const char *text, size_t len, char **err)
{
	if (err)
		*err = NULL;
	/* Presize for about one package per "\nP:". */
	size_t recs = 1;
	for (const char *p = text, *e = text + len; (p = memchr(p, '\n', (size_t)(e - p))) != NULL; p++)
		if (e - p > 2 && p[1] == 'P' && p[2] == ':')
			recs++;
	if (recs >= 64) {
		pkgmap_reserve(&db->packages, db->npkgs + recs);
		strmap_grow(&db->name_index, db->name_index.n + 3 * recs);
	}
	int r = apk_db_fdb_read(db, text, len, repo, 0);
	if (r != 0) {
		if (err)
			*err = st_xstrndup(st_apk_strerror(r), strlen(st_apk_strerror(r)));
		return -1;
	}
	apk_db_open_repository(db, repo, true);
	return 0;
}

void st_apk_lines_free(st_apk_lines *l)
{
	for (size_t i = 0; i < l->n; i++)
		free(l->v[i]);
	free(l->v);
	l->v = NULL;
	l->n = 0;
}

static void lines_add(st_apk_lines *l, const char *s)
{
	l->v = st_xrealloc(l->v, (l->n + 1) * sizeof *l->v);
	l->v[l->n++] = st_xstrndup(s, strlen(s));
}

/* indexReverseDeps: each name records the packages naming it in depends
 * (install_if); the rdepends lists are built from those on first use. */
static void index_reverse_deps(st_apk_db *db)
{
	free(db->by_pos);
	db->by_pos = names_hash_order(db);
	for (size_t i = 0; i < db->nnames; i++)
		db->by_pos[i]->hash_pos = (int32_t)i;
	free(db->pos_bits);
	db->pos_bits = st_xcalloc((db->nnames + 63) / 64 + 1, sizeof *db->pos_bits);
	size_t nn = db->nnames;
	uint32_t *dep_cnt = st_xcalloc(nn + 1, sizeof *dep_cnt);
	uint32_t *iif_cnt = st_xcalloc(nn + 1, sizeof *iif_cnt);
	for (size_t k = 0; k < db->npkgs; k++) {
		st_apk_pkg *p = db->pkgs[k];
		for (size_t i = 0; i < p->depends.n; i++) {
			st_apk_dep *d = &p->depends.v[i];
			if (!apk_dep_conflict(d))
				d->name->is_dependency = true;
			dep_cnt[d->name->seq + 1]++;
		}
		for (size_t i = 0; i < p->install_if.n; i++)
			iif_cnt[p->install_if.v[i].name->seq + 1]++;
	}
	for (size_t i = 1; i <= nn; i++) {
		dep_cnt[i] += dep_cnt[i - 1];
		iif_cnt[i] += iif_cnt[i - 1];
	}
	st_apk_pkg **dep_block = st_arena_alloc(db->arena, (dep_cnt[nn] + 1) * sizeof *dep_block);
	st_apk_pkg **iif_block = st_arena_alloc(db->arena, (iif_cnt[nn] + 1) * sizeof *iif_block);
	for (size_t i = 0; i < nn; i++) {
		db->names[i]->rev_dep = dep_block + dep_cnt[i];
		db->names[i]->nrev_dep = 0;
		db->names[i]->rev_iif = iif_block + iif_cnt[i];
		db->names[i]->nrev_iif = 0;
	}
	for (size_t k = 0; k < db->npkgs; k++) {
		st_apk_pkg *p = db->pkgs[k];
		for (size_t i = 0; i < p->depends.n; i++) {
			st_apk_name *n = p->depends.v[i].name;
			n->rev_dep[n->nrev_dep++] = p;
		}
		for (size_t i = 0; i < p->install_if.n; i++) {
			st_apk_name *n = p->install_if.v[i].name;
			n->rev_iif[n->nrev_iif++] = p;
		}
	}
	free(dep_cnt);
	free(iif_cnt);
}

/* The list apk_db_name_rdepends gives a name whose depending packages are
 * pkgs: their names and provided names, once each, in name hash order. */
static struct apk_name_vec reverse_names(st_apk_db *db, st_apk_pkg **pkgs, uint32_t npkgs)
{
	struct apk_name_vec out = {0};
	if (npkgs == 0 || !db->pos_bits)
		return out;
	uint64_t *bits = db->pos_bits;
	size_t lo = SIZE_MAX, hi = 0;
	uint32_t n = 0;
	bool any = false;
#define SETBIT(nm)                                                      \
	do {                                                            \
		size_t w_ = (size_t)((nm)->hash_pos >> 6);              \
		uint64_t b_ = (uint64_t)1 << ((nm)->hash_pos & 63);     \
		if (!(bits[w_] & b_)) {                                 \
			bits[w_] |= b_;                                 \
			n++;                                            \
			if (w_ < lo)                                    \
				lo = w_;                                \
			if (w_ > hi)                                    \
				hi = w_;                                \
			any = true;                                     \
		}                                                       \
	} while (0)
	for (uint32_t k = 0; k < npkgs; k++) {
		st_apk_pkg *p = pkgs[k];
		SETBIT(p->name);
		for (size_t i = 0; i < p->provides.n; i++)
			SETBIT(p->provides.v[i].name);
	}
#undef SETBIT
	if (!any)
		return out;
	out.v = st_arena_alloc(db->arena, n * sizeof *out.v);
	out.cap = n;
	for (size_t w = lo; w <= hi; w++) {
		for (uint64_t x = bits[w]; x != 0; x &= x - 1)
			out.v[out.n++] = db->by_pos[(w << 6) + (size_t)__builtin_ctzll(x)];
		bits[w] = 0;
	}
	return out;
}

struct apk_name_vec *apk_name_rdepends(st_apk_name *n)
{
	if (!n->rdeps_done) {
		n->rdeps_done = true;
		n->rdeps = reverse_names(n->db, n->rev_dep, n->nrev_dep);
	}
	return &n->rdeps;
}

struct apk_name_vec *apk_name_rinstall_if(st_apk_name *n)
{
	if (!n->riifs_done) {
		n->riifs_done = true;
		n->riifs = reverse_names(n->db, n->rev_iif, n->nrev_iif);
	}
	return &n->riifs;
}

static void add_name_to_array(st_apk_db *db, st_apk_name *name, struct apk_name_vec *a)
{
	for (uint32_t i = 0; i < a->n; i++)
		if (a->v[i] == name)
			return;
	if (a->n == a->cap) {
		uint32_t nc = a->cap ? 2 * a->cap : 4;
		a->v = apk_arena_grow(db, a->v, a->n, nc, sizeof *a->v);
		a->cap = nc;
	}
	a->v[a->n++] = name;
}

/* apk_db_pkg_rdepends (packages added after open). */
static void pkg_rdepends(st_apk_db *db, st_apk_pkg *pkg)
{
	for (size_t i = 0; i < pkg->depends.n; i++) {
		st_apk_name *rname = pkg->depends.v[i].name;
		if (!apk_dep_conflict(&pkg->depends.v[i]))
			rname->is_dependency = true;
		struct apk_name_vec *v = apk_name_rdepends(rname);
		add_name_to_array(db, pkg->name, v);
		for (size_t j = 0; j < pkg->provides.n; j++)
			add_name_to_array(db, pkg->provides.v[j].name, v);
	}
	for (size_t i = 0; i < pkg->install_if.n; i++) {
		st_apk_name *rname = pkg->install_if.v[i].name;
		struct apk_name_vec *v = apk_name_rinstall_if(rname);
		add_name_to_array(db, pkg->name, v);
		for (size_t j = 0; j < pkg->provides.n; j++)
			add_name_to_array(db, pkg->provides.v[j].name, v);
	}
}

st_apk_lines st_apk_db_finish_open(st_apk_db *db)
{
	index_reverse_deps(db);
	db->open_complete = true;
	st_apk_lines w = {0};
	const char *what = db->compat_notinstallable ? "are not installable" : "might not function properly";
	char buf[128];
	if (db->compat_newfeatures) {
		snprintf(buf, sizeof buf, "This apk-tools is OLD! Some packages %s.", what);
		lines_add(&w, buf);
	}
	if (db->compat_depversions) {
		snprintf(buf, sizeof buf, "The indexes contain broken packages which %s.", what);
		lines_add(&w, buf);
	}
	return w;
}

bool apk_db_arch_compatible(const st_apk_db *db, const char *arch)
{
	if (!*arch)
		return true;
	if (!strcmp(db->arch, arch))
		return true;
	return !strcmp(arch, "noarch");
}

void apk_pkg_tmpl_reset(st_apk_pkg *p, int layer)
{
	memset(p, 0, sizeof *p);
	p->version = p->arch = p->license = p->origin = p->maintainer = p->url = p->description = p->commit = "";
	p->id_text = "";
	p->layer = layer;
}

/* apk_pkgtmpl_add_info: 0 handled, 1 installed-db field, 2 ignored, -1
 * format error. value is NUL-terminated at v + n. */
static int add_info(st_apk_db *db, struct apk_tmpl *t, char field, const char *v, size_t n)
{
	st_apk_pkg *pkg = &t->pkg;
	apk_blob b = {v, n};
	switch (field) {
	case 'P':
		pkg->name = apk_db_get_name(db, v, n);
		t->has_name = true;
		break;
	case 'V':
		pkg->version = v;
		t->has_version = true;
		break;
	case 'T': pkg->description = v; break;
	case 'U': pkg->url = v; break;
	case 'L': pkg->license = v; break;
	case 'A': pkg->arch = v; break;
	case 'D':
		if (apk_pull_deps(db, b, &pkg->depends, false) != 0) {
			db->compat_depversions = true;
			db->compat_notinstallable = true;
			pkg->uninstallable = true;
			return 2;
		}
		break;
	case 'C': {
		bool ok = apk_pull_digest(&b, &pkg->id);
		pkg->id_text = v;
		if (!ok)
			return -1;
		break;
	}
	case 'S': pkg->size = apk_blob_pull_uint(&b, 10); break;
	case 'I': pkg->installed_size = apk_blob_pull_uint(&b, 10); break;
	case 'p':
		if (apk_pull_deps(db, b, &pkg->provides, false) != 0) {
			db->compat_depversions = true;
			return 2;
		}
		break;
	case 'i':
		if (apk_pull_deps(db, b, &pkg->install_if, false) != 0) {
			pkg->install_if.n = 0;
			db->compat_depversions = true;
			return 2;
		}
		break;
	case 'o': pkg->origin = v; break;
	case 'm': pkg->maintainer = v; break;
	case 't': pkg->build_time = apk_blob_pull_uint(&b, 10); break;
	case 'c': pkg->commit = v; break;
	case 'k': pkg->provider_priority = apk_blob_pull_uint(&b, 10) & 0xffff; break;
	case 'F': case 'M': case 'R': case 'Z': case 'r': case 'q': case 'a': case 's': case 'f': case 'g':
		return 1;
	default:
		if (!(field >= 'a' && field <= 'z')) {
			db->compat_notinstallable = true;
			pkg->uninstallable = true;
		}
		db->compat_newfeatures = true;
		return 2;
	}
	return 0;
}

static void add_provider(st_apk_db *db, st_apk_name *n, st_apk_pkg *pkg, const char *version)
{
	struct apk_prov_vec *v = &n->providers;
	if (v->n == v->cap) {
		uint32_t nc = v->cap ? 2 * v->cap : 1;
		v->v = apk_arena_grow(db, v->v, v->n, nc, sizeof *v->v);
		v->cap = nc;
	}
	v->v[v->n++] = (struct apk_provider){pkg, version};
}

st_apk_pkg *apk_db_pkg_add(st_apk_db *db, struct apk_tmpl *t)
{
	st_apk_pkg *pkg = &t->pkg;
	if (!t->has_name || !t->has_version || pkg->id.len < 20)
		return NULL;
	if (!apk_db_arch_compatible(db, pkg->arch))
		pkg->uninstallable = true;
	if ((db->packages.n + 1) * 2 > db->packages.cap)
		pkgmap_reserve(&db->packages, db->packages.n + 1);
	st_apk_pkg **slot = pkgmap_slot(&db->packages, pkg->id.data);
	st_apk_pkg *idb = *slot;
	uint32_t old_repos = 0;
	if (!idb) {
		idb = st_arena_alloc(db->arena, sizeof *idb);
		*idb = *pkg;
		if (idb->id.alg == ST_APK_DIGEST_SHA1 && pkg->ipkg && pkg->ipkg->sha256_160)
			idb->id.alg = ST_APK_DIGEST_SHA256_160;
		idb->ipkg = NULL;
		*slot = idb;
		db->packages.n++;
		if (db->npkgs == db->pkgs_cap) {
			db->pkgs_cap = db->pkgs_cap ? 2 * db->pkgs_cap : 1024;
			db->pkgs = st_xrealloc(db->pkgs, db->pkgs_cap * sizeof *db->pkgs);
		}
		db->pkgs[db->npkgs++] = idb;
		add_provider(db, idb->name, idb, idb->version);
		for (size_t i = 0; i < idb->provides.n; i++)
			add_provider(db, idb->provides.v[i].name, idb, idb->provides.v[i].version);
		if (db->open_complete)
			pkg_rdepends(db, idb);
	} else {
		old_repos = idb->repos;
		idb->repos |= pkg->repos;
		if (idb->filename_ndx == 0)
			idb->filename_ndx = pkg->filename_ndx;
		if (old_repos == 0 && idb->size != pkg->size)
			idb->size = pkg->size;
	}
	if (idb->repos != 0 && old_repos == 0) {
		pkg->name->has_repository_providers = true;
		for (size_t i = 0; i < idb->provides.n; i++)
			idb->provides.v[i].name->has_repository_providers = true;
	}
	if (!idb->ipkg && pkg->ipkg) {
		idb->ipkg = pkg->ipkg;
		idb->ipkg->pkg = idb;
		pkg->ipkg = NULL;
	}
	return idb;
}

static struct apk_ipkg *ipkg_create(st_apk_db *db, st_apk_pkg *pkg)
{
	if (pkg->ipkg)
		return pkg->ipkg;
	struct apk_ipkg *ipkg = st_arena_alloc(db->arena, sizeof *ipkg);
	ipkg->pkg = pkg;
	pkg->ipkg = ipkg;
	if (db->ninstalled == db->installed_cap) {
		db->installed_cap = db->installed_cap ? 2 * db->installed_cap : 64;
		db->installed = st_xrealloc(db->installed, db->installed_cap * sizeof *db->installed);
	}
	db->installed[db->ninstalled++] = ipkg;
	db->installed_pkgs++;
	db->installed_bytes += pkg->installed_size;
	return ipkg;
}

/* Sets key in m to val unless present (keys copied into the arena). */
static void strmap_set_once(st_apk_db *db, struct apk_strmap *m, const char *key, size_t len, void *val)
{
	struct apk_strmap_ent *e = strmap_put(m, key, len, murmur3(key, len, 5381));
	if (e->key) {
		if (!e->val)
			e->val = val;
		return;
	}
	e->key = st_arena_strndup(db->arena, key, len);
	e->val = val;
}

static void dir_get(st_apk_db *db, const char *name, size_t n)
{
	while (n > 0 && name[n - 1] == '/')
		n--;
	for (;;) {
		struct apk_strmap_ent *e = strmap_put(&db->dirs, name, n, murmur3(name, n, 5381));
		if (e->key)
			return;
		e->key = st_arena_strndup(db->arena, name, n);
		e->val = db;
		if (n == 0)
			return;
		const char *slash = NULL;
		for (size_t i = n; i-- > 0;)
			if (name[i] == '/') {
				slash = name + i;
				break;
			}
		n = slash ? (size_t)(slash - name) : 0;
	}
}

static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r'; }

/* apk_db_fdb_read for one text (repo >= 0 a repository index,
 * APK_REPO_DB_INSTALLED, APK_REPO_CACHE_INSTALLED). The text is copied
 * into the arena with every '\n' replaced by NUL, so field values and
 * record lines are NUL-terminated in place. */
int apk_db_fdb_read(st_apk_db *db, const char *src, size_t len, int repo, int layer)
{
	char *text = st_arena_alloc(db->arena, len + 1);
	if (len)
		memcpy(text, src, len);
	text[len] = '\0';
	struct apk_tmpl t;
	apk_pkg_tmpl_reset(&t.pkg, layer);
	t.has_name = t.has_version = false;
	struct apk_ipkg *ipkg = NULL;
	const char *rec = NULL;  /* first line of the record so far */
	uint32_t nrec = 0;
	bool owned = false;      /* record gathered in own_buf */
	st_buf own = {0};
	uint32_t nown = 0;
	const char *dir = "";
	size_t dirn = 0;
	bool have_dir = false, have_file = false;
	int rc = 0;
	for (size_t pos = 0; pos <= len;) {
		char *l = text + pos;
		char *nl = memchr(l, '\n', len - pos);
		size_t ll;
		if (!nl) {
			ll = len - pos;
			pos = len + 1;
		} else {
			ll = (size_t)(nl - l);
			*nl = '\0';
			pos += ll + 1;
		}
		if (ll < 2) {
			if (!t.has_name) {
				if (!owned && nrec > 0) {
					/* Lines before the blank one stay part of the record. */
					const char *p = rec;
					for (uint32_t i = 0; i < nrec; i++) {
						size_t k = strlen(p);
						st_buf_put(&own, p, k + 1);
						p += k + 1;
					}
					nown = nrec;
					owned = true;
				}
				if (!owned)
					nrec = 0;
				continue;
			}
			if (repo >= 0)
				t.pkg.repos |= (uint32_t)1 << repo;
			else if (repo == APK_REPO_CACHE_INSTALLED)
				t.pkg.cached_non_repository = true;
			else if (repo == APK_REPO_DB_INSTALLED && !ipkg)
				ipkg = ipkg_create(db, &t.pkg);
			if (owned) {
				char *r = st_arena_alloc(db->arena, own.n ? own.n : 1);
				if (own.n)
					memcpy(r, own.p, own.n);
				t.pkg.record = r;
				t.pkg.nrecord = nown;
			} else {
				t.pkg.record = nrec ? rec : NULL;
				t.pkg.nrecord = nrec;
			}
			if (!apk_db_pkg_add(db, &t)) {
				rc = ST_APK_EV2DB;
				goto out;
			}
			apk_pkg_tmpl_reset(&t.pkg, layer);
			t.has_name = t.has_version = false;
			nrec = 0;
			owned = false;
			st_buf_reset(&own);
			nown = 0;
			ipkg = NULL;
			have_dir = have_file = false;
			continue;
		}
		if (owned) {
			st_buf_put(&own, l, ll + 1);
			nown++;
		} else {
			if (nrec == 0)
				rec = l;
			nrec++;
		}
		char field = l[0];
		if (l[1] != ':') {
			rc = ST_APK_EV2DB;
			goto out;
		}
		const char *v = l + 2;
		size_t vn = ll - 2;
		int r = add_info(db, &t, field, v, vn);
		if (r == 0)
			continue;
		if (r == 1 && repo == APK_REPO_DB_INSTALLED && !ipkg)
			ipkg = ipkg_create(db, &t.pkg);
		if (repo != APK_REPO_DB_INSTALLED || !ipkg)
			continue;
		apk_blob bv = {v, vn};
		switch (field) {
		case 'g': {
			size_t i = 0;
			while (i < vn) {
				while (i < vn && is_space(v[i]))
					i++;
				size_t s = i;
				while (i < vn && !is_space(v[i]))
					i++;
				if (i > s) {
					t.pkg.tags = apk_arena_grow(db, t.pkg.tags, t.pkg.ntags, t.pkg.ntags + 1, sizeof *t.pkg.tags);
					t.pkg.tags[t.pkg.ntags++] = st_arena_strndup(db->arena, v + s, i - s);
				}
			}
			break;
		}
		case 'F':
			if (!t.has_name) {
				rc = ST_APK_EV2DB;
				goto out;
			}
			dirn = vn;
			while (dirn > 0 && v[dirn - 1] == '/')
				dirn--;
			dir = v;
			have_dir = true;
			have_file = false;
			dir_get(db, dir, dirn);
			strmap_set_once(db, &db->dir_owners, dir, dirn, ipkg);
			break;
		case 'a':
		case 'M':
			if ((field == 'a' && !have_file) || !have_dir) {
				rc = ST_APK_EV2DB;
				goto out;
			}
			break;
		case 'R': {
			if (!have_dir) {
				rc = ST_APK_EV2DB;
				goto out;
			}
			st_buf path = {0};
			if (dirn) {
				st_buf_put(&path, dir, dirn);
				st_buf_putc(&path, '/');
			}
			st_buf_put(&path, v, vn);
			strmap_set_once(db, &db->files, path.p ? path.p : "", path.n, ipkg);
			st_buf_free(&path);
			have_file = true;
			break;
		}
		case 'Z':
			if (!have_file) {
				rc = ST_APK_EV2DB;
				goto out;
			}
			break;
		case 'r':
			apk_pull_deps(db, bv, &ipkg->replaces, false);
			break;
		case 'q':
			ipkg->replaces_priority = apk_blob_pull_uint(&bv, 10);
			break;
		case 's':
			ipkg->repository_tag = apk_db_get_tag_id(db, bv);
			break;
		case 'f':
			for (size_t i = 0; i < vn; i++) {
				switch (v[i]) {
				case 'f': ipkg->broken_files = true; break;
				case 's': ipkg->broken_script = true; break;
				case 'x': ipkg->broken_xattr = true; break;
				case 'S': ipkg->sha256_160 = true; break;
				default: rc = ST_APK_ETOOOLD; goto out;
				}
			}
			break;
		default:
			rc = ST_APK_ETOOOLD;
			goto out;
		}
	}
out:
	st_buf_free(&own);
	return rc;
}

/* ---- records ---- */

st_apk_pkg *st_apk_parse_record(const char *const *lines, size_t n)
{
	st_apk_db *db = st_apk_db_new("");
	st_buf text = {0};
	for (size_t i = 0; i < n; i++) {
		st_buf_puts(&text, lines[i]);
		st_buf_putc(&text, '\n');
	}
	if (n == 0)
		st_buf_putc(&text, '\n');
	st_buf_putc(&text, '\n');
	int r = apk_db_fdb_read(db, text.p, text.n, 0, 0);
	st_buf_free(&text);
	if (r != 0 || db->npkgs != 1) {
		st_apk_db_free(db);
		return NULL;
	}
	return db->pkgs[0];
}

void st_apk_record_free(st_apk_pkg *p)
{
	if (p)
		st_apk_db_free(p->name->db);
}

size_t st_apk_pkg_record_count(const st_apk_pkg *p) { return p->nrecord; }

const char *st_apk_pkg_record_next(const st_apk_pkg *p, const char *prev)
{
	if (!p->nrecord)
		return NULL;
	if (!prev)
		return p->record;
	/* Find the index of prev to stop after the last line. */
	const char *q = p->record;
	for (uint32_t i = 0; i < p->nrecord; i++) {
		if (q == prev)
			return i + 1 < p->nrecord ? q + strlen(q) + 1 : NULL;
		q += strlen(q) + 1;
	}
	return NULL;
}

void st_apk_index_header(const st_apk_pkg *p, st_buf *sb)
{
	st_buf_puts(sb, "C:");
	apk_push_hash(p->id.data, p->id.len < 20 ? p->id.len : 20, sb);
	st_buf_printf(sb, "\nP:%s\nV:%s", p->name->name, p->version);
	if (*p->arch)
		st_buf_printf(sb, "\nA:%s", p->arch);
	st_buf_printf(sb, "\nS:%llu\nI:%llu", (unsigned long long)p->size, (unsigned long long)p->installed_size);
	st_buf_printf(sb, "\nT:%s\nU:%s\nL:%s", p->description, p->url, p->license);
	if (*p->origin)
		st_buf_printf(sb, "\no:%s", p->origin);
	if (*p->maintainer)
		st_buf_printf(sb, "\nm:%s", p->maintainer);
	if (p->build_time)
		st_buf_printf(sb, "\nt:%llu", (unsigned long long)p->build_time);
	if (*p->commit)
		st_buf_printf(sb, "\nc:%s", p->commit);
	if (p->provider_priority)
		st_buf_printf(sb, "\nk:%llu", (unsigned long long)p->provider_priority);
	st_buf_putc(sb, '\n');
	static const char *const fields[] = {"D:", "p:", "i:"};
	const struct apk_dep_vec *vs[] = {&p->depends, &p->provides, &p->install_if};
	for (int k = 0; k < 3; k++) {
		if (!vs[k]->n)
			continue;
		st_buf_puts(sb, fields[k]);
		st_apk_push_deps(NULL, vs[k]->v, vs[k]->n, sb);
		st_buf_putc(sb, '\n');
	}
	if (p->ntags) {
		st_buf_puts(sb, "g:");
		for (size_t i = 0; i < p->ntags; i++) {
			if (i)
				st_buf_putc(sb, ' ');
			st_buf_puts(sb, p->tags[i]);
		}
		st_buf_putc(sb, '\n');
	}
}

/* ---- accessors ---- */

const st_apk_name *st_apk_pkg_name(const st_apk_pkg *p) { return p->name; }
const char *st_apk_pkg_name_str(const st_apk_pkg *p) { return p->name->name; }
const char *st_apk_pkg_version(const st_apk_pkg *p) { return p->version; }
const char *st_apk_pkg_arch(const st_apk_pkg *p) { return p->arch; }
const char *st_apk_pkg_origin(const st_apk_pkg *p) { return p->origin; }
const char *st_apk_pkg_description(const st_apk_pkg *p) { return p->description; }
const char *st_apk_pkg_url(const st_apk_pkg *p) { return p->url; }
const char *st_apk_pkg_license(const st_apk_pkg *p) { return p->license; }
const char *st_apk_pkg_maintainer(const st_apk_pkg *p) { return p->maintainer; }
const char *st_apk_pkg_commit(const st_apk_pkg *p) { return p->commit; }
const uint8_t *st_apk_pkg_identity(const st_apk_pkg *p, size_t *len, int *alg)
{
	if (len)
		*len = p->id.len;
	if (alg)
		*alg = p->id.alg;
	return p->id.data;
}
const char *st_apk_pkg_identity_text(const st_apk_pkg *p) { return p->id_text; }
uint64_t st_apk_pkg_installed_size(const st_apk_pkg *p) { return p->installed_size; }
uint64_t st_apk_pkg_size(const st_apk_pkg *p) { return p->size; }
uint64_t st_apk_pkg_build_time(const st_apk_pkg *p) { return p->build_time; }
uint64_t st_apk_pkg_provider_priority(const st_apk_pkg *p) { return p->provider_priority; }
uint32_t st_apk_pkg_repos(const st_apk_pkg *p) { return p->repos; }
const st_apk_dep *st_apk_pkg_depends(const st_apk_pkg *p, size_t *n)
{
	*n = p->depends.n;
	return p->depends.v;
}
const st_apk_dep *st_apk_pkg_provides(const st_apk_pkg *p, size_t *n)
{
	*n = p->provides.n;
	return p->provides.v;
}
const st_apk_dep *st_apk_pkg_install_if(const st_apk_pkg *p, size_t *n)
{
	*n = p->install_if.n;
	return p->install_if.v;
}
