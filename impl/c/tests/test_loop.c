/* test_loop.c - event loop: timers, fds, defers, posts, child exits. */
#include "sting/base.h"
#include "sting/loop.h"

#include <pthread.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int failures;
#define CHECK(c)                                                                  \
	do {                                                                      \
		if (!(c)) {                                                       \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                               \
		}                                                                 \
	} while (0)

/* ---- timers fire in deadline order, cancel works, never early ---- */
static char order[16];
static size_t norder;
static int64_t t0;
static int64_t fired_at[4];

static void tmark(st_loop *l, void *ud)
{
	char c = (char)(intptr_t)ud;
	order[norder++] = c;
	fired_at[c - 'a'] = st_mono_ns() - t0;
	if (c == 'c')
		st_loop_stop(l);
}

static void test_timers(void)
{
	st_loop *l = st_loop_new();
	norder = 0;
	t0 = st_mono_ns();
	st_loop_timer(l, 30 * 1000000, tmark, (void *)(intptr_t)'c');
	st_loop_timer(l, 10 * 1000000, tmark, (void *)(intptr_t)'a');
	uint64_t d = st_loop_timer(l, 5 * 1000000, tmark, (void *)(intptr_t)'d');
	st_loop_timer(l, 20 * 1000000, tmark, (void *)(intptr_t)'b');
	st_loop_cancel_timer(l, d);
	st_loop_cancel_timer(l, 9999); /* unknown id: no-op */
	CHECK(st_loop_run(l) == 0);
	CHECK(norder == 3 && memcmp(order, "abc", 3) == 0);
	CHECK(fired_at[0] >= 10 * 1000000);
	CHECK(fired_at[1] >= 20 * 1000000);
	CHECK(fired_at[2] >= 30 * 1000000);
	st_loop_free(l);
}

/* ---- many timers with equal deadlines keep insertion order ---- */
static int seq[100], nseq;
static void tseq(st_loop *l, void *ud)
{
	seq[nseq++] = (int)(intptr_t)ud;
	if (nseq == 100)
		st_loop_stop(l);
}

static void test_timer_fifo(void)
{
	st_loop *l = st_loop_new();
	nseq = 0;
	for (int i = 0; i < 100; i++)
		st_loop_timer(l, 0, tseq, (void *)(intptr_t)i);
	CHECK(st_loop_run(l) == 0);
	int ok = 1;
	for (int i = 0; i < 100; i++)
		ok &= seq[i] == i;
	CHECK(ok);
	st_loop_free(l);
}

/* ---- fds: readable pipe, removal of another fd inside the same batch ---- */
struct fdt {
	int a[2], b[2];
	int hits_a, hits_b;
};

static void on_a(st_loop *l, int fd, uint32_t ev, void *ud)
{
	struct fdt *t = ud;
	char buf[8];
	CHECK(ev & ST_EV_READ);
	CHECK(read(fd, buf, sizeof buf) == 1);
	t->hits_a++;
	/* b is also readable in this batch; removing it must suppress its callback. */
	st_loop_del_fd(l, t->b[0]);
	st_loop_stop(l);
}

static void on_b(st_loop *l, int fd, uint32_t ev, void *ud)
{
	struct fdt *t = ud;
	char buf[8];
	CHECK(read(fd, buf, sizeof buf) == 1);
	t->hits_b++;
	st_loop_del_fd(l, t->a[0]);
	st_loop_stop(l);
}

static void test_fds(void)
{
	st_loop *l = st_loop_new();
	struct fdt t = {0};
	CHECK(pipe(t.a) == 0 && pipe(t.b) == 0);
	CHECK(st_loop_add_fd(l, t.a[0], ST_EV_READ, on_a, &t) == 0);
	CHECK(st_loop_add_fd(l, t.b[0], ST_EV_READ, on_b, &t) == 0);
	CHECK(st_loop_add_fd(l, t.b[0], ST_EV_READ, on_b, &t) == -1); /* duplicate */
	CHECK(write(t.a[1], "x", 1) == 1 && write(t.b[1], "y", 1) == 1);
	CHECK(st_loop_run(l) == 0);
	CHECK(t.hits_a + t.hits_b == 1);
	CHECK(st_loop_mod_fd(l, 1000, ST_EV_READ) == -1);
	for (int i = 0; i < 2; i++) {
		st_loop_del_fd(l, t.a[i]);
		st_loop_del_fd(l, t.b[i]);
		close(t.a[i]);
		close(t.b[i]);
	}
	st_loop_free(l);
}

/* ---- writable + mod_fd ---- */
static int wr_hits;
static void on_w(st_loop *l, int fd, uint32_t ev, void *ud)
{
	CHECK(ev & ST_EV_WRITE);
	wr_hits++;
	st_loop_mod_fd(l, fd, 0); /* stop asking: no busy loop afterwards */
	st_loop_stop(l);
}

static void test_mod(void)
{
	st_loop *l = st_loop_new();
	int p[2];
	CHECK(pipe(p) == 0);
	CHECK(st_loop_add_fd(l, p[1], 0, on_w, NULL) == 0);
	CHECK(st_loop_mod_fd(l, p[1], ST_EV_WRITE) == 0);
	wr_hits = 0;
	CHECK(st_loop_run(l) == 0);
	CHECK(wr_hits == 1);
	st_loop_del_fd(l, p[1]);
	close(p[0]);
	close(p[1]);
	st_loop_free(l);
}

/* ---- defer: FIFO, and defers queued while running run on the next pass ---- */
static char dlog[16];
static size_t ndlog;
static void d2(st_loop *l, void *ud)
{
	dlog[ndlog++] = '2';
	st_loop_stop(l);
}
static void d1(st_loop *l, void *ud)
{
	dlog[ndlog++] = (char)(intptr_t)ud;
	if (ud == (void *)(intptr_t)'1')
		st_loop_defer(l, d2, NULL);
}

static void test_defer(void)
{
	st_loop *l = st_loop_new();
	ndlog = 0;
	st_loop_defer(l, d1, (void *)(intptr_t)'1');
	st_loop_defer(l, d1, (void *)(intptr_t)'x');
	CHECK(st_loop_run(l) == 0);
	CHECK(ndlog == 3 && memcmp(dlog, "1x2", 3) == 0);
	st_loop_free(l);
}

/* ---- post from other threads: every task arrives exactly once ---- */
#define NTHREADS 4
#define NPOSTS 2000
static int posted_count;
static st_loop *post_loop;
static void on_post(st_loop *l, void *ud)
{
	if (++posted_count == NTHREADS * NPOSTS)
		st_loop_stop(l);
}
static void *poster(void *arg)
{
	for (int i = 0; i < NPOSTS; i++)
		st_loop_post(post_loop, on_post, NULL);
	return NULL;
}

static void test_post(void)
{
	post_loop = st_loop_new();
	posted_count = 0;
	pthread_t th[NTHREADS];
	for (int i = 0; i < NTHREADS; i++)
		pthread_create(&th[i], NULL, poster, NULL);
	CHECK(st_loop_run(post_loop) == 0);
	for (int i = 0; i < NTHREADS; i++)
		pthread_join(th[i], NULL);
	CHECK(posted_count == NTHREADS * NPOSTS);
	st_loop_free(post_loop);
}

/* A saturated wake channel must still deliver every queued task. */
static void test_post_saturated(void)
{
	post_loop = st_loop_new();
	posted_count = 0;
	pthread_t th[NTHREADS];
	for (int i = 0; i < NTHREADS; i++)
		CHECK(pthread_create(&th[i], NULL, poster, NULL) == 0);
	for (int i = 0; i < NTHREADS; i++)
		CHECK(pthread_join(th[i], NULL) == 0);
	CHECK(st_loop_run(post_loop) == 0);
	CHECK(posted_count == NTHREADS * NPOSTS);
	st_loop_free(post_loop);
}

static void on_eof(st_loop *l, int fd, uint32_t ev, void *ud)
{
	char c;
	CHECK(ev & ST_EV_HUP);
	CHECK(read(fd, &c, 1) == 0);
	(*(int *)ud)++;
	st_loop_stop(l);
}

static void test_eof(void)
{
	st_loop *l = st_loop_new();
	int p[2], hits = 0;
	CHECK(pipe(p) == 0);
	CHECK(st_loop_add_fd(l, p[0], ST_EV_READ, on_eof, &hits) == 0);
	close(p[1]);
	CHECK(st_loop_run(l) == 0);
	CHECK(hits == 1);
	st_loop_del_fd(l, p[0]);
	close(p[0]);
	st_loop_free(l);
}

static void on_duplex(st_loop *l, int fd, uint32_t ev, void *ud)
{
	CHECK((ev & (ST_EV_READ | ST_EV_WRITE)) == (ST_EV_READ | ST_EV_WRITE));
	(*(int *)ud)++;
	st_loop_stop(l);
}

static void test_duplex(void)
{
	st_loop *l = st_loop_new();
	int pair[2], hits = 0;
	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
	CHECK(st_loop_add_fd(l, pair[0], ST_EV_READ | ST_EV_WRITE, on_duplex, &hits) == 0);
	CHECK(write(pair[1], "x", 1) == 1);
	CHECK(st_loop_run(l) == 0);
	CHECK(hits == 1);
	st_loop_del_fd(l, pair[0]);
	close(pair[0]);
	close(pair[1]);
	st_loop_free(l);
}

static void connect_failed(st_loop *l, int fd, uint32_t ev, void *ud)
{
	int error = 0;
	socklen_t size = sizeof error;
	CHECK(ev & ST_EV_ERROR);
	CHECK(getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) == 0);
	/* Darwin may report ETIMEDOUT instead of ECONNREFUSED for a port
	 * reserved by a non-listening socket. Both are real connect errors. */
	CHECK(error == ECONNREFUSED || error == ETIMEDOUT);
	(*(int *)ud)++;
	st_loop_stop(l);
}

static void test_socket_error(void)
{
	st_loop *l = st_loop_new();
	/* Obtain an unused ephemeral port, then release it immediately before
	 * connecting. Keeping a non-listening bound socket alive can cause a
	 * delayed timeout rather than a prompt refusal on Darwin. */
	int reserved = socket(AF_INET, SOCK_STREAM, 0);
	CHECK(reserved >= 0);
	struct sockaddr_in address;
	memset(&address, 0, sizeof address);
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	CHECK(bind(reserved, (struct sockaddr *)&address, sizeof address) == 0);
	socklen_t size = sizeof address;
	CHECK(getsockname(reserved, (struct sockaddr *)&address, &size) == 0);
	int fd = socket(AF_INET, SOCK_STREAM, 0), hits = 0;
	CHECK(fd >= 0 && fcntl(fd, F_SETFL, O_NONBLOCK) == 0);
	close(reserved);
	CHECK(connect(fd, (struct sockaddr *)&address, sizeof address) == -1 && errno == EINPROGRESS);
	CHECK(st_loop_add_fd(l, fd, ST_EV_WRITE, connect_failed, &hits) == 0);
	CHECK(st_loop_run(l) == 0);
	CHECK(hits == 1);
	st_loop_del_fd(l, fd);
	close(fd);
	st_loop_free(l);
}

struct replacement {
	int a, b;
	bool checkpoint;
	int hits;
};

static void replacement_checkpoint(st_loop *l, void *ud)
{
	((struct replacement *)ud)->checkpoint = true;
}

static void replacement_ready(st_loop *l, int fd, uint32_t ev, void *ud)
{
	struct replacement *r = ud;
	/* A cached event for the previous registration must not invoke us
	 * in the same batch: its generation predates this callback. */
	CHECK(r->checkpoint);
	r->hits++;
	st_loop_stop(l);
}

static void replace_other(st_loop *l, int fd, uint32_t ev, void *ud)
{
	struct replacement *r = ud;
	int other = fd == r->a ? r->b : r->a;
	st_loop_del_fd(l, fd);
	st_loop_del_fd(l, other);
	CHECK(st_loop_add_fd(l, other, ST_EV_READ, replacement_ready, r) == 0);
	st_loop_defer(l, replacement_checkpoint, r);
}

static void test_replaced_registration(void)
{
	st_loop *l = st_loop_new();
	int a[2], b[2];
	CHECK(pipe(a) == 0 && pipe(b) == 0);
	struct replacement r = {.a = a[0], .b = b[0]};
	CHECK(st_loop_add_fd(l, a[0], ST_EV_READ, replace_other, &r) == 0);
	CHECK(st_loop_add_fd(l, b[0], ST_EV_READ, replace_other, &r) == 0);
	CHECK(write(a[1], "a", 1) == 1 && write(b[1], "b", 1) == 1);
	CHECK(st_loop_run(l) == 0);
	CHECK(r.checkpoint && r.hits == 1);
	st_loop_del_fd(l, a[0]);
	st_loop_del_fd(l, b[0]);
	for (int i = 0; i < 2; i++) {
		close(a[i]);
		close(b[i]);
	}
	st_loop_free(l);
}

static void registered_ready(st_loop *l, int pid, int status, void *ud)
{
	CHECK(pid == 1000000001);
	CHECK(status == *(int *)ud);
	st_loop_stop(l);
}

static void test_registered_status(void)
{
	for (int eof = 0; eof < 2; eof++) {
		st_loop *l = st_loop_new();
		int p[2], expected = eof ? 128 + SIGKILL : 17;
		CHECK(pipe(p) == 0);
		st_child_register(1000000001, p[0]);
		CHECK(st_child_pending() == 1);
		CHECK(st_loop_watch_child(l, 1000000001, registered_ready, &expected) == 0);
		if (!eof) {
			int raw = expected << 8;
			CHECK(write(p[1], &raw, sizeof raw) == (ssize_t)sizeof raw);
		}
		close(p[1]);
		CHECK(st_loop_run(l) == 0);
		CHECK(st_child_pending() == 0);
		st_loop_free(l);
	}
	int p[2], raw = 19 << 8, actual = 0;
	CHECK(pipe(p) == 0);
	st_child_register(1000000001, p[0]);
	CHECK(st_wait_child(1000000001, &actual, WNOHANG) == 0);
	CHECK(write(p[1], &raw, sizeof raw) == (ssize_t)sizeof raw);
	CHECK(st_wait_child(1000000001, &actual, 0) == 1000000001);
	CHECK(actual == raw && st_child_pending() == 0);
	close(p[1]);
}

/* ---- children: exit status and signal death ---- */
static int child_status[2], nchild;
static void on_child(st_loop *l, int pid, int status, void *ud)
{
	child_status[(intptr_t)ud] = status;
	if (++nchild == 2)
		st_loop_stop(l);
}

static void test_child(void)
{
	st_loop *l = st_loop_new();
	nchild = 0;
	pid_t a = fork();
	if (a == 0)
		_exit(7);
	pid_t b = fork();
	if (b == 0) {
		pause();
		_exit(0);
	}
	int watched_a = st_loop_watch_child(l, a, on_child, (void *)0);
	CHECK(watched_a == 0);
	int watched_b = st_loop_watch_child(l, b, on_child, (void *)1);
	CHECK(watched_b == 0);
	if (watched_a < 0 || watched_b < 0) {
		kill(b, SIGKILL);
		waitpid(a, NULL, 0);
		waitpid(b, NULL, 0);
		st_loop_free(l);
		return;
	}
	kill(b, SIGKILL);
	CHECK(st_loop_run(l) == 0);
	CHECK(child_status[0] == 7);
	CHECK(child_status[1] == 128 + SIGKILL);
	CHECK(st_loop_watch_child(l, 999999999, on_child, NULL) == -1);
	st_loop_free(l);
}

static void on_zombie(st_loop *l, int pid, int status, void *ud)
{
	CHECK(status == 23);
	(*(int *)ud)++;
	st_loop_stop(l);
}

/* Registration must work even after the child has exited, before reaping. */
static void test_already_exited_child(void)
{
	st_loop *l = st_loop_new();
	pid_t pid = fork();
	CHECK(pid >= 0);
	if (pid == 0)
		_exit(23);
	siginfo_t info;
	memset(&info, 0, sizeof info);
	CHECK(waitid(P_PID, (id_t)pid, &info, WEXITED | WNOWAIT) == 0);
	CHECK(info.si_pid == pid);
	int hits = 0;
	int watched = st_loop_watch_child(l, pid, on_zombie, &hits);
	CHECK(watched == 0);
	if (watched < 0) {
		waitpid(pid, NULL, 0);
		st_loop_free(l);
		return;
	}
	CHECK(st_loop_run(l) == 0);
	CHECK(hits == 1);
	int ws;
	CHECK(waitpid(pid, &ws, WNOHANG) == -1 && errno == ECHILD);
	st_loop_free(l);
}

/* ---- the loop idles without spinning: one 50 ms sleep, few wakeups ---- */
static void test_idle(void)
{
	st_loop *l = st_loop_new();
	norder = 0;
	t0 = st_mono_ns();
	st_loop_timer(l, 50 * 1000000, tmark, (void *)(intptr_t)'c');
	clock_t c0 = clock();
	CHECK(st_loop_run(l) == 0);
	CHECK(clock() - c0 < CLOCKS_PER_SEC / 100); /* < 10 ms CPU for a 50 ms wait */
	st_loop_free(l);
}

int main(void)
{
	alarm(30); /* A missed wake/exit must fail rather than hang the suite. */
	test_timers();
	test_timer_fifo();
	test_fds();
	test_mod();
	test_defer();
	test_post();
	test_post_saturated();
	test_eof();
	test_duplex();
	test_socket_error();
	test_replaced_registration();
	test_registered_status();
	test_child();
	test_already_exited_child();
	test_idle();
	if (failures) {
		fprintf(stderr, "test_loop: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_loop: ok");
	alarm(0);
	return 0;
}
