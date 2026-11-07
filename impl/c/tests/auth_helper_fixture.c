/* The actual launcher, plus a deterministic executable protocol peer. The
 * Python harness separately exercises the unchanged packaged helper. */
#include "sting/auth_helper.h"
#include "platform.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static _Thread_local int fail_path, fail_pipe_at, pipe_calls, fail_move, wipe_calls, bad_wipe;
static int fixture_path(char *out, size_t size)
{
	if (fail_path) { fail_path = 0; errno = EIO; return -1; }
	return st_executable_path(out, size);
}
static int fixture_pipe(int fd[2])
{
	pipe_calls++;
	if (pipe_calls == fail_pipe_at) { errno = EMFILE; return -1; }
	return st_pipe_cloexec(fd);
}
static int fixture_move(int fd, int command, int minimum)
{
	if (fail_move && command == F_DUPFD_CLOEXEC) { fail_move = 0; errno = EMFILE; return -1; }
	return fcntl(fd, command, minimum);
}
static void fixture_zero(void *p, size_t n)
{
	st_secure_zero(p, n);
	wipe_calls++;
	const unsigned char *bytes = p;
	for (size_t i = 0; i < n; i++) if (bytes[i]) bad_wipe = 1;
}
#define st_executable_path(...) fixture_path(__VA_ARGS__)
#define st_pipe_cloexec(...) fixture_pipe(__VA_ARGS__)
#define fcntl(...) fixture_move(__VA_ARGS__)
#define st_secure_zero(...) fixture_zero(__VA_ARGS__)
#include "../src/auth_helper.c"
#undef st_executable_path
#undef st_pipe_cloexec
#undef fcntl
#undef st_secure_zero

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s (errno=%d)\n", __FILE__, __LINE__, #c, errno); failures++; } } while (0)

static int peer(const char *mode)
{
	if (!strcmp(mode, "bad-json")) { puts("not json"); return 0; }
	if (!strcmp(mode, "signal")) { raise(SIGTERM); return 99; }
	if (!strcmp(mode, "json-error")) { puts("{\"ok\":false}"); return 3; }
	if (!strcmp(mode, "json-ok")) { puts("{\"ok\":true}"); return 0; }
	if (strcmp(mode, "exchange")) return 98;
	char input[5] = {0};
	size_t used = 0;
	while (used < 4) {
		ssize_t n = read(0, input + used, 4 - used);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) return 97;
		used += (size_t)n;
	}
	if (strcmp(input, "ping") || !getenv("STING_PRIVATE_TEST") ||
	    strcmp(getenv("STING_PRIVATE_TEST"), "child-value") ||
	    !getenv("STING_AUTH_IMPORT_LEGACY") || strcmp(getenv("STING_AUTH_IMPORT_LEGACY"), "1") ||
	    getpgrp() != getpid()) return 96;
	sigset_t mask;
	if (sigprocmask(SIG_SETMASK, NULL, &mask) < 0) return 95;
	const int sigs[] = {SIGINT, SIGTERM, SIGPIPE};
	for (size_t i = 0; i < ST_ARRAY_LEN(sigs); i++) {
		struct sigaction action;
		if (sigaction(sigs[i], NULL, &action) < 0 || action.sa_handler != SIG_DFL || sigismember(&mask, sigs[i]) != 0) return 94;
	}
	/* Sanitizer runtimes may open their own CLOEXEC descriptors at startup.
	 * Compare an independently exec'ed identical runtime baseline, rather
	 * than mistaking newly opened runtime fds for inherited launcher pipes. */
	const char *baseline = getenv("STING_TEST_PEER_FDS");
	if (!baseline || strlen(baseline) != 253) return 92;
	for (int fd = 3; fd < 256; fd++) {
		int flags = fcntl(fd, F_GETFD);
		char state = flags < 0 ? '-' : (flags & FD_CLOEXEC ? 'c' : 'o');
		if (baseline[fd - 3] != state) return 93;
	}
	puts("{\"ok\":true,\"exchange\":true}");
	return 0;
}

static bool wait_child(pid_t pid, int expected)
{
	int status;
	pid_t got;
	do got = waitpid(pid, &status, 0); while (got < 0 && errno == EINTR);
	bool ok = got == pid && WIFEXITED(status) && WEXITSTATUS(status) == expected;
	if (!ok) fprintf(stderr, "fixture child status=%d expected=%d\n", got == pid ? status : -1, expected);
	return ok;
}

static void read_all(int fd, st_buf *bytes)
{
	char b[4096];
	for (;;) {
		ssize_t n = read(fd, b, sizeof b);
		if (n < 0 && errno == EINTR) continue;
		CHECK(n >= 0);
		if (n <= 0) break;
		st_buf_put(bytes, b, (size_t)n);
	}
}

static void launch_faults(void)
{
	char helper[PATH_MAX];
	CHECK(st_executable_path(helper, sizeof helper) == 0);
	for (int stage = 0; stage < 3; stage++) {
		int before[256];
		for (int fd = 0; fd < 256; fd++) before[fd] = fcntl(fd, F_GETFD);
		fail_path = stage == 0;
		fail_pipe_at = stage;
		pipe_calls = wipe_calls = bad_wipe = 0;
		if (stage == 0) CHECK(unsetenv("STING_AUTH_HELPER") == 0);
		int output = -10, input = -11;
		const char *args[] = {"--fixture-child", "json-ok"};
		pid_t spawned = st_auth_helper_spawn(2, args, &output, &input, "STING_PRIVATE_TEST", "private fault fixture");
		CHECK(spawned < 0);
		CHECK(output == -10 && input == -11);
		if (spawned > 0) { close(input); close(output); CHECK(wait_child(spawned, 0)); }
		if (stage == 0) CHECK(setenv("STING_AUTH_HELPER", helper, 1) == 0);
		CHECK(!bad_wipe && wipe_calls == (stage == 0 ? 0 : 1));
		for (int fd = 0; fd < 256; fd++) CHECK(before[fd] == fcntl(fd, F_GETFD));
	}
	fail_pipe_at = 0;
	pid_t pid = fork(); CHECK(pid >= 0);
	if (!pid) {
		close(0); fail_move = 1; wipe_calls = bad_wipe = 0;
		int before[256];
		for (int fd = 0; fd < 256; fd++) before[fd] = fcntl(fd, F_GETFD);
		int output = -10, input = -11;
		const char *args[] = {"--fixture-child", "json-ok"};
		bool ok = st_auth_helper_spawn(2, args, &output, &input, "STING_PRIVATE_TEST", "private fault fixture") < 0 &&
			output == -10 && input == -11 && wipe_calls == 1 && !bad_wipe;
		for (int fd = 0; fd < 256; fd++) ok = ok && before[fd] == fcntl(fd, F_GETFD);
		_exit(ok ? 0 : 1);
	}
	if (pid > 0) CHECK(wait_child(pid, 0));
}

static void *concurrent_launches(void *unused)
{
	(void)unused;
	for (int i = 0; i < 4; i++) {
		char *json = NULL;
		const char *args[] = {"--fixture-child", "json-ok"};
		int rc = st_auth_helper_json(2, args, &json);
		bool ok = rc == 0 && json && strstr(json, "\"ok\":true");
		free(json);
		if (!ok || bad_wipe) return (void *)1;
	}
	return NULL;
}

static void launch_tests(void)
{
	char executable[PATH_MAX];
	CHECK(st_executable_path(executable, sizeof executable) == 0);
	CHECK(setenv("STING_AUTH_HELPER", executable, 1) == 0);
	CHECK(setenv("STING_AUTH_IMPORT_LEGACY", "0", 1) == 0);
	CHECK(setenv("STING_PRIVATE_TEST", "parent-value", 1) == 0);
	launch_faults();
	sigset_t old_mask, blocked;
	sigemptyset(&blocked);
	const int sigs[] = {SIGINT, SIGTERM, SIGPIPE};
	struct sigaction previous[ST_ARRAY_LEN(sigs)];
	for (size_t i = 0; i < ST_ARRAY_LEN(sigs); i++) {
		struct sigaction action = {.sa_handler = SIG_IGN};
		sigemptyset(&action.sa_mask);
		CHECK(sigaction(sigs[i], &action, &previous[i]) == 0);
		sigaddset(&blocked, sigs[i]);
	}
	CHECK(sigprocmask(SIG_BLOCK, &blocked, &old_mask) == 0);
#if defined(__APPLE__)
	/* Deterministically hold the pipe()+fcntl race window open, as though
	 * another thread had just created its pipe but not set CLOEXEC yet. */
	int unnamed[2]; CHECK(pipe(unnamed) == 0);
#endif
	int output = -10, input = -11;
	const char *args[] = {"--fixture-child", "exchange"};
	pid_t pid = st_auth_helper_spawn(2, args, &output, &input, "STING_PRIVATE_TEST", "child-value");
	CHECK(pid > 0 && output > 2 && input > 2);
	if (pid > 0) {
		CHECK((fcntl(output, F_GETFD) & FD_CLOEXEC) && (fcntl(input, F_GETFD) & FD_CLOEXEC));
		CHECK(write(input, "ping", 4) == 4);
		close(input);
		st_buf bytes = {0}; read_all(output, &bytes); close(output);
		CHECK(wait_child(pid, 0));
		CHECK(bytes.p && strstr(bytes.p, "\"exchange\":true"));
		st_buf_free(&bytes);
	}
#if defined(__APPLE__)
	close(unnamed[0]); close(unnamed[1]);
#endif
	CHECK(!strcmp(getenv("STING_PRIVATE_TEST"), "parent-value"));
	CHECK(!strcmp(getenv("STING_AUTH_IMPORT_LEGACY"), "0"));
	for (size_t i = 0; i < ST_ARRAY_LEN(sigs); i++) {
		struct sigaction current;
		CHECK(sigaction(sigs[i], NULL, &current) == 0 && current.sa_handler == SIG_IGN);
		CHECK(sigaction(sigs[i], &previous[i], NULL) == 0);
	}
	CHECK(sigprocmask(SIG_SETMASK, &old_mask, NULL) == 0);
	const char *modes[] = {"json-ok", "json-error", "bad-json", "signal"};
	const int codes[] = {0, 3, -1, -1};
	for (size_t i = 0; i < ST_ARRAY_LEN(modes); i++) {
		const char *argv[] = {"--fixture-child", modes[i]};
		char *json = (char *)1;
		CHECK(st_auth_helper_json(2, argv, &json) == codes[i]);
		if (codes[i] >= 0) { CHECK(json && strstr(json, "\"ok\":")); free(json); }
		else CHECK(json == NULL);
	}
	output = -10; input = -11;
	CHECK(st_auth_helper_spawn(129, NULL, &output, &input, NULL, NULL) < 0 && output == -10 && input == -11);
	CHECK(setenv("STING_AUTH_HELPER", "/nonexistent/sting-auth", 1) == 0);
	CHECK(st_auth_helper_spawn(0, NULL, &output, &input, NULL, NULL) < 0 && output == -10 && input == -11);
	CHECK(setenv("STING_AUTH_HELPER", executable, 1) == 0);
	for (int closed = 0; closed < 8; closed++) {
		pid_t child = fork(); CHECK(child >= 0);
		if (!child) {
			for (int fd = 0; fd < 3; fd++) if (closed & (1 << fd)) close(fd);
			char *json = NULL;
			const char *argv[] = {"--fixture-child", "json-ok"};
			int rc = st_auth_helper_json(2, argv, &json);
			bool ok = rc == 0 && json && strstr(json, "\"ok\":true");
			free(json); _exit(ok ? 0 : 1);
		}
		if (child > 0) CHECK(wait_child(child, 0));
	}
	pthread_t threads[8]; size_t started = 0;
	for (; started < ST_ARRAY_LEN(threads); started++) {
		int rc = pthread_create(&threads[started], NULL, concurrent_launches, NULL);
		CHECK(rc == 0);
		if (rc) break;
	}
	for (size_t i = 0; i < started; i++) {
		void *result = (void *)1;
		CHECK(pthread_join(threads[i], &result) == 0 && result == NULL);
	}
	unsigned char secret[35]; memset(secret, 0x5a, sizeof secret);
	st_secure_zero(secret + 1, sizeof secret - 2);
	CHECK(secret[0] == 0x5a && secret[sizeof secret - 1] == 0x5a);
	for (size_t i = 1; i + 1 < sizeof secret; i++) CHECK(secret[i] == 0);
	st_secure_zero(NULL, 0);
}

int main(int argc, char **argv)
{
	alarm(20);
	if (argc == 2 && !strcmp(argv[1], "--fixture-fd-baseline")) {
		for (int fd = 3; fd < 256; fd++) {
			int flags = fcntl(fd, F_GETFD);
			putchar(flags < 0 ? '-' : (flags & FD_CLOEXEC ? 'c' : 'o'));
		}
		putchar('\n'); return 0;
	}
	if (argc == 3 && !strcmp(argv[1], "--fixture-child")) return peer(argv[2]);
	if (argc >= 2 && !strcmp(argv[1], "--json")) {
		char *json = NULL;
		int rc = st_auth_helper_json((size_t)argc - 2, (const char *const *)argv + 2, &json);
		if (rc < 0) { fprintf(stderr, "%s\n", st_errmsg()); return 1; }
		if (json) { fputs(json, stdout); free(json); }
		return rc;
	}
	if (argc >= 2 && !strcmp(argv[1], "--exec")) {
		st_auth_helper_exec((size_t)argc - 2, (const char *const *)argv + 2);
		fprintf(stderr, "%s\n", st_errmsg()); return 1;
	}
	if (argc != 1) return 2;
	int before[256];
	for (int fd = 0; fd < 256; fd++) before[fd] = fcntl(fd, F_GETFD);
	launch_tests();
	for (int fd = 0; fd < 256; fd++) CHECK(before[fd] == fcntl(fd, F_GETFD));
	if (!failures) puts("auth_helper_fixture: ok (real spawn/JSON, private env, signals, pgroup, CLOEXEC, closed stdio, wipe and cleanup)");
	return failures ? 1 : 0;
}
