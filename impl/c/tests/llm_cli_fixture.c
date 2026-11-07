/* Actual LLM CLI and model transport; only signal setup failures are injected.
 * Local HTTP peers and a private environment are supplied by the Python driver. */
#include "sting/llm.h"
#include "sting/signals.h"
#include "sting/config.h"
#include "sting/term.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *fault;
static bool output_notified;
static void fixture_output(st_out *output, const void *p, size_t n)
{
	st_out_write(output, p, n);
	const char *notify = getenv("STING_LLM_FIXTURE_NOTIFY");
	if (notify && !output_notified && st_out_pending(output) >= (128u << 10)) {
		output_notified = true;
		if (write(atoi(notify), "q", 1) != 1) _exit(91);
	}
}
static st_signals *fixture_source(const sigset_t *set)
{
	if (fault && !strcmp(fault, "source")) { errno = EMFILE; return NULL; }
	return st_signals_new(set);
}
static int fixture_watch(st_loop *l, int fd, uint32_t ev, st_fd_cb cb, void *ud)
{
	if (fault && !strcmp(fault, "watch")) { st_seterr("injected signal watch failure"); return -1; }
	return st_loop_add_fd(l, fd, ev, cb, ud);
}
#define st_signals_new fixture_source
#define st_loop_add_fd fixture_watch
#define st_out_write fixture_output
#include "../src/llm.c"
#undef st_out_write
#undef st_loop_add_fd
#undef st_signals_new

static volatile sig_atomic_t handled;
static void caller_handler(int sig) { (void)sig; handled++; }
static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

int main(int argc, char **argv)
{
	alarm(20);
	if (argc < 2) return 2;
	fault = getenv("STING_LLM_FIXTURE_FAULT");
	int output_flags = fcntl(STDOUT_FILENO, F_GETFL);
#if defined(__APPLE__)
	int no_sigpipe = fcntl(STDOUT_FILENO, F_GETNOSIGPIPE);
#endif
	int watched[] = {SIGINT, SIGTERM, SIGHUP, SIGPIPE};
	struct sigaction actions[4];
	for (size_t i = 0; i < ST_ARRAY_LEN(watched); i++) {
		struct sigaction action = {.sa_handler = caller_handler, .sa_flags = SA_RESTART};
		if (getenv("STING_LLM_FIXTURE_IGNORE")) action.sa_handler = SIG_IGN;
		if (watched[i] == SIGPIPE && getenv("STING_LLM_FIXTURE_DEFAULT_PIPE")) action.sa_handler = SIG_DFL;
		sigemptyset(&action.sa_mask); sigaddset(&action.sa_mask, SIGUSR2);
		CHECK(sigaction(watched[i], &action, NULL) == 0);
		CHECK(sigaction(watched[i], NULL, &actions[i]) == 0);
	}
	sigset_t before, after;
	sigemptyset(&before); sigaddset(&before, SIGUSR1); sigaddset(&before, SIGINT);
	bool pending_pipe = getenv("STING_LLM_FIXTURE_PENDING_PIPE") != NULL;
	if (pending_pipe) sigaddset(&before, SIGPIPE);
	CHECK(pthread_sigmask(SIG_SETMASK, &before, NULL) == 0);
	if (pending_pipe) CHECK(raise(SIGPIPE) == 0);
	int fds[256]; for (int fd = 0; fd < 256; fd++) fds[fd] = fcntl(fd, F_GETFD);
	st_config *config = NULL;
	CHECK(st_config_load(NULL, &config) == 0);
	if (!config) return 1;
	st_config_set_current(config);
	st_signals *owner = NULL;
	if (fault && !strcmp(fault, "busy")) {
		sigset_t set; sigemptyset(&set); sigaddset(&set, SIGTERM);
		owner = st_signals_new(&set); CHECK(owner != NULL);
	}
	int calls = getenv("STING_LLM_FIXTURE_REPEAT") ? 2 : 1;
	for (int i = 0; i < calls; i++) {
		int rc = cmd_llm(argc - 1, argv + 1);
		CHECK(rc == (getenv("STING_LLM_FIXTURE_EXPECT_FAIL") ? 1 : 0));
	}
	if (owner) { CHECK(fcntl(st_signals_fd(owner), F_GETFD) >= 0); CHECK(st_signals_close(owner, true) == 0); }
	CHECK(pthread_sigmask(SIG_SETMASK, NULL, &after) == 0);
	for (int sig = 1; sig < NSIG; sig++) CHECK(sigismember(&before, sig) == sigismember(&after, sig));
	for (size_t i = 0; i < ST_ARRAY_LEN(watched); i++) {
		struct sigaction action; CHECK(sigaction(watched[i], NULL, &action) == 0);
		CHECK(action.sa_handler == actions[i].sa_handler && action.sa_flags == actions[i].sa_flags);
		for (int sig = 1; sig < NSIG; sig++) CHECK(sigismember(&action.sa_mask, sig) == sigismember(&actions[i].sa_mask, sig));
	}
	CHECK(handled == 0);
	sigset_t pending; CHECK(sigpending(&pending) == 0);
	CHECK(sigismember(&pending, SIGPIPE) == pending_pipe);
	if (pending_pipe) {
		sigset_t pipe; sigemptyset(&pipe); sigaddset(&pipe, SIGPIPE); int sig;
		CHECK(sigwait(&pipe, &sig) == 0 && sig == SIGPIPE);
	}
	int after_flags = fcntl(STDOUT_FILENO, F_GETFL);
#if defined(__APPLE__)
	CHECK(fcntl(STDOUT_FILENO, F_GETNOSIGPIPE) == no_sigpipe);
	output_flags &= ~0x00010000; after_flags &= ~0x00010000; /* FWASWRITTEN */
#endif
	CHECK(after_flags == output_flags);
	for (int fd = 0; fd < 256; fd++) CHECK(fds[fd] == fcntl(fd, F_GETFD));
	st_config_set_current(NULL); st_config_free(config);
	if (!failures) fprintf(stderr, "llm_cli_fixture: clean\n");
	return failures ? 1 : 0;
}
