/* Actual persistent adapter with narrow syscall faults and a real executable
 * stdio protocol peer. Packaged-helper checks are driven separately. */
#include "sting/auth_resolver.h"
#include "sting/auth_helper.h"
#include "sting/json.h"
#include "platform.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static _Thread_local int force_epipe, epipe_observed, fail_fcntl_at, fcntl_calls, fast_timeout;
static _Thread_local int64_t clock_offset;
static _Thread_local int queue_notify = -1, queue_timeout, queue_budget, max_poll_timeout;
static atomic_int observed_pid, observed_input, observed_output;
static int notify_fd = -1;
static int fixture_fcntl(int fd, int command, ...);
static ssize_t fixture_write(int fd, const void *p, size_t n);
static int fixture_poll(struct pollfd *p, nfds_t n, int timeout);
static int fixture_sleep(const struct timespec *delay, struct timespec *remaining);
static int64_t fixture_clock(void) { return st_mono_ns() + clock_offset; }
#define fcntl(...) fixture_fcntl(__VA_ARGS__)
#define write(...) fixture_write(__VA_ARGS__)
#define poll(...) fixture_poll(__VA_ARGS__)
#define st_mono_ns(...) fixture_clock(__VA_ARGS__)
#define nanosleep(...) fixture_sleep(__VA_ARGS__)
#include "../src/auth_resolver.c"
#undef nanosleep
#undef st_mono_ns
#undef poll
#undef write
#undef fcntl

static int fixture_fcntl(int fd, int command, ...)
{
	int arg = 0;
	if (command == F_SETFL
#if defined(__APPLE__)
	    || command == F_SETNOSIGPIPE
#endif
	) {
		va_list ap; va_start(ap, command); arg = va_arg(ap, int); va_end(ap);
	}
	fcntl_calls++;
	if (fcntl_calls == fail_fcntl_at) { errno = EPERM; return -1; }
	if (command == F_GETFL) return fcntl(fd, command);
	return fcntl(fd, command, arg);
}

static ssize_t fixture_write(int fd, const void *p, size_t n)
{
	if (force_epipe && fd == backend.input) {
		force_epipe = 0;
		/* Close the real peer's reader after the real writable poll result.
		 * WNOWAIT keeps its PID reserved until production cleanup reaps it. */
		siginfo_t info;
		if (kill(backend.pid, SIGKILL) < 0) return -1;
		int rc;
		do rc = waitid(P_PID, (id_t)backend.pid, &info, WEXITED | WNOWAIT); while (rc < 0 && errno == EINTR);
		if (rc < 0) return -1;
	}
	ssize_t rc = write(fd, p, n);
	if (rc < 0 && errno == EPIPE) epipe_observed++;
	if (rc > 0 && notify_fd >= 0 && fd == backend.input) {
		atomic_store(&observed_pid, backend.pid);
		atomic_store(&observed_input, backend.input);
		atomic_store(&observed_output, backend.output);
		char ready = 'r';
		if (write(notify_fd, &ready, 1) != 1) _exit(91);
	}
	return rc;
}

static int fixture_poll(struct pollfd *p, nfds_t n, int timeout)
{
	if (timeout > max_poll_timeout) max_poll_timeout = timeout;
	int rc = poll(p, n, fast_timeout && timeout > 0 ? 2 : timeout);
	if (fast_timeout && timeout > 0 && rc == 0) clock_offset += RESOLVER_TIMEOUT_NS + 1;
	return rc;
}

static int fixture_sleep(const struct timespec *delay, struct timespec *remaining)
{
	if (queue_timeout) clock_offset += RESOLVER_TIMEOUT_NS + 1;
	if (queue_budget) { clock_offset += RESOLVER_TIMEOUT_NS - 1000000000; queue_budget = 0; }
	if (queue_notify >= 0) {
		char ready = 'q';
		if (write(queue_notify, &ready, 1) != 1) _exit(92);
		queue_notify = -1;
	}
	return nanosleep(delay, remaining);
}

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s (errno=%d)\n", __FILE__, __LINE__, #c, errno); failures++; } } while (0)

static int peer(void)
{
	char *line = NULL; size_t capacity = 0; int count = 0;
	const char *mode = getenv("STING_RESOLVER_PEER_MODE");
	if (!mode) mode = "normal";
	while (getline(&line, &capacity, stdin) > 0) {
		st_arena *a = st_arena_new(0);
		st_json *request = st_json_parse(a, line, strlen(line));
		int64_t id = -1;
		if (!request || st_json_get_int(request, "id", &id) < 0 || id < 1 || id > UINT32_MAX) return 90;
		if (!strcmp(mode, "stall")) { for (;;) pause(); }
		if (!strcmp(mode, "eof")) { st_arena_free(a); break; }
		if (!strcmp(mode, "oversize")) {
			char b[4096]; memset(b, 'x', sizeof b);
			for (size_t n = 0; n < RESOLVER_FRAME_MAX + sizeof b; n += sizeof b)
				if (write(1, b, sizeof b) <= 0) break;
			st_arena_free(a); break;
		}
		st_buf reply = {0};
		st_buf_printf(&reply, "{\"id\":%lld,", (long long)(id + (!strcmp(mode, "bad-id") ? 1 : 0)));
		if (!strcmp(mode, "error")) st_buf_puts(&reply, "\"error\":{\"code\":\"fixture\",\"message\":\"denied\"}");
		else if (!strcmp(mode, "bad-type")) st_buf_puts(&reply, "\"result\":\"private-response-marker\"");
		else if (!strcmp(mode, "null")) st_buf_puts(&reply, "\"result\":null");
		else {
			st_buf_printf(&reply, "\"result\":{\"pid\":%ld,\"count\":%d,\"provider\":", (long)getpid(), ++count);
			st_json_put_cstr(&reply, st_json_get_str(request, "provider"));
			st_buf_puts(&reply, ",\"session\":");
			const char *session = st_json_get_str(request, "session");
			st_json_put_cstr(&reply, session ? session : "");
			st_buf_puts(&reply, "}");
		}
		st_buf_puts(&reply, "}\n");
		if (!strcmp(mode, "unsolicited")) st_buf_puts(&reply, "{}\n");
		if (!strcmp(mode, "bad-json")) { reply.n = 0; st_buf_puts(&reply, "{private-response-marker\n"); }
		if (write(1, reply.p, reply.n) != (ssize_t)reply.n) return 89;
		st_buf_free(&reply); st_arena_free(a);
	}
	free(line);
	return 0;
}

static int64_t result_field(const char *json, const char *key)
{
	st_arena *a = st_arena_new(0);
	st_json *value = json ? st_json_parse(a, json, strlen(json)) : NULL;
	int64_t result = -1;
	if (value) st_json_get_int(value, key, &result);
	st_arena_free(a);
	return result;
}

static pid_t resolve_ok(const char *provider, const char *session, int64_t expected_count)
{
	char *json = NULL;
	CHECK(st_auth_resolver_json(provider, session, &json) == 0 && json != NULL);
	pid_t pid = (pid_t)result_field(json, "pid");
	CHECK(pid == backend.pid && pid > 0);
	if (expected_count > 0) CHECK(result_field(json, "count") == expected_count);
	st_arena *a = st_arena_new(0);
	st_json *value = json ? st_json_parse(a, json, strlen(json)) : NULL;
	const char *p = value ? st_json_get_str(value, "provider") : NULL;
	const char *s = value ? st_json_get_str(value, "session") : NULL;
	CHECK(p && !strcmp(p, provider));
	CHECK(s && !strcmp(s, session ? session : ""));
	st_arena_free(a); free(json);
	return pid;
}

static void clean_backend(void)
{
	shutdown_resolver();
	CHECK(backend.pid == -1 && backend.input == -1 && backend.output == -1 && backend.environment == NULL);
}

static void *worker(void *unused)
{
	(void)unused;
	for (int i = 0; i < 4; i++) {
		char *json = NULL;
		int rc = st_auth_resolver_json("fixture", "parallel", &json);
		bool ok = rc == 0 && json && result_field(json, "pid") > 0;
		free(json);
		if (!ok) return (void *)1;
	}
	return NULL;
}

static volatile sig_atomic_t handled;
static void sigpipe_handler(int sig) { if (sig == SIGPIPE) handled++; }

static void signal_case(int mode)
{
	struct sigaction action = {.sa_handler = mode == 1 ? sigpipe_handler : mode == 2 ? SIG_IGN : SIG_DFL};
	sigemptyset(&action.sa_mask);
	CHECK(sigaction(SIGPIPE, &action, NULL) == 0);
	sigset_t set, before, after, pending;
	sigemptyset(&set); sigaddset(&set, SIGUSR1);
	if (mode == 3) sigaddset(&set, SIGPIPE);
	CHECK(pthread_sigmask(SIG_SETMASK, &set, NULL) == 0);
	if (mode == 3) CHECK(raise(SIGPIPE) == 0);
	CHECK(pthread_sigmask(SIG_SETMASK, NULL, &before) == 0);
	force_epipe = 1; epipe_observed = 0;
	char *json = (char *)1;
	CHECK(st_auth_resolver_json("fixture", "epipe", &json) < 0 && json == NULL);
	CHECK(epipe_observed == 1);
	CHECK(pthread_sigmask(SIG_SETMASK, NULL, &after) == 0 && handled == 0);
	for (int sig = 1; sig < NSIG; sig++) CHECK(sigismember(&before, sig) == sigismember(&after, sig));
	struct sigaction current;
	CHECK(sigaction(SIGPIPE, NULL, &current) == 0 && current.sa_handler == action.sa_handler);
	CHECK(sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE) == (mode == 3));
	if (mode == 3) {
		sigemptyset(&set); sigaddset(&set, SIGPIPE); int sig;
		CHECK(sigwait(&set, &sig) == 0 && sig == SIGPIPE);
	}
	clean_backend();
}

typedef struct { sigset_t mask; int cleaned; bool queued; int notify; } cancel_state;
static void cancelled_cleanup(void *ud)
{
	cancel_state *state = ud;
	sigset_t mask;
	bool ok = pthread_sigmask(SIG_SETMASK, NULL, &mask) == 0;
	for (int sig = 1; sig < NSIG; sig++) {
		/* glibc reserves signals 32/33 for its own threading machinery;
		 * cancellation may block its private signal while running cleanups.
		 * Compare only signals the caller can actually put in a mask. */
		sigset_t probe; sigemptyset(&probe);
		if (sigaddset(&probe, sig) < 0) continue;
		if (sigismember(&mask, sig) != sigismember(&state->mask, sig)) {
			fprintf(stderr, "cancel cleanup: queued=%d signal=%d before=%d after=%d\n", state->queued, sig, sigismember(&state->mask, sig), sigismember(&mask, sig));
			ok = false;
		}
	}
	int rc = pthread_mutex_trylock(&resolver_lock);
	if (!rc) pthread_mutex_unlock(&resolver_lock);
	ok = ok && (state->queued ? rc == EBUSY : rc == 0);
	if (!ok) fprintf(stderr, "cancel cleanup: queued=%d mutex=%d\n", state->queued, rc);
	state->cleaned = ok ? 1 : -1;
}
static void *cancelled_worker(void *ud)
{
	cancel_state *state = ud;
	if (state->queued) queue_notify = state->notify;
	sigset_t blocked; sigemptyset(&blocked); sigaddset(&blocked, SIGUSR1);
	pthread_sigmask(SIG_BLOCK, &blocked, NULL);
	pthread_sigmask(SIG_SETMASK, NULL, &state->mask);
	pthread_cleanup_push(cancelled_cleanup, state);
	char *json = NULL;
	st_auth_resolver_json("fixture", NULL, &json);
	free(json);
	pthread_cleanup_pop(0);
	return NULL;
}

typedef struct { int notify; bool budget, disabled; int rc, max_poll; bool timed_out, mask_ok, cancel_ok; } queued_state;
static void *queued_worker(void *ud)
{
	queued_state *state = ud;
	queue_notify = state->notify;
	queue_timeout = !state->budget; queue_budget = state->budget;
	fast_timeout = state->budget;
	if (state->disabled) pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
	sigset_t before, after;
	sigemptyset(&before); sigaddset(&before, SIGUSR1);
	pthread_sigmask(SIG_BLOCK, &before, NULL);
	pthread_sigmask(SIG_SETMASK, NULL, &before);
	char *json = (char *)1;
	state->rc = st_auth_resolver_json("fixture", NULL, &json);
	state->timed_out = json == NULL && strstr(st_errmsg(), "timed out") != NULL;
	pthread_sigmask(SIG_SETMASK, NULL, &after);
	state->mask_ok = true;
	for (int sig = 1; sig < NSIG; sig++)
		if (sigismember(&before, sig) != sigismember(&after, sig)) state->mask_ok = false;
	int cancel;
	pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &cancel);
	state->cancel_ok = cancel == (state->disabled ? PTHREAD_CANCEL_DISABLE : PTHREAD_CANCEL_ENABLE);
	pthread_setcancelstate(cancel, NULL);
	state->max_poll = max_poll_timeout;
	return NULL;
}

static void tests(void)
{
	char executable[PATH_MAX]; CHECK(st_executable_path(executable, sizeof executable) == 0);
	CHECK(setenv("STING_AUTH_HELPER", executable, 1) == 0);
	CHECK(setenv("STING_RESOLVER_PEER_MODE", "normal", 1) == 0);
	pid_t first = resolve_ok("fixture", "quoted\"\\\nUnicode \xe9\x9b\xaa", 1);
	CHECK(resolve_ok("fixture", NULL, 2) == first);
#if defined(__APPLE__)
	CHECK(fcntl(backend.input, F_GETNOSIGPIPE) == 1);
#endif
	pthread_t threads[8]; size_t started = 0;
	for (; started < ST_ARRAY_LEN(threads); started++) {
		int rc = pthread_create(&threads[started], NULL, worker, NULL); CHECK(rc == 0); if (rc) break;
	}
	for (size_t i = 0; i < started; i++) { void *result = (void *)1; CHECK(pthread_join(threads[i], &result) == 0 && result == NULL); }
	CHECK(resolve_ok("fixture", "after parallel", 35) == first);
	CHECK(setenv("STING_RESOLVER_UNUSED", "changed", 1) == 0);
	pid_t second = resolve_ok("fixture", NULL, 1); CHECK(second != first);
	pid_t forked = fork(); CHECK(forked >= 0);
	if (!forked) { pid_t own = resolve_ok("fixture", "fork child", 1); CHECK(own != second); clean_backend(); _exit(failures ? 1 : 0); }
	if (forked > 0) { int status; CHECK(waitpid(forked, &status, 0) == forked && WIFEXITED(status) && WEXITSTATUS(status) == 0); }
	CHECK(resolve_ok("fixture", "parent alive", 2) == second);
	backend.next_id = UINT32_MAX - 1;
	CHECK(resolve_ok("fixture", "last id", 3) == second && backend.next_id == UINT32_MAX);
	CHECK(resolve_ok("fixture", "new incarnation", 1) != second && backend.next_id == 1);
	clean_backend();
	const char *bad[] = {"bad-id", "bad-json", "bad-type", "unsolicited", "oversize", "eof", "error"};
	for (size_t i = 0; i < ST_ARRAY_LEN(bad); i++) {
		CHECK(setenv("STING_RESOLVER_PEER_MODE", bad[i], 1) == 0);
		char *json = (char *)1; CHECK(st_auth_resolver_json("fixture", NULL, &json) < 0 && json == NULL);
		CHECK(!strstr(st_errmsg(), "private-response-marker")); clean_backend();
	}
	CHECK(setenv("STING_RESOLVER_PEER_MODE", "null", 1) == 0);
	char *json = NULL; CHECK(st_auth_resolver_json("fixture", NULL, &json) == 0 && json && !strcmp(json, "null")); free(json); clean_backend();
	CHECK(setenv("STING_RESOLVER_PEER_MODE", "normal", 1) == 0);
	for (int mode = 0; mode < 4; mode++) {
		pid_t child = fork(); CHECK(child >= 0);
		if (!child) { signal_case(mode); _exit(failures ? 1 : 0); }
		if (child > 0) { int status; CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0); }
	}
	for (int stage = 1; stage <=
#if defined(__APPLE__)
	     5
#else
	     4
#endif
	     ; stage++) {
		fcntl_calls = 0; fail_fcntl_at = stage;
		json = (char *)1; CHECK(st_auth_resolver_json("fixture", NULL, &json) < 0 && json == NULL);
		fail_fcntl_at = 0; clean_backend();
	}
	char *large = st_xmalloc(RESOLVER_FRAME_MAX + 2); memset(large, 'x', RESOLVER_FRAME_MAX + 1); large[RESOLVER_FRAME_MAX + 1] = 0;
	json = (char *)1; CHECK(st_auth_resolver_json(large, NULL, &json) < 0 && json == NULL); free(large); clean_backend();
	CHECK(setenv("STING_RESOLVER_PEER_MODE", "stall", 1) == 0);
	fast_timeout = 1; json = (char *)1;
	CHECK(st_auth_resolver_json("fixture", NULL, &json) < 0 && json == NULL && strstr(st_errmsg(), "timed out"));
	fast_timeout = 0; clock_offset = 0; clean_backend();
	int notify[2]; CHECK(st_pipe_cloexec(notify) == 0); notify_fd = notify[1];
	cancel_state state = {0}; pthread_t thread;
	CHECK(pthread_create(&thread, NULL, cancelled_worker, &state) == 0);
	char ready; CHECK(read(notify[0], &ready, 1) == 1);
	pid_t active_pid = atomic_load(&observed_pid);
	int active_input = atomic_load(&observed_input), active_output = atomic_load(&observed_output);
	/* Queue cancellation must finish while the active owner is still stalled.
	 * Its cleanup must neither unlock that owner nor discard its helper. */
	int queued_notify[2]; CHECK(st_pipe_cloexec(queued_notify) == 0);
	cancel_state queued = {.queued = true, .notify = queued_notify[1]}; pthread_t waiter;
	CHECK(pthread_create(&waiter, NULL, cancelled_worker, &queued) == 0);
	CHECK(read(queued_notify[0], &ready, 1) == 1);
	CHECK(pthread_cancel(waiter) == 0); void *queued_result = NULL;
	CHECK(pthread_join(waiter, &queued_result) == 0 && queued_result == PTHREAD_CANCELED && queued.cleaned == 1);
	queued_state expired = {.notify = queued_notify[1]};
	CHECK(pthread_create(&waiter, NULL, queued_worker, &expired) == 0);
	CHECK(read(queued_notify[0], &ready, 1) == 1);
	CHECK(pthread_join(waiter, NULL) == 0 && expired.rc < 0 && expired.timed_out && expired.mask_ok && expired.cancel_ok);
	CHECK(expired.max_poll == 0);
	queued_state disabled = {.notify = queued_notify[1], .disabled = true};
	CHECK(pthread_create(&waiter, NULL, queued_worker, &disabled) == 0);
	CHECK(read(queued_notify[0], &ready, 1) == 1);
	CHECK(pthread_join(waiter, NULL) == 0 && disabled.rc < 0 && disabled.timed_out && disabled.mask_ok && disabled.cancel_ok);
	siginfo_t info = {0};
	CHECK(waitid(P_PID, (id_t)active_pid, &info, WEXITED | WNOHANG | WNOWAIT) == 0 && info.si_pid == 0);
	CHECK(fcntl(active_input, F_GETFD) >= 0 && fcntl(active_output, F_GETFD) >= 0);
	CHECK(pthread_mutex_trylock(&resolver_lock) == EBUSY);
	close(queued_notify[0]); close(queued_notify[1]);
	CHECK(pthread_cancel(thread) == 0); void *result = NULL;
	CHECK(pthread_join(thread, &result) == 0 && result == PTHREAD_CANCELED && state.cleaned == 1);
	notify_fd = -1; close(notify[0]); close(notify[1]); clean_backend();
	/* Spend 119 seconds of the synthetic budget in the queue, then release
	 * ownership: the exchange must receive <=1 second, not a fresh 120. */
	CHECK(st_pipe_cloexec(queued_notify) == 0);
	CHECK(pthread_mutex_lock(&resolver_lock) == 0);
	queued_state budget = {.notify = queued_notify[1], .budget = true};
	CHECK(pthread_create(&waiter, NULL, queued_worker, &budget) == 0);
	CHECK(read(queued_notify[0], &ready, 1) == 1);
	CHECK(pthread_mutex_unlock(&resolver_lock) == 0);
	CHECK(pthread_join(waiter, NULL) == 0 && budget.rc < 0 && budget.timed_out && budget.mask_ok && budget.cancel_ok);
	CHECK(budget.max_poll > 0 && budget.max_poll <= 1000);
	close(queued_notify[0]); close(queued_notify[1]); clean_backend();
	CHECK(setenv("STING_RESOLVER_PEER_MODE", "normal", 1) == 0);
	resolve_ok("fixture", "after cancel", 1); clean_backend();
}

int main(int argc, char **argv)
{
	alarm(30);
	if (argc == 3 && !strcmp(argv[1], "resolve-server") && !strcmp(argv[2], "--stdio")) return peer();
	if (argc == 2 && !strcmp(argv[1], "--real")) {
		char *json = NULL;
		if (st_auth_resolver_json("openai", NULL, &json) < 0) { fprintf(stderr, "%s\n", st_errmsg()); return 1; }
		pid_t pid = backend.pid;
		CHECK(json && !strcmp(json, "[]")); free(json);
		backend.next_id = UINT32_MAX - 1;
		json = NULL; CHECK(st_auth_resolver_json("openai", NULL, &json) == 0 && json && !strcmp(json, "[]") && backend.pid == pid); free(json);
		json = NULL; CHECK(st_auth_resolver_json("openai", NULL, &json) == 0 && json && !strcmp(json, "[]") && backend.pid != pid && backend.next_id == 1); free(json);
		pid = backend.pid;
		puts("READY_IMPORT"); fflush(stdout);
		char control[32];
		if (!fgets(control, sizeof control, stdin)) { clean_backend(); return 1; }
		json = NULL; CHECK(st_auth_resolver_json("openai", NULL, &json) == 0 && json && backend.pid == pid);
		st_arena *a = st_arena_new(0);
		st_json *rows = json ? st_json_parse(a, json, strlen(json)) : NULL;
		const char *token = rows && rows->type == ST_JSON_ARRAY && rows->n == 1 ? st_json_get_str(rows->child, "token") : NULL;
		CHECK(token && !strcmp(token, "resolver-fixture-access-only"));
		CHECK(json && !strstr(json, "refresh"));
		st_arena_free(a); if (json) { st_secure_zero(json, strlen(json)); free(json); }
		puts("READY_LOGOUT"); fflush(stdout);
		if (!fgets(control, sizeof control, stdin)) { clean_backend(); return 1; }
		json = NULL; CHECK(st_auth_resolver_json("openai", NULL, &json) == 0 && json && !strcmp(json, "[]") && backend.pid == pid); free(json);
		clean_backend(); if (!failures) puts("real resolver: reuse, uint32 rollover, imported fixture credential and logout revalidation passed"); return failures ? 1 : 0;
	}
	if (argc != 1) return 2;
	int before[256]; for (int fd = 0; fd < 256; fd++) before[fd] = fcntl(fd, F_GETFD);
	tests();
	for (int fd = 0; fd < 256; fd++) CHECK(before[fd] == fcntl(fd, F_GETFD));
	if (!failures) puts("auth_resolver_fixture: ok (reuse, concurrency, protocol bounds, restart, fork, SIGPIPE, active/queued cancellation, shared deadline and cleanup)");
	return failures ? 1 : 0;
}
