/* fetch.c - blocking, thread-safe HTTP/1.1 GET client with a keep-alive
 * pool (include/sting/fetch.h).
 *
 * Each call runs on its caller's thread: getaddrinfo, a non-blocking
 * connect bounded by 30 s, the TLS handshake (30 s), then blocking reads
 * with a 300 s idle limit. Connections are kept per scheme://host:port
 * (through a proxy: per proxy and target) when the response allows it
 * (HTTP/1.1 without "Connection: close", or HTTP/1.0 keep-alive, body
 * fully read); a request that fails on a reused connection before any
 * response byte arrived is retried once on a new connection.
 */
#include "sting/fetch.h"
#include "sting/json.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define CONNECT_TIMEOUT_MS 30000
#define TLS_TIMEOUT_S 30
#define READ_TIMEOUT_S 300
#define IDLE_KEEP_NS (90LL * 1000000000)
#define MAX_HEAD (1u << 20)
#define READ_BUF (64u << 10)
#define DRAIN_MAX (256u << 10) /* a skipped body up to this size keeps the connection */

/* ---- errors ---- */

/* strerror with a lowercase first letter, as Go's syscall.Errno words it. */
static void set_errno(int e)
{
	char buf[128];
	const char *s = strerror_r(e, buf, sizeof buf);
	char out[128];
	snprintf(out, sizeof out, "%s", s);
	out[0] = (char)tolower((unsigned char)out[0]);
	st_seterr("%s", out);
}

/* ---- proxies (Go's golang.org/x/net/http/httpproxy) ---- */

typedef struct {
	bool set;
	char host[256];
	char port[8];
	char *auth; /* "Basic <base64>" or NULL */
	bool bad;   /* a scheme Sting does not speak */
	char bad_scheme[32];
} proxy_conf;

static struct {
	proxy_conf http, https;
	char *no_proxy;
} proxies;
static pthread_once_t proxy_once = PTHREAD_ONCE_INIT;

static const char *env2(const char *upper, const char *lower)
{
	const char *v = getenv(upper);
	if (!v || !*v)
		v = getenv(lower);
	return v && *v ? v : NULL;
}

static void parse_proxy(const char *v, proxy_conf *pc)
{
	if (!v)
		return;
	pc->set = true;
	st_buf u = {0};
	const char *sep = strstr(v, "://");
	if (!sep) {
		st_buf_puts(&u, "http://");
		st_buf_puts(&u, v);
	} else {
		size_t sn = (size_t)(sep - v);
		if (!(sn == 4 && !strncasecmp(v, "http", 4))) {
			pc->bad = true;
			snprintf(pc->bad_scheme, sizeof pc->bad_scheme, "%.*s", (int)sn, v);
			return;
		}
		st_buf_puts(&u, "http://");
		st_buf_puts(&u, sep + 3);
	}
	/* userinfo */
	char *hostpart = u.p + 7;
	char *slash = hostpart + strcspn(hostpart, "/?#");
	char *at = NULL;
	for (char *q = hostpart; q < slash; q++)
		if (*q == '@')
			at = q;
	if (at) {
		st_buf cred = {0};
		/* percent-decoding of user:password */
		for (char *q = hostpart; q < at; q++) {
			if (*q == '%' && q + 2 < at && isxdigit((unsigned char)q[1]) && isxdigit((unsigned char)q[2])) {
				char hx[3] = {q[1], q[2], 0};
				st_buf_putc(&cred, (char)strtol(hx, NULL, 16));
				q += 2;
			} else {
				st_buf_putc(&cred, *q);
			}
		}
		st_buf a = {0};
		st_buf_puts(&a, "Basic ");
		st_b64_encode(&a, (const uint8_t *)cred.p, cred.n);
		pc->auth = a.p;
		st_buf_free(&cred);
		memmove(hostpart, at + 1, strlen(at + 1) + 1);
	}
	st_url url;
	if (st_url_parse(u.p, &url) < 0) {
		pc->bad = true;
		snprintf(pc->bad_scheme, sizeof pc->bad_scheme, "?");
	} else {
		snprintf(pc->host, sizeof pc->host, "%s", url.host);
		snprintf(pc->port, sizeof pc->port, "%s", url.port);
	}
	st_buf_free(&u);
}

static void load_proxies(void)
{
	/* Under CGI, HTTP_PROXY may come from a request header: ignored. */
	if (!getenv("REQUEST_METHOD"))
		parse_proxy(env2("HTTP_PROXY", "http_proxy"), &proxies.http);
	parse_proxy(env2("HTTPS_PROXY", "https_proxy"), &proxies.https);
	const char *np = env2("NO_PROXY", "no_proxy");
	if (np)
		proxies.no_proxy = st_xstrndup(np, strlen(np));
}

static bool host_is_loopback(const char *host)
{
	if (!strcasecmp(host, "localhost"))
		return true;
	struct in_addr a4;
	struct in6_addr a6;
	if (inet_pton(AF_INET, host, &a4) == 1)
		return (ntohl(a4.s_addr) >> 24) == 127;
	if (inet_pton(AF_INET6, host, &a6) == 1)
		return IN6_IS_ADDR_LOOPBACK(&a6);
	return false;
}

/* host inside CIDR "a.b.c.d/n" or "x::/n". */
static bool in_cidr(const char *host, const char *cidr)
{
	const char *slash = strchr(cidr, '/');
	if (!slash)
		return false;
	char net[64];
	size_t nn = (size_t)(slash - cidr);
	if (nn >= sizeof net)
		return false;
	memcpy(net, cidr, nn);
	net[nn] = 0;
	int bits = atoi(slash + 1);
	uint8_t a[16], b[16];
	int len;
	if (inet_pton(AF_INET, net, b) == 1 && inet_pton(AF_INET, host, a) == 1)
		len = 4;
	else if (inet_pton(AF_INET6, net, b) == 1 && inet_pton(AF_INET6, host, a) == 1)
		len = 16;
	else
		return false;
	if (bits < 0 || bits > len * 8)
		return false;
	for (int i = 0; i < bits; i++)
		if (((a[i / 8] ^ b[i / 8]) >> (7 - i % 8)) & 1)
			return false;
	return true;
}

/* Whether NO_PROXY exempts host:port. */
static bool no_proxy_match(const char *host, const char *port)
{
	if (!proxies.no_proxy)
		return false;
	char *list = st_xstrndup(proxies.no_proxy, strlen(proxies.no_proxy));
	bool match = false;
	char *save = NULL;
	for (char *tok = strtok_r(list, ",", &save); tok && !match; tok = strtok_r(NULL, ",", &save)) {
		while (*tok == ' ')
			tok++;
		size_t tn = strlen(tok);
		while (tn && tok[tn - 1] == ' ')
			tok[--tn] = 0;
		if (!tn)
			continue;
		for (char *q = tok; *q; q++)
			*q = (char)tolower((unsigned char)*q);
		if (!strcmp(tok, "*")) {
			match = true;
			break;
		}
		if (strchr(tok, '/')) {
			match = in_cidr(host, tok);
			continue;
		}
		struct in6_addr a6;
		struct in_addr a4;
		if (inet_pton(AF_INET, tok, &a4) == 1 || inet_pton(AF_INET6, tok, &a6) == 1) {
			match = !strcmp(tok, host);
			continue;
		}
		/* host[:port] */
		char *colon = strrchr(tok, ':');
		const char *mport = NULL;
		if (colon && !strchr(tok, ']')) {
			*colon = 0;
			mport = colon + 1;
		}
		if (mport && strcmp(mport, port))
			continue;
		if (!strncmp(tok, "*.", 2))
			tok++;
		char lhost[256];
		snprintf(lhost, sizeof lhost, "%s", host);
		for (char *q = lhost; *q; q++)
			*q = (char)tolower((unsigned char)*q);
		size_t hn = strlen(lhost), dn = strlen(tok);
		if (tok[0] == '.') {
			/* ".example.com" matches example.com and its subdomains */
			if ((hn >= dn && !strcmp(lhost + hn - dn, tok)) || !strcmp(lhost, tok + 1))
				match = true;
		} else if (!strcmp(lhost, tok) || (hn > dn && lhost[hn - dn - 1] == '.' && !strcmp(lhost + hn - dn, tok))) {
			match = true;
		}
	}
	free(list);
	return match;
}

/* The proxy for a URL, NULL for a direct connection. */
static const proxy_conf *proxy_for(const st_url *u)
{
	pthread_once(&proxy_once, load_proxies);
	const proxy_conf *pc = u->tls ? &proxies.https : &proxies.http;
	if (!pc->set || host_is_loopback(u->host) || no_proxy_match(u->host, u->port))
		return NULL;
	return pc;
}

/* ---- connections and the pool ---- */

typedef struct conn {
	int fd;
	st_tls *tls;
	char *key;
	int64_t idle_since;
	struct conn *next;
} conn;

typedef struct host {
	char *key;
	conn *idle;
	int active; /* connections out of the pool (in use) */
	pthread_cond_t cond;
	struct host *next;
} host;

static pthread_mutex_t pool_mu = PTHREAD_MUTEX_INITIALIZER;
static host *hosts;
static pthread_once_t tls_once = PTHREAD_ONCE_INIT;
static int tls_ok;
static char tls_err[256];

static void init_tls(void)
{
	tls_ok = st_tls_init() == 0;
	if (!tls_ok)
		snprintf(tls_err, sizeof tls_err, "%s", st_errmsg());
}

static void conn_close(conn *c)
{
	if (!c)
		return;
	st_tls_free(c->tls);
	if (c->fd >= 0)
		close(c->fd);
	free(c->key);
	free(c);
}

static host *host_get(const char *key)
{
	for (host *h = hosts; h; h = h->next)
		if (!strcmp(h->key, key))
			return h;
	host *h = st_xcalloc(1, sizeof *h);
	h->key = st_xstrndup(key, strlen(key));
	pthread_cond_init(&h->cond, NULL);
	h->next = hosts;
	hosts = h;
	return h;
}

/* An idle connection for key (*reused true), or a slot to open one
 * (*reused false, returns NULL). Blocks while ST_FETCH_CONNS are busy. */
static conn *pool_take(const char *key, bool *reused)
{
	pthread_mutex_lock(&pool_mu);
	host *h = host_get(key);
	for (;;) {
		int64_t now = st_mono_ns();
		while (h->idle) {
			conn *c = h->idle;
			h->idle = c->next;
			if (now - c->idle_since < IDLE_KEEP_NS) {
				h->active++;
				pthread_mutex_unlock(&pool_mu);
				*reused = true;
				return c;
			}
			conn_close(c);
		}
		if (h->active < ST_FETCH_CONNS) {
			h->active++;
			pthread_mutex_unlock(&pool_mu);
			*reused = false;
			return NULL;
		}
		pthread_cond_wait(&h->cond, &pool_mu);
	}
}

/* Returns a slot; c (may be NULL) goes back idle when keep is set. */
static void pool_put(const char *key, conn *c, bool keep)
{
	pthread_mutex_lock(&pool_mu);
	host *h = host_get(key);
	h->active--;
	if (c && keep) {
		c->idle_since = st_mono_ns();
		c->next = h->idle;
		h->idle = c;
		c = NULL;
	}
	pthread_cond_signal(&h->cond);
	pthread_mutex_unlock(&pool_mu);
	conn_close(c);
}

void st_fetch_reset(void)
{
	pthread_mutex_lock(&pool_mu);
	for (host *h = hosts; h; h = h->next) {
		while (h->idle) {
			conn *c = h->idle;
			h->idle = c->next;
			conn_close(c);
		}
	}
	pthread_mutex_unlock(&pool_mu);
}

static void set_timeout(int fd, int seconds)
{
	struct timeval tv = {.tv_sec = seconds};
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
}

/* TCP connection to host:port within the connect timeout. */
static int dial(const char *hostname, const char *port)
{
	struct addrinfo hints = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM}, *res = NULL;
	int g = getaddrinfo(hostname, port, &hints, &res);
	if (g) {
		if (g == EAI_NONAME || g == EAI_NODATA || g == EAI_FAIL)
			st_seterr("no such host");
		else if (g == EAI_AGAIN)
			st_seterr("server misbehaving");
		else if (g == EAI_SYSTEM)
			set_errno(errno);
		else
			st_seterr("%s", gai_strerror(g));
		return -1;
	}
	int64_t deadline = st_mono_ns() + (int64_t)CONNECT_TIMEOUT_MS * 1000000;
	int err = ECONNREFUSED;
	int fd = -1;
	for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
		fd = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC | SOCK_NONBLOCK, ai->ai_protocol);
		if (fd < 0) {
			err = errno;
			continue;
		}
		int r = connect(fd, ai->ai_addr, ai->ai_addrlen);
		if (r < 0 && errno == EINPROGRESS) {
			struct pollfd pfd = {.fd = fd, .events = POLLOUT};
			int64_t left = (deadline - st_mono_ns()) / 1000000;
			int pr = left > 0 ? poll(&pfd, 1, (int)left) : 0;
			while (pr < 0 && errno == EINTR) {
				left = (deadline - st_mono_ns()) / 1000000;
				pr = left > 0 ? poll(&pfd, 1, (int)left) : 0;
			}
			if (pr == 0) {
				err = ETIMEDOUT;
			} else if (pr < 0) {
				err = errno;
			} else {
				socklen_t len = sizeof err;
				if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) < 0)
					err = errno;
				if (!err)
					r = 0;
			}
		} else if (r < 0) {
			err = errno;
		}
		if (r == 0)
			break;
		close(fd);
		fd = -1;
		if (err == ETIMEDOUT)
			break;
	}
	freeaddrinfo(res);
	if (fd < 0) {
		set_errno(err);
		return -1;
	}
	/* Blocking from here on, bounded by the socket timeouts. */
	int one = 1;
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
	int fl = fcntl(fd, F_GETFL);
	if (fl < 0 || fcntl(fd, F_SETFL, fl & ~O_NONBLOCK) < 0) {
		set_errno(errno);
		close(fd);
		return -1;
	}
	return fd;
}

static int conn_write(conn *c, const char *p, size_t n)
{
	while (n > 0) {
		ssize_t w;
		if (c->tls) {
			w = st_tls_write(c->tls, p, n);
			if (w == ST_IO_AGAIN) {
				set_errno(ETIMEDOUT);
				return -1;
			}
			if (w < 0)
				return -1;
		} else {
			w = send(c->fd, p, n, MSG_NOSIGNAL);
			if (w < 0) {
				if (errno == EINTR)
					continue;
				set_errno(errno == EAGAIN || errno == EWOULDBLOCK ? ETIMEDOUT : errno);
				return -1;
			}
		}
		p += w;
		n -= (size_t)w;
	}
	return 0;
}

/* >0 bytes, 0 at EOF, -1 with st_err. */
static ssize_t conn_read(conn *c, void *p, size_t n)
{
	for (;;) {
		ssize_t r;
		if (c->tls) {
			r = st_tls_read(c->tls, p, n);
			if (r == ST_IO_AGAIN) {
				set_errno(ETIMEDOUT);
				return -1;
			}
			return r;
		}
		r = recv(c->fd, p, n, 0);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0) {
			set_errno(errno == EAGAIN || errno == EWOULDBLOCK ? ETIMEDOUT : errno);
			return -1;
		}
		return r;
	}
}

/* ---- response reading ---- */

typedef struct {
	conn *c;
	char *buf;
	size_t pos, len;
	bool got_any; /* some response byte arrived */
} reader;

/* Refills an empty buffer: 1 more bytes, 0 EOF, -1 error. */
static int rd_fill(reader *r)
{
	ssize_t n = conn_read(r->c, r->buf, READ_BUF);
	if (n < 0)
		return -1;
	r->pos = 0;
	r->len = (size_t)n;
	if (n > 0)
		r->got_any = true;
	return n > 0;
}

/* One line without its "\n" (and "\r") appended to out; -1 with st_err
 * (EOF is "unexpected EOF", or eof_ok -> 0 with nothing read). */
static int rd_line(reader *r, st_buf *out, size_t max)
{
	st_buf_reset(out);
	for (;;) {
		if (r->pos == r->len) {
			int f = rd_fill(r);
			if (f < 0)
				return -1;
			if (f == 0) {
				st_seterr(out->n ? "unexpected EOF" : "EOF");
				return -1;
			}
		}
		char *nl = memchr(r->buf + r->pos, '\n', r->len - r->pos);
		size_t k = nl ? (size_t)(nl - (r->buf + r->pos)) : r->len - r->pos;
		if (out->n + k > max) {
			st_seterr("malformed HTTP response");
			return -1;
		}
		st_buf_put(out, r->buf + r->pos, k);
		r->pos += k;
		if (nl) {
			r->pos++;
			if (out->n && out->p[out->n - 1] == '\r')
				out->p[--out->n] = 0;
			return 0;
		}
	}
}

typedef struct {
	int status;
	int minor; /* HTTP/1.<minor> */
	st_http_header *h;
	size_t n, cap;
	st_buf raw; /* header storage */
} head;

static void head_free(head *hd)
{
	free(hd->h);
	st_buf_free(&hd->raw);
	memset(hd, 0, sizeof *hd);
}

static const char *head_get(const head *hd, const char *name, size_t *n)
{
	st_http_response r = {.status = hd->status, .headers = hd->h, .n_headers = hd->n};
	return st_http_header_get(&r, name, n);
}

/* Value of a header equals tok (case-insensitive, comma lists). */
static bool head_has_token(const head *hd, const char *name, const char *tok)
{
	size_t tn = strlen(tok);
	for (size_t i = 0; i < hd->n; i++) {
		if (strlen(name) != hd->h[i].name_n || strncasecmp(hd->h[i].name, name, hd->h[i].name_n))
			continue;
		const char *v = hd->h[i].value, *e = v + hd->h[i].value_n;
		while (v < e) {
			while (v < e && (*v == ' ' || *v == '\t' || *v == ','))
				v++;
			const char *s = v;
			while (v < e && *v != ',')
				v++;
			const char *t = v;
			while (t > s && (t[-1] == ' ' || t[-1] == '\t'))
				t--;
			if ((size_t)(t - s) == tn && !strncasecmp(s, tok, tn))
				return true;
		}
	}
	return false;
}

/* Reads a response head (1xx skipped). */
static int read_head(reader *r, head *hd)
{
	st_buf line = {0};
	for (;;) {
		head_free(hd);
		if (rd_line(r, &line, MAX_HEAD) < 0) {
			if (!strcmp(st_errmsg(), "EOF"))
				st_seterr(r->got_any ? "unexpected EOF" : "EOF");
			st_buf_free(&line);
			return -1;
		}
		/* "HTTP/1.x NNN reason" */
		if (line.n < 12 || strncmp(line.p, "HTTP/1.", 7) || !isdigit((unsigned char)line.p[7]) ||
		    line.p[8] != ' ' || !isdigit((unsigned char)line.p[9]) || !isdigit((unsigned char)line.p[10]) ||
		    !isdigit((unsigned char)line.p[11]) || (line.n > 12 && line.p[12] != ' ')) {
			st_seterr("malformed HTTP response \"%.64s\"", line.p);
			st_buf_free(&line);
			return -1;
		}
		hd->minor = line.p[7] - '0';
		hd->status = (line.p[9] - '0') * 100 + (line.p[10] - '0') * 10 + (line.p[11] - '0');
		/* Header lines are kept in raw as name\0value\0; offsets fixed up
		 * once raw stops growing. */
		size_t total = line.n;
		st_buf offs = {0};
		for (;;) {
			if (rd_line(r, &line, MAX_HEAD) < 0) {
				if (!strcmp(st_errmsg(), "EOF"))
					st_seterr("unexpected EOF");
				st_buf_free(&offs);
				st_buf_free(&line);
				return -1;
			}
			total += line.n;
			if (total > MAX_HEAD) {
				st_seterr("malformed HTTP response");
				st_buf_free(&offs);
				st_buf_free(&line);
				return -1;
			}
			if (line.n == 0)
				break;
			char *colon = memchr(line.p, ':', line.n);
			if (!colon || colon == line.p) {
				st_seterr("malformed MIME header line: %.64s", line.p);
				st_buf_free(&offs);
				st_buf_free(&line);
				return -1;
			}
			size_t nn = (size_t)(colon - line.p);
			const char *v = colon + 1, *ve = line.p + line.n;
			while (v < ve && (*v == ' ' || *v == '\t'))
				v++;
			while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t'))
				ve--;
			size_t rec[4] = {hd->raw.n, nn, 0, (size_t)(ve - v)};
			st_buf_put(&hd->raw, line.p, nn);
			st_buf_putc(&hd->raw, 0);
			rec[2] = hd->raw.n;
			st_buf_put(&hd->raw, v, rec[3]);
			st_buf_putc(&hd->raw, 0);
			st_buf_put(&offs, rec, sizeof rec);
		}
		size_t nrec = offs.n / sizeof(size_t[4]);
		hd->h = st_xcalloc(nrec ? nrec : 1, sizeof *hd->h);
		hd->n = nrec;
		for (size_t i = 0; i < nrec; i++) {
			size_t rec[4];
			memcpy(rec, offs.p + i * sizeof rec, sizeof rec);
			hd->h[i] = (st_http_header){.name = hd->raw.p + rec[0], .name_n = rec[1],
						    .value = hd->raw.p + rec[2], .value_n = rec[3]};
		}
		st_buf_free(&offs);
		if (hd->status >= 100 && hd->status < 200 && hd->status != 101)
			continue;
		st_buf_free(&line);
		return 0;
	}
}

typedef enum { B_NONE, B_LENGTH, B_CHUNKED, B_CLOSE } body_kind;

typedef struct {
	body_kind kind;
	uint64_t left;      /* B_LENGTH: bytes to come; B_CHUNKED: of the chunk */
	bool chunk_done;    /* B_CHUNKED: last chunk seen */
	bool bad_framing;   /* B_CHUNKED: no CRLF after the last data delivered */
	bool keep;          /* the connection may be reused afterwards */
} body_state;

static int body_setup(const head *hd, body_state *b)
{
	memset(b, 0, sizeof *b);
	bool close_conn = head_has_token(hd, "Connection", "close");
	b->keep = hd->minor >= 1 ? !close_conn : head_has_token(hd, "Connection", "keep-alive");
	if (hd->status == 204 || hd->status == 304 || hd->status == 101) {
		b->kind = B_NONE;
		return 0;
	}
	size_t vn;
	const char *te = head_get(hd, "Transfer-Encoding", &vn);
	if (te && head_has_token(hd, "Transfer-Encoding", "chunked")) {
		b->kind = B_CHUNKED;
		return 0;
	}
	const char *cl = head_get(hd, "Content-Length", &vn);
	if (cl) {
		uint64_t v = 0;
		if (vn == 0) {
			st_seterr("bad Content-Length \"\"");
			return -1;
		}
		for (size_t i = 0; i < vn; i++) {
			if (!isdigit((unsigned char)cl[i]) || v > (UINT64_MAX - 9) / 10) {
				st_seterr("bad Content-Length \"%.*s\"", (int)(vn > 32 ? 32 : vn), cl);
				return -1;
			}
			v = v * 10 + (uint64_t)(cl[i] - '0');
		}
		b->kind = B_LENGTH;
		b->left = v;
		return 0;
	}
	b->kind = B_CLOSE;
	b->keep = false;
	return 0;
}

/* Next piece of the body: *p, *n (n 0 = end); -1 with st_err. */
static int body_next(reader *r, body_state *b, const char **p, size_t *n)
{
	*n = 0;
	if (b->bad_framing) {
		st_seterr("malformed chunked encoding");
		return -1;
	}
	switch (b->kind) {
	case B_NONE: return 0;
	case B_LENGTH:
		if (b->left == 0)
			return 0;
		if (r->pos == r->len) {
			int f = rd_fill(r);
			if (f <= 0) {
				if (f == 0)
					st_seterr("unexpected EOF");
				return -1;
			}
		}
		*n = r->len - r->pos;
		if (*n > b->left)
			*n = (size_t)b->left;
		*p = r->buf + r->pos;
		r->pos += *n;
		b->left -= *n;
		return 0;
	case B_CLOSE: {
		if (r->pos == r->len) {
			int f = rd_fill(r);
			if (f < 0)
				return -1;
			if (f == 0)
				return 0;
		}
		*n = r->len - r->pos;
		*p = r->buf + r->pos;
		r->pos = r->len;
		return 0;
	}
	case B_CHUNKED: {
		st_buf line = {0};
		while (b->left == 0) {
			if (b->chunk_done) {
				st_buf_free(&line);
				return 0;
			}
			if (rd_line(r, &line, 4096) < 0) {
				if (!strcmp(st_errmsg(), "EOF"))
					st_seterr("unexpected EOF");
				st_buf_free(&line);
				return -1;
			}
			size_t k = strcspn(line.p, ";");
			while (k && (line.p[k - 1] == ' ' || line.p[k - 1] == '\t'))
				k--;
			uint64_t v = 0;
			if (k == 0 || k > 16) {
				st_seterr("malformed chunked encoding");
				st_buf_free(&line);
				return -1;
			}
			for (size_t i = 0; i < k; i++) {
				int d = isdigit((unsigned char)line.p[i])
						? line.p[i] - '0'
						: (isxdigit((unsigned char)line.p[i]) ? (tolower((unsigned char)line.p[i]) - 'a' + 10) : -1);
				if (d < 0) {
					st_seterr("malformed chunked encoding");
					st_buf_free(&line);
					return -1;
				}
				v = v << 4 | (uint64_t)d;
			}
			if (v == 0) {
				/* trailers up to the empty line */
				do {
					if (rd_line(r, &line, MAX_HEAD) < 0) {
						if (!strcmp(st_errmsg(), "EOF"))
							st_seterr("unexpected EOF");
						st_buf_free(&line);
						return -1;
					}
				} while (line.n);
				b->chunk_done = true;
				st_buf_free(&line);
				return 0;
			}
			b->left = v;
		}
		st_buf_free(&line);
		if (r->pos == r->len) {
			int f = rd_fill(r);
			if (f <= 0) {
				if (f == 0)
					st_seterr("unexpected EOF");
				return -1;
			}
		}
		*n = r->len - r->pos;
		if (*n > b->left)
			*n = (size_t)b->left;
		*p = r->buf + r->pos;
		r->pos += *n;
		b->left -= *n;
		if (b->left == 0) {
			/* the CRLF after the chunk data */
			st_buf crlf = {0};
			int lr = rd_line(r, &crlf, 2);
			bool bad = lr < 0 || crlf.n != 0;
			st_buf_free(&crlf);
			if (bad) {
				/* this piece is delivered; the error follows on the next call */
				b->bad_framing = true;
				b->keep = false;
			}
		}
		return 0;
	}
	}
	return 0;
}

/* ---- requests ---- */

/* An absolute URL for Location relative to base. */
static char *resolve_location(const char *base, const char *loc, size_t ln)
{
	st_buf out = {0};
	if ((ln >= 7 && !strncasecmp(loc, "http://", 7)) || (ln >= 8 && !strncasecmp(loc, "https://", 8))) {
		st_buf_put(&out, loc, ln);
		return out.p;
	}
	const char *scheme_end = strstr(base, "://");
	const char *auth = scheme_end + 3;
	const char *path = auth + strcspn(auth, "/?#");
	if (ln >= 2 && loc[0] == '/' && loc[1] == '/') {
		st_buf_put(&out, base, (size_t)(scheme_end - base) + 1);
		st_buf_put(&out, loc, ln);
		return out.p;
	}
	st_buf_put(&out, base, (size_t)(path - base));
	if (ln && loc[0] == '/') {
		st_buf_put(&out, loc, ln);
		return out.p;
	}
	/* relative path: the base path up to its last '/' */
	size_t pn = strcspn(path, "?#");
	const char *last = NULL;
	for (const char *q = path; q < path + pn; q++)
		if (*q == '/')
			last = q;
	if (last)
		st_buf_put(&out, path, (size_t)(last - path) + 1);
	else
		st_buf_putc(&out, '/');
	if (ln && loc[0] == '?') {
		/* "?q" keeps the whole base path */
		out.n -= last ? (size_t)(last - path) + 1 : 1;
		st_buf_put(&out, path, pn);
	}
	st_buf_put(&out, loc, ln);
	return out.p;
}

static bool is_redirect(int status)
{
	return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

/* Opens a connection for u (through pc when set). */
static conn *open_conn(const st_url *u, const proxy_conf *pc, const char *key)
{
	if (pc && pc->bad) {
		st_seterr("proxyconnect: unsupported proxy scheme \"%s\"", pc->bad_scheme);
		return NULL;
	}
	int fd = pc ? dial(pc->host, pc->port) : dial(u->host, u->port);
	if (fd < 0)
		return NULL;
	conn *c = st_xcalloc(1, sizeof *c);
	c->fd = fd;
	c->key = st_xstrndup(key, strlen(key));
	set_timeout(fd, TLS_TIMEOUT_S);
	if (pc && u->tls) {
		/* CONNECT tunnel */
		st_buf req = {0};
		bool v6 = strchr(u->host, ':') != NULL;
		st_buf_printf(&req, "CONNECT %s%s%s:%s HTTP/1.1\r\nHost: %s%s%s:%s\r\n", v6 ? "[" : "", u->host,
			      v6 ? "]" : "", u->port, v6 ? "[" : "", u->host, v6 ? "]" : "", u->port);
		if (pc->auth)
			st_buf_printf(&req, "Proxy-Authorization: %s\r\n", pc->auth);
		st_buf_puts(&req, "\r\n");
		int w = conn_write(c, req.p, req.n);
		st_buf_free(&req);
		if (w < 0) {
			conn_close(c);
			return NULL;
		}
		char *buf = st_xmalloc(READ_BUF);
		reader r = {.c = c, .buf = buf};
		head hd = {0};
		int hr = read_head(&r, &hd);
		if (hr == 0 && hd.status != 200) {
			st_seterr("%d %s", hd.status, "proxy refused the tunnel");
			hr = -1;
		}
		head_free(&hd);
		free(buf);
		if (hr < 0) {
			conn_close(c);
			return NULL;
		}
	}
	if (u->tls) {
		pthread_once(&tls_once, init_tls);
		if (!tls_ok) {
			st_seterr("%s", tls_err);
			conn_close(c);
			return NULL;
		}
		c->tls = st_tls_client(fd, u->host);
		if (!c->tls) {
			conn_close(c);
			return NULL;
		}
		int hr = st_tls_handshake(c->tls);
		if (hr != 0) {
			if (hr == ST_IO_AGAIN)
				set_errno(ETIMEDOUT);
			conn_close(c);
			return NULL;
		}
	}
	set_timeout(fd, READ_TIMEOUT_S);
	return c;
}

/* Drains a skipped body to keep the connection; false when it cannot. */
static bool drain(reader *r, body_state *b)
{
	if (!b->keep || b->kind == B_CLOSE || (b->kind == B_LENGTH && b->left > DRAIN_MAX))
		return false;
	size_t total = 0;
	for (;;) {
		const char *p;
		size_t n;
		if (body_next(r, b, &p, &n) < 0)
			return false;
		if (n == 0)
			return true;
		total += n;
		if (total > DRAIN_MAX)
			return false;
	}
}

const char *st_fetch_header(const st_fetch_head *h, const char *name, size_t *n)
{
	st_http_response r = {.status = h->status, .headers = h->headers, .n_headers = h->n_headers};
	return st_http_header_get(&r, name, n);
}

/* One request/response on url. *location is set (malloc'd) for a
 * followed redirect. */
static int one(const st_fetch_req *rq, const char *url, char **location, bool may_redirect)
{
	char *copy = st_xstrndup(url, strcspn(url, "#"));
	st_url u;
	if (st_url_parse(copy, &u) < 0) {
		free(copy);
		return -1;
	}
	const proxy_conf *pc = proxy_for(&u);
	bool v6 = strchr(u.host, ':') != NULL;
	bool default_port = !strcmp(u.port, u.tls ? "443" : "80");
	st_buf key = {0};
	if (pc)
		st_buf_printf(&key, "proxy %s:%s ", pc->host, pc->port);
	st_buf_printf(&key, "%s://%s:%s", u.tls ? "https" : "http", u.host, u.port);
	st_buf req = {0};
	if (pc && !u.tls)
		st_buf_printf(&req, "GET %s HTTP/1.1\r\n", copy);
	else
		st_buf_printf(&req, "GET %s HTTP/1.1\r\n", u.path);
	st_buf_printf(&req, "Host: %s%s%s%s%s\r\nUser-Agent: sting\r\n", v6 ? "[" : "", u.host, v6 ? "]" : "",
		      default_port ? "" : ":", default_port ? "" : u.port);
	if (pc && !u.tls && pc->auth)
		st_buf_printf(&req, "Proxy-Authorization: %s\r\n", pc->auth);
	if (rq->headers)
		st_buf_puts(&req, rq->headers);
	st_buf_puts(&req, "\r\n");

	int rc = -1;
	char *buf = st_xmalloc(READ_BUF);
	for (int attempt = 0; attempt < 2; attempt++) {
		bool reused;
		conn *c = pool_take(key.p, &reused);
		if (!c) {
			c = open_conn(&u, pc, key.p);
			if (!c) {
				pool_put(key.p, NULL, false);
				break;
			}
		}
		reader r = {.c = c, .buf = buf};
		head hd = {0};
		if (conn_write(c, req.p, req.n) < 0 || read_head(&r, &hd) < 0) {
			head_free(&hd);
			pool_put(key.p, c, false);
			if (reused && !r.got_any)
				continue; /* a stale keep-alive connection */
			if (!strcmp(st_errmsg(), "EOF"))
				st_seterr("EOF");
			break;
		}
		body_state b;
		if (body_setup(&hd, &b) < 0) {
			head_free(&hd);
			pool_put(key.p, c, false);
			break;
		}
		size_t ln;
		const char *loc = head_get(&hd, "Location", &ln);
		if (is_redirect(hd.status) && loc) {
			if (!may_redirect) {
				st_seterr("%s", rq->redirect_error ? rq->redirect_error : "too many redirects");
				head_free(&hd);
				pool_put(key.p, c, drain(&r, &b) && r.pos == r.len);
				break;
			}
			*location = resolve_location(copy, loc, ln);
			head_free(&hd);
			pool_put(key.p, c, drain(&r, &b) && r.pos == r.len);
			rc = 0;
			break;
		}
		st_fetch_head fh = {.status = hd.status, .url = url, .headers = hd.h, .n_headers = hd.n};
		int want = rq->on_head ? rq->on_head(rq->ud, &fh) : 0;
		head_free(&hd);
		if (want < 0) {
			pool_put(key.p, c, false);
			rc = ST_FETCH_ABORTED;
			break;
		}
		if (want == 1) {
			pool_put(key.p, c, drain(&r, &b) && r.pos == r.len);
			rc = 0;
			break;
		}
		rc = 0;
		for (;;) {
			const char *p;
			size_t n;
			if (body_next(&r, &b, &p, &n) < 0) {
				rc = -1;
				break;
			}
			if (n == 0)
				break;
			if (rq->on_body && rq->on_body(rq->ud, p, n) < 0) {
				rc = ST_FETCH_ABORTED;
				break;
			}
		}
		pool_put(key.p, c, rc == 0 && b.keep && r.pos == r.len);
		break;
	}
	free(buf);
	st_buf_free(&req);
	st_buf_free(&key);
	free(copy);
	return rc;
}

int st_fetch(const st_fetch_req *r)
{
	char *url = st_xstrndup(r->url, strlen(r->url));
	for (int hops = 0;; hops++) {
		char *next = NULL;
		int rc = one(r, url, &next, hops < r->max_redirects);
		free(url);
		if (rc != 0 || !next)
			return rc;
		url = next;
	}
}

typedef struct {
	st_buf *body;
	int status;
} doc_state;

static int doc_head(void *ud, const st_fetch_head *h)
{
	doc_state *d = ud;
	d->status = h->status;
	return h->status == 200 ? 0 : 1;
}

static int doc_body(void *ud, const void *p, size_t n)
{
	doc_state *d = ud;
	st_buf_put(d->body, p, n);
	return 0;
}

int st_fetch_doc(const char *url, const char *accept, int max_redirects, const char *redirect_error, st_buf *body,
		 int *status)
{
	char hdr[256];
	if (accept)
		snprintf(hdr, sizeof hdr, "Accept: %s\r\n", accept);
	doc_state d = {.body = body};
	st_fetch_req rq = {.url = url,
			   .headers = accept ? hdr : NULL,
			   .max_redirects = max_redirects,
			   .redirect_error = redirect_error,
			   .ud = &d,
			   .on_head = doc_head,
			   .on_body = doc_body};
	int rc = st_fetch(&rq);
	if (status)
		*status = rc == 0 ? d.status : 0;
	if (rc != 0)
		return -1;
	if (d.status != 200) {
		st_seterr("HTTP %d", d.status);
		return -1;
	}
	return 0;
}
