/* bench.c - `sting bench` (spec/protocol.md section 11): footprint and
 * throughput as JSON lines {name, value, unit, conditions}.
 *
 * Mirrors bench/bench.go and bench/fixture.go on the go branch: the same
 * measurement names, units, workload sizes, order and fixture generator, so
 * the two builds can be compared line by line. Every number is measured in
 * this process; nothing is estimated.
 */
#include <errno.h>
#if defined(__GLIBC__)
#include <gnu/libc-version.h>
#endif
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/utsname.h>
#include <unistd.h>

#include "cmd.h"
#include "sting/actor.h"
#include "sting/config.h"
#include "sting/bash.h"
#include "sting/classify.h"
#include "sting/json.h"
#include "sting/llm.h"
#include "sting/loop.h"
#include "sting/memory.h"
#include "platform.h"

/* Workload sizes (bench.go). */
#define CLASSIFICATIONS 10000
#define PARSE_MIN_BYTES 50000000LL
#define ACTOR_MIN_NS 1000000000LL
#define STREAM_TOKENS 120000 /* fixture output tokens (>= 100k) */

/* Fixture delta sizes and token accounting (fixture.go). */
#define MIN_DELTA 8
#define MAX_DELTA 40
#define BYTES_PER_TOKEN 4

static const char *const names[] = {"rss_idle_kb",  "classify_ns",     "rss_after_classify_kb", "parse_mb_s",
				    "actor_msgs_s", "stream_tokens_s", "rss_after_stream_kb",   "rss_peak_kb"};

/* ---- output ---- */

typedef struct {
	const char *k;
	char v[512];
} kv;

typedef struct {
	bool json;
	bool only[ST_ARRAY_LEN(names)];
	bool all;
	kv base[12];
	size_t nbase;
	long long max_rss;
} bench;

static bool want(const bench *b, const char *name)
{
	if (b->all)
		return true;
	for (size_t i = 0; i < ST_ARRAY_LEN(names); i++)
		if (!strcmp(names[i], name))
			return b->only[i];
	return false;
}

/* Go encoding/json float64: shortest decimal that round-trips, no exponent
 * in [1e-6, 1e21). */
static void put_float(st_buf *out, double v)
{
	if (v > -9e18 && v < 9e18 && v == (double)(long long)v) {
		st_buf_printf(out, "%.0f", v);
		return;
	}
	char tmp[64];
	for (int p = 1; p <= 17; p++) {
		snprintf(tmp, sizeof tmp, "%.*e", p - 1, v);
		if (strtod(tmp, NULL) == v)
			break;
	}
	/* tmp = [-]d.ddddde[+-]XX -> plain decimal */
	char digits[32];
	size_t nd = 0;
	const char *s = tmp;
	bool neg = *s == '-';
	if (neg)
		s++;
	for (; *s && *s != 'e'; s++)
		if (*s != '.')
			digits[nd++] = *s;
	int exp = atoi(s + 1);
	while (nd > 1 && digits[nd - 1] == '0')
		nd--;
	if (neg)
		st_buf_putc(out, '-');
	if (exp < 0) {
		st_buf_puts(out, "0.");
		for (int i = -1; i > exp; i--)
			st_buf_putc(out, '0');
		st_buf_put(out, digits, nd);
	} else {
		for (int i = 0; i <= exp || (size_t)i < nd; i++) {
			if (i == exp + 1)
				st_buf_putc(out, '.');
			st_buf_putc(out, (size_t)i < nd ? digits[i] : '0');
		}
	}
}

static int kv_cmp(const void *a, const void *b)
{
	return strcmp(((const kv *)a)->k, ((const kv *)b)->k);
}

/* extra: NULL-terminated key, value pairs added to the base conditions. */
static void emit(bench *b, const char *name, double value, const char *unit, const char *const *extra)
{
	if (!want(b, name))
		return;
	st_buf out = {0};
	if (!b->json) {
		st_buf_printf(&out, "%-22s %14.1f %s\n", name, value, unit);
	} else {
		kv c[24];
		size_t n = 0;
		for (size_t i = 0; i < b->nbase; i++)
			c[n++] = b->base[i];
		for (size_t i = 0; extra && extra[i]; i += 2) {
			c[n].k = extra[i];
			snprintf(c[n].v, sizeof c[n].v, "%s", extra[i + 1]);
			n++;
		}
		qsort(c, n, sizeof *c, kv_cmp); /* Go marshals map keys sorted */
		st_jw w;
		st_jw_init(&w, &out);
		st_jw_obj(&w);
		st_jw_key(&w, "name");
		st_jw_cstr(&w, name);
		st_jw_key(&w, "value");
		put_float(&out, value);
		st_jw_key(&w, "unit");
		st_jw_cstr(&w, unit);
		st_jw_key(&w, "conditions");
		st_jw_obj(&w);
		for (size_t i = 0; i < n; i++) {
			st_jw_key(&w, c[i].k);
			st_jw_cstr(&w, c[i].v);
		}
		st_jw_end_obj(&w);
		st_jw_end_obj(&w);
		st_buf_putc(&out, '\n');
	}
	fwrite(out.p, 1, out.n, stdout);
	fflush(stdout);
	st_buf_free(&out);
}

/* Platform self RSS/peak, in 1024-byte units (never deployment memory). */
static int proc_status(long long *rss, long long *hwm)
{
	int64_t current, peak;
	if (st_memory_sample(&current, &peak) < 0) {
		st_seterr("bench: process memory: %s", strerror(errno));
		return -1;
	}
	*rss = current;
	*hwm = peak;
	return 0;
}

/* Current/peak reads are not atomic. Linux VmHWM can lag a VmRSS read;
 * report max(kernel peak, observed RSS) on both platforms (bench.go). */
static int sample(bench *b, long long *rss, long long *hwm)
{
	if (proc_status(rss, hwm) < 0)
		return -1;
	if (*rss > b->max_rss)
		b->max_rss = *rss;
	return 0;
}

static void emit_memory_peak(bench *b, long long rss, long long hwm)
{
	char peak[32], current[32], sampled[32];
	snprintf(peak, sizeof peak, "%lld", hwm);
	snprintf(current, sizeof current, "%lld", rss);
	snprintf(sampled, sizeof sampled, "%lld", b->max_rss);
	emit(b, "rss_peak_kb", (double)(hwm > b->max_rss ? hwm : b->max_rss), "kB",
	     (const char *const[]){"phase", ST_MEMORY_PEAK_PHASE, ST_MEMORY_PEAK_KEY, peak,
				   ST_MEMORY_RSS_KEY, current, ST_MEMORY_SAMPLE_KEY, sampled, NULL});
}

static int base_conditions(bench *b)
{
	struct utsname u;
	if (uname(&u) < 0) {
		st_seterr("bench: uname: %s", strerror(errno));
		return -1;
	}
	long cpus = sysconf(_SC_NPROCESSORS_ONLN);
	if (cpus <= 0) {
		st_seterr("bench: sysconf(_SC_NPROCESSORS_ONLN): no positive CPU count");
		return -1;
	}
	size_t i = 0;
	b->base[i].k = "cc";
	snprintf(b->base[i++].v, sizeof b->base[0].v, "%s",
#if defined(__clang__)
		 "clang " __clang_version__
#elif defined(__GNUC__)
		 "gcc " __VERSION__
#else
		 "unknown"
#endif
	);
	b->base[i].k = "build";
	snprintf(b->base[i++].v, sizeof b->base[0].v, "-std=c17 %s%s%s (OpenSSL dlopen'ed on first TLS use)",
#if defined(__OPTIMIZE_SIZE__)
		 "-Os",
#elif defined(__OPTIMIZE__)
		 "-O1 or higher (__OPTIMIZE__)",
#else
		 "-O0",
#endif
#if defined(__SANITIZE_ADDRESS__)
		 " -fsanitize=address",
#else
		 "",
#endif
#if defined(NDEBUG)
		 " -DNDEBUG"
#else
		 ""
#endif
	);
	b->base[i].k = "libc";
#if defined(__GLIBC__)
	snprintf(b->base[i++].v, sizeof b->base[0].v, "glibc %s", gnu_get_libc_version());
#elif defined(__APPLE__)
	snprintf(b->base[i++].v, sizeof b->base[0].v, "Darwin libSystem");
#else
	snprintf(b->base[i++].v, sizeof b->base[0].v, "unknown libc");
#endif
	b->base[i].k = "os_arch";
	snprintf(b->base[i++].v, sizeof b->base[0].v, "%s %s/%s", u.sysname, u.release, u.machine);
	b->base[i].k = "cpus";
	snprintf(b->base[i++].v, sizeof b->base[0].v, "%ld", cpus);
	b->base[i].k = "threads";
	snprintf(b->base[i++].v, sizeof b->base[0].v, "1 event-loop thread (+1 fixture server thread during the stream)");
	b->base[i].k = "rss_source";
	snprintf(b->base[i++].v, sizeof b->base[0].v, "%s", ST_MEMORY_RSS_SOURCE);
	b->base[i].k = "peak_rss_source";
	snprintf(b->base[i++].v, sizeof b->base[0].v, "%s", ST_MEMORY_PEAK_SOURCE);
	b->base[i].k = "memory_unit_bytes";
	snprintf(b->base[i++].v, sizeof b->base[0].v, "1024");
	b->base[i].k = "memory_scope";
	snprintf(b->base[i++].v, sizeof b->base[0].v, "current frontend process only; excludes VM, helpers and deployment");
	b->nbase = i;
	return 0;
}

/* ---- spec vectors ---- */

static int vectors_dir(const char *spec, char *out, size_t n)
{
	if (spec && *spec) {
		snprintf(out, n, "%s/vectors", spec);
		return 0;
	}
	char wd[4000];
	if (!getcwd(wd, sizeof wd)) {
		st_seterr("bench: getcwd: %s", strerror(errno));
		return -1;
	}
	for (;;) {
		snprintf(out, n, "%s/spec/vectors", wd);
		if (access(out, F_OK) == 0)
			return 0;
		char *slash = strrchr(wd, '/');
		if (!slash || slash == wd) {
			if (slash && wd[1]) {
				wd[1] = '\0';
				continue;
			}
			st_seterr("bench: spec/vectors not found from the current directory; run from the repository or "
				  "pass --spec <dir>");
			return -1;
		}
		*slash = '\0';
	}
}

static int slurp(const char *path, st_buf *out)
{
	FILE *f = fopen(path, "rb");
	if (!f) {
		st_seterr("bench: %s: %s", path, strerror(errno));
		return -1;
	}
	char tmp[65536];
	size_t r;
	while ((r = fread(tmp, 1, sizeof tmp, f)) > 0)
		st_buf_put(out, tmp, r);
	fclose(f);
	if (!out->p)
		st_buf_put(out, "", 0);
	return 0;
}

typedef struct {
	char **v;
	size_t *len;
	size_t n, cap;
} strs;

static void strs_push(strs *s, const char *p, size_t n)
{
	if (s->n == s->cap) {
		s->cap = s->cap ? s->cap * 2 : 64;
		s->v = st_xrealloc(s->v, s->cap * sizeof *s->v);
		s->len = st_xrealloc(s->len, s->cap * sizeof *s->len);
	}
	s->v[s->n] = st_xstrndup(p, n);
	s->len[s->n++] = n;
}

static void strs_free(strs *s)
{
	for (size_t i = 0; i < s->n; i++)
		free(s->v[i]);
	free(s->v);
	free(s->len);
	memset(s, 0, sizeof *s);
}

/* Input column of classify.tsv, unescaped (\n, \t, \\ per its header). */
static int classify_inputs(const char *spec, strs *out)
{
	char dir[4096], path[4200];
	if (vectors_dir(spec, dir, sizeof dir) < 0)
		return -1;
	snprintf(path, sizeof path, "%s/classify.tsv", dir);
	st_buf data = {0};
	if (slurp(path, &data) < 0)
		return -1;
	char *line = data.p;
	while (line && *line) {
		char *nl = strchr(line, '\n');
		size_t ll = nl ? (size_t)(nl - line) : strlen(line);
		if (ll && line[0] != '#') {
			size_t in = strcspn(line, "\t\n");
			if (in > ll)
				in = ll;
			st_buf u = {0};
			for (size_t i = 0; i < in; i++) {
				if (line[i] == '\\' && i + 1 < in && strchr("nt\\", line[i + 1])) {
					st_buf_putc(&u, line[i + 1] == 'n' ? '\n' : line[i + 1] == 't' ? '\t' : '\\');
					i++;
				} else {
					st_buf_putc(&u, line[i]);
				}
			}
			strs_push(out, u.p ? u.p : "", u.n);
			st_buf_free(&u);
		}
		line = nl ? nl + 1 : NULL;
	}
	st_buf_free(&data);
	if (!out->n) {
		st_seterr("bench: classify.tsv has no vectors");
		return -1;
	}
	return 0;
}

/* Every src (or decoded src_base64) of bash/core.jsonl. */
static int parse_inputs(const char *spec, strs *out)
{
	char dir[4096], path[4200];
	if (vectors_dir(spec, dir, sizeof dir) < 0)
		return -1;
	snprintf(path, sizeof path, "%s/bash/core.jsonl", dir);
	st_buf data = {0};
	if (slurp(path, &data) < 0)
		return -1;
	int rc = 0;
	char *line = data.p;
	while (rc == 0 && line && *line) {
		char *nl = strchr(line, '\n');
		size_t ll = nl ? (size_t)(nl - line) : strlen(line);
		if (ll) {
			st_arena *a = st_arena_new(ll + 4096);
			st_json *rec = st_json_parse(a, line, ll);
			st_json *src = st_json_get(rec, "src");
			const char *b64 = st_json_get_str(rec, "src_base64");
			if (!rec) {
				st_seterr("bench: core.jsonl: %s", st_errmsg());
				rc = -1;
			} else if (src && src->type == ST_JSON_STRING) {
				strs_push(out, src->s, src->n);
			} else if (b64 && *b64) {
				size_t bn = strlen(b64);
				uint8_t *dec = st_xmalloc(st_b64_decoded_max(bn) + 1);
				long dn = st_b64_decode(b64, bn, dec);
				if (dn < 0) {
					st_seterr("bench: core.jsonl src_base64: %s", st_errmsg());
					rc = -1;
				} else {
					strs_push(out, (const char *)dec, (size_t)dn);
				}
				free(dec);
			}
			st_arena_free(a);
		}
		line = nl ? nl + 1 : NULL;
	}
	st_buf_free(&data);
	if (rc == 0 && !out->n) {
		st_seterr("bench: core.jsonl has no src records");
		rc = -1;
	}
	return rc;
}

/* ---- workloads ---- */

static double bench_classify(const strs *in)
{
	char wd[4096];
	if (!getcwd(wd, sizeof wd))
		wd[0] = '\0';
	st_host_env *h = st_host_env_new();
	st_host_env_update(h, wd, getenv("PATH") ? getenv("PATH") : "", NULL, 0, NULL, 0);
	const st_classify_env *env = st_host_env_iface(h);
	st_route r;
	/* One warm-up pass fills the host environment's command cache, as a
	 * running session would have. */
	for (size_t i = 0; i < in->n; i++) {
		st_arena *a = st_arena_new(0);
		st_classify(a, in->v[i], in->len[i], NULL, env, &r);
		st_arena_free(a);
	}
	int64_t t0 = st_mono_ns();
	for (int i = 0; i < CLASSIFICATIONS; i++) {
		size_t k = (size_t)i % in->n;
		st_arena *a = st_arena_new(0);
		st_classify(a, in->v[k], in->len[k], NULL, env, &r);
		st_arena_free(a);
	}
	int64_t el = st_mono_ns() - t0;
	st_host_env_free(h);
	return (double)el / CLASSIFICATIONS;
}

static double bench_parse(const strs *srcs, long long *total)
{
	static const st_bash_opts opts = {.keep_comments = true}; /* classify.Parse settings */
	*total = 0;
	int64_t t0 = st_mono_ns();
	while (*total < PARSE_MIN_BYTES) {
		for (size_t i = 0; i < srcs->n; i++) {
			st_arena *a = st_arena_new(0);
			st_bash_err e;
			st_bash_parse(a, srcs->v[i], srcs->len[i], &opts, &e); /* syntax errors are part of the corpus */
			st_arena_free(a);
			*total += (long long)srcs->len[i];
		}
	}
	double el = (double)(st_mono_ns() - t0) / 1e9;
	return (double)*total / 1e6 / el;
}

typedef struct {
	st_loop *loop;
	st_system *sys;
	long long count;
	int64_t deadline;
	bool stop;
	char err[256];
} pingpong;

static pingpong *pp;

static void pp_receive(st_actor *self, const st_envelope *env)
{
	pingpong *p = pp;
	long long n = ++p->count;
	if ((n & 1023) == 0 && st_mono_ns() > p->deadline) {
		p->stop = true;
		st_loop_stop(p->loop);
		return;
	}
	if (p->stop)
		return;
	const char *peer = st_actor_state(self);
	st_address from = st_actor_address(self), to = {{(char *)peer, strlen(peer)}, 0};
	st_envelope *e = st_envelope_new(from, to, NULL, env->kind, &env->body);
	if (st_send(p->sys, e) < 0 && !p->stop) {
		snprintf(p->err, sizeof p->err, "bench: actor send: %s", st_errmsg());
		p->stop = true;
		st_loop_stop(p->loop);
	}
}

static int bench_actors(double *rate, long long *count)
{
	pingpong p = {0};
	pp = &p;
	p.loop = st_loop_new();
	p.sys = st_system_new(p.loop);
	st_actor_opts o = {0};
	int rc = -1;
	if (!st_actor_spawn(p.sys, "ping", pp_receive, NULL, (void *)"pong", &o) ||
	    !st_actor_spawn(p.sys, "pong", pp_receive, NULL, (void *)"ping", &o)) {
		st_seterr("bench: spawn: %s", st_errmsg());
		goto out;
	}
	p.deadline = st_mono_ns() + ACTOR_MIN_NS;
	int64_t t0 = st_mono_ns();
	st_input in = {.text = {"ping", 4}};
	st_address from = {{"bench", 5}, 0}, to = {{"ping", 4}, 0};
	if (st_send(p.sys, st_envelope_new(from, to, NULL, ST_KIND_INPUT, &in)) < 0) {
		st_seterr("bench: actor send: %s", st_errmsg());
		goto out;
	}
	st_loop_run(p.loop);
	if (p.err[0]) {
		st_seterr("%s", p.err);
		goto out;
	}
	double el = (double)(st_mono_ns() - t0) / 1e9;
	*count = p.count;
	*rate = (double)p.count / el;
	rc = 0;
out:
	st_system_free(p.sys);
	st_loop_free(p.loop);
	pp = NULL;
	return rc;
}

/* ---- stream fixture (fixture.go) ---- */

typedef struct {
	st_buf body;
	long long tokens;
	int deltas;
	long long text_bytes;
} fixture;

static void new_fixture(fixture *f, long long tokens)
{
	static const char words[] =
		"the quick brown fox jumps over a lazy dog while streaming tokens through sting's adapter at full "
		"speed ";
	const size_t nw = sizeof words - 1;
	memset(f, 0, sizeof *f);
	st_buf_grow(&f->body, (size_t)tokens * 40);
	st_buf_puts(&f->body, "event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"id\":\"msg_bench\","
			      "\"type\":\"message\",\"role\":\"assistant\",\"model\":\"bench-fixture\",\"content\":[],"
			      "\"usage\":{\"input_tokens\":10,\"output_tokens\":1}}}\n\n");
	st_buf_puts(&f->body, "event: content_block_start\ndata: {\"type\":\"content_block_start\",\"index\":0,"
			      "\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n");
	uint32_t seed = 1;
	size_t pos = 0;
	char t[MAX_DELTA];
	while (f->tokens < tokens) {
		seed = seed * 1664525u + 1013904223u;
		int n = MIN_DELTA + (int)((seed >> 16) % (MAX_DELTA - MIN_DELTA + 1));
		for (int i = 0; i < n; i++)
			t[i] = words[pos++ % nw];
		st_buf_puts(&f->body, "event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":0,"
				      "\"delta\":{\"type\":\"text_delta\",\"text\":");
		st_json_put_str(&f->body, t, (size_t)n);
		st_buf_puts(&f->body, "}}\n\n");
		f->deltas++;
		f->text_bytes += n;
		f->tokens += (n + BYTES_PER_TOKEN - 1) / BYTES_PER_TOKEN;
	}
	st_buf_puts(&f->body, "event: content_block_stop\ndata: {\"type\":\"content_block_stop\",\"index\":0}\n\n");
	st_buf_printf(&f->body,
		      "event: message_delta\ndata: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\","
		      "\"stop_sequence\":null},\"usage\":{\"output_tokens\":%lld}}\n\n",
		      f->tokens);
	st_buf_puts(&f->body, "event: message_stop\ndata: {\"type\":\"message_stop\"}\n\n");
}

typedef struct {
	int lfd;
	const fixture *f;
} fixture_server;

/* Answers one POST /v1/messages with the fixture body, chunked like Go's
 * net/http does for an unsized body (one chunk per 32 KiB write). */
static void *serve_fixture(void *ud)
{
	fixture_server *s = ud;
	int fd = accept(s->lfd, NULL, NULL);
	if (fd < 0)
		return NULL;
	char req[65536];
	size_t n = 0;
	long need = -1;
	for (;;) {
		ssize_t r = read(fd, req + n, sizeof req - 1 - n);
		if (r <= 0)
			break;
		n += (size_t)r;
		req[n] = '\0';
		char *e = strstr(req, "\r\n\r\n");
		if (e && need < 0) {
			const char *cl = strcasestr(req, "\r\ncontent-length:");
			need = (long)(e - req) + 4 + (cl ? atol(cl + 17) : 0);
		}
		if (need >= 0 && (long)n >= need)
			break;
	}
	bool ok = !strncmp(req, "POST /v1/messages ", 18);
	st_buf out = {0};
	if (!ok) {
		st_buf_puts(&out, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n");
	} else {
		st_buf_puts(&out, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nTransfer-Encoding: chunked\r\n\r\n");
	}
	size_t off = 0;
	const size_t chunk = 32768;
	while (ok && off < s->f->body.n) {
		size_t k = s->f->body.n - off < chunk ? s->f->body.n - off : chunk;
		st_buf_printf(&out, "%zx\r\n", k);
		st_buf_put(&out, s->f->body.p + off, k);
		st_buf_puts(&out, "\r\n");
		off += k;
		if (out.n >= (1u << 20) || off == s->f->body.n) {
			if (off == s->f->body.n)
				st_buf_puts(&out, "0\r\n\r\n");
			size_t w = 0;
			while (w < out.n) {
				ssize_t r = send(fd, out.p + w, out.n - w, MSG_NOSIGNAL);
				if (r <= 0)
					break;
				w += (size_t)r;
			}
			st_buf_reset(&out);
		}
	}
	if (out.n) {
		ssize_t r = send(fd, out.p, out.n, MSG_NOSIGNAL);
		(void)r;
	}
	st_buf_free(&out);
	close(fd);
	return NULL;
}

typedef struct {
	st_loop *loop;
	long long out_tokens, text_bytes;
	char err[512];
} stream_res;

static void sr_finish(void *ud, const st_done *d, const st_message *m, const st_error *e)
{
	stream_res *r = ud;
	if (e)
		snprintf(r->err, sizeof r->err, "%.*s: %.*s", (int)e->code.n, e->code.p, (int)e->message.n,
			 e->message.p);
	if (d)
		r->out_tokens = d->usage.output_tokens;
	for (size_t i = 0; m && i < m->n_parts; i++)
		r->text_bytes += (long long)m->parts[i].text.n;
	st_loop_stop(r->loop);
}

static void sr_delta(void *ud, const char *ch, const char *t, size_t n)
{
	(void)ud, (void)ch, (void)t, (void)n; /* emit discards, as in bench.go */
}

typedef struct {
	double tokens_per_sec;
	long long tokens;
	int deltas;
	size_t bytes;
} stream_stats;

static int bench_stream(stream_stats *st)
{
	fixture f;
	new_fixture(&f, STREAM_TOKENS);
	fixture_server s = {.f = &f};
	s.lfd = st_socket_cloexec(AF_INET, SOCK_STREAM, 0, false);
	struct sockaddr_in sa = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
	socklen_t sl = sizeof sa;
	if (s.lfd < 0 || bind(s.lfd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(s.lfd, 4) < 0 ||
	    getsockname(s.lfd, (struct sockaddr *)&sa, &sl) < 0) {
		st_seterr("bench: fixture listen: %s", strerror(errno));
		st_buf_free(&f.body);
		return -1;
	}
	pthread_t th;
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, 256u << 10);
	if (pthread_create(&th, &attr, serve_fixture, &s)) {
		st_seterr("bench: fixture thread failed");
		close(s.lfd);
		st_buf_free(&f.body);
		return -1;
	}
	pthread_attr_destroy(&attr);
	/* The fixture is plain HTTP on loopback; the API key is a placeholder the
	 * fixture ignores, so no real credential is read. */
	char url[64];
	snprintf(url, sizeof url, "http://127.0.0.1:%d", ntohs(sa.sin_port));
	const st_config *prev = st_config_current();
	st_config conf = *prev;
	conf.providers.anthropic = url;
	st_config_set_current(&conf);
	setenv("STING_ANTHROPIC_API_KEY", "bench-fixture", 1);
	stream_res r = {.loop = st_loop_new()};
	st_part part = {.type = {"text", 4}, .text = {"stream", 6}};
	st_message msg = {.role = {"user", 4}, .parts = &part, .n_parts = 1};
	st_model_request req = {.model = {"anthropic/bench-fixture", 23}, .messages = &msg, .n_messages = 1,
				.max_tokens = STREAM_TOKENS};
	st_llm_handler h = {.ud = &r, .on_delta = sr_delta, .on_finish = sr_finish};
	int64_t t0 = st_mono_ns();
	st_llm_call *c = st_llm_stream(r.loop, &req, &h);
	if (!c)
		snprintf(r.err, sizeof r.err, "%s", st_errmsg());
	else
		st_loop_run(r.loop);
	st_config_set_current(prev);
	double el = (double)(st_mono_ns() - t0) / 1e9;
	st_loop_free(r.loop);
	shutdown(s.lfd, SHUT_RDWR);
	pthread_join(th, NULL);
	close(s.lfd);
	int rc = 0;
	if (r.err[0]) {
		st_seterr("bench: stream: %s", r.err);
		rc = -1;
	} else if (r.out_tokens != f.tokens) {
		st_seterr("bench: fixture reported %lld output tokens, client saw %lld", f.tokens, r.out_tokens);
		rc = -1;
	} else if (r.text_bytes != f.text_bytes) {
		st_seterr("bench: client assembled %lld text bytes, fixture sent %lld", r.text_bytes, f.text_bytes);
		rc = -1;
	}
	*st = (stream_stats){(double)r.out_tokens / el, r.out_tokens, f.deltas, f.body.n};
	st_buf_free(&f.body);
	return rc;
}

/* ---- command ---- */

static int run(bench *b, const char *spec)
{
	long long rss, hwm;
	char s1[512], s2[512], s3[512];
	if (sample(b, &rss, &hwm) < 0)
		return -1;
	emit(b, "rss_idle_kb", (double)rss, "kB",
	     (const char *const[]){"phase", "process start, before any workload", NULL});

	if (want(b, "classify_ns") || want(b, "rss_after_classify_kb")) {
		strs in = {0};
		if (classify_inputs(spec, &in) < 0)
			return -1;
		double ns = bench_classify(&in);
		snprintf(s1, sizeof s1, "%zu lines of spec/vectors/classify.tsv, cycled", in.n);
		snprintf(s2, sizeof s2, "%d", CLASSIFICATIONS);
		strs_free(&in);
		emit(b, "classify_ns", ns, "ns/op",
		     (const char *const[]){"inputs", s1, "classifications", s2, "env",
					   "st_host_env (real cwd and $PATH), one arena per classification", NULL});
		if (sample(b, &rss, &hwm) < 0)
			return -1;
		snprintf(s1, sizeof s1, "after %d classifications", CLASSIFICATIONS);
		emit(b, "rss_after_classify_kb", (double)rss, "kB", (const char *const[]){"phase", s1, NULL});
	}
	if (want(b, "parse_mb_s")) {
		strs srcs = {0};
		if (parse_inputs(spec, &srcs) < 0)
			return -1;
		size_t sum = 0;
		for (size_t i = 0; i < srcs.n; i++)
			sum += srcs.len[i];
		long long total;
		double mbs = bench_parse(&srcs, &total);
		snprintf(s1, sizeof s1, "%zu src records of spec/vectors/bash/core.jsonl (%zu bytes), repeated", srcs.n, sum);
		snprintf(s2, sizeof s2, "%lld", total);
		strs_free(&srcs);
		emit(b, "parse_mb_s", mbs, "MB/s",
		     (const char *const[]){"input", s1, "bytes_parsed", s2, "parser",
					   "st_bash_parse (C port of mvdan.cc/sh/v3 bash, comments kept), one arena per parse",
					   "mb", "10^6 bytes", NULL});
	}
	if (want(b, "actor_msgs_s")) {
		double rate;
		long long n;
		if (bench_actors(&rate, &n) < 0)
			return -1;
		snprintf(s1, sizeof s1, "%lld", n);
		emit(b, "actor_msgs_s", rate, "msgs/s",
		     (const char *const[]){"pattern",
					   "2-actor ping-pong, one envelope in flight, st_input body (st_envelope_new per hop)",
					   "messages", s1, "min_duration", "1s", NULL});
	}
	if (want(b, "stream_tokens_s") || want(b, "rss_after_stream_kb")) {
		stream_stats st;
		if (bench_stream(&st) < 0)
			return -1;
		snprintf(s1, sizeof s1,
			 "in-process HTTP/1.1 SSE server on 127.0.0.1 (chunked, helper thread), Anthropic Messages events, %d "
			 "text_delta events of %d-%d bytes",
			 st.deltas, MIN_DELTA, MAX_DELTA);
		snprintf(s2, sizeof s2, "%lld (fixture usage via st_done)", st.tokens);
		snprintf(s3, sizeof s3, "%zu", st.bytes);
		emit(b, "stream_tokens_s", st.tokens_per_sec, "tokens/s",
		     (const char *const[]){"fixture", s1, "output_tokens", s2, "bytes", s3, "client",
					   "st_llm_stream, on_delta discards", NULL});
		if (sample(b, &rss, &hwm) < 0)
			return -1;
		emit(b, "rss_after_stream_kb", (double)rss, "kB",
		     (const char *const[]){"phase", "after the streamed fixture call (fixture server in-process)", NULL});
	}
	if (sample(b, &rss, &hwm) < 0)
		return -1;
	emit_memory_peak(b, rss, hwm);
	return 0;
}

static void usage(void)
{
	fprintf(stderr, "usage: sting bench [--json=false] [--only name,...] [--spec DIR]\nmeasurements:");
	for (size_t i = 0; i < ST_ARRAY_LEN(names); i++)
		fprintf(stderr, "%s%s", i ? "," : " ", names[i]);
	fputc('\n', stderr);
}

int cmd_bench(int argc, char **argv)
{
	bench b = {.json = true, .all = true};
	const char *spec = NULL, *only = NULL;
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (a[0] == '-' && a[1] == '-')
			a++; /* Go's flag package accepts -x and --x */
		if (!strcmp(a, "-json") || !strcmp(a, "-json=true"))
			b.json = true;
		else if (!strcmp(a, "-json=false"))
			b.json = false;
		else if (!strcmp(a, "-only") && i + 1 < argc)
			only = argv[++i];
		else if (!strncmp(a, "-only=", 6))
			only = a + 6;
		else if (!strcmp(a, "-spec") && i + 1 < argc)
			spec = argv[++i];
		else if (!strncmp(a, "-spec=", 6))
			spec = a + 6;
		else {
			usage();
			return 2;
		}
	}
	if (only && *only) {
		b.all = false;
		const char *p = only;
		while (*p) {
			size_t l = strcspn(p, ",");
			const char *s = p, *e = p + l;
			while (s < e && *s == ' ')
				s++;
			while (e > s && e[-1] == ' ')
				e--;
			bool found = false;
			for (size_t k = 0; k < ST_ARRAY_LEN(names); k++)
				if (strlen(names[k]) == (size_t)(e - s) && !memcmp(names[k], s, (size_t)(e - s)))
					b.only[k] = found = true;
			if (!found) {
				fprintf(stderr, "sting bench: unknown measurement \"%.*s\"\n", (int)(e - s), s);
				usage();
				return 2;
			}
			p += l + (p[l] == ',');
		}
	}
	if (base_conditions(&b) < 0 || run(&b, spec) < 0) {
		fprintf(stderr, "sting bench: %s\n", st_errmsg());
		return 1;
	}
	return 0;
}
