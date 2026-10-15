/* test_cgroup.c - per-sandbox memory limits (spec/env.md section 8.5):
 * the D-Bus byte streams against spec/vectors/env/dbus, the exchange with
 * a fake manager (replies and JobRemoved in either byte order, skipped
 * messages and fields, refusals, truncated input, rejected
 * authentication), the socket fallback and its reasons, bus addresses,
 * and the cgroup layout on a fake delegated scope.
 *
 * With STING_CGROUP_LIVE=1 it also runs the live checks against the real
 * systemd user manager: scope creation over the private socket, the
 * scope's memory.max and memory.swap.max, leaf setup/teardown timings, an
 * over-limit tmpfs write in a leaf killed and reported, cgroup.kill
 * teardown of a running sandbox, and the user-bus fallback and warning.
 */
#include "sting/cgroup.h"

#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <linux/sched.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "sting/base.h"
#include "sting/loop.h"

static int failures;
#define CHECK(c)                                                                          \
	do {                                                                              \
		if (!(c)) {                                                               \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                                       \
		}                                                                         \
	} while (0)
#define CHECK_STR(got, want)                                                                       \
	do {                                                                                       \
		const char *g_ = (got), *w_ = (want);                                              \
		if (strcmp(g_, w_)) {                                                              \
			fprintf(stderr, "%s:%d: got\n  %s\nwant\n  %s\n", __FILE__, __LINE__, g_, w_); \
			failures++;                                                                \
		}                                                                                  \
	} while (0)

#define GIB8 ((uint64_t)8 << 30)
#define JOB "/org/freedesktop/systemd1/job/31"

static char tmp[256];

static void write_file(const char *path, const char *s)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0) {
		perror(path);
		exit(1);
	}
	if (write(fd, s, strlen(s)) != (ssize_t)strlen(s))
		exit(1);
	close(fd);
}

static void read_file(const char *path, st_buf *out)
{
	st_buf_reset(out);
	st_buf_put(out, "", 0);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		st_buf_printf(out, "<%s>", strerror(errno));
		return;
	}
	char b[4096];
	ssize_t n;
	while ((n = read(fd, b, sizeof b)) > 0)
		st_buf_put(out, b, (size_t)n);
	close(fd);
}

static void trim(st_buf *b)
{
	while (b->n && (b->p[b->n - 1] == '\n' || b->p[b->n - 1] == ' '))
		b->p[--b->n] = 0;
}

static void mkdirs(const char *path)
{
	char p[1024];
	snprintf(p, sizeof p, "%s", path);
	for (char *s = p + 1; *s; s++)
		if (*s == '/') {
			*s = 0;
			mkdir(p, 0755);
			*s = '/';
		}
	mkdir(p, 0755);
}

static int rm_entry(const char *path, const struct stat *st, int flag, struct FTW *f)
{
	(void)st;
	(void)f;
	return flag == FTW_DP ? rmdir(path) : unlink(path);
}

static void rm_rf(const char *path)
{
	nftw(path, rm_entry, 16, FTW_DEPTH | FTW_PHYS);
}

static void vector(const char *name, st_buf *out)
{
	char path[256];
	st_buf text = {0};
	snprintf(path, sizeof path, "../../spec/vectors/env/dbus/%s", name);
	read_file(path, &text);
	st_buf_reset(out);
	st_buf_put(out, "", 0);
	for (size_t i = 0; i + 1 < text.n;) {
		if (text.p[i] == '\n') {
			i++;
			continue;
		}
		unsigned v;
		if (sscanf(text.p + i, "%2x", &v) != 1) {
			fprintf(stderr, "bad hex in %s\n", path);
			exit(1);
		}
		st_buf_putc(out, (char)v);
		i += 2;
	}
	st_buf_free(&text);
}

static void test_vectors(void)
{
	st_buf got = {0}, want = {0}, auth = {0};
	st_cgroup_private_stream(&got, 1000, 4242, GIB8);
	vector("private.hex", &want);
	CHECK(got.n == want.n && !memcmp(got.p, want.p, got.n));
	st_cgroup_auth_bytes(&auth, 1000);
	CHECK(got.n - auth.n == 360); /* StartTransientUnit */
	st_buf_reset(&got);
	st_cgroup_auth_bytes(&got, 1000);
	st_cgroup_bus_calls(&got, 4242, GIB8);
	vector("bus.hex", &want);
	CHECK(got.n == want.n && !memcmp(got.p, want.p, got.n));
	st_buf_free(&got);
	st_buf_free(&want);
	st_buf_free(&auth);
}

static bool buffer_contains(const st_buf *b, const char *text)
{
	size_t n = strlen(text);
	for (size_t i = 0; i + n <= b->n; i++)
		if (!memcmp(b->p + i, text, n))
			return true;
	return false;
}

static void test_benchmark_slice(void)
{
	static const char slice[] = "stingbench0123456789abcdef0123456789abcdef.slice";
	static const char *const invalid[] = {
		"app.slice", "../escape.slice",
		"stingbench0123456789abcdef0123456789abcdef-extra.slice",
		"stingbench0123456789ABCDEF0123456789abcdef.slice",
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(invalid); i++) {
		CHECK(setenv("STING_BENCH_SLICE", invalid[i], 1) == 0);
		CHECK(st_cgroup_start_scope((int)getpid(), GIB8) < 0);
		CHECK_STR(st_errmsg(), "invalid STING_BENCH_SLICE");
	}
	CHECK(setenv("STING_BENCH_SLICE", slice, 1) == 0);
	st_buf bytes = {0};
	st_cgroup_private_stream(&bytes, 1000, 4242, GIB8);
	CHECK(buffer_contains(&bytes, "Slice"));
	CHECK(buffer_contains(&bytes, slice));
	st_buf_reset(&bytes);
	st_cgroup_bus_calls(&bytes, 4242, GIB8);
	CHECK(buffer_contains(&bytes, "Slice"));
	CHECK(buffer_contains(&bytes, slice));
	CHECK(st_cgroup_start_scope((int)getpid(), GIB8) < 0);
	CHECK_STR(st_errmsg(), "benchmark scope is outside its dedicated accounting slice");
	st_buf_free(&bytes);
	unsetenv("STING_BENCH_SLICE");
}

/* ---- server messages in either byte order ---- */

enum { T_RETURN = 2, T_ERROR = 3, T_SIGNAL = 4 };

struct tb {
	st_buf b;
	bool big;
};

static void t_pad(struct tb *e, size_t n)
{
	while (e->b.n % n)
		st_buf_putc(&e->b, 0);
}

static void t_put32(bool big, uint8_t *p, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		p[big ? 3 - i : i] = (uint8_t)(v >> (8 * i));
}

static void t_u32(struct tb *e, uint32_t v)
{
	uint8_t p[4];
	t_pad(e, 4);
	t_put32(e->big, p, v);
	st_buf_put(&e->b, p, 4);
}

static void t_str(struct tb *e, const char *s)
{
	t_u32(e, (uint32_t)strlen(s));
	st_buf_put(&e->b, s, strlen(s) + 1);
}

static void t_sig(struct tb *e, const char *s)
{
	st_buf_putc(&e->b, (char)strlen(s));
	st_buf_put(&e->b, s, strlen(s) + 1);
}

struct tfield {
	uint8_t code;
	const char *sig;
	const char *str;
	uint32_t u;
};

static void server_msg(st_buf *out, bool big, uint8_t typ, uint32_t serial, const struct tfield *f, size_t nf,
		       const struct tb *body)
{
	struct tb e = {.big = big};
	uint8_t fixed[16] = {big ? 'B' : 'l', typ, 0, 1};
	t_put32(big, fixed + 4, body ? (uint32_t)body->b.n : 0);
	t_put32(big, fixed + 8, serial);
	st_buf_put(&e.b, fixed, sizeof fixed);
	size_t start = e.b.n;
	for (size_t i = 0; i < nf; i++) {
		t_pad(&e, 8);
		st_buf_putc(&e.b, (char)f[i].code);
		t_sig(&e, f[i].sig);
		if (!strcmp(f[i].sig, "u")) {
			t_u32(&e, f[i].u);
		} else if (!strcmp(f[i].sig, "g")) {
			t_sig(&e, f[i].str);
		} else if (!strcmp(f[i].sig, "as")) {
			/* an unknown field type to skip */
			t_u32(&e, 0);
			size_t at = e.b.n - 4, s0 = e.b.n;
			t_str(&e, "x");
			t_str(&e, "yz");
			t_put32(big, (uint8_t *)e.b.p + at, (uint32_t)(e.b.n - s0));
		} else {
			t_str(&e, f[i].str);
		}
	}
	t_put32(big, (uint8_t *)e.b.p + 12, (uint32_t)(e.b.n - start));
	t_pad(&e, 8);
	if (body)
		st_buf_put(&e.b, body->b.p, body->b.n);
	st_buf_put(out, e.b.p, e.b.n);
	st_buf_free(&e.b);
}

static void reply(st_buf *out, bool big, uint32_t serial, uint32_t to, const char *job)
{
	struct tb body = {.big = big};
	t_str(&body, job);
	struct tfield f[] = {{5, "u", NULL, to}, {7, "s", "org.freedesktop.systemd1", 0}, {8, "g", "o", 0}};
	server_msg(out, big, T_RETURN, serial, f, 3, &body);
	st_buf_free(&body.b);
}

static void err_reply(st_buf *out, uint32_t serial, uint32_t to, const char *name, const char *text)
{
	struct tb body = {0};
	t_str(&body, text);
	struct tfield f[] = {{4, "s", name, 0}, {5, "u", NULL, to}, {8, "g", "s", 0}};
	server_msg(out, false, T_ERROR, serial, f, 3, &body);
	st_buf_free(&body.b);
}

static void job_removed(st_buf *out, bool big, uint32_t serial, const char *job, const char *unit, const char *result)
{
	struct tb body = {.big = big};
	t_u32(&body, 7);
	t_str(&body, job);
	t_str(&body, unit);
	t_str(&body, result);
	struct tfield f[] = {
		{1, "o", "/org/freedesktop/systemd1", 0},
		{2, "s", "org.freedesktop.systemd1.Manager", 0},
		{3, "s", "JobRemoved", 0},
		{42, "as", NULL, 0},
		{8, "g", "uoss", 0},
	};
	server_msg(out, big, T_SIGNAL, serial, f, 5, &body);
	st_buf_free(&body.b);
}

static void job_new(st_buf *out, uint32_t serial, const char *job)
{
	struct tb body = {0};
	t_u32(&body, 7);
	t_str(&body, job);
	t_str(&body, "sting-4242.scope");
	struct tfield f[] = {
		{1, "o", "/org/freedesktop/systemd1", 0},
		{2, "s", "org.freedesktop.systemd1.Manager", 0},
		{3, "s", "JobNew", 0},
		{8, "g", "uos", 0},
	};
	server_msg(out, false, T_SIGNAL, serial, f, 4, &body);
	st_buf_free(&body.b);
}

static void hello_reply(st_buf *out)
{
	reply(out, false, 1, 1, ":1.42");
}

static void name_acquired(st_buf *out)
{
	struct tb body = {0};
	t_str(&body, ":1.42");
	struct tfield f[] = {{3, "s", "NameAcquired", 0}, {8, "g", "s", 0}};
	server_msg(out, false, T_SIGNAL, 2, f, 2, &body);
	st_buf_free(&body.b);
}

static void add_match_reply(st_buf *out)
{
	struct tfield f[] = {{5, "u", NULL, 2}};
	server_msg(out, false, T_RETURN, 3, f, 1, NULL);
}

/* ---- a fake manager on one connection ---- */

struct server {
	int fd;
	bool bus;
	st_buf respond;
	bool ok;
};

static bool read_full(int fd, void *dst, size_t n)
{
	uint8_t *p = dst;
	while (n) {
		ssize_t r = read(fd, p, n);
		if (r <= 0)
			return false;
		p += r;
		n -= (size_t)r;
	}
	return true;
}

/* Checks the client's authentication and calls, then writes respond. */
static void *serve(void *arg)
{
	struct server *s = arg;
	st_buf auth = {0}, want = {0};
	st_cgroup_auth_bytes(&auth, 1000);
	uint8_t *got = malloc(auth.n);
	if (!read_full(s->fd, got, auth.n) || memcmp(got, auth.p, auth.n))
		goto out;
	static const char ok[] = "OK 0123456789abcdef0123456789abcdef\r\n";
	if (write(s->fd, ok, sizeof ok - 1) < 0)
		goto out;
	if (s->bus) {
		st_cgroup_bus_calls(&want, 4242, GIB8);
	} else {
		st_cgroup_private_stream(&want, 1000, 4242, GIB8);
		memmove(want.p, want.p + auth.n, want.n - auth.n);
		want.n -= auth.n;
	}
	free(got);
	got = malloc(want.n);
	if (!read_full(s->fd, got, want.n) || memcmp(got, want.p, want.n))
		goto out;
	s->ok = true;
	if (s->respond.n && write(s->fd, s->respond.p, s->respond.n) < 0)
		s->ok = false;
out:
	free(got);
	st_buf_free(&auth);
	st_buf_free(&want);
	close(s->fd);
	return NULL;
}

/* Runs st_cgroup_converse against a fake manager answering respond. */
static int converse_with(bool bus, st_buf *respond)
{
	int sv[2];
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0)
		exit(1);
	struct server s = {.fd = sv[1], .bus = bus, .respond = *respond};
	pthread_t th;
	pthread_create(&th, NULL, serve, &s);
	int r = st_cgroup_converse(sv[0], bus, 1000, 4242, GIB8);
	close(sv[0]);
	pthread_join(th, NULL);
	CHECK(s.ok);
	st_buf_reset(respond);
	return r;
}

static void *reject(void *arg)
{
	int fd = *(int *)arg;
	char c;
	if (read(fd, &c, 1) == 1) {
		static const char r[] = "REJECTED EXTERNAL\r\n";
		if (write(fd, r, sizeof r - 1) < 0)
			perror("write");
	}
	close(fd);
	return NULL;
}

static void test_converse(void)
{
	st_buf m = {0};
	/* private socket; a JobNew to skip; the signal big-endian */
	job_new(&m, 1, JOB);
	reply(&m, false, 2, 1, JOB);
	job_removed(&m, true, 3, JOB, "sting-4242.scope", "done");
	CHECK(converse_with(false, &m) == 0);

	/* JobRemoved before the reply, and another job's skipped */
	job_removed(&m, false, 1, "/x/9", "other.scope", "failed");
	job_removed(&m, false, 2, JOB, "sting-4242.scope", "done");
	reply(&m, false, 3, 1, JOB);
	CHECK(converse_with(false, &m) == 0);

	/* the reply big-endian */
	reply(&m, true, 2, 1, JOB);
	job_removed(&m, false, 3, JOB, "sting-4242.scope", "done");
	CHECK(converse_with(false, &m) == 0);

	reply(&m, false, 2, 1, JOB);
	job_removed(&m, false, 3, JOB, "sting-4242.scope", "failed");
	CHECK(converse_with(false, &m) == -1);
	CHECK_STR(st_errmsg(), "the scope job ended with \"failed\"");

	err_reply(&m, 2, 1, "org.freedesktop.systemd1.UnitExists", "Unit sting-4242.scope already exists.");
	CHECK(converse_with(false, &m) == -1);
	CHECK_STR(st_errmsg(),
		  "systemd refused the scope: org.freedesktop.systemd1.UnitExists: Unit sting-4242.scope already exists.");

	reply(&m, false, 2, 1, JOB); /* then EOF */
	CHECK(converse_with(false, &m) == -1);
	CHECK_STR(st_errmsg(), "no systemd user manager");

	/* truncated message */
	reply(&m, false, 2, 1, JOB);
	m.n--;
	CHECK(converse_with(false, &m) == -1);
	CHECK_STR(st_errmsg(), "no systemd user manager");

	/* bad byte order */
	reply(&m, false, 2, 1, JOB);
	m.p[0] = 'x';
	CHECK(converse_with(false, &m) == -1);
	CHECK_STR(st_errmsg(), "no systemd user manager");

	/* the user bus: Hello, NameAcquired, AddMatch replies first */
	hello_reply(&m);
	name_acquired(&m);
	add_match_reply(&m);
	reply(&m, false, 4, 3, JOB);
	job_removed(&m, false, 5, JOB, "sting-4242.scope", "done");
	CHECK(converse_with(true, &m) == 0);

	static const char *const names[] = {"org.freedesktop.DBus.Error.ServiceUnknown",
					    "org.freedesktop.DBus.Error.NameHasNoOwner"};
	for (size_t i = 0; i < ST_ARRAY_LEN(names); i++) {
		hello_reply(&m);
		add_match_reply(&m);
		err_reply(&m, 4, 3, names[i], "The name is not activatable");
		CHECK(converse_with(true, &m) == -1);
		CHECK_STR(st_errmsg(), "the user bus has no systemd user manager");
	}

	/* an error reply to Hello */
	err_reply(&m, 1, 1, "org.freedesktop.DBus.Error.AccessDenied", "no");
	CHECK(converse_with(true, &m) == -1);
	CHECK_STR(st_errmsg(), "no systemd user manager");

	/* authentication refused: the next socket is tried */
	int sv[2];
	socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv);
	pthread_t th;
	pthread_create(&th, NULL, reject, &sv[1]);
	CHECK(st_cgroup_converse(sv[0], false, 1000, 4242, GIB8) == ST_CGROUP_NO_PEER);
	close(sv[0]);
	pthread_join(th, NULL);
	st_buf_free(&m);
}

static bool have_cgroup2(void)
{
	struct statfs st;
	return statfs(ST_CGROUP_ROOT, &st) == 0 && st.f_type == 0x63677270;
}

struct listener {
	int fd;
	st_buf respond;
};

static void *accept_one(void *arg)
{
	struct listener *l = arg;
	int c = accept4(l->fd, NULL, NULL, SOCK_CLOEXEC);
	if (c < 0)
		return NULL;
	struct server s = {.fd = c, .bus = true, .respond = l->respond};
	serve(&s);
	CHECK(s.ok);
	return NULL;
}

static void test_start_fallback(void)
{
	if (!have_cgroup2()) {
		fprintf(stderr, "skipping the fallback test: no cgroup2 at %s\n", ST_CGROUP_ROOT);
		return;
	}
	char missing[300], sock[300], addr[700];
	snprintf(missing, sizeof missing, "%s/missing", tmp);
	struct st_cgroup_scope_req q = {
		.cgroup_root = ST_CGROUP_ROOT,
		.runtime_dir = tmp,
		.private_path = missing,
		.euid = 1000,
		.pid = 4242,
		.budget = GIB8,
	};
	CHECK(st_cgroup_scope_start(&q) == -1);
	CHECK_STR(st_errmsg(), "no systemd user manager");
	st_buf w = {0};
	st_cgroup_warning(&w, st_errmsg());
	CHECK_STR(w.p,
		  "sting: warning: per-sandbox memory limits are unavailable: no systemd user manager; sandboxes are capped only by their tmpfs size and their pages can be swapped to disk");
	st_buf_free(&w);

	/* the public entry point reads the environment (temporary here) */
	unsetenv("DBUS_SESSION_BUS_ADDRESS");
	CHECK(st_cgroup_start_scope(4242, GIB8) == -1);
	CHECK_STR(st_errmsg(), "no systemd user manager");

	snprintf(sock, sizeof sock, "%s/b%%us", tmp);
	struct listener l = {.fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)};
	struct sockaddr_un a = {.sun_family = AF_UNIX};
	CHECK(strlen(sock) < sizeof a.sun_path);
	memcpy(a.sun_path, sock, strlen(sock) + 1);
	CHECK(bind(l.fd, (struct sockaddr *)&a, sizeof a) == 0 && listen(l.fd, 1) == 0);
	reply(&l.respond, false, 1, 1, ":1.1");
	reply(&l.respond, false, 2, 2, "");
	reply(&l.respond, false, 3, 3, "/org/freedesktop/systemd1/job/1");
	job_removed(&l.respond, false, 4, "/org/freedesktop/systemd1/job/1", "sting-4242.scope", "done");
	pthread_t th;
	pthread_create(&th, NULL, accept_one, &l);
	snprintf(addr, sizeof addr, "unix:abstract=/x;unix:guid=1,path=%s/b%%25us", tmp);
	q.bus_address = addr;
	int r = st_cgroup_scope_start(&q);
	if (r)
		fprintf(stderr, "bus fallback: %s\n", st_errmsg());
	CHECK(r == 0);
	pthread_join(th, NULL);
	close(l.fd);
	unlink(sock);
	st_buf_free(&l.respond);

	q.runtime_dir = "";
	CHECK(st_cgroup_scope_start(&q) == -1);
	CHECK_STR(st_errmsg(), "$XDG_RUNTIME_DIR is not set");
	q.runtime_dir = NULL;
	CHECK(st_cgroup_scope_start(&q) == -1);
	CHECK_STR(st_errmsg(), "$XDG_RUNTIME_DIR is not set");
	q.cgroup_root = tmp;
	CHECK(st_cgroup_scope_start(&q) == -1);
	CHECK_STR(st_errmsg(), "cgroup v2 is not mounted at /sys/fs/cgroup");
}

static void test_bus_path(void)
{
	static const char *const cases[][2] = {
		{"", "/run/user/7/bus"},
		{"unix:path=/run/user/7/bus", "/run/user/7/bus"},
		{"tcp:host=x;unix:path=/tmp/a%2cb,guid=00", "/tmp/a,b"},
		{"unix:guid=1,path=/x%2", "/x%2"},
		{"unix:abstract=/a;unix:tmpdir=/t", "/run/user/7/bus"},
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(cases); i++) {
		struct st_cgroup_scope_req q = {.runtime_dir = "/run/user/7", .bus_address = cases[i][0]};
		st_buf b = {0};
		st_buf_put(&b, "", 0);
		st_cgroup_bus_path(&q, &b);
		CHECK_STR(b.p, cases[i][1]);
		st_buf_free(&b);
	}
	struct st_cgroup_scope_req q = {.runtime_dir = "/r"};
	st_buf b = {0};
	st_cgroup_bus_path(&q, &b);
	CHECK_STR(b.p, "/r/bus");
	st_buf_free(&b);
}

/* ---- the layout on a fake delegated scope ---- */

static char fake_scope[512];

static void fake_after_mkdir(const char *p)
{
	static const char *const files[] = {"cgroup.procs", "memory.max",  "memory.swap.max",
					    "memory.oom.group", "pids.max", "cgroup.kill"};
	char f[700];
	for (size_t i = 0; i < ST_ARRAY_LEN(files); i++) {
		snprintf(f, sizeof f, "%s/%s", p, files[i]);
		write_file(f, "");
	}
	snprintf(f, sizeof f, "%s/cgroup.events", p);
	write_file(f, "populated 0\nfrozen 0\n");
	snprintf(f, sizeof f, "%s/memory.events", p);
	write_file(f, "low 0\nhigh 0\nmax 0\noom 0\noom_kill 0\noom_group_kill 2\n");
}

static int fake_remove_dir(int dirfd, const char *name)
{
	(void)dirfd;
	char p[700];
	snprintf(p, sizeof p, "%s/%s", fake_scope, name);
	rm_rf(p);
	return 0;
}

/* dir/sys/user.slice/sting-1.scope with the given controllers, and
 * dir/proc/77/cgroup pointing at it. */
static void fake_cgroup(char *dir, size_t cap, const char *controllers)
{
	static int k;
	char p[700];
	snprintf(dir, cap, "%s/fake%d", tmp, ++k);
	snprintf(fake_scope, sizeof fake_scope, "%s/sys/user.slice/sting-1.scope", dir);
	mkdirs(fake_scope);
	snprintf(p, sizeof p, "%s/proc/77", dir);
	mkdirs(p);
	snprintf(p, sizeof p, "%s/proc/77/cgroup", dir);
	write_file(p, "0::/user.slice/sting-1.scope\n");
	snprintf(p, sizeof p, "%s/cgroup.controllers", fake_scope);
	st_buf c = {0};
	st_buf_printf(&c, "%s\n", controllers);
	write_file(p, c.p);
	st_buf_free(&c);
	snprintf(p, sizeof p, "%s/cgroup.subtree_control", fake_scope);
	write_file(p, "");
	snprintf(p, sizeof p, "%s/memory.current", fake_scope);
	write_file(p, "123456\n");
	static char proc[600];
	snprintf(proc, sizeof proc, "%s/proc", dir);
	st_cgroup_proc_root = proc;
	st_cgroup_after_mkdir = fake_after_mkdir;
	st_cgroup_remove_dir = fake_remove_dir;
}

static void check_file(const char *dir, const char *name, const char *want)
{
	char p[800];
	st_buf b = {0};
	snprintf(p, sizeof p, "%s/%s", dir, name);
	read_file(p, &b);
	if (strcmp(b.p, want)) {
		fprintf(stderr, "%s = \"%s\", want \"%s\"\n", p, b.p, want);
		failures++;
	}
	st_buf_free(&b);
}

static void test_layout(void)
{
	char dir[400], root[500], p[800];
	fake_cgroup(dir, sizeof dir, "cpu memory pids");
	snprintf(root, sizeof root, "%s/sys", dir);
	st_cgroup_tree *t = st_cgroup_open_at(root, 77);
	CHECK(t);
	if (!t) {
		fprintf(stderr, "open: %s\n", st_errmsg());
		return;
	}
	const char *d = fake_scope;
	CHECK_STR(st_cgroup_tree_path(t), d);
	CHECK(st_cgroup_enter_template(t) == 0);
	check_file(d, "template/cgroup.procs", "0");
	check_file(d, "cgroup.subtree_control", "+memory +pids");
	uint64_t cur = 0;
	CHECK(st_cgroup_memory_current(t, &cur) == 0 && cur == 123456);

	st_cgroup_leaf *l = st_cgroup_leaf_new(t, 3, 512u << 20);
	CHECK(l);
	if (!l) {
		fprintf(stderr, "leaf: %s\n", st_errmsg());
		st_cgroup_close(t);
		return;
	}
	snprintf(p, sizeof p, "%s/a3", d);
	check_file(p, "memory.max", "536870912");
	check_file(p, "memory.swap.max", "0");
	check_file(p, "memory.oom.group", "1");
	check_file(p, "pids.max", "4096");
	CHECK(st_cgroup_leaf_fd(l) >= 0 && st_cgroup_leaf_n(l) == 3 && st_cgroup_leaf_size(l) == 512u << 20);
	CHECK_STR(st_cgroup_leaf_path(l), p);
	struct stat st;
	CHECK(fstat(st_cgroup_leaf_fd(l), &st) == 0 && S_ISDIR(st.st_mode));
	bool killed = true;
	CHECK(st_cgroup_leaf_oom_killed(l, &killed) == 0 && !killed);
	char ev[900];
	snprintf(ev, sizeof ev, "%s/memory.events", p);
	write_file(ev, "low 0\nhigh 0\nmax 4\noom 1\noom_kill 1\noom_group_kill 3\n");
	CHECK(st_cgroup_leaf_oom_killed(l, &killed) == 0 && killed);
	write_file(ev, "low 0\n");
	CHECK(st_cgroup_leaf_oom_killed(l, &killed) == -1);
	st_buf want = {0};
	st_buf_printf(&want, "cgroup %s/a3/memory.events: no oom_group_kill line", d);
	CHECK_STR(st_errmsg(), want.p);
	st_buf_reset(&want);
	st_cgroup_oom_message(&want, st_cgroup_leaf_size(l));
	CHECK_STR(want.p, "sandbox out of memory (limit 512.0 MiB): every process was killed and its changes are lost");
	CHECK(st_cgroup_leaf_destroy(l) == 0);
	CHECK(stat(p, &st) < 0 && errno == ENOENT);

	l = st_cgroup_leaf_new(t, 3, 1u << 30);
	CHECK(l);
	CHECK(!st_cgroup_leaf_new(t, 3, 1u << 30));
	st_buf_reset(&want);
	st_buf_printf(&want, "cgroup %s/a3: file exists", d);
	CHECK_STR(st_errmsg(), want.p);
	/* a leaf still populated after the kill is waited for; here the
	 * events file lacks its line */
	snprintf(ev, sizeof ev, "%s/a3/cgroup.events", d);
	write_file(ev, "frozen 0\n");
	CHECK(st_cgroup_leaf_destroy(l) == -1);
	st_buf_reset(&want);
	st_buf_printf(&want, "cgroup %s/a3/cgroup.events: no populated line", d);
	CHECK_STR(st_errmsg(), want.p);
	st_buf_free(&want);
	st_cgroup_close(t);
}

static void no_files(const char *p)
{
	(void)p;
}

static void test_leaf_abandon(void)
{
	char dir[400], root[500], p[800];
	fake_cgroup(dir, sizeof dir, "memory pids");
	snprintf(root, sizeof root, "%s/sys", dir);
	st_cgroup_tree *t = st_cgroup_open_at(root, 77);
	CHECK(t);
	if (!t)
		return;
	st_cgroup_after_mkdir = no_files;
	CHECK(!st_cgroup_leaf_new(t, 5, 1 << 20));
	st_buf want = {0};
	st_buf_printf(&want, "cgroup %s/a5/memory.max: no such file or directory", fake_scope);
	CHECK_STR(st_errmsg(), want.p);
	snprintf(p, sizeof p, "%s/a5", fake_scope);
	struct stat st;
	CHECK(stat(p, &st) < 0);
	st_cgroup_after_mkdir = fake_after_mkdir;
	snprintf(p, sizeof p, "%s/memory.current", fake_scope);
	write_file(p, "12x\n");
	uint64_t cur;
	CHECK(st_cgroup_memory_current(t, &cur) == -1);
	CHECK_STR(st_errmsg(), "strconv.ParseUint: parsing \"12x\": invalid syntax");
	write_file(p, "99999999999999999999\n");
	CHECK(st_cgroup_memory_current(t, &cur) == -1);
	CHECK_STR(st_errmsg(), "strconv.ParseUint: parsing \"99999999999999999999\": value out of range");
	write_file(p, "\n");
	CHECK(st_cgroup_memory_current(t, &cur) == -1);
	CHECK_STR(st_errmsg(), "strconv.ParseUint: parsing \"\": invalid syntax");
	st_buf_free(&want);
	st_cgroup_close(t);
}

static void test_open_failures(void)
{
	char dir[400], root[500], p[800];
	fake_cgroup(dir, sizeof dir, "pids");
	snprintf(root, sizeof root, "%s/sys", dir);
	CHECK(!st_cgroup_open_at(root, 77));
	CHECK_STR(st_errmsg(), "the memory controller is not delegated");
	snprintf(p, sizeof p, "%s/proc/77/cgroup", dir);
	write_file(p, "1:name=systemd:/x\n");
	CHECK(!st_cgroup_open_at(root, 77));
	CHECK_STR(st_errmsg(), "cgroup v2 is not mounted at /sys/fs/cgroup");
	CHECK(!st_cgroup_open_at(root, 78));
	st_buf want = {0};
	st_buf_printf(&want, "%s/proc/78/cgroup: no such file or directory", dir);
	CHECK_STR(st_errmsg(), want.p);
	write_file(p, "0::/gone\n");
	CHECK(!st_cgroup_open_at(root, 77));
	st_buf_reset(&want);
	st_buf_printf(&want, "%s/sys/gone: no such file or directory", dir);
	CHECK_STR(st_errmsg(), want.p);
	st_buf_free(&want);
}

/* ======================================================================
 * Live checks (STING_CGROUP_LIVE=1) against the real user manager.
 * ====================================================================== */

static double ms_since(int64_t t0)
{
	return (double)(st_mono_ns() - t0) / 1e6;
}

static void say(int fd, const char *fmt, ...) ST_PRINTF(2, 3);
static void say(int fd, const char *fmt, ...)
{
	char b[512];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(b, sizeof b, fmt, ap);
	va_end(ap);
	if (send(fd, b, (size_t)n, MSG_NOSIGNAL) < 0)
		_exit(3);
}

static void write_proc(const char *path, const char *s)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0 || write(fd, s, strlen(s)) < 0)
		_exit(4);
	close(fd);
}

/* The template: in its own user namespace (uid 0), it enters D/template
 * when told "go", then starts each sandbox into the leaf whose fd it
 * receives (clone3 with CLONE_INTO_CGROUP) and reports how it ended. */
static void template_main(int ctl, uid_t uid, gid_t gid)
{
	char line[16];
	if (recv(ctl, line, sizeof line, 0) != 3 || memcmp(line, "go\n", 3))
		_exit(2);
	int64_t t0 = st_mono_ns();
	if (unshare(CLONE_NEWUSER) < 0) {
		say(ctl, "error unshare: %s\n", strerror(errno));
		_exit(1);
	}
	char m[64];
	write_proc("/proc/self/setgroups", "deny");
	snprintf(m, sizeof m, "0 %u 1", (unsigned)uid);
	write_proc("/proc/self/uid_map", m);
	snprintf(m, sizeof m, "0 %u 1", (unsigned)gid);
	write_proc("/proc/self/gid_map", m);
	st_cgroup_tree *t = st_cgroup_open(getpid());
	if (!t || st_cgroup_enter_template(t) < 0) {
		say(ctl, "error %s\n", st_errmsg());
		_exit(1);
	}
	st_cgroup_close(t);
	say(ctl, "entered %.0f us uid %d\n", ms_since(t0) * 1000, (int)getuid());
	for (;;) {
		char buf[256];
		union {
			struct cmsghdr h;
			char b[CMSG_SPACE(sizeof(int))];
		} cm;
		struct iovec iov = {buf, sizeof buf - 1};
		struct msghdr mh = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = cm.b, .msg_controllen = sizeof cm.b};
		ssize_t n = recvmsg(ctl, &mh, 0);
		if (n <= 0)
			_exit(0);
		buf[n] = 0;
		int leaf;
		memcpy(&leaf, CMSG_DATA(CMSG_FIRSTHDR(&mh)), sizeof leaf);
		const char *script = "sleep 1000";
		if (!strncmp(buf, "oom", 3))
			script = "mount -t tmpfs -o size=1g t /tmp && echo mounted && head -c 512M /dev/zero > /tmp/f; echo survived";
		struct clone_args ca = {
			.flags = CLONE_NEWNS | CLONE_NEWPID | CLONE_INTO_CGROUP,
			.exit_signal = SIGCHLD,
			.cgroup = (uint64_t)leaf,
		};
		long pid = syscall(SYS_clone3, &ca, sizeof ca);
		if (pid == 0) {
			dup2(2, 1);
			char *argv[] = {"sh", "-c", (char *)script, NULL};
			char *envp[] = {"PATH=/usr/bin:/bin", NULL};
			execve("/bin/sh", argv, envp);
			_exit(127);
		}
		close(leaf);
		if (pid < 0) {
			say(ctl, "error clone3: %s\n", strerror(errno));
			continue;
		}
		char cg[300], path[64];
		st_buf b = {0};
		snprintf(path, sizeof path, "/proc/%ld/cgroup", pid);
		read_file(path, &b);
		trim(&b);
		snprintf(cg, sizeof cg, "%s", b.p);
		st_buf_free(&b);
		say(ctl, "started %ld in %s\n", pid, cg);
		int ws;
		waitpid((pid_t)pid, &ws, 0);
		say(ctl, "exited signaled=%d signal=%d status=%d\n", WIFSIGNALED(ws), WIFSIGNALED(ws) ? WTERMSIG(ws) : 0,
		    WIFEXITED(ws) ? WEXITSTATUS(ws) : -1);
	}
}

static int live_ctl;

static void expect(const char *prefix, st_buf *line)
{
	char b[512];
	ssize_t n = recv(live_ctl, b, sizeof b - 1, 0);
	b[n > 0 ? n : 0] = 0;
	st_buf_reset(line);
	st_buf_puts(line, b);
	trim(line);
	if (strncmp(b, prefix, strlen(prefix))) {
		fprintf(stderr, "template said \"%s\", want %s\n", b, prefix);
		exit(1);
	}
}

static void send_fd(const char *cmd, int fd)
{
	union {
		struct cmsghdr h;
		char b[CMSG_SPACE(sizeof(int))];
	} cm;
	memset(&cm, 0, sizeof cm);
	struct iovec iov = {(void *)cmd, strlen(cmd)};
	struct msghdr mh = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = cm.b, .msg_controllen = sizeof cm.b};
	struct cmsghdr *c = CMSG_FIRSTHDR(&mh);
	c->cmsg_level = SOL_SOCKET;
	c->cmsg_type = SCM_RIGHTS;
	c->cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(c), &fd, sizeof fd);
	if (sendmsg(live_ctl, &mh, 0) < 0) {
		perror("sendmsg");
		exit(1);
	}
}

static void show(const char *dir, const char *name, st_buf *b)
{
	char p[800];
	snprintf(p, sizeof p, "%s/%s", dir, name);
	read_file(p, b);
	trim(b);
	for (size_t i = 0; i < b->n; i++)
		if (b->p[i] == '\n')
			b->p[i] = ',';
}

struct oom_wait {
	st_loop *loop;
	bool fired;
	int64_t at;
};

static void on_oom(void *ud)
{
	struct oom_wait *w = ud;
	w->fired = true;
	w->at = st_mono_ns();
	st_loop_stop(w->loop);
}

static void on_timeout(st_loop *l, void *ud)
{
	(void)ud;
	st_loop_stop(l);
}

static void live_scope(const char *runtime, const char *bus)
{
	int pair[2];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) < 0)
		exit(1);
	uid_t uid = getuid();
	gid_t gid = getgid();
	pid_t pid = fork();
	if (pid == 0) {
		close(pair[0]);
		template_main(pair[1], uid, gid);
		_exit(0);
	}
	close(pair[1]);
	live_ctl = pair[0];
	st_buf line = {0}, b = {0}, c = {0};

	const uint64_t budget = (uint64_t)1 << 30;
	struct st_cgroup_scope_req q = {
		.cgroup_root = ST_CGROUP_ROOT,
		.runtime_dir = runtime,
		.bus_address = bus,
		.euid = (int)geteuid(),
		.pid = pid,
		.budget = budget,
	};
	int64_t t0 = st_mono_ns();
	int r = st_cgroup_scope_start(&q);
	double scope_ms = ms_since(t0);
	if (r) {
		st_cgroup_warning(&b, st_errmsg());
		fprintf(stderr, "%s\n", b.p);
		kill(pid, SIGKILL);
		exit(1);
	}
	printf("live: scope sting-%d.scope over %s/systemd/private: %.1f ms\n", (int)pid, runtime, scope_ms);
	st_cgroup_tree *t = st_cgroup_open(pid);
	if (!t) {
		fprintf(stderr, "open: %s\n", st_errmsg());
		exit(1);
	}
	const char *d = st_cgroup_tree_path(t);
	printf("live: D = %s\n", d);
	show(d, "memory.max", &b);
	printf("live: scope memory.max = %s\n", b.p);
	CHECK(!strcmp(b.p, "1073741824"));
	show(d, "memory.swap.max", &b);
	printf("live: scope memory.swap.max = %s\n", b.p);
	CHECK(!strcmp(b.p, "0"));
	show(d, "cgroup.controllers", &b);
	printf("live: scope cgroup.controllers = %s\n", b.p);

	if (send(live_ctl, "go\n", 3, 0) != 3)
		exit(1);
	expect("entered", &line);
	printf("live: template: %s\n", line.p);
	show(d, "cgroup.subtree_control", &b);
	show(d, "template/cgroup.procs", &c);
	printf("live: D/cgroup.subtree_control = %s; D/template/cgroup.procs = %s\n", b.p, c.p);

	/* per-leaf cost, and how much of it is the kernel's mkdir */
	enum { N = 50 };
	char name[16];
	t0 = st_mono_ns();
	for (int i = 0; i < N; i++) {
		snprintf(name, sizeof name, "m%d", i);
		CHECK(mkdirat(st_cgroup_tree_fd(t), name, 0755) == 0);
	}
	double mk = ms_since(t0) / N;
	for (int i = 0; i < N; i++) {
		snprintf(name, sizeof name, "m%d", i);
		unlinkat(st_cgroup_tree_fd(t), name, AT_REMOVEDIR);
	}
	printf("live: bare mkdir of a cgroup: %.3f ms per directory\n", mk);
	st_cgroup_leaf *leaves[N];
	t0 = st_mono_ns();
	for (int i = 0; i < N; i++) {
		leaves[i] = st_cgroup_leaf_new(t, 100 + i, 256u << 20);
		if (!leaves[i]) {
			fprintf(stderr, "leaf: %s\n", st_errmsg());
			exit(1);
		}
	}
	double setup = ms_since(t0) / N;
	t0 = st_mono_ns();
	for (int i = 0; i < N; i++)
		CHECK(st_cgroup_leaf_destroy(leaves[i]) == 0);
	printf("live: leaf setup %.3f ms per leaf; destroy (empty) %.3f ms per leaf (%d leaves)\n", setup, ms_since(t0) / N,
	       N);

	/* OOM: a 64 MiB leaf whose sandbox writes 512 MiB into its tmpfs */
	const uint64_t size = 64u << 20;
	st_cgroup_leaf *l = st_cgroup_leaf_new(t, 1, size);
	if (!l) {
		fprintf(stderr, "leaf: %s\n", st_errmsg());
		exit(1);
	}
	static const char *const files[] = {"memory.max", "memory.swap.max", "memory.oom.group", "pids.max"};
	for (size_t i = 0; i < ST_ARRAY_LEN(files); i++) {
		show(st_cgroup_leaf_path(l), files[i], &b);
		printf("live: a1/%s = %s\n", files[i], b.p);
	}
	st_loop *loop = st_loop_new();
	struct oom_wait w = {.loop = loop};
	CHECK(st_cgroup_leaf_watch_oom(l, loop, on_oom, &w) == 0);
	send_fd("oom", st_cgroup_leaf_fd(l));
	expect("started", &line);
	printf("live: sandbox: %s\n", line.p);
	expect("exited", &line);
	printf("live: sandbox: %s\n", line.p);
	CHECK(strstr(line.p, "signaled=1 signal=9") != NULL);
	uint64_t timer = st_loop_timer(loop, 5 * (int64_t)1000000000, on_timeout, NULL);
	if (!w.fired)
		st_loop_run(loop);
	st_loop_cancel_timer(loop, timer);
	CHECK(w.fired);
	bool killed = false;
	CHECK(st_cgroup_leaf_oom_killed(l, &killed) == 0 && killed);
	show(st_cgroup_leaf_path(l), "memory.events", &b);
	printf("live: a1/memory.events: %s\n", b.p);
	st_buf_reset(&b);
	st_cgroup_oom_message(&b, st_cgroup_leaf_size(l));
	printf("live: reported: %s\n", b.p);
	CHECK(st_cgroup_leaf_destroy(l) == 0);

	/* cgroup.kill teardown of a running sandbox */
	l = st_cgroup_leaf_new(t, 2, size);
	if (!l)
		exit(1);
	send_fd("sleep", st_cgroup_leaf_fd(l));
	expect("started", &line);
	printf("live: sandbox: %s\n", line.p);
	show(st_cgroup_leaf_path(l), "cgroup.events", &b);
	printf("live: a2/cgroup.events before: %s\n", b.p);
	char path[600];
	snprintf(path, sizeof path, "%s", st_cgroup_leaf_path(l));
	t0 = st_mono_ns();
	CHECK(st_cgroup_leaf_destroy(l) == 0);
	printf("live: destroy of a running sandbox: %.3f ms\n", ms_since(t0));
	expect("exited", &line);
	printf("live: sandbox: %s\n", line.p);
	struct stat st;
	CHECK(stat(path, &st) < 0 && errno == ENOENT);
	st_cgroup_close(t);
	st_loop_free(loop);
	close(live_ctl);
	waitpid(pid, NULL, 0);
	st_buf_free(&line);
	st_buf_free(&b);
	st_buf_free(&c);
}

/* The private socket missing: the user bus is used; then both missing. */
static void live_fallback(const char *runtime, const char *bus)
{
	pid_t pid = fork();
	if (pid == 0) {
		execlp("sleep", "sleep", "60", (char *)NULL);
		_exit(127);
	}
	struct st_cgroup_scope_req q = {
		.cgroup_root = ST_CGROUP_ROOT,
		.runtime_dir = runtime,
		.bus_address = bus,
		.private_path = "/nonexistent/systemd/private",
		.euid = (int)geteuid(),
		.pid = pid,
		.budget = (uint64_t)512 << 20,
	};
	st_buf b = {0}, c = {0};
	int64_t t0 = st_mono_ns();
	int r = st_cgroup_scope_start(&q);
	double ms = ms_since(t0);
	if (r) {
		st_cgroup_warning(&b, st_errmsg());
		fprintf(stderr, "%s\n", b.p);
		failures++;
	} else {
		st_cgroup_bus_path(&q, &b);
		printf("live: scope over the user bus %s (private socket %s missing): %.1f ms\n", b.p, q.private_path, ms);
		st_cgroup_tree *t = st_cgroup_open(pid);
		CHECK(t);
		if (t) {
			show(st_cgroup_tree_path(t), "memory.max", &b);
			show(st_cgroup_tree_path(t), "memory.swap.max", &c);
			printf("live: D = %s, memory.max = %s, memory.swap.max = %s\n", st_cgroup_tree_path(t), b.p, c.p);
			CHECK(!strcmp(c.p, "0"));
			st_cgroup_close(t);
		}
	}
	r = st_cgroup_scope_start(&q);
	printf("live: same unit again: %s\n", r ? st_errmsg() : "ok");
	q.bus_address = "unix:path=/nonexistent/bus";
	CHECK(st_cgroup_scope_start(&q) == -1);
	st_buf_reset(&b);
	st_cgroup_warning(&b, st_errmsg());
	printf("live: both missing: %s\n", b.p);
	CHECK(!strcmp(st_errmsg(), "no systemd user manager"));
	kill(pid, SIGKILL);
	waitpid(pid, NULL, 0);
	st_buf_free(&b);
	st_buf_free(&c);
}

int main(void)
{
	/* the live checks talk to the real manager: keep its addresses */
	const char *live = getenv("STING_CGROUP_LIVE");
	char *runtime = getenv("XDG_RUNTIME_DIR") ? strdup(getenv("XDG_RUNTIME_DIR")) : NULL;
	char *bus = getenv("DBUS_SESSION_BUS_ADDRESS") ? strdup(getenv("DBUS_SESSION_BUS_ADDRESS")) : NULL;

	snprintf(tmp, sizeof tmp, "/tmp/sting-test-cgroup-XXXXXX");
	if (!mkdtemp(tmp)) {
		perror("mkdtemp");
		return 1;
	}
	char p[400];
	static const char *const env[][2] = {{"XDG_RUNTIME_DIR", "run"}, {"XDG_CACHE_HOME", "cache"}, {"HOME", "home"}};
	for (size_t i = 0; i < ST_ARRAY_LEN(env); i++) {
		snprintf(p, sizeof p, "%s/%s", tmp, env[i][1]);
		mkdir(p, 0700);
		setenv(env[i][0], p, 1);
	}
	void (*real_after_mkdir)(const char *) = st_cgroup_after_mkdir;
	int (*real_remove_dir)(int, const char *) = st_cgroup_remove_dir;

	unsetenv("STING_BENCH_SLICE");
	test_benchmark_slice();
	test_vectors();
	test_converse();
	test_start_fallback();
	test_bus_path();
	test_layout();
	test_leaf_abandon();
	test_open_failures();
	st_cgroup_proc_root = "/proc";
	st_cgroup_after_mkdir = real_after_mkdir;
	st_cgroup_remove_dir = real_remove_dir;

	if (live && !strcmp(live, "1")) {
		if (!runtime || !*runtime) {
			fprintf(stderr, "live: $XDG_RUNTIME_DIR is not set\n");
			failures++;
		} else {
			live_scope(runtime, bus);
			live_fallback(runtime, bus);
		}
	}
	rm_rf(tmp);
	free(runtime);
	free(bus);
	if (failures) {
		fprintf(stderr, "test_cgroup: %d failures\n", failures);
		return 1;
	}
	printf("test_cgroup: ok\n");
	return 0;
}
