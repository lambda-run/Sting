/* loop.c - single-threaded event loop (include/sting/loop.h).
 *
 * epoll (level-triggered) for fds, a binary min-heap for timers, a FIFO of
 * deferred tasks, a mutex-protected list of posted tasks woken through an
 * eventfd, and pidfd_open(2) for child exits (or, for processes a sandbox
 * init started, the status descriptor they were registered with).
 */
#include "sting/loop.h"
#include "sting/base.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <poll.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef P_PIDFD
#define P_PIDFD 3
#endif

struct fdreg {
	st_fd_cb cb;
	void *ud;
	uint32_t gen; /* matches the epoll data; stale events are dropped */
};

struct timer {
	int64_t when;
	uint64_t id;
	st_timer_cb cb;
	void *ud;
};

struct task {
	st_task_cb cb;
	void *ud;
};

struct tasks {
	struct task *v;
	size_t n, cap;
};

struct child {
	st_loop *loop;
	int pid;
	int pidfd;
	st_child_cb cb;
	void *ud;
};

struct st_loop {
	int ep;
	int wakefd;
	bool stop;
	uint32_t gen;
	struct fdreg **fds; /* indexed by fd */
	size_t nfds;
	struct timer *heap;
	size_t nheap, capheap;
	uint64_t next_timer;
	struct tasks defers;
	struct tasks running; /* defers being run this iteration */
	pthread_mutex_t mu;
	struct tasks posted; /* guarded by mu */
};

static void tasks_push(struct tasks *t, st_task_cb cb, void *ud)
{
	if (t->n == t->cap) {
		t->cap = t->cap ? t->cap * 2 : 8;
		t->v = st_xrealloc(t->v, t->cap * sizeof *t->v);
	}
	t->v[t->n++] = (struct task){cb, ud};
}

static void wake_read(st_loop *l, int fd, uint32_t ev, void *ud)
{
	uint64_t v;
	while (read(fd, &v, sizeof v) == (ssize_t)sizeof v)
		;
	pthread_mutex_lock(&l->mu);
	struct tasks got = l->posted;
	l->posted = (struct tasks){0};
	pthread_mutex_unlock(&l->mu);
	for (size_t i = 0; i < got.n; i++)
		got.v[i].cb(l, got.v[i].ud);
	free(got.v);
}

st_loop *st_loop_new(void)
{
	st_loop *l = st_xcalloc(1, sizeof *l);
	l->ep = epoll_create1(EPOLL_CLOEXEC);
	if (l->ep < 0)
		st_die("epoll_create1: %s", strerror(errno));
	l->wakefd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	if (l->wakefd < 0)
		st_die("eventfd: %s", strerror(errno));
	pthread_mutex_init(&l->mu, NULL);
	if (st_loop_add_fd(l, l->wakefd, ST_EV_READ, wake_read, NULL) < 0)
		st_die("loop: %s", st_errmsg());
	return l;
}

static void child_ready(st_loop *l, int fd, uint32_t events, void *ud);
static void status_ready(st_loop *l, int fd, uint32_t events, void *ud);
static void reg_drop(pid_t pid);

void st_loop_free(st_loop *l)
{
	if (!l)
		return;
	for (size_t i = 0; i < l->nfds; i++) {
		/* Child watches still pending: close the pidfd, drop the watch
		 * (no callback; the loop is going away). */
		if (l->fds[i] && l->fds[i]->cb == child_ready) {
			close((int)i);
			free(l->fds[i]->ud);
		}
		if (l->fds[i] && l->fds[i]->cb == status_ready) {
			reg_drop(((struct child *)l->fds[i]->ud)->pid);
			free(l->fds[i]->ud);
		}
		free(l->fds[i]);
	}
	free(l->fds);
	free(l->heap);
	free(l->defers.v);
	free(l->running.v);
	free(l->posted.v);
	pthread_mutex_destroy(&l->mu);
	close(l->wakefd);
	close(l->ep);
	free(l);
}

/* ---- fds ---- */

static uint64_t ev_data(int fd, uint32_t gen)
{
	return (uint64_t)gen << 32 | (uint32_t)fd;
}

int st_loop_add_fd(st_loop *l, int fd, uint32_t events, st_fd_cb cb, void *ud)
{
	if (fd < 0) {
		st_seterr("loop: bad fd %d", fd);
		return -1;
	}
	if ((size_t)fd >= l->nfds) {
		size_t n = l->nfds ? l->nfds : 16;
		while (n <= (size_t)fd)
			n *= 2;
		l->fds = st_xrealloc(l->fds, n * sizeof *l->fds);
		memset(l->fds + l->nfds, 0, (n - l->nfds) * sizeof *l->fds);
		l->nfds = n;
	}
	if (l->fds[fd]) {
		st_seterr("loop: fd %d already registered", fd);
		return -1;
	}
	struct fdreg *r = st_xmalloc(sizeof *r);
	r->cb = cb;
	r->ud = ud;
	r->gen = ++l->gen;
	struct epoll_event ev = {.events = events, .data.u64 = ev_data(fd, r->gen)};
	if (epoll_ctl(l->ep, EPOLL_CTL_ADD, fd, &ev) < 0) {
		st_seterr("epoll_ctl add fd %d: %s", fd, strerror(errno));
		free(r);
		return -1;
	}
	l->fds[fd] = r;
	return 0;
}

int st_loop_mod_fd(st_loop *l, int fd, uint32_t events)
{
	if (fd < 0 || (size_t)fd >= l->nfds || !l->fds[fd]) {
		st_seterr("loop: fd %d not registered", fd);
		return -1;
	}
	struct epoll_event ev = {.events = events, .data.u64 = ev_data(fd, l->fds[fd]->gen)};
	if (epoll_ctl(l->ep, EPOLL_CTL_MOD, fd, &ev) < 0) {
		st_seterr("epoll_ctl mod fd %d: %s", fd, strerror(errno));
		return -1;
	}
	return 0;
}

void st_loop_del_fd(st_loop *l, int fd)
{
	if (fd < 0 || (size_t)fd >= l->nfds || !l->fds[fd])
		return;
	epoll_ctl(l->ep, EPOLL_CTL_DEL, fd, NULL);
	free(l->fds[fd]);
	l->fds[fd] = NULL;
}

/* ---- timers: min-heap ordered by (when, id) ---- */

static bool timer_less(const struct timer *a, const struct timer *b)
{
	return a->when < b->when || (a->when == b->when && a->id < b->id);
}

static void heap_up(st_loop *l, size_t i)
{
	while (i > 0) {
		size_t p = (i - 1) / 2;
		if (!timer_less(&l->heap[i], &l->heap[p]))
			break;
		struct timer t = l->heap[i];
		l->heap[i] = l->heap[p];
		l->heap[p] = t;
		i = p;
	}
}

static void heap_down(st_loop *l, size_t i)
{
	for (;;) {
		size_t c = 2 * i + 1;
		if (c >= l->nheap)
			break;
		if (c + 1 < l->nheap && timer_less(&l->heap[c + 1], &l->heap[c]))
			c++;
		if (!timer_less(&l->heap[c], &l->heap[i]))
			break;
		struct timer t = l->heap[i];
		l->heap[i] = l->heap[c];
		l->heap[c] = t;
		i = c;
	}
}

static void heap_remove(st_loop *l, size_t i)
{
	l->nheap--;
	if (i == l->nheap)
		return;
	l->heap[i] = l->heap[l->nheap];
	heap_down(l, i);
	heap_up(l, i);
}

uint64_t st_loop_timer(st_loop *l, int64_t after_ns, st_timer_cb cb, void *ud)
{
	if (l->nheap == l->capheap) {
		l->capheap = l->capheap ? l->capheap * 2 : 8;
		l->heap = st_xrealloc(l->heap, l->capheap * sizeof *l->heap);
	}
	if (after_ns < 0)
		after_ns = 0;
	uint64_t id = ++l->next_timer;
	l->heap[l->nheap] = (struct timer){st_mono_ns() + after_ns, id, cb, ud};
	heap_up(l, l->nheap++);
	return id;
}

void st_loop_cancel_timer(st_loop *l, uint64_t id)
{
	/* Linear scan: live timers number in the tens. */
	for (size_t i = 0; i < l->nheap; i++) {
		if (l->heap[i].id == id) {
			heap_remove(l, i);
			return;
		}
	}
}

/* ---- tasks ---- */

void st_loop_defer(st_loop *l, st_task_cb cb, void *ud)
{
	tasks_push(&l->defers, cb, ud);
}

void st_loop_post(st_loop *l, st_task_cb cb, void *ud)
{
	pthread_mutex_lock(&l->mu);
	tasks_push(&l->posted, cb, ud);
	pthread_mutex_unlock(&l->mu);
	uint64_t one = 1;
	ssize_t r = write(l->wakefd, &one, sizeof one);
	(void)r; /* EAGAIN means the counter is already non-zero: still woken */
}

/* ---- children ---- */

/* Processes that are not this process's children: pid -> the descriptor
 * their wait status arrives on. */
static pthread_mutex_t reg_mu = PTHREAD_MUTEX_INITIALIZER;
static struct reg {
	pid_t pid;
	int fd;
} *regs;
static size_t nregs, capregs;

void st_child_register(pid_t pid, int status_fd)
{
	pthread_mutex_lock(&reg_mu);
	if (nregs == capregs) {
		capregs = capregs ? 2 * capregs : 8;
		regs = st_xrealloc(regs, capregs * sizeof *regs);
	}
	regs[nregs++] = (struct reg){pid, status_fd};
	pthread_mutex_unlock(&reg_mu);
}

size_t st_child_pending(void)
{
	pthread_mutex_lock(&reg_mu);
	size_t n = nregs;
	pthread_mutex_unlock(&reg_mu);
	return n;
}

/* The status fd of a registered pid, or -1. */
static int reg_fd(pid_t pid)
{
	int fd = -1;
	pthread_mutex_lock(&reg_mu);
	for (size_t i = 0; i < nregs && fd < 0; i++)
		if (regs[i].pid == pid)
			fd = regs[i].fd;
	pthread_mutex_unlock(&reg_mu);
	return fd;
}

/* Forgets pid and closes its status fd. */
static void reg_drop(pid_t pid)
{
	pthread_mutex_lock(&reg_mu);
	for (size_t i = 0; i < nregs; i++) {
		if (regs[i].pid == pid) {
			close(regs[i].fd);
			regs[i] = regs[--nregs];
			break;
		}
	}
	pthread_mutex_unlock(&reg_mu);
}

/* The raw wait status a status fd delivers; EOF without one means the
 * process died with its sandbox (SIGKILL). */
static int read_status(int fd)
{
	int ws;
	ssize_t n;
	do
		n = read(fd, &ws, sizeof ws);
	while (n < 0 && errno == EINTR);
	return n == (ssize_t)sizeof ws ? ws : SIGKILL;
}

pid_t st_wait_child(pid_t pid, int *ws, int options)
{
	int fd = reg_fd(pid), st;
	if (fd < 0) {
		pid_t r;
		while ((r = waitpid(pid, ws ? ws : &st, options)) < 0 && errno == EINTR) {
		}
		return r;
	}
	if (options & WNOHANG) {
		struct pollfd p = {fd, POLLIN, 0};
		if (poll(&p, 1, 0) == 0)
			return 0;
	}
	st = read_status(fd);
	reg_drop(pid);
	if (ws)
		*ws = st;
	return pid;
}

static int shell_status(int ws)
{
	return WIFEXITED(ws) ? WEXITSTATUS(ws) : 128 + WTERMSIG(ws);
}

static void status_ready(st_loop *l, int fd, uint32_t events, void *ud)
{
	struct child *c = ud;
	int ws = read_status(fd);
	st_loop_del_fd(l, fd);
	reg_drop(c->pid);
	st_child_cb cb = c->cb;
	void *cud = c->ud;
	int pid = c->pid;
	free(c);
	cb(l, pid, shell_status(ws), cud);
}

static void child_ready(st_loop *l, int fd, uint32_t events, void *ud)
{
	struct child *c = ud;
	siginfo_t si;
	memset(&si, 0, sizeof si);
	if (waitid((idtype_t)P_PIDFD, (id_t)c->pidfd, &si, WEXITED | WNOHANG) < 0) {
		if (errno == EINTR)
			return;
		/* ECHILD: reaped elsewhere; report an unknown status once. */
		si.si_pid = c->pid;
		si.si_code = CLD_EXITED;
		si.si_status = 255;
	}
	if (si.si_pid == 0)
		return; /* spurious wake: not yet exited */
	int status = si.si_code == CLD_EXITED ? si.si_status : 128 + si.si_status;
	st_loop_del_fd(l, c->pidfd);
	close(c->pidfd);
	st_child_cb cb = c->cb;
	void *cud = c->ud;
	int pid = c->pid;
	free(c);
	cb(l, pid, status, cud);
}

int st_loop_watch_child(st_loop *l, int pid, st_child_cb cb, void *ud)
{
	int fd = reg_fd(pid);
	if (fd >= 0) {
		struct child *c = st_xmalloc(sizeof *c);
		*c = (struct child){l, pid, -1, cb, ud};
		if (st_loop_add_fd(l, fd, ST_EV_READ, status_ready, c) < 0) {
			free(c);
			return -1;
		}
		return 0;
	}
	fd = (int)syscall(SYS_pidfd_open, pid, 0);
	if (fd < 0) {
		st_seterr("pidfd_open %d: %s", pid, strerror(errno));
		return -1;
	}
	struct child *c = st_xmalloc(sizeof *c);
	*c = (struct child){l, pid, fd, cb, ud};
	if (st_loop_add_fd(l, fd, ST_EV_READ, child_ready, c) < 0) {
		close(fd);
		free(c);
		return -1;
	}
	return 0;
}

/* ---- run ---- */

static int next_timeout_ms(st_loop *l)
{
	if (l->defers.n)
		return 0;
	if (!l->nheap)
		return -1;
	int64_t d = l->heap[0].when - st_mono_ns();
	if (d <= 0)
		return 0;
	int64_t ms = (d + 999999) / 1000000; /* round up: never fire early */
	return ms > 1 << 30 ? 1 << 30 : (int)ms;
}

static void run_timers(st_loop *l)
{
	int64_t now = st_mono_ns();
	/* Only timers due now; timers added by callbacks wait for the next pass. */
	uint64_t limit = l->next_timer;
	while (l->nheap && l->heap[0].when <= now && !l->stop) {
		struct timer t = l->heap[0];
		if (t.id > limit)
			break;
		heap_remove(l, 0);
		t.cb(l, t.ud);
	}
}

static void run_defers(st_loop *l)
{
	struct tasks t = l->defers;
	l->defers = l->running;
	l->defers.n = 0;
	l->running = t;
	for (size_t i = 0; i < t.n; i++)
		t.v[i].cb(l, t.v[i].ud);
	l->running.n = 0;
}

int st_loop_run(st_loop *l)
{
	struct epoll_event evs[64];
	while (!l->stop) {
		int n = epoll_wait(l->ep, evs, (int)ST_ARRAY_LEN(evs), next_timeout_ms(l));
		if (n < 0) {
			if (errno == EINTR)
				continue;
			st_seterr("epoll_wait: %s", strerror(errno));
			l->stop = false;
			return -1;
		}
		for (int i = 0; i < n && !l->stop; i++) {
			int fd = (int)(uint32_t)evs[i].data.u64;
			uint32_t gen = (uint32_t)(evs[i].data.u64 >> 32);
			if ((size_t)fd >= l->nfds || !l->fds[fd] || l->fds[fd]->gen != gen)
				continue; /* removed (or replaced) earlier in this batch */
			struct fdreg *r = l->fds[fd];
			r->cb(l, fd, evs[i].events, r->ud);
		}
		if (!l->stop)
			run_timers(l);
		if (!l->stop)
			run_defers(l);
	}
	l->stop = false;
	return 0;
}

void st_loop_stop(st_loop *l)
{
	l->stop = true;
}
