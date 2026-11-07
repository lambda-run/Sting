/* Production public bridge entry point with narrow failure/observation shims.
 * The driver supplies local WebSocket/PTY peers, never credentials or a helper. */
#include "sting/auth_helper.h"
#include "sting/signals.h"
#include "sting/term.h"
#include "platform.h"
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <unistd.h>

static const char *fault;
static bool is_fault(const char *name) { return fault && !strcmp(fault, name); }
static void notify(char value)
{
	const char *fd = getenv("STING_BRIDGE_FIXTURE_NOTIFY");
	if (fd && write(atoi(fd), &value, 1) != 1) _exit(91);
}
static st_signals *fixture_source(const sigset_t *set)
{
	if (is_fault("source")) { errno = EMFILE; return NULL; }
	return st_signals_new(set);
}
static int fixture_pipe(int fds[2])
{
	if (is_fault("pipe")) { errno = EMFILE; return -1; }
	return st_pipe_cloexec(fds);
}
static pid_t fixture_fork(void)
{
	if (is_fault("fork")) { errno = EAGAIN; return -1; }
	return fork();
}
static int fixture_socket(int domain, int type, int protocol, bool nonblock)
{
	if (is_fault("socket")) { errno = EMFILE; return -1; }
	return st_socket_cloexec(domain, type, protocol, nonblock);
}
static int fixture_random(void *p, size_t n)
{
	if (is_fault("random")) { errno = EIO; return -1; }
	return st_random_bytes(p, n);
}
static int fixture_dns(const char *host, const char *port, const struct addrinfo *hints, struct addrinfo **out)
{
	if (is_fault("dns") || is_fault("dns-timeout")) { notify('d'); for (;;) pause(); }
	return getaddrinfo(host, port, hints, out);
}
static int fixture_watch(st_loop *l, int fd, uint32_t ev, st_fd_cb cb, void *ud)
{
	if (is_fault("watch")) { st_seterr("auth bridge: injected watch failure"); return -1; }
	return st_loop_add_fd(l, fd, ev, cb, ud);
}
static int fixture_raw(int fd)
{
	if (is_fault("raw")) { errno = EIO; st_seterr("auth bridge: injected raw failure"); return -1; }
	return st_term_raw(fd);
}
static void fixture_output(st_out *out, const void *p, size_t n)
{
	st_out_write(out, p, n);
	if (st_out_pending(out) >= (128u << 10)) notify('o');
}
#define st_signals_new fixture_source
#define st_pipe_cloexec fixture_pipe
#define fork fixture_fork
#define st_socket_cloexec fixture_socket
#define st_random_bytes fixture_random
#define getaddrinfo fixture_dns
#define st_loop_add_fd fixture_watch
#define st_term_raw fixture_raw
#define st_out_write fixture_output
#include "../src/auth_bridge.c"
#undef st_out_write
#undef st_term_raw
#undef st_loop_add_fd
#undef getaddrinfo
#undef st_random_bytes
#undef st_socket_cloexec
#undef fork
#undef st_pipe_cloexec
#undef st_signals_new

static volatile sig_atomic_t handled;
static void caller_handler(int sig) { (void)sig; handled++; }
static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

int main(void)
{
	alarm(20);
	struct rlimit no_core = {0}; setrlimit(RLIMIT_CORE, &no_core);
	fault = getenv("STING_BRIDGE_FIXTURE_FAULT");
	if (is_fault("child-reaper")) { struct sigaction ignored = {.sa_handler = SIG_IGN}; sigemptyset(&ignored.sa_mask); CHECK(sigaction(SIGCHLD, &ignored, NULL) == 0); }
	if (is_fault("child-nocldwait")) { struct sigaction action = {.sa_handler = SIG_DFL, .sa_flags = SA_NOCLDWAIT}; sigemptyset(&action.sa_mask); CHECK(sigaction(SIGCHLD, &action, NULL) == 0); }
	int watched[] = {SIGINT, SIGTERM, SIGHUP, SIGWINCH, SIGPIPE, SIGQUIT};
	struct sigaction actions[6];
	for (size_t i = 0; i < ST_ARRAY_LEN(watched); i++) {
		struct sigaction action = {.sa_handler = caller_handler, .sa_flags = SA_RESTART};
		if (getenv("STING_BRIDGE_FIXTURE_DEFAULT")) action.sa_handler = SIG_DFL;
		if (getenv("STING_BRIDGE_FIXTURE_IGNORE_PIPE") && watched[i] == SIGPIPE) action.sa_handler = SIG_IGN;
		sigemptyset(&action.sa_mask); sigaddset(&action.sa_mask, SIGUSR2);
		CHECK(sigaction(watched[i], &action, NULL) == 0);
		CHECK(sigaction(watched[i], NULL, &actions[i]) == 0);
	}
	sigset_t before, after;
	sigemptyset(&before); sigaddset(&before, SIGUSR1); sigaddset(&before, SIGINT);
	bool pending_pipe = getenv("STING_BRIDGE_FIXTURE_PENDING_PIPE") != NULL;
	if (pending_pipe) sigaddset(&before, SIGPIPE);
	CHECK(pthread_sigmask(SIG_SETMASK, &before, NULL) == 0);
	if (pending_pipe) CHECK(raise(SIGPIPE) == 0);
	int flags = fcntl(STDOUT_FILENO, F_GETFL);
#if defined(__APPLE__)
	int no_sigpipe = fcntl(STDOUT_FILENO, F_GETNOSIGPIPE);
#endif
	int fds[256]; for (int fd = 0; fd < 256; fd++) fds[fd] = fcntl(fd, F_GETFD);
	st_signals *owner = NULL;
	if (is_fault("busy")) { sigset_t set; sigemptyset(&set); sigaddset(&set, SIGTERM); owner = st_signals_new(&set); CHECK(owner); }
	bool raw_owner = is_fault("raw-busy");
	if (raw_owner) CHECK(st_term_raw(STDIN_FILENO) == 0);
	const char *args[] = {"providers", "--json"};
	int rc = st_auth_cli(2, args);
	const char *expected = getenv("STING_BRIDGE_FIXTURE_EXPECT");
	CHECK(expected && rc == atoi(expected));
	if (owner) { CHECK(fcntl(st_signals_fd(owner), F_GETFD) >= 0); CHECK(st_signals_close(owner, true) == 0); }
	if (raw_owner) { CHECK(st_term_saved() != NULL); st_term_restore_modes(); }
	CHECK(!st_term_saved());
	CHECK(pthread_sigmask(SIG_SETMASK, NULL, &after) == 0);
	for (int sig = 1; sig < NSIG; sig++) CHECK(sigismember(&before, sig) == sigismember(&after, sig));
	for (size_t i = 0; i < ST_ARRAY_LEN(watched); i++) {
		struct sigaction action; CHECK(sigaction(watched[i], NULL, &action) == 0);
		CHECK(action.sa_handler == actions[i].sa_handler && action.sa_flags == actions[i].sa_flags);
		for (int sig = 1; sig < NSIG; sig++) CHECK(sigismember(&action.sa_mask, sig) == sigismember(&actions[i].sa_mask, sig));
	}
	CHECK(handled == 0);
	if (is_fault("child-reaper")) { struct sigaction ignored; CHECK(sigaction(SIGCHLD, NULL, &ignored) == 0 && ignored.sa_handler == SIG_IGN); }
	if (is_fault("child-nocldwait")) { struct sigaction action; CHECK(sigaction(SIGCHLD, NULL, &action) == 0 && action.sa_handler == SIG_DFL && (action.sa_flags & SA_NOCLDWAIT)); }
	sigset_t pending; CHECK(sigpending(&pending) == 0);
	CHECK(sigismember(&pending, SIGPIPE) == pending_pipe);
	if (pending_pipe) { sigset_t pipe; sigemptyset(&pipe); sigaddset(&pipe, SIGPIPE); int sig; CHECK(sigwait(&pipe, &sig) == 0 && sig == SIGPIPE); }
	int after_flags = fcntl(STDOUT_FILENO, F_GETFL);
#if defined(__APPLE__)
	CHECK(fcntl(STDOUT_FILENO, F_GETNOSIGPIPE) == no_sigpipe);
	flags &= ~0x00010000; after_flags &= ~0x00010000;
#endif
	CHECK(after_flags == flags);
	for (int fd = 0; fd < 256; fd++) CHECK(fds[fd] == fcntl(fd, F_GETFD));
	int status; errno = 0; CHECK(waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD);
	if (!failures) fprintf(stderr, "auth_bridge_fixture: clean\n");
	return failures ? 1 : 0;
}
