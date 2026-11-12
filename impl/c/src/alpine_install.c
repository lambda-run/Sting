/* alpine_install.c - installing a changeset into a root (spec/env.md
 * sections 3.6-3.8): apk-tools v3.0.8's file ownership, replaces and
 * protected paths, scripts and triggers in the build sandbox, the
 * genrootfs fixups, apk's installed database and Sting's files, the
 * scripts layer, the tree and the env object. */
#include "alpine_internal.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#ifndef __APPLE__
#include <sys/sysmacros.h>
#endif
#include <sys/xattr.h>
#include <unistd.h>

#include "sting/build.h"

enum { REPLACES_NO, REPLACES_YES, REPLACES_CONFLICT };

#define SCRIPT_TIMEOUT_NS (300LL * 1000000000LL)

typedef struct {
	bool has;
	uint8_t sum[32];
	int64_t size;
} script_obj;

typedef struct inst_pkg inst_pkg;

typedef struct {
	const char *name;
	int uid, gid;
	uint32_t mode;
	bool audited;
	const char *sha1;
} db_file;

typedef struct {
	const char *name;
	int uid, gid;
	uint32_t mode;
	bool acl;
	db_file **files;
	size_t n_files, cap_files;
	inst_pkg *pkg;
} diri;

struct inst_pkg {
	st_apk_pkg *pkg;
	st_manifest *man;
	const char *id, *tag, *label, *name, *origin;
	st_apk_dep *replaces;
	size_t n_replaces;
	int repl_prio;
	char **triggers;
	size_t n_triggers;
	script_obj scripts[7];
	bool any_script;
	diri **diris;
	size_t n_diris, cap_diris;
	alp_map dir_index;
	bool broken, unpacked;
	alp_map entries; /* path -> st_entry* */
	const char **won;
	size_t n_won, cap_won;
};

typedef struct {
	db_file *f;
	inst_pkg *p;
} file_ref;

typedef struct {
	st_store *st;
	st_tier tier;
	st_apk_db *db;
	const char *arch;
	inst_pkg **pkgs;
	size_t n_pkgs;
	st_tree *uni;
	alp_map files;    /* path -> file_ref* */
	alp_map dir_own;  /* name -> diri* */
	alp_map dir_seen; /* name -> (void*)1 */
	const char **created;
	size_t n_created, cap_created;
	FILE *warn;
	st_arena *arena;

	bool id_valid;
	alp_map users, groups; /* name -> (intptr_t)id + 1 */
	st_buf idnames;        /* not used for lookups; keeps keys alive */
	char **idkeys;
	size_t n_idkeys;

	st_build *build;
	char *upper, *work;
	char **farms;
	size_t n_farms;
	inst_pkg **pending;
	size_t n_pending, cap_pending;
	int log;
	char *log_path;
	int n_scripts, n_trig, n_failed;
	char **tmp_dirs;
	size_t n_tmp;
} installer;

/* ---- small helpers ---- */

#define PUSH(arr, n, cap, v)                                                                             \
	do {                                                                                             \
		if ((n) == (cap)) {                                                                      \
			(cap) = (cap) ? (cap) * 2 : 8;                                                   \
			(arr) = st_xrealloc((arr), (cap) * sizeof *(arr));                               \
		}                                                                                        \
		(arr)[(n)++] = (v);                                                                      \
	} while (0)

static char *astr(installer *in, const char *s, size_t n)
{
	return st_arena_strndup(in->arena, s, n);
}

static const char *parent_dir(installer *in, const char *p)
{
	const char *s = strrchr(p, '/');
	if (!s)
		return "";
	return astr(in, p, (size_t)(s - p));
}

static void push_tmp(installer *in, const char *d)
{
	in->tmp_dirs = st_xrealloc(in->tmp_dirs, (in->n_tmp + 1) * sizeof *in->tmp_dirs);
	in->tmp_dirs[in->n_tmp++] = st_xstrndup(d, strlen(d));
}

static int read_fd_all(int fd, st_buf *b)
{
	st_buf_put(b, "", 0);
	for (;;) {
		st_buf_grow(b, 65536);
		ssize_t r = read(fd, b->p + b->n, b->cap - b->n - 1);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (r == 0)
			return 0;
		b->n += (size_t)r;
		b->p[b->n] = 0;
	}
}

static int read_path(const char *path, st_buf *b)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	int r = read_fd_all(fd, b);
	int e = errno;
	close(fd);
	errno = e;
	return r;
}

/* removeAll of a tree whose directories may lack write permission. */
static void remove_all_at(int dfd, const char *name)
{
	struct stat sb;
	if (fstatat(dfd, name, &sb, AT_SYMLINK_NOFOLLOW) < 0)
		return;
	if (S_ISDIR(sb.st_mode)) {
		if (fchmodat(dfd, name, 0700, 0) < 0) {
			/* removal below reports nothing either */
		}
		int fd = openat(dfd, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
		if (fd >= 0) {
			DIR *d = fdopendir(fd);
			if (d) {
				struct dirent *de;
				while ((de = readdir(d)))
					if (strcmp(de->d_name, ".") && strcmp(de->d_name, ".."))
						remove_all_at(dirfd(d), de->d_name);
				closedir(d);
			} else {
				close(fd);
			}
		}
		unlinkat(dfd, name, AT_REMOVEDIR);
	} else {
		unlinkat(dfd, name, 0);
	}
}

static void remove_all(const char *p)
{
	remove_all_at(AT_FDCWD, p);
}

/* strconv.Atoi. */
static bool atoi_go(const char *s, size_t n, int *out)
{
	size_t i = 0;
	bool neg = false;
	if (n > 0 && (s[0] == '+' || s[0] == '-')) {
		neg = s[0] == '-';
		i = 1;
	}
	if (i == n)
		return false;
	long long v = 0;
	for (; i < n; i++) {
		if (s[i] < '0' || s[i] > '9')
			return false;
		v = v * 10 + (s[i] - '0');
		if (v > (1LL << 62))
			return false;
	}
	*out = (int)(neg ? -v : v);
	return true;
}

/* ---- murmur3 hash order of db->installed.dirs (dbfiles.go) ---- */

static uint32_t rotl32(uint32_t x, int r)
{
	return (x << r) | (x >> (32 - r));
}

static uint32_t murmur3(const char *key, size_t len, uint32_t seed)
{
	const uint32_t c1 = 0xcc9e2d51, c2 = 0x1b873593;
	const uint8_t *b = (const uint8_t *)key;
	uint32_t h = seed;
	size_t n = len / 4;
	for (size_t i = 0; i < n; i++) {
		const uint8_t *q = b + 4 * i;
		uint32_t k = (uint32_t)q[0] | (uint32_t)q[1] << 8 | (uint32_t)q[2] << 16 | (uint32_t)q[3] << 24;
		k *= c1;
		k = rotl32(k, 15);
		k *= c2;
		h ^= k;
		h = rotl32(h, 13) * 5 + 0xe6546b64;
	}
	const uint8_t *tail = b + 4 * n;
	uint32_t k = 0;
	switch (len & 3) {
	case 3:
		k ^= (uint32_t)tail[2] << 16;
		/* fallthrough */
	case 2:
		k ^= (uint32_t)tail[1] << 8;
		/* fallthrough */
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

typedef struct {
	uint32_t bucket;
	size_t seq;
	const char *name;
} hashed_dir;

static int cmp_hashed(const void *a, const void *b)
{
	const hashed_dir *x = a, *y = b;
	if (x->bucket != y->bucket)
		return x->bucket < y->bucket ? -1 : 1;
	/* head insertion: newest first within a bucket */
	return x->seq > y->seq ? -1 : x->seq < y->seq ? 1 : 0;
}

void alp_dir_hash_order(char *const *created, size_t n, const char ***out)
{
	hashed_dir *h = st_xmalloc((n ? n : 1) * sizeof *h);
	for (size_t i = 0; i < n; i++)
		h[i] = (hashed_dir){murmur3(created[i], strlen(created[i]), 5381) % 20000, i, created[i]};
	qsort(h, n, sizeof *h, cmp_hashed);
	const char **o = st_xmalloc((n ? n : 1) * sizeof *o);
	for (size_t i = 0; i < n; i++)
		o[i] = h[i].name;
	free(h);
	*out = o;
}

/* ---- fnmatch with FNM_PATHNAME (musl semantics) ---- */

static bool match_bracket(const char *pat, char c, const char **rest)
{
	size_t i = 1, n = strlen(pat);
	bool neg = false, match = false, first = true;
	if (i < n && (pat[i] == '!' || pat[i] == '^')) {
		neg = true;
		i++;
	}
	while (i < n) {
		if (pat[i] == ']' && !first) {
			*rest = pat + i + 1;
			return match != neg;
		}
		first = false;
		if (pat[i] == '/') {
			*rest = NULL;
			return false;
		}
		unsigned char lo = (unsigned char)pat[i];
		if (lo == '\\' && i + 1 < n) {
			i++;
			lo = (unsigned char)pat[i];
		}
		i++;
		unsigned char hi = lo;
		if (i + 1 < n && pat[i] == '-' && pat[i + 1] != ']') {
			hi = (unsigned char)pat[i + 1];
			if (hi == '\\' && i + 2 < n) {
				i++;
				hi = (unsigned char)pat[i + 1];
			}
			i += 2;
		}
		if (lo <= (unsigned char)c && (unsigned char)c <= hi)
			match = true;
	}
	*rest = NULL;
	return false;
}

bool alp_fnmatch(const char *pat, const char *s)
{
	while (*pat) {
		switch (*pat) {
		case '*':
			while (*pat == '*')
				pat++;
			if (!*pat)
				return strchr(s, '/') == NULL;
			for (size_t i = 0;; i++) {
				if (alp_fnmatch(pat, s + i))
					return true;
				if (!s[i] || s[i] == '/')
					return false;
			}
		case '?':
			if (!*s || *s == '/')
				return false;
			pat++;
			s++;
			break;
		case '[': {
			if (!*s || *s == '/')
				return false;
			const char *rest;
			bool ok = match_bracket(pat, *s, &rest);
			if (!rest) {
				if (*s != '[')
					return false;
				pat++;
				s++;
				continue;
			}
			if (!ok)
				return false;
			pat = rest;
			s++;
			break;
		}
		case '\\':
			if (pat[1])
				pat++;
			/* fallthrough */
		default:
			if (!*s || *s != *pat)
				return false;
			pat++;
			s++;
		}
	}
	return !*s;
}

/* ---- packages ---- */

static void split_words(installer *in, const char *s, char ***out, size_t *n)
{
	for (const char *p = s; *p;) {
		while (*p == ' ')
			p++;
		const char *e = p;
		while (*e && *e != ' ')
			e++;
		if (e > p) {
			*out = st_xrealloc(*out, (*n + 1) * sizeof **out);
			(*out)[(*n)++] = astr(in, p, (size_t)(e - p));
		}
		p = e;
	}
}

static int pull_uint10(const char *s)
{
	int n = 0;
	for (; *s >= '0' && *s <= '9'; s++)
		n = n * 10 + (*s - '0');
	return n;
}

static inst_pkg *new_inst_pkg(installer *in, st_apk_pkg *p, st_manifest *man, const char *id, const char *tag)
{
	inst_pkg *ip = st_arena_alloc(in->arena, sizeof *ip);
	ip->pkg = p;
	ip->man = man;
	ip->id = astr(in, id, strlen(id));
	ip->tag = astr(in, tag, strlen(tag));
	ip->name = st_apk_pkg_name_str(p);
	const char *origin = st_apk_pkg_origin(p);
	ip->origin = origin ? origin : "";
	st_buf l = {0};
	st_buf_printf(&l, "%s-%s", ip->name, st_apk_pkg_version(p));
	ip->label = astr(in, l.p, l.n);
	st_buf_free(&l);
	ip->unpacked = st_apk_pkg_installed_size(p) != 0;
	for (size_t i = 0; i < man->n_meta && ip->unpacked; i++) {
		const st_meta *m = &man->meta[i];
		if (!strcmp(m->key, "pkginfo") && m->n >= 1) {
			const char *line = m->fields[0];
			const char *sep = strstr(line, " = ");
			size_t kn = sep ? (size_t)(sep - line) : strlen(line);
			const char *v = sep ? sep + 3 : "";
			if (kn == 8 && !strncmp(line, "replaces", 8)) {
				st_apk_dep *deps;
				size_t nd;
				if (st_apk_db_parse_deps(in->db, v, strlen(v), &deps, &nd) == ST_APK_OK) {
					ip->replaces = st_xrealloc(ip->replaces, (ip->n_replaces + nd) * sizeof *deps);
					memcpy(ip->replaces + ip->n_replaces, deps, nd * sizeof *deps);
					ip->n_replaces += nd;
				}
			} else if (kn == 17 && !strncmp(line, "replaces_priority", 17)) {
				ip->repl_prio = pull_uint10(v);
			} else if (kn == 8 && !strncmp(line, "triggers", 8)) {
				ip->n_triggers = 0;
				split_words(in, v, &ip->triggers, &ip->n_triggers);
			}
		} else if (!strcmp(m->key, "script") && m->n >= 3) {
			script_obj o = {.has = true};
			const char *h = m->fields[1];
			bool ok = strlen(h) == 64;
			for (int k = 0; k < 32 && ok; k++) {
				unsigned v;
				ok = sscanf(h + 2 * k, "%2x", &v) == 1;
				o.sum[k] = (uint8_t)v;
			}
			if (!ok) {
				st_seterr("%s: corrupt manifest", ip->label);
				return NULL;
			}
			o.size = strtoll(m->fields[2], NULL, 10);
			for (int k = 0; k < 7; k++)
				if (!strcmp(m->fields[0], alp_script_types[k])) {
					ip->scripts[k] = o;
					ip->any_script = true;
				}
		}
	}
	for (size_t i = 0; i < man->n_ent; i++)
		alp_map_put(&ip->entries, man->ent[i].path, &man->ent[i]);
	return ip;
}

static int script_index(const char *typ)
{
	for (int k = 0; k < 7; k++)
		if (!strcmp(typ, alp_script_types[k]))
			return k;
	return -1;
}

/* apk_pkg_replaces_dir for a fresh install. */
static int replaces_dir(const inst_pkg *a, const inst_pkg *b)
{
	if (!a)
		return REPLACES_NO;
	if (!b)
		return REPLACES_YES;
	if (st_apk_pkg_name(a->pkg) == st_apk_pkg_name(b->pkg))
		return REPLACES_YES;
	if (a->repl_prio > b->repl_prio)
		return REPLACES_NO;
	if (a->repl_prio < b->repl_prio)
		return REPLACES_YES;
	if (*a->origin && !strcmp(a->origin, b->origin)) {
		if (!strcmp(a->origin, a->name))
			return REPLACES_NO;
		if (!strcmp(b->origin, b->name))
			return REPLACES_YES;
	}
	if (strcmp(a->name, b->name) <= 0)
		return REPLACES_NO;
	return REPLACES_YES;
}

/* apk_pkg_replaces_file for a fresh install. */
static int replaces_file(const inst_pkg *a, const inst_pkg *b)
{
	if (st_apk_pkg_name(a->pkg) == st_apk_pkg_name(b->pkg))
		return REPLACES_YES;
	int ap = -1, bp = -1;
	for (size_t i = 0; i < a->n_replaces; i++)
		if (st_apk_dep_is_materialized(&a->replaces[i], b->pkg)) {
			ap = a->repl_prio;
			break;
		}
	for (size_t i = 0; i < b->n_replaces; i++)
		if (st_apk_dep_is_materialized(&b->replaces[i], a->pkg)) {
			bp = b->repl_prio;
			break;
		}
	if (ap > bp)
		return REPLACES_NO;
	if (bp >= 0)
		return REPLACES_YES;
	if (*a->origin && !strcmp(a->origin, b->origin))
		return REPLACES_YES;
	return REPLACES_CONFLICT;
}

/* apk_db_dir_get's creation of db->installed.dirs entries. */
static void dir_get(installer *in, const char *name)
{
	while (!alp_map_get(&in->dir_seen, name)) {
		alp_map_put(&in->dir_seen, name, (void *)1);
		PUSH(in->created, in->n_created, in->cap_created, name);
		if (!*name)
			return;
		name = parent_dir(in, name);
	}
}

static diri *diri_get(installer *in, inst_pkg *p, const char *name)
{
	diri *d = alp_map_get(&p->dir_index, name);
	if (d)
		return d;
	dir_get(in, name);
	d = st_arena_alloc(in->arena, sizeof *d);
	d->name = name;
	d->pkg = p;
	d->mode = 0755;
	alp_map_put(&p->dir_index, name, d);
	PUSH(p->diris, p->n_diris, p->cap_diris, d);
	return d;
}

/* Missing ancestors of path in the union become d 0755. */
static void ensure_ancestors(installer *in, const char *p)
{
	const char *missing[256];
	size_t n = 0;
	for (const char *d = parent_dir(in, p); *d; d = parent_dir(in, d)) {
		const st_entry *e = st_tree_get(in->uni, d);
		if (e && e->type == ST_ENT_DIR)
			break;
		if (n < ST_ARRAY_LEN(missing))
			missing[n++] = d;
	}
	while (n > 0) {
		st_entry e = {.type = ST_ENT_DIR, .mode = 0755, .path = missing[--n]};
		st_tree_set(in->uni, &e);
	}
}

static void resolve_ids(installer *in, const char *uname, const char *gname, const char *uid, const char *gid,
			int *u, int *g)
{
	const struct {
		alp_map *m;
		const char *name, *num;
		int *out;
	} q[2] = {{&in->users, uname, uid, u}, {&in->groups, gname, gid, g}};
	for (int i = 0; i < 2; i++) {
		intptr_t v = (intptr_t)alp_map_get(q[i].m, q[i].name);
		if (v) {
			*q[i].out = (int)(v - 1);
			continue;
		}
		if (!strcmp(q[i].name, "root")) {
			*q[i].out = 0;
			continue;
		}
		int n = 0;
		atoi_go(q[i].num, strlen(q[i].num), &n);
		*q[i].out = n;
	}
}

static void load_ids(installer *in);

/* The tar line of the first data entry: its owners are looked up before
 * the pre-install runs (apk runs it at the first data entry). */
static const st_meta *first_tar(const inst_pkg *p)
{
	for (size_t i = 0; i < p->man->n_meta; i++)
		if (!strcmp(p->man->meta[i].key, "tar") && p->man->meta[i].n >= 7)
			return &p->man->meta[i];
	return NULL;
}

/* apk_db_install_file and apk_db_migrate_files for a fresh root; first
 * holds the owners of the first data entry when already resolved. */
static int unpack(installer *in, inst_pkg *p, const int *first)
{
	if (!p->unpacked)
		return 0;
	bool at_first = true;
	for (size_t i = 0; i < p->man->n_meta; i++) {
		const st_meta *m = &p->man->meta[i];
		if (strcmp(m->key, "tar") != 0 || m->n < 7)
			continue;
		const char *t = m->fields[0], *name = m->fields[6], *sha = m->fields[5];
		int uid, gid;
		if (at_first && first) {
			uid = first[0];
			gid = first[1];
		} else {
			/* the id cache reloads at the next lookup after a reset */
			if (!in->id_valid)
				load_ids(in);
			resolve_ids(in, m->fields[1], m->fields[2], m->fields[3], m->fields[4], &uid, &gid);
		}
		at_first = false;
		const st_entry *e = alp_map_get(&p->entries, name);
		if (!e)
			continue;
		if (!strcmp(t, "d")) {
			diri *d = diri_get(in, p, e->path);
			d->uid = uid;
			d->gid = gid;
			d->mode = e->mode;
			d->acl = true;
			diri *own = alp_map_get(&in->dir_own, e->path);
			if (!own || replaces_dir(own->pkg, p) == REPLACES_YES) {
				alp_map_put(&in->dir_own, e->path, d);
				ensure_ancestors(in, e->path);
				st_entry de = {.type = ST_ENT_DIR, .mode = e->mode, .path = e->path};
				st_tree_set(in->uni, &de);
				PUSH(p->won, p->n_won, p->cap_won, e->path);
			}
			continue;
		}
		const char *bdir = parent_dir(in, e->path);
		diri *d = diri_get(in, p, bdir);
		file_ref *old = alp_map_get(&in->files, e->path);
		if (old && old->p != p) {
			switch (replaces_file(old->p, p)) {
			case REPLACES_CONFLICT:
				st_seterr("%s: trying to overwrite %s owned by %s.", p->label, e->path, old->p->label);
				return -1;
			case REPLACES_NO:
				continue;
			}
			old->f->audited = true;
		}
		db_file *f = st_arena_alloc(in->arena, sizeof *f);
		f->name = e->path + strlen(bdir) + (*bdir != 0);
		f->uid = uid;
		f->gid = gid;
		f->mode = e->type == ST_ENT_SYMLINK ? 0777 : e->mode;
		f->sha1 = sha;
		PUSH(d->files, d->n_files, d->cap_files, f);
		file_ref *ref = st_arena_alloc(in->arena, sizeof *ref);
		ref->f = f;
		ref->p = p;
		alp_map_put(&in->files, e->path, ref);
		ensure_ancestors(in, e->path);
		st_tree_set(in->uni, e);
		PUSH(p->won, p->n_won, p->cap_won, e->path);
	}
	return 0;
}

/* Files in dir are under a protected path (+etc, @etc/init.d, !etc/apk;
 * a fresh root has no etc/apk/protected_paths.d when apk opens it). */
static bool protected_dir(const char *dir)
{
	return !strcmp(dir, "etc") || !strncmp(dir, "etc/", 4);
}

static int object_open(installer *in, const uint8_t sum[32], uint32_t mode)
{
	st_tier t;
	if (!st_store_has_object(in->st, sum, mode, &t)) {
		char name[ST_OBJNAME_MAX];
		st_object_name(sum, mode, name);
		st_seterr("object %s is missing", name);
		return -1;
	}
	char *p = st_store_object_path(in->st, t, sum, mode);
	int fd = open(p, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		st_seterr("open %s: %s", p, strerror(errno));
	free(p);
	return fd;
}

static int object_read(installer *in, const uint8_t sum[32], uint32_t mode, st_buf *b)
{
	int fd = object_open(in, sum, mode);
	if (fd < 0)
		return -1;
	int r = read_fd_all(fd, b);
	if (r < 0)
		st_seterr("read: %s", strerror(errno));
	close(fd);
	return r;
}

/* Makes the object present in the installer's tier. */
static int ensure_object(installer *in, const uint8_t sum[32], uint32_t mode)
{
	st_tier t;
	bool ok = st_store_has_object(in->st, sum, mode, &t);
	if (ok && t == in->tier)
		return 0;
	if (ok) {
		char *p = st_store_object_path(in->st, in->tier, sum, mode);
		struct stat sb;
		int r = stat(p, &sb);
		free(p);
		if (r == 0)
			return 0;
	}
	int fd = object_open(in, sum, mode);
	if (fd < 0)
		return -1;
	st_object o;
	int r = st_store_put_object_fd(in->st, in->tier, fd, mode, &o);
	close(fd);
	return r;
}

/* ---- scripts (section 3.6) ---- */

static int start_scripts(installer *in)
{
	in->upper = st_store_temp_path(in->st, in->tier, "upper");
	in->work = st_store_temp_path(in->st, in->tier, "work");
	const char *dirs[2] = {in->upper, in->work};
	for (int i = 0; i < 2; i++) {
		if (mkdir(dirs[i], 0755) < 0) {
			st_seterr("mkdir %s: %s", dirs[i], strerror(errno));
			return -1;
		}
		push_tmp(in, dirs[i]);
	}
	in->log_path = st_store_temp_path(in->st, ST_TIER_DISK, "log");
	in->log = open(in->log_path, O_WRONLY | O_CREAT | O_EXCL | O_APPEND | O_CLOEXEC, 0600);
	if (in->log < 0) {
		st_seterr("open %s: %s", in->log_path, strerror(errno));
		return -1;
	}
	in->build = st_build_new(in->upper, in->work);
	return in->build ? 0 : -1;
}

/* Turns the pending packages into one more lower farm. */
static int flush_farm(installer *in)
{
	if (in->n_pending == 0)
		return 0;
	st_tree *t = st_tree_new();
	for (size_t i = 0; i < in->n_pending; i++) {
		inst_pkg *p = in->pending[i];
		for (size_t w = 0; w < p->n_won; w++) {
			const char *path = p->won[w];
			const st_entry *e = st_tree_get(in->uni, path);
			if (!e)
				continue;
			const char *anc[256];
			size_t na = 0;
			for (const char *d = parent_dir(in, path); *d; d = parent_dir(in, d)) {
				if (st_tree_get(t, d))
					break;
				if (na < ST_ARRAY_LEN(anc))
					anc[na++] = d;
			}
			while (na > 0) {
				const st_entry *de = st_tree_get(in->uni, anc[--na]);
				if (de)
					st_tree_set(t, de);
			}
			st_tree_set(t, e);
		}
	}
	st_manifest *m = st_tree_manifest(t);
	st_tree_free(t);
	int ret = -1;
	for (size_t i = 0; i < m->n_ent; i++)
		if (m->ent[i].type == ST_ENT_FILE && ensure_object(in, m->ent[i].sum, m->ent[i].mode) < 0)
			goto out;
	char *dir = st_store_temp_path(in->st, in->tier, "farm");
	if (mkdir(dir, 0700) < 0) {
		st_seterr("mkdir %s: %s", dir, strerror(errno));
		free(dir);
		goto out;
	}
	push_tmp(in, dir);
	if (st_farm(m, st_store_objects_fd(in->st, in->tier), dir) < 0) {
		free(dir);
		goto out;
	}
	in->farms = st_xrealloc(in->farms, (in->n_farms + 1) * sizeof *in->farms);
	memmove(in->farms + 1, in->farms, in->n_farms * sizeof *in->farms);
	in->farms[0] = dir;
	in->n_farms++;
	in->n_pending = 0;
	ret = 0;
out:
	st_manifest_free(m);
	return ret;
}

static void log_write(installer *in, const char *s)
{
	size_t n = strlen(s);
	while (n > 0) {
		ssize_t r = write(in->log, s, n);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			return;
		}
		s += r;
		n -= (size_t)r;
	}
}

/* Runs one script with the overlay mounted with every farm. */
static int run_script(installer *in, inst_pkg *p, const char *typ, const char *const *args, size_t nargs)
{
	const script_obj *o = &p->scripts[script_index(typ)];
	st_buf script = {0};
	if (object_read(in, o->sum, 0755, &script) < 0) {
		st_buf_free(&script);
		return -1;
	}
	if (flush_farm(in) < 0 || st_build_set_lowers(in->build, (const char *const *)in->farms, in->n_farms) < 0) {
		st_buf_free(&script);
		return -1;
	}
	st_buf name = {0}, line = {0}, arg0 = {0}, e2 = {0}, e3 = {0};
	st_buf_printf(&name, "%s.%s", p->label, typ);
	st_buf_printf(&line, "* %s\n", name.p);
	log_write(in, line.p);
	st_buf_printf(&arg0, "lib/apk/exec/%s", name.p);
	const char **argv = st_xmalloc((nargs + 1) * sizeof *argv);
	argv[0] = arg0.p;
	for (size_t i = 0; i < nargs; i++)
		argv[i + 1] = args[i];
	st_buf_printf(&e2, "APK_SCRIPT=%s", typ);
	st_buf_printf(&e3, "APK_PACKAGE=%s", p->name);
	const char *env[3] = {"PATH=/usr/sbin:/usr/bin:/sbin:/bin", e2.p, e3.p};
	st_build_result res;
	int r = st_build_run(in->build, script.p, script.n, argv, nargs + 1, env, 3, in->log, SCRIPT_TIMEOUT_NS, &res);
	char saved[512];
	snprintf(saved, sizeof saved, "%s", st_errmsg());
	int ur = st_build_unmount(in->build);
	if (r < 0)
		st_seterr("%s", saved);
	int ret = -1;
	if (r == 0 && ur == 0) {
		if (!strcmp(typ, "trigger"))
			in->n_trig++;
		else
			in->n_scripts++;
		char why[64] = "";
		if (res.timed_out)
			snprintf(why, sizeof why, "timed out after 300 s");
		else if (res.signal)
			snprintf(why, sizeof why, "killed by signal %d", res.signal);
		else if (res.exit)
			snprintf(why, sizeof why, "exit status %d", res.exit);
		if (why[0]) {
			p->broken = true;
			in->n_failed++;
			fprintf(in->warn, "sting: env: %s: %s\n", name.p, why);
			fflush(in->warn);
		} else {
			/* the script may have changed the id cache contents */
			in->id_valid = false;
		}
		ret = 0;
	}
	free(argv);
	st_buf_free(&script);
	st_buf_free(&name);
	st_buf_free(&line);
	st_buf_free(&arg0);
	st_buf_free(&e2);
	st_buf_free(&e3);
	return ret;
}

static char *upper_path(installer *in, const char *p)
{
	st_buf b = {0};
	if (*p)
		st_buf_printf(&b, "%s/%s", in->upper, p);
	else
		st_buf_puts(&b, in->upper);
	return b.p;
}

static bool is_whiteout(const struct stat *sb)
{
	return S_ISCHR(sb->st_mode) && sb->st_rdev == 0;
}

static int same_as_entry(installer *in, const char *up, const struct stat *sb, const st_entry *e, bool *same)
{
	*same = false;
	if (e->type == ST_ENT_SYMLINK) {
		if (!S_ISLNK(sb->st_mode))
			return 0;
		char buf[4097];
		ssize_t n = readlink(up, buf, sizeof buf - 1);
		if (n < 0) {
			st_seterr("readlink %s: %s", up, strerror(errno));
			return -1;
		}
		buf[n] = 0;
		*same = !strcmp(buf, e->target);
		return 0;
	}
	if (e->type == ST_ENT_FILE) {
		if (!S_ISREG(sb->st_mode) || sb->st_size != e->size)
			return 0;
		st_buf a = {0}, b = {0};
		int r = -1;
		if (read_path(up, &a) < 0)
			st_seterr("read %s: %s", up, strerror(errno));
		else if (object_read(in, e->sum, e->mode, &b) == 0) {
			*same = a.n == b.n && !memcmp(a.p, b.p, a.n);
			r = 0;
		}
		st_buf_free(&a);
		st_buf_free(&b);
		return r;
	}
	return 0;
}

/* Creates a file or symlink with e's content at a host path. */
static int write_entry(installer *in, const char *dst, const st_entry *e)
{
	unlink(dst);
	if (e->type == ST_ENT_SYMLINK) {
		if (symlink(e->target, dst) < 0) {
			st_seterr("symlink %s: %s", dst, strerror(errno));
			return -1;
		}
		return 0;
	}
	st_buf b = {0};
	if (object_read(in, e->sum, e->mode, &b) < 0) {
		st_buf_free(&b);
		return -1;
	}
	int fd = open(dst, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	int r = -1;
	if (fd < 0) {
		st_seterr("open %s: %s", dst, strerror(errno));
	} else {
		size_t off = 0;
		while (off < b.n) {
			ssize_t w = write(fd, b.p + off, b.n - off);
			if (w < 0 && errno == EINTR)
				continue;
			if (w < 0)
				break;
			off += (size_t)w;
		}
		if (off == b.n && close(fd) == 0) {
			fd = -1;
			r = chmod(dst, e->mode & 07777);
		}
		if (r < 0)
			st_seterr("write %s: %s", dst, strerror(errno));
		if (fd >= 0)
			close(fd);
	}
	st_buf_free(&b);
	return r;
}

/* The protected-path rule for p's files, applied to the unmounted upper. */
static int protect_upper(installer *in, inst_pkg *p)
{
	for (size_t i = 0; i < p->n_won; i++) {
		const char *w = p->won[i];
		const st_entry *e = st_tree_get(in->uni, w);
		if (!e || e->type == ST_ENT_DIR)
			continue;
		char *up = upper_path(in, w);
		struct stat sb;
		int ret = 0;
		if (lstat(up, &sb) < 0 || S_ISDIR(sb.st_mode)) {
			free(up);
			continue;
		}
		if (is_whiteout(&sb) || !protected_dir(parent_dir(in, w))) {
			if (unlink(up) < 0) {
				st_seterr("remove %s: %s", up, strerror(errno));
				ret = -1;
			}
		} else {
			bool same;
			ret = same_as_entry(in, up, &sb, e, &same);
			if (ret == 0 && !same) {
				st_buf dst = {0};
				st_buf_printf(&dst, "%s.apk-new", up);
				ret = write_entry(in, dst.p, e);
				st_buf_free(&dst);
			}
		}
		free(up);
		if (ret < 0)
			return -1;
	}
	return 0;
}

/* ---- the id cache (AT/src/io.c apk_id_cache) ---- */

static void id_map(installer *in, alp_map *m, const st_buf *b)
{
	alp_map_free(m);
	if (!b->p)
		return;
	for (const char *l = b->p; l < b->p + b->n;) {
		const char *nl = memchr(l, '\n', (size_t)(b->p + b->n - l));
		const char *end = nl ? nl : b->p + b->n;
		const char *f[3];
		size_t fn[3], k = 0;
		const char *c = l;
		while (k < 3) {
			const char *colon = memchr(c, ':', (size_t)(end - c));
			f[k] = c;
			fn[k] = (size_t)((colon ? colon : end) - c);
			k++;
			if (!colon)
				break;
			c = colon + 1;
		}
		l = end + 1;
		if (k < 3)
			continue;
		/* the third field ends at the next ':' or the end of the line */
		int id;
		if (!atoi_go(f[2], fn[2], &id))
			continue;
		char *name = astr(in, f[0], fn[0]);
		if (!alp_map_get(m, name))
			alp_map_put(m, name, (void *)(intptr_t)(id + 1));
	}
}

static void root_read(installer *in, alp_map *layer, const char *p, st_buf *b, bool *ok);

/* A file of the root being built: the upper (while unmounted) over the
 * union. */
static void current_file(installer *in, const char *p, st_buf *b)
{
	if (in->upper) {
		char *up = upper_path(in, p);
		struct stat sb;
		if (lstat(up, &sb) == 0) {
			if (S_ISREG(sb.st_mode))
				read_path(up, b);
			free(up);
			return;
		}
		free(up);
	}
	bool ok;
	root_read(in, NULL, p, b, &ok);
}

static void load_ids(installer *in)
{
	st_buf pw = {0}, gr = {0};
	current_file(in, "etc/passwd", &pw);
	current_file(in, "etc/group", &gr);
	id_map(in, &in->users, &pw);
	id_map(in, &in->groups, &gr);
	st_buf_free(&pw);
	st_buf_free(&gr);
	in->id_valid = true;
}

/* apk_db_migrate_files_for_priority: p's etc/passwd or etc/group was
 * committed (no protected script-made copy kept instead). */
static void invalidate_ids(installer *in, inst_pkg *p)
{
	static const char *const f[2] = {"etc/passwd", "etc/group"};
	for (int i = 0; i < 2; i++) {
		file_ref *ref = alp_map_get(&in->files, f[i]);
		if (!ref || ref->p != p)
			continue;
		if (in->upper) {
			char *up = upper_path(in, f[i]);
			struct stat sb;
			int r = lstat(up, &sb);
			free(up);
			if (r == 0)
				continue;
		}
		in->id_valid = false;
	}
}

/* ---- install ---- */

static int run_triggers(installer *in);

static int install(installer *in, bool scripts)
{
	if (scripts && start_scripts(in) < 0)
		return -1;
	for (size_t i = 0; i < in->n_pkgs; i++) {
		inst_pkg *p = in->pkgs[i];
		/* the control member's headers load the cache before anything
		 * runs; the first data entry is looked up before the pre-install */
		if (p->unpacked && !in->id_valid)
			load_ids(in);
		int first[2];
		const st_meta *ft = p->unpacked ? first_tar(p) : NULL;
		if (ft)
			resolve_ids(in, ft->fields[1], ft->fields[2], ft->fields[3], ft->fields[4], &first[0], &first[1]);
		const char *ver = st_apk_pkg_version(p->pkg);
		if (scripts && p->unpacked && p->scripts[0].has && run_script(in, p, "pre-install", &ver, 1) < 0)
			return -1;
		if (unpack(in, p, ft ? first : NULL) < 0)
			return -1;
		if (scripts && protect_upper(in, p) < 0)
			return -1;
		invalidate_ids(in, p);
		if (!scripts)
			continue;
		PUSH(in->pending, in->n_pending, in->cap_pending, p);
		if (p->scripts[1].has && run_script(in, p, "post-install", &ver, 1) < 0)
			return -1;
	}
	return scripts ? run_triggers(in) : 0;
}

/* apk_db_fire_triggers + run_triggers for a fresh install. */
static int run_triggers(installer *in)
{
	alp_map modified = {0};
	for (size_t i = 0; i < in->n_pkgs; i++) {
		inst_pkg *p = in->pkgs[i];
		if (!p->unpacked)
			continue;
		for (size_t d = 0; d < p->n_diris; d++)
			alp_map_put(&modified, p->diris[d]->name, (void *)1);
	}
	/* pending[i]: NULL = not triggered, else the argument list */
	struct args {
		const char **v;
		size_t n, cap;
		bool set;
	} *pend = st_xcalloc(in->n_pkgs ? in->n_pkgs : 1, sizeof *pend);
	const char **order;
	alp_dir_hash_order((char *const *)in->created, in->n_created, &order);
	for (size_t k = 0; k < in->n_created; k++) {
		const char *d = order[k];
		st_buf rb = {0};
		st_buf_printf(&rb, "/%s", d);
		const char *rooted = astr(in, rb.p, rb.n);
		st_buf_free(&rb);
		for (size_t i = 0; i < in->n_pkgs; i++) {
			inst_pkg *p = in->pkgs[i];
			for (size_t t = 0; t < p->n_triggers; t++) {
				const char *tr = p->triggers[t];
				bool only_changed = tr[0] == '+';
				if (only_changed)
					tr++;
				if (tr[0] != '/' || !alp_fnmatch(tr, rooted))
					continue;
				pend[i].set = true;
				if (!only_changed || alp_map_get(&modified, d))
					PUSH(pend[i].v, pend[i].n, pend[i].cap, rooted);
				break;
			}
		}
	}
	free(order);
	alp_map_free(&modified);
	int ret = 0;
	for (size_t i = 0; i < in->n_pkgs && ret == 0; i++) {
		if (!pend[i].set || !in->pkgs[i]->scripts[6].has)
			continue;
		ret = run_script(in, in->pkgs[i], "trigger", pend[i].v, pend[i].n);
	}
	for (size_t i = 0; i < in->n_pkgs; i++)
		free(pend[i].v);
	free(pend);
	return ret;
}

static void installer_close(installer *in)
{
	if (in->build) {
		st_build_close(in->build);
		in->build = NULL;
	}
	if (in->log >= 0) {
		close(in->log);
		in->log = -1;
	}
	for (size_t i = 0; i < in->n_tmp; i++) {
		remove_all(in->tmp_dirs[i]);
		free(in->tmp_dirs[i]);
	}
	free(in->tmp_dirs);
	in->tmp_dirs = NULL;
	in->n_tmp = 0;
}

/* ---- the scripts layer ---- */

static bool discarded(const char *p)
{
	static const char *const d[] = {"dev/", "proc/", "sys/", "tmp/", "var/tmp/", "run/", "lib/apk/exec/"};
	for (size_t i = 0; i < ST_ARRAY_LEN(d); i++)
		if (!strncmp(p, d[i], strlen(d[i])))
			return true;
	return false;
}

static st_entry *layer_put(installer *in, alp_map *layer, const st_entry *e)
{
	st_entry *c = st_arena_alloc(in->arena, sizeof *c);
	*c = *e;
	c->path = astr(in, e->path, strlen(e->path));
	if (e->target)
		c->target = astr(in, e->target, strlen(e->target));
	alp_map_put(layer, c->path, c);
	return c;
}

static int cmp_str(const void *a, const void *b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* Walks the upper below rel; below an `o` every entry is listed (2.5). */
static int walk_upper(installer *in, alp_map *out, const char *rel, bool opq)
{
	char *dir = upper_path(in, rel);
	chmod(dir, 0700);
	DIR *d = opendir(dir);
	if (!d) {
		st_seterr("open %s: %s", dir, strerror(errno));
		free(dir);
		return -1;
	}
	char **names = NULL;
	size_t n = 0;
	struct dirent *de;
	while ((de = readdir(d))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		names = st_xrealloc(names, (n + 1) * sizeof *names);
		names[n++] = st_xstrndup(de->d_name, strlen(de->d_name));
	}
	closedir(d);
	free(dir);
	qsort(names, n, sizeof *names, cmp_str);
	int ret = 0;
	for (size_t i = 0; i < n && ret == 0; i++) {
		st_buf pb = {0};
		if (*rel)
			st_buf_printf(&pb, "%s/%s", rel, names[i]);
		else
			st_buf_puts(&pb, names[i]);
		const char *p = astr(in, pb.p, pb.n);
		st_buf_free(&pb);
		if (discarded(p))
			continue;
		char *full = upper_path(in, p);
		struct stat sb;
		if (lstat(full, &sb) < 0) {
			st_seterr("lstat %s: %s", full, strerror(errno));
			free(full);
			ret = -1;
			break;
		}
		uint32_t mode = sb.st_mode & 07777;
		const st_entry *old = opq ? NULL : st_tree_get(in->uni, p);
		if (is_whiteout(&sb)) {
			if (old) {
				st_entry e = {.type = ST_ENT_WHITEOUT, .path = p};
				layer_put(in, out, &e);
			}
		} else if (S_ISDIR(sb.st_mode)) {
			char x[8];
			ssize_t xn = -1; /* overlay opaque markers exist only on Linux */
#ifndef __APPLE__
			xn = getxattr(full, "user.overlay.opaque", x, sizeof x);
#endif
			bool opaque = xn == 1 && x[0] == 'y';
			bool child_opq = opq;
			if (opaque && old && old->type == ST_ENT_DIR) {
				st_entry e = {.type = ST_ENT_OPAQUE, .mode = mode, .path = p};
				layer_put(in, out, &e);
				child_opq = true;
			} else if (!old || old->type != ST_ENT_DIR || old->mode != mode) {
				st_entry e = {.type = ST_ENT_DIR, .mode = mode, .path = p};
				layer_put(in, out, &e);
			}
			ret = walk_upper(in, out, p, child_opq);
		} else if (S_ISLNK(sb.st_mode)) {
			char buf[4097];
			ssize_t ln = readlink(full, buf, sizeof buf - 1);
			if (ln < 0) {
				st_seterr("readlink %s: %s", full, strerror(errno));
				ret = -1;
			} else {
				buf[ln] = 0;
				if (!old || old->type != ST_ENT_SYMLINK || strcmp(old->target, buf) != 0) {
					st_entry e = {.type = ST_ENT_SYMLINK, .mode = 0777, .path = p, .target = buf};
					layer_put(in, out, &e);
				}
			}
		} else if (S_ISREG(sb.st_mode)) {
			chmod(full, mode | 0400);
			int fd = open(full, O_RDONLY | O_CLOEXEC);
			st_object o;
			if (fd < 0) {
				st_seterr("open %s: %s", full, strerror(errno));
				ret = -1;
			} else {
				ret = st_store_put_object_fd(in->st, in->tier, fd, mode, &o);
				close(fd);
			}
			if (ret == 0 && (!old || old->type != ST_ENT_FILE || old->mode != mode ||
					 memcmp(old->sum, o.sum, 32) != 0)) {
				st_entry e = {.type = ST_ENT_FILE, .mode = mode, .size = o.size, .path = p};
				memcpy(e.sum, o.sum, 32);
				layer_put(in, out, &e);
			}
		}
		free(full);
	}
	for (size_t i = 0; i < n; i++)
		free(names[i]);
	free(names);
	return ret;
}

static int layer_entries(installer *in, alp_map *out)
{
	if (!in->upper)
		return 0;
	return walk_upper(in, out, "", false);
}

/* ---- the root as the union with the layer applied ---- */

static const st_entry *root_get(installer *in, alp_map *layer, const char *p, st_entry *tmp)
{
	st_entry *e = layer ? alp_map_get(layer, p) : NULL;
	if (e) {
		if (e->type == ST_ENT_WHITEOUT)
			return NULL;
		if (e->type == ST_ENT_OPAQUE) {
			*tmp = *e;
			tmp->type = ST_ENT_DIR;
			return tmp;
		}
		return e;
	}
	if (layer)
		for (const char *d = parent_dir(in, p); *d; d = parent_dir(in, d)) {
			st_entry *pe = alp_map_get(layer, d);
			if (pe && pe->type != ST_ENT_DIR)
				return NULL;
		}
	return st_tree_get(in->uni, p);
}

static void root_read(installer *in, alp_map *layer, const char *p, st_buf *b, bool *ok)
{
	st_entry tmp;
	const st_entry *e = root_get(in, layer, p, &tmp);
	*ok = false;
	if (!e || e->type != ST_ENT_FILE)
		return;
	st_buf_reset(b);
	*ok = object_read(in, e->sum, e->mode, b) == 0;
}

/* path.Clean of an absolute path. */
static void clean_abs(st_buf *out, const char *p)
{
	const char *parts[512];
	size_t lens[512], n = 0;
	for (const char *c = p; *c;) {
		while (*c == '/')
			c++;
		const char *e = c;
		while (*e && *e != '/')
			e++;
		size_t l = (size_t)(e - c);
		if (l == 0 || (l == 1 && c[0] == '.')) {
		} else if (l == 2 && c[0] == '.' && c[1] == '.') {
			if (n > 0)
				n--;
		} else if (n < 512) {
			parts[n] = c;
			lens[n++] = l;
		}
		c = e;
	}
	st_buf_reset(out);
	if (n == 0)
		st_buf_putc(out, '/');
	for (size_t i = 0; i < n; i++) {
		st_buf_putc(out, '/');
		st_buf_put(out, parts[i], lens[i]);
	}
}

/* test -e: the path resolves (symlinks followed) in the root. */
static bool root_resolve(installer *in, alp_map *layer, const char *p, int depth)
{
	if (depth > 40)
		return false;
	st_buf cur = {0};
	st_buf_put(&cur, "", 0);
	bool ret = true;
	const char *c = p;
	while (*c == '/')
		c++;
	for (;;) {
		const char *e = c;
		while (*e && *e != '/')
			e++;
		size_t l = (size_t)(e - c);
		bool last = !*e;
		if (l == 0 || (l == 1 && c[0] == '.')) {
		} else if (l == 2 && c[0] == '.' && c[1] == '.') {
			char *s = strrchr(cur.p, '/');
			if (s) {
				cur.n = (size_t)(s - cur.p);
				cur.p[cur.n] = 0;
			} else {
				st_buf_reset(&cur);
				st_buf_put(&cur, "", 0);
			}
		} else {
			size_t keep = cur.n;
			if (cur.n)
				st_buf_putc(&cur, '/');
			st_buf_put(&cur, c, l);
			st_entry tmp;
			const st_entry *en = root_get(in, layer, cur.p, &tmp);
			if (!en) {
				ret = false;
				break;
			}
			if (en->type == ST_ENT_SYMLINK) {
				st_buf t = {0}, j = {0};
				if (en->target[0] == '/') {
					st_buf_puts(&t, en->target);
				} else {
					cur.n = keep;
					cur.p[keep] = 0;
					st_buf_printf(&j, "/%s/%s", cur.p, en->target);
					clean_abs(&t, j.p);
				}
				st_buf_printf(&t, "/%s", last ? "" : e + 1);
				ret = root_resolve(in, layer, t.p, depth + 1);
				st_buf_free(&t);
				st_buf_free(&j);
				st_buf_free(&cur);
				return ret;
			}
		}
		if (last)
			break;
		c = e + 1;
	}
	if (ret && cur.n) {
		st_entry tmp;
		ret = root_get(in, layer, cur.p, &tmp) != NULL;
	}
	st_buf_free(&cur);
	return ret;
}

/* ---- the installed database and Sting's files (section 3.7) ---- */

static inst_pkg **sorted_pkgs(installer *in)
{
	inst_pkg **v = st_xmalloc((in->n_pkgs ? in->n_pkgs : 1) * sizeof *v);
	memcpy(v, in->pkgs, in->n_pkgs * sizeof *v);
	/* stable by name: sort indices, ties by position */
	size_t *idx = st_xmalloc((in->n_pkgs ? in->n_pkgs : 1) * sizeof *idx);
	for (size_t i = 0; i < in->n_pkgs; i++)
		idx[i] = i;
	for (size_t i = 1; i < in->n_pkgs; i++) {
		size_t j = i;
		inst_pkg *p = v[i];
		size_t pi = idx[i];
		while (j > 0 && (strcasecmp(v[j - 1]->name, p->name) > 0 ||
				 (strcasecmp(v[j - 1]->name, p->name) == 0 && strcmp(v[j - 1]->name, p->name) > 0))) {
			v[j] = v[j - 1];
			idx[j] = idx[j - 1];
			j--;
		}
		v[j] = p;
		idx[j] = pi;
	}
	free(idx);
	return v;
}

static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static bool q1(const char *sha1hex, st_buf *out)
{
	uint8_t b[20];
	if (strlen(sha1hex) != 40)
		return false;
	for (int i = 0; i < 20; i++) {
		unsigned v;
		char h[3] = {sha1hex[2 * i], sha1hex[2 * i + 1], 0};
		char *end;
		v = (unsigned)strtoul(h, &end, 16);
		if (*end || !h[0] || !h[1] || h[0] == '-' || h[0] == '+' || h[0] == ' ')
			return false;
		b[i] = (uint8_t)v;
	}
	st_buf_puts(out, "Q1");
	for (int i = 0; i < 20; i += 3) {
		uint32_t v = (uint32_t)b[i] << 16 | (i + 1 < 20 ? (uint32_t)b[i + 1] << 8 : 0) |
			     (i + 2 < 20 ? b[i + 2] : 0);
		st_buf_putc(out, b64[v >> 18 & 63]);
		st_buf_putc(out, b64[v >> 12 & 63]);
		st_buf_putc(out, i + 1 < 20 ? b64[v >> 6 & 63] : '=');
		st_buf_putc(out, i + 2 < 20 ? b64[v & 63] : '=');
	}
	return true;
}

static void acl_line(st_buf *b, char field, int uid, int gid, uint32_t mode)
{
	st_buf_printf(b, "%c:%d:%d:%o\n", field, uid, gid, mode);
}

/* lib/apk/db/installed (apk_db_fdb_write). */
static void installed_db(installer *in, st_buf *b)
{
	inst_pkg **v = sorted_pkgs(in);
	for (size_t i = 0; i < in->n_pkgs; i++) {
		inst_pkg *p = v[i];
		{
			/* the header of the package as parsed from the manifest's
			 * index lines */
			size_t n;
			const char *const *l = NULL;
			size_t nl = 0;
			for (size_t m = 0; m < p->man->n_meta; m++)
				nl += !strcmp(p->man->meta[m].key, "index");
			const char **lines = st_xcalloc(nl + 1, sizeof *lines);
			n = 0;
			for (size_t m = 0; m < p->man->n_meta; m++)
				if (!strcmp(p->man->meta[m].key, "index") && p->man->meta[m].n)
					lines[n++] = p->man->meta[m].fields[0];
			l = lines;
			st_apk_pkg *rp = st_apk_parse_record(l, n);
			st_apk_index_header(rp ? rp : p->pkg, b);
			if (rp)
				st_apk_record_free(rp);
			free(lines);
		}
		if (p->n_replaces) {
			st_buf_puts(b, "r:");
			st_apk_push_deps(in->db, p->replaces, p->n_replaces, b);
			st_buf_putc(b, '\n');
		}
		if (p->repl_prio)
			st_buf_printf(b, "q:%d\n", p->repl_prio);
		if (*p->tag)
			st_buf_printf(b, "s:%s\n", p->tag);
		if (p->broken)
			st_buf_puts(b, "f:s\n");
		for (size_t d = 0; d < p->n_diris; d++) {
			diri *di = p->diris[d];
			st_buf_printf(b, "F:%s\n", di->name);
			if (di->acl && (di->uid || di->gid || di->mode != 0755))
				acl_line(b, 'M', di->uid, di->gid, di->mode);
			for (size_t f = 0; f < di->n_files; f++) {
				db_file *fl = di->files[f];
				if (fl->audited)
					continue;
				st_buf_printf(b, "R:%s\n", fl->name);
				if (fl->uid || fl->gid || fl->mode != 0644)
					acl_line(b, 'a', fl->uid, fl->gid, fl->mode);
				st_buf z = {0};
				if (q1(fl->sha1, &z))
					st_buf_printf(b, "Z:%s\n", z.p);
				st_buf_free(&z);
			}
		}
		st_buf_putc(b, '\n');
	}
	free(v);
}

static const char *man_identity(const inst_pkg *p)
{
	size_t n;
	const char *const *v = st_manifest_get(p->man, "identity", &n);
	return v && n ? v[0] : "";
}

/* The tar of lib/apk/db/scripts.tar.gz (apk_db_scriptdb_write). */
static int scripts_tar(installer *in, st_buf *out)
{
	inst_pkg **v = sorted_pkgs(in);
	int ret = 0;
	for (size_t i = 0; i < in->n_pkgs && ret == 0; i++) {
		inst_pkg *p = v[i];
		if (!p->any_script)
			continue;
		alp_identity id;
		char hex[65];
		if (!alp_parse_identity(man_identity(p), &id)) {
			st_seterr("%s: identity mismatch", p->label);
			ret = -1;
			break;
		}
		st_hex(id.sum, 20, hex);
		for (int k = 0; k < 7; k++) {
			if (!p->scripts[k].has)
				continue;
			st_buf data = {0}, name = {0};
			if (object_read(in, p->scripts[k].sum, 0755, &data) < 0) {
				st_buf_free(&data);
				ret = -1;
				break;
			}
			st_buf_printf(&name, "%s.X1%s.%s", p->label, hex, alp_script_types[k]);
			alp_tar_write_entry(out, name.p, 0755, st_apk_pkg_build_time(p->pkg), data.p, data.n);
			st_buf_free(&data);
			st_buf_free(&name);
		}
	}
	free(v);
	if (ret == 0)
		alp_tar_end(out);
	return ret;
}

/* lib/apk/db/triggers (apk_db_triggers_write). */
static void triggers_db(installer *in, st_buf *b)
{
	inst_pkg **v = sorted_pkgs(in);
	for (size_t i = 0; i < in->n_pkgs; i++) {
		inst_pkg *p = v[i];
		if (!p->n_triggers)
			continue;
		alp_identity id;
		char hex[41];
		st_buf q = {0};
		if (alp_parse_identity(man_identity(p), &id)) {
			st_hex(id.sum, 20, hex);
			q1(hex, &q);
		}
		st_buf_puts(b, q.p ? q.p : "");
		st_buf_free(&q);
		for (size_t t = 0; t < p->n_triggers; t++)
			st_buf_printf(b, " %s", p->triggers[t]);
		st_buf_putc(b, '\n');
	}
	free(v);
}

static int put_file(installer *in, alp_map *layer, const char *p, const void *data, size_t n, uint32_t mode)
{
	st_object o;
	if (st_store_put_object(in->st, in->tier, data ? data : "", n, mode, &o) < 0)
		return -1;
	st_entry e = {.type = ST_ENT_FILE, .mode = mode, .size = o.size, .path = p};
	memcpy(e.sum, o.sum, 32);
	layer_put(in, layer, &e);
	return 0;
}

/* The fixups of section 3.8. */
static int genrootfs(installer *in, alp_map *layer)
{
	bool busybox = false;
	for (size_t i = 0; i < in->n_pkgs; i++)
		if (!strcmp(in->pkgs[i]->name, "busybox"))
			busybox = true;
	if (busybox) {
		st_buf list = {0};
		bool ok;
		root_read(in, layer, "etc/busybox-paths.d/busybox", &list, &ok);
		if (!ok) {
			st_buf_free(&list);
			st_seterr("busybox has no etc/busybox-paths.d/busybox");
			return -1;
		}
		for (const char *l = list.p; l <= list.p + list.n;) {
			const char *nl = memchr(l, '\n', (size_t)(list.p + list.n - l));
			const char *end = nl ? nl : list.p + list.n;
			const char *s = l, *e = end;
			while (s < e && *s == '/')
				s++;
			while (e > s && e[-1] == '/')
				e--;
			if (e > s) {
				char *path = astr(in, s, (size_t)(e - s));
				if (!root_resolve(in, layer, path, 0)) {
					st_entry en = {.type = ST_ENT_SYMLINK, .mode = 0777, .path = path,
						       .target = "/bin/busybox"};
					layer_put(in, layer, &en);
				}
			}
			l = end + 1;
		}
		st_buf_free(&list);
	}
	st_entry tmp;
	const st_entry *e = root_get(in, layer, "etc/shadow", &tmp);
	if (e && e->type == ST_ENT_FILE) {
		uint32_t mode = e->mode;
		st_buf b = {0}, nb = {0};
		bool ok, changed = false;
		root_read(in, layer, "etc/shadow", &b, &ok);
		for (const char *l = b.p; b.p && l < b.p + b.n;) {
			const char *nl = memchr(l, '\n', (size_t)(b.p + b.n - l));
			const char *end = nl ? nl + 1 : b.p + b.n;
			if ((size_t)(end - l) >= 6 && !memcmp(l, "root::", 6)) {
				st_buf_puts(&nb, "root:*:");
				st_buf_put(&nb, l + 6, (size_t)(end - l - 6));
				changed = true;
			} else {
				st_buf_put(&nb, l, (size_t)(end - l));
			}
			l = end;
		}
		int r = 0;
		if (changed)
			r = put_file(in, layer, "etc/shadow", nb.p, nb.n, mode);
		st_buf_free(&b);
		st_buf_free(&nb);
		if (r < 0)
			return -1;
	}
	return 0;
}

/* Sting's files of section 3.7. */
static int sting_files(installer *in, alp_map *layer, const alp_install_opts *o, const st_apk_install_result *res)
{
	st_buf b = {0};
	installed_db(in, &b);
	int r = put_file(in, layer, "lib/apk/db/installed", b.p, b.n, 0644);
	st_buf_free(&b);
	if (r < 0)
		return -1;
	st_buf tarb = {0}, gz = {0};
	if (scripts_tar(in, &tarb) < 0) {
		st_buf_free(&tarb);
		return -1;
	}
	alp_stored_gzip(&gz, tarb.p ? tarb.p : "", tarb.n);
	st_buf_free(&tarb);
	st_buf trig = {0}, arch = {0}, repos = {0};
	triggers_db(in, &trig);
	char *world = st_apk_write_world(in->db, res->world, res->nworld);
	st_buf_printf(&arch, "%s\n", o->arch);
	st_alpine_repositories_file(&repos, o->repositories, o->n_repositories, o->mirror, o->alpine);
	const struct {
		const char *path;
		const char *data;
		size_t n;
		uint32_t mode;
	} files[] = {
		{"lib/apk/db/scripts.tar.gz", gz.p, gz.n, 0644},
		{"lib/apk/db/triggers", trig.p, trig.n, 0644},
		{"lib/apk/db/lock", NULL, 0, 0600},
		{"etc/apk/world", world, strlen(world), 0644},
		{"etc/apk/arch", arch.p, arch.n, 0644},
		{"etc/apk/repositories", repos.p, repos.n, 0644},
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(files) && r == 0; i++)
		r = put_file(in, layer, files[i].path, files[i].data, files[i].n, files[i].mode);
	st_buf_free(&gz);
	st_buf_free(&trig);
	st_buf_free(&arch);
	st_buf_free(&repos);
	free(world);
	if (r < 0)
		return -1;
	size_t nk;
	const alp_key *k = alp_keys(o->arch, &nk);
	for (size_t i = 0; i < nk; i++) {
		st_buf p = {0};
		st_buf_printf(&p, "etc/apk/keys/%s", k[i].name);
		const char *path = astr(in, p.p, p.n);
		st_buf_free(&p);
		if (alp_map_get(&in->files, path))
			continue;
		if (put_file(in, layer, path, k[i].data, k[i].len, 0644) < 0)
			return -1;
	}
	return 0;
}

/* ---- assemble (section 7 steps 7-8) ---- */

int alp_assemble(st_store *st, st_tier tier, st_apk_db *db, const alp_install_opts *o,
		 const st_apk_install_result *res, char *const *pkg_ids, const st_pkgref *nix_pkgs, size_t n_nix,
		 const st_entry *profile, size_t n_profile, const st_env *env, FILE *warn, alp_assembled *a)
{
	memset(a, 0, sizeof *a);
	int64_t t_scripts = st_mono_ns();
	installer in = {.st = st, .tier = tier, .db = db, .arch = o->arch, .warn = warn, .log = -1};
	in.arena = st_arena_new(1 << 16);
	in.uni = st_tree_new();
	st_manifest **mans = st_xcalloc(res->nchanges + n_nix + 1, sizeof *mans);
	st_manifest *lm = NULL, *tm = NULL;
	alp_map layer = {0};
	st_pkgref *refs = NULL;
	int ret = -1;
	in.pkgs = st_xcalloc(res->nchanges + 1, sizeof *in.pkgs);
	for (size_t i = 0; i < res->nchanges; i++) {
		const st_apk_change *c = &res->changes[i];
		mans[i] = st_store_manifest(st, pkg_ids[i]);
		if (!mans[i])
			goto out;
		const char *tag = st_apk_db_tag_name(db, c->new_repository_tag);
		if (*tag == '@')
			tag++;
		inst_pkg *ip = new_inst_pkg(&in, c->new_pkg, mans[i], pkg_ids[i], tag);
		if (!ip)
			goto out;
		in.pkgs[in.n_pkgs++] = ip;
	}
	for (size_t i = 0; i < n_nix; i++) {
		mans[res->nchanges + i] = st_store_manifest(st, nix_pkgs[i].id);
		if (!mans[res->nchanges + i])
			goto out;
	}
	if (install(&in, o->scripts) < 0)
		goto out;
	for (size_t i = 0; i < n_nix; i++)
		if (st_tree_apply(in.uni, mans[res->nchanges + i]) < 0)
			goto out;
	char base[65];
	{
		st_manifest *bm = st_tree_manifest(in.uni);
		int r = st_manifest_id(bm, base);
		st_manifest_free(bm);
		if (r < 0)
			goto out;
	}
	if (layer_entries(&in, &layer) < 0)
		goto out;
	if (!o->scripts && genrootfs(&in, &layer) < 0)
		goto out;
	if (sting_files(&in, &layer, o, res) < 0)
		goto out;
	for (size_t i = 0; i < n_profile; i++)
		layer_put(&in, &layer, &profile[i]);
	lm = st_manifest_new(ST_KIND_LAYER);
	{
		const char *f1[1] = {"scripts"};
		st_manifest_add_meta(lm, "kind", f1, 1);
		f1[0] = base;
		st_manifest_add_meta(lm, "base", f1, 1);
	}
	for (size_t i = 0; i < layer.cap; i++)
		if (layer.keys[i])
			st_manifest_add(lm, layer.vals[i]);
	st_manifest_sort(lm);
	char layer_id[65];
	if (st_store_put_manifest(st, lm, layer_id) < 0)
		goto out;
	int64_t t_end_scripts = st_mono_ns();
	a->scripts = in.n_scripts;
	a->triggers = in.n_trig;
	a->failed = in.n_failed;
	a->scripts_us = (t_end_scripts - t_scripts) / 1000;

	if (st_tree_apply(in.uni, lm) < 0)
		goto out;
	tm = st_tree_manifest(in.uni);
	char tree_id[65];
	if (st_store_put_manifest(st, tm, tree_id) < 0)
		goto out;
	for (size_t i = 0; i < tm->n_ent; i++)
		if (tm->ent[i].type == ST_ENT_FILE)
			a->size += tm->ent[i].size;
	refs = st_xcalloc(res->nchanges + n_nix + 1, sizeof *refs);
	char **labels = st_xcalloc(res->nchanges + 1, sizeof *labels);
	for (size_t i = 0; i < res->nchanges; i++) {
		labels[i] = st_arena_strndup(in.arena, in.pkgs[i]->label, strlen(in.pkgs[i]->label));
		refs[i] = (st_pkgref){pkg_ids[i], labels[i]};
	}
	free(labels);
	for (size_t i = 0; i < n_nix; i++)
		refs[res->nchanges + i] = nix_pkgs[i];
	st_env e = *env;
	e.pkgs = refs;
	e.n_pkgs = res->nchanges + n_nix;
	e.layer = layer_id;
	e.tree = tree_id;
	if (st_store_put_env(st, &e, a->env_id) < 0)
		goto out;
	st_env_build_key(&e, a->build_key);
	{
		st_buf k = {0};
		st_buf_printf(&k, "build-%s", a->build_key);
		int r = st_store_set_key(st, k.p, a->env_id);
		st_buf_free(&k);
		if (r < 0)
			goto out;
	}
	if (in.log >= 0) {
		close(in.log);
		in.log = -1;
		if (st_store_publish_log(st, a->env_id, in.log_path) < 0)
			goto out;
	}
	a->entries = (int)tm->n_ent;
	a->tree_us = (st_mono_ns() - t_end_scripts) / 1000;
	ret = 0;
out:
	installer_close(&in);
	free(refs);
	st_manifest_free(lm);
	st_manifest_free(tm);
	for (size_t i = 0; i < res->nchanges + n_nix; i++)
		st_manifest_free(mans[i]);
	free(mans);
	for (size_t i = 0; i < in.n_pkgs; i++) {
		inst_pkg *p = in.pkgs[i];
		free(p->replaces);
		free(p->triggers);
		for (size_t d = 0; d < p->n_diris; d++)
			free(p->diris[d]->files);
		free(p->diris);
		free(p->won);
		alp_map_free(&p->dir_index);
		alp_map_free(&p->entries);
	}
	free(in.pkgs);
	free(in.created);
	free(in.pending);
	for (size_t i = 0; i < in.n_farms; i++)
		free(in.farms[i]);
	free(in.farms);
	free(in.upper);
	free(in.work);
	free(in.log_path);
	alp_map_free(&in.files);
	alp_map_free(&in.dir_own);
	alp_map_free(&in.dir_seen);
	alp_map_free(&in.users);
	alp_map_free(&in.groups);
	alp_map_free(&layer);
	st_tree_free(in.uni);
	st_arena_free(in.arena);
	return ret;
}
