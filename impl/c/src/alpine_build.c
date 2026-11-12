/* alpine_build.c - the build pipeline of spec/env.md section 7: index,
 * resolve, fetch, verify, extract, nix, scripts, tree, ref, materialize,
 * persist, and the report; the world (3.5); Ensure for sessions (8.4);
 * re-fetching missing objects of Alpine packages (2.8). */
#include "alpine_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#include "sting/config.h"
#include "sting/fetch.h"
#include "sting/nix.h"

/* ---- options ---- */

typedef struct {
	const char *arch, *alpine, *mirror;
	const char *const *repositories;
	size_t n_repositories;
	const char *const *packages;
	size_t n_packages;
	const char *nix_cache;
	const char *const *nix_keys;
	size_t n_nix_keys;
	bool scripts;
	int64_t index_ttl;
} options;

static int options_from(const st_config *c, options *o)
{
	struct utsname u;
	const char *machine = uname(&u) == 0 ? u.machine : "";
#ifdef __APPLE__
	machine = "aarch64"; /* envs run in the aarch64 Linux guest */
#endif
	const char *arch;
	if (st_alpine_arch(machine, &arch) < 0)
		return -1;
	*o = (options){arch,
		       c->env.alpine,
		       c->env.mirror,
		       c->env.repositories.v,
		       c->env.repositories.n,
		       c->env.packages.v,
		       c->env.packages.n,
		       c->env.nix_cache,
		       c->env.nix_keys.v,
		       c->env.nix_keys.n,
		       c->env.scripts,
		       c->env.index_ttl};
	return 0;
}

/* env.index_ttl of the latest build or ensure of this process: how long
 * a re-fetch may use a cached index without a request. */
static _Atomic int64_t last_ttl;

static int refetch(st_store *st, st_tier t, const st_env *env, const st_manifest *m, void *ud);
static pthread_once_t register_once = PTHREAD_ONCE_INIT;

static void register_source(void)
{
	st_store_register_source("alpine", refetch, NULL);
	st_nix_register();
}

void st_alpine_register(void)
{
	pthread_once(&register_once, register_source);
}

/* Like Go's init(): sessions and `env run` load envs (and may re-fetch)
 * without a build having run in the process. */
__attribute__((constructor)) static void register_at_start(void)
{
	st_alpine_register();
}

static char *dup0(const char *s)
{
	return st_xstrndup(s ? s : "", strlen(s ? s : ""));
}

static void remember(const options *o)
{
	st_alpine_register();
	last_ttl = o->index_ttl;
}

/* ---- the report ---- */

typedef struct {
	pthread_mutex_t mu;
	int64_t start, end;
	bool ran;
} span;

static void span_add(span *s, int64_t a, int64_t b)
{
	pthread_mutex_lock(&s->mu);
	if (!s->ran || a < s->start)
		s->start = a;
	if (!s->ran || b > s->end)
		s->end = b;
	s->ran = true;
	pthread_mutex_unlock(&s->mu);
}

static int64_t span_us(const span *s)
{
	return (s->end - s->start) / 1000;
}

typedef struct {
	FILE *w;
	st_buf lines;
} report;

static void rep_line(report *r, const char *name, int64_t us, const char *detail)
{
	char d[ST_FMT_MAX];
	st_buf_printf(&r->lines, "%-12s%10s", name, st_fmtduration(us, d));
	if (detail && *detail)
		st_buf_printf(&r->lines, "  %s", detail);
	st_buf_putc(&r->lines, '\n');
}

static void rep_flush(report *r)
{
	if (r->w && r->lines.n) {
		fwrite(r->lines.p, 1, r->lines.n, r->w);
		fflush(r->w);
	}
	st_buf_free(&r->lines);
}

/* ---- the world (section 3.5) ---- */

typedef struct {
	char **v;
	size_t n;
} strv;

static void strv_push(strv *s, const char *x)
{
	s->v = st_xrealloc(s->v, (s->n + 1) * sizeof *s->v);
	s->v[s->n++] = dup0(x);
}

static void strv_free(strv *s)
{
	for (size_t i = 0; i < s->n; i++)
		free(s->v[i]);
	free(s->v);
	memset(s, 0, sizeof *s);
}

static bool is_nix(const char *s)
{
	return !strncmp(s, "nix:", 4);
}

/* The name part of a world dependency. */
static bool dep_name_is(const char *s, const char *name)
{
	if (*s == '!')
		s++;
	size_t n = strcspn(s, "@<>=~");
	return n == strlen(name) && !memcmp(s, name, n);
}

static int world_of(const char *const *pkgs, size_t np, const char *const *args, size_t na, strv *w)
{
	bool bash = false;
	memset(w, 0, sizeof *w);
	for (size_t i = 0; i < np + na; i++) {
		const char *s = i < np ? pkgs[i] : args[i - np];
		bool seen = false;
		for (size_t j = 0; j < w->n && !seen; j++)
			seen = !strcmp(w->v[j], s);
		if (seen)
			continue;
		if (!is_nix(s)) {
			if (!st_alpine_world_dep_ok(s)) {
				st_buf q = {0};
				st_config_quote(&q, s, strlen(s));
				st_seterr("%s is not a package (name[@tag][op version], nix:<attribute> or "
					  "nix:/nix/store/<hash>-<name>)",
					  q.p);
				st_buf_free(&q);
				strv_free(w);
				return -1;
			}
			if (dep_name_is(s, "bash"))
				bash = true;
		}
		strv_push(w, s);
	}
	if (!bash)
		strv_push(w, "bash");
	return 0;
}

int alp_world(const char *const *pkgs, size_t np, const char *const *args, size_t na, char ***out, size_t *n)
{
	strv w;
	if (world_of(pkgs, np, args, na, &w) < 0)
		return -1;
	*out = w.v;
	*n = w.n;
	return 0;
}

/* ---- env inputs ---- */

typedef struct {
	st_env env;
	st_env_repo *erepos;
	st_alpine_repo *repos;
	size_t n_repos;
} inputs;

static void inputs_free(inputs *in)
{
	free(in->erepos);
	st_alpine_repos_free(in->repos, in->n_repos);
	memset(in, 0, sizeof *in);
}

static int env_inputs(const options *o, const strv *world, inputs *in)
{
	memset(in, 0, sizeof *in);
	st_alpine_repo_error *errs;
	size_t nerrs;
	char *key_err;
	st_alpine_expand_repos(o->repositories, o->n_repositories, o->mirror, o->alpine, o->arch, &in->repos,
			       &in->n_repos, &errs, &nerrs, &key_err);
	if (nerrs) {
		st_seterr("env.repositories[%zu]: %s", errs[0].index, errs[0].msg);
		st_alpine_repo_errors_free(errs, nerrs);
		free(key_err);
		return -1;
	}
	if (key_err) {
		st_seterr("env.repositories: %s", key_err);
		free(key_err);
		return -1;
	}
	in->erepos = st_xcalloc(in->n_repos + 1, sizeof *in->erepos);
	for (size_t i = 0; i < in->n_repos; i++)
		in->erepos[i] = (st_env_repo){in->repos[i].tag ? in->repos[i].tag : "-",
					      in->repos[i].ndx ? "ndx" : "v2", in->repos[i].url};
	in->env = (st_env){.arch = o->arch,
			   .alpine = o->alpine,
			   .mirror = o->mirror,
			   .repos = in->erepos,
			   .n_repos = in->n_repos,
			   .world = (const char *const *)world->v,
			   .n_world = world->n,
			   .scripts = o->scripts};
	for (size_t i = 0; i < world->n; i++)
		if (is_nix(world->v[i])) {
			in->env.nix_cache = o->nix_cache;
			break;
		}
	return 0;
}

static bool str_eq(const char *a, const char *b)
{
	return !strcmp(a ? a : "", b ? b : "");
}

static bool same_inputs(const st_env *a, const st_env *b)
{
	if (!str_eq(a->arch, b->arch) || !str_eq(a->alpine, b->alpine) || !str_eq(a->mirror, b->mirror) ||
	    a->n_repos != b->n_repos || a->n_world != b->n_world || a->scripts != b->scripts ||
	    !str_eq(a->nix_cache, b->nix_cache))
		return false;
	for (size_t i = 0; i < a->n_repos; i++)
		if (!str_eq(a->repos[i].tag, b->repos[i].tag) || !str_eq(a->repos[i].type, b->repos[i].type) ||
		    !str_eq(a->repos[i].url, b->repos[i].url))
			return false;
	for (size_t i = 0; i < a->n_world; i++)
		if (!str_eq(a->world[i], b->world[i]))
			return false;
	return true;
}

/* ---- resolve key (section 2.6) ---- */

static void esc_s(st_buf *b, const char *s)
{
	st_esc(b, s ? s : "", strlen(s ? s : ""));
}

static bool resolve_key(const st_env *e, alp_index_state *states, size_t n, const strv *world, st_nix_source *src,
			char out[65])
{
	st_buf b = {0};
	st_buf_puts(&b, "arch ");
	esc_s(&b, e->arch);
	st_buf_putc(&b, '\n');
	for (size_t i = 0; i < e->n_repos; i++) {
		st_buf_puts(&b, "repository ");
		esc_s(&b, e->repos[i].tag);
		st_buf_putc(&b, ' ');
		esc_s(&b, e->repos[i].type);
		st_buf_putc(&b, ' ');
		esc_s(&b, e->repos[i].url);
		st_buf_putc(&b, '\n');
	}
	for (size_t i = 0; i < e->n_world; i++) {
		st_buf_puts(&b, "world ");
		esc_s(&b, e->world[i]);
		st_buf_putc(&b, '\n');
	}
	st_buf_printf(&b, "scripts %s\n", e->scripts ? "true" : "false");
	if (e->nix_cache && *e->nix_cache) {
		st_buf_puts(&b, "nix-cache ");
		esc_s(&b, e->nix_cache);
		st_buf_putc(&b, '\n');
	}
	for (size_t i = 0; i < n; i++)
		st_buf_printf(&b, "index %s\n", states[i].sha256);
	bool ok = true;
	for (size_t i = 0; i < world->n && ok; i++) {
		const char *w = world->v[i];
		if (!is_nix(w) || w[4] == '/')
			continue;
		char *path = src ? st_nix_fresh_hydra(src, w + 4) : NULL;
		if (!path) {
			ok = false;
			break;
		}
		st_buf_puts(&b, "hydra ");
		esc_s(&b, w + 4);
		st_buf_putc(&b, ' ');
		esc_s(&b, path);
		st_buf_putc(&b, '\n');
		free(path);
	}
	if (ok)
		st_text_id(b.p, b.n, out);
	st_buf_free(&b);
	return ok;
}

static void resolve_detail(st_buf *d, const st_env *e, bool has_nix)
{
	int alpine = 0, nixp = 0;
	for (size_t i = 0; i < e->n_pkgs; i++) {
		if (!strncmp(e->pkgs[i].label, "/nix/store/", 11))
			nixp++;
		else
			alpine++;
	}
	st_buf_printf(d, "%d packages", alpine);
	if (has_nix)
		st_buf_printf(d, ", %d nix paths", nixp);
}

/* ---- parallel index refresh and parse ---- */

typedef struct {
	st_store *st;
	const st_alpine_repo *repo;
	const char *arch;
	int64_t ttl, now;
	FILE *warn;
	alp_index_state *state;
	bool text; /* phase: verify the text instead of refreshing */
	int rc;
	char err[512];
	char *wbuf;
	size_t wlen;
} index_job;

static void *index_thread(void *arg)
{
	index_job *j = arg;
	if (j->text) {
		j->rc = alp_index_text(j->state);
	} else {
		/* warnings are buffered and printed in repository order */
		char *buf = NULL;
		size_t len = 0;
		FILE *w = open_memstream(&buf, &len);
		j->rc = alp_refresh_index(j->st, j->repo, j->arch, j->ttl, j->now, w, j->state);
		if (w) {
			fclose(w);
			j->wbuf = buf;
			j->wlen = len;
		}
	}
	if (j->rc < 0)
		snprintf(j->err, sizeof j->err, "%s", st_errmsg());
	return NULL;
}

/* Runs the jobs in parallel; the warnings in repository order, then the
 * error of the first failing repository in index order. */
static int run_index_jobs(index_job *jobs, size_t n)
{
	pthread_t *th = st_xcalloc(n + 1, sizeof *th);
	bool *started = st_xcalloc(n + 1, sizeof *started);
	for (size_t i = 0; i < n; i++) {
		if (n > 1 && pthread_create(&th[i], NULL, index_thread, &jobs[i]) == 0)
			started[i] = true;
		else
			index_thread(&jobs[i]);
	}
	for (size_t i = 0; i < n; i++)
		if (started[i])
			pthread_join(th[i], NULL);
	free(th);
	free(started);
	for (size_t i = 0; i < n; i++) {
		if (jobs[i].wbuf && jobs[i].wlen && jobs[i].warn) {
			fwrite(jobs[i].wbuf, 1, jobs[i].wlen, jobs[i].warn);
			fflush(jobs[i].warn);
		}
		free(jobs[i].wbuf);
		jobs[i].wbuf = NULL;
		jobs[i].wlen = 0;
	}
	for (size_t i = 0; i < n; i++)
		if (jobs[i].rc < 0) {
			st_seterr("%s", jobs[i].err);
			return -1;
		}
	return 0;
}

/* ---- fetch, verify, extract ---- */

/* spool: a download buffered for a reader that may start later, so a busy
 * extraction worker never stalls a connection. */
typedef struct {
	pthread_mutex_t mu;
	pthread_cond_t cond;
	uint8_t *buf;
	size_t off, n, cap;
	bool done;
	char *err;      /* failure while receiving the body */
	char *head_err; /* failure before the body ("HTTP 404", system error) */
	int64_t bytes;
	int64_t start, end;
} spool;

static ssize_t spool_read(void *ud, void *p, size_t n)
{
	spool *s = ud;
	pthread_mutex_lock(&s->mu);
	while (s->off == s->n && !s->done)
		pthread_cond_wait(&s->cond, &s->mu);
	if (s->off == s->n) {
		ssize_t r = 0;
		if (s->err) {
			st_seterr("%s", s->err);
			r = -1;
		}
		pthread_mutex_unlock(&s->mu);
		return r;
	}
	size_t k = s->n - s->off;
	if (k > n)
		k = n;
	memcpy(p, s->buf + s->off, k);
	s->off += k;
	if (s->off == s->n) {
		s->off = s->n = 0;
		if (s->done) {
			free(s->buf);
			s->buf = NULL;
			s->cap = 0;
		}
	}
	pthread_mutex_unlock(&s->mu);
	return (ssize_t)k;
}

static void spool_put(spool *s, const void *p, size_t n)
{
	pthread_mutex_lock(&s->mu);
	if (s->n + n > s->cap) {
		if (s->off) {
			memmove(s->buf, s->buf + s->off, s->n - s->off);
			s->n -= s->off;
			s->off = 0;
		}
		if (s->n + n > s->cap) {
			s->cap = (s->n + n) * 2 + 65536;
			s->buf = st_xrealloc(s->buf, s->cap);
		}
	}
	memcpy(s->buf + s->n, p, n);
	s->n += n;
	s->bytes += (int64_t)n;
	pthread_cond_broadcast(&s->cond);
	pthread_mutex_unlock(&s->mu);
}

static void spool_end(spool *s, const char *head_err, const char *err)
{
	pthread_mutex_lock(&s->mu);
	if (head_err)
		s->head_err = dup0(head_err);
	if (err)
		s->err = dup0(err);
	s->done = true;
	s->end = st_mono_ns();
	pthread_cond_broadcast(&s->cond);
	pthread_mutex_unlock(&s->mu);
}

typedef struct {
	size_t idx;
	st_apk_pkg *pkg;
	char *label, *url, *path;
	alp_pkginfo info;
	const char **index_lines;
	alp_identity id;
	spool sp;
} fetched;

typedef struct {
	st_store *st;
	st_tier tier;
	fetched *items;
	size_t n;
	size_t next_fetch, next_extract;
	pthread_mutex_t mu;
	char **errs;     /* per item (install order) */
	size_t min_fail; /* the lowest failed item, SIZE_MAX when none */
	char **pkg_ids;
	alp_extract_stats stats;
	int64_t bytes_down;
	span fetch_span, verify_span, extract_span;
} pipeline;

static void pipe_fail(pipeline *p, size_t i, const char *msg)
{
	pthread_mutex_lock(&p->mu);
	if (!p->errs[i])
		p->errs[i] = dup0(msg);
	if (i < p->min_fail)
		p->min_fail = i;
	pthread_mutex_unlock(&p->mu);
}

/* Items after a failed one are not fetched: the error reported is the
 * first in install order, which they cannot change. */
static bool pipe_cancelled(pipeline *p, size_t i)
{
	pthread_mutex_lock(&p->mu);
	bool f = i > p->min_fail;
	pthread_mutex_unlock(&p->mu);
	return f;
}

static int fetch_head(void *ud, const st_fetch_head *h)
{
	if (h->status != 200) {
		st_seterr("HTTP %d", h->status);
		return -1;
	}
	(void)ud;
	return 0;
}

static int fetch_body(void *ud, const void *p, size_t n)
{
	spool *s = ud;
	if (!s->buf && !s->n)
		s->start = s->start ? s->start : st_mono_ns();
	spool_put(s, p, n);
	return 0;
}

/* Downloads (or reads) one package into its spool. */
static void fetch_one(fetched *f)
{
	spool *s = &f->sp;
	s->start = st_mono_ns();
	if (f->path) {
		int fd = open(f->path, O_RDONLY | O_CLOEXEC);
		if (fd < 0) {
			st_buf e = {0};
			st_buf_printf(&e, "%s: %s", f->path, alp_errstr(errno));
			spool_end(s, e.p, NULL);
			st_buf_free(&e);
			return;
		}
		uint8_t buf[65536];
		char *err = NULL;
		for (;;) {
			ssize_t r = read(fd, buf, sizeof buf);
			if (r < 0 && errno == EINTR)
				continue;
			if (r < 0) {
				err = dup0(alp_errstr(errno));
				break;
			}
			if (r == 0)
				break;
			spool_put(s, buf, (size_t)r);
		}
		close(fd);
		spool_end(s, NULL, err);
		free(err);
		return;
	}
	bool got_head = false;
	st_fetch_req req = {.url = f->url,
			    .max_redirects = 10,
			    .redirect_error = "too many redirects",
			    .ud = s,
			    .on_head = fetch_head,
			    .on_body = fetch_body};
	int r = st_fetch(&req);
	got_head = s->bytes > 0;
	if (r == 0) {
		spool_end(s, NULL, NULL);
	} else {
		st_buf e = {0};
		/* an error before any body byte is the request's error */
		if (!got_head) {
			st_buf_printf(&e, "%s", st_errmsg());
			spool_end(s, e.p, NULL);
		} else {
			spool_end(s, NULL, st_errmsg());
		}
		st_buf_free(&e);
	}
}

static void *fetch_thread(void *arg)
{
	pipeline *p = arg;
	for (;;) {
		pthread_mutex_lock(&p->mu);
		size_t i = p->next_fetch < p->n ? p->next_fetch++ : SIZE_MAX;
		pthread_mutex_unlock(&p->mu);
		if (i == SIZE_MAX)
			return NULL;
		fetched *f = &p->items[i];
		if (pipe_cancelled(p, i)) {
			spool_end(&f->sp, "cancelled", NULL);
			continue;
		}
		fetch_one(f);
		span_add(&p->fetch_span, f->sp.start, f->sp.end);
	}
}

static void extract_one(pipeline *p, fetched *f)
{
	size_t fi = (size_t)(f - p->items);
	/* wait for the head (or the end) */
	pthread_mutex_lock(&f->sp.mu);
	while (!f->sp.done && f->sp.n == 0)
		pthread_cond_wait(&f->sp.cond, &f->sp.mu);
	char *head_err = f->sp.head_err ? dup0(f->sp.head_err) : NULL;
	pthread_mutex_unlock(&f->sp.mu);
	if (head_err) {
		st_buf e = {0};
		if (f->path)
			st_buf_puts(&e, head_err);
		else
			st_buf_printf(&e, "%s: %s: %s", f->label, f->url, head_err);
		if (strcmp(head_err, "cancelled") != 0)
			pipe_fail(p, fi, e.p);
		st_buf_free(&e);
		free(head_err);
		return;
	}
	int64_t es = st_mono_ns();
	st_manifest *man = NULL;
	alp_extract_stats st1;
	bool pkg_err;
	int r = alp_extract(p->st, p->tier, (alp_src){spool_read, &f->sp}, &f->info, &man, &st1, &pkg_err);
	int64_t ee = st_mono_ns();
	/* wait for the download to end (bytes, span) */
	pthread_mutex_lock(&f->sp.mu);
	while (!f->sp.done)
		pthread_cond_wait(&f->sp.cond, &f->sp.mu);
	pthread_mutex_unlock(&f->sp.mu);
	pthread_mutex_lock(&p->mu);
	p->bytes_down += f->sp.bytes;
	pthread_mutex_unlock(&p->mu);
	if (r < 0) {
		st_buf e = {0};
		if (f->sp.err && !pkg_err && f->path)
			st_buf_printf(&e, "%s: %s", f->path, f->sp.err);
		else if (f->sp.err && !pkg_err)
			st_buf_printf(&e, "%s: %s: %s", f->label, f->url, f->sp.err);
		else
			st_buf_printf(&e, "%s: %s", f->label, st_errmsg());
		pipe_fail(p, fi, e.p);
		st_buf_free(&e);
		return;
	}
	span_add(&p->verify_span, es, ee);
	span_add(&p->extract_span, es, ee);
	char id[65];
	char hex[65];
	alp_identity_hex(&f->id, hex);
	st_buf k = {0};
	st_buf_printf(&k, "apk-%s", hex);
	if (st_store_put_manifest(p->st, man, id) < 0 || st_store_set_key(p->st, k.p, id) < 0) {
		pipe_fail(p, fi, st_errmsg());
	} else {
		pthread_mutex_lock(&p->mu);
		p->pkg_ids[f->idx] = dup0(id);
		p->stats.files += st1.files;
		p->stats.new_objects += st1.new_objects;
		p->stats.written += st1.written;
		pthread_mutex_unlock(&p->mu);
	}
	st_buf_free(&k);
	st_manifest_free(man);
}

static void *extract_thread(void *arg)
{
	pipeline *p = arg;
	for (;;) {
		pthread_mutex_lock(&p->mu);
		size_t i = p->next_extract < p->n ? p->next_extract++ : SIZE_MAX;
		pthread_mutex_unlock(&p->mu);
		if (i == SIZE_MAX)
			return NULL;
		extract_one(p, &p->items[i]);
	}
}

/* apk_db_select_repo: the first repository by index whose index lists
 * the package, local repositories first. */
static const st_alpine_repo *select_repo(const st_alpine_repo *repos, size_t n, uint32_t mask)
{
	for (int local = 1; local >= 0; local--)
		for (size_t i = 0; i < n; i++)
			if ((mask & (1u << i)) && st_alpine_repo_local(&repos[i]) == (bool)local)
				return &repos[i];
	return NULL;
}

/* The package's C: value from its index record. */
static const char *identity_of(const st_apk_pkg *p)
{
	const char *l = NULL;
	while ((l = st_apk_pkg_record_next(p, l)))
		if (!strncmp(l, "C:", 2))
			return l + 2;
	return "";
}

static const char *local_path(const char *u)
{
	return !strncmp(u, "file://", 7) ? u + 7 : u;
}

/* ---- the build ---- */

typedef struct {
	const char **v;
	size_t n;
} line_list;

/* A failure whose lines are printed verbatim (apk's solver output). */
typedef struct {
	bool set;
	strv lines;
} build_error;

/* e, when present, is already read by this build; load still validates
 * the published env. The caller retains ownership of e. */
static int finish(st_store *st, report *rep, const char *name, const char *env_id, const st_env *e, int64_t t0,
		  bool persist, char out_id[65])
{
	int gen;
	bool changed;
	if (st_store_update_ref(st, name, env_id, "build", &gen, &changed) < 0)
		return -1;
	st_env *owned = NULL;
	if (!e) {
		owned = st_store_env(st, env_id);
		if (!owned)
			return -1;
		e = owned;
	}
	bool resident = st_store_resident(st, ST_TIER_RAM, e->tree) || st_store_resident(st, ST_TIER_DISK, e->tree);
	st_env_free(owned);
	int64_t tm = st_mono_ns();
	st_use *u = st_store_load(st, env_id);
	if (!u)
		return -1;
	st_tier tier = u->tier;
	st_use_release(u);
	if (!resident)
		rep_line(rep, "materialize", (st_mono_ns() - tm) / 1000, st_tier_name(tier));
	if (persist && st_store_has_ram(st)) {
		int64_t tp = st_mono_ns();
		int n;
		int64_t b;
		if (st_store_flush(st, &n, &b) < 0)
			return -1;
		char sz[ST_FMT_MAX];
		st_buf d = {0};
		st_buf_printf(&d, "%d objects, %s", n, st_fmtsize(b, sz));
		rep_line(rep, "persist", (st_mono_ns() - tp) / 1000, d.p);
		st_buf_free(&d);
	}
	rep_line(rep, "total", (st_mono_ns() - t0) / 1000, NULL);
	st_buf_printf(&rep->lines, "%s %s%s\n", name, env_id, changed ? "" : " (unchanged)");
	memcpy(out_id, env_id, 65);
	return 0;
}

typedef struct {
	st_nix_source *src;
	const char *const *world;
	size_t n;
	st_nix_closure *cl;
	int rc;
	char err[512];
	st_tier tier;
	st_nix_result res;
	bool fetch;
	pthread_t th;
	bool started;
} nix_job;

static void *nix_thread(void *arg)
{
	nix_job *j = arg;
	if (j->fetch) {
		j->rc = st_nix_fetch(j->cl, j->tier, &j->res);
	} else {
		j->cl = st_nix_resolve(j->src, j->world, j->n);
		j->rc = j->cl ? 0 : -1;
	}
	if (j->rc < 0) {
		snprintf(j->err, sizeof j->err, "%s", st_errmsg());
		if (j->fetch)
			st_nix_cancel(j->src);
	}
	return NULL;
}

static void nix_start(nix_job *j)
{
	j->started = pthread_create(&j->th, NULL, nix_thread, j) == 0;
	if (!j->started)
		nix_thread(j);
}

static void nix_wait(nix_job *j)
{
	if (j->started)
		pthread_join(j->th, NULL);
	j->started = false;
}

static int nworkers(void)
{
	long n = sysconf(_SC_NPROCESSORS_ONLN);
	if (n < 1)
		n = 1;
	return n > 8 ? 8 : (int)n;
}

static int build(st_store *st, const options *o, const char *name, const char *const *args, size_t nargs, FILE *out,
		 FILE *warn, bool cmd, char out_id[65], build_error *be)
{
	remember(o);
	st_store_begin(st);
	report rep = {out, {0}};
	int64_t t0 = st_mono_ns();
	int ret = -1;
	strv world = {0};
	inputs in = {0};
	alp_index_state *states = NULL;
	index_job *jobs = NULL;
	st_apk_db *db = NULL;
	st_apk_install_result res = {0};
	bool have_res = false;
	st_nix_source *src = NULL;
	nix_job nj = {0}, nf = {0};
	char **pkg_ids = NULL;
	fetched *items = NULL;
	size_t n_items = 0;
	pipeline pl = {0};
	const st_pkgref *nix_refs = NULL;
	size_t n_nix_refs = 0;
	const char **alpine_world = NULL;

	if (world_of(o->packages, o->n_packages, args, nargs, &world) < 0)
		goto out;
	if (env_inputs(o, &world, &in) < 0)
		goto out;
	const char *arch_ok;
	if (st_alpine_arch(o->arch, &arch_ok) < 0)
		goto out;

	/* 1. index */
	int64_t now = (int64_t)time(NULL);
	size_t nr = in.n_repos;
	states = st_xcalloc(nr + 1, sizeof *states);
	jobs = st_xcalloc(nr + 1, sizeof *jobs);
	for (size_t i = 0; i < nr; i++)
		jobs[i] = (index_job){.st = st,
				      .repo = &in.repos[i],
				      .arch = o->arch,
				      .ttl = o->index_ttl,
				      .now = now,
				      .warn = warn,
				      .state = &states[i]};
	if (run_index_jobs(jobs, nr) < 0)
		goto out;
	int downloaded = 0;
	bool fresh = true;
	for (size_t i = 0; i < nr; i++) {
		downloaded += states[i].downloaded;
		if (!st_alpine_repo_local(&in.repos[i]) && !states[i].fresh)
			fresh = false;
	}
	int64_t t_index = st_mono_ns();
	{
		st_buf d = {0};
		st_buf_printf(&d, "%zu repositories, %d downloaded", nr, downloaded);
		rep_line(&rep, "index", (t_index - t0) / 1000, d.p);
		st_buf_free(&d);
	}

	/* 2. resolve */
	bool has_nix = in.env.nix_cache && *in.env.nix_cache;
	if (has_nix) {
		st_nix_config nc = {o->nix_cache, o->nix_keys, o->n_nix_keys, o->arch, o->index_ttl};
		src = st_nix_source_new(st, &nc, warn);
		if (!src)
			goto out;
	}
	char rk[65];
	if (fresh && resolve_key(&in.env, states, nr, &world, src, rk)) {
		char bk[65], env_id[65];
		st_buf k = {0};
		st_buf_printf(&k, "resolve-%s", rk);
		int hit = st_store_key(st, k.p, bk);
		st_buf_free(&k);
		if (hit < 0)
			goto out;
		if (hit) {
			st_buf_printf(&k, "build-%s", bk);
			hit = st_store_key(st, k.p, env_id);
			st_buf_free(&k);
			if (hit < 0)
				goto out;
			if (hit) {
				st_env *e = st_store_env(st, env_id);
				if (!e)
					goto out;
				st_buf d = {0};
				resolve_detail(&d, e, has_nix);
				rep_line(&rep, "resolve", (st_mono_ns() - t_index) / 1000, d.p);
				st_buf_free(&d);
				ret = finish(st, &rep, name, env_id, e, t0, false, out_id);
				st_env_free(e);
				goto out;
			}
		}
	}
	if (has_nix) {
		nj = (nix_job){.src = src, .world = (const char *const *)world.v, .n = world.n};
		nix_start(&nj);
	}
	for (size_t i = 0; i < nr; i++)
		jobs[i].text = true;
	if (run_index_jobs(jobs, nr) < 0)
		goto out;
	db = st_apk_db_new(o->arch);
	for (size_t i = 0; i < nr; i++) {
		st_apk_db_add_repo(db, in.repos[i].url, in.repos[i].tag ? in.repos[i].tag : "",
				   !st_alpine_repo_local(&in.repos[i]));
		char *err = NULL;
		if (st_apk_db_load_index(db, (int)i, states[i].text.p, states[i].text.n, &err) != 0) {
			st_buf u = {0};
			st_alpine_repo_index_url(&u, &in.repos[i], o->arch);
			st_seterr("%s: corrupt index (%s)", u.p, err ? err : "");
			st_buf_free(&u);
			free(err);
			goto out;
		}
		free(err);
	}
	{
		st_apk_lines w = st_apk_db_finish_open(db);
		for (size_t i = 0; i < w.n; i++)
			fprintf(warn, "WARNING: %s\n", w.v[i]);
		fflush(warn);
		st_apk_lines_free(&w);
	}
	alpine_world = st_xcalloc(world.n + 1, sizeof *alpine_world);
	size_t naw = 0;
	for (size_t i = 0; i < world.n; i++)
		if (!is_nix(world.v[i]))
			alpine_world[naw++] = world.v[i];
	st_apk_install_world(db, alpine_world, naw, &res);
	have_res = true;
	if (!res.ok) {
		be->set = true;
		for (size_t i = 0; i < res.out.n; i++)
			strv_push(&be->lines, res.out.v[i]);
		for (size_t i = 0; i < res.err.n; i++)
			strv_push(&be->lines, res.err.v[i]);
		goto out;
	}
	if (has_nix) {
		nix_wait(&nj);
		if (nj.rc < 0) {
			st_seterr("%s", nj.err);
			goto out;
		}
	}
	int64_t t_resolve = st_mono_ns();
	{
		st_buf d = {0};
		st_buf_printf(&d, "%zu packages", res.nchanges);
		if (has_nix)
			st_buf_printf(&d, ", %zu nix paths", st_nix_closure_paths(nj.cl));
		rep_line(&rep, "resolve", (t_resolve - t_index) / 1000, d.p);
		st_buf_free(&d);
	}

	/* Known package manifests and the build key. */
	pkg_ids = st_xcalloc(res.nchanges + 1, sizeof *pkg_ids);
	items = st_xcalloc(res.nchanges + 1, sizeof *items);
	int64_t need = 0;
	for (size_t i = 0; i < res.nchanges; i++) {
		st_apk_pkg *p = res.changes[i].new_pkg;
		st_buf label = {0};
		st_buf_printf(&label, "%s-%s", st_apk_pkg_name_str(p), st_apk_pkg_version(p));
		alp_identity id;
		if (!alp_parse_identity(identity_of(p), &id)) {
			st_seterr("%s: identity mismatch", label.p);
			st_buf_free(&label);
			goto out;
		}
		char hex[65], mid[65];
		alp_identity_hex(&id, hex);
		st_buf k = {0};
		st_buf_printf(&k, "apk-%s", hex);
		int have = st_store_key(st, k.p, mid);
		st_buf_free(&k);
		if (have < 0) {
			st_buf_free(&label);
			goto out;
		}
		if (have) {
			pkg_ids[i] = dup0(mid);
			st_buf_free(&label);
			continue;
		}
		fetched *f = &items[n_items];
		f->idx = i;
		f->pkg = p;
		f->label = label.p;
		f->id = id;
		size_t nl = st_apk_pkg_record_count(p);
		f->index_lines = st_xcalloc(nl + 1, sizeof *f->index_lines);
		size_t k2 = 0;
		for (const char *l = NULL; (l = st_apk_pkg_record_next(p, l));)
			f->index_lines[k2++] = l;
		f->info = (alp_pkginfo){st_apk_pkg_name_str(p), st_apk_pkg_version(p), st_apk_pkg_arch(p),
					identity_of(p), f->index_lines, k2};
		pthread_mutex_init(&f->sp.mu, NULL);
		pthread_cond_init(&f->sp.cond, NULL);
		n_items++;
		const st_alpine_repo *r = select_repo(in.repos, nr, st_apk_pkg_repos(p));
		if (!r) {
			st_seterr("%s: no repository has it", f->label);
			goto out;
		}
		st_buf u = {0};
		const char *parch = st_apk_pkg_arch(p);
		st_alpine_repo_package_url(&u, r, parch ? parch : "", st_apk_pkg_name_str(p), st_apk_pkg_version(p));
		f->url = u.p;
		if (st_alpine_repo_local(r))
			f->path = dup0(local_path(f->url));
		need += ((int64_t)st_apk_pkg_installed_size(p) + 4095) / 4096 * 4096;
	}
	if (n_items == 0) {
		bool known = true;
		if (has_nix)
			known = st_nix_closure_known(nj.cl, &nix_refs, &n_nix_refs);
		if (known) {
			st_pkgref *refs = st_xcalloc(res.nchanges + n_nix_refs + 1, sizeof *refs);
			st_buf labels = {0};
			char **lab = st_xcalloc(res.nchanges + 1, sizeof *lab);
			for (size_t i = 0; i < res.nchanges; i++) {
				st_apk_pkg *p = res.changes[i].new_pkg;
				st_buf l = {0};
				st_buf_printf(&l, "%s-%s", st_apk_pkg_name_str(p), st_apk_pkg_version(p));
				lab[i] = l.p;
				refs[i] = (st_pkgref){pkg_ids[i], lab[i]};
			}
			for (size_t i = 0; i < n_nix_refs; i++)
				refs[res.nchanges + i] = nix_refs[i];
			st_env e = in.env;
			e.pkgs = refs;
			e.n_pkgs = res.nchanges + n_nix_refs;
			char bk[65], env_id[65];
			st_env_build_key(&e, bk);
			st_buf k = {0};
			st_buf_printf(&k, "build-%s", bk);
			int hit = st_store_key(st, k.p, env_id);
			st_buf_free(&k);
			for (size_t i = 0; i < res.nchanges; i++)
				free(lab[i]);
			free(lab);
			free(refs);
			st_buf_free(&labels);
			if (hit < 0)
				goto out;
			if (hit) {
				if (resolve_key(&in.env, states, nr, &world, src, rk)) {
					st_buf_printf(&k, "resolve-%s", rk);
					int r = st_store_set_key(st, k.p, bk);
					st_buf_free(&k);
					if (r < 0)
						goto out;
				}
				ret = finish(st, &rep, name, env_id, NULL, t0, false, out_id);
				goto out;
			}
		}
	}

	/* 3-6: fetch, verify, extract, nix. */
	st_tier tier = ST_TIER_DISK;
	if (st_store_has_ram(st)) {
		if (has_nix)
			need += st_nix_closure_need(nj.cl);
		bool fits;
		if (st_store_make_room(st, need, &fits) < 0)
			goto out;
		if (fits)
			tier = ST_TIER_RAM;
	}
	if (has_nix) {
		nf = (nix_job){.src = src, .cl = nj.cl, .tier = tier, .fetch = true};
		nix_start(&nf);
	}
	pl = (pipeline){.st = st,
			.tier = tier,
			.items = items,
			.n = n_items,
			.pkg_ids = pkg_ids,
			.errs = st_xcalloc(n_items + 1, sizeof(char *)),
			.min_fail = SIZE_MAX};
	pthread_mutex_init(&pl.mu, NULL);
	pthread_mutex_init(&pl.fetch_span.mu, NULL);
	pthread_mutex_init(&pl.verify_span.mu, NULL);
	pthread_mutex_init(&pl.extract_span.mu, NULL);
	if (n_items) {
		size_t nfetch = n_items < 2 * ST_FETCH_CONNS ? n_items : 2 * ST_FETCH_CONNS;
		size_t nex = (size_t)nworkers();
		if (nex > n_items)
			nex = n_items;
		pthread_t *th = st_xcalloc(nfetch + nex, sizeof *th);
		bool *ok = st_xcalloc(nfetch + nex, sizeof *ok);
		for (size_t i = 0; i < nfetch; i++)
			ok[i] = pthread_create(&th[i], NULL, fetch_thread, &pl) == 0;
		for (size_t i = 0; i < nex; i++)
			ok[nfetch + i] = pthread_create(&th[nfetch + i], NULL, extract_thread, &pl) == 0;
		bool any_fetch = false, any_ex = false;
		for (size_t i = 0; i < nfetch; i++)
			any_fetch |= ok[i];
		for (size_t i = 0; i < nex; i++)
			any_ex |= ok[nfetch + i];
		if (!any_fetch || !any_ex) {
			/* no threads: fetch everything, then extract */
			if (!any_fetch)
				fetch_thread(&pl);
			if (!any_ex)
				extract_thread(&pl);
		}
		for (size_t i = 0; i < nfetch + nex; i++)
			if (ok[i])
				pthread_join(th[i], NULL);
		free(th);
		free(ok);
	}
	if (has_nix)
		nix_wait(&nf);
	if (pl.min_fail != SIZE_MAX) {
		st_seterr("%s", pl.errs[pl.min_fail]);
		goto out;
	}
	if (has_nix && nf.rc < 0) {
		st_seterr("%s", nf.err);
		goto out;
	}
	if (n_items) {
		char sz[ST_FMT_MAX];
		st_buf d = {0};
		st_buf_printf(&d, "%zu packages, %s downloaded", n_items, st_fmtsize(pl.bytes_down, sz));
		rep_line(&rep, "fetch", span_us(&pl.fetch_span), d.p);
		rep_line(&rep, "verify", span_us(&pl.verify_span), NULL);
		st_buf_reset(&d);
		st_buf_printf(&d, "%d files, %d new objects, %s written", pl.stats.files, pl.stats.new_objects,
			      st_fmtsize(pl.stats.written, sz));
		rep_line(&rep, "extract", span_us(&pl.extract_span), d.p);
		st_buf_free(&d);
	}
	if (has_nix) {
		st_buf d = {0};
		st_nix_result_detail(&nf.res, &d);
		rep_line(&rep, "nix", (nf.res.end_ns - nf.res.start_ns) / 1000, d.p);
		st_buf_free(&d);
	}

	/* 7-8. scripts, tree */
	alp_install_opts io = {o->arch, o->alpine, o->mirror, o->repositories, o->n_repositories, o->scripts};
	alp_assembled a;
	if (alp_assemble(st, tier, db, &io, &res, pkg_ids, has_nix ? nf.res.pkgs : NULL, has_nix ? nf.res.n_pkgs : 0,
			 has_nix ? nf.res.profile : NULL, has_nix ? nf.res.n_profile : 0, &in.env, warn, &a) < 0)
		goto out;
	if (resolve_key(&in.env, states, nr, &world, src, rk)) {
		st_buf k = {0};
		st_buf_printf(&k, "resolve-%s", rk);
		int r = st_store_set_key(st, k.p, a.build_key);
		st_buf_free(&k);
		if (r < 0)
			goto out;
	}
	{
		st_buf d = {0};
		if (o->scripts)
			st_buf_printf(&d, "%d scripts, %d triggers, %d failed", a.scripts, a.triggers, a.failed);
		else
			st_buf_puts(&d, "off");
		rep_line(&rep, "scripts", a.scripts_us, d.p);
		st_buf_reset(&d);
		char sz[ST_FMT_MAX];
		st_buf_printf(&d, "%d entries, %s", a.entries, st_fmtsize(a.size, sz));
		rep_line(&rep, "tree", a.tree_us, d.p);
		st_buf_free(&d);
	}
	ret = finish(st, &rep, name, a.env_id, NULL, t0, cmd, out_id);
out:
	if (nj.started) {
		st_nix_cancel(src);
		nix_wait(&nj);
	}
	for (size_t i = 0; i < n_items; i++) {
		fetched *f = &items[i];
		free(f->label);
		free(f->url);
		free(f->path);
		free(f->index_lines);
		free(f->sp.buf);
		free(f->sp.err);
		free(f->sp.head_err);
		pthread_mutex_destroy(&f->sp.mu);
		pthread_cond_destroy(&f->sp.cond);
	}
	free(items);
	if (pl.errs)
		for (size_t i = 0; i < pl.n; i++)
			free(pl.errs[i]);
	free(pl.errs);
	if (pkg_ids)
		for (size_t i = 0; i < res.nchanges; i++)
			free(pkg_ids[i]);
	free(pkg_ids);
	free(alpine_world);
	if (nj.cl)
		st_nix_closure_free(nj.cl);
	if (src)
		st_nix_source_free(src);
	if (have_res)
		st_apk_install_result_free(&res);
	if (db)
		st_apk_db_free(db);
	for (size_t i = 0; i < in.n_repos && states; i++)
		alp_index_state_free(&states[i]);
	free(states);
	free(jobs);
	inputs_free(&in);
	strv_free(&world);
	rep_flush(&rep);
	st_store_end(st);
	return ret;
}

int st_alpine_build(st_store *st, const st_config *conf, const char *ref, const char *const *pkgs, size_t npkgs,
		    FILE *out, FILE *err)
{
	options o;
	if (options_from(conf, &o) < 0) {
		fprintf(err, "sting: env: %s\n", st_errmsg());
		return 1;
	}
	char id[65];
	build_error be = {0};
	int r = build(st, &o, ref, pkgs, npkgs, out, err, true, id, &be);
	if (r == 0)
		return 0;
	if (be.set) {
		for (size_t i = 0; i < be.lines.n; i++)
			fprintf(err, "%s\n", be.lines.v[i]);
		strv_free(&be.lines);
	} else {
		fprintf(err, "sting: env: %s\n", st_errmsg());
	}
	fflush(err);
	return 1;
}

int st_alpine_ensure(st_store *st, const st_config *conf, const char *ref, FILE *report_w, char id[65])
{
	options o;
	if (options_from(conf, &o) < 0)
		return -1;
	char cur[65];
	int have = st_store_ref(st, ref, cur);
	if (have < 0)
		return -1;
	if (have) {
		st_env *e = st_store_env(st, cur);
		if (!e)
			return -1;
		if (e->parent && *e->parent) {
			st_env_free(e);
			memcpy(id, cur, 65);
			return 0;
		}
		strv world;
		if (world_of(o.packages, o.n_packages, NULL, 0, &world) < 0) {
			st_env_free(e);
			return -1;
		}
		inputs want;
		int r = env_inputs(&o, &world, &want);
		bool same = r == 0 && same_inputs(e, &want.env);
		if (r == 0)
			inputs_free(&want);
		strv_free(&world);
		st_env_free(e);
		if (r < 0)
			return -1;
		if (same) {
			memcpy(id, cur, 65);
			return 0;
		}
	}
	build_error be = {0};
	if (build(st, &o, ref, NULL, 0, report_w, stderr, false, id, &be) == 0)
		return 0;
	if (be.set) {
		for (size_t i = 0; i < be.lines.n; i++)
			fprintf(stderr, "%s\n", be.lines.v[i]);
		fflush(stderr);
		strv_free(&be.lines);
		st_seterr("the environment build failed");
	}
	return -1;
}

/* ---- re-fetching (section 2.8) ---- */

/* APKINDEX text has a record P:name with C:id. */
static bool index_has(const char *text, size_t n, const char *name, const char *id)
{
	st_buf pn = {0}, cn = {0};
	st_buf_printf(&pn, "\nP:%s\n", name);
	st_buf_printf(&cn, "\nC:%s\n", id);
	bool found = false;
	for (size_t i = 0; i <= n && !found;) {
		const char *sep = memmem(text + i, n - i, "\n\n", 2);
		size_t e = sep ? (size_t)(sep - text) : n;
		st_buf rec = {0};
		st_buf_putc(&rec, '\n');
		st_buf_put(&rec, text + i, e - i);
		st_buf_putc(&rec, '\n');
		found = memmem(rec.p, rec.n, pn.p, pn.n) && memmem(rec.p, rec.n, cn.p, cn.n);
		st_buf_free(&rec);
		if (!sep)
			break;
		i = e + 2;
	}
	st_buf_free(&pn);
	st_buf_free(&cn);
	return found;
}

static const char *one(const st_manifest *m, const char *k)
{
	size_t n;
	const char *const *v = st_manifest_get(m, k, &n);
	return v && n ? v[0] : "";
}

static int collect(void *ud, const void *p, size_t n)
{
	st_buf_put(ud, p, n);
	return 0;
}

/* Re-fetches an Alpine package's objects into tier t from the
 * repositories of env's repository lines (section 2.8): the first
 * repository whose index lists the package with the same identity, local
 * repositories first. */
static int refetch(st_store *st, st_tier t, const st_env *env, const st_manifest *m, void *ud)
{
	(void)ud;
	const char *name = one(m, "name"), *version = one(m, "version"), *parch = one(m, "arch");
	size_t n_index = 0;
	for (size_t i = 0; i < m->n_meta; i++)
		n_index += !strcmp(m->meta[i].key, "index");
	const char **index = st_xcalloc(n_index + 1, sizeof *index);
	n_index = 0;
	for (size_t i = 0; i < m->n_meta; i++)
		if (!strcmp(m->meta[i].key, "index") && m->meta[i].n)
			index[n_index++] = m->meta[i].fields[0];
	alp_pkginfo info = {name, version, parch, one(m, "identity"), index, n_index};
	size_t nr = env->n_repos;
	st_alpine_repo *rs = st_xcalloc(nr + 1, sizeof *rs);
	for (size_t i = 0; i < nr; i++)
		rs[i] = (st_alpine_repo){strcmp(env->repos[i].tag, "-") ? (char *)env->repos[i].tag : NULL,
					 !strcmp(env->repos[i].type, "ndx"), (char *)env->repos[i].url};
	int64_t now = (int64_t)time(NULL);
	int ret = -1;
	bool done = false;
	for (int local = 1; local >= 0 && !done; local--)
		for (size_t i = 0; i < nr && !done; i++) {
			if (st_alpine_repo_local(&rs[i]) != (bool)local)
				continue;
			alp_index_state s;
			bool listed = alp_refresh_index(st, &rs[i], env->arch, last_ttl, now, NULL, &s) == 0 &&
				      alp_index_text(&s) == 0 &&
				      index_has(s.text.p, s.text.n, info.name, info.identity);
			alp_index_state_free(&s);
			if (!listed)
				continue;
			done = true;
			st_buf u = {0}, body = {0};
			st_alpine_repo_package_url(&u, &rs[i], parch, name, version);
			int r;
			if (local) {
				const char *path = local_path(u.p);
				int fd = open(path, O_RDONLY | O_CLOEXEC);
				r = -1;
				if (fd >= 0) {
					st_buf_put(&body, "", 0);
					for (;;) {
						st_buf_grow(&body, 65536);
						ssize_t k = read(fd, body.p + body.n, body.cap - body.n - 1);
						if (k < 0 && errno == EINTR)
							continue;
						if (k <= 0) {
							r = k == 0 ? 0 : -1;
							break;
						}
						body.n += (size_t)k;
					}
					close(fd);
				}
				if (r < 0)
					st_seterr("%s: %s", path, alp_errstr(errno));
			} else {
				st_fetch_req req = {.url = u.p,
						    .max_redirects = 10,
						    .redirect_error = "too many redirects",
						    .ud = &body,
						    .on_head = fetch_head,
						    .on_body = collect};
				r = st_fetch(&req) == 0 ? 0 : -1;
				if (r < 0)
					st_seterr("%s-%s: %s: %s", name, version, u.p, st_errmsg());
			}
			if (r == 0) {
				alp_mem mem = {(const uint8_t *)body.p, body.n, 0};
				st_manifest *man;
				alp_extract_stats stats;
				bool pkg_err;
				if (alp_extract(st, t, alp_mem_src(&mem), &info, &man, &stats, &pkg_err) < 0) {
					st_seterr("%s-%s: %s", name, version, st_errmsg());
				} else {
					st_manifest_free(man);
					ret = 0;
				}
			}
			st_buf_free(&u);
			st_buf_free(&body);
		}
	if (!done)
		st_seterr("%s-%s: no repository has it", name, version);
	free(rs);
	free(index);
	return ret;
}
