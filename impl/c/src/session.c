/* session.c - spec/protocol.md section 3 on the event loop
 * (include/sting/session.h). Mirrors worktrees/go/session/session.go:
 * same handshake, error codes, inbound kinds and queue bound. */
#include "sting/session.h"
#include "sting/base.h"
#include "platform.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#if defined(__linux__)
#include <sys/syscall.h>
#else
#include <bsm/libbsm.h>
#endif
#include <sys/uio.h>
#include <sys/un.h>
#include <unistd.h>

#define READ_CHUNK (64u << 10)
#define CLIENT_OUT_MAX (8u << 20)
#define WRITEV_MAX 64

char *st_session_socket_path(const char *session)
{
	st_buf b = {0};
	const char *x = getenv("XDG_RUNTIME_DIR");
	if (x && *x) {
		st_buf_printf(&b, "%s/sting/%s.sock", x, session);
	} else {
		const char *tmp = getenv("TMPDIR"); /* Go os.TempDir */
		st_buf_printf(&b, "%s/sting-%u/%s.sock", tmp && *tmp ? tmp : "/tmp", (unsigned)getuid(), session);
	}
	return b.p;
}

int st_peer_cred(int fd, uid_t *uid, pid_t *pid)
{
#if defined(__APPLE__)
	audit_token_t token;
	socklen_t len = sizeof token;
	if (getsockopt(fd, SOL_LOCAL, LOCAL_PEERTOKEN, &token, &len) < 0) {
		st_seterr("session: LOCAL_PEERTOKEN: %s", strerror(errno));
		return -1;
	}
	if (len != sizeof token || audit_token_to_pid(token) <= 0) {
		st_seterr("session: invalid peer audit token");
		return -1;
	}
	/* Use the supported accessors: audit tokens are otherwise opaque. */
	*uid = audit_token_to_euid(token);
	*pid = audit_token_to_pid(token);
#else
	struct ucred cred;
	socklen_t len = sizeof cred;
	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) < 0) {
		st_seterr("session: SO_PEERCRED: %s", strerror(errno));
		return -1;
	}
	*uid = cred.uid;
	*pid = cred.pid;
#endif
	return 0;
}

#if defined(__linux__)
/* spec/protocol.md section 9 "Containment": a peer in another user
 * namespace (e.g. a sandboxed agent) is refused. An unreadable namespace
 * (peer gone, pid hidden) is refused too. */
int st_session_same_userns(pid_t peer)
{
	char own[64], theirs[64], path[64];
	ssize_t n = readlink("/proc/self/ns/user", own, sizeof own - 1);
	if (n < 0) {
		st_seterr("session: cannot read the session's user namespace: %s", strerror(errno));
		return -1;
	}
	own[n] = '\0';
	if (peer <= 0) {
		st_seterr("session: peer pid is not visible from the session's pid namespace");
		return -1;
	}
	snprintf(path, sizeof path, "/proc/%d/ns/user", (int)peer);
	n = readlink(path, theirs, sizeof theirs - 1);
	if (n < 0) {
		st_seterr("session: peer pid %d: cannot read its user namespace: %s", (int)peer, strerror(errno));
		return -1;
	}
	theirs[n] = '\0';
	if (strcmp(own, theirs)) {
		st_seterr("session: peer pid %d is in user namespace %s, not the session's %s", (int)peer, theirs, own);
		return -1;
	}
	return 0;
}
#endif

int st_session_authorize(uid_t peer, uid_t owner)
{
	if (peer != owner) {
		st_seterr("session: peer uid %u is not the session owner (uid %u)", (unsigned)peer, (unsigned)owner);
		return -1;
	}
	return 0;
}

int st_principal_valid(const char *p, size_t n)
{
	const char *colon = memchr(p, ':', n);
	size_t kn = colon ? (size_t)(colon - p) : 0;
	bool kind_ok = colon && ((kn == 5 && !memcmp(p, "human", 5)) || (kn == 5 && !memcmp(p, "agent", 5)));
	if (!kind_ok || kn + 1 == n) {
		st_seterr("session: principal \"%.*s\" must be human:<name> or agent:<name>", (int)n, p);
		return -1;
	}
	for (size_t i = kn + 1; i < n; i++) {
		if ((unsigned char)p[i] < 0x20 || p[i] == 0x7f) {
			st_seterr("session: principal \"%.*s\" contains control characters", (int)n, p);
			return -1;
		}
	}
	return 0;
}

/* What a member may submit (Go: inbound). */
static bool inbound(st_kind k)
{
	switch (k) {
	case ST_KIND_INPUT:
	case ST_KIND_ASK:
	case ST_KIND_SPAWN:
	case ST_KIND_DIFF:
	case ST_KIND_APPLY:
	case ST_KIND_CONTROL:
	case ST_KIND_JUDGE_REQ:
	case ST_KIND_PTY_INPUT:
	case ST_KIND_RESIZE:
		return true;
	default:
		return false;
	}
}

static st_address addr(const char *name)
{
	return (st_address){{(char *)name, name ? strlen(name) : 0}, 0};
}

static st_str sstr(const char *s)
{
	return (st_str){(char *)s, strlen(s)};
}

/* ---- encoded, shared lines ---- */

struct line {
	size_t refs, n;
	char p[];
};

static struct line *line_new(const st_envelope *env)
{
	st_buf b = {0};
	if (st_envelope_encode(env, &b) < 0) {
		st_buf_free(&b);
		return NULL;
	}
	struct line *l = st_xmalloc(sizeof *l + b.n);
	l->refs = 1;
	l->n = b.n;
	memcpy(l->p, b.p, b.n);
	st_buf_free(&b);
	return l;
}

static void line_unref(struct line *l)
{
	if (l && --l->refs == 0)
		free(l);
}

/* ---- server ---- */

struct member {
	st_session *s;
	int fd;
	bool joined;
	char *principal, *client;
	st_buf in;
	bool skipping; /* inside an over-long line */
	struct line **q;
	size_t qcap, qhead, qn;
	size_t woff; /* bytes of the head line already written */
	bool kicked; /* closing once the queue drains (or the grace timer) */
	uint64_t timer;
	struct member *next;
};

struct st_session {
	st_system *sys;
	st_loop *loop;
	int lfd;
	char *path, *name, *cwd;
	char *local; /* principal of the in-process terminal; "" when headless */
	uid_t owner;
	size_t queue;
	uint64_t sub;
	struct member *members;
	int busy;      /* > 0 while iterating members */
	bool dirty;    /* members to reap after iteration */
	bool overflow; /* bus subscription overflowed; tell members once */
};

static void member_close(struct member *m);
static void reap(st_session *s);

static void m_update_events(struct member *m)
{
	uint32_t ev = m->kicked ? 0 : ST_EV_READ;
	if (m->qn)
		ev |= ST_EV_WRITE;
	st_loop_mod_fd(m->s->loop, m->fd, ev);
}

static void m_push(struct member *m, struct line *l)
{
	l->refs++;
	m->q[(m->qhead + m->qn) % m->qcap] = l;
	m->qn++;
	m_update_events(m);
}

static void on_grace(st_loop *l, void *ud)
{
	struct member *m = ud;
	m->timer = 0;
	member_close(m);
	reap(m->s);
}

/* Slow consumer: keep the line in flight, drop the rest, say why, hang up
 * once written or after the grace period. */
static void m_kick_slow(struct member *m)
{
	if (m->kicked)
		return;
	st_session *s = m->s;
	size_t keep = m->woff ? 1 : 0;
	for (size_t i = keep; i < m->qn; i++)
		line_unref(m->q[(m->qhead + i) % m->qcap]);
	m->qn = keep;
	char msg[128];
	snprintf(msg, sizeof msg, "disconnected: more than %zu envelopes queued", s->queue);
	st_error e = {.code = sstr("slow_consumer"), .message = sstr(msg)};
	st_envelope *env = st_envelope_new(addr("session"), addr(m->principal), NULL, ST_KIND_ERROR, &e);
	struct line *l = line_new(env);
	st_envelope_destroy(env);
	m->kicked = true;
	if (l) {
		m_push(m, l);
		line_unref(l);
	}
	m_update_events(m);
	m->timer = st_loop_timer(s->loop, ST_SESSION_SLOW_GRACE_NS, on_grace, m);
}

static void m_enqueue(struct member *m, struct line *l)
{
	if (m->kicked)
		return;
	if (m->qn >= m->s->queue) {
		m_kick_slow(m);
		return;
	}
	m_push(m, l);
}

/* Reply to one member only (Go: reply). */
static void m_reply(struct member *m, const st_envelope *cause, const char *code, const char *msg, bool retryable)
{
	st_error e = {.code = sstr(code), .message = sstr(msg), .retryable = retryable};
	char op[256] = "";
	if (cause && cause->op.n && cause->op.n < sizeof op)
		memcpy(op, cause->op.p, cause->op.n), op[cause->op.n] = '\0';
	st_envelope *env = st_envelope_new(addr("session"), addr(m->principal), op[0] ? op : NULL, ST_KIND_ERROR, &e);
	if (cause && cause->id.n)
		env->cause = (st_str){st_arena_strndup(env->arena, cause->id.p, cause->id.n), cause->id.n};
	struct line *l = line_new(env);
	st_envelope_destroy(env);
	if (l) {
		m_enqueue(m, l);
		line_unref(l);
	}
}

/* Before joining: write one error and hang up (Go: writeOne). */
static void refuse(int fd, const char *code, const char *msg)
{
	st_error e = {.code = sstr(code), .message = sstr(msg)};
	st_envelope *env = st_envelope_new(addr("session"), addr(NULL), NULL, ST_KIND_ERROR, &e);
	struct line *l = line_new(env);
	st_envelope_destroy(env);
	if (l) {
		ssize_t w = send(fd, l->p, l->n, MSG_NOSIGNAL | MSG_DONTWAIT);
		(void)w;
		line_unref(l);
	}
}

static void publish_member(st_session *s, const char *principal, const char *client, bool joined)
{
	st_member_event ev = {{sstr(principal), sstr(client)}, joined};
	st_publish(s->sys, st_envelope_new(addr("session"), addr(NULL), NULL, ST_KIND_MEMBER, &ev));
}

static bool principal_taken(const st_session *s, const char *q)
{
	if (s->local[0] && !strcmp(q, s->local))
		return true;
	for (const struct member *x = s->members; x; x = x->next)
		if (x->joined && !strcmp(x->principal, q))
			return true;
	return false;
}

/* p, or p#N with the smallest N >= 2 that neither a member nor the local
 * terminal uses (Go: unique); malloc'd. */
static char *unique_principal(const st_session *s, const char *p, size_t n)
{
	char *q = st_xstrndup(p, n);
	for (int k = 2; principal_taken(s, q); k++) {
		free(q);
		q = st_xmalloc(n + 16);
		snprintf(q, n + 16, "%.*s#%d", (int)n, p, k);
	}
	return q;
}

static void handle_hello(struct member *m, st_envelope *env)
{
	st_session *s = m->s;
	if (env->kind != ST_KIND_HELLO) {
		char msg[128];
		snprintf(msg, sizeof msg, "first envelope must be hello, got %s", st_kind_names[env->kind]);
		refuse(m->fd, "bad_hello", msg);
		member_close(m);
		return;
	}
	const st_hello *h = &env->body.hello;
	if (st_principal_valid(h->principal.p, h->principal.n) < 0) {
		refuse(m->fd, "bad_hello", st_errmsg());
		member_close(m);
		return;
	}
	if (m->timer) {
		st_loop_cancel_timer(s->loop, m->timer);
		m->timer = 0;
	}
	m->principal = unique_principal(s, h->principal.p, h->principal.n);
	m->client = st_xstrndup(h->client.p, h->client.n);
	/* welcome lists the local terminal, then every member including the
	 * newcomer, in join order. */
	size_t n = 2;
	for (struct member *x = s->members; x; x = x->next)
		n += x->joined;
	st_member *list = st_xcalloc(n, sizeof *list);
	size_t k = 0;
	if (s->local[0])
		list[k++] = (st_member){sstr(s->local), sstr("sting/tty")};
	for (struct member *x = s->members; x; x = x->next)
		if (x->joined)
			list[k++] = (st_member){sstr(x->principal), sstr(x->client)};
	list[k++] = (st_member){sstr(m->principal), sstr(m->client)};
	st_welcome w = {sstr(s->name), sstr(s->cwd), list, k, sstr(m->principal)};
	char op[256] = "";
	if (env->op.n && env->op.n < sizeof op)
		memcpy(op, env->op.p, env->op.n), op[env->op.n] = '\0';
	st_envelope *we = st_envelope_new(addr("session"), addr(m->principal), op[0] ? op : NULL, ST_KIND_WELCOME, &w);
	free(list);
	if (env->id.n)
		we->cause = (st_str){st_arena_strndup(we->arena, env->id.p, env->id.n), env->id.n};
	struct line *l = line_new(we);
	st_envelope_destroy(we);
	m->joined = true;
	if (l) {
		m_push(m, l);
		line_unref(l);
	}
	publish_member(s, m->principal, m->client, true);
}

static void handle_line(struct member *m, const char *p, size_t n)
{
	st_session *s = m->s;
	st_envelope *env = st_xcalloc(1, sizeof *env);
	if (st_envelope_decode(p, n, env) < 0) {
		char msg[512];
		snprintf(msg, sizeof msg, "%s", st_errmsg());
		free(env);
		if (!m->joined) {
			refuse(m->fd, "bad_hello", msg);
			member_close(m);
			return;
		}
		m_reply(m, NULL, "bad_envelope", msg, false);
		return;
	}
	if (!m->joined) {
		handle_hello(m, env);
		st_envelope_destroy(env);
		return;
	}
	if (!inbound(env->kind)) {
		char msg[128];
		snprintf(msg, sizeof msg, "members may not submit %s", st_kind_names[env->kind]);
		m_reply(m, env, "denied", msg, false);
		st_envelope_destroy(env);
		return;
	}
	/* Principal and sender come from the authenticated connection. */
	size_t pn = strlen(m->principal);
	char *pr = st_arena_strndup(env->arena, m->principal, pn);
	env->principal = (st_str){pr, pn};
	env->from = (st_address){{pr, pn}, 0};
	if (!env->to.actor.n)
		env->to = (st_address){{st_arena_strndup(env->arena, ST_SESSION_DEFAULT_TARGET, 2), 2}, 0};
	st_envelope *copy = st_envelope_clone(env); /* for the reply: st_send consumes env */
	if (st_send(s->sys, env) < 0) {
		const char *err = st_errmsg();
		char msg[512];
		snprintf(msg, sizeof msg, "%s", err);
		if (!strncmp(msg, "full", 4))
			m_reply(m, copy, "full", msg, true);
		else if (!strncmp(msg, "stale", 5))
			; /* the actor system already sent error{stale} */
		else if (!strncmp(msg, "no actor", 8))
			m_reply(m, copy, "no_actor", msg, false);
		else
			m_reply(m, copy, "rejected", msg, false);
	}
	st_envelope_destroy(copy);
}

static void m_read(struct member *m)
{
	char buf[READ_CHUNK];
	ssize_t r = recv(m->fd, buf, sizeof buf, MSG_DONTWAIT);
	if (r < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	if (r <= 0) {
		member_close(m);
		return;
	}
	const char *p = buf;
	size_t n = (size_t)r;
	while (n && m->fd >= 0) {
		const char *nl = memchr(p, '\n', n);
		size_t take = nl ? (size_t)(nl - p) + 1 : n;
		if (m->skipping) {
			if (nl) {
				m->skipping = false;
				char msg[64];
				snprintf(msg, sizeof msg, "session: line longer than %u bytes", ST_MAX_LINE);
				if (!m->joined) {
					refuse(m->fd, "bad_hello", msg);
					member_close(m);
					return;
				}
				m_reply(m, NULL, "bad_envelope", msg, false);
			}
		} else if (m->in.n + take > ST_MAX_LINE + 1) {
			/* Rejected before parsing (spec section 1). */
			st_buf_free(&m->in);
			m->skipping = true;
			continue; /* re-run this chunk in skipping mode */
		} else if (nl) {
			if (m->in.n) {
				st_buf_put(&m->in, p, take);
				handle_line(m, m->in.p, m->in.n);
				if (m->fd >= 0)
					st_buf_free(&m->in);
			} else {
				handle_line(m, p, take);
			}
		} else {
			st_buf_put(&m->in, p, take);
		}
		p += take;
		n -= take;
	}
}

static void m_write(struct member *m)
{
	while (m->qn) {
		struct iovec iov[WRITEV_MAX];
		int cnt = 0;
		for (size_t i = 0; i < m->qn && cnt < WRITEV_MAX; i++) {
			struct line *l = m->q[(m->qhead + i) % m->qcap];
			size_t off = i == 0 ? m->woff : 0;
			iov[cnt++] = (struct iovec){l->p + off, l->n - off};
		}
		struct msghdr mh = {.msg_iov = iov, .msg_iovlen = (size_t)cnt};
		ssize_t w = sendmsg(m->fd, &mh, MSG_NOSIGNAL | MSG_DONTWAIT);
		if (w < 0) {
			if (errno == EAGAIN || errno == EINTR)
				break;
			member_close(m);
			return;
		}
		size_t left = (size_t)w;
		while (left && m->qn) {
			struct line *l = m->q[m->qhead];
			size_t rest = l->n - m->woff;
			if (left < rest) {
				m->woff += left;
				left = 0;
				break;
			}
			left -= rest;
			m->woff = 0;
			line_unref(l);
			m->qhead = (m->qhead + 1) % m->qcap;
			m->qn--;
		}
	}
	if (!m->qn && m->kicked) {
		member_close(m);
		return;
	}
	m_update_events(m);
}

static void on_member(st_loop *l, int fd, uint32_t ev, void *ud)
{
	struct member *m = ud;
	st_session *s = m->s;
	s->busy++;
	if ((ev & ST_EV_WRITE) && m->fd >= 0)
		m_write(m);
	if ((ev & (ST_EV_READ | ST_EV_HUP | ST_EV_ERROR)) && m->fd >= 0 && !m->kicked)
		m_read(m);
	else if ((ev & (ST_EV_HUP | ST_EV_ERROR)) && m->fd >= 0)
		member_close(m);
	s->busy--;
	reap(s);
}

static void on_hello_timeout(st_loop *l, void *ud)
{
	struct member *m = ud;
	m->timer = 0;
	refuse(m->fd, "bad_hello", "session: no hello within 10s");
	member_close(m);
	reap(m->s);
}

/* Closes the connection; the struct is unlinked by the reaper. */
static void member_close(struct member *m)
{
	if (m->fd < 0)
		return;
	st_session *s = m->s;
	st_loop_del_fd(s->loop, m->fd);
	close(m->fd);
	m->fd = -1;
	if (m->timer) {
		st_loop_cancel_timer(s->loop, m->timer);
		m->timer = 0;
	}
	while (m->qn) {
		line_unref(m->q[m->qhead]);
		m->qhead = (m->qhead + 1) % m->qcap;
		m->qn--;
	}
	free(m->q);
	m->q = NULL;
	st_buf_free(&m->in);
	if (m->joined)
		publish_member(s, m->principal, m->client, false);
	free(m->principal);
	free(m->client);
	m->principal = m->client = NULL;
	s->dirty = true;
}

static void reap(st_session *s)
{
	if (s->busy || !s->dirty)
		return;
	s->dirty = false;
	for (struct member **pp = &s->members; *pp;) {
		struct member *x = *pp;
		if (x->fd < 0) {
			*pp = x->next;
			free(x);
			continue;
		}
		pp = &x->next;
	}
}

static void on_accept(st_loop *l, int lfd, uint32_t ev, void *ud)
{
	st_session *s = ud;
	for (;;) {
		int fd = st_accept_cloexec(lfd, true);
		if (fd < 0)
			return;
		uid_t uid;
		pid_t ppid;
		if (st_peer_cred(fd, &uid, &ppid) < 0 || st_session_authorize(uid, s->owner) < 0) {
			refuse(fd, "denied", st_errmsg());
			close(fd);
			continue;
		}
#if defined(__linux__)
		/* SO_PEERPIDFD (Linux >= 6.5) pins the peer: after the /proc check,
		 * a signal-0 probe proves the pid was not reused meanwhile. Older
		 * kernels (ENOPROTOOPT) check the pid alone. Same as Go. */
		int pidfd = -1;
		socklen_t plen = sizeof pidfd;
		if (getsockopt(fd, SOL_SOCKET, 77 /* SO_PEERPIDFD */, &pidfd, &plen) < 0) {
			pidfd = -1;
			if (errno != ENOPROTOOPT) {
				st_seterr("session: SO_PEERPIDFD: %s", strerror(errno));
				refuse(fd, "denied", st_errmsg());
				close(fd);
				continue;
			}
		}
		int ns = st_session_same_userns(ppid);
		if (ns == 0 && pidfd >= 0 && syscall(SYS_pidfd_send_signal, pidfd, 0, NULL, 0) < 0) {
			st_seterr("session: peer pid %d exited before its namespace was verified: %s", (int)ppid,
				  strerror(errno));
			ns = -1;
		}
		if (pidfd >= 0)
			close(pidfd);
		if (ns < 0) {
			refuse(fd, "foreign_namespace", st_errmsg());
			close(fd);
			continue;
		}
#endif
		struct member *m = st_xcalloc(1, sizeof *m);
		m->s = s;
		m->fd = fd;
		m->qcap = s->queue + 2; /* + welcome / slow_consumer notice */
		m->q = st_xcalloc(m->qcap, sizeof *m->q);
		if (st_loop_add_fd(l, fd, ST_EV_READ, on_member, m) < 0) {
			close(fd);
			free(m->q);
			free(m);
			continue;
		}
		m->timer = st_loop_timer(l, ST_SESSION_HELLO_NS, on_hello_timeout, m);
		/* Append: welcome member lists keep join order. */
		struct member **pp = &s->members;
		while (*pp)
			pp = &(*pp)->next;
		*pp = m;
	}
}

static void on_bus(void *ud, const st_envelope *env)
{
	st_session *s = ud;
	struct line *l = NULL;
	s->busy++;
	if (s->overflow) {
		s->overflow = false;
		st_error e = {.code = sstr("overflow"), .message = sstr("session bus subscription overflowed; events were lost"),
			      .retryable = true};
		st_envelope *oe = st_envelope_new(addr("session"), addr(NULL), NULL, ST_KIND_ERROR, &e);
		struct line *ol = line_new(oe);
		st_envelope_destroy(oe);
		for (struct member *m = s->members; m && ol; m = m->next)
			if (m->fd >= 0 && m->joined)
				m_enqueue(m, ol);
		line_unref(ol);
	}
	for (struct member *m = s->members; m; m = m->next) {
		if (m->fd < 0 || !m->joined)
			continue;
		if (!l)
			l = line_new(env); /* encode once, only when someone listens */
		if (!l)
			break;
		m_enqueue(m, l);
	}
	line_unref(l);
	s->busy--;
	reap(s);
}

static void on_bus_overflow(void *ud)
{
	((st_session *)ud)->overflow = true;
}

static int listen_at(const char *path)
{
	char *dir = st_xstrndup(path, strlen(path));
	char *slash = strrchr(dir, '/');
	if (slash && slash != dir) {
		*slash = '\0';
		for (char *c = dir + 1; *c; c++) {
			if (*c != '/')
				continue;
			*c = '\0';
			mkdir(dir, 0700);
			*c = '/';
		}
		mkdir(dir, 0700);
		struct stat st;
		if (lstat(dir, &st) < 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 077)) {
			st_seterr("session: socket directory %s must be a directory owned by uid %u with mode 0700", dir,
				  (unsigned)getuid());
			free(dir);
			return -1;
		}
	}
	free(dir);
	struct sockaddr_un sa = {.sun_family = AF_UNIX};
	if (strlen(path) >= sizeof sa.sun_path) {
		st_seterr("session: socket path too long: %s", path);
		return -1;
	}
	strcpy(sa.sun_path, path);
	struct stat st;
	if (lstat(path, &st) == 0) {
		int probe = st_socket_cloexec(AF_UNIX, SOCK_STREAM, 0, false);
		if (probe >= 0 && connect(probe, (struct sockaddr *)&sa, sizeof sa) == 0) {
			close(probe);
			st_seterr("session: %s is already being served", path);
			return -1;
		}
		if (probe >= 0)
			close(probe);
		if (unlink(path) < 0) {
			st_seterr("session: %s: %s", path, strerror(errno));
			return -1;
		}
	}
	int fd = st_socket_cloexec(AF_UNIX, SOCK_STREAM, 0, true);
	if (fd < 0 || bind(fd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(fd, 64) < 0) {
		st_seterr("session: listen %s: %s", path, strerror(errno));
		if (fd >= 0)
			close(fd);
		return -1;
	}
	return fd;
}

st_session *st_session_serve(st_system *sys, const char *path, const char *session, const char *cwd,
			     const char *local, size_t queue)
{
	int fd = listen_at(path);
	if (fd < 0)
		return NULL;
	st_session *s = st_xcalloc(1, sizeof *s);
	s->sys = sys;
	s->loop = st_system_loop(sys);
	s->lfd = fd;
	s->path = st_xstrndup(path, strlen(path));
	s->name = st_xstrndup(session, strlen(session));
	s->cwd = st_xstrndup(cwd, strlen(cwd));
	s->local = st_xstrndup(local ? local : "", local ? strlen(local) : 0);
	s->owner = getuid();
	s->queue = queue ? queue : ST_SESSION_QUEUE;
	if (st_loop_add_fd(s->loop, fd, ST_EV_READ, on_accept, s) < 0) {
		close(fd);
		unlink(path);
		free(s->path);
		free(s->name);
		free(s->cwd);
		free(s->local);
		free(s);
		return NULL;
	}
	/* The bus queue matches one member queue: the session drains it every
	 * loop pass, members absorb bursts in their own queues. */
	s->sub = st_subscribe(sys, s->queue, on_bus, on_bus_overflow, s);
	return s;
}

size_t st_session_member_count(const st_session *s)
{
	size_t n = 0;
	for (const struct member *m = s->members; m; m = m->next)
		n += m->fd >= 0 && m->joined;
	return n;
}

void st_session_close(st_session *s)
{
	if (!s)
		return;
	st_unsubscribe(s->sys, s->sub);
	st_loop_del_fd(s->loop, s->lfd);
	close(s->lfd);
	unlink(s->path);
	s->busy++;
	for (struct member *m = s->members; m; m = m->next)
		member_close(m);
	s->busy--;
	while (s->members) {
		struct member *m = s->members;
		s->members = m->next;
		free(m);
	}
	free(s->path);
	free(s->name);
	free(s->cwd);
	free(s->local);
	free(s);
}

/* ---- client ---- */

struct st_client {
	st_loop *loop;
	int fd;
	st_client_fn fn;
	void *ud;
	st_buf in, out;
	bool skipping;
	bool in_cb, close_req;
};

static void client_finish(st_client *c)
{
	if (c->fd >= 0) {
		st_loop_del_fd(c->loop, c->fd);
		close(c->fd);
	}
	st_buf_free(&c->in);
	st_buf_free(&c->out);
	free(c);
}

static void client_gone(st_client *c, const char *why)
{
	if (c->fd < 0)
		return;
	st_loop_del_fd(c->loop, c->fd);
	close(c->fd);
	c->fd = -1;
	st_seterr("%s", why);
	c->in_cb = true;
	c->fn(c->ud, NULL);
	c->in_cb = false;
}

static void client_deliver(st_client *c, const char *p, size_t n)
{
	st_envelope env;
	memset(&env, 0, sizeof env);
	if (st_envelope_decode(p, n, &env) < 0)
		return; /* the server only sends what it encoded; skip garbage */
	c->in_cb = true;
	c->fn(c->ud, &env);
	c->in_cb = false;
	st_envelope_free(&env);
}

static void client_read(st_client *c)
{
	char buf[READ_CHUNK];
	ssize_t r = recv(c->fd, buf, sizeof buf, MSG_DONTWAIT);
	if (r < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	if (r <= 0) {
		client_gone(c, r == 0 ? "session: connection closed" : strerror(errno));
		return;
	}
	const char *p = buf;
	size_t n = (size_t)r;
	while (n && c->fd >= 0 && !c->close_req) {
		const char *nl = memchr(p, '\n', n);
		size_t take = nl ? (size_t)(nl - p) + 1 : n;
		if (c->skipping) {
			if (nl)
				c->skipping = false;
		} else if (c->in.n + take > ST_MAX_LINE + 1) {
			st_buf_free(&c->in);
			c->skipping = true;
			continue;
		} else if (nl) {
			if (c->in.n) {
				st_buf_put(&c->in, p, take);
				client_deliver(c, c->in.p, c->in.n);
				st_buf_free(&c->in);
			} else {
				client_deliver(c, p, take);
			}
		} else {
			st_buf_put(&c->in, p, take);
		}
		p += take;
		n -= take;
	}
}

static void client_flush(st_client *c)
{
	while (c->out.n && c->fd >= 0) {
		ssize_t w = send(c->fd, c->out.p, c->out.n, MSG_NOSIGNAL | MSG_DONTWAIT);
		if (w < 0) {
			if (errno == EAGAIN || errno == EINTR)
				break;
			client_gone(c, strerror(errno));
			return;
		}
		memmove(c->out.p, c->out.p + w, c->out.n - (size_t)w);
		c->out.n -= (size_t)w;
	}
	if (c->fd >= 0)
		st_loop_mod_fd(c->loop, c->fd, ST_EV_READ | (c->out.n ? ST_EV_WRITE : 0));
}

static void on_client(st_loop *l, int fd, uint32_t ev, void *ud)
{
	st_client *c = ud;
	if (ev & ST_EV_WRITE)
		client_flush(c);
	if (c->fd >= 0 && (ev & (ST_EV_READ | ST_EV_HUP | ST_EV_ERROR)))
		client_read(c);
	if (c->close_req)
		client_finish(c);
}

/* Blocking read of exactly one line with a deadline (handshake only): data
 * is peeked and consumed only up to the newline, so everything after the
 * welcome stays in the socket for the loop. */
static int read_line_blocking(int fd, st_buf *b, int64_t deadline)
{
	char buf[4096];
	for (;;) {
		ssize_t r = recv(fd, buf, sizeof buf, MSG_PEEK | MSG_DONTWAIT);
		if (r == 0) {
			st_seterr("session: handshake: connection closed");
			return -1;
		}
		if (r > 0) {
			char *nl = memchr(buf, '\n', (size_t)r);
			size_t take = nl ? (size_t)(nl - buf) + 1 : (size_t)r;
			ssize_t got = recv(fd, buf, take, 0);
			if (got != (ssize_t)take) {
				st_seterr("session: handshake: %s", strerror(errno));
				return -1;
			}
			st_buf_put(b, buf, take);
			if (nl)
				return (int)b->n;
			if (b->n > ST_MAX_LINE) {
				st_seterr("session: handshake line too long");
				return -1;
			}
			continue;
		}
		if (errno != EAGAIN && errno != EINTR) {
			st_seterr("session: handshake: %s", strerror(errno));
			return -1;
		}
		int64_t left = deadline - st_mono_ns();
		if (left <= 0) {
			st_seterr("session: handshake: timeout");
			return -1;
		}
		struct pollfd pfd = {fd, POLLIN, 0};
		if (poll(&pfd, 1, (int)(left / 1000000) + 1) < 0 && errno != EINTR) {
			st_seterr("session: poll: %s", strerror(errno));
			return -1;
		}
	}
}

st_client *st_client_dial(st_loop *loop, const char *path, const st_hello *hello, st_envelope **welcome,
			  st_client_fn fn, void *ud)
{
	struct sockaddr_un sa = {.sun_family = AF_UNIX};
	if (strlen(path) >= sizeof sa.sun_path) {
		st_seterr("session: socket path too long: %s", path);
		return NULL;
	}
	strcpy(sa.sun_path, path);
	int fd = st_socket_cloexec(AF_UNIX, SOCK_STREAM, 0, false);
	if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0) {
		st_seterr("session: connect %s: %s", path, strerror(errno));
		if (fd >= 0)
			close(fd);
		return NULL;
	}
	st_hello h = *hello;
	if (!h.version.n)
		h.version = sstr(ST_SESSION_VERSION);
	char pr[512];
	snprintf(pr, sizeof pr, "%.*s", (int)h.principal.n, h.principal.p);
	st_envelope *he = st_envelope_new(addr(pr), addr("session"), NULL, ST_KIND_HELLO, &h);
	st_buf b = {0};
	int rc = st_envelope_encode(he, &b);
	st_envelope_destroy(he);
	if (rc < 0) {
		st_seterr("session: hello: %s", st_errmsg());
		st_buf_free(&b);
		close(fd);
		return NULL;
	}
	/* A refusing server answers before reading hello and may already have
	 * closed: on EPIPE still read its reply (it says why). */
	int send_err = send(fd, b.p, b.n, MSG_NOSIGNAL) == (ssize_t)b.n ? 0 : errno;
	st_buf_reset(&b);
	int len = read_line_blocking(fd, &b, st_mono_ns() + ST_SESSION_HELLO_NS);
	if (len < 0) {
		if (send_err)
			st_seterr("session: hello: %s", strerror(send_err));
		st_buf_free(&b);
		close(fd);
		return NULL;
	}
	st_envelope *w = st_xcalloc(1, sizeof *w);
	if (st_envelope_decode(b.p, (size_t)len, w) < 0) {
		char msg[512];
		snprintf(msg, sizeof msg, "%s", st_errmsg());
		st_seterr("session: handshake: %s", msg);
		free(w);
		st_buf_free(&b);
		close(fd);
		return NULL;
	}
	if (w->kind != ST_KIND_WELCOME) {
		if (w->kind == ST_KIND_ERROR)
			st_seterr("session: refused: %.*s: %.*s", (int)w->body.error.code.n, w->body.error.code.p,
				  (int)w->body.error.message.n, w->body.error.message.p);
		else
			st_seterr("session: handshake: unexpected %s", st_kind_names[w->kind]);
		st_envelope_destroy(w);
		st_buf_free(&b);
		close(fd);
		return NULL;
	}
	st_client *c = st_xcalloc(1, sizeof *c);
	c->loop = loop;
	c->fd = fd;
	c->fn = fn;
	c->ud = ud;
	st_buf_free(&b);
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	if (st_loop_add_fd(loop, fd, ST_EV_READ, on_client, c) < 0) {
		st_envelope_destroy(w);
		close(fd);
		free(c);
		return NULL;
	}
	*welcome = w;
	return c;
}

int st_client_send(st_client *c, st_envelope *env)
{
	if (c->fd < 0) {
		st_envelope_destroy(env);
		st_seterr("session: not connected");
		return -1;
	}
	if (c->out.n > CLIENT_OUT_MAX) {
		st_envelope_destroy(env);
		st_seterr("session: outbound buffer full");
		return -1;
	}
	int rc = st_envelope_encode(env, &c->out);
	st_envelope_destroy(env);
	if (rc < 0)
		return -1;
	client_flush(c);
	return c->fd >= 0 ? 0 : -1;
}

void st_client_close(st_client *c)
{
	if (!c)
		return;
	if (c->in_cb) {
		c->close_req = true;
		return;
	}
	client_finish(c);
}
