#include "sting/signals.h"
#include "sting/loop.h"
#include "sting/base.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s (errno=%d)\n", __FILE__, __LINE__, #c, errno); failures++; } } while (0)
static const int watched[] = {SIGINT, SIGTERM, SIGHUP, SIGWINCH};
static volatile sig_atomic_t handled;
static void handler(int sig) { (void)sig; handled++; }

static sigset_t set_all(void)
{
	sigset_t set; sigemptyset(&set);
	for (size_t i = 0; i < ST_ARRAY_LEN(watched); i++) sigaddset(&set, watched[i]);
	return set;
}

static bool blocked(int sig)
{
	sigset_t set; pthread_sigmask(SIG_SETMASK, NULL, &set); return sigismember(&set, sig) == 1;
}

static bool pending(int sig)
{
	sigset_t set; CHECK(sigpending(&set) == 0); return sigismember(&set, sig) == 1;
}

static bool readable(st_signals *s)
{
	struct pollfd p = {.fd = st_signals_fd(s), .events = POLLIN};
	return poll(&p, 1, 1000) == 1 && (p.revents & POLLIN);
}

static void defaults(void)
{
	sigset_t set = set_all(); pthread_sigmask(SIG_UNBLOCK, &set, NULL);
	for (size_t i = 0; i < ST_ARRAY_LEN(watched); i++) {
		struct sigaction action = {.sa_handler = SIG_DFL}; sigemptyset(&action.sa_mask);
		CHECK(sigaction(watched[i], &action, NULL) == 0);
	}
}

struct delivery { st_signals *source; int seen[NSIG]; bool expired; };
static void got(st_loop *loop, int fd, uint32_t events, void *ud)
{
	(void)fd; (void)events;
	struct delivery *d = ud; int sig, result;
	while ((result = st_signals_next(d->source, &sig)) == 1) {
		CHECK(sig > 0 && sig < NSIG);
		if (sig > 0 && sig < NSIG) d->seen[sig]++;
	}
	CHECK(result == 0);
	for (size_t i = 0; i < ST_ARRAY_LEN(watched); i++) if (!d->seen[watched[i]]) return;
	st_loop_stop(loop);
}
static void timeout(st_loop *loop, void *ud) { ((struct delivery *)ud)->expired = true; st_loop_stop(loop); }

static void delivery(bool ignored)
{
	defaults();
	if (ignored) for (size_t i = 0; i < ST_ARRAY_LEN(watched); i++) {
		struct sigaction a = {.sa_handler = SIG_IGN}; sigemptyset(&a.sa_mask); CHECK(sigaction(watched[i], &a, NULL) == 0);
	}
	sigset_t set = set_all();
	st_signals *source = st_signals_new(&set); CHECK(source != NULL); if (!source) return;
	int fd = st_signals_fd(source), sig = 777;
	int flags = fcntl(fd, F_GETFD); CHECK(flags >= 0 && (flags & FD_CLOEXEC));
	CHECK(st_signals_next(source, &sig) == 0 && sig == 777);
	CHECK(st_signals_next(source, NULL) == -1 && errno == EINVAL);
	for (size_t i = 0; i < ST_ARRAY_LEN(watched); i++) {
		CHECK(blocked(watched[i]));
		struct sigaction a; CHECK(sigaction(watched[i], NULL, &a) == 0 && a.sa_handler == (ignored ? SIG_IGN : SIG_DFL));
	}
	st_loop *loop = st_loop_new(); struct delivery d = {.source = source};
	CHECK(st_loop_add_fd(loop, fd, ST_EV_READ, got, &d) == 0);
	uint64_t timer = st_loop_timer(loop, 1000000000LL, timeout, &d);
	for (size_t i = 0; i < ST_ARRAY_LEN(watched); i++) CHECK(kill(getpid(), watched[i]) == 0);
	CHECK(st_loop_run(loop) == 0 && !d.expired);
	for (size_t i = 0; i < ST_ARRAY_LEN(watched); i++) CHECK(d.seen[watched[i]] == 1);
	st_loop_cancel_timer(loop, timer); st_loop_del_fd(loop, fd);
	CHECK(st_signals_close(source, true) == 0);
	CHECK(fcntl(fd, F_GETFD) == -1 && errno == EBADF);
	for (size_t i = 0; i < ST_ARRAY_LEN(watched); i++) CHECK(!blocked(watched[i]) && !pending(watched[i]));
	st_loop_free(loop);
}

static void default_delivery(void) { delivery(false); }
static void ignored_delivery(void) { delivery(true); }

static void pending_before_start(void)
{
	defaults(); sigset_t set; sigemptyset(&set); sigaddset(&set, SIGTERM);
	CHECK(pthread_sigmask(SIG_BLOCK, &set, NULL) == 0 && kill(getpid(), SIGTERM) == 0 && pending(SIGTERM));
	st_signals *s = st_signals_new(&set); CHECK(s != NULL); if (!s) return;
	CHECK(readable(s)); int sig = 0;
	CHECK(st_signals_next(s, &sig) == 1 && sig == SIGTERM && !pending(SIGTERM));
	CHECK(st_signals_next(s, &sig) == 0);
	CHECK(st_signals_close(s, true) == 0 && blocked(SIGTERM));
	CHECK(pthread_sigmask(SIG_UNBLOCK, &set, NULL) == 0); /* must not re-deliver TERM */
}

static void unread_close(void)
{
	defaults(); sigset_t set = set_all();
	st_signals *s = st_signals_new(&set); CHECK(s != NULL); if (!s) return;
	CHECK(kill(getpid(), SIGTERM) == 0 && kill(getpid(), SIGINT) == 0);
	CHECK(st_signals_close(s, true) == 0);
	CHECK(!pending(SIGTERM) && !pending(SIGINT) && !blocked(SIGTERM));
	/* Surviving close with default termination actions proves pending was consumed. */
}

static void custom_and_mask_restore(void)
{
	defaults(); handled = 0;
	struct sigaction action = {.sa_handler = handler, .sa_flags = SA_RESTART}, before, after;
	sigemptyset(&action.sa_mask); sigaddset(&action.sa_mask, SIGUSR1);
	CHECK(sigaction(SIGTERM, &action, NULL) == 0 && sigaction(SIGTERM, NULL, &before) == 0);
	sigset_t set; sigemptyset(&set); sigaddset(&set, SIGTERM);
	st_signals *s = st_signals_new(&set); CHECK(s != NULL); if (!s) return;
	sigset_t other; sigemptyset(&other); sigaddset(&other, SIGUSR1);
	CHECK(pthread_sigmask(SIG_BLOCK, &other, NULL) == 0);
	CHECK(kill(getpid(), SIGTERM) == 0 && readable(s)); int sig = 0;
	CHECK(st_signals_next(s, &sig) == 1 && sig == SIGTERM && handled == 0);
	CHECK(st_signals_close(s, true) == 0 && !blocked(SIGTERM) && blocked(SIGUSR1) && handled == 0);
	CHECK(sigaction(SIGTERM, NULL, &after) == 0 && after.sa_handler == before.sa_handler && after.sa_flags == before.sa_flags &&
		sigismember(&after.sa_mask, SIGUSR1) == sigismember(&before.sa_mask, SIGUSR1));
	CHECK(raise(SIGTERM) == 0 && handled == 1);
	CHECK(pthread_sigmask(SIG_UNBLOCK, &other, NULL) == 0);
}

static void shutdown_mask(void)
{
	defaults(); sigset_t set; sigemptyset(&set); sigaddset(&set, SIGTERM);
	st_signals *s = st_signals_new(&set); CHECK(s != NULL); if (!s) return;
	CHECK(kill(getpid(), SIGTERM) == 0 && st_signals_close(s, false) == 0 && blocked(SIGTERM) && !pending(SIGTERM));
	CHECK(pthread_sigmask(SIG_UNBLOCK, &set, NULL) == 0);
}

static void invalid_and_exclusive(void)
{
	defaults(); sigset_t set; sigemptyset(&set);
	CHECK(st_signals_close(NULL, true) == 0);
	CHECK(st_signals_new(NULL) == NULL && errno == EINVAL);
	CHECK(st_signals_new(&set) == NULL && errno == EINVAL);
	sigaddset(&set, SIGKILL); CHECK(st_signals_new(&set) == NULL && errno == ENOTSUP);
	sigemptyset(&set); sigaddset(&set, SIGCHLD); CHECK(st_signals_new(&set) == NULL && errno == ENOTSUP);
	sigemptyset(&set); sigaddset(&set, SIGTERM);
	st_signals *s = st_signals_new(&set); CHECK(s != NULL); if (!s) return;
	sigemptyset(&set); sigaddset(&set, SIGWINCH);
	CHECK(st_signals_new(&set) == NULL && errno == EBUSY && !blocked(SIGWINCH));
	CHECK(st_signals_close(s, true) == 0);
	s = st_signals_new(&set); CHECK(s != NULL); if (s) CHECK(st_signals_close(s, true) == 0);
}

struct other_thread { st_signals *source; int failed; };
static void *wrong_thread(void *ud)
{
	struct other_thread *o = ud; int sig = 888;
	if (st_signals_fd(o->source) != -1 || errno != EPERM || st_signals_next(o->source, &sig) != -1 || errno != EPERM ||
	    sig != 888 || st_signals_close(o->source, true) != -1 || errno != EPERM) o->failed = 1;
	return NULL;
}
static void thread_and_fork_ownership(void)
{
	defaults(); sigset_t set; sigemptyset(&set); sigaddset(&set, SIGINT);
	st_signals *s = st_signals_new(&set); CHECK(s != NULL); if (!s) return;
	struct other_thread o = {.source = s}; pthread_t thread;
	int rc = pthread_create(&thread, NULL, wrong_thread, &o); CHECK(rc == 0);
	if (rc == 0) CHECK(pthread_join(thread, NULL) == 0 && !o.failed);
	pid_t child = fork(); CHECK(child >= 0);
	if (child == 0) { int sig; _exit(st_signals_next(s, &sig) == -1 && errno == EPERM && st_signals_close(s, true) == -1 && errno == EPERM ? 0 : 1); }
	if (child > 0) { int status; CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0); }
	CHECK(kill(getpid(), SIGINT) == 0 && readable(s)); int sig;
	CHECK(st_signals_next(s, &sig) == 1 && sig == SIGINT && st_signals_close(s, true) == 0);
}

static void creation_failure_rolls_back(void)
{
	defaults(); struct rlimit limit; CHECK(getrlimit(RLIMIT_NOFILE, &limit) == 0);
	if (limit.rlim_cur > 64) { limit.rlim_cur = 64; CHECK(setrlimit(RLIMIT_NOFILE, &limit) == 0); }
	int held[128], n = 0, fd;
	while (n < (int)ST_ARRAY_LEN(held) && (fd = open("/dev/null", O_RDONLY | O_CLOEXEC)) >= 0) held[n++] = fd;
	sigset_t set; sigemptyset(&set); sigaddset(&set, SIGTERM);
	CHECK(st_signals_new(&set) == NULL && errno == EMFILE && !blocked(SIGTERM));
	for (int i = 0; i < n; i++) close(held[i]);
	st_signals *s = st_signals_new(&set); CHECK(s != NULL); if (s) CHECK(st_signals_close(s, true) == 0);
}

int main(void)
{
	void (*tests[])(void) = {default_delivery, ignored_delivery, pending_before_start, unread_close, custom_and_mask_restore,
		shutdown_mask, invalid_and_exclusive, thread_and_fork_ownership, creation_failure_rolls_back};
	for (size_t i = 0; i < ST_ARRAY_LEN(tests); i++) {
		pid_t pid = fork(); if (pid < 0) return 2;
		if (!pid) { alarm(5); failures = 0; tests[i](); _exit(failures ? 1 : 0); }
		int status; CHECK(waitpid(pid, &status, 0) == pid);
		if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) { fprintf(stderr, "signal case %zu failed: status=%d\n", i, status); failures++; }
	}
	if (!failures) puts("test_signals: ok (9 isolated lifecycle, kqueue/signalfd, pending/mask/ownership/failure cases)");
	return failures ? 1 : 0;
}
