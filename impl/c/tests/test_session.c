/* test_session.c - spec/protocol.md section 3: two members, principal
 * stamping, inbound filtering, uid authorization, slow consumers. The
 * server runs on this process's loop; clients are forked processes (the
 * client handshake blocks). */
#include "sting/actor.h"
#include "sting/base.h"
#include "sting/loop.h"
#include "sting/session.h"
#include "sting/types.h"
#include "platform.h"

#include <errno.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;
#define CHECK(c)                                                                  \
	do {                                                                      \
		if (!(c)) {                                                       \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                               \
		}                                                                 \
	} while (0)

static st_str S(const char *s)
{
	return (st_str){(char *)s, strlen(s)};
}

static st_address A(const char *s)
{
	return (st_address){S(s), 0};
}

static char sock_path[256];
static char tmpdir[64];

/* ---- client side (child processes) ---- */

struct cl {
	st_loop *loop;
	st_client *c;
	st_buf log;
	int done;
};

static void cl_fn(void *ud, const st_envelope *env)
{
	struct cl *c = ud;
	if (!env) {
		st_buf_puts(&c->log, "EOF;");
		st_loop_stop(c->loop);
		return;
	}
	switch (env->kind) {
	case ST_KIND_MEMBER:
		st_buf_printf(&c->log, "member:%.*s:%d;", (int)env->body.member.member.principal.n,
			      env->body.member.member.principal.p, env->body.member.joined);
		break;
	case ST_KIND_PTY_OUTPUT:
		st_buf_printf(&c->log, "pty:%.*s;", (int)env->body.pty_output.data.n,
			      (const char *)env->body.pty_output.data.p);
		if (env->body.pty_output.data.n == 3 && !memcmp(env->body.pty_output.data.p, "bye", 3))
			st_loop_stop(c->loop);
		break;
	case ST_KIND_ERROR:
		st_buf_printf(&c->log, "error:%.*s;", (int)env->body.error.code.n, env->body.error.code.p);
		break;
	default:
		st_buf_printf(&c->log, "%s;", st_kind_names[env->kind]);
	}
}

static void stop_cb(st_loop *l, void *ud)
{
	st_loop_stop(l);
}

/* A member: hello, check the welcome, send input "from-<name>" (with a
 * forged principal), a forbidden kind, an envelope for a missing actor and
 * a garbage line; then log everything until pty.out "bye". Writes the log
 * to fd. */
static int member_main(const char *name, size_t want_members, int fd)
{
	struct cl c = {0};
	c.loop = st_loop_new();
	char principal[64];
	snprintf(principal, sizeof principal, "human:%s", name);
	st_hello h = {S(principal), S("test"), S(""), S("")};
	st_envelope *w = NULL;
	c.c = st_client_dial(c.loop, sock_path, &h, &w, cl_fn, &c);
	if (!c.c) {
		dprintf(fd, "dial: %s", st_errmsg());
		return 1;
	}
	st_buf_printf(&c.log, "welcome:%zu:%.*s:%.*s;", w->body.welcome.n_members,
		      (int)w->body.welcome.members[w->body.welcome.n_members - 1].principal.n,
		      w->body.welcome.members[w->body.welcome.n_members - 1].principal.p,
		      (int)w->body.welcome.session.n, w->body.welcome.session.p);
	if (w->body.welcome.n_members != want_members)
		st_buf_puts(&c.log, "BADCOUNT;");
	st_envelope_destroy(w);
	char text[64];
	snprintf(text, sizeof text, "from-%s", name);
	st_input in = {S(text), S("")};
	st_envelope *e = st_envelope_new(A("human:evil"), A(""), NULL, ST_KIND_INPUT, &in);
	e->principal = S("human:evil");
	st_client_send(c.c, e);
	st_pty_output po = {{(uint8_t *)"x", 1}};
	st_client_send(c.c, st_envelope_new(A(principal), A(""), NULL, ST_KIND_PTY_OUTPUT, &po));
	st_client_send(c.c, st_envelope_new(A(principal), A("nobody"), NULL, ST_KIND_INPUT, &in));
	st_loop_timer(c.loop, 10LL * 1000000000, stop_cb, NULL);
	st_loop_run(c.loop);
	st_client_close(c.c);
	ssize_t wr = write(fd, c.log.p, c.log.n);
	(void)wr;
	return 0;
}

/* ---- server side ---- */

struct srv {
	st_system *sys;
	st_session *sess;
	st_buf inputs;
	pid_t bob;
	int bob_pipe[2];
	int exited;
};

static struct srv *g;

static pid_t spawn_member(const char *name, size_t want, int pfd[2])
{
	if (pipe(pfd) < 0)
		return -1;
	pid_t pid = fork();
	if (pid == 0) {
		close(pfd[0]);
		_exit(member_main(name, want, pfd[1]));
	}
	close(pfd[1]);
	return pid;
}

static void ui_recv(st_actor *self, const st_envelope *env)
{
	if (env->kind != ST_KIND_INPUT)
		return;
	st_buf_printf(&g->inputs, "%.*s|%.*s|%.*s;", (int)env->body.input.text.n, env->body.input.text.p,
		      (int)env->principal.n, env->principal.p, (int)env->from.actor.n, env->from.actor.p);
	if (!strncmp(env->body.input.text.p, "from-alice", 10))
		g->bob = spawn_member("bob", 2, g->bob_pipe);
	if (!strncmp(env->body.input.text.p, "from-bob", 8)) {
		st_pty_output po = {{(uint8_t *)"bye", 3}};
		st_publish(g->sys, st_envelope_new(A("shell"), A(""), NULL, ST_KIND_PTY_OUTPUT, &po));
	}
}

static void on_child_exit(st_loop *l, int pid, int status, void *ud)
{
	CHECK(status == 0);
	if (++g->exited == 2)
		st_loop_stop(l);
}

static void read_all(int fd, st_buf *b)
{
	char buf[4096];
	ssize_t r;
	while ((r = read(fd, buf, sizeof buf)) > 0)
		st_buf_put(b, buf, (size_t)r);
}

static void test_two_members(void)
{
	st_loop *l = st_loop_new();
	struct srv s = {0};
	g = &s;
	s.sys = st_system_new(l);
	st_actor_spawn(s.sys, "ui", ui_recv, NULL, NULL, NULL);
	s.sess = st_session_serve(s.sys, sock_path, "main", "/work", NULL, 0);
	CHECK(s.sess != NULL);
	/* A second server on the same live socket is refused. */
	CHECK(st_session_serve(s.sys, sock_path, "main", "/work", NULL, 0) == NULL);
	CHECK(strstr(st_errmsg(), "already being served") != NULL);
	struct stat st;
	char dir[256];
	snprintf(dir, sizeof dir, "%s/sting", tmpdir);
	CHECK(stat(dir, &st) == 0 && (st.st_mode & 0777) == 0700);

	int apipe[2];
	pid_t alice = spawn_member("alice", 1, apipe);
	st_loop_watch_child(l, alice, on_child_exit, NULL);
	/* bob is forked from the ui actor once alice's input arrives. */
	int64_t t0 = st_mono_ns();
	while (!s.bob && st_mono_ns() - t0 < 5000000000LL) {
		st_loop_timer(l, 10000000, stop_cb, NULL);
		st_loop_run(l);
	}
	CHECK(s.bob > 0);
	if (s.bob > 0)
		st_loop_watch_child(l, s.bob, on_child_exit, NULL);
	st_loop_timer(l, 10LL * 1000000000, stop_cb, NULL);
	st_loop_run(l);
	CHECK(s.exited == 2);
	st_buf alog = {0}, blog = {0};
	read_all(apipe[0], &alog);
	read_all(s.bob_pipe[0], &blog);
	close(apipe[0]);
	close(s.bob_pipe[0]);
	/* Principals are stamped from the connection, never the client. */
	CHECK(strstr(s.inputs.p, "from-alice|human:alice|human:alice;") != NULL);
	CHECK(strstr(s.inputs.p, "from-bob|human:bob|human:bob;") != NULL);
	CHECK(strstr(s.inputs.p, "evil") == NULL);
	/* alice: welcome lists 1 member; sees her own and bob's joins, the
	 * replies to her bad envelopes, and the broadcast. */
	CHECK(alog.p && !strncmp(alog.p, "welcome:1:human:alice:main;", 27));
	CHECK(alog.p && strstr(alog.p, "member:human:alice:1;") != NULL);
	CHECK(alog.p && strstr(alog.p, "error:denied;error:no_actor;") != NULL);
	CHECK(alog.p && strstr(alog.p, "member:human:bob:1;") != NULL);
	CHECK(alog.p && strstr(alog.p, "pty:bye;") != NULL);
	/* bob: welcome lists alice then bob; only his own replies. */
	CHECK(blog.p && !strncmp(blog.p, "welcome:2:human:bob:main;", 25));
	CHECK(blog.p && strstr(blog.p, "pty:bye;") != NULL);
	CHECK(blog.p && strstr(blog.p, "member:human:alice:1") == NULL);
	if (failures) {
		fprintf(stderr, "alice: %s\nbob: %s\ninputs: %s\n", alog.p, blog.p, s.inputs.p);
	}
	st_buf_free(&alog);
	st_buf_free(&blog);
	st_buf_free(&s.inputs);
	st_session_close(s.sess);
	CHECK(access(sock_path, F_OK) < 0); /* socket removed */
	st_system_free(s.sys);
	st_loop_free(l);
}

/* Raw protocol client for the refusal / slow consumer cases. */
static int raw_connect(void)
{
	struct sockaddr_un sa = {.sun_family = AF_UNIX};
	strcpy(sa.sun_path, sock_path);
	int fd = st_socket_cloexec(AF_UNIX, SOCK_STREAM, 0, false);
	if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0)
		return -1;
	return fd;
}

static void raw_send(int fd, st_envelope *env)
{
	st_buf b = {0};
	st_envelope_encode(env, &b);
	st_envelope_destroy(env);
	ssize_t w = write(fd, b.p, b.n);
	(void)w;
	st_buf_free(&b);
}

/* Run the loop while a child reads; returns its exit status. */
struct waitc {
	int status;
	int done;
};

static void on_wait(st_loop *l, int pid, int status, void *ud)
{
	struct waitc *w = ud;
	w->status = status;
	w->done = 1;
	st_loop_stop(l);
}

static int child_status(st_loop *l, pid_t pid)
{
	struct waitc w = {0};
	st_loop_watch_child(l, pid, on_wait, &w);
	uint64_t t = st_loop_timer(l, 10LL * 1000000000, stop_cb, NULL);
	st_loop_run(l);
	st_loop_cancel_timer(l, t);
	return w.done ? w.status : -1;
}

/* The child connects raw, sends one bad first line, prints what it got. */
static void test_bad_hello(void)
{
	st_loop *l = st_loop_new();
	st_system *sys = st_system_new(l);
	st_session *sess = st_session_serve(sys, sock_path, "main", "/", NULL, 0);
	CHECK(sess != NULL);
	static const char *const firsts[] = {"not json\n", "BADPRINCIPAL", "INPUTFIRST"};
	for (size_t i = 0; i < ST_ARRAY_LEN(firsts); i++) {
		pid_t pid = fork();
		if (pid == 0) {
			int fd = raw_connect();
			if (fd < 0)
				_exit(10);
			if (i == 0) {
				ssize_t w = write(fd, firsts[0], strlen(firsts[0]));
				(void)w;
			} else if (i == 1) {
				st_hello h = {S("root"), S("raw"), S("1"), S("")};
				raw_send(fd, st_envelope_new(A("x"), A("session"), NULL, ST_KIND_HELLO, &h));
			} else {
				st_input in = {S("hi"), S("")};
				raw_send(fd, st_envelope_new(A("x"), A("session"), NULL, ST_KIND_INPUT, &in));
			}
			st_buf b = {0};
			read_all(fd, &b); /* until the server hangs up */
			st_envelope e;
			if (!b.n || st_envelope_decode(b.p, b.n, &e) < 0)
				_exit(11);
			int ok = e.kind == ST_KIND_ERROR && e.body.error.code.n == 9 &&
				 !memcmp(e.body.error.code.p, "bad_hello", 9);
			_exit(ok ? 0 : 12);
		}
		CHECK(child_status(l, pid) == 0);
	}
	CHECK(st_session_member_count(sess) == 0);
	st_session_close(sess);
	st_system_free(sys);
	st_loop_free(l);
}

/* spec section 9 Containment: a peer in another user namespace (here the
 * child does unshare(CLONE_NEWUSER), like `unshare -Ur`) is refused with
 * error{foreign_namespace} before hello; the same uid passes the uid check. */
#if defined(__linux__)
static void test_foreign_namespace(void)
{
	st_loop *l = st_loop_new();
	st_system *sys = st_system_new(l);
	st_session *sess = st_session_serve(sys, sock_path, "main", "/", NULL, 0);
	CHECK(sess != NULL);
	pid_t pid = fork();
	if (pid == 0) {
		if (unshare(CLONE_NEWUSER) < 0)
			_exit(30);
		int fd = raw_connect();
		if (fd < 0)
			_exit(31);
		st_hello h = {S("human:x"), S("raw"), S("1"), S("")};
		raw_send(fd, st_envelope_new(A("human:x"), A("session"), NULL, ST_KIND_HELLO, &h));
		st_buf b = {0};
		read_all(fd, &b);
		st_envelope e;
		if (!b.n || st_envelope_decode(b.p, b.n, &e) < 0)
			_exit(32);
		int ok = e.kind == ST_KIND_ERROR && e.body.error.code.n == 17 &&
			 !memcmp(e.body.error.code.p, "foreign_namespace", 17);
		_exit(ok ? 0 : 33);
	}
	int st = child_status(l, pid);
	if (st == 30)
		fprintf(stderr, "test_session: unprivileged user namespaces unavailable; foreign_namespace not exercised\n");
	else
		CHECK(st == 0);
	CHECK(st_session_member_count(sess) == 0);
	st_session_close(sess);
	st_system_free(sys);
	st_loop_free(l);
}
#endif

static void test_peer_after_exit(void)
{
	char path[256];
	snprintf(path, sizeof path, "%s/peer.sock", tmpdir);
	int listener = st_socket_cloexec(AF_UNIX, SOCK_STREAM, 0, false);
	CHECK(listener >= 0);
	struct sockaddr_un address;
	memset(&address, 0, sizeof address);
	address.sun_family = AF_UNIX;
	size_t path_len = strlen(path);
	CHECK(path_len < sizeof address.sun_path);
	if (path_len >= sizeof address.sun_path) {
		close(listener);
		return;
	}
	memcpy(address.sun_path, path, path_len + 1);
	CHECK(bind(listener, (struct sockaddr *)&address, sizeof address) == 0);
	CHECK(listen(listener, 1) == 0);
	pid_t pid = fork();
	CHECK(pid >= 0);
	if (pid == 0) {
		int fd = st_socket_cloexec(AF_UNIX, SOCK_STREAM, 0, false);
		if (fd < 0 || connect(fd, (struct sockaddr *)&address, sizeof address) < 0)
			_exit(41);
		close(fd);
		_exit(0);
	}
	int status;
	CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
	int fd = st_accept_cloexec(listener, false);
	CHECK(fd >= 0);
	uid_t uid;
	pid_t peer;
#if defined(__APPLE__)
	/* Darwin discards socket peer credentials on disconnect. Fail closed
	 * instead of looking up this already-reaped and reusable PID. */
	CHECK(st_peer_cred(fd, &uid, &peer) == -1);
#else
	CHECK(st_peer_cred(fd, &uid, &peer) == 0 && uid == geteuid() && peer == pid);
#endif
	close(fd);
	CHECK(st_peer_cred(fd, &uid, &peer) == -1);
	close(listener);
	unlink(path);
}

static void test_authorize(void)
{
	CHECK(st_session_authorize(1000, 1000) == 0);
	CHECK(st_session_authorize(1001, 1000) == -1);
	CHECK(strstr(st_errmsg(), "peer uid 1001 is not the session owner (uid 1000)") != NULL);
	int sv[2];
	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
	uid_t u = (uid_t)-1;
	pid_t pp = 0;
	CHECK(st_peer_cred(sv[0], &u, &pp) == 0 && u == getuid() && pp == getpid());
#if defined(__linux__)
	CHECK(st_session_same_userns(getpid()) == 0);
	CHECK(st_session_same_userns(0) == -1);
#endif
	close(sv[0]);
	close(sv[1]);
	CHECK(st_principal_valid("human:ann", 9) == 0);
	CHECK(st_principal_valid("agent:a1", 8) == 0);
	CHECK(st_principal_valid("human:", 6) == -1);
	CHECK(st_principal_valid("robot:x", 7) == -1);
	CHECK(st_principal_valid("human:a\tb", 9) == -1);
	setenv("XDG_RUNTIME_DIR", "/run/user/7", 1);
	char *p = st_session_socket_path("s1");
	CHECK(!strcmp(p, "/run/user/7/sting/s1.sock"));
	free(p);
	unsetenv("XDG_RUNTIME_DIR");
	unsetenv("TMPDIR");
	p = st_session_socket_path("s1");
	char want[64];
	snprintf(want, sizeof want, "/tmp/sting-%u/s1.sock", (unsigned)getuid());
	CHECK(!strcmp(p, want));
	free(p);
}

/* A member that never reads is dropped with error{slow_consumer}; the
 * session (and a well-behaved member) keep going. */
static int slow_go[2];
static void flood(st_loop *l, void *ud)
{
	st_system *sys = ud;
	static char chunk[32 << 10];
	memset(chunk, 'z', sizeof chunk);
	for (int i = 0; i < 64; i++) {
		st_pty_output po = {{(uint8_t *)chunk, sizeof chunk}};
		st_publish(sys, st_envelope_new(A("shell"), A(""), NULL, ST_KIND_PTY_OUTPUT, &po));
	}
}

static void test_slow_consumer(void)
{
	st_loop *l = st_loop_new();
	st_system *sys = st_system_new(l);
	st_session *sess = st_session_serve(sys, sock_path, "main", "/", NULL, 8);
	CHECK(sess != NULL);
	CHECK(pipe(slow_go) == 0);
	pid_t pid = fork();
	if (pid == 0) {
		close(slow_go[1]);
		int fd = raw_connect();
		st_hello h = {S("human:slow"), S("raw"), S("1"), S("")};
		raw_send(fd, st_envelope_new(A("human:slow"), A("session"), NULL, ST_KIND_HELLO, &h));
		char c;
		ssize_t r = read(slow_go[0], &c, 1); /* don't read the socket until told */
		(void)r;
		st_buf b = {0};
		read_all(fd, &b);
		/* Last line must be the slow_consumer error; every line decodes. */
		size_t lines = 0;
		st_envelope e = {0};
		int last_ok = 0;
		for (size_t off = 0; off < b.n;) {
			char *nl = memchr(b.p + off, '\n', b.n - off);
			if (!nl)
				_exit(20);
			size_t n = (size_t)(nl - b.p - off) + 1;
			if (st_envelope_decode(b.p + off, n, &e) < 0)
				_exit(21);
			last_ok = e.kind == ST_KIND_ERROR && e.body.error.code.n == 13 &&
				  !memcmp(e.body.error.code.p, "slow_consumer", 13);
			st_envelope_free(&e);
			lines++;
			off += n;
		}
		_exit(last_ok && lines >= 2 ? 0 : 22);
	}
	close(slow_go[0]);
	/* Wait for the member to join, then flood. */
	int64_t t0 = st_mono_ns();
	while (st_session_member_count(sess) < 1 && st_mono_ns() - t0 < 5000000000LL) {
		st_loop_timer(l, 5000000, stop_cb, NULL);
		st_loop_run(l);
	}
	CHECK(st_session_member_count(sess) == 1);
	st_loop_timer(l, 0, flood, sys);
	/* Kicked within the 2 s grace (the peer is not reading). */
	t0 = st_mono_ns();
	while (st_session_member_count(sess) == 1 && st_mono_ns() - t0 < 4000000000LL) {
		st_loop_timer(l, 20000000, stop_cb, NULL);
		st_loop_run(l);
	}
	CHECK(st_session_member_count(sess) == 0);
	CHECK(write(slow_go[1], "g", 1) == 1);
	close(slow_go[1]);
	CHECK(child_status(l, pid) == 0);
	st_session_close(sess);
	st_system_free(sys);
	st_loop_free(l);
}

static bool welcome_is(const st_envelope *w, const char *principal, size_t members)
{
	const st_welcome *b = &w->body.welcome;
	return b->principal.n == strlen(principal) && !memcmp(b->principal.p, principal, b->principal.n) &&
	       b->n_members == members && b->members[0].principal.n == 9 &&
	       !memcmp(b->members[0].principal.p, "human:ana", 9) && b->members[0].client.n == 9 &&
	       !memcmp(b->members[0].client.p, "sting/tty", 9);
}

/* A principal already present (a member or the local terminal) gets the
 * first free "#N"; a freed suffix is reused (Go: TestDuplicatePrincipalsGetSuffix). */
static void test_duplicate_principals(void)
{
	st_loop *l = st_loop_new();
	st_system *sys = st_system_new(l);
	st_session *sess = st_session_serve(sys, sock_path, "main", "/", "human:ana", 0);
	CHECK(sess != NULL);
	pid_t pid = fork();
	if (pid == 0) {
		st_loop *cl = st_loop_new();
		struct cl dummy = {cl, NULL, {0}, 0};
		st_hello ana = {S("human:ana"), S("raw"), S(""), S("")};
		st_hello bob = {S("human:bob"), S("raw"), S(""), S("")};
		st_envelope *w1 = NULL, *w2 = NULL, *w3 = NULL, *w4 = NULL;
		st_client *c1 = st_client_dial(cl, sock_path, &ana, &w1, cl_fn, &dummy);
		st_client *c2 = st_client_dial(cl, sock_path, &ana, &w2, cl_fn, &dummy);
		st_client *c3 = st_client_dial(cl, sock_path, &bob, &w3, cl_fn, &dummy);
		if (!c1 || !c2 || !c3)
			_exit(40);
		if (!welcome_is(w1, "human:ana#2", 2) || !welcome_is(w2, "human:ana#3", 3) ||
		    !welcome_is(w3, "human:bob", 4))
			_exit(41);
		st_client_close(c1);
		usleep(300 * 1000); /* the server reaps ana#2 */
		st_client *c4 = st_client_dial(cl, sock_path, &ana, &w4, cl_fn, &dummy);
		if (!c4 || !welcome_is(w4, "human:ana#2", 4))
			_exit(42);
		_exit(0);
	}
	CHECK(child_status(l, pid) == 0);
	st_session_close(sess);
	st_system_free(sys);
	st_loop_free(l);
}

int main(void)
{
	signal(SIGPIPE, SIG_IGN);
	snprintf(tmpdir, sizeof tmpdir, "/tmp/sting-sess-XXXXXX");
	if (!mkdtemp(tmpdir))
		return 1;
	setenv("XDG_RUNTIME_DIR", tmpdir, 1);
	char *p = st_session_socket_path("main");
	snprintf(sock_path, sizeof sock_path, "%s", p);
	free(p);
	test_two_members();
	test_bad_hello();
	test_slow_consumer();
	test_authorize();
	test_peer_after_exit();
#if defined(__linux__)
	test_foreign_namespace();
#endif
	test_duplicate_principals();
	char dir[256];
	snprintf(dir, sizeof dir, "%s/sting", tmpdir);
	rmdir(dir);
	rmdir(tmpdir);
	if (failures) {
		fprintf(stderr, "test_session: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_session: ok");
	return 0;
}
