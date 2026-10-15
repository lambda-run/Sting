/* cgroup.c - per-sandbox memory limits (spec/env.md section 8.5): the
 * D-Bus request for the session scope and the cgroup v2 layout below it.
 * See include/sting/cgroup.h. */
#include "sting/cgroup.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/un.h>
#include <unistd.h>

#include "sting/store.h"

#define CGROUP2_MAGIC 0x63677270
#define CALL_TIMEOUT_NS (25 * (int64_t)1000000000) /* the sd-bus default */

static const char reason_no_v2[] = "cgroup v2 is not mounted at /sys/fs/cgroup";
static const char reason_no_runtime[] = "$XDG_RUNTIME_DIR is not set";
static const char reason_no_manager[] = "no systemd user manager";
static const char reason_no_on_bus[] = "the user bus has no systemd user manager";
static const char reason_no_memory[] = "the memory controller is not delegated";

/* Go's syscall.Errno text: strerror lowercased. */
static const char *errtext(int e, char out[128])
{
	snprintf(out, 128, "%s", strerror(e));
	for (char *p = out; *p; p++)
		if (*p >= 'A' && *p <= 'Z')
			*p = (char)(*p - 'A' + 'a');
	return out;
}

void st_cgroup_warning(st_buf *out, const char *reason)
{
	st_buf_printf(out,
		      "sting: warning: per-sandbox memory limits are unavailable: %s; sandboxes are capped only by their tmpfs size and their pages can be swapped to disk",
		      reason);
}

void st_cgroup_oom_message(st_buf *out, uint64_t size)
{
	char s[ST_FMT_MAX];
	st_buf_printf(out, "sandbox out of memory (limit %s): every process was killed and its changes are lost",
		      st_fmtsize((int64_t)size, s));
}

/* ======================================================================
 * D-Bus wire format (D-Bus specification 0.43): Sting writes
 * little-endian protocol-1 messages and reads either byte order.
 * ====================================================================== */

enum { MSG_CALL = 1, MSG_RETURN = 2, MSG_ERROR = 3, MSG_SIGNAL = 4 };
enum { FLAG_NO_AUTO_START = 0x02 };
enum {
	FIELD_PATH = 1,
	FIELD_INTERFACE = 2,
	FIELD_MEMBER = 3,
	FIELD_ERROR_NAME = 4,
	FIELD_REPLY_SERIAL = 5,
	FIELD_DESTINATION = 6,
	FIELD_SIGNATURE = 8,
};
#define MAX_MESSAGE ((uint64_t)128 << 20)

static const char systemd_name[] = "org.freedesktop.systemd1";
static const char systemd_path[] = "/org/freedesktop/systemd1";
static const char manager_iface[] = "org.freedesktop.systemd1.Manager";
static const char bus_name[] = "org.freedesktop.DBus";
static const char bus_path_obj[] = "/org/freedesktop/DBus";
static const char job_removed_rule[] =
	"type='signal',sender='org.freedesktop.systemd1',path='/org/freedesktop/systemd1',interface='org.freedesktop.systemd1.Manager',member='JobRemoved'";

/* Alignment counts from the start of the buffer: the message, or a body
 * built separately (bodies start 8-aligned). */
static void e_pad(st_buf *b, size_t n)
{
	while (b->n % n)
		st_buf_putc(b, 0);
}

static void put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static void e_u32(st_buf *b, uint32_t v)
{
	uint8_t p[4];
	e_pad(b, 4);
	put_le32(p, v);
	st_buf_put(b, p, 4);
}

static void e_u64(st_buf *b, uint64_t v)
{
	uint8_t p[8];
	e_pad(b, 8);
	put_le32(p, (uint32_t)v);
	put_le32(p + 4, (uint32_t)(v >> 32));
	st_buf_put(b, p, 8);
}

/* s or o */
static void e_str(st_buf *b, const char *s)
{
	size_t n = strlen(s);
	e_u32(b, (uint32_t)n);
	st_buf_put(b, s, n + 1);
}

/* g */
static void e_sig(st_buf *b, const char *s)
{
	size_t n = strlen(s);
	st_buf_putc(b, (char)n);
	st_buf_put(b, s, n + 1);
}

/* An array: e_array_begin writes the length slot and pads to the element
 * alignment; e_array_end fills in the length of what followed. */
struct arr {
	size_t at, start;
};

static struct arr e_array_begin(st_buf *b, size_t elem_align)
{
	struct arr a;
	e_u32(b, 0);
	a.at = b->n - 4;
	e_pad(b, elem_align);
	a.start = b->n;
	return a;
}

static void e_array_end(st_buf *b, struct arr a)
{
	put_le32((uint8_t *)b->p + a.at, (uint32_t)(b->n - a.start));
}

/* A header field whose value is string-like (o, s or g). */
struct field {
	uint8_t code;
	const char *sig;
	const char *val;
};

/* A whole method call: fixed header, the fields in order, padding to 8,
 * body. */
static void message(st_buf *out, uint32_t serial, uint8_t flags, const struct field *f, size_t nf, const st_buf *body)
{
	st_buf m = {0};
	uint8_t fixed[12] = {'l', MSG_CALL, flags, 1};
	put_le32(fixed + 4, (uint32_t)(body ? body->n : 0));
	put_le32(fixed + 8, serial);
	st_buf_put(&m, fixed, sizeof fixed);
	struct arr a = e_array_begin(&m, 8);
	for (size_t i = 0; i < nf; i++) {
		e_pad(&m, 8);
		st_buf_putc(&m, (char)f[i].code);
		e_sig(&m, f[i].sig);
		if (!strcmp(f[i].sig, "g"))
			e_sig(&m, f[i].val);
		else
			e_str(&m, f[i].val);
	}
	e_array_end(&m, a);
	e_pad(&m, 8);
	if (body)
		st_buf_put(&m, body->p, body->n);
	st_buf_put(out, m.p, m.n);
	st_buf_free(&m);
}

static size_t call_fields(struct field f[5], const char *path, const char *iface, const char *member,
			  const char *dest, const char *signature)
{
	f[0] = (struct field){FIELD_PATH, "o", path};
	f[1] = (struct field){FIELD_INTERFACE, "s", iface};
	f[2] = (struct field){FIELD_MEMBER, "s", member};
	f[3] = (struct field){FIELD_DESTINATION, "s", dest};
	if (!*signature)
		return 4;
	f[4] = (struct field){FIELD_SIGNATURE, "g", signature};
	return 5;
}

void st_cgroup_auth_bytes(st_buf *out, int euid)
{
	static const char hex[] = "0123456789abcdef";
	char dec[16];
	int n = snprintf(dec, sizeof dec, "%d", euid);
	st_buf_put(out, "\0AUTH EXTERNAL ", 15);
	for (int i = 0; i < n; i++) {
		st_buf_putc(out, hex[(uint8_t)dec[i] >> 4]);
		st_buf_putc(out, hex[(uint8_t)dec[i] & 15]);
	}
	st_buf_puts(out, "\r\nBEGIN\r\n");
}

static void hello_msg(st_buf *out, uint32_t serial)
{
	struct field f[5];
	size_t n = call_fields(f, bus_path_obj, bus_name, "Hello", bus_name, "");
	message(out, serial, 0, f, n, NULL);
}

static void add_match_msg(st_buf *out, uint32_t serial)
{
	st_buf body = {0};
	e_str(&body, job_removed_rule);
	struct field f[5];
	size_t n = call_fields(f, bus_path_obj, bus_name, "AddMatch", bus_name, "s");
	message(out, serial, 0, f, n, &body);
	st_buf_free(&body);
}

/* StartTransientUnit("sting-<pid>.scope", "fail", [PIDs au [pid],
 * Delegate b true, MemoryMax t budget, MemorySwapMax t 0], []). */
static void start_transient_unit_msg(st_buf *out, uint32_t serial, uint8_t flags, int pid, uint64_t budget)
{
	st_buf e = {0};
	char unit[32];
	snprintf(unit, sizeof unit, "sting-%d.scope", pid);
	e_str(&e, unit);
	e_str(&e, "fail");
	struct arr props = e_array_begin(&e, 8);
	e_pad(&e, 8);
	e_str(&e, "PIDs");
	e_sig(&e, "au");
	struct arr pids = e_array_begin(&e, 4);
	e_u32(&e, (uint32_t)pid);
	e_array_end(&e, pids);
	e_pad(&e, 8);
	e_str(&e, "Delegate");
	e_sig(&e, "b");
	e_u32(&e, 1);
	e_pad(&e, 8);
	e_str(&e, "MemoryMax");
	e_sig(&e, "t");
	e_u64(&e, budget);
	e_pad(&e, 8);
	e_str(&e, "MemorySwapMax");
	e_sig(&e, "t");
	e_u64(&e, 0);
	const char *slice = getenv("STING_BENCH_SLICE");
	if (slice && *slice) {
		e_pad(&e, 8);
		e_str(&e, "Slice");
		e_sig(&e, "s");
		e_str(&e, slice);
	}
	e_array_end(&e, props);
	e_array_end(&e, e_array_begin(&e, 8));
	struct field f[5];
	size_t n = call_fields(f, systemd_path, manager_iface, "StartTransientUnit", systemd_name, "ssa(sv)a(sa(sv))");
	message(out, serial, flags, f, n, &e);
	st_buf_free(&e);
}

void st_cgroup_private_stream(st_buf *out, int euid, int pid, uint64_t budget)
{
	st_cgroup_auth_bytes(out, euid);
	start_transient_unit_msg(out, 1, 0, pid, budget);
}

void st_cgroup_bus_calls(st_buf *out, int pid, uint64_t budget)
{
	hello_msg(out, 1);
	add_match_msg(out, 2);
	start_transient_unit_msg(out, 3, FLAG_NO_AUTO_START, pid, budget);
}

/* ---- decoding ---- */

/* A string value inside a received message (D-Bus strings carry no NUL,
 * but the length keeps comparisons exact). */
struct sv {
	const char *p;
	size_t n;
};

static bool sv_eq(struct sv s, const char *lit)
{
	size_t n = strlen(lit);
	return s.n == n && !memcmp(s.p, lit, n);
}

/* A received message: the header fields Sting looks at and the body. */
struct msg {
	uint8_t typ;
	bool big;
	uint32_t serial, reply_serial;
	struct sv path, iface, member, err_name, signature;
	uint8_t *buf; /* whole message, owned */
	const uint8_t *body;
	size_t body_len;
};

/* Reads values from b; alignment is relative to b[0]. */
struct dec {
	const uint8_t *b;
	size_t len, off;
	bool big, err;
};

static void d_fail(struct dec *d)
{
	d->err = true;
	d->off = d->len;
}

static void d_align(struct dec *d, size_t n)
{
	while (d->off % n) {
		if (d->off >= d->len || d->b[d->off]) {
			d_fail(d);
			return;
		}
		d->off++;
	}
}

static const uint8_t *d_take(struct dec *d, size_t n)
{
	if (d->err || d->len - d->off < n) {
		d_fail(d);
		return NULL;
	}
	const uint8_t *p = d->b + d->off;
	d->off += n;
	return p;
}

static uint32_t get32(const uint8_t *p, bool big)
{
	if (big)
		return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
	return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
}

static uint32_t d_u32(struct dec *d)
{
	d_align(d, 4);
	const uint8_t *p = d_take(d, 4);
	return p ? get32(p, d->big) : 0;
}

/* s or o */
static struct sv d_str(struct dec *d)
{
	uint32_t n = d_u32(d);
	const uint8_t *p = d_take(d, (size_t)n + 1);
	if (!p || p[n]) {
		d_fail(d);
		return (struct sv){"", 0};
	}
	return (struct sv){(const char *)p, n};
}

/* g */
static struct sv d_sig(struct dec *d)
{
	const uint8_t *p = d_take(d, 1);
	if (!p)
		return (struct sv){"", 0};
	const uint8_t *q = d_take(d, (size_t)p[0] + 1);
	if (!q || q[p[0]]) {
		d_fail(d);
		return (struct sv){"", 0};
	}
	return (struct sv){(const char *)q, p[0]};
}

/* The alignment of the single complete type starting with t. */
static size_t align_of(char t)
{
	switch (t) {
	case 'y':
	case 'g':
	case 'v':
		return 1;
	case 'n':
	case 'q':
		return 2;
	case 'x':
	case 't':
	case 'd':
	case '(':
	case '{':
		return 8;
	}
	return 4;
}

/* The length of the first complete type in s[0..n), or 0. */
static size_t one(const char *s, size_t n)
{
	if (!n)
		return 0;
	switch (s[0]) {
	case 'a': {
		size_t k = one(s + 1, n - 1);
		return k ? 1 + k : 0;
	}
	case '(':
	case '{': {
		char end = s[0] == '{' ? '}' : ')';
		size_t i = 1;
		while (i < n && s[i] != end) {
			size_t k = one(s + i, n - i);
			if (!k)
				return 0;
			i += k;
		}
		return i >= n ? 0 : i + 1;
	}
	}
	return 1;
}

/* Passes over one value of the complete type t[0..n). */
static void d_skip(struct dec *d, const char *t, size_t n, int depth)
{
	if (d->err)
		return;
	if (depth > 64 || !n) {
		d_fail(d);
		return;
	}
	switch (t[0]) {
	case 'y':
		d_take(d, 1);
		break;
	case 'n':
	case 'q':
		d_align(d, 2);
		d_take(d, 2);
		break;
	case 'b':
	case 'i':
	case 'u':
	case 'h':
		d_u32(d);
		break;
	case 'x':
	case 't':
	case 'd':
		d_align(d, 8);
		d_take(d, 8);
		break;
	case 's':
	case 'o':
		d_str(d);
		break;
	case 'g':
		d_sig(d);
		break;
	case 'v': {
		struct sv s = d_sig(d);
		if (one(s.p, s.n) != s.n) {
			d_fail(d);
			return;
		}
		d_skip(d, s.p, s.n, depth + 1);
		break;
	}
	case 'a': {
		uint32_t len = d_u32(d);
		d_align(d, align_of(t[1]));
		size_t end = d->off + len;
		if (len > MAX_MESSAGE || end > d->len) {
			d_fail(d);
			return;
		}
		while (!d->err && d->off < end)
			d_skip(d, t + 1, n - 1, depth + 1);
		if (d->off != end)
			d_fail(d);
		break;
	}
	case '(':
	case '{': {
		d_align(d, 8);
		const char *in = t + 1;
		size_t left = n - 2;
		while (!d->err && left) {
			size_t k = one(in, left);
			if (!k) {
				d_fail(d);
				return;
			}
			d_skip(d, in, k, depth + 1);
			in += k;
			left -= k;
		}
		break;
	}
	default:
		d_fail(d);
	}
}

/* A buffered stream with one deadline for the whole exchange. */
struct conn {
	int fd;
	int64_t deadline;
	size_t off, len;
	uint8_t buf[4096];
};

/* Waits for ev until the deadline: 0 ready, -1 timeout or error. */
static int conn_wait(struct conn *c, short ev)
{
	for (;;) {
		int64_t left = c->deadline - st_mono_ns();
		if (left <= 0)
			return -1;
		struct pollfd p = {.fd = c->fd, .events = ev};
		int r = poll(&p, 1, (int)((left + 999999) / 1000000));
		if (r > 0)
			return 0;
		if (r < 0 && errno != EINTR)
			return -1;
	}
}

static int conn_fill(struct conn *c)
{
	for (;;) {
		if (conn_wait(c, POLLIN) < 0)
			return -1;
		ssize_t r = recv(c->fd, c->buf, sizeof c->buf, MSG_DONTWAIT);
		if (r > 0) {
			c->off = 0;
			c->len = (size_t)r;
			return 0;
		}
		if (r == 0 || (errno != EINTR && errno != EAGAIN))
			return -1;
	}
}

static int conn_read(struct conn *c, void *dst, size_t n)
{
	uint8_t *p = dst;
	while (n) {
		if (c->off == c->len && conn_fill(c) < 0)
			return -1;
		size_t k = c->len - c->off < n ? c->len - c->off : n;
		memcpy(p, c->buf + c->off, k);
		c->off += k;
		p += k;
		n -= k;
	}
	return 0;
}

static int conn_write(struct conn *c, const void *data, size_t n)
{
	const uint8_t *p = data;
	while (n) {
		ssize_t r = send(c->fd, p, n, MSG_NOSIGNAL | MSG_DONTWAIT);
		if (r > 0) {
			p += r;
			n -= (size_t)r;
			continue;
		}
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0 && errno == EAGAIN && conn_wait(c, POLLOUT) == 0)
			continue;
		return -1;
	}
	return 0;
}

static void msg_free(struct msg *m)
{
	free(m->buf);
	m->buf = NULL;
}

/* Reads one message: 0, or -1 on EOF, timeout or a malformed message. */
static int read_msg(struct conn *c, struct msg *m)
{
	uint8_t fixed[16];
	memset(m, 0, sizeof *m);
	if (conn_read(c, fixed, sizeof fixed) < 0)
		return -1;
	bool big;
	if (fixed[0] == 'l')
		big = false;
	else if (fixed[0] == 'B')
		big = true;
	else
		return -1;
	if (fixed[3] != 1)
		return -1;
	uint64_t body_len = get32(fixed + 4, big);
	uint64_t fields_len = get32(fixed + 12, big);
	uint64_t total = 16 + ((fields_len + 7) & ~(uint64_t)7) + body_len;
	if (total > MAX_MESSAGE)
		return -1;
	uint8_t *b = st_xmalloc((size_t)total);
	memcpy(b, fixed, sizeof fixed);
	if (conn_read(c, b + 16, (size_t)total - 16) < 0) {
		free(b);
		return -1;
	}
	m->buf = b;
	m->typ = fixed[1];
	m->big = big;
	m->serial = get32(fixed + 8, big);
	struct dec d = {.b = b, .len = (size_t)(16 + fields_len), .off = 16, .big = big};
	while (!d.err && d.off < d.len) {
		d_align(&d, 8);
		const uint8_t *code = d_take(&d, 1);
		struct sv s = d_sig(&d);
		if (d.err)
			break;
		if (code[0] == FIELD_REPLY_SERIAL && sv_eq(s, "u")) {
			m->reply_serial = d_u32(&d);
		} else if (code[0] == FIELD_SIGNATURE && sv_eq(s, "g")) {
			m->signature = d_sig(&d);
		} else if ((sv_eq(s, "s") || sv_eq(s, "o")) && code[0] >= FIELD_PATH && code[0] <= FIELD_ERROR_NAME) {
			struct sv v = d_str(&d);
			switch (code[0]) {
			case FIELD_PATH:
				m->path = v;
				break;
			case FIELD_INTERFACE:
				m->iface = v;
				break;
			case FIELD_MEMBER:
				m->member = v;
				break;
			default:
				m->err_name = v;
			}
		} else if (one(s.p, s.n) != s.n) {
			d_fail(&d);
		} else {
			d_skip(&d, s.p, s.n, 0);
		}
	}
	if (d.err) {
		msg_free(m);
		return -1;
	}
	m->body = b + 16 + ((fields_len + 7) & ~(uint64_t)7);
	m->body_len = (size_t)body_len;
	return 0;
}

/* Reads the leading body values, whose types are all s, o, g or u, into
 * a (u as its number in num); false when the signature does not start
 * with want or the body is malformed. */
static bool msg_args(const struct msg *m, const char *want, struct sv *a, uint32_t *num)
{
	size_t n = strlen(want);
	if (m->signature.n < n || memcmp(m->signature.p, want, n))
		return false;
	struct dec d = {.b = m->body, .len = m->body_len, .big = m->big};
	for (size_t i = 0; i < n; i++) {
		switch (want[i]) {
		case 's':
		case 'o':
			a[i] = d_str(&d);
			break;
		case 'g':
			a[i] = d_sig(&d);
			break;
		case 'u':
			*num = d_u32(&d);
			a[i] = (struct sv){"", 0};
			break;
		}
	}
	return !d.err;
}

/* The server's SASL answer must be "OK <guid>\r\n". */
static bool read_ok(struct conn *c)
{
	char line[512];
	size_t n = 0;
	while (n < sizeof line) {
		if (conn_read(c, line + n, 1) < 0)
			return false;
		if (line[n++] == '\n')
			return n >= 5 && !memcmp(line, "OK ", 3) && line[n - 2] == '\r';
	}
	return false;
}

static int unavailable(const char *reason)
{
	st_seterr("%s", reason);
	return -1;
}

static int refusal(const struct msg *m)
{
	if (sv_eq(m->err_name, "org.freedesktop.DBus.Error.ServiceUnknown") ||
	    sv_eq(m->err_name, "org.freedesktop.DBus.Error.NameHasNoOwner"))
		return unavailable(reason_no_on_bus);
	struct sv a[1] = {{"", 0}};
	uint32_t num;
	if (!msg_args(m, "s", a, &num))
		a[0] = (struct sv){"", 0};
	st_seterr("systemd refused the scope: %.*s: %.*s", (int)m->err_name.n, m->err_name.p, (int)a[0].n, a[0].p);
	return -1;
}

/* JobRemoved results seen so far, by job path. */
struct results {
	char **job, **result;
	size_t n, cap;
};

static void results_set(struct results *r, struct sv job, struct sv result)
{
	for (size_t i = 0; i < r->n; i++)
		if (sv_eq(job, r->job[i])) {
			free(r->result[i]);
			r->result[i] = st_xstrndup(result.p, result.n);
			return;
		}
	if (r->n == r->cap) {
		r->cap = r->cap ? 2 * r->cap : 4;
		r->job = st_xrealloc(r->job, r->cap * sizeof *r->job);
		r->result = st_xrealloc(r->result, r->cap * sizeof *r->result);
	}
	r->job[r->n] = st_xstrndup(job.p, job.n);
	r->result[r->n++] = st_xstrndup(result.p, result.n);
}

static const char *results_get(const struct results *r, const char *job, size_t n)
{
	for (size_t i = 0; i < r->n; i++)
		if (strlen(r->job[i]) == n && !memcmp(r->job[i], job, n))
			return r->result[i];
	return NULL;
}

static void results_free(struct results *r)
{
	for (size_t i = 0; i < r->n; i++) {
		free(r->job[i]);
		free(r->result[i]);
	}
	free(r->job);
	free(r->result);
}

static int converse(struct conn *c, bool bus, int euid, int pid, uint64_t budget)
{
	st_buf out = {0};
	if (bus)
		st_cgroup_auth_bytes(&out, euid);
	else
		st_cgroup_private_stream(&out, euid, pid, budget);
	int w = conn_write(c, out.p, out.n);
	st_buf_free(&out);
	if (w < 0 || !read_ok(c))
		return ST_CGROUP_NO_PEER;
	uint32_t serial = 1;
	if (bus) {
		st_cgroup_bus_calls(&out, pid, budget);
		w = conn_write(c, out.p, out.n);
		st_buf_free(&out);
		if (w < 0)
			return unavailable(reason_no_manager);
		serial = 3;
	}
	char *job = NULL;
	size_t job_len = 0;
	struct results res = {0};
	int ret = -1;
	for (;;) {
		struct msg m;
		if (read_msg(c, &m) < 0) {
			ret = unavailable(reason_no_manager);
			break;
		}
		struct sv a[4];
		uint32_t num;
		bool stop = false;
		if ((m.typ == MSG_RETURN || m.typ == MSG_ERROR) && m.reply_serial && m.reply_serial < serial) {
			/* Hello or AddMatch */
			if (m.typ == MSG_ERROR) {
				ret = unavailable(reason_no_manager);
				stop = true;
			}
		} else if (m.typ == MSG_ERROR && m.reply_serial == serial) {
			ret = refusal(&m);
			stop = true;
		} else if (m.typ == MSG_RETURN && m.reply_serial == serial) {
			if (!msg_args(&m, "o", a, &num)) {
				ret = unavailable(reason_no_manager);
				stop = true;
			} else {
				free(job);
				job = st_xstrndup(a[0].p, a[0].n);
				job_len = a[0].n;
			}
		} else if (m.typ == MSG_SIGNAL && sv_eq(m.member, "JobRemoved") && sv_eq(m.iface, manager_iface) &&
			   sv_eq(m.path, systemd_path)) {
			if (msg_args(&m, "uoss", a, &num))
				results_set(&res, a[1], a[3]);
		}
		msg_free(&m);
		if (stop)
			break;
		if (!job || !job_len)
			continue;
		const char *result = results_get(&res, job, job_len);
		if (!result)
			continue;
		if (strcmp(result, "done")) {
			st_seterr("the scope job ended with \"%s\"", result);
			ret = -1;
		} else {
			ret = 0;
		}
		break;
	}
	free(job);
	results_free(&res);
	return ret;
}

int st_cgroup_converse(int fd, bool bus, int euid, int pid, uint64_t budget)
{
	struct conn *c = st_xmalloc(sizeof *c);
	c->fd = fd;
	c->deadline = st_mono_ns() + CALL_TIMEOUT_NS;
	c->off = c->len = 0;
	int r = converse(c, bus, euid, pid, budget);
	free(c);
	return r;
}

/* ---- the scope request ---- */

static bool is_hex(char c)
{
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static int unhex(char c)
{
	if (c >= 'a')
		return c - 'a' + 10;
	if (c >= 'A')
		return c - 'A' + 10;
	return c - '0';
}

/* Appends s[0..n) with its %XX escapes decoded. */
static void unescape_addr(st_buf *out, const char *s, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		if (s[i] == '%' && i + 2 < n && is_hex(s[i + 1]) && is_hex(s[i + 2])) {
			st_buf_putc(out, (char)(unhex(s[i + 1]) << 4 | unhex(s[i + 2])));
			i += 2;
			continue;
		}
		st_buf_putc(out, s[i]);
	}
}

void st_cgroup_bus_path(const struct st_cgroup_scope_req *q, st_buf *out)
{
	const char *s = q->bus_address ? q->bus_address : "";
	for (;;) {
		const char *end = strchr(s, ';');
		size_t n = end ? (size_t)(end - s) : strlen(s);
		if (n >= 5 && !memcmp(s, "unix:", 5)) {
			const char *kv = s + 5, *stop = s + n;
			for (;;) {
				const char *comma = memchr(kv, ',', (size_t)(stop - kv));
				const char *kend = comma ? comma : stop;
				if (kend - kv >= 5 && !memcmp(kv, "path=", 5)) {
					unescape_addr(out, kv + 5, (size_t)(kend - kv - 5));
					return;
				}
				if (!comma)
					break;
				kv = comma + 1;
			}
		}
		if (!end)
			break;
		s = end + 1;
	}
	st_buf_printf(out, "%s/bus", q->runtime_dir ? q->runtime_dir : "");
}

/* Connects (within 25 s) and runs the exchange: as st_cgroup_converse; a
 * socket that cannot be reached is ST_CGROUP_NO_PEER. */
static int over(const struct st_cgroup_scope_req *q, const char *path, bool bus)
{
	struct sockaddr_un a = {.sun_family = AF_UNIX};
	size_t n = strlen(path);
	if (n >= sizeof a.sun_path)
		return ST_CGROUP_NO_PEER;
	memcpy(a.sun_path, path, n);
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd < 0)
		return ST_CGROUP_NO_PEER;
	int r = connect(fd, (struct sockaddr *)&a, sizeof a);
	if (r < 0 && (errno == EINPROGRESS || errno == EALREADY || errno == EINTR)) {
		int64_t deadline = st_mono_ns() + CALL_TIMEOUT_NS;
		for (;;) {
			int64_t left = deadline - st_mono_ns();
			if (left <= 0)
				break;
			struct pollfd p = {.fd = fd, .events = POLLOUT};
			int k = poll(&p, 1, (int)((left + 999999) / 1000000));
			if (k < 0 && errno == EINTR)
				continue;
			if (k > 0) {
				int e = 0;
				socklen_t el = sizeof e;
				if (!getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el) && !e)
					r = 0;
			}
			break;
		}
	}
	if (r < 0) {
		close(fd);
		return ST_CGROUP_NO_PEER;
	}
	r = st_cgroup_converse(fd, bus, q->euid, q->pid, q->budget);
	close(fd);
	return r;
}

int st_cgroup_scope_start(const struct st_cgroup_scope_req *q)
{
	struct statfs st;
	if (statfs(q->cgroup_root, &st) < 0 || st.f_type != CGROUP2_MAGIC)
		return unavailable(reason_no_v2);
	if (!q->runtime_dir || !*q->runtime_dir)
		return unavailable(reason_no_runtime);
	st_buf path = {0};
	if (q->private_path && *q->private_path)
		st_buf_puts(&path, q->private_path);
	else
		st_buf_printf(&path, "%s/systemd/private", q->runtime_dir);
	int r = over(q, path.p, false);
	if (r != ST_CGROUP_NO_PEER) {
		st_buf_free(&path);
		return r;
	}
	st_buf_reset(&path);
	st_cgroup_bus_path(q, &path);
	r = over(q, path.p, true);
	st_buf_free(&path);
	if (r == ST_CGROUP_NO_PEER)
		return unavailable(reason_no_manager);
	return r;
}

/* Private benchmark routing never moves a template out of its existing
 * exclusive slice. The case driver supplies one flat, unguessable slice. */
static bool benchmark_slice_valid(const char *slice)
{
	if (strlen(slice) != 48 || memcmp(slice, "stingbench", 10) || strcmp(slice + 42, ".slice"))
		return false;
	for (size_t i = 10; i < 42; i++)
		if (!((slice[i] >= '0' && slice[i] <= '9') || (slice[i] >= 'a' && slice[i] <= 'f')))
			return false;
	return true;
}

static int benchmark_ancestry(int pid, const char *slice, bool scoped)
{
	char filename[64], want[96], data[PATH_MAX + 16];
	snprintf(filename, sizeof filename, "/proc/%d/cgroup", pid);
	int fd = open(filename, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return unavailable("cannot verify benchmark cgroup ancestry");
	ssize_t n;
	do {
		n = read(fd, data, sizeof data - 1);
	} while (n < 0 && errno == EINTR);
	close(fd);
	if (n <= 0 || n == (ssize_t)sizeof data - 1)
		return unavailable("cannot verify benchmark cgroup ancestry");
	data[n] = 0;
	if (scoped)
		snprintf(want, sizeof want, "/%s/sting-%d.scope", slice, pid);
	else
		snprintf(want, sizeof want, "/%s/", slice);
	char *line = data;
	while (line && *line) {
		char *end = strchr(line, '\n');
		if (end)
			*end = 0;
		if (!strncmp(line, "0::/", 4)) {
			char *hit = strstr(line + 3, want);
			if (hit && (!scoped || hit[strlen(want)] == 0 || hit[strlen(want)] == '/'))
				return 0;
		}
		line = end ? end + 1 : NULL;
	}
	return unavailable("benchmark scope is outside its dedicated accounting slice");
}

int st_cgroup_start_scope(int pid, uint64_t budget)
{
	const char *slice = getenv("STING_BENCH_SLICE");
	if (slice && *slice) {
		if (!benchmark_slice_valid(slice))
			return unavailable("invalid STING_BENCH_SLICE");
		if (benchmark_ancestry(pid, slice, false) < 0)
			return -1;
	}
	struct st_cgroup_scope_req q = {
		.cgroup_root = ST_CGROUP_ROOT,
		.runtime_dir = getenv("XDG_RUNTIME_DIR"),
		.bus_address = getenv("DBUS_SESSION_BUS_ADDRESS"),
		.euid = (int)geteuid(),
		.pid = pid,
		.budget = budget,
	};
	int r = st_cgroup_scope_start(&q);
	if (!r && slice && *slice)
		r = benchmark_ancestry(pid, slice, true);
	return r;
}

/* ======================================================================
 * The cgroup layout
 * ====================================================================== */

struct st_cgroup_tree {
	int fd;
	char *path;
};

struct st_cgroup_leaf {
	st_cgroup_tree *tree;
	int n;
	uint64_t size;
	int fd;     /* the leaf directory */
	int events; /* memory.events, read with pread */
	uint64_t base;
	char *path;
	char name[16];
	/* the OOM watch */
	st_loop *loop;
	void (*fn)(void *ud);
	void *ud;
};

static int remove_dir(int dirfd, const char *name)
{
	return unlinkat(dirfd, name, AT_REMOVEDIR);
}

static void after_mkdir(const char *path)
{
	(void)path;
}

const char *st_cgroup_proc_root = "/proc";
void (*st_cgroup_after_mkdir)(const char *path) = after_mkdir;
int (*st_cgroup_remove_dir)(int dirfd, const char *name) = remove_dir;

/* Errors of the layout carry either an errno or one of these texts. */
struct err {
	int no;
	const char *text;
};

static const char *err_str(struct err e, char buf[128])
{
	return e.text ? e.text : errtext(e.no, buf);
}

static struct err errno_err(void)
{
	return (struct err){errno, NULL};
}

/* "cgroup <D>/<name>: <error>" */
static void leaf_err(const st_cgroup_tree *t, const char *name, struct err e)
{
	char b[128];
	st_seterr("cgroup %s/%s: %s", t->path, name, err_str(e, b));
}

static int tree_mkdir(st_cgroup_tree *t, const char *name)
{
	if (mkdirat(t->fd, name, 0755) < 0)
		return -1;
	st_buf p = {0};
	st_buf_printf(&p, "%s/%s", t->path, name);
	st_cgroup_after_mkdir(p.p);
	st_buf_free(&p);
	return 0;
}

/* The first 4096 bytes of name below D, in one read. */
static ssize_t tree_read(st_cgroup_tree *t, const char *name, char *buf, size_t cap)
{
	int fd = openat(t->fd, name, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	ssize_t n = read(fd, buf, cap);
	int e = errno;
	close(fd);
	errno = e;
	return n;
}

/* Writes s to the existing file name below dirfd in one write. */
static int write_at(int dirfd, const char *name, const char *s)
{
	int fd = openat(dirfd, name, O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	ssize_t w = write(fd, s, strlen(s));
	int e = errno;
	int c = close(fd);
	if (w < 0) {
		errno = e;
		return -1;
	}
	return c;
}

/* Finds "key value" in a flat-keyed cgroup file; the value must be a
 * plain decimal. */
static bool keyed(const char *b, size_t n, const char *key, uint64_t *v)
{
	size_t kn = strlen(key);
	const char *p = b, *end = b + n;
	for (;;) {
		const char *nl = memchr(p, '\n', (size_t)(end - p));
		const char *le = nl ? nl : end;
		if ((size_t)(le - p) > kn && !memcmp(p, key, kn) && p[kn] == ' ') {
			const char *q = p + kn + 1;
			if (q == le)
				return false;
			uint64_t x = 0;
			for (; q < le; q++) {
				if (*q < '0' || *q > '9' || x > (UINT64_MAX - (uint64_t)(*q - '0')) / 10)
					return false;
				x = x * 10 + (uint64_t)(*q - '0');
			}
			*v = x;
			return true;
		}
		if (!nl)
			return false;
		p = nl + 1;
	}
}

st_cgroup_tree *st_cgroup_open_dir(const char *path)
{
	char b[128];
	int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0) {
		st_seterr("%s: %s", path, errtext(errno, b));
		return NULL;
	}
	st_cgroup_tree *t = st_xmalloc(sizeof *t);
	t->fd = fd;
	t->path = st_xstrndup(path, strlen(path));
	char ctl[4097];
	ssize_t n = tree_read(t, "cgroup.controllers", ctl, sizeof ctl - 1);
	if (n < 0) {
		st_seterr("%s/cgroup.controllers: %s", path, errtext(errno, b));
		st_cgroup_close(t);
		return NULL;
	}
	ctl[n] = 0;
	for (char *save, *w = strtok_r(ctl, " \t\n\v\f\r", &save); w; w = strtok_r(NULL, " \t\n\v\f\r", &save))
		if (!strcmp(w, "memory"))
			return t;
	st_cgroup_close(t);
	unavailable(reason_no_memory);
	return NULL;
}

/* D = root + the 0:: line of <proc root>/<pid>/cgroup. */
st_cgroup_tree *st_cgroup_open_at(const char *root, int pid)
{
	char name[PATH_MAX], b[128];
	snprintf(name, sizeof name, "%s/%d/cgroup", st_cgroup_proc_root, pid);
	int fd = open(name, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		st_seterr("%s: %s", name, errtext(errno, b));
		return NULL;
	}
	st_buf data = {0};
	st_buf_put(&data, "", 0);
	for (;;) {
		st_buf_grow(&data, 4096);
		ssize_t r = read(fd, data.p + data.n, data.cap - data.n - 1);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0) {
			int e = errno;
			close(fd);
			st_buf_free(&data);
			st_seterr("%s: %s", name, errtext(e, b));
			return NULL;
		}
		if (r == 0)
			break;
		data.n += (size_t)r;
	}
	close(fd);
	data.p[data.n] = 0;
	const char *rel = NULL, *p = data.p, *end = data.p + data.n;
	size_t rel_n = 0;
	for (;;) {
		const char *nl = memchr(p, '\n', (size_t)(end - p));
		const char *le = nl ? nl : end;
		if (le - p >= 3 && !memcmp(p, "0::", 3)) {
			rel = p + 3;
			rel_n = (size_t)(le - rel);
			break;
		}
		if (!nl)
			break;
		p = nl + 1;
	}
	if (!rel) {
		st_buf_free(&data);
		unavailable(reason_no_v2);
		return NULL;
	}
	st_buf path = {0};
	st_buf_puts(&path, root);
	st_buf_put(&path, rel, rel_n);
	st_buf_free(&data);
	if (path.n && path.p[path.n - 1] == '/')
		path.p[--path.n] = 0;
	st_cgroup_tree *t = st_cgroup_open_dir(path.p);
	st_buf_free(&path);
	return t;
}

st_cgroup_tree *st_cgroup_open(int pid)
{
	return st_cgroup_open_at(ST_CGROUP_ROOT, pid);
}

const char *st_cgroup_tree_path(const st_cgroup_tree *t)
{
	return t->path;
}

int st_cgroup_tree_fd(const st_cgroup_tree *t)
{
	return t->fd;
}

void st_cgroup_close(st_cgroup_tree *t)
{
	if (!t)
		return;
	close(t->fd);
	free(t->path);
	free(t);
}

int st_cgroup_enter_template(st_cgroup_tree *t)
{
	char b[128];
	if (tree_mkdir(t, "template") < 0) {
		st_seterr("%s/template: %s", t->path, errtext(errno, b));
		return -1;
	}
	static const char *const w[][2] = {
		{"template/cgroup.procs", "0"},
		{"cgroup.subtree_control", "+memory +pids"},
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(w); i++)
		if (write_at(t->fd, w[i][0], w[i][1]) < 0) {
			st_seterr("%s/%s: %s", t->path, w[i][0], errtext(errno, b));
			return -1;
		}
	return 0;
}

/* Go's strconv.Quote for the error of strconv.ParseUint. */
static void go_quote(st_buf *out, const char *s, size_t n)
{
	static const char hex[] = "0123456789abcdef";
	st_buf_putc(out, '"');
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)s[i];
		const char *esc = NULL;
		switch (c) {
		case '"':
			esc = "\\\"";
			break;
		case '\\':
			esc = "\\\\";
			break;
		case '\a':
			esc = "\\a";
			break;
		case '\b':
			esc = "\\b";
			break;
		case '\f':
			esc = "\\f";
			break;
		case '\n':
			esc = "\\n";
			break;
		case '\r':
			esc = "\\r";
			break;
		case '\t':
			esc = "\\t";
			break;
		case '\v':
			esc = "\\v";
			break;
		}
		if (esc) {
			st_buf_puts(out, esc);
		} else if (c < 0x20 || c == 0x7f) {
			st_buf_puts(out, "\\x");
			st_buf_putc(out, hex[c >> 4]);
			st_buf_putc(out, hex[c & 15]);
		} else {
			st_buf_putc(out, (char)c);
		}
	}
	st_buf_putc(out, '"');
}

int st_cgroup_memory_current(st_cgroup_tree *t, uint64_t *out)
{
	char buf[4096];
	ssize_t n = tree_read(t, "memory.current", buf, sizeof buf);
	if (n < 0) {
		leaf_err(t, "memory.current", errno_err());
		return -1;
	}
	const char *s = buf, *e = buf + n;
	while (s < e && memchr(" \t\n\v\f\r", *s, 6))
		s++;
	while (e > s && memchr(" \t\n\v\f\r", e[-1], 6))
		e--;
	const char *why = s == e ? "invalid syntax" : NULL;
	uint64_t x = 0;
	for (const char *q = s; q < e && !why; q++) {
		if (*q < '0' || *q > '9')
			why = "invalid syntax";
		else if (x > (UINT64_MAX - (uint64_t)(*q - '0')) / 10)
			why = "value out of range";
		else
			x = x * 10 + (uint64_t)(*q - '0');
	}
	if (why) {
		st_buf m = {0};
		st_buf_puts(&m, "strconv.ParseUint: parsing ");
		go_quote(&m, s, (size_t)(e - s));
		st_seterr("%s: %s", m.p, why);
		st_buf_free(&m);
		return -1;
	}
	*out = x;
	return 0;
}

static void leaf_close_fds(st_cgroup_leaf *l)
{
	if (l->events >= 0) {
		close(l->events);
		l->events = -1;
	}
	if (l->fd >= 0) {
		close(l->fd);
		l->fd = -1;
	}
}

static void leaf_free(st_cgroup_leaf *l)
{
	leaf_close_fds(l);
	free(l->path);
	free(l);
}

static int oom_group_kills(st_cgroup_leaf *l, uint64_t *v, struct err *e)
{
	char buf[512];
	ssize_t n = pread(l->events, buf, sizeof buf, 0);
	if (n < 0) {
		*e = errno_err();
		return -1;
	}
	if (!keyed(buf, (size_t)n, "oom_group_kill", v)) {
		*e = (struct err){0, "no oom_group_kill line"};
		return -1;
	}
	return 0;
}

st_cgroup_leaf *st_cgroup_leaf_new(st_cgroup_tree *t, int n, uint64_t size)
{
	st_cgroup_leaf *l = st_xcalloc(1, sizeof *l);
	l->tree = t;
	l->n = n;
	l->size = size;
	l->fd = l->events = -1;
	snprintf(l->name, sizeof l->name, "a%d", n);
	st_buf p = {0};
	st_buf_printf(&p, "%s/%s", t->path, l->name);
	l->path = p.p;
	if (tree_mkdir(t, l->name) < 0) {
		leaf_err(t, l->name, errno_err());
		leaf_free(l);
		return NULL;
	}
	char sz[24], pids[16], file[48];
	snprintf(sz, sizeof sz, "%llu", (unsigned long long)size);
	snprintf(pids, sizeof pids, "%d", ST_CGROUP_PIDS_MAX);
	const char *const w[][2] = {
		{"memory.max", sz},
		{"memory.swap.max", "0"},
		{"memory.oom.group", "1"},
		{"pids.max", pids},
	};
	struct err e = {0, NULL};
	const char *what = l->name;
	for (size_t i = 0; i < ST_ARRAY_LEN(w); i++) {
		snprintf(file, sizeof file, "%s/%s", l->name, w[i][0]);
		if (write_at(t->fd, file, w[i][1]) < 0) {
			e = errno_err();
			what = file;
			goto abandon;
		}
	}
	l->fd = openat(t->fd, l->name, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (l->fd < 0) {
		e = errno_err();
		goto abandon;
	}
	snprintf(file, sizeof file, "%s/memory.events", l->name);
	l->events = openat(l->fd, "memory.events", O_RDONLY | O_CLOEXEC);
	if (l->events < 0) {
		e = errno_err();
		what = file;
		goto abandon;
	}
	if (oom_group_kills(l, &l->base, &e) < 0) {
		what = file;
		goto abandon;
	}
	return l;
abandon:
	leaf_close_fds(l);
	st_cgroup_remove_dir(t->fd, l->name);
	leaf_err(t, what, e);
	leaf_free(l);
	return NULL;
}

int st_cgroup_leaf_fd(const st_cgroup_leaf *l)
{
	return l->fd;
}

int st_cgroup_leaf_n(const st_cgroup_leaf *l)
{
	return l->n;
}

uint64_t st_cgroup_leaf_size(const st_cgroup_leaf *l)
{
	return l->size;
}

const char *st_cgroup_leaf_path(const st_cgroup_leaf *l)
{
	return l->path;
}

int st_cgroup_leaf_events_fd(const st_cgroup_leaf *l)
{
	return l->events;
}

int st_cgroup_leaf_oom_killed(st_cgroup_leaf *l, bool *killed)
{
	uint64_t v;
	struct err e;
	if (oom_group_kills(l, &v, &e) < 0) {
		char file[48];
		snprintf(file, sizeof file, "%s/memory.events", l->name);
		leaf_err(l->tree, file, e);
		return -1;
	}
	*killed = v > l->base;
	return 0;
}

static void unwatch(st_cgroup_leaf *l)
{
	if (l->loop) {
		st_loop_del_fd(l->loop, l->events);
		l->loop = NULL;
	}
}

/* Re-reads memory.events (which re-arms the kernel's notification) and
 * fires the callback after an OOM group kill. */
static void check(st_cgroup_leaf *l)
{
	bool killed;
	if (st_cgroup_leaf_oom_killed(l, &killed) < 0 || !killed)
		return;
	unwatch(l);
	l->fn(l->ud);
}

static void on_events(st_loop *loop, int fd, uint32_t events, void *ud)
{
	(void)loop;
	(void)fd;
	(void)events;
	check(ud);
}

int st_cgroup_leaf_watch_oom(st_cgroup_leaf *l, st_loop *loop, void (*fn)(void *ud), void *ud)
{
	unwatch(l);
	l->fn = fn;
	l->ud = ud;
	if (st_loop_add_fd(loop, l->events, EPOLLPRI, on_events, l) < 0) {
		char file[48];
		snprintf(file, sizeof file, "%s/memory.events", l->name);
		/* st_loop_add_fd left errno from epoll_ctl */
		leaf_err(l->tree, file, errno_err());
		return -1;
	}
	l->loop = loop;
	/* an OOM kill before the registration */
	check(l);
	return 0;
}

/* Blocks until cgroup.events below dirfd says "populated 0"; the kernel
 * signals changes with EPOLLPRI. */
static int wait_empty(int dirfd, struct err *e)
{
	int fd = openat(dirfd, "cgroup.events", O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		*e = errno_err();
		return -1;
	}
	int ep = -1, ret = -1;
	char buf[256];
	for (;;) {
		ssize_t n = pread(fd, buf, sizeof buf, 0);
		if (n < 0) {
			*e = errno_err();
			break;
		}
		uint64_t v;
		if (!keyed(buf, (size_t)n, "populated", &v)) {
			*e = (struct err){0, "no populated line"};
			break;
		}
		if (v == 0) {
			ret = 0;
			break;
		}
		if (ep < 0) {
			ep = epoll_create1(EPOLL_CLOEXEC);
			struct epoll_event ev = {.events = EPOLLPRI};
			if (ep < 0 || epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev) < 0) {
				*e = errno_err();
				break;
			}
		}
		struct epoll_event ev;
		if (epoll_wait(ep, &ev, 1, -1) < 0 && errno != EINTR) {
			*e = errno_err();
			break;
		}
	}
	if (ep >= 0)
		close(ep);
	close(fd);
	return ret;
}

int st_cgroup_leaf_destroy(st_cgroup_leaf *l)
{
	unwatch(l);
	st_cgroup_tree *t = l->tree;
	char file[48];
	struct err e;
	int ret = 0;
	if (write_at(l->fd, "cgroup.kill", "1") < 0) {
		snprintf(file, sizeof file, "%s/cgroup.kill", l->name);
		leaf_err(t, file, errno_err());
		ret = -1;
	} else if (wait_empty(l->fd, &e) < 0) {
		snprintf(file, sizeof file, "%s/cgroup.events", l->name);
		leaf_err(t, file, e);
		ret = -1;
	} else {
		leaf_close_fds(l);
		if (st_cgroup_remove_dir(t->fd, l->name) < 0) {
			leaf_err(t, l->name, errno_err());
			ret = -1;
		}
	}
	leaf_free(l);
	return ret;
}
