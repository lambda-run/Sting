/* nix_source.c - Hydra lookups, nix-cache-info, verified narinfos, the
 * parallel closure walk, NAR extraction into the store, the Nix profile
 * and the "nix" re-fetcher (include/sting/nix.h, spec/env.md sections
 * 4.1-4.3, 2.8).
 *
 * Threads: a closure walk runs up to NARINFO_WORKERS threads over a job
 * queue (Hydra lookups, narinfo lookups, the nix-cache-info check), a
 * fetch up to NAR_WORKERS threads over the paths to download; HTTP goes
 * through the shared keep-alive pool of src/fetch.c.
 */
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "sting/fetch.h"
#include "sting/http.h"
#include "sting/json.h"
#include "sting/nix.h"

#define HYDRA_URL "https://hydra.nixos.org/job/nixpkgs/trunk/"
#define MAX_REDIRECTS 10
#define REDIRECT_ERROR "too many redirects"
#define NARINFO_WORKERS 32
#define NAR_WORKERS 16
#define CANCELED "context canceled"

struct st_nix_source {
	st_store *st;
	char *cache; /* as configured: messages, the cache file name */
	char *base;  /* without trailing slashes: URLs */
	st_nix_keys *keys;
	char system[32];
	int64_t ttl; /* seconds */
	int64_t now; /* unix seconds, read once per source (one build) */
	FILE *warn;
	char *hydra_url;
	atomic_bool canceled;
	pthread_mutex_t info_mu;
	bool info_done;
	char *info_err; /* NULL: ok */
};

/* ---- small helpers ---- */

static char *xasprintf(const char *fmt, ...) ST_PRINTF(1, 2);
static char *xasprintf(const char *fmt, ...)
{
	st_buf b = {0};
	va_list ap;
	va_start(ap, fmt);
	char tmp[512];
	int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
	va_end(ap);
	if (n >= 0 && (size_t)n < sizeof tmp) {
		st_buf_put(&b, tmp, (size_t)n);
	} else {
		va_start(ap, fmt);
		st_buf_grow(&b, (size_t)n + 1);
		vsnprintf(b.p, (size_t)n + 1, fmt, ap);
		b.n = (size_t)n;
		va_end(ap);
	}
	if (!b.p)
		st_buf_put(&b, "", 0);
	return b.p;
}

static char *dup_err(void)
{
	const char *e = st_errmsg();
	return st_xstrndup(e, strlen(e));
}

static void warn(st_nix_source *s, const char *msg)
{
	if (!s->warn)
		return;
	flockfile(s->warn);
	fprintf(s->warn, "sting: env: %s\n", msg);
	fflush(s->warn);
	funlockfile(s->warn);
}

/* Reads cache/<rel> of the disk tier; NULL when unreadable. */
static char *read_cache(st_nix_source *s, const char *rel, size_t *n)
{
	char *path = xasprintf("%s/%s", st_store_cache_dir(s->st), rel);
	FILE *f = fopen(path, "rb");
	free(path);
	if (!f)
		return NULL;
	st_buf b = {0};
	char tmp[16384];
	size_t r;
	while ((r = fread(tmp, 1, sizeof tmp, f)) > 0)
		st_buf_put(&b, tmp, r);
	bool err = ferror(f);
	fclose(f);
	if (err) {
		st_buf_free(&b);
		return NULL;
	}
	if (!b.p)
		st_buf_put(&b, "", 0);
	*n = b.n;
	return b.p;
}

/* The `fetched` time of a .meta file (the first parsable line). */
static bool read_meta(st_nix_source *s, const char *rel, int64_t *fetched)
{
	size_t n;
	char *text = read_cache(s, rel, &n);
	if (!text)
		return false;
	bool ok = false;
	const char *p = text, *end = text + n;
	while (p <= end && !ok) {
		const char *nl = memchr(p, '\n', (size_t)(end - p));
		if (!nl)
			nl = end;
		size_t ln = (size_t)(nl - p);
		if (ln > 8 && !memcmp(p, "fetched ", 8)) {
			/* strconv.ParseInt(v, 10, 64) */
			const char *v = p + 8;
			size_t vn = ln - 8, i = 0;
			bool neg = false;
			if (v[0] == '+' || v[0] == '-') {
				neg = v[0] == '-';
				i = 1;
			}
			if (i < vn) {
				uint64_t x = 0;
				bool good = true;
				for (; i < vn && good; i++) {
					if (v[i] < '0' || v[i] > '9' || x > (UINT64_MAX - 9) / 10)
						good = false;
					else
						x = x * 10 + (uint64_t)(v[i] - '0');
				}
				if (good && (neg ? x <= (uint64_t)INT64_MAX + 1 : x <= (uint64_t)INT64_MAX)) {
					*fetched = neg ? (int64_t)(0 - x) : (int64_t)x;
					ok = true;
				}
			}
		}
		p = nl + 1;
	}
	free(text);
	return ok;
}

/* <age> of section 3.2: ⌊age⌋ in the largest unit of d, h, m that is at
 * least 1, else seconds; a negative age is 0s. */
static void fmt_age(int64_t sec, char out[32])
{
	if (sec >= 86400)
		snprintf(out, 32, "%lldd", (long long)(sec / 86400));
	else if (sec >= 3600)
		snprintf(out, 32, "%lldh", (long long)(sec / 3600));
	else if (sec >= 60)
		snprintf(out, 32, "%lldm", (long long)(sec / 60));
	else
		snprintf(out, 32, "%llds", (long long)(sec < 0 ? 0 : sec));
}

/* A GET of a small document: 0 with the 200 body; -1 with *status (0 for
 * a transport failure) and st_err = "HTTP <n>" or the transport text. */
static int get_doc(st_nix_source *s, const char *url, const char *accept, st_buf *body, int *status)
{
	if (atomic_load(&s->canceled)) {
		*status = 0;
		st_seterr(CANCELED);
		return -1;
	}
	return st_fetch_doc(url, accept, MAX_REDIRECTS, REDIRECT_ERROR, body, status);
}

typedef int (*valid_fn)(st_nix_source *s, const char *data, size_t n, void *ud);

/* The TTL rule of Hydra answers and nix-cache-info (Go's Source.cached).
 * not_found, when set, is the error of an HTTP 404. Returns the document
 * (malloc'd, *n) or NULL with st_err. */
static char *cached(st_nix_source *s, const char *url, const char *rel, const char *meta_rel, const char *accept,
		    const char *not_found, valid_fn valid, void *ud, size_t *n)
{
	int64_t now = s->now;
	int64_t fetched = 0;
	bool have_meta = read_meta(s, meta_rel, &fetched);
	size_t on = 0;
	char *old = read_cache(s, rel, &on);
	bool have_old = have_meta && old && valid(s, old, on, ud) == 0;
	int64_t age = now - fetched;
	if (have_old && age < s->ttl) {
		*n = on;
		return old;
	}
	st_buf body = {0};
	int status = 0;
	int r = get_doc(s, url, accept, &body, &status);
	if (r < 0 && not_found && status == 404) {
		st_seterr("%s", not_found);
		st_buf_free(&body);
		free(old);
		return NULL;
	}
	if (r == 0) {
		free(old);
		if (!body.p)
			st_buf_put(&body, "", 0);
		if (valid(s, body.p, body.n, ud) < 0) {
			st_buf_free(&body);
			return NULL;
		}
		char meta[64];
		int mn = snprintf(meta, sizeof meta, "fetched %lld\n", (long long)now);
		if (st_store_write_cache(s->st, rel, body.p, body.n) < 0 ||
		    st_store_write_cache(s->st, meta_rel, meta, (size_t)mn) < 0) {
			st_buf_free(&body);
			return NULL;
		}
		*n = body.n;
		return body.p;
	}
	st_buf_free(&body);
	if (atomic_load(&s->canceled)) {
		free(old);
		st_seterr(CANCELED);
		return NULL;
	}
	char *why = dup_err();
	if (have_old) {
		char a[32];
		fmt_age(age, a);
		char *msg = xasprintf("%s: %s; using the answer fetched %s ago", url, why, a);
		warn(s, msg);
		free(msg);
		free(why);
		*n = on;
		return old;
	}
	free(old);
	st_seterr("%s: %s", url, why);
	free(why);
	return NULL;
}

/* ---- the source ---- */

st_nix_source *st_nix_source_new(st_store *st, const st_nix_config *cfg, FILE *warn_to)
{
	st_nix_keys *keys = st_nix_keys_parse(cfg->keys, cfg->n_keys);
	if (!keys) {
		st_seterr("env.nix_keys: not <name>:<base64 of 32 bytes>");
		return NULL;
	}
	st_nix_source *s = st_xcalloc(1, sizeof *s);
	s->st = st;
	s->cache = st_xstrndup(cfg->cache, strlen(cfg->cache));
	size_t bn = strlen(cfg->cache);
	while (bn && cfg->cache[bn - 1] == '/')
		bn--;
	s->base = st_xstrndup(cfg->cache, bn);
	s->keys = keys;
	snprintf(s->system, sizeof s->system, "%s-linux", cfg->arch ? cfg->arch : "");
	s->ttl = cfg->ttl;
	s->now = st_now_ns() / 1000000000;
	s->warn = warn_to;
	s->hydra_url = st_xstrndup(HYDRA_URL, strlen(HYDRA_URL));
	atomic_init(&s->canceled, false);
	pthread_mutex_init(&s->info_mu, NULL);
	return s;
}

void st_nix_source_set_hydra(st_nix_source *s, const char *url)
{
	free(s->hydra_url);
	s->hydra_url = st_xstrndup(url, strlen(url));
}

void st_nix_source_free(st_nix_source *s)
{
	if (!s)
		return;
	free(s->cache);
	free(s->base);
	st_nix_keys_free(s->keys);
	free(s->hydra_url);
	free(s->info_err);
	pthread_mutex_destroy(&s->info_mu);
	free(s);
}

void st_nix_cancel(st_nix_source *s)
{
	atomic_store(&s->canceled, true);
}

static int valid_cache_info(st_nix_source *s, const char *data, size_t n, void *ud)
{
	const char *dir = "";
	size_t dn = 0;
	const char *p = data, *end = data + n;
	while (p <= end) {
		const char *nl = memchr(p, '\n', (size_t)(end - p));
		if (!nl)
			nl = end;
		size_t ln = (size_t)(nl - p);
		if (ln >= 10 && !memcmp(p, "StoreDir: ", 10)) {
			dir = p + 10;
			dn = ln - 10;
		}
		p = nl + 1;
	}
	if (dn != strlen(ST_NIX_STORE_DIR) || memcmp(dir, ST_NIX_STORE_DIR, dn)) {
		st_seterr("%s: StoreDir is \"%.*s\", not /nix/store", s->cache, (int)dn, dir);
		return -1;
	}
	return 0;
}

/* The cache's nix-cache-info, checked once per source (section 4.2). */
static int cache_info(st_nix_source *s)
{
	pthread_mutex_lock(&s->info_mu);
	if (!s->info_done) {
		uint8_t sum[20];
		char name[64];
		if (st_digest(ST_SHA1, s->cache, strlen(s->cache), sum) < 0) {
			s->info_err = dup_err();
		} else {
			snprintf(name, sizeof name, "nix-cache-info.%02x%02x%02x%02x", sum[0], sum[1], sum[2], sum[3]);
			char *meta = xasprintf("%s.meta", name);
			char *url = xasprintf("%s/nix-cache-info", s->base);
			size_t n;
			char *doc = cached(s, url, name, meta, NULL, NULL, valid_cache_info, NULL, &n);
			if (!doc)
				s->info_err = dup_err();
			free(doc);
			free(url);
			free(meta);
		}
		s->info_done = true;
	}
	char *err = s->info_err ? st_xstrndup(s->info_err, strlen(s->info_err)) : NULL;
	pthread_mutex_unlock(&s->info_mu);
	if (err) {
		st_seterr("%s", err);
		free(err);
		return -1;
	}
	return 0;
}

/* buildoutputs.out.path of a Hydra build as Go's encoding/json fills
 *   struct { BuildOutputs map[string]struct{ Path string `json:"path"` } `json:"buildoutputs"` }
 * (field names matched case-insensitively, the last match wins, map
 * entries accumulate, null resets): the store path base, malloc'd. */
static char *hydra_out(const char *data, size_t n)
{
	st_arena *a = st_arena_new(16384);
	st_json *root = st_json_parse(a, data, n);
	char *out = NULL;
	if (!root || (root->type != ST_JSON_OBJECT && root->type != ST_JSON_NULL)) {
		st_arena_free(a);
		return NULL;
	}
	bool have_out = false, failed = false;
	const char *path = "";
	size_t path_n = 0;
	for (const st_json *m = root->type == ST_JSON_OBJECT ? root->child : NULL; m && !failed; m = m->next) {
		if (m->key_n != 12 || strncasecmp(m->key, "buildoutputs", 12))
			continue;
		if (m->type == ST_JSON_NULL) {
			have_out = false;
			continue;
		}
		if (m->type != ST_JSON_OBJECT) {
			failed = true;
			break;
		}
		for (const st_json *o = m->child; o; o = o->next) {
			/* every map value must decode */
			const char *p = "";
			size_t pn = 0;
			if (o->type == ST_JSON_OBJECT) {
				for (const st_json *f = o->child; f; f = f->next) {
					if (f->key_n != 4 || strncasecmp(f->key, "path", 4))
						continue;
					if (f->type == ST_JSON_STRING) {
						p = f->s;
						pn = f->n;
					} else if (f->type != ST_JSON_NULL) {
						failed = true;
					}
				}
			} else if (o->type != ST_JSON_NULL) {
				failed = true;
			}
			if (o->key_n == 3 && !memcmp(o->key, "out", 3)) {
				have_out = true;
				path = p;
				path_n = pn;
			}
		}
	}
	static const char prefix[] = ST_NIX_STORE_DIR "/";
	if (!failed && have_out && path_n > sizeof prefix - 1 && !memcmp(path, prefix, sizeof prefix - 1) &&
	    !memchr(path, 0, path_n) && st_nix_valid_base(path + sizeof prefix - 1, path_n - (sizeof prefix - 1)))
		out = st_xstrndup(path + sizeof prefix - 1, path_n - (sizeof prefix - 1));
	st_arena_free(a);
	return out;
}

typedef struct {
	const char *missing;
} hydra_ctx;

static int valid_hydra(st_nix_source *s, const char *data, size_t n, void *ud)
{
	char *b = hydra_out(data, n);
	if (!b) {
		st_seterr("%s", ((hydra_ctx *)ud)->missing);
		return -1;
	}
	free(b);
	return 0;
}

/* nix:<attr> -> store path base (malloc'd). */
static char *lookup_attr(st_nix_source *s, const char *attr)
{
	char *job = xasprintf("%s.%s", attr, s->system);
	char *missing = xasprintf("nix:%s: no finished Hydra build of nixpkgs/trunk/%s", attr, job);
	char *rel = xasprintf("hydra/%s.json", job);
	char *meta = xasprintf("%s.meta", rel);
	char *url = xasprintf("%s%s/latest-finished", s->hydra_url, job);
	hydra_ctx hc = {missing};
	size_t n;
	char *doc = cached(s, url, rel, meta, "application/json", missing, valid_hydra, &hc, &n);
	char *base = doc ? hydra_out(doc, n) : NULL;
	free(doc);
	free(url);
	free(meta);
	free(rel);
	free(missing);
	free(job);
	return base;
}

char *st_nix_fresh_hydra(st_nix_source *s, const char *attr)
{
	char *job = xasprintf("%s.%s", attr, s->system);
	char *rel = xasprintf("hydra/%s.json", job);
	char *meta = xasprintf("%s.meta", rel);
	int64_t fetched;
	char *out = NULL;
	if (read_meta(s, meta, &fetched) && s->now - fetched < s->ttl) {
		size_t n;
		char *doc = read_cache(s, rel, &n);
		char *base = doc ? hydra_out(doc, n) : NULL;
		if (base)
			out = xasprintf(ST_NIX_STORE_DIR "/%s", base);
		free(base);
		free(doc);
	}
	free(meta);
	free(rel);
	free(job);
	return out;
}

/* The verified narinfo of base: cache/narinfo/<hash>.narinfo when present,
 * else from the binary cache, written there once verified. */
static st_narinfo *narinfo(st_nix_source *s, const char *base)
{
	char *rel = xasprintf("narinfo/%.32s.narinfo", base);
	size_t n = 0;
	char *data = read_cache(s, rel, &n);
	bool from_cache = data != NULL;
	if (!from_cache) {
		if (cache_info(s) < 0) {
			free(rel);
			return NULL;
		}
		char *url = xasprintf("%s/%.32s.narinfo", s->base, base);
		st_buf body = {0};
		int status;
		if (get_doc(s, url, NULL, &body, &status) < 0) {
			if (status == 404)
				st_seterr(ST_NIX_STORE_DIR "/%s: no narinfo in %s", base, s->cache);
			else if (atomic_load(&s->canceled))
				st_seterr(CANCELED);
			else {
				char *why = dup_err();
				st_seterr("%s: %s", url, why);
				free(why);
			}
			st_buf_free(&body);
			free(url);
			free(rel);
			return NULL;
		}
		free(url);
		if (!body.p)
			st_buf_put(&body, "", 0);
		data = body.p;
		n = body.n;
	}
	st_narinfo *ni = st_narinfo_parse(data, n, base);
	if (!ni) {
		char *why = dup_err();
		st_seterr(ST_NIX_STORE_DIR "/%s: corrupt narinfo (%s)", base, why);
		free(why);
	} else {
		int v = st_narinfo_verify(ni, s->keys);
		const char *err = NULL;
		if (v < 0)
			err = "";
		else if (v == 0)
			err = "no valid signature from a trusted key";
		else if (!st_nix_compression_supported(ni->compression))
			err = "unsupported";
		if (err) {
			if (!strcmp(err, "unsupported"))
				st_seterr(ST_NIX_STORE_DIR "/%s: unsupported compression \"%s\"", base, ni->compression);
			else if (*err)
				st_seterr(ST_NIX_STORE_DIR "/%s: %s", base, err);
			st_narinfo_free(ni);
			ni = NULL;
		} else if (!from_cache && st_store_write_cache(s->st, rel, data, n) < 0) {
			st_narinfo_free(ni);
			ni = NULL;
		}
	}
	free(data);
	free(rel);
	return ni;
}

/* ---- extraction into the store ---- */

/* Files up to ASYNC_MAX bytes are copied out of the stream and stored by
 * OBJECT_WRITERS threads per NAR, so object creation overlaps with
 * parsing; larger files are written while they stream. Every object goes
 * into the NAR's batch, published (one shared syncfs in the disk tier)
 * once the NAR is verified. */
#define ASYNC_MAX (1u << 20)
#define OBJECT_WRITERS 4
#define QUEUE_LEN (2 * OBJECT_WRITERS)

typedef struct {
	uint8_t *data;
	size_t n;
	uint32_t mode;
} wjob;

typedef struct {
	st_batch *batch;
	pthread_mutex_t mu;
	pthread_cond_t cv;
	wjob q[QUEUE_LEN];
	size_t head, count;
	bool closed;
	char *err; /* the first write error */
	pthread_t tid[OBJECT_WRITERS];
	int threads;
} obj_sink;

typedef struct {
	st_objw *w;    /* streamed */
	uint8_t *data; /* buffered */
	size_t n;
	uint32_t mode;
} ofile;

static void *writer(void *arg)
{
	obj_sink *o = arg;
	pthread_mutex_lock(&o->mu);
	for (;;) {
		while (!o->count && !o->closed)
			pthread_cond_wait(&o->cv, &o->mu);
		if (!o->count)
			break;
		wjob j = o->q[o->head];
		o->head = (o->head + 1) % QUEUE_LEN;
		o->count--;
		bool failed = o->err != NULL;
		pthread_cond_broadcast(&o->cv);
		pthread_mutex_unlock(&o->mu);
		st_object obj;
		int r = failed ? 0 : st_batch_put(o->batch, j.data, j.n, j.mode, &obj);
		free(j.data);
		pthread_mutex_lock(&o->mu);
		if (r < 0 && !o->err)
			o->err = dup_err();
	}
	pthread_mutex_unlock(&o->mu);
	return NULL;
}

static void *os_begin(void *ud, uint64_t size, uint32_t mode)
{
	obj_sink *o = ud;
	ofile *f = st_xcalloc(1, sizeof *f);
	f->mode = mode;
	if (size <= ASYNC_MAX) {
		f->data = st_xmalloc(size ? (size_t)size : 1);
		return f;
	}
	f->w = st_batch_objw(o->batch, mode);
	if (!f->w) {
		free(f);
		return NULL;
	}
	return f;
}

static int os_write(void *ud, void *fv, const void *p, size_t n)
{
	ofile *f = fv;
	if (f->w)
		return st_objw_write(f->w, p, n);
	memcpy(f->data + f->n, p, n);
	f->n += n;
	return 0;
}

static int os_end(void *ud, void *fv, const uint8_t sum[32])
{
	obj_sink *o = ud;
	ofile *f = fv;
	if (f->w) {
		st_object obj;
		int r = st_objw_commit(f->w, &obj);
		free(f);
		return r;
	}
	pthread_mutex_lock(&o->mu);
	if (o->threads < OBJECT_WRITERS && o->count >= (size_t)o->threads &&
	    pthread_create(&o->tid[o->threads], NULL, writer, o) == 0)
		o->threads++;
	while (o->count == QUEUE_LEN)
		pthread_cond_wait(&o->cv, &o->mu);
	o->q[(o->head + o->count) % QUEUE_LEN] = (wjob){f->data, f->n, f->mode};
	o->count++;
	pthread_cond_broadcast(&o->cv);
	pthread_mutex_unlock(&o->mu);
	free(f);
	return 0;
}

static void os_abort(void *ud, void *fv)
{
	ofile *f = fv;
	if (f->w)
		st_objw_abort(f->w);
	free(f->data);
	free(f);
}

/* Waits for every queued object; the first write error. Idempotent. */
static int os_flush(void *ud)
{
	obj_sink *o = ud;
	pthread_mutex_lock(&o->mu);
	o->closed = true;
	pthread_cond_broadcast(&o->cv);
	int threads = o->threads;
	o->threads = 0;
	pthread_mutex_unlock(&o->mu);
	for (int i = 0; i < threads; i++)
		pthread_join(o->tid[i], NULL);
	/* without a writer thread (creation failed) store what is left here */
	while (o->count) {
		wjob j = o->q[o->head];
		o->head = (o->head + 1) % QUEUE_LEN;
		o->count--;
		st_object obj;
		if (!o->err && st_batch_put(o->batch, j.data, j.n, j.mode, &obj) < 0)
			o->err = dup_err();
		free(j.data);
	}
	if (o->err) {
		st_seterr("%s", o->err);
		return -1;
	}
	return 0;
}

typedef struct {
	st_nix_source *s;
	st_nix_unpack *u;
	int status;
	bool unpack_failed;
} nar_get;

static int ng_head(void *ud, const st_fetch_head *h)
{
	nar_get *g = ud;
	g->status = h->status;
	return h->status == 200 ? 0 : 1;
}

static int ng_body(void *ud, const void *p, size_t n)
{
	nar_get *g = ud;
	if (atomic_load(&g->s->canceled)) {
		st_seterr(CANCELED);
		return -1;
	}
	if (st_nix_unpack_feed(g->u, p, n) < 0) {
		g->unpack_failed = true;
		return -1;
	}
	return 0;
}

/* Downloads ni's NAR and unpacks it into tier t; the unpacked state
 * (entries) is returned, NULL with st_err. */
static st_nix_unpack *extract(st_nix_source *s, st_tier t, const st_narinfo *ni)
{
	obj_sink os = {.batch = st_store_batch(s->st, t)};
	if (!os.batch)
		return NULL;
	pthread_mutex_init(&os.mu, NULL);
	pthread_cond_init(&os.cv, NULL);
	st_nar_sink sink = {&os, os_begin, os_write, os_end, os_abort, os_flush};
	st_nix_unpack *u = st_nix_unpack_new(ni, &sink);
	if (!u) {
		st_batch_abort(os.batch);
		pthread_mutex_destroy(&os.mu);
		pthread_cond_destroy(&os.cv);
		return NULL;
	}
	char *url = xasprintf("%s/%s", s->base, ni->url);
	nar_get g = {.s = s, .u = u};
	st_fetch_req rq = {.url = url,
			   .max_redirects = MAX_REDIRECTS,
			   .redirect_error = REDIRECT_ERROR,
			   .ud = &g,
			   .on_head = ng_head,
			   .on_body = ng_body};
	int r = atomic_load(&s->canceled) ? (st_seterr(CANCELED), -1) : st_fetch(&rq);
	if (r == 0 && g.status != 200) {
		st_seterr("%s: HTTP %d", url, g.status);
		r = -1;
	} else if (r == 0) {
		r = st_nix_unpack_finish(u);
	} else if (r == -1 && !atomic_load(&s->canceled)) {
		char *why = dup_err();
		st_seterr("%s: %s", url, why);
		free(why);
	} else if (r == ST_FETCH_ABORTED) {
		r = -1; /* the unpack error or "canceled" is in st_err */
	}
	free(url);
	if (r == 0) {
		/* verified: publish the NAR's objects before its manifest */
		r = os_flush(&os);
		st_batch *b = os.batch;
		os.batch = NULL;
		if (r == 0)
			r = st_batch_commit(b, NULL, NULL);
		else
			st_batch_abort(b);
	}
	if (r < 0) {
		char *why = dup_err();
		st_nix_unpack_free(u);
		os_flush(&os);
		st_batch_abort(os.batch);
		st_seterr("%s", why);
		free(why);
		u = NULL;
	}
	free(os.err);
	pthread_mutex_destroy(&os.mu);
	pthread_cond_destroy(&os.cv);
	return u;
}

/* ---- closures ---- */

typedef struct {
	char *base;
	char id[65];          /* "" until known */
	st_manifest *m;       /* the package manifest once known */
	st_narinfo *info;     /* when id is not known at resolve time */
	const char **refs;
	size_t n_refs;
	char *err;
	int64_t file_bytes;
} path_state;

struct st_nix_closure {
	st_nix_source *s;
	char **roots; /* bases of the world's nix: entries, world order */
	size_t n_roots;
	path_state **paths;
	size_t n_paths, cap_paths;
	path_state **sorted;
	st_pkgref *refs; /* sorted, for known/fetch */
	char **labels;
	st_entry *profile;
	size_t n_profile;
	st_arena *arena;
	/* the walk */
	pthread_mutex_t mu;
	pthread_cond_t cv;
};

/* A job of the walk. */
typedef enum { J_PATH, J_HYDRA, J_INFO } job_kind;
typedef struct job {
	job_kind kind;
	path_state *p;
	size_t root; /* J_HYDRA: index into roots / errs */
	const char *attr;
	struct job *next;
} job;

typedef struct {
	st_nix_closure *c;
	char **errs; /* per world nix: entry, J_HYDRA errors */
	job *head, *tail;
	int active, threads, idle;
	pthread_t tid[NARINFO_WORKERS];
	bool stop;
} walk;

static void push_job(walk *w, job *j)
{
	/* called with c->mu held */
	j->next = NULL;
	if (w->tail)
		w->tail->next = j;
	else
		w->head = j;
	w->tail = j;
	pthread_cond_signal(&w->c->cv);
}

static void *walk_worker(void *arg);

/* Adds a path unless seen (c->mu held). */
static void visit(walk *w, const char *base)
{
	st_nix_closure *c = w->c;
	for (size_t i = 0; i < c->n_paths; i++)
		if (!strcmp(c->paths[i]->base, base))
			return;
	path_state *p = st_xcalloc(1, sizeof *p);
	p->base = st_xstrndup(base, strlen(base));
	if (c->n_paths == c->cap_paths) {
		c->cap_paths = c->cap_paths ? 2 * c->cap_paths : 32;
		c->paths = st_xrealloc(c->paths, c->cap_paths * sizeof *c->paths);
	}
	c->paths[c->n_paths++] = p;
	job *j = st_xcalloc(1, sizeof *j);
	j->kind = J_PATH;
	j->p = p;
	push_job(w, j);
}

/* Fills a path's references from its manifest (when keys/nix-<hash>
 * exists) or its verified narinfo. */
static int lookup(st_nix_source *s, path_state *p)
{
	char name[64];
	snprintf(name, sizeof name, "nix-%.32s", p->base);
	char id[65];
	int k = st_store_key(s->st, name, id);
	if (k < 0)
		return -1;
	if (k == 1) {
		st_manifest *m = st_store_manifest(s->st, id);
		if (!m)
			return -1;
		memcpy(p->id, id, 65);
		p->m = m;
		size_t n = 0;
		for (size_t i = 0; i < m->n_meta; i++)
			if (!strcmp(m->meta[i].key, "reference") && m->meta[i].n == 1)
				n++;
		p->refs = st_xcalloc(n ? n : 1, sizeof *p->refs);
		for (size_t i = 0; i < m->n_meta; i++)
			if (!strcmp(m->meta[i].key, "reference") && m->meta[i].n == 1)
				p->refs[p->n_refs++] = m->meta[i].fields[0];
		return 0;
	}
	st_narinfo *ni = narinfo(s, p->base);
	if (!ni)
		return -1;
	p->info = ni;
	p->refs = st_xcalloc(ni->n_refs ? ni->n_refs : 1, sizeof *p->refs);
	for (size_t i = 0; i < ni->n_refs; i++)
		p->refs[p->n_refs++] = ni->refs[i];
	return 0;
}

static void run_job(walk *w, job *j)
{
	st_nix_closure *c = w->c;
	st_nix_source *s = c->s;
	switch (j->kind) {
	case J_INFO: cache_info(s); return;
	case J_HYDRA: {
		char *base = atomic_load(&s->canceled) ? (st_seterr(CANCELED), NULL) : lookup_attr(s, j->attr);
		pthread_mutex_lock(&c->mu);
		if (!base) {
			w->errs[j->root] = dup_err();
		} else {
			c->roots[j->root] = base;
			visit(w, base);
		}
		pthread_mutex_unlock(&c->mu);
		return;
	}
	case J_PATH: {
		path_state *p = j->p;
		int r = atomic_load(&s->canceled) ? (st_seterr(CANCELED), -1) : lookup(s, p);
		pthread_mutex_lock(&c->mu);
		if (r < 0) {
			p->err = dup_err();
		} else {
			for (size_t i = 0; i < p->n_refs; i++)
				if (strcmp(p->refs[i], p->base))
					visit(w, p->refs[i]);
		}
		pthread_mutex_unlock(&c->mu);
		return;
	}
	}
}

/* Starts a worker when every running one is busy (c->mu held). */
static void maybe_spawn(walk *w)
{
	if (w->head && w->idle == 0 && w->threads < NARINFO_WORKERS) {
		if (pthread_create(&w->tid[w->threads], NULL, walk_worker, w) == 0)
			w->threads++;
	}
}

static void *walk_worker(void *arg)
{
	walk *w = arg;
	st_nix_closure *c = w->c;
	pthread_mutex_lock(&c->mu);
	for (;;) {
		while (!w->head && w->active > 0) {
			w->idle++;
			pthread_cond_wait(&c->cv, &c->mu);
			w->idle--;
		}
		if (!w->head) {
			pthread_cond_broadcast(&c->cv);
			break;
		}
		job *j = w->head;
		w->head = j->next;
		if (!w->head)
			w->tail = NULL;
		w->active++;
		maybe_spawn(w);
		pthread_mutex_unlock(&c->mu);
		run_job(w, j);
		free(j);
		pthread_mutex_lock(&c->mu);
		w->active--;
		maybe_spawn(w);
		if (!w->head && w->active == 0)
			pthread_cond_broadcast(&c->cv);
	}
	pthread_mutex_unlock(&c->mu);
	return NULL;
}

static int cmp_path(const void *a, const void *b)
{
	return strcmp((*(path_state *const *)a)->base, (*(path_state *const *)b)->base);
}

void st_nix_closure_free(st_nix_closure *c)
{
	if (!c)
		return;
	for (size_t i = 0; i < c->n_roots; i++)
		free(c->roots[i]);
	free(c->roots);
	for (size_t i = 0; i < c->n_paths; i++) {
		path_state *p = c->paths[i];
		free(p->base);
		st_manifest_free(p->m);
		st_narinfo_free(p->info);
		free(p->refs);
		free(p->err);
		free(p);
	}
	free(c->paths);
	free(c->sorted);
	free(c->refs);
	if (c->labels)
		for (size_t i = 0; i < c->n_paths; i++)
			free(c->labels[i]);
	free(c->labels);
	free(c->profile);
	if (c->arena)
		st_arena_free(c->arena);
	pthread_mutex_destroy(&c->mu);
	pthread_cond_destroy(&c->cv);
	free(c);
}

st_nix_closure *st_nix_resolve(st_nix_source *s, const char *const *world, size_t n)
{
	st_nix_closure *c = st_xcalloc(1, sizeof *c);
	c->s = s;
	pthread_mutex_init(&c->mu, NULL);
	pthread_cond_init(&c->cv, NULL);
	c->roots = st_xcalloc(n ? n : 1, sizeof *c->roots);
	walk w = {.c = c};
	w.errs = st_xcalloc(n ? n : 1, sizeof *w.errs);
	bool hydra = false;
	pthread_mutex_lock(&c->mu);
	for (size_t i = 0; i < n; i++) {
		if (strncmp(world[i], "nix:", 4))
			continue;
		st_nix_spec sp;
		if (!st_nix_spec_parse(world[i], &sp)) {
			pthread_mutex_unlock(&c->mu);
			st_seterr("\"%s\" is not a package (name[@tag][op version], nix:<attribute> or "
				  "nix:/nix/store/<hash>-<name>)",
				  world[i]);
			free(w.errs);
			/* nothing was queued for earlier entries: jobs are freed below */
			for (job *j = w.head; j;) {
				job *nx = j->next;
				free(j);
				j = nx;
			}
			st_nix_closure_free(c);
			return NULL;
		}
		size_t r = c->n_roots++;
		if (sp.base_len) {
			c->roots[r] = st_xstrndup(sp.base, sp.base_len);
			visit(&w, c->roots[r]);
			continue;
		}
		hydra = true;
		job *j = st_xcalloc(1, sizeof *j);
		j->kind = J_HYDRA;
		j->root = r;
		j->attr = sp.attr;
		push_job(&w, j);
	}
	if (hydra) {
		/* Hydra answers take a second; the binary cache's connection and
		 * nix-cache-info are ready by then (its error, if any, is
		 * reported when a narinfo or NAR is needed). */
		job *j = st_xcalloc(1, sizeof *j);
		j->kind = J_INFO;
		push_job(&w, j);
	}
	maybe_spawn(&w);
	pthread_mutex_unlock(&c->mu);
	/* Join: workers exit once the queue is empty and nothing runs; a
	 * worker may spawn others, so join until the count is stable. */
	for (int joined = 0;;) {
		pthread_mutex_lock(&c->mu);
		int threads = w.threads;
		pthread_mutex_unlock(&c->mu);
		if (joined == threads)
			break;
		for (; joined < threads; joined++)
			pthread_join(w.tid[joined], NULL);
	}
	const char *err = NULL;
	for (size_t i = 0; i < c->n_roots && !err; i++)
		if (w.errs[i])
			err = w.errs[i];
	c->sorted = st_xcalloc(c->n_paths ? c->n_paths : 1, sizeof *c->sorted);
	if (c->n_paths) {
		memcpy(c->sorted, c->paths, c->n_paths * sizeof *c->sorted);
		qsort(c->sorted, c->n_paths, sizeof *c->sorted, cmp_path);
	}
	for (size_t i = 0; i < c->n_paths && !err; i++)
		if (c->sorted[i]->err)
			err = c->sorted[i]->err;
	if (err) {
		st_seterr("%s", err);
		for (size_t i = 0; i < c->n_roots; i++)
			free(w.errs[i]);
		free(w.errs);
		st_nix_closure_free(c);
		return NULL;
	}
	free(w.errs);
	c->labels = st_xcalloc(c->n_paths ? c->n_paths : 1, sizeof *c->labels);
	c->refs = st_xcalloc(c->n_paths ? c->n_paths : 1, sizeof *c->refs);
	for (size_t i = 0; i < c->n_paths; i++) {
		c->labels[i] = xasprintf(ST_NIX_STORE_DIR "/%s", c->sorted[i]->base);
		c->refs[i] = (st_pkgref){.id = c->sorted[i]->id, .label = c->labels[i]};
	}
	return c;
}

size_t st_nix_closure_paths(const st_nix_closure *c)
{
	return c->n_paths;
}

int64_t st_nix_closure_need(const st_nix_closure *c)
{
	int64_t n = 0;
	for (size_t i = 0; i < c->n_paths; i++)
		if (!c->sorted[i]->id[0])
			n += (int64_t)c->sorted[i]->info->nar_size;
	return n;
}

bool st_nix_closure_known(const st_nix_closure *c, const st_pkgref **refs, size_t *n)
{
	for (size_t i = 0; i < c->n_paths; i++)
		if (!c->sorted[i]->id[0])
			return false;
	*refs = c->refs;
	*n = c->n_paths;
	return true;
}

/* ---- fetch ---- */

typedef struct {
	st_nix_closure *c;
	st_tier tier;
	path_state **todo;
	size_t n_todo;
	atomic_size_t next;
} fetch_run;

/* Downloads and extracts one path, publishes its manifest and key. */
static int fetch_path(st_nix_source *s, st_tier t, path_state *p)
{
	st_nix_unpack *u = extract(s, t, p->info);
	if (!u)
		return -1;
	size_t ne;
	const st_entry *e = st_nix_unpack_entries(u, &ne);
	st_manifest *m = st_nix_manifest(p->info, e, ne);
	p->file_bytes = (int64_t)st_nix_unpack_file_bytes(u);
	st_nix_unpack_free(u);
	char id[65];
	if (st_store_put_manifest(s->st, m, id) < 0) {
		st_manifest_free(m);
		return -1;
	}
	char name[64];
	snprintf(name, sizeof name, "nix-%.32s", p->base);
	if (st_store_set_key(s->st, name, id) < 0) {
		st_manifest_free(m);
		return -1;
	}
	memcpy(p->id, id, 65);
	p->m = m;
	return 0;
}

static void *fetch_worker(void *arg)
{
	fetch_run *f = arg;
	for (;;) {
		size_t i = atomic_fetch_add(&f->next, 1);
		if (i >= f->n_todo)
			return NULL;
		path_state *p = f->todo[i];
		if (fetch_path(f->c->s, f->tier, p) < 0)
			p->err = dup_err();
	}
}

/* The profile entries of section 4.3. */
static void make_profile(st_nix_closure *c)
{
	size_t cap = 2;
	for (size_t r = 0; r < c->n_roots; r++)
		for (size_t i = 0; i < c->n_paths; i++)
			if (!strcmp(c->paths[i]->base, c->roots[r]))
				cap += c->paths[i]->m->n_ent;
	c->profile = st_xcalloc(cap, sizeof *c->profile);
	c->arena = st_arena_new(16384);
	c->profile[c->n_profile++] = (st_entry){.type = ST_ENT_DIR, .mode = 0755, .path = "nix/profile"};
	c->profile[c->n_profile++] = (st_entry){.type = ST_ENT_DIR, .mode = 0755, .path = "nix/profile/bin"};
	size_t first_link = c->n_profile;
	for (size_t r = 0; r < c->n_roots; r++) {
		path_state *p = NULL;
		for (size_t i = 0; i < c->n_paths && !p; i++)
			if (!strcmp(c->paths[i]->base, c->roots[r]))
				p = c->paths[i];
		char *prefix = xasprintf("nix/store/%s/bin/", p->base);
		size_t pn = strlen(prefix);
		for (size_t i = 0; i < p->m->n_ent; i++) {
			const char *path = p->m->ent[i].path;
			if (strncmp(path, prefix, pn))
				continue;
			const char *x = path + pn;
			if (!*x || strchr(x, '/'))
				continue;
			bool taken = false;
			for (size_t k = first_link; k < c->n_profile && !taken; k++)
				taken = !strcmp(c->profile[k].path + strlen("nix/profile/bin/"), x);
			if (taken)
				continue;
			size_t xn = strlen(x);
			char *lp = st_arena_alloc(c->arena, 16 + xn + 1);
			memcpy(lp, "nix/profile/bin/", 16);
			memcpy(lp + 16, x, xn + 1);
			char *tg = st_arena_alloc(c->arena, 1 + pn + xn + 1);
			tg[0] = '/';
			memcpy(tg + 1, prefix, pn);
			memcpy(tg + 1 + pn, x, xn + 1);
			c->profile[c->n_profile++] = (st_entry){.type = ST_ENT_SYMLINK, .mode = 0777, .path = lp, .target = tg};
		}
		free(prefix);
	}
}

int st_nix_fetch(st_nix_closure *c, st_tier t, st_nix_result *out)
{
	st_nix_source *s = c->s;
	memset(out, 0, sizeof *out);
	out->start_ns = st_mono_ns();
	fetch_run f = {.c = c, .tier = t};
	f.todo = st_xcalloc(c->n_paths ? c->n_paths : 1, sizeof *f.todo);
	for (size_t i = 0; i < c->n_paths; i++)
		if (!c->sorted[i]->id[0])
			f.todo[f.n_todo++] = c->sorted[i];
	atomic_init(&f.next, 0);
	if (f.n_todo && cache_info(s) < 0) {
		free(f.todo);
		return -1;
	}
	size_t nthreads = f.n_todo < NAR_WORKERS ? f.n_todo : NAR_WORKERS;
	pthread_t tid[NAR_WORKERS];
	size_t started = 0;
	for (; started < nthreads; started++)
		if (pthread_create(&tid[started], NULL, fetch_worker, &f) != 0)
			break;
	if (f.n_todo && started == 0)
		fetch_worker(&f);
	for (size_t i = 0; i < started; i++)
		pthread_join(tid[i], NULL);
	for (size_t i = 0; i < f.n_todo; i++)
		if (f.todo[i]->err) {
			st_seterr("%s", f.todo[i]->err);
			free(f.todo);
			return -1;
		}
	for (size_t i = 0; i < f.n_todo; i++) {
		out->downloaded++;
		out->bytes += f.todo[i]->file_bytes;
	}
	free(f.todo);
	if (!c->profile)
		make_profile(c);
	out->pkgs = c->refs;
	out->n_pkgs = c->n_paths;
	out->profile = c->profile;
	out->n_profile = c->n_profile;
	out->end_ns = st_mono_ns();
	return 0;
}

void st_nix_result_detail(const st_nix_result *r, st_buf *out)
{
	char sz[ST_FMT_MAX];
	st_buf_printf(out, "%zu paths, %d downloaded, %s", r->n_pkgs, r->downloaded, st_fmtsize(r->bytes, sz));
}

/* ---- the "nix" re-fetcher ---- */

static int refetch(st_store *st, st_tier t, const st_env *env, const st_manifest *pkg, void *ud)
{
	const st_store_opts *o = st_store_options(st);
	st_nix_config cfg = {.cache = o->nix_cache ? o->nix_cache : "",
			     .keys = o->nix_keys,
			     .n_keys = o->n_nix_keys,
			     .arch = "",
			     .ttl = o->index_ttl};
	st_nix_source *s = st_nix_source_new(st, &cfg, stderr);
	if (!s)
		return -1;
	int rc = -1;
	size_t n;
	const char *const *path = st_manifest_get(pkg, "path", &n);
	static const char prefix[] = ST_NIX_STORE_DIR "/";
	if (!path || n != 1) {
		st_seterr("package manifest without a path line");
		goto out;
	}
	const char *base = !strncmp(path[0], prefix, sizeof prefix - 1) ? path[0] + sizeof prefix - 1 : NULL;
	if (!base || !st_nix_valid_base(base, strlen(base))) {
		st_seterr("%s: not a store path", path[0]);
		goto out;
	}
	st_narinfo *ni = narinfo(s, base);
	if (!ni)
		goto out;
	size_t hn, sn;
	const char *const *narhash = st_manifest_get(pkg, "narhash", &hn);
	const char *const *narsize = st_manifest_get(pkg, "narsize", &sn);
	char size[24];
	snprintf(size, sizeof size, "%llu", (unsigned long long)ni->nar_size);
	if (!narhash || !narsize || hn != 1 || sn != 1 || strcmp(narhash[0], ni->nar_hash) || strcmp(narsize[0], size)) {
		st_seterr(ST_NIX_STORE_DIR "/%s: narinfo does not match the package manifest", base);
		st_narinfo_free(ni);
		goto out;
	}
	if (cache_info(s) < 0) {
		st_narinfo_free(ni);
		goto out;
	}
	st_nix_unpack *u = extract(s, t, ni);
	st_nix_unpack_free(u);
	st_narinfo_free(ni);
	rc = u ? 0 : -1;
out:
	if (rc < 0) {
		char *why = dup_err();
		st_nix_source_free(s);
		st_seterr("%s", why);
		free(why);
	} else {
		st_nix_source_free(s);
	}
	return rc;
}

void st_nix_register(void)
{
	st_store_register_source("nix", refetch, NULL);
}

/* Every process that loads an env can re-fetch Nix objects (Go registers
 * in its package init). */
__attribute__((constructor)) static void register_nix(void)
{
	st_nix_register();
}
