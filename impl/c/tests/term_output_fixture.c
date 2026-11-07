/* Real term.c output owner with narrow syscall/readiness/deadline shims. No
 * copied queue algorithm. Separate children isolate resource/descriptor tests. */
#include "sting/term.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <unistd.h>

enum {REAL, SHORT, INTERRUPT, ZERO, HARD, AGAIN, PART_ERROR, CAPTURE, INTERRUPT_FOREVER};
static int mode, target = -1, calls, fcntl_failure, watch_failure;
static bool fast_stall, slow_capture;
static int stall_arms;
#if !defined(__APPLE__)
static int pending_failure;
static int fixture_pending(sigset_t *set)
{
	if (pending_failure) { pending_failure = 0; errno = EIO; return -1; }
	return sigpending(set);
}
#endif
static st_buf captured;
static ssize_t fixture_write(int fd, const void *p, size_t n)
{
	if (fd != target) return write(fd, p, n);
	calls++;
	if (mode == ZERO) return 0;
	if (mode == HARD || (mode == PART_ERROR && calls > 1)) { errno = EIO; return -1; }
	if (mode == AGAIN) { errno = EAGAIN; return -1; }
	if (mode == INTERRUPT_FOREVER) { errno = EINTR; return -1; }
	if (mode == INTERRUPT && calls <= 5) { errno = EINTR; return -1; }
	if (mode == CAPTURE) {
		if (slow_capture) usleep(5000);
		st_buf_put(&captured, p, n); return (ssize_t)n;
	}
	if ((mode == SHORT || mode == PART_ERROR) && n > 3) n = 3;
	return write(fd, p, n);
}
static int fixture_fcntl(int fd, int command, ...)
{
	int argument = 0;
	bool argument_command = command == F_SETFL || command == F_DUPFD_CLOEXEC;
#if defined(__APPLE__)
	argument_command = argument_command || command == F_SETNOSIGPIPE;
#endif
	if (argument_command) {
		va_list args; va_start(args, command); argument = va_arg(args, int); va_end(args);
	}
	if (command == fcntl_failure) { fcntl_failure = 0; errno = EMFILE; return -1; }
	if (argument_command) return fcntl(fd, command, argument);
	return fcntl(fd, command);
}
static int fixture_add(st_loop *loop, int fd, uint32_t events, st_fd_cb cb, void *ud)
{
	if (watch_failure) { watch_failure = 0; errno = ENOMEM; return -1; }
	return st_loop_add_fd(loop, fd, events, cb, ud);
}
static uint64_t fixture_timer(st_loop *loop, int64_t delay, st_timer_cb cb, void *ud)
{
	if (delay == ST_OUT_STALL_NS) { stall_arms++; if (fast_stall) delay = 2000000; }
	return st_loop_timer(loop, delay, cb, ud);
}
#define write(...) fixture_write(__VA_ARGS__)
#define fcntl(...) fixture_fcntl(__VA_ARGS__)
#define st_loop_add_fd(...) fixture_add(__VA_ARGS__)
#define st_loop_timer(...) fixture_timer(__VA_ARGS__)
#define sigpending(...) fixture_pending(__VA_ARGS__)
#include "../src/term.c"
#undef sigpending
#undef st_loop_timer
#undef st_loop_add_fd
#undef fcntl
#undef write

static int failures, notifications, notified_errno;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s (errno=%d)\n", __FILE__, __LINE__, #c, errno); failures++; } } while (0)
static void failed(void *ud, int error)
{
	notifications++; notified_errno = error;
	if (ud) st_loop_stop(ud);
}
static void stop(st_loop *loop, void *ud) { (void)ud; st_loop_stop(loop); }
static void run_for(st_loop *loop, int64_t ns)
{
	uint64_t timer = st_loop_timer(loop, ns, stop, NULL);
	CHECK(st_loop_run(loop) == 0);
	st_loop_cancel_timer(loop, timer);
}
static void fill(int fd)
{
	char bytes[4096]; memset(bytes, 'f', sizeof bytes);
	for (;;) {
		ssize_t n = write(fd, bytes, sizeof bytes);
		if (n < 0 && errno == EINTR) continue;
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
		if (n <= 0) { CHECK(false); return; }
	}
}
static size_t drain(int fd, st_buf *out)
{
	char bytes[8192]; size_t total = 0;
	for (;;) {
		ssize_t n = read(fd, bytes, sizeof bytes);
		if (n < 0 && errno == EINTR) continue;
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return total;
		if (n <= 0) { CHECK(false); return total; }
		total += (size_t)n;
		if (out) st_buf_put(out, bytes, (size_t)n);
	}
}
static st_out *writer(st_loop *loop, int pipefd[2])
{
	if (pipe(pipefd) < 0) _exit(90);
	int flags = fcntl(pipefd[0], F_GETFL);
	CHECK(fcntl(pipefd[0], F_SETFL, flags | O_NONBLOCK) == 0);
	st_out *out = st_out_new(loop, pipefd[1]);
	CHECK(st_out_error(out) == 0 && out->fd != pipefd[1] && (fcntl(out->fd, F_GETFD) & FD_CLOEXEC));
	target = out->fd;
	return out;
}
static void finish(st_loop *loop, st_out *out, int p[2])
{
	int owned = out->fd;
	st_out_free(out);
	CHECK(fcntl(owned, F_GETFD) < 0 && errno == EBADF);
	CHECK(fcntl(p[1], F_GETFD) >= 0 && !(fcntl(p[1], F_GETFL) & O_NONBLOCK));
	run_for(loop, 1000000); /* cancelled timers/watches must not use freed state */
	close(p[0]); close(p[1]); st_loop_free(loop);
}
static void backpressure(void)
{
	st_loop *loop = st_loop_new(); int p[2]; st_out *out = writer(loop, p);
	st_out_on_error(out, failed, NULL); fill(p[1]);
	st_out_puts(out, "after-full-pipe");
	int64_t began = st_mono_ns(); st_out_flush(out);
	CHECK(st_mono_ns() - began < 100000000 && st_out_pending(out) == 15 && out->watching);
	run_for(loop, 10000000); /* real kernel stall must not prevent timer/control work */
	CHECK(!notifications && st_out_pending(out) == 15);
	CHECK(drain(p[0], NULL) > 0);
	run_for(loop, 10000000);
	st_buf bytes = {0}; drain(p[0], &bytes);
	CHECK(bytes.n == 15 && !memcmp(bytes.p, "after-full-pipe", 15) && !out->watching && !out->stall_timer);
	st_buf_free(&bytes); finish(loop, out, p);
}
static void partial_and_interrupt(void)
{
	for (int selected = SHORT; selected <= INTERRUPT; selected++) {
		st_loop *loop = st_loop_new(); int p[2]; st_out *out = writer(loop, p); mode = selected; calls = 0;
		const char *text = "partial writes and EINTR preserve every byte";
		st_out_puts(out, text); st_out_flush(out); run_for(loop, 10000000);
		st_buf bytes = {0}; drain(p[0], &bytes);
		CHECK(st_out_pending(out) == 0 && bytes.n == strlen(text) && !memcmp(bytes.p, text, bytes.n));
		CHECK(!st_out_error(out)); st_buf_free(&bytes); finish(loop, out, p);
	}
	st_loop *loop = st_loop_new(); int p[2]; st_out *out = writer(loop, p);
	mode = INTERRUPT_FOREVER; calls = notifications = 0; fast_stall = true;
	st_out_on_error(out, failed, NULL); st_out_puts(out, "interrupted"); st_out_flush(out);
	CHECK(calls == 16 && st_out_pending(out) == 11 && !st_out_error(out));
	run_for(loop, 10000000);
	CHECK(notifications == 1 && st_out_error(out) == ETIMEDOUT);
	finish(loop, out, p);
}
static void write_errors(void)
{
	for (int selected = ZERO; selected <= PART_ERROR; selected++) {
		if (selected == AGAIN) continue;
		st_loop *loop = st_loop_new(); int p[2]; st_out *out = writer(loop, p);
		mode = selected; calls = notifications = 0; st_out_on_error(out, failed, NULL);
		st_out_puts(out, "abcdef"); st_out_flush(out);
		CHECK(st_out_error(out) == EIO && notifications == 1 && notified_errno == EIO);
		CHECK(st_out_pending(out) == 0 && !out->watching);
		st_out_write(out, "", SIZE_MAX); st_out_on_error(out, failed, NULL); st_out_flush(out);
		CHECK(notifications == 1 && calls == (selected == PART_ERROR ? 2 : 1));
		st_buf bytes = {0}; drain(p[0], &bytes);
		CHECK(bytes.n == (selected == PART_ERROR ? 3u : 0u));
		if (bytes.n) CHECK(!memcmp(bytes.p, "abc", 3));
		st_buf_free(&bytes); finish(loop, out, p);
	}
}
static void deadline_and_watch_failure(void)
{
	for (int bad_watch = 0; bad_watch <= 1; bad_watch++) {
		st_loop *loop = st_loop_new(); int p[2]; st_out *out = writer(loop, p);
		fill(p[1]); notifications = stall_arms = 0; fast_stall = true;
		st_out_on_error(out, failed, NULL); watch_failure = bad_watch;
		st_out_puts(out, "blocked"); st_out_flush(out);
		if (!bad_watch) run_for(loop, 10000000);
		CHECK(notifications == 1 && st_out_error(out) == (bad_watch ? ENOMEM : ETIMEDOUT));
		CHECK(stall_arms == (bad_watch ? 0 : 1) && st_out_pending(out) == 0);
		finish(loop, out, p);
	}
}
static void overflow_and_construction(void)
{
	st_loop *loop = st_loop_new(); int p[2]; st_out *out = writer(loop, p);
	notifications = 0; st_out_write(out, "", SIZE_MAX); /* reject before allocation or reading p */
	CHECK(st_out_error(out) == ENOBUFS && st_out_pending(out) == 0);
	st_out_on_error(out, failed, NULL); st_out_on_error(out, failed, NULL);
	CHECK(notifications == 1 && notified_errno == ENOBUFS); finish(loop, out, p);
	int commands[] = {F_DUPFD_CLOEXEC, F_GETFL, F_SETFL};
	for (size_t i = 0; i < ST_ARRAY_LEN(commands); i++) {
		loop = st_loop_new(); CHECK(pipe(p) == 0);
		fcntl_failure = commands[i]; notifications = 0;
		out = st_out_new(loop, p[1]);
		CHECK(st_out_error(out) == EMFILE);
		st_out_on_error(out, failed, NULL); CHECK(notifications == 1 && notified_errno == EMFILE);
		int owned = out->fd;
		st_out_free(out); CHECK(fcntl(p[1], F_GETFD) >= 0 && !(fcntl(p[1], F_GETFL) & O_NONBLOCK));
		if (owned >= 0) CHECK(fcntl(owned, F_GETFD) < 0 && errno == EBADF);
		close(p[0]); close(p[1]); st_loop_free(loop);
	}
}
typedef struct { st_loop *loop; bool done; } drain_completion;
static void stop_on_drain(void *ud)
{
	drain_completion *completion = ud;
	completion->done = true; st_loop_stop(completion->loop);
}
static void budget_and_discard(void)
{
	st_loop *loop = st_loop_new(); int p[2]; st_out *out = writer(loop, p); mode = CAPTURE;
	slow_capture = true; /* 16 bursts deliberately exceed the old 20 ms guess. */
	drain_completion completion = {.loop = loop};
	st_out_on_drain(out, stop_on_drain, &completion);
	char *bytes = malloc(ST_OUT_MAX_PENDING);
	for (size_t i = 0; i < ST_OUT_MAX_PENDING; i++) bytes[i] = (char)(i % 251);
	st_out_write(out, bytes, ST_OUT_MAX_PENDING);
	CHECK(captured.n == ST_OUT_BURST && st_out_pending(out) == ST_OUT_MAX_PENDING - ST_OUT_BURST);
	/* Completion, not a guessed 20 ms scheduling budget, ends the wait. The
	 * outer timer is still bounded and all per-flush/progress assertions remain. */
	run_for(loop, 1000000000);
	st_out_on_drain(out, NULL, NULL);
	CHECK(completion.done && captured.n == ST_OUT_MAX_PENDING && !memcmp(bytes, captured.p, captured.n) && !st_out_pending(out));
	st_buf_free(&captured);
	/* Failed attempts must not extend the deadline, while actual partial
	 * progress must restart it even when more bytes remain queued. */
	st_out_write(out, bytes, 3 * ST_OUT_BURST);
	uint64_t deadline = out->stall_timer;
	CHECK(deadline != 0 && st_out_pending(out) == 2 * ST_OUT_BURST);
	mode = AGAIN; st_out_flush(out);
	CHECK(out->stall_timer == deadline && st_out_pending(out) == 2 * ST_OUT_BURST);
	mode = CAPTURE; st_out_flush(out);
	CHECK(out->stall_timer != 0 && out->stall_timer != deadline && st_out_pending(out) == ST_OUT_BURST);
	st_out_flush(out);
	CHECK(!out->stall_timer && !out->watching && !st_out_pending(out));
	CHECK(captured.n == 3 * ST_OUT_BURST && !memcmp(bytes, captured.p, captured.n));
	free(bytes); st_buf_free(&captured); mode = REAL; fill(p[1]);
	st_out_puts(out, "discard on destruction"); st_out_idle(out);
	int64_t began = st_mono_ns(); finish(loop, out, p);
	CHECK(st_mono_ns() - began < 100000000);
}
static void status_flags(void)
{
	st_loop *loop = st_loop_new(); int fd = open("/dev/null", O_WRONLY | O_CLOEXEC);
	CHECK(fd >= 0); int before = fcntl(fd, F_GETFL);
	st_out *out = st_out_new(loop, fd);
	CHECK(fcntl(fd, F_GETFL) & O_NONBLOCK);
	CHECK(fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_APPEND) == 0);
	st_out_free(out);
	CHECK(fcntl(fd, F_GETFL) == (before | O_APPEND));
	CHECK(fcntl(fd, F_SETFL, before | O_NONBLOCK) == 0);
	out = st_out_new(loop, fd); st_out_free(out);
	CHECK(fcntl(fd, F_GETFL) == (before | O_NONBLOCK));
	close(fd); st_loop_free(loop);
}
static void high_fd(void)
{
	struct rlimit limit; CHECK(getrlimit(RLIMIT_NOFILE, &limit) == 0);
	CHECK(limit.rlim_max >= FD_SETSIZE + 32);
	if (limit.rlim_cur < FD_SETSIZE + 32) { limit.rlim_cur = FD_SETSIZE + 32; CHECK(setrlimit(RLIMIT_NOFILE, &limit) == 0); }
	st_loop *loop = st_loop_new(); int p[2]; CHECK(pipe(p) == 0);
	int *held = calloc(FD_SETSIZE + 8, sizeof *held), n = 0, fd;
	do { fd = open("/dev/null", O_RDONLY | O_CLOEXEC); if (fd < 0) _exit(91); held[n++] = fd; } while (fd <= FD_SETSIZE);
	st_out *out = st_out_new(loop, p[1]); CHECK(out->fd > FD_SETSIZE);
	CHECK(fcntl(p[0], F_SETFL, O_NONBLOCK) == 0); fill(p[1]);
	st_out_puts(out, "high"); st_out_flush(out); CHECK(out->watching && !st_out_error(out));
	drain(p[0], NULL); run_for(loop, 10000000);
	st_buf bytes = {0}; drain(p[0], &bytes); CHECK(bytes.n == 4 && !memcmp(bytes.p, "high", 4));
	st_buf_free(&bytes); finish(loop, out, p);
	for (int i = 0; i < n; i++) close(held[i]);
	free(held);
}
static void real_deadline(void)
{
	st_loop *loop = st_loop_new(); int p[2]; st_out *out = writer(loop, p);
	fill(p[1]); st_out_on_error(out, failed, loop);
	int64_t began = st_mono_ns();
	st_out_puts(out, "real five-second deadline"); st_out_flush(out);
	run_for(loop, ST_OUT_STALL_NS + 2000000000);
	int64_t elapsed = st_mono_ns() - began;
	CHECK(notifications == 1 && st_out_error(out) == ETIMEDOUT);
	CHECK(elapsed >= ST_OUT_STALL_NS && elapsed < ST_OUT_STALL_NS + 2000000000);
	finish(loop, out, p);
}
static void borrowed_fd_reuse(void)
{
	st_loop *loop = st_loop_new(); int p[2]; st_out *out = writer(loop, p);
	int borrowed = p[1], owned = out->fd;
	close(borrowed);
	int replacement = open("/dev/null", O_RDONLY | O_CLOEXEC);
	CHECK(replacement == borrowed); int flags = fcntl(replacement, F_GETFL);
	st_out_puts(out, "owned duplicate"); st_out_flush(out);
	st_buf bytes = {0}; drain(p[0], &bytes);
	CHECK(bytes.n == 15 && !memcmp(bytes.p, "owned duplicate", 15));
	st_out_free(out);
	CHECK(fcntl(owned, F_GETFD) < 0 && errno == EBADF);
	CHECK(fcntl(replacement, F_GETFL) == flags);
	run_for(loop, 1000000);
	st_buf_free(&bytes); close(replacement); close(p[0]); st_loop_free(loop);
}
static void drained(void *ud) { (*(int *)ud)++; }
static void protected_output(void)
{
	st_loop *loop = st_loop_new(); int p[2]; st_out *out = writer(loop, p);
	CHECK(st_out_protect_pipe(out) == 0 && st_out_protect_pipe(out) == 0);
	int count = 0;
	st_out_on_drain(out, drained, &count);
	st_out_puts(out, "first"); st_out_flush(out); CHECK(count == 1);
	st_out_flush(out); CHECK(count == 1);
	st_out_puts(out, "second"); st_out_flush(out); CHECK(count == 2);
	st_buf bytes = {0}; drain(p[0], &bytes);
	CHECK(bytes.n == 11 && !memcmp(bytes.p, "firstsecond", 11)); st_buf_free(&bytes);
	finish(loop, out, p);
#if defined(__APPLE__)
	int faults[] = {F_GETNOSIGPIPE, F_SETNOSIGPIPE};
	for (size_t i = 0; i < ST_ARRAY_LEN(faults); i++) {
		loop = st_loop_new(); out = writer(loop, p); notifications = 0;
		fcntl_failure = faults[i];
		CHECK(st_out_protect_pipe(out) < 0 && errno == EMFILE);
		st_out_on_error(out, failed, NULL); CHECK(notifications == 1 && notified_errno == EMFILE);
		st_out_puts(out, "must not write"); CHECK(st_out_pending(out) == 0);
		finish(loop, out, p);
		CHECK(fcntl(p[1], F_GETFD) < 0);
	}
#else
	loop = st_loop_new(); out = writer(loop, p); notifications = 0;
	CHECK(st_out_protect_pipe(out) == 0);
	sigset_t before, after;
	CHECK(pthread_sigmask(SIG_SETMASK, NULL, &before) == 0);
	pending_failure = 1; st_out_on_error(out, failed, NULL);
	st_out_puts(out, "must not write"); st_out_flush(out);
	CHECK(notifications == 1 && st_out_error(out) == EIO && !pending_failure);
	CHECK(pthread_sigmask(SIG_SETMASK, NULL, &after) == 0);
	for (int sig = 1; sig < NSIG; sig++) CHECK(sigismember(&before, sig) == sigismember(&after, sig));
	finish(loop, out, p);
#endif
}
int main(void)
{
	void (*tests[])(void) = {backpressure, partial_and_interrupt, write_errors, deadline_and_watch_failure,
	                        overflow_and_construction, budget_and_discard, status_flags, high_fd, real_deadline, borrowed_fd_reuse, protected_output};
	int bad = 0;
	for (size_t i = 0; i < ST_ARRAY_LEN(tests); i++) {
		pid_t pid = fork(); if (pid < 0) return 2;
		if (!pid) { alarm(10); tests[i](); _exit(failures ? 1 : 0); }
		int status; if (waitpid(pid, &status, 0) != pid) return 2;
		if (!WIFEXITED(status) || WEXITSTATUS(status)) { fprintf(stderr, "output fixture case %zu failed (status=%d)\n", i, status); bad++; }
	}
	if (!bad) puts("term_output_fixture: ok (11 isolated real/fault backpressure, protected pipe, drain, budget, deadline and cleanup groups)");
	return bad ? 1 : 0;
}
