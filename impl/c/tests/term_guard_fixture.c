/* Actual term.c with only syscall-boundary failures substituted. Each case is
 * a fresh child; the parent keeps the PTY open to verify fatal/exit cleanup. */
#include "sting/term.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <util.h>
#else
#include <pty.h>
#endif

static int fail_set, set_calls, fail_install, fail_query;
static int pause_restore;
static pthread_t restoration_worker;
static atomic_int worker_ready;
static int fixture_tcsetattr(int fd, int action, const struct termios *t)
{
	set_calls++;
	if (pause_restore && (t->c_lflag & ICANON)) {
		pause_restore = 0;
		if (pthread_kill(restoration_worker, SIGTERM) != 0) _exit(96);
		usleep(10000); /* fatal guard on the worker must wait for this ioctl */
	}
	if (fail_set) {
		int mode = fail_set; fail_set = 0;
		if (mode == 2 && tcsetattr(fd, action, t) < 0) return -1;
		errno = EIO; return -1;
	}
	return tcsetattr(fd, action, t);
}
static int fixture_sigaction(int sig, const struct sigaction *action, struct sigaction *old)
{
	if (sig == SIGQUIT && ((fail_query && !action) ||
	    (fail_install && action && action->sa_handler != SIG_DFL))) {
		fail_query = fail_install = 0; errno = EPERM; return -1;
	}
	return sigaction(sig, action, old);
}
#define tcsetattr fixture_tcsetattr
#define sigaction(...) fixture_sigaction(__VA_ARGS__)
#include "../src/term.c"
#undef sigaction
#undef tcsetattr

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s (errno=%d)\n", __FILE__, __LINE__, #c, errno); failures++; } } while (0)
static const int test_guard_signals[] = {SIGTERM, SIGHUP, SIGQUIT, SIGINT, SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
static struct sigaction original[ST_ARRAY_LEN(test_guard_signals)];
static volatile sig_atomic_t handled;
static void custom(int sig, siginfo_t *info, void *context)
{
	(void)context;
	if (sig == SIGINT && info && info->si_signo == SIGINT) handled++;
}
static bool same_action(const struct sigaction *a, const struct sigaction *b)
{
	/* Linux's libc-private SA_RESTORER is not a caller-visible flag. */
	int public_flags = SA_RESTART | SA_SIGINFO | SA_RESETHAND | SA_NODEFER | SA_ONSTACK;
	if (a->sa_handler != b->sa_handler || (a->sa_flags & public_flags) != (b->sa_flags & public_flags)) return false;
	for (int sig = 1; sig < NSIG; sig++)
		if (sigismember(&a->sa_mask, sig) != sigismember(&b->sa_mask, sig)) return false;
	return true;
}
static void snapshot(void)
{
	for (size_t i = 0; i < ST_ARRAY_LEN(test_guard_signals); i++)
		CHECK(sigaction(test_guard_signals[i], NULL, &original[i]) == 0);
}
static void unchanged(void)
{
	for (size_t i = 0; i < ST_ARRAY_LEN(test_guard_signals); i++) {
		struct sigaction action;
		CHECK(sigaction(test_guard_signals[i], NULL, &action) == 0 && same_action(&action, &original[i]));
	}
}
static bool modes_equal(int fd, const struct termios *before)
{
	struct termios after;
#if defined(__APPLE__)
	int n; if (ioctl(fd, FIONREAD, &n) < 0) return false; /* normalize kernel PENDIN without flushing input */
#endif
	if (tcgetattr(fd, &after) < 0) return false;
	return before->c_iflag == after.c_iflag && before->c_oflag == after.c_oflag &&
	       before->c_cflag == after.c_cflag && before->c_lflag == after.c_lflag &&
	       cfgetispeed(before) == cfgetispeed(&after) && cfgetospeed(before) == cfgetospeed(&after) &&
	       !memcmp(before->c_cc, after.c_cc, sizeof before->c_cc);
}
static void setup_defaults(void)
{
	for (size_t i = 0; i < ST_ARRAY_LEN(test_guard_signals); i++) {
		struct sigaction action = {.sa_handler = SIG_DFL, .sa_flags = SA_RESTART};
		sigemptyset(&action.sa_mask); sigaddset(&action.sa_mask, SIGUSR1);
		CHECK(sigaction(test_guard_signals[i], &action, NULL) == 0);
	}
	sigset_t set; sigemptyset(&set); sigprocmask(SIG_SETMASK, &set, NULL);
	snapshot();
}
static void *fatal_worker(void *ud)
{
	(void)ud; raise(SIGTERM); return NULL;
}
static void *waiting_worker(void *ud)
{
	(void)ud; sigset_t mask; pthread_sigmask(SIG_SETMASK, NULL, &mask);
	atomic_store(&worker_ready, sigismember(&mask, SIGTERM) == 1 ? 2 : 1);
	for (;;) pause();
	return NULL;
}
static void run_case(int which)
{
	setup_defaults();
	struct termios before; CHECK(tcgetattr(0, &before) == 0);
	if (which == 0) {
		for (int i = 0; i < 3; i++) {
			CHECK(st_term_raw(0) == 0 && st_term_saved() != NULL);
			CHECK(st_term_raw(0) == 0);
			errno = EBUSY; st_term_restore(); CHECK(errno == EBUSY);
			CHECK(st_term_saved() == NULL && modes_equal(0, &before)); unchanged();
			st_term_restore(); unchanged();
		}
	} else if (which == 1) {
		struct sigaction action = {.sa_sigaction = custom, .sa_flags = SA_SIGINFO | SA_RESTART};
		sigemptyset(&action.sa_mask); sigaddset(&action.sa_mask, SIGUSR2);
		CHECK(sigaction(SIGINT, &action, NULL) == 0);
		action.sa_handler = SIG_IGN; action.sa_flags = 0;
		CHECK(sigaction(SIGTERM, &action, NULL) == 0); snapshot();
		CHECK(st_term_raw(0) == 0);
		struct sigaction current;
		CHECK(sigaction(SIGINT, NULL, &current) == 0 && same_action(&current, &original[3]));
		CHECK(sigaction(SIGTERM, NULL, &current) == 0 && same_action(&current, &original[0]));
		CHECK(raise(SIGINT) == 0 && handled == 1 && raise(SIGTERM) == 0 && st_term_saved() != NULL);
		st_term_restore(); unchanged(); CHECK(modes_equal(0, &before));
	} else if (which >= 2 && which <= 5) {
		if (which == 2) fail_set = 1;
		if (which == 3) fail_set = 2; /* raw applied, then ioctl reports failure */
		if (which == 4) fail_install = 1;
		if (which == 5) fail_query = 1;
		CHECK(st_term_raw(0) == -1 && errno == (which <= 3 ? EIO : EPERM));
		CHECK(st_term_saved() == NULL && modes_equal(0, &before)); unchanged();
		if (which <= 3) CHECK(set_calls == 2);
		CHECK(st_term_raw(0) == 0); st_term_restore(); unchanged();
	} else if (which == 6) {
		CHECK(st_term_raw(-1) == -1 && errno == EBADF); unchanged();
		CHECK(st_term_raw(0) == 0);
		int other = dup(0); CHECK(other >= 0);
		CHECK(st_term_raw(other) == -1 && errno == EBUSY); close(other);
		sigset_t set, after; sigemptyset(&set); sigaddset(&set, SIGUSR2);
		CHECK(sigprocmask(SIG_BLOCK, &set, NULL) == 0);
		st_term_restore(); unchanged();
		CHECK(sigprocmask(SIG_SETMASK, NULL, &after) == 0 && sigismember(&after, SIGUSR2) == 1);
	} else if (which == 7) {
		CHECK(st_term_raw(0) == 0);
		struct sigaction action = {.sa_sigaction = custom, .sa_flags = SA_SIGINFO};
		sigemptyset(&action.sa_mask); CHECK(sigaction(SIGINT, &action, NULL) == 0);
		st_term_restore(); struct sigaction current;
		CHECK(sigaction(SIGINT, NULL, &current) == 0 && current.sa_sigaction == custom && (current.sa_flags & SA_SIGINFO));
		CHECK(raise(SIGINT) == 0 && handled == 1);
	} else {
		CHECK(st_term_raw(0) == 0);
		if (which == 12) {
			CHECK(pthread_create(&restoration_worker, NULL, waiting_worker, NULL) == 0);
			if (failures) _exit(97);
			while (!atomic_load(&worker_ready)) {}
			CHECK(atomic_load(&worker_ready) == 1);
			if (failures) _exit(97);
			pause_restore = 1; st_term_restore();
			pthread_join(restoration_worker, NULL); _exit(98);
		}
		if (which == 11) {
			int flags = fcntl(0, F_GETFL); CHECK(flags >= 0 && fcntl(0, F_SETFL, flags | O_NONBLOCK) == 0);
			char data[4096]; memset(data, 'x', sizeof data); bool full = false;
			for (int i = 0; i < 2048; i++) {
				ssize_t n = write(0, data, sizeof data);
				if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) { full = true; break; }
				CHECK(n > 0);
			}
			CHECK(full && fcntl(0, F_SETFL, flags) == 0);
		}
		if (failures) _exit(97);
		if (which == 8 || which == 11) { raise(SIGTERM); _exit(98); }
		if (which == 10) {
			pthread_t thread; CHECK(pthread_create(&thread, NULL, fatal_worker, NULL) == 0);
			if (failures) _exit(97);
			pthread_join(thread, NULL); _exit(98);
		}
		exit(failures ? 1 : 0); /* atexit restores terminal and guards */
	}
}
int main(void)
{
	int total_failures = 0;
	for (int which = 0; which < 13; which++) {
		int master, slave; struct termios before;
		if (openpty(&master, &slave, NULL, NULL, NULL) < 0 || tcgetattr(slave, &before) < 0) return 2;
		pid_t pid = fork(); if (pid < 0) return 2;
		if (!pid) { alarm(5); close(master); dup2(slave, 0); close(slave); run_case(which); _exit(failures ? 1 : 0); }
		int status; if (waitpid(pid, &status, 0) != pid) return 2;
		bool fatal = which == 8 || which == 10 || which == 11 || which == 12;
		bool ok = fatal ? WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM : WIFEXITED(status) && WEXITSTATUS(status) == 0;
		if (!ok || !modes_equal(slave, &before)) { fprintf(stderr, "raw guard case %d failed (status=%d)\n", which, status); total_failures++; }
		close(master); close(slave);
	}
	if (!total_failures) puts("term_guard_fixture: ok (13 isolated lifecycle/rollback/custom/fatal/worker/full-output/concurrent cases)");
	return total_failures ? 1 : 0;
}
