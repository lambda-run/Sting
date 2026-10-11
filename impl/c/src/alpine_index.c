/* alpine_index.c - the embedded Alpine keys, APKINDEX.tar.gz verification
 * and the index cache (spec/env.md sections 3.1, 3.2). */
#include "alpine_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "sting/fetch.h"
#include "alpine_keys.h"

const alp_key *alp_keys(const char *arch, size_t *n)
{
	const alp_key *first = NULL;
	*n = 0;
	for (size_t i = 0; i < ST_ARRAY_LEN(alpine_keys); i++) {
		if (strcmp(alpine_keys[i].arch, arch) != 0)
			continue;
		if (!first)
			first = &alpine_keys[i];
		(*n)++;
	}
	return first;
}

static const alp_key *find_key(const char *arch, const char *name, size_t n)
{
	size_t nk;
	const alp_key *k = alp_keys(arch, &nk);
	for (size_t i = 0; i < nk; i++)
		if (strlen(k[i].name) == n && !memcmp(k[i].name, name, n))
			return &k[i];
	return NULL;
}

/* apk's signature type order (AT/src/extract_v2.c). */
static const struct {
	const char *name;
	st_digest_alg alg;
} sig_types[3] = {{"RSA512", ST_SHA512}, {"RSA256", ST_SHA256}, {"RSA", ST_SHA1}};

static int index_fail(alp_gzm *m, bool *verify_err)
{
	st_buf d = {0};
	if (alp_gzm_detail(m, &d)) {
		st_seterr("corrupt index (%s)", d.p);
		*verify_err = true;
	} else {
		st_seterr("%s", d.p);
	}
	st_buf_free(&d);
	return -1;
}

typedef struct {
	int typ;
	const alp_key *key;
	st_buf data;
} sig;

int alp_verify_index(alp_src src, const char *arch, st_buf *text, bool *verify_err)
{
	*verify_err = false;
	alp_gzm m;
	alp_gzm_init(&m, src);
	alp_tar tr;
	alp_tar_init(&tr, &m);
	sig sigs[16];
	size_t nsigs = 0;
	st_digest_ctx *h = NULL;
	st_buf body = {0};
	int ret = -1;
	if (alp_gzm_next(&m, NULL) < 0) {
		index_fail(&m, verify_err);
		goto out;
	}
	for (;;) {
		alp_tar_entry *e;
		int r = alp_tar_next(&tr, &e);
		if (r < 0) {
			index_fail(&m, verify_err);
			goto out;
		}
		if (r == 0)
			break;
		size_t nl = strlen(e->name);
		while (nl > 0 && e->name[nl - 1] == '/')
			nl--;
		if (nl < 6 || memcmp(e->name, ".SIGN.", 6) != 0 || e->size > 65536)
			continue;
		const char *rest = e->name + 6;
		size_t rn = nl - 6;
		for (int i = 0; i < 3; i++) {
			size_t tn = strlen(sig_types[i].name);
			if (rn > tn && !memcmp(rest, sig_types[i].name, tn) && rest[tn] == '.') {
				const alp_key *k = find_key(arch, rest + tn + 1, rn - tn - 1);
				if (!k)
					break;
				st_buf data = {0};
				if (alp_tar_read_all(&tr, &data) < 0) {
					st_buf_free(&data);
					index_fail(&m, verify_err);
					goto out;
				}
				if (nsigs < ST_ARRAY_LEN(sigs))
					sigs[nsigs++] = (sig){i, k, data};
				else
					st_buf_free(&data);
				break;
			}
		}
	}
	sig *chosen = NULL;
	for (int t = 0; t < 3 && !chosen; t++)
		for (size_t i = 0; i < nsigs && !chosen; i++)
			if (sigs[i].typ == t)
				chosen = &sigs[i];
	st_digest_alg alg = chosen ? sig_types[chosen->typ].alg : ST_SHA1;
	h = st_digest_new(alg);
	if (!h)
		goto out;
	int r = alp_gzm_next(&m, h);
	if (r < 0) {
		index_fail(&m, verify_err);
		goto out;
	}
	if (r == 0) {
		st_seterr("corrupt index (expected 2 gzip members, found 1)");
		*verify_err = true;
		goto out;
	}
	bool found = false;
	alp_tar_free(&tr);
	alp_tar_init(&tr, &m);
	for (;;) {
		alp_tar_entry *e;
		r = alp_tar_next(&tr, &e);
		if (r < 0) {
			index_fail(&m, verify_err);
			goto out;
		}
		if (r == 0)
			break;
		if (e->name[0] == '.') {
			st_seterr("corrupt index (dot entry in index)");
			*verify_err = true;
			goto out;
		}
		if (!strcmp(e->name, "APKINDEX") && e->type == '0') {
			st_buf_reset(&body);
			if (alp_tar_read_all(&tr, &body) < 0) {
				index_fail(&m, verify_err);
				goto out;
			}
			found = true;
		}
	}
	if (alp_gzm_skip(&m) < 0) {
		index_fail(&m, verify_err);
		goto out;
	}
	uint8_t digest[64];
	if (st_digest_final(h, digest) < 0)
		goto out;
	int count;
	if (alp_gzm_drain(&m, &count) < 0) {
		index_fail(&m, verify_err);
		goto out;
	}
	*verify_err = true;
	if (count != 2) {
		st_seterr("corrupt index (expected 2 gzip members, found %d)", count);
		goto out;
	}
	if (!found) {
		st_seterr("corrupt index (no APKINDEX)");
		goto out;
	}
	if (!chosen) {
		st_seterr("no signature by a trusted key");
		goto out;
	}
	int v = st_rsa_verify(chosen->key->data, chosen->key->len, alg, digest, (const uint8_t *)chosen->data.p,
			      chosen->data.n);
	if (v < 0) {
		*verify_err = false;
		goto out;
	}
	if (v == 0) {
		st_seterr("signature does not verify");
		goto out;
	}
	*verify_err = false;
	st_buf_put(text, body.p ? body.p : "", body.n);
	ret = 0;
out:
	for (size_t i = 0; i < nsigs; i++)
		st_buf_free(&sigs[i].data);
	st_digest_free(h);
	st_buf_free(&body);
	alp_tar_free(&tr);
	alp_gzm_free(&m);
	return ret;
}

/* ---- the index cache ---- */

void alp_fmt_age(st_buf *b, int64_t sec)
{
	if (sec >= 86400)
		st_buf_printf(b, "%lldd", (long long)(sec / 86400));
	else if (sec >= 3600)
		st_buf_printf(b, "%lldh", (long long)(sec / 3600));
	else if (sec >= 60)
		st_buf_printf(b, "%lldm", (long long)(sec / 60));
	else
		st_buf_printf(b, "%llds", (long long)(sec < 0 ? 0 : sec));
}

typedef struct {
	char *url, *etag, *last_modified;
	char sha256[65];
	int64_t fetched;
} index_meta;

static void meta_free(index_meta *m)
{
	free(m->url);
	free(m->etag);
	free(m->last_modified);
	memset(m, 0, sizeof *m);
}

static void meta_encode(const index_meta *m, st_buf *b)
{
	st_buf_printf(b, "url %s\n", m->url);
	if (m->etag && *m->etag)
		st_buf_printf(b, "etag %s\n", m->etag);
	if (m->last_modified && *m->last_modified)
		st_buf_printf(b, "last-modified %s\n", m->last_modified);
	st_buf_printf(b, "sha256 %s\n", m->sha256);
	st_buf_printf(b, "fetched %lld\n", (long long)m->fetched);
}

/* strconv.ParseInt(v, 10, 64). */
static bool parse_int64(const char *s, size_t n, int64_t *out)
{
	size_t i = 0;
	bool neg = false;
	if (i < n && (s[i] == '+' || s[i] == '-'))
		neg = s[i++] == '-';
	if (i == n)
		return false;
	uint64_t v = 0, lim = neg ? (uint64_t)INT64_MAX + 1 : (uint64_t)INT64_MAX;
	for (; i < n; i++) {
		if (s[i] < '0' || s[i] > '9')
			return false;
		unsigned d = (unsigned)(s[i] - '0');
		if (v > (lim - d) / 10)
			return false;
		v = v * 10 + d;
	}
	*out = neg ? (int64_t)(0 - v) : (int64_t)v;
	return true;
}

/* parseMeta: ok needs the sha256 (64 bytes) and fetched lines. */
static bool meta_parse(const char *b, size_t n, index_meta *m)
{
	bool have_fetched = false;
	char *sha = NULL;
	for (size_t i = 0; i <= n;) {
		const char *nl = memchr(b + i, '\n', n - i);
		size_t e = nl ? (size_t)(nl - b) : n;
		const char *l = b + i;
		size_t ln = e - i;
		const char *sp = memchr(l, ' ', ln);
		size_t kn = sp ? (size_t)(sp - l) : ln;
		const char *v = sp ? sp + 1 : l + ln;
		size_t vn = sp ? ln - kn - 1 : 0;
		char **dst = NULL;
		if (kn == 3 && !memcmp(l, "url", 3))
			dst = &m->url;
		else if (kn == 4 && !memcmp(l, "etag", 4))
			dst = &m->etag;
		else if (kn == 13 && !memcmp(l, "last-modified", 13))
			dst = &m->last_modified;
		else if (kn == 6 && !memcmp(l, "sha256", 6))
			dst = &sha;
		else if (kn == 7 && !memcmp(l, "fetched", 7)) {
			int64_t f;
			if (parse_int64(v, vn, &f)) {
				m->fetched = f;
				have_fetched = true;
			}
		}
		if (dst) {
			free(*dst);
			*dst = st_xstrndup(v, vn);
		}
		i = e + 1;
	}
	bool ok = have_fetched && sha && strlen(sha) == 64;
	if (ok)
		memcpy(m->sha256, sha, 65);
	free(sha);
	return ok;
}

static void cache_name(const char *url, char out[64])
{
	uint8_t s[20];
	if (st_digest(ST_SHA1, url, strlen(url), s) < 0)
		st_die("%s", st_errmsg());
	char hex[41];
	st_hex(s, 4, hex);
	snprintf(out, 64, "APKINDEX.%.8s.tar.gz", hex);
}

static int read_file(const char *path, st_buf *b)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	for (;;) {
		st_buf_grow(b, 65536);
		ssize_t r = read(fd, b->p + b->n, b->cap - b->n - 1);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			int e = errno;
			close(fd);
			errno = e;
			return -1;
		}
		if (r == 0)
			break;
		b->n += (size_t)r;
		b->p[b->n] = 0;
	}
	close(fd);
	if (!b->p)
		st_buf_put(b, "", 0);
	return 0;
}

static void sha256_hex(const void *p, size_t n, char out[65])
{
	uint8_t s[32];
	if (st_sha256(p, n, s) < 0)
		st_die("%s", st_errmsg());
	st_hex(s, 32, out);
}

static int verify_buf(alp_index_state *s, const st_buf *b)
{
	alp_mem mem = {(const uint8_t *)b->p, b->n, 0};
	bool verr;
	st_buf_reset(&s->text);
	if (alp_verify_index(alp_mem_src(&mem), s->arch, &s->text, &verr) < 0) {
		st_seterr("%s: %s", s->url, st_errmsg());
		st_buf_free(&s->text);
		return -1;
	}
	return 0;
}

void alp_index_state_free(alp_index_state *s)
{
	free(s->url);
	free(s->path);
	st_buf_free(&s->text);
	memset(s, 0, sizeof *s);
}

int alp_index_text(alp_index_state *s)
{
	if (s->text.p)
		return 0;
	st_buf b = {0};
	if (read_file(s->path, &b) < 0) {
		st_seterr("%s: %s", s->path, alp_errstr(errno));
		st_buf_free(&b);
		return -1;
	}
	int r = verify_buf(s, &b);
	st_buf_free(&b);
	return r;
}

static const char *local_path(const char *u)
{
	return strncmp(u, "file://", 7) == 0 ? u + 7 : u;
}

/* The response of the index GET. */
typedef struct {
	int status;
	char *etag, *last_modified;
	st_buf *body;
} index_resp;

static char *header_dup(const st_fetch_head *h, const char *name)
{
	size_t n;
	const char *v = st_fetch_header(h, name, &n);
	return v ? st_xstrndup(v, n) : NULL;
}

static int resp_head(void *ud, const st_fetch_head *h)
{
	index_resp *r = ud;
	r->status = h->status;
	r->etag = header_dup(h, "ETag");
	r->last_modified = header_dup(h, "Last-Modified");
	return h->status == 200 ? 0 : 1;
}

static int resp_body(void *ud, const void *p, size_t n)
{
	index_resp *r = ud;
	st_buf_put(r->body, p, n);
	return 0;
}

int alp_refresh_index(st_store *st, const st_alpine_repo *r, const char *arch, int64_t ttl, int64_t now,
		      FILE *warn, alp_index_state *s)
{
	memset(s, 0, sizeof *s);
	s->arch = arch;
	st_buf u = {0};
	st_alpine_repo_index_url(&u, r, arch);
	s->url = u.p;
	if (st_alpine_repo_local(r)) {
		s->path = st_xstrndup(local_path(s->url), strlen(local_path(s->url)));
		st_buf b = {0};
		if (read_file(s->path, &b) < 0) {
			st_seterr("%s: %s", s->path, alp_errstr(errno));
			st_buf_free(&b);
			return -1;
		}
		int rr = verify_buf(s, &b);
		if (rr == 0)
			sha256_hex(b.p, b.n, s->sha256);
		st_buf_free(&b);
		return rr;
	}
	char name[64];
	cache_name(s->url, name);
	st_buf path = {0};
	st_buf_printf(&path, "%s/%s", st_store_cache_dir(st), name);
	s->path = path.p;
	st_buf mpath = {0}, mb = {0};
	st_buf_printf(&mpath, "%s.meta", s->path);
	index_meta meta = {0};
	bool have = read_file(mpath.p, &mb) == 0 && meta_parse(mb.p, mb.n, &meta) && meta.url &&
		    !strcmp(meta.url, s->url);
	st_buf_free(&mpath);
	st_buf_free(&mb);
	struct stat sb;
	if (have)
		have = stat(s->path, &sb) == 0;
	if (have && now - meta.fetched < ttl) {
		memcpy(s->sha256, meta.sha256, 65);
		s->fresh = true;
		meta_free(&meta);
		return 0;
	}
	st_buf hdrs = {0};
	if (have) {
		if (meta.etag && *meta.etag)
			st_buf_printf(&hdrs, "If-None-Match: %s\r\n", meta.etag);
		if (meta.last_modified && *meta.last_modified)
			st_buf_printf(&hdrs, "If-Modified-Since: %s\r\n", meta.last_modified);
	}
	st_buf body = {0};
	index_resp resp = {0, NULL, NULL, &body};
	char *err = NULL;
	st_fetch_req req = {.url = s->url,
			    .headers = hdrs.p,
			    .max_redirects = 10,
			    .redirect_error = "too many redirects",
			    .ud = &resp,
			    .on_head = resp_head,
			    .on_body = resp_body};
	if (st_fetch(&req) < 0) {
		err = st_xstrndup(st_errmsg(), strlen(st_errmsg()));
	} else if (resp.status == 304 && have) {
		/* not modified */
	} else if (resp.status != 200) {
		st_buf e = {0};
		st_buf_printf(&e, "HTTP %d", resp.status);
		err = e.p;
	}
	st_buf_free(&hdrs);
	int ret = -1;
	if (err) {
		if (!have) {
			st_seterr("%s: %s", s->url, err);
		} else {
			st_buf age = {0};
			alp_fmt_age(&age, now - meta.fetched);
			if (warn) {
				fprintf(warn, "sting: env: %s: %s; using the index fetched %s ago\n", s->url, err,
					age.p);
				fflush(warn);
			}
			st_buf_free(&age);
			memcpy(s->sha256, meta.sha256, 65);
			ret = 0;
		}
		free(err);
		goto out;
	}
	if (resp.status == 304) {
		meta.fetched = now;
		st_buf enc = {0};
		meta_encode(&meta, &enc);
		char mname[80];
		snprintf(mname, sizeof mname, "%s.meta", name);
		ret = st_store_write_cache(st, mname, enc.p, enc.n);
		st_buf_free(&enc);
		if (ret == 0)
			memcpy(s->sha256, meta.sha256, 65);
		goto out;
	}
	if (verify_buf(s, &body) < 0)
		goto out;
	sha256_hex(body.p ? body.p : "", body.n, s->sha256);
	index_meta nm = {s->url, resp.etag, resp.last_modified, {0}, now};
	memcpy(nm.sha256, s->sha256, 65);
	st_buf enc = {0};
	meta_encode(&nm, &enc);
	char mname[80];
	snprintf(mname, sizeof mname, "%s.meta", name);
	ret = st_store_write_cache(st, name, body.p ? body.p : "", body.n);
	if (ret == 0)
		ret = st_store_write_cache(st, mname, enc.p, enc.n);
	st_buf_free(&enc);
	if (ret == 0)
		s->downloaded = true;
out:
	free(resp.etag);
	free(resp.last_modified);
	st_buf_free(&body);
	meta_free(&meta);
	return ret;
}
