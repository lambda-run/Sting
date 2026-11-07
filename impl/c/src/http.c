/* http.c - non-blocking HTTP/1.1 client on st_loop (include/sting/http.h).
 *
 * States: resolve (inline for IP literals, else a helper thread) -> connect (each address in turn) ->
 * optional HTTP proxy CONNECT -> verified origin TLS handshake -> send ->
 * response head -> body (content-length, chunked or close-delimited) -> done.
 * One connection per request, "Connection: close"; proxy selection is shared with fetch.c.
 * Buffers are bounded: 16 KiB read buffer, 64 KiB response head.
 */
#include "sting/http.h"
#include "platform.h"
#include "proxy_env.h"

#include <ctype.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define READ_BUF (16u << 10)
#define MAX_HEAD (64u << 10)
#define MAX_HEADERS 128
#define CONNECT_TIMEOUT_NS (30LL * 1000000000)
#define TIMER_SLICE_NS (1000000000LL) /* deadlines are checked at least this often */

int st_url_parse(const char *url, st_url *out)
{
	memset(out, 0, sizeof *out);
	const char *p;
	if (!strncmp(url, "https://", 8)) {
		out->tls = true;
		p = url + 8;
	} else if (!strncmp(url, "http://", 7)) {
		p = url + 7;
	} else {
		st_seterr("http: unsupported URL scheme: %.32s", url);
		return -1;
	}
	const char *end = p + strcspn(p, "/?#");
	const char *host = p, *host_end, *port = NULL;
	if (*p == '[') {
		host = p + 1;
		host_end = memchr(host, ']', (size_t)(end - host));
		if (!host_end) {
			st_seterr("http: bad IPv6 literal in URL");
			return -1;
		}
		if (host_end + 1 < end && host_end[1] == ':')
			port = host_end + 2;
	} else {
		host_end = memchr(p, ':', (size_t)(end - p));
		if (host_end)
			port = host_end + 1;
		else
			host_end = end;
	}
	size_t hn = (size_t)(host_end - host);
	if (!hn || hn >= sizeof out->host || memchr(host, '@', hn)) {
		st_seterr("http: bad host in URL");
		return -1;
	}
	memcpy(out->host, host, hn);
	size_t pn = port ? (size_t)(end - port) : 0;
	if (port && (!pn || pn >= sizeof out->port || strspn(port, "0123456789") < pn)) {
		st_seterr("http: bad port in URL");
		return -1;
	}
	if (port)
		memcpy(out->port, port, pn);
	else
		strcpy(out->port, out->tls ? "443" : "80");
	out->path = *end == '/' ? end : "/";
	if (*end == '?') /* "host?q" -> path "/?q" is not representable without a copy; reject */ {
		st_seterr("http: URL query without path");
		return -1;
	}
	return 0;
}

const char *st_http_header_get(const st_http_response *r, const char *name, size_t *n)
{
	size_t len = strlen(name);
	for (size_t i = 0; i < r->n_headers; i++)
		if (r->headers[i].name_n == len && !strncasecmp(r->headers[i].name, name, len)) {
			if (n)
				*n = r->headers[i].value_n;
			return r->headers[i].value;
		}
	return NULL;
}

/* ---- connection state ---- */

enum state { S_RESOLVE, S_CONNECT, S_PROXY_SEND, S_PROXY_HEAD, S_HANDSHAKE, S_SEND, S_HEAD, S_BODY, S_DONE };
enum body { B_NONE, B_LEN, B_CHUNKED, B_CLOSE };
enum chunk { C_SIZE, C_DATA, C_DATA_END, C_TRAILER };

struct st_http {
	st_loop *loop;
	st_http_handler h;
	st_url url;
	char *url_copy;
	const proxy_conf *proxy;
	st_buf tunnel;
	size_t tunnel_off, tunnel_read;
	st_buf req;
	size_t req_off;
	int fd;
	bool fd_added;
	st_tls *tls;
	enum state state;
	st_http_stage stage;
	struct addrinfo *ai, *ai_cur;
	struct resolve_job *job; /* while a helper thread resolves */
	uint64_t kick;           /* 0-delay timer: start connecting / resume reading */
	int refs;
	bool dead; /* cancelled or finished: no more callbacks */
	bool paused;
	st_buf head;
	enum body body;
	uint64_t remaining;
	enum chunk chunk;
	char line[256];
	size_t line_n;
	uint64_t timer;
	int64_t idle_ns, last_ns; /* idle_ns < 0: no idle limit */
	int64_t start_ns, connect_ns, head_ns, total_ns; /* 0 = no head / total limit */
	char *rbuf;
};

static void unref(st_http *h);
static void on_fd(st_loop *l, int fd, uint32_t ev, void *ud);
static void step(st_http *h);

static void close_conn(st_http *h)
{
	if (h->fd_added)
		st_loop_del_fd(h->loop, h->fd);
	h->fd_added = false;
	st_tls_free(h->tls);
	h->tls = NULL;
	if (h->fd >= 0)
		close(h->fd);
	h->fd = -1;
}

static void abandon_job(st_http *h);

static void destroy(st_http *h)
{
	close_conn(h);
	abandon_job(h);
	if (h->timer)
		st_loop_cancel_timer(h->loop, h->timer);
	if (h->kick)
		st_loop_cancel_timer(h->loop, h->kick);
	if (h->ai)
		freeaddrinfo(h->ai);
	st_buf_free(&h->req);
	st_buf_free(&h->tunnel);
	st_buf_free(&h->head);
	free(h->url_copy);
	free(h->rbuf);
	free(h);
}

static void unref(st_http *h)
{
	if (--h->refs == 0)
		destroy(h);
}

/* Terminal: deliver on_done once, then drop the owner reference. */
static void finish(st_http *h, const char *err)
{
	if (h->dead)
		return;
	h->dead = true;
	h->state = S_DONE;
	close_conn(h);
	abandon_job(h);
	if (h->timer) {
		st_loop_cancel_timer(h->loop, h->timer);
		h->timer = 0;
	}
	if (h->kick) {
		st_loop_cancel_timer(h->loop, h->kick);
		h->kick = 0;
	}
	char msg[512];
	if (err)
		snprintf(msg, sizeof msg, "%s", err);
	if (h->h.on_done)
		h->h.on_done(h->h.ud, err ? msg : NULL, h->stage);
	unref(h);
}

static void fail_errno(st_http *h, const char *what, int e)
{
	char msg[512];
	snprintf(msg, sizeof msg, "http: %s %s:%s: %s", what, h->url.host, h->url.port, strerror(e));
	finish(h, msg);
}

static void fail_st(st_http *h)
{
	char msg[512];
	snprintf(msg, sizeof msg, "%s", st_errmsg());
	finish(h, msg);
}

static void watch(st_http *h, uint32_t ev)
{
	if (h->paused && h->state == S_BODY)
		return;
	if (!h->fd_added) {
		if (st_loop_add_fd(h->loop, h->fd, ev, on_fd, h) < 0) {
			fail_st(h);
			return;
		}
		h->fd_added = true;
	} else {
		st_loop_mod_fd(h->loop, h->fd, ev);
	}
}

/* ---- timers ---- */

/* Go time.Duration.String for whole seconds: "15s", "1m0s", "15m0s", "1h0m0s". */
static void fmt_dur(char *out, size_t n, int64_t ns)
{
	long long s = ns / 1000000000;
	if (s < 60)
		snprintf(out, n, "%llds", s);
	else if (s < 3600)
		snprintf(out, n, "%lldm%llds", s / 60, s % 60);
	else
		snprintf(out, n, "%lldh%lldm%llds", s / 3600, s / 60 % 60, s % 60);
}

/* Deadlines, all from st_http_start: connect (until the TLS handshake is
 * done), head (until the response head arrived), total (whole request);
 * plus idle (no byte for idle_ns), not counted while paused. */
static void on_timer(st_loop *l, void *ud)
{
	st_http *h = ud;
	h->timer = 0;
	int64_t now = st_mono_ns(), el = now - h->start_ns;
	char d[32], msg[400];
	if (h->state <= S_HANDSHAKE && el >= h->connect_ns) {
		fmt_dur(d, sizeof d, h->connect_ns);
		snprintf(msg, sizeof msg, "http: %s:%s: no connection within %s", h->url.host, h->url.port, d);
		finish(h, msg);
		return;
	}
	if ((h->head_ns && h->state < S_BODY && el >= h->head_ns) || (h->total_ns && el >= h->total_ns)) {
		fmt_dur(d, sizeof d, h->head_ns && h->state < S_BODY && el >= h->head_ns ? h->head_ns : h->total_ns);
		snprintf(msg, sizeof msg, ST_HTTP_TIMEOUT "%s:%s: no response within %s", h->url.host, h->url.port, d);
		finish(h, msg);
		return;
	}
	if (h->idle_ns > 0 && h->state > S_HANDSHAKE && !h->paused && now - h->last_ns >= h->idle_ns) {
		fmt_dur(d, sizeof d, h->idle_ns);
		snprintf(msg, sizeof msg, ST_HTTP_TIMEOUT "%s:%s: no data for %s", h->url.host, h->url.port, d);
		finish(h, msg);
		return;
	}
	/* next check: the nearest deadline that can still apply, at most a slice */
	int64_t next = TIMER_SLICE_NS;
	if (h->state <= S_HANDSHAKE && h->connect_ns - el < next)
		next = h->connect_ns - el;
	if (h->head_ns && h->state < S_BODY && h->head_ns - el < next)
		next = h->head_ns - el;
	if (h->total_ns && h->total_ns - el < next)
		next = h->total_ns - el;
	if (h->idle_ns > 0 && !h->paused && h->idle_ns - (now - h->last_ns) < next)
		next = h->idle_ns - (now - h->last_ns);
	h->timer = st_loop_timer(l, next > 0 ? next : 0, on_timer, h);
}

static void touch(st_http *h)
{
	h->last_ns = st_mono_ns();
}

/* ---- resolve ----
 * Numeric hosts resolve inline (AI_NUMERICHOST never blocks). Names go to a
 * detached helper thread that owns a small job; the job's state decides
 * who frees it, so cancelling (or freeing the loop) while the thread runs
 * never leaves the thread touching freed memory:
 *   RUNNING -> POSTED  (thread done first: the posted task frees the job)
 *   RUNNING -> ABANDONED (cancelled first: the thread frees the job and
 *                         never touches the loop). */
enum { JOB_RUNNING, JOB_POSTED, JOB_ABANDONED };

struct resolve_job {
	_Atomic int state;
	st_loop *loop;
	st_http *h; /* NULL once the request was cancelled */
	char host[256], port[8];
	struct addrinfo *ai;
	int err;
};

static void free_job(struct resolve_job *j)
{
	if (j->ai)
		freeaddrinfo(j->ai);
	free(j);
}

static void abandon_job(st_http *h)
{
	struct resolve_job *j = h->job;
	if (!j)
		return;
	h->job = NULL;
	int expect = JOB_RUNNING;
	if (!atomic_compare_exchange_strong(&j->state, &expect, JOB_ABANDONED))
		j->h = NULL; /* already posted: the task frees it */
}

static void kicked(st_loop *l, void *ud)
{
	st_http *h = ud;
	h->kick = 0;
	step(h);
}

static void resolved(st_loop *l, void *ud)
{
	struct resolve_job *j = ud;
	st_http *h = j->h;
	if (!h) {
		free_job(j);
		return;
	}
	h->job = NULL;
	if (j->err) {
		char msg[512];
		snprintf(msg, sizeof msg, "http: resolve %s: %s", h->url.host, gai_strerror(j->err));
		free_job(j);
		finish(h, msg);
		return;
	}
	h->ai = h->ai_cur = j->ai;
	j->ai = NULL;
	free_job(j);
	h->state = S_CONNECT;
	step(h);
}

static void *resolve_thread(void *ud)
{
	struct resolve_job *j = ud;
	struct addrinfo hints = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM, .ai_flags = AI_ADDRCONFIG};
	j->err = getaddrinfo(j->host, j->port, &hints, &j->ai);
	int expect = JOB_RUNNING;
	if (atomic_compare_exchange_strong(&j->state, &expect, JOB_POSTED))
		st_loop_post(j->loop, resolved, j);
	else
		free_job(j);
	return NULL;
}

/* Start resolving; 0 or -1 with st_err. */
static int start_resolve(st_http *h)
{
	struct addrinfo hints = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM, .ai_flags = AI_NUMERICHOST};
	const char *host = h->proxy ? h->proxy->host : h->url.host;
	const char *port = h->proxy ? h->proxy->port : h->url.port;
	if (getaddrinfo(host, port, &hints, &h->ai) == 0) {
		h->ai_cur = h->ai;
		h->state = S_CONNECT;
		h->kick = st_loop_timer(h->loop, 0, kicked, h); /* callbacks never run inside st_http_start */
		return 0;
	}
	struct resolve_job *j = st_xcalloc(1, sizeof *j);
	atomic_init(&j->state, JOB_RUNNING);
	j->loop = h->loop;
	j->h = h;
	snprintf(j->host, sizeof j->host, "%s", host);
	snprintf(j->port, sizeof j->port, "%s", port);
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	pthread_attr_setstacksize(&attr, 256u << 10);
	pthread_t th;
	int e = pthread_create(&th, &attr, resolve_thread, j);
	pthread_attr_destroy(&attr);
	if (e) {
		free(j);
		st_seterr("http: cannot start resolver thread: %s", strerror(e));
		return -1;
	}
	h->job = j;
	return 0;
}

/* ---- connect ---- */

static void try_connect(st_http *h)
{
	while (h->ai_cur) {
		struct addrinfo *a = h->ai_cur;
		h->fd = st_socket_cloexec(a->ai_family, a->ai_socktype, a->ai_protocol, true);
		if (h->fd < 0) {
			h->ai_cur = a->ai_next;
			continue;
		}
		int one = 1;
		setsockopt(h->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
		if (connect(h->fd, a->ai_addr, a->ai_addrlen) == 0 || errno == EINPROGRESS) {
			watch(h, ST_EV_WRITE);
			return;
		}
		int e = errno;
		close(h->fd);
		h->fd = -1;
		h->ai_cur = a->ai_next;
		if (!h->ai_cur) {
			fail_errno(h, "connect", e);
			return;
		}
	}
	fail_errno(h, "connect", ECONNREFUSED);
}

static void begin_origin(st_http *h)
{
	if (h->url.tls) {
		h->tls = st_tls_client(h->fd, h->url.host);
		if (!h->tls) {
			fail_st(h);
			return;
		}
		h->state = S_HANDSHAKE;
	} else {
		h->state = S_SEND;
	}
	step(h);
}

static void connected(st_http *h)
{
	int err = 0;
	socklen_t len = sizeof err;
	getsockopt(h->fd, SOL_SOCKET, SO_ERROR, &err, &len);
	if (err) {
		close_conn(h);
		h->ai_cur = h->ai_cur->ai_next;
		if (!h->ai_cur) {
			fail_errno(h, "connect", err);
			return;
		}
		try_connect(h);
		return;
	}
	freeaddrinfo(h->ai);
	h->ai = h->ai_cur = NULL;
	if (h->proxy && h->url.tls) {
		h->state = S_PROXY_SEND;
		step(h);
	} else {
		begin_origin(h);
	}
}

/* ---- raw I/O over plain or TLS ---- */

static ssize_t io_read(st_http *h, void *p, size_t n)
{
	if (h->tls)
		return st_tls_read(h->tls, p, n);
	ssize_t r = read(h->fd, p, n);
	if (r < 0 && (errno == EAGAIN || errno == EINTR))
		return ST_IO_AGAIN;
	if (r < 0)
		st_seterr("http: read: %s", strerror(errno));
	return r;
}

static ssize_t io_write(st_http *h, const void *p, size_t n)
{
	if (h->tls)
		return st_tls_write(h->tls, p, n);
	ssize_t r = send(h->fd, p, n, MSG_NOSIGNAL);
	if (r < 0 && (errno == EAGAIN || errno == EINTR))
		return ST_IO_AGAIN;
	if (r < 0)
		st_seterr("http: write: %s", strerror(errno));
	return r;
}

static uint32_t io_want(st_http *h, uint32_t plain)
{
	return h->tls ? st_tls_want(h->tls) : plain;
}

/* ---- response parsing ---- */

/* Deliver body bytes; returns false when the request ended (callback
 * cancelled it). */
static bool emit(st_http *h, const char *p, size_t n)
{
	if (!n || !h->h.on_body)
		return true;
	h->refs++;
	h->h.on_body(h->h.ud, p, n);
	bool gone = h->dead;
	unref(h);
	return !gone;
}

static void body_complete(st_http *h)
{
	finish(h, NULL);
}

/* Consume body bytes. Returns false when h may be gone. */
static bool body_bytes(st_http *h, const char *p, size_t n)
{
	while (n && !h->dead) {
		switch (h->body) {
		case B_NONE: return true; /* trailing garbage after a bodiless response: ignore */
		case B_CLOSE: return emit(h, p, n);
		case B_LEN: {
			size_t k = n < h->remaining ? n : (size_t)h->remaining;
			h->remaining -= k;
			if (!emit(h, p, k))
				return false;
			if (!h->remaining) {
				body_complete(h);
				return false;
			}
			return true;
		}
		case B_CHUNKED:
			if (h->chunk == C_DATA) {
				size_t k = n < h->remaining ? n : (size_t)h->remaining;
				h->remaining -= k;
				if (!emit(h, p, k))
					return false;
				p += k;
				n -= k;
				if (!h->remaining)
					h->chunk = C_DATA_END;
				continue;
			}
			/* line-oriented states */
			char c = *p++;
			n--;
			if (c != '\n') {
				if (h->line_n + 1 >= sizeof h->line) {
					finish(h, "http: chunk header line too long");
					return false;
				}
				h->line[h->line_n++] = c;
				continue;
			}
			if (h->line_n && h->line[h->line_n - 1] == '\r')
				h->line_n--;
			h->line[h->line_n] = '\0';
			size_t ln = h->line_n;
			h->line_n = 0;
			if (h->chunk == C_DATA_END) {
				if (ln) {
					finish(h, "http: malformed chunk terminator");
					return false;
				}
				h->chunk = C_SIZE;
			} else if (h->chunk == C_SIZE) {
				char *end;
				errno = 0;
				unsigned long long sz = strtoull(h->line, &end, 16);
				if (end == h->line || errno || (*end && *end != ';' && *end != ' ' && *end != '\t')) {
					finish(h, "http: malformed chunk size");
					return false;
				}
				h->remaining = sz;
				h->chunk = sz ? C_DATA : C_TRAILER;
			} else if (!ln) { /* C_TRAILER: empty line ends the message */
				body_complete(h);
				return false;
			}
			continue;
		}
	}
	return !h->dead;
}

static bool has_token(const char *v, size_t n, const char *tok)
{
	size_t tn = strlen(tok);
	for (size_t i = 0; i + tn <= n; i++)
		if (!strncasecmp(v + i, tok, tn))
			return true;
	return false;
}

/* Try to parse a complete head from h->head. Returns 1 parsed (rest of the
 * buffer handled), 0 need more, -1 h finished. */
static int parse_head(st_http *h)
{
	for (;;) {
		char *p = h->head.p;
		char *end = NULL;
		size_t hl = 0;
		for (size_t i = 0; i + 1 < h->head.n; i++) {
			if (p[i] == '\n' && p[i + 1] == '\n') {
				end = p + i, hl = i + 2;
				break;
			}
			if (p[i] == '\n' && p[i + 1] == '\r' && i + 2 < h->head.n && p[i + 2] == '\n') {
				end = p + i, hl = i + 3;
				break;
			}
		}
		if (!end) {
			if (h->head.n > MAX_HEAD) {
				finish(h, "http: response head too large");
				return -1;
			}
			return 0;
		}
		/* status line */
		int status = 0;
		if (h->head.n < 12 || strncmp(p, "HTTP/1.", 7) || !isdigit((unsigned char)p[9]) ||
		    !isdigit((unsigned char)p[10]) || !isdigit((unsigned char)p[11])) {
			finish(h, "http: malformed status line");
			return -1;
		}
		status = (p[9] - '0') * 100 + (p[10] - '0') * 10 + (p[11] - '0');
		st_http_header hdr[MAX_HEADERS];
		size_t nh = 0;
		char *line = memchr(p, '\n', (size_t)(end - p) + 1) + 1;
		while (line <= end) {
			char *nl = memchr(line, '\n', (size_t)(end - line) + 1);
			size_t ll = (size_t)(nl - line);
			if (ll && line[ll - 1] == '\r')
				ll--;
			if (!ll)
				break;
			char *colon = memchr(line, ':', ll);
			if (!colon || colon == line) {
				finish(h, "http: malformed header line");
				return -1;
			}
			if (nh == MAX_HEADERS) {
				finish(h, "http: too many response headers");
				return -1;
			}
			char *v = colon + 1, *ve = line + ll;
			while (v < ve && (*v == ' ' || *v == '\t'))
				v++;
			while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t'))
				ve--;
			hdr[nh++] = (st_http_header){line, v, (size_t)(colon - line), (size_t)(ve - v)};
			line = nl + 1;
		}
		if (status >= 100 && status < 200 && status != 101) {
			memmove(h->head.p, h->head.p + hl, h->head.n - hl);
			h->head.n -= hl;
			continue;
		}
		st_http_response r = {status, hdr, nh};
		size_t vn;
		const char *te = st_http_header_get(&r, "transfer-encoding", &vn);
		const char *cl = st_http_header_get(&r, "content-length", NULL);
		if (status == 204 || status == 304) {
			h->body = B_NONE;
		} else if (te && has_token(te, vn, "chunked")) {
			h->body = B_CHUNKED;
			h->chunk = C_SIZE;
		} else if (cl) {
			char *e;
			errno = 0;
			unsigned long long len = strtoull(cl, &e, 10);
			if (errno || e == cl || (*e != '\r' && *e != '\n')) {
				finish(h, "http: bad content-length");
				return -1;
			}
			h->body = len ? B_LEN : B_NONE;
			h->remaining = len;
		} else {
			h->body = B_CLOSE;
		}
		h->state = S_BODY;
		h->stage = ST_HTTP_STAGE_BODY;
		if (h->h.on_head) {
			h->refs++;
			h->h.on_head(h->h.ud, &r);
			bool gone = h->dead;
			unref(h);
			if (gone)
				return -1;
		}
		if (h->body == B_NONE) {
			finish(h, NULL);
			return -1;
		}
		size_t rest = h->head.n - hl;
		if (rest) {
			/* Move the leftover out of head: callbacks may not see head reused. */
			char *tmp = st_xmalloc(rest);
			memcpy(tmp, h->head.p + hl, rest);
			st_buf_free(&h->head);
			bool alive = body_bytes(h, tmp, rest);
			free(tmp);
			if (!alive)
				return -1;
		} else {
			st_buf_free(&h->head);
		}
		return 1;
	}
}

static void on_eof(st_http *h)
{
	if (h->state == S_BODY && h->body == B_CLOSE) {
		finish(h, NULL);
		return;
	}
	finish(h, h->state == S_BODY ? "http: connection closed before the body ended"
				     : "http: connection closed before the response head");
}

static void do_read(st_http *h)
{
	for (;;) {
		if (h->dead || h->paused)
			return;
		ssize_t r = io_read(h, h->rbuf, READ_BUF);
		if (r == ST_IO_AGAIN) {
			watch(h, io_want(h, ST_EV_READ));
			return;
		}
		if (r < 0) {
			fail_st(h);
			return;
		}
		if (r == 0) {
			on_eof(h);
			return;
		}
		touch(h);
		if (h->state == S_HEAD) {
			st_buf_put(&h->head, h->rbuf, (size_t)r);
			if (parse_head(h) < 0)
				return;
		} else if (!body_bytes(h, h->rbuf, (size_t)r)) {
			return;
		}
	}
}

/* CONNECT stays in the connection phase: no origin bytes have been sent.
 * Both aggregate proxy head bytes and the individual head are bounded. */
static void proxy_read(st_http *h)
{
	for (;;) {
		ssize_t n = io_read(h, h->rbuf, READ_BUF);
		if (n == ST_IO_AGAIN) {
			watch(h, ST_EV_READ);
			return;
		}
		if (n < 0) {
			fail_st(h);
			return;
		}
		if (!n) {
			finish(h, "proxyconnect: EOF before CONNECT response");
			return;
		}
		touch(h);
		h->tunnel_read += (size_t)n;
		if (h->tunnel_read > MAX_HEAD) {
			finish(h, "proxyconnect: CONNECT response head too large");
			return;
		}
		st_buf_put(&h->head, h->rbuf, (size_t)n);
		for (;;) {
			char *end = strstr(h->head.p, "\r\n\r\n");
			if (!end)
				break;
			size_t used = (size_t)(end + 4 - h->head.p);
			const char *p = h->head.p;
			if (used < 16 || (strncmp(p, "HTTP/1.1 ", 9) && strncmp(p, "HTTP/1.0 ", 9)) ||
			    !isdigit((unsigned char)p[9]) || !isdigit((unsigned char)p[10]) ||
			    !isdigit((unsigned char)p[11]) || (p[12] != ' ' && p[12] != '\r')) {
				finish(h, "proxyconnect: malformed CONNECT response status");
				return;
			}
			int status = (p[9] - '0') * 100 + (p[10] - '0') * 10 + p[11] - '0';
			if (status >= 100 && status < 200 && status != 101) {
				memmove(h->head.p, h->head.p + used, h->head.n - used);
				h->head.n -= used;
				h->head.p[h->head.n] = 0;
				continue;
			}
			if (status < 200 || status >= 300) {
				char msg[96];
				snprintf(msg, sizeof msg, "proxyconnect: CONNECT rejected with HTTP %d", status);
				finish(h, msg);
				return;
			}
			if (used != h->head.n) {
				finish(h, "proxyconnect: unexpected bytes after CONNECT response");
				return;
			}
			st_buf_free(&h->head);
			begin_origin(h);
			return;
		}
	}
}

static void step(st_http *h)
{
	switch (h->state) {
	case S_RESOLVE:
	case S_DONE: return;
	case S_CONNECT: try_connect(h); return;
	case S_PROXY_SEND:
		while (h->tunnel_off < h->tunnel.n) {
			ssize_t n = io_write(h, h->tunnel.p + h->tunnel_off, h->tunnel.n - h->tunnel_off);
			if (n == ST_IO_AGAIN) {
				watch(h, ST_EV_WRITE);
				return;
			}
			if (n <= 0) {
				if (!n)
					st_seterr("proxyconnect: EOF sending CONNECT");
				fail_st(h);
				return;
			}
			h->tunnel_off += (size_t)n;
			touch(h);
		}
		st_buf_free(&h->tunnel);
		h->state = S_PROXY_HEAD;
		/* fallthrough */
	case S_PROXY_HEAD: proxy_read(h); return;
	case S_HANDSHAKE: {
		int r = st_tls_handshake(h->tls);
		if (r == ST_IO_AGAIN) {
			watch(h, st_tls_want(h->tls));
			return;
		}
		if (r < 0) {
			fail_st(h);
			return;
		}
		touch(h);
		h->state = S_SEND;
	}
		/* fallthrough */
	case S_SEND:
		while (h->req_off < h->req.n) {
			ssize_t r = io_write(h, h->req.p + h->req_off, h->req.n - h->req_off);
			if (r == ST_IO_AGAIN) {
				watch(h, io_want(h, ST_EV_WRITE));
				return;
			}
			if (r < 0) {
				fail_st(h);
				return;
			}
			h->stage = ST_HTTP_STAGE_SENT;
			h->req_off += (size_t)r;
			touch(h);
		}
		st_buf_free(&h->req);
		h->state = S_HEAD;
		/* fallthrough */
	case S_HEAD:
	case S_BODY: do_read(h); return;
	}
}

static void on_fd(st_loop *l, int fd, uint32_t ev, void *ud)
{
	st_http *h = ud;
	if (h->state == S_CONNECT) {
		connected(h);
		return;
	}
	step(h);
}

st_http *st_http_start(st_loop *l, const st_http_request *req, const st_http_handler *hd)
{
	st_http *h = st_xcalloc(1, sizeof *h);
	h->url_copy = st_xstrndup(req->url, strlen(req->url));
	if (st_url_parse(h->url_copy, &h->url) < 0) {
		free(h->url_copy);
		free(h);
		return NULL;
	}
	h->proxy = st_proxy_for(&h->url);
	if (st_proxy_check(h->proxy) < 0) {
		free(h->url_copy);
		free(h);
		return NULL;
	}
	if (h->url.tls && st_tls_init() < 0) {
		free(h->url_copy);
		free(h);
		return NULL;
	}
	h->loop = l;
	h->h = *hd;
	h->fd = -1;
	h->idle_ns = req->idle_timeout_ns ? req->idle_timeout_ns : 300LL * 1000000000;
	h->connect_ns = req->connect_timeout_ns > 0 ? req->connect_timeout_ns : CONNECT_TIMEOUT_NS;
	h->head_ns = req->head_timeout_ns > 0 ? req->head_timeout_ns : 0;
	h->total_ns = req->total_timeout_ns > 0 ? req->total_timeout_ns : 0;
	h->rbuf = st_xmalloc(READ_BUF);
	const char *method = req->method ? req->method : "GET";
	bool default_port = !strcmp(h->url.port, h->url.tls ? "443" : "80");
	bool v6 = strchr(h->url.host, ':') != NULL;
	if (h->proxy && !h->url.tls)
		st_buf_printf(&h->req, "%s http://%s%s%s%s%s%s HTTP/1.1\r\n", method,
			      v6 ? "[" : "", h->url.host, v6 ? "]" : "", default_port ? "" : ":",
			      default_port ? "" : h->url.port, h->url.path);
	else
		st_buf_printf(&h->req, "%s %s HTTP/1.1\r\n", method, h->url.path);
	st_buf_printf(&h->req, "Host: %s%s%s%s%s\r\nConnection: close\r\n",
		      v6 ? "[" : "", h->url.host, v6 ? "]" : "", default_port ? "" : ":",
		      default_port ? "" : h->url.port);
	if (h->proxy && !h->url.tls && h->proxy->auth)
		st_buf_printf(&h->req, "Proxy-Authorization: %s\r\n", h->proxy->auth);
	if (h->proxy && h->url.tls) {
		st_buf_printf(&h->tunnel, "CONNECT %s%s%s:%s HTTP/1.1\r\nHost: %s%s%s:%s\r\n",
			      v6 ? "[" : "", h->url.host, v6 ? "]" : "", h->url.port,
			      v6 ? "[" : "", h->url.host, v6 ? "]" : "", h->url.port);
		if (h->proxy->auth)
			st_buf_printf(&h->tunnel, "Proxy-Authorization: %s\r\n", h->proxy->auth);
		st_buf_puts(&h->tunnel, "\r\n");
	}
	if (req->body || strcmp(method, "GET"))
		st_buf_printf(&h->req, "Content-Length: %zu\r\n", req->body_n);
	if (req->headers)
		st_buf_puts(&h->req, req->headers);
	st_buf_put(&h->req, "\r\n", 2);
	if (req->body_n)
		st_buf_put(&h->req, req->body, req->body_n);
	h->refs = 1; /* owner; callbacks hold a temporary extra reference */
	h->state = S_RESOLVE;
	h->stage = ST_HTTP_STAGE_CONNECT;
	touch(h);
	h->start_ns = h->last_ns;
	h->timer = st_loop_timer(l, 0, on_timer, h); /* computes the first real check */
	if (start_resolve(h) < 0) {
		destroy(h);
		return NULL;
	}
	return h;
}

void st_http_cancel(st_http *h)
{
	if (!h || h->dead)
		return;
	h->dead = true;
	h->state = S_DONE;
	close_conn(h);
	abandon_job(h);
	if (h->timer) {
		st_loop_cancel_timer(h->loop, h->timer);
		h->timer = 0;
	}
	if (h->kick) {
		st_loop_cancel_timer(h->loop, h->kick);
		h->kick = 0;
	}
	unref(h);
}

static void resume(st_loop *l, void *ud)
{
	st_http *h = ud;
	h->kick = 0;
	if (!h->paused && h->state == S_BODY)
		do_read(h);
}

void st_http_pause(st_http *h, bool paused)
{
	if (h->dead || h->paused == paused)
		return;
	h->paused = paused;
	if (h->state != S_BODY)
		return;
	if (paused) {
		if (h->fd_added)
			st_loop_del_fd(h->loop, h->fd);
		h->fd_added = false;
		return;
	}
	touch(h);
	/* TLS may hold decrypted bytes the fd will not signal: read on the next
	 * turn (a timer, so cancel can drop it). */
	if (!h->kick)
		h->kick = st_loop_timer(h->loop, 0, resume, h);
}
