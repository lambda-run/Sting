/* apk_test.c - `sting __apk-test FILE`: one test of apk-tools v3.0.8
 * test/solver.sh run as `apk --allow-untrusted --simulate --root-tmpfs=no
 * [--no-cache] ARGS` with the applets add, del, fix and upgrade
 * (src/app_{add,del,fix,upgrade}.c) and apk_db_open's loading order; port
 * of go/env/alpine/apktest.go and go/cmd/sting/cmd_apk.go. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include "apk_internal.h"
#include "cmd.h"

/* ---- paths (Go path/filepath semantics) ---- */

/* filepath.Clean, malloc'd. */
static char *path_clean(const char *p)
{
	size_t n = strlen(p);
	if (n == 0)
		return st_xstrndup(".", 1);
	bool rooted = p[0] == '/';
	char *out = st_xmalloc(n + 2);
	size_t w = 0, r = 0, dotdot = 0;
	if (rooted) {
		out[w++] = '/';
		r = 1;
		dotdot = 1;
	}
	while (r < n) {
		if (p[r] == '/') {
			r++;
		} else if (p[r] == '.' && (r + 1 == n || p[r + 1] == '/')) {
			r++;
		} else if (p[r] == '.' && p[r + 1] == '.' && (r + 2 == n || p[r + 2] == '/')) {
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
	if (w == 0)
		out[w++] = '.';
	out[w] = '\0';
	return out;
}

static char *path_join(const char *a, const char *b)
{
	st_buf j = {0};
	if (*a) {
		st_buf_puts(&j, a);
		if (*b)
			st_buf_putc(&j, '/');
	}
	st_buf_puts(&j, b);
	char *r = path_clean(j.p ? j.p : "");
	st_buf_free(&j);
	return r;
}

/* Go's syscall.Errno text: strerror with a lower-case first letter. */
static void sys_error_text(int err, st_buf *out)
{
	const char *s = strerror(err);
	if (*s >= 'A' && *s <= 'Z' && !(s[1] >= 'A' && s[1] <= 'Z')) {
		st_buf_putc(out, (char)(*s - 'A' + 'a'));
		s++;
	}
	st_buf_puts(out, s);
}

static int read_file(const char *path, st_buf *out)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return errno;
	char chunk[65536];
	size_t r;
	while ((r = fread(chunk, 1, sizeof chunk, f)) > 0)
		st_buf_put(out, chunk, r);
	int e = ferror(f) ? (errno ? errno : EIO) : 0;
	fclose(f);
	return e;
}

/* ---- the test file ---- */

struct repo_spec {
	char *tag, *file;
};

struct test_spec {
	char **args;
	size_t nargs;
	char *world; /* NULL: no @WORLD */
	char *installed, *cache;
	struct repo_spec *repos;
	size_t nrepos;
};

static void spec_free(struct test_spec *s)
{
	for (size_t i = 0; i < s->nargs; i++)
		free(s->args[i]);
	free(s->args);
	free(s->world);
	free(s->installed);
	free(s->cache);
	for (size_t i = 0; i < s->nrepos; i++) {
		free(s->repos[i].tag);
		free(s->repos[i].file);
	}
	free(s->repos);
}

static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r'; }

/* strings.Fields: appends malloc'd words. */
static void fields(const char *s, size_t n, char ***v, size_t *cnt)
{
	size_t i = 0;
	while (i < n) {
		while (i < n && is_space(s[i]))
			i++;
		size_t st = i;
		while (i < n && !is_space(s[i]))
			i++;
		if (i > st) {
			*v = st_xrealloc(*v, (*cnt + 1) * sizeof **v);
			(*v)[(*cnt)++] = st_xstrndup(s + st, i - st);
		}
	}
}

static bool has_prefix(const char *s, size_t n, const char *pre)
{
	size_t k = strlen(pre);
	return n >= k && !memcmp(s, pre, k);
}

/* Returns 0 or sets *msg (malloc'd harness error). */
static int readable(const char *file, size_t line_no, const char *dir, const char *rel, size_t reln, char **out,
		    st_buf *msg)
{
	char *r = st_xstrndup(rel, reln);
	char *p = path_join(dir, r);
	free(r);
	st_buf data = {0};
	int e = read_file(p, &data);
	st_buf_free(&data);
	if (e) {
		st_buf_printf(msg, "%s:%zu: ", file, line_no);
		sys_error_text(e, msg);
		free(p);
		return -1;
	}
	*out = p;
	return 0;
}

static int parse_test(const char *file, struct test_spec *spec, st_buf *msg)
{
	memset(spec, 0, sizeof *spec);
	st_buf data = {0};
	int e = read_file(file, &data);
	if (e) {
		st_buf_printf(msg, "%s:0: ", file);
		sys_error_text(e, msg);
		st_buf_free(&data);
		return -1;
	}
	/* filepath.Dir then filepath.Abs. */
	const char *slash = strrchr(file, '/');
	char *d = slash ? st_xstrndup(file, (size_t)(slash - file + 1)) : st_xstrndup("", 0);
	char *dir = path_clean(d);
	free(d);
	if (dir[0] != '/') {
		char cwd[4096];
		if (getcwd(cwd, sizeof cwd)) {
			char *abs = path_join(cwd, dir);
			free(dir);
			dir = abs;
		}
	}
	st_buf arg_text = {0};
	bool run_found = false;
	size_t len = data.n;
	const char *text = data.p ? data.p : "";
	if (len && text[len - 1] == '\n')
		len--;
	int rc = 0;
	size_t line_no = 0;
	for (const char *p = text, *end = text + len;;) {
		const char *nl = memchr(p, '\n', (size_t)(end - p));
		size_t n = nl ? (size_t)(nl - p) : (size_t)(end - p);
		line_no++;
		const char *sp = memchr(p, ' ', n);
		const char *rest = sp ? sp + 1 : p + n;
		size_t restn = (size_t)(p + n - rest);
		char *path = NULL;
		if (has_prefix(p, n, "@ARGS ")) {
			st_buf_putc(&arg_text, ' ');
			st_buf_put(&arg_text, rest, restn);
			run_found = true;
		} else if (has_prefix(p, n, "@WORLD ")) {
			char **w = NULL;
			size_t nw = 0;
			fields(rest, restn, &w, &nw);
			st_buf wb = {0};
			for (size_t i = 0; i < nw; i++) {
				if (i)
					st_buf_putc(&wb, '\n');
				st_buf_puts(&wb, w[i]);
				free(w[i]);
			}
			free(w);
			if (wb.n)
				st_buf_putc(&wb, '\n');
			free(spec->world);
			spec->world = wb.p ? wb.p : st_xstrndup("", 0);
		} else if (has_prefix(p, n, "@INSTALLED ")) {
			if (readable(file, line_no, dir, rest, restn, &path, msg) < 0) {
				rc = -1;
				break;
			}
			free(spec->installed);
			spec->installed = path;
		} else if (has_prefix(p, n, "@REPO @")) {
			const char *sp1 = memchr(rest, ' ', restn);
			const char *repo = sp1 ? sp1 + 1 : rest;
			size_t repon = (size_t)(rest + restn - repo);
			const char *last = NULL;
			for (size_t i = restn; i-- > 0;)
				if (rest[i] == ' ') {
					last = rest + i;
					break;
				}
			size_t tagn = last ? (size_t)(last - rest) : restn;
			if (readable(file, line_no, dir, repo, repon, &path, msg) < 0) {
				rc = -1;
				break;
			}
			spec->repos = st_xrealloc(spec->repos, (spec->nrepos + 1) * sizeof *spec->repos);
			spec->repos[spec->nrepos++] = (struct repo_spec){st_xstrndup(rest, tagn), path};
		} else if (has_prefix(p, n, "@REPO ")) {
			if (readable(file, line_no, dir, rest, restn, &path, msg) < 0) {
				rc = -1;
				break;
			}
			spec->repos = st_xrealloc(spec->repos, (spec->nrepos + 1) * sizeof *spec->repos);
			spec->repos[spec->nrepos++] = (struct repo_spec){st_xstrndup("", 0), path};
		} else if (has_prefix(p, n, "@CACHE ")) {
			if (readable(file, line_no, dir, rest, restn, &path, msg) < 0) {
				rc = -1;
				break;
			}
			free(spec->cache);
			spec->cache = path;
		} else if (n == 7 && !memcmp(p, "@EXPECT", 7)) {
		} else if (n > 0 && p[0] == '@') {
			st_buf_printf(msg, "%s:%zu: invalid spec: %.*s", file, line_no, (int)n, p);
			rc = -1;
			break;
		}
		if (!nl)
			break;
		p = nl + 1;
	}
	if (rc == 0 && !run_found) {
		st_buf_printf(msg, "%s:0: no @ARGS line", file);
		rc = -1;
	}
	if (rc == 0)
		fields(arg_text.p ? arg_text.p : "", arg_text.n, &spec->args, &spec->nargs);
	st_buf_free(&arg_text);
	st_buf_free(&data);
	free(dir);
	return rc;
}

/* ---- options ---- */

struct apk_opts {
	const char *applet;
	const char **args;
	size_t nargs;
	int verbosity;
	bool no_cache, no_network, root_tmpfs, force_broken_world;
	const char **preupgrade_deps;
	size_t npreupgrade;
	const char *virtpkg;
	bool has_virtpkg;
	uint16_t solver_flags;
	bool fix_depends, preupgrade_only, ignore, prune;
};

static void opts_free(struct apk_opts *o)
{
	free(o->args);
	free(o->preupgrade_deps);
}

static bool is_applet(const char *a)
{
	return !strcmp(a, "add") || !strcmp(a, "del") || !strcmp(a, "fix") || !strcmp(a, "upgrade");
}

static int unsupported(st_buf *msg, const char *a)
{
	st_buf_printf(msg, "unsupported option %s", a);
	return -1;
}

static void push_str(const char ***v, size_t *n, const char *s)
{
	*v = st_xrealloc(*v, (*n + 1) * sizeof **v);
	(*v)[(*n)++] = s;
}

static int parse_args(char **argv, size_t argc, struct apk_opts *o, st_buf *msg)
{
	memset(o, 0, sizeof *o);
	o->verbosity = 1;
	for (size_t i = 0; i < argc; i++) {
		const char *a = argv[i];
		if (!strcmp(a, "--preupgrade-depends") || !strcmp(a, "-t") || !strcmp(a, "--virtual")) {
			i++;
			continue;
		}
		if (a[0] == '-' && a[1])
			continue;
		if (is_applet(a)) {
			o->applet = a;
			break;
		}
	}
	if (!o->applet) {
		st_buf j = {0};
		for (size_t i = 0; i < argc; i++) {
			if (i)
				st_buf_putc(&j, ' ');
			st_buf_puts(&j, argv[i]);
		}
		unsupported(msg, j.p ? j.p : "");
		st_buf_free(&j);
		return -1;
	}
	const char *ap = o->applet;
	bool add = !strcmp(ap, "add"), fix = !strcmp(ap, "fix"), upg = !strcmp(ap, "upgrade");
	bool applet_seen = false;
	for (size_t i = 0; i < argc; i++) {
		const char *a = argv[i];
#define NEXT(dst)                                       \
	do {                                            \
		if (i + 1 >= argc)                      \
			return unsupported(msg, a);     \
		dst = argv[++i];                        \
	} while (0)
		if (a[0] != '-' || !a[1]) {
			if (!applet_seen && !strcmp(a, ap)) {
				applet_seen = true;
				continue;
			}
			push_str(&o->args, &o->nargs, a);
			continue;
		}
		if (a[1] == '-') {
			const char *key = a + 2;
			const char *eq = strchr(key, '=');
			size_t kn = eq ? (size_t)(eq - key) : strlen(key);
			char k[64];
			if (kn >= sizeof k)
				return unsupported(msg, a);
			memcpy(k, key, kn);
			k[kn] = '\0';
			if (eq && strcmp(k, "root-tmpfs"))
				return unsupported(msg, a);
			if (!strcmp(k, "allow-untrusted") || !strcmp(k, "simulate")) {
			} else if (!strcmp(k, "root-tmpfs")) {
				const char *val = eq ? eq + 1 : "";
				if (!strcmp(val, "yes"))
					o->root_tmpfs = true;
				else if (!strcmp(val, "no"))
					o->root_tmpfs = false;
				else
					return unsupported(msg, a);
			} else if (!strcmp(k, "no-cache")) {
				o->no_cache = true;
			} else if (!strcmp(k, "no-network")) {
				o->no_network = true;
			} else if (!strcmp(k, "force-broken-world")) {
				o->force_broken_world = true;
			} else if (!strcmp(k, "verbose")) {
				o->verbosity++;
			} else if (!strcmp(k, "preupgrade-depends")) {
				const char *v;
				NEXT(v);
				push_str(&o->preupgrade_deps, &o->npreupgrade, v);
			} else if ((add || upg) && !strcmp(k, "latest")) {
				o->solver_flags |= APK_SOLVERF_LATEST;
			} else if ((add || fix) && !strcmp(k, "upgrade")) {
				o->solver_flags |= APK_SOLVERF_UPGRADE;
			} else if (add && !strcmp(k, "virtual")) {
				NEXT(o->virtpkg);
				o->has_virtpkg = true;
			} else if (fix && !strcmp(k, "depends")) {
				o->fix_depends = true;
			} else if (upg && !strcmp(k, "available")) {
				o->solver_flags |= APK_SOLVERF_AVAILABLE;
			} else if (upg && !strcmp(k, "ignore")) {
				o->ignore = true;
			} else if (upg && (!strcmp(k, "preupgrade-only") || !strcmp(k, "self-upgrade-only"))) {
				o->preupgrade_only = true;
			} else if (upg && !strcmp(k, "prune")) {
				o->prune = true;
			} else {
				return unsupported(msg, a);
			}
			continue;
		}
		size_t al = strlen(a);
		for (size_t j = 1; j < al; j++) {
			char c = a[j];
			if (c == 'v') {
				o->verbosity++;
			} else if (c == 't' && add) {
				if (j + 1 < al)
					o->virtpkg = a + j + 1;
				else
					NEXT(o->virtpkg);
				o->has_virtpkg = true;
				j = al;
			} else if (c == 'a' && upg) {
				o->solver_flags |= APK_SOLVERF_AVAILABLE;
			} else if (c == 'l' && (add || upg)) {
				o->solver_flags |= APK_SOLVERF_LATEST;
			} else if (c == 'u' && (add || fix)) {
				o->solver_flags |= APK_SOLVERF_UPGRADE;
			} else if (c == 'd' && fix) {
				o->fix_depends = true;
			} else {
				return unsupported(msg, a);
			}
		}
#undef NEXT
	}
	return 0;
}

/* HostArch: apk's default architecture for this build (Go GOARCH names
 * beyond x86_64 and aarch64). */
static const char *host_arch(void)
{
#if defined(__x86_64__)
	return "x86_64";
#elif defined(__aarch64__)
	return "aarch64";
#elif defined(__i386__)
	return "386";
#elif defined(__arm__)
	return "arm";
#elif defined(__riscv) && __riscv_xlen == 64
	return "riscv64";
#elif defined(__powerpc64__) && defined(__LITTLE_ENDIAN__)
	return "ppc64le";
#elif defined(__s390x__)
	return "s390x";
#elif defined(__loongarch64)
	return "loong64";
#else
	return "unknown";
#endif
}

/* ---- database open ---- */

static int fdb_read_file(st_apk_db *db, const char *path, int repo)
{
	st_buf b = {0};
	if (path)
		read_file(path, &b); /* unreadable reads as empty, like Go's readText */
	int r = apk_db_fdb_read(db, b.p ? b.p : "", b.n, repo, 0);
	st_buf_free(&b);
	return r;
}

static st_apk_db *open_db(struct test_spec *spec, struct apk_opts *o, apk_out *out, int *err)
{
	st_apk_db *db = st_apk_db_new(host_arch());
	db->permanent = !o->root_tmpfs;
	db->force_broken_world = o->force_broken_world;
	db->cache_active = !o->no_cache;
	const char *world = spec->world ? spec->world : "";
	size_t wn = strlen(world);
	while (wn && is_space(world[wn - 1]))
		wn--;
	int r = apk_pull_deps(db, (apk_blob){world, wn}, &db->world, true);
	if (r == 0) {
		r = fdb_read_file(db, spec->installed, APK_REPO_DB_INSTALLED);
		if (r == ST_APK_ETOOOLD) {
			apk_err(out, "This apk-tools is too old to handle installed packages");
			r = ST_APK_EV2DB;
		}
	}
	if (r != 0) {
		apk_err(out, "Unable to read database: %s", st_apk_strerror(r));
		*err = r;
		st_apk_db_free(db);
		return NULL;
	}
	if (!db->permanent && db->cache_active && spec->cache)
		fdb_read_file(db, spec->cache, APK_REPO_CACHE_INSTALLED);
	for (size_t k = 0; k < spec->nrepos; k++) {
		st_buf url = {0};
		st_buf_printf(&url, "test:/%s.tar.gz", spec->repos[k].file);
		int i = st_apk_db_add_repo(db, url.p, spec->repos[k].tag, true);
		st_buf_free(&url);
		if (i < 0)
			continue;
		int e = fdb_read_file(db, spec->repos[k].file, i);
		if (e != 0) {
			apk_warn(out, "fetching %s: %s", db->repos[i].url, st_apk_strerror(e));
			continue;
		}
		apk_db_open_repository(db, i, !o->no_network);
	}
	st_apk_lines w = st_apk_db_finish_open(db);
	for (size_t i = 0; i < w.n; i++)
		apk_warn(out, "%s", w.v[i]);
	st_apk_lines_free(&w);
	return db;
}

static struct apk_dep_vec copy_deps(st_apk_db *db, const struct apk_dep_vec *src)
{
	struct apk_dep_vec v = {0};
	for (size_t i = 0; i < src->n; i++)
		apk_dep_vec_push(db, &v, &src->v[i]);
	return v;
}

static bool non_repository_check(st_apk_db *db, apk_out *out)
{
	if (db->cache_active || db->permanent)
		return false;
	apk_err(out, "You tried to add a non-repository package to system, "
		     "but it would be lost on next reboot. Enable package caching "
		     "(apk cache --help) or use --force-non-repository "
		     "if you know what you are doing.");
	return true;
}

/* A stand-in for apk's SHA-1 of "<pid>\0<name>\0<version>": a 20-byte
 * identity unique to this virtual package (never printed). */
static void virt_identity(const char *name, const char *version, uint8_t out[20])
{
	st_buf b = {0};
	st_buf_printf(&b, "%d", (int)getpid());
	st_buf_putc(&b, '\0');
	st_buf_puts(&b, name);
	st_buf_putc(&b, '\0');
	st_buf_puts(&b, version);
	for (uint32_t k = 0; k < 5; k++) {
		uint32_t h = st_apk_murmur3(b.p, b.n, 0x9747b28cu + k * 0x01000193u);
		memcpy(out + 4 * k, &h, 4);
	}
	st_buf_free(&b);
}

static int add_main(st_apk_db *db, struct apk_opts *o, apk_out *out)
{
	struct apk_dep_vec world = copy_deps(db, &db->world);
	struct apk_tmpl virtpkg;
	st_apk_dep virtdep = {0};
	memset(&virtpkg, 0, sizeof virtpkg);
	if (o->has_virtpkg) {
		st_apk_dep dep;
		apk_blob b = apk_blob_str(o->virtpkg);
		bool ok = apk_pull_dep(db, &b, true, &dep);
		bool bad = !ok || apk_dep_conflict(&dep) || dep.broken;
		if (!bad) {
			if (dep.name->name[0] != '.' && non_repository_check(db, out))
				return -1;
			switch (dep.op) {
			case ST_APK_DEPMASK_ANY:
				if (*dep.version) {
					bad = true;
					break;
				}
				dep.op = ST_APK_VERSION_EQUAL;
				{
					char tb[32];
					time_t now = time(NULL);
					struct tm tm;
					gmtime_r(&now, &tm);
					strftime(tb, sizeof tb, "%Y%m%d.%H%M%S", &tm);
					dep.version = apk_db_strdup(db, tb, strlen(tb));
				}
				break;
			case ST_APK_VERSION_EQUAL:
				bad = !*dep.version;
				break;
			default:
				bad = true;
			}
		}
		if (bad) {
			apk_err(out, "%s: bad package specifier", o->virtpkg);
			return -1;
		}
		virtdep = dep;
		apk_pkg_tmpl_reset(&virtpkg.pkg, 0);
		virtpkg.pkg.name = dep.name;
		virtpkg.pkg.version = dep.version;
		virtpkg.pkg.description = "virtual meta package";
		virtpkg.pkg.arch = "noarch";
		virtpkg.pkg.cached = true;
		virtpkg.has_name = virtpkg.has_version = true;
		virtpkg.pkg.id.alg = ST_APK_DIGEST_SHA1;
		virtpkg.pkg.id.len = 20;
		virt_identity(dep.name->name, dep.version, virtpkg.pkg.id.data);
		if (o->nargs == 0)
			apk_warn(out, "creating empty virtual package");
	}
	for (size_t k = 0; k < o->nargs; k++) {
		const char *arg = o->args[k];
		st_apk_dep dep;
		if (!st_apk_db_parse_dep(db, arg, !o->has_virtpkg, &dep)) {
			if (o->has_virtpkg)
				apk_err(out, "'%s' is not a valid %s dependency, format is %s", arg, "package",
					"name([<>~=]version)");
			else
				apk_err(out, "'%s' is not a valid %s dependency, format is %s", arg, "world",
					"name(@tag)([<>~=]version)");
			return -1;
		}
		if (o->has_virtpkg) {
			apk_deps_add(db, &virtpkg.pkg.depends, &dep);
		} else {
			apk_deps_add(db, &world, &dep);
			apk_solver_set_name_flags(dep.name, o->solver_flags, o->solver_flags);
		}
	}
	if (o->has_virtpkg) {
		apk_db_pkg_add(db, &virtpkg);
		apk_deps_add(db, &world, &virtdep);
		apk_solver_set_name_flags(virtdep.name, o->solver_flags, o->solver_flags);
	}
	return apk_solver_commit(db, out, 0, world.v, world.n);
}

enum { NAME_WAS_WORLD_CONFLICT = 1, NAME_IS_WORLD_DEPENDENCY = 2 };

struct not_deleted_ctx {
	st_apk_db *db;
	apk_out *out;
	struct apk_indent ind;
	st_apk_name *name;
	uint32_t matches;
	bool header, verbose;
};

static void print_not_deleted_pkg(struct not_deleted_ctx *ctx, st_apk_pkg *pkg0);

static void not_deleted_cb(void *c, st_apk_pkg *p, st_apk_dep *d, st_apk_pkg *m)
{
	print_not_deleted_pkg(c, p);
}

static void print_not_deleted_pkg(struct not_deleted_ctx *ctx, st_apk_pkg *pkg0)
{
	if (!ctx->header) {
		apk_msg(ctx->out, "World updated, but the following packages are not removed due to:");
		ctx->header = true;
	}
	if (ctx->ind.indent == 0) {
		st_buf g = {0};
		st_buf_printf(&g, "  %s:", ctx->name->name);
		apk_indent_group(&ctx->ind, 0, g.p);
		st_buf_free(&g);
	}
	if (pkg0->name->state_int & NAME_IS_WORLD_DEPENDENCY)
		apk_indent_item(&ctx->ind, pkg0->name->name, pkg0->name->len);
	for (size_t k = 0; k < pkg0->provides.n; k++) {
		st_apk_dep *d = &pkg0->provides.v[k];
		if (!(d->name->state_int & NAME_IS_WORLD_DEPENDENCY))
			continue;
		apk_indent_item(&ctx->ind, d->name->name, d->name->len);
	}
	apk_pkg_foreach_reverse_dependency(pkg0, ctx->matches, not_deleted_cb, ctx);
	for (size_t k = 0; k < pkg0->install_if.n; k++) {
		st_apk_dep *d = &pkg0->install_if.v[k];
		for (uint32_t j = 0; j < d->name->providers.n; j++) {
			st_apk_pkg *p = d->name->providers.v[j].pkg;
			if (!p->marked)
				continue;
			if (apk_pkg_match_genid(p, ctx->matches))
				continue;
			if (!ctx->verbose && !(p->name->state_int & NAME_IS_WORLD_DEPENDENCY))
				continue;
			print_not_deleted_pkg(ctx, p);
		}
	}
}

static int del_main(st_apk_db *db, struct apk_opts *o, apk_out *out)
{
	struct apk_dep_vec orig = copy_deps(db, &db->world);
	struct apk_dep_vec world = copy_deps(db, &db->world);
	int errors = 0;
	for (size_t k = 0; k < o->nargs; k++) {
		st_apk_name *name = apk_db_query_name(db, o->args[k], strlen(o->args[k]));
		if (!name) {
			apk_err(out, "No such package: %s", o->args[k]);
			errors++;
			continue;
		}
		st_apk_pkg *pkg = apk_pkg_get_installed(name);
		if (pkg) {
			apk_deps_del(&world, pkg->name);
			apk_solver_set_name_flags(pkg->name, APK_SOLVERF_REMOVE, 0);
		} else {
			apk_deps_del(&world, name);
		}
	}
	if (errors)
		return errors;
	struct apk_changeset cs = {0};
	int r = apk_solver_solve(db, 0, world.v, world.n, &cs);
	if (r) {
		apk_print_errors(db, out, &cs, world.v, world.n);
		apk_changeset_free(&cs);
		return r;
	}
	if (out->verbosity >= 1) {
		struct not_deleted_ctx ctx = {.db = db, .out = out, .verbose = out->verbosity >= 2};
		for (size_t i = 0; i < orig.n; i++)
			if (orig.v[i].op & ST_APK_VERSION_CONFLICT)
				orig.v[i].name->state_int |= NAME_WAS_WORLD_CONFLICT;
		for (size_t i = 0; i < world.n; i++)
			if (!(world.v[i].op & ST_APK_VERSION_CONFLICT))
				world.v[i].name->state_int |= NAME_IS_WORLD_DEPENDENCY;
		for (size_t k = 0; k < cs.n; k++)
			if (cs.v[k].new_pkg)
				cs.v[k].new_pkg->marked = true;
		/* apk_db_foreach_sorted_name over the literal names. */
		st_apk_name **names = st_xmalloc((o->nargs ? o->nargs : 1) * sizeof *names);
		size_t nn = 0;
		for (size_t k = 0; k < o->nargs; k++) {
			st_apk_name *n = apk_db_query_name(db, o->args[k], strlen(o->args[k]));
			if (n)
				names[nn++] = n;
		}
		for (size_t i = 1; i < nn; i++)
			for (size_t j = i; j > 0 && apk_name_cmp_display(names[j], names[j - 1]) < 0; j--) {
				st_apk_name *t = names[j];
				names[j] = names[j - 1];
				names[j - 1] = t;
			}
		for (size_t k = 0; k < nn; k++) {
			st_apk_name *name = names[k];
			if (name->state_int & NAME_WAS_WORLD_CONFLICT)
				continue;
			ctx.name = name;
			ctx.matches = apk_foreach_genid(db) | APK_FOREACH_MARKED | APK_DEP_SATISFIES;
			ctx.ind = (struct apk_indent){.out = out};
			for (uint32_t j = 0; j < name->providers.n; j++)
				if (name->providers.v[j].pkg->marked)
					print_not_deleted_pkg(&ctx, name->providers.v[j].pkg);
			apk_indent_end(&ctx.ind);
		}
		free(names);
		if (ctx.header)
			st_buf_putc(out->out, '\n');
	}
	r = apk_commit_changeset(db, out, &cs, world.v, world.n);
	apk_changeset_free(&cs);
	return r;
}

static int fix_main(st_apk_db *db, struct apk_opts *o, apk_out *out)
{
	uint16_t flags = o->solver_flags ? o->solver_flags : APK_SOLVERF_REINSTALL;
	uint16_t inh = o->fix_depends ? flags : 0;
	int errors = 0;
	if (o->nargs == 0) {
		for (size_t k = 0; k < db->ninstalled; k++) {
			struct apk_ipkg *ip = db->installed[k];
			if (ip->broken_files || ip->broken_script)
				apk_solver_set_name_flags(ip->pkg->name, flags, inh);
		}
	} else {
		for (size_t k = 0; k < o->nargs; k++) {
			st_apk_name *name = apk_db_query_name(db, o->args[k], strlen(o->args[k]));
			if (!name) {
				apk_err(out, "Package '%s' not found", o->args[k]);
				errors++;
				continue;
			}
			apk_solver_set_name_flags(name, flags, inh);
		}
	}
	if (errors)
		return errors;
	return apk_solver_commit(db, out, 0, db->world.v, db->world.n);
}

/* get_owner of src/query.c. */
static st_apk_pkg *file_owner(st_apk_db *db, const char *path)
{
	if (*path == '/')
		path++;
	size_t n = strlen(path);
	while (n && path[n - 1] == '/')
		n--;
	struct apk_ipkg *ip = apk_strmap_get(&db->dir_owners, path, n);
	if (!ip)
		ip = apk_strmap_get(&db->files, path, n);
	return ip ? ip->pkg : NULL;
}

static int do_preupgrade(st_apk_db *db, struct apk_opts *o, apk_out *out, uint16_t solver_flags)
{
	struct apk_dep_vec deps = {0};
	st_apk_pkg *owner = file_owner(db, "/proc/self/exe");
	if (!owner) {
		char target[4096];
		ssize_t n = readlink("/proc/self/exe", target, sizeof target - 1);
		if (n > 0) {
			target[n] = '\0';
			if (target[0] == '/')
				owner = file_owner(db, target);
		}
	}
	if (owner) {
		st_apk_dep d = {.name = owner->name, .version = "", .op = ST_APK_DEPMASK_ANY};
		apk_deps_add(db, &deps, &d);
	}
	for (size_t k = 0; k < o->npreupgrade; k++) {
		bool warn = false;
		apk_blob b = apk_blob_str(o->preupgrade_deps[k]);
		while (b.n > 0) {
			st_apk_dep dep;
			bool ok = apk_pull_dep(db, &b, false, &dep);
			if (!ok)
				b.n = 0;
			if (ok && dep.name)
				apk_deps_add(db, &deps, &dep);
			else
				warn = true;
		}
		if (warn)
			apk_warn(out, "Ignored invalid preupgrade dependencies from: %s", o->preupgrade_deps[k]);
	}
	int r = 0;
	for (size_t i = 0; i < deps.n; i++) {
		st_apk_dep *dep = &deps.v[i];
		st_apk_name *name = dep->name;
		st_apk_pkg *pkg = apk_pkg_get_installed(name);
		if (!apk_dep_is_materialized(dep, pkg) || !pkg)
			continue;
		for (uint32_t j = 0; j < name->providers.n; j++) {
			st_apk_pkg *p0 = name->providers.v[j].pkg;
			if (p0->repos == 0)
				continue;
			if (!st_apk_version_match(p0->version, ST_APK_VERSION_GREATER, pkg->version))
				continue;
			apk_solver_set_name_flags(name, solver_flags, 0);
			r = 1;
			break;
		}
	}
	if (r == 0)
		return 0;
	db->performing_preupgrade = true;
	struct apk_changeset cs = {0};
	int ret = 0;
	if (apk_solver_solve(db, 0, db->world.v, db->world.n, &cs) != 0) {
		apk_warn(out, "Failed to perform initial preupgrade, continuing with a full upgrade.");
	} else if (cs.num_total_changes == 0) {
	} else if (!o->preupgrade_only) {
		apk_warn(out, "This simulation might not reliable as a preupgrade is available.");
	} else {
		db->performing_preupgrade = false;
		apk_msg(out, "Preupgrading:");
		ret = apk_commit_changeset(db, out, &cs, db->world.v, db->world.n);
	}
	db->performing_preupgrade = false;
	apk_changeset_free(&cs);
	return ret;
}

static int upgrade_main(st_apk_db *db, struct apk_opts *o, apk_out *out)
{
	if (apk_db_check_world(db, out, db->world.v, db->world.n)) {
		apk_err(out, "Not continuing with upgrade due to missing repository tags.");
		return -1;
	}
	uint16_t solver_flags = APK_SOLVERF_UPGRADE | o->solver_flags;
	if (o->preupgrade_only && o->nargs == 0) {
		int r = do_preupgrade(db, o, out, solver_flags);
		if (r)
			return r;
	}
	if (o->preupgrade_only)
		return 0;
	struct apk_dep_vec world = db->world;
	if (o->prune || (solver_flags & APK_SOLVERF_AVAILABLE)) {
		world = copy_deps(db, &db->world);
		if (solver_flags & APK_SOLVERF_AVAILABLE) {
			for (size_t i = 0; i < world.n; i++) {
				if (world.v[i].op == ST_APK_DEPMASK_CHECKSUM) {
					world.v[i].op = ST_APK_DEPMASK_ANY;
					world.v[i].version = "";
				}
			}
		}
		if (o->prune) {
			size_t j = 0;
			for (size_t i = 0; i < world.n; i++) {
				st_apk_name *n = world.v[i].name;
				for (uint32_t k = 0; k < n->providers.n; k++) {
					if (apk_pkg_available(db, n->providers.v[k].pkg)) {
						world.v[j++] = world.v[i];
						break;
					}
				}
			}
			world.n = j;
		}
	}
	if (o->nargs > 0) {
		if (!o->ignore)
			solver_flags &= (uint16_t)~APK_SOLVERF_UPGRADE;
		int errors = 0;
		for (size_t k = 0; k < o->nargs; k++) {
			st_apk_name *name = apk_db_query_name(db, o->args[k], strlen(o->args[k]));
			if (!name) {
				apk_err(out, "Package '%s' not found", o->args[k]);
				errors++;
				continue;
			}
			apk_solver_set_name_flags(name, o->ignore ? APK_SOLVERF_INSTALLED : APK_SOLVERF_UPGRADE, 0);
		}
		if (errors)
			return errors;
	}
	return apk_solver_commit(db, out, solver_flags, world.v, world.n);
}

/* RunApkTest: 0 ok, 1 apk failed, -1 harness error in msg. */
static int run_apk_test(const char *file, st_buf *outbuf, st_buf *msg)
{
	struct test_spec spec;
	if (parse_test(file, &spec, msg) < 0) {
		spec_free(&spec);
		return -1;
	}
	char **argv = NULL;
	size_t argc = 0;
	static char a0[] = "--allow-untrusted", a1[] = "--simulate", a2[] = "--root-tmpfs=no", a3[] = "--no-cache";
	argv = st_xmalloc((spec.nargs + 4) * sizeof *argv);
	argv[argc++] = a0;
	argv[argc++] = a1;
	argv[argc++] = a2;
	if (!spec.cache)
		argv[argc++] = a3;
	for (size_t i = 0; i < spec.nargs; i++)
		argv[argc++] = spec.args[i];
	struct apk_opts o;
	int rc;
	if (parse_args(argv, argc, &o, msg) < 0) {
		rc = -1;
		goto out;
	}
	apk_out out = {.verbosity = o.verbosity, .out = outbuf, .err = outbuf, .width = 50};
	int err = 0;
	st_apk_db *db = open_db(&spec, &o, &out, &err);
	int r;
	if (!db) {
		apk_err(&out, "Failed to open apk database: %s", st_apk_strerror(err));
		r = 1;
	} else {
		if (!strcmp(o.applet, "add"))
			r = add_main(db, &o, &out);
		else if (!strcmp(o.applet, "del"))
			r = del_main(db, &o, &out);
		else if (!strcmp(o.applet, "fix"))
			r = fix_main(db, &o, &out);
		else
			r = upgrade_main(db, &o, &out);
		st_apk_db_free(db);
	}
	rc = r == 0 ? 0 : 1;
out:
	opts_free(&o);
	free(argv);
	spec_free(&spec);
	return rc;
}

int st_apk_test_main(const char *file)
{
	st_buf out = {0}, msg = {0};
	int r = run_apk_test(file, &out, &msg);
	if (r < 0) {
		fprintf(stderr, "sting: __apk-test: %s\n", msg.p ? msg.p : "");
		st_buf_free(&out);
		st_buf_free(&msg);
		return 2;
	}
	int code = r;
	if (out.n && fwrite(out.p, 1, out.n, stdout) != out.n)
		code = -2;
	if (fflush(stdout) != 0)
		code = -2;
	if (code == -2) {
		fprintf(stderr, "sting: __apk-test: %s\n", strerror(errno));
		code = 2;
	}
	st_buf_free(&out);
	st_buf_free(&msg);
	return code;
}

int cmd_apk_test(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "sting: usage: sting __apk-test FILE\n");
		return 2;
	}
	return st_apk_test_main(argv[1]);
}

int cmd_apk_version(int argc, char **argv)
{
	if (argc != 1) {
		fprintf(stderr, "sting: usage: sting __apk-version < version.data\n");
		return 2;
	}
	return st_apk_version_main();
}
