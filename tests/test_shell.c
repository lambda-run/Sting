/* test_shell.c - persistent bash (spec/shell.md) with real bash. */
#include "sting/base.h"
#include "sting/loop.h"
#include "sting/shell.h"

#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;
#define CHECK(c)                                                                  \
	do {                                                                      \
		if (!(c)) {                                                       \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                               \
		}                                                                 \
	} while (0)

struct t {
	st_loop *loop;
	st_shell *sh;
	st_buf out;
	int dones;
	int status;
	st_buf cwd;
	int aliases_has_ll;
	int exited;
	int exit_status;
	int want; /* stop the loop when dones reaches this */
	int free_on_output;
};

static void on_output(void *ud, const char *p, size_t n)
{
	struct t *t = ud;
	st_buf_put(&t->out, p, n);
	if (t->free_on_output) {
		st_shell_free(t->sh);
		t->sh = NULL;
		st_loop_stop(t->loop);
	}
}

static void on_done(void *ud, const st_shell_state *st)
{
	struct t *t = ud;
	t->dones++;
	t->status = st->status;
	st_buf_reset(&t->cwd);
	st_buf_puts(&t->cwd, st->cwd);
	t->aliases_has_ll = 0;
	for (size_t i = 0; i < st->n_aliases; i++)
		if (!strcmp(st->aliases[i], "ll"))
			t->aliases_has_ll = 1;
	if (t->dones >= t->want)
		st_loop_stop(t->loop);
}

static void on_exit_(void *ud, int status)
{
	struct t *t = ud;
	t->exited = 1;
	t->exit_status = status;
	st_loop_stop(t->loop);
}

static void timeout_cb(st_loop *l, void *ud)
{
	*(int *)ud = 1;
	st_loop_stop(l);
}

/* Run the loop until stopped or ms elapse; returns 0 on timeout. */
static int run_for(st_loop *l, int ms)
{
	int timed_out = 0;
	uint64_t id = st_loop_timer(l, (int64_t)ms * 1000000, timeout_cb, &timed_out);
	st_loop_run(l);
	if (!timed_out)
		st_loop_cancel_timer(l, id);
	return !timed_out;
}

static int start(struct t *t, bool pty)
{
	memset(t, 0, sizeof *t);
	t->loop = st_loop_new();
	st_shell_opts o = {.pty = pty, .dir = "/", .rows = 33, .cols = 101, .no_user_rc = true,
			   .ud = t, .on_output = on_output, .on_done = on_done, .on_exit = on_exit_};
	t->sh = st_shell_start(t->loop, &o);
	if (!t->sh) {
		fprintf(stderr, "start: %s\n", st_errmsg());
		return -1;
	}
	t->want = 1;
	return run_for(t->loop, 5000) ? 0 : -1;
}

/* Run cmd, wait for its completion; output collected in t->out. */
static int run(struct t *t, const char *cmd)
{
	st_buf_reset(&t->out);
	if (st_shell_run(t->sh, cmd) < 0)
		return -1;
	t->want = t->dones + 1;
	return run_for(t->loop, 10000) ? 0 : -1;
}

static void finish(struct t *t)
{
	st_shell_free(t->sh);
	run_for(t->loop, 50);
	st_loop_free(t->loop);
	st_buf_free(&t->out);
	st_buf_free(&t->cwd);
}

static int count_fds(void)
{
	int n = 0;
	DIR *d = opendir("/proc/self/fd");
	for (struct dirent *e; (e = readdir(d));)
		n += e->d_name[0] != '.';
	closedir(d);
	return n - 1; /* the DIR itself */
}

static void test_pty_basics(void)
{
	struct t t;
	int fds0 = count_fds();
	CHECK(start(&t, true) == 0);
	CHECK(t.dones == 1 && t.status == 0 && !strcmp(t.cwd.p, "/"));
	CHECK(st_shell_last_state(t.sh) && st_shell_last_state(t.sh)->path[0] == '/');
	CHECK(st_shell_run(t.sh, "x") == 0);
	CHECK(st_shell_run(t.sh, "y") == -1); /* busy */
	t.want = 2;
	run_for(t.loop, 5000);
	CHECK(run(&t, "echo hi") == 0);
	CHECK(!strcmp(t.out.p, "hi\r\n"));
	CHECK(t.status == 0);
	CHECK(run(&t, "false") == 0 && t.status == 1);
	CHECK(run(&t, "(exit 42)") == 0 && t.status == 42);
	/* Persistence: cwd, variables, aliases, functions. */
	CHECK(run(&t, "cd /tmp") == 0 && !strcmp(t.cwd.p, "/tmp"));
	CHECK(run(&t, "pwd") == 0 && !strcmp(t.out.p, "/tmp\r\n"));
	CHECK(run(&t, "v=persist") == 0);
	CHECK(run(&t, "echo $v") == 0 && !strcmp(t.out.p, "persist\r\n"));
	CHECK(run(&t, "alias ll='echo aliased'") == 0 && t.aliases_has_ll);
	CHECK(run(&t, "ll") == 0 && !strcmp(t.out.p, "aliased\r\n"));
	const st_shell_state *st = st_shell_last_state(t.sh);
	CHECK(run(&t, "f() { echo fn; }") == 0);
	st = st_shell_last_state(t.sh);
	int has_f = 0;
	for (size_t i = 0; i < st->n_functions; i++)
		has_f |= !strcmp(st->functions[i], "f");
	CHECK(has_f);
	/* A user `return` leaves the loop; the bootstrap keeps serving. */
	CHECK(run(&t, "return 5") == 0 && t.status == 5);
	CHECK(run(&t, "echo after") == 0 && !strcmp(t.out.p, "after\r\n"));
	/* Fake barriers: wrong nonce passes through, NUL-free text unchanged. */
	CHECK(run(&t, "printf 'a\\033]6973;0000000000000000;5\\007b\\n'") == 0);
	CHECK(!strcmp(t.out.p, "a\033]6973;0000000000000000;5\007b\r\n"));
	CHECK(run(&t, "printf 'x\\033]6973;'") == 0 && !strcmp(t.out.p, "x\033]6973;"));
	/* PTY size, resize. */
	CHECK(run(&t, "stty size") == 0 && !strcmp(t.out.p, "33 101\r\n"));
	CHECK(st_shell_resize(t.sh, 40, 120) == 0);
	CHECK(run(&t, "stty size") == 0 && !strcmp(t.out.p, "40 120\r\n"));
	/* Env. */
	CHECK(run(&t, "echo $STING ${#STING_NONCE} $STING_NO_USER_RC") == 0 && !strcmp(t.out.p, "1 16 1\r\n"));
	/* No fd leaks into commands: only 0 1 2 (+ ls's own directory fd). */
	CHECK(run(&t, "ls /proc/self/fd | tr '\\n' ' '") == 0);
	CHECK(!strcmp(t.out.p, "0 1 2 3 "));
	/* Nor into bash itself beyond its tty (255) and the two record fds. */
	CHECK(run(&t, "for f in /proc/$$/fd/*; do readlink $f; done | grep -c -e memfd -e sting-rc") == 0);
	CHECK(!strcmp(t.out.p, "0\r\n"));
	CHECK(run(&t, "[ -e /proc/$$/fd/5 ] && echo open || echo closed") == 0);
	CHECK(!strcmp(t.out.p, "closed\r\n"));
	/* exit ends the shell with bash's status. */
	CHECK(st_shell_run(t.sh, "exit 3") == 0);
	run_for(t.loop, 5000);
	CHECK(t.exited && t.exit_status == 3);
	CHECK(st_shell_run(t.sh, "echo") == -1);
	finish(&t);
	CHECK(count_fds() == fds0);
}

static void send_intr(st_loop *l, void *ud)
{
	st_shell_interrupt(ud);
}

static void send_ctrl_c(st_loop *l, void *ud)
{
	st_shell_write(ud, "\x03", 1);
}

static void test_pty_interrupt(void)
{
	struct t t;
	CHECK(start(&t, true) == 0);
	int64_t t0 = st_mono_ns();
	st_loop_timer(t.loop, 200 * 1000000, send_intr, t.sh);
	CHECK(run(&t, "sleep 30") == 0);
	CHECK(t.status == 130);
	CHECK(st_mono_ns() - t0 < 3000000000LL);
	CHECK(run(&t, "echo alive") == 0 && strstr(t.out.p, "alive\r\n"));
	/* Passthrough Ctrl-C byte: the PTY line discipline signals the job. */
	st_loop_timer(t.loop, 200 * 1000000, send_ctrl_c, t.sh);
	CHECK(run(&t, "sleep 30") == 0 && t.status == 130);
	CHECK(run(&t, "echo still") == 0 && strstr(t.out.p, "still\r\n"));
	/* A builtin loop runs in bash itself: Ctrl-C must not kill the session. */
	st_loop_timer(t.loop, 200 * 1000000, send_ctrl_c, t.sh);
	CHECK(run(&t, "while :; do :; done") == 0);
	CHECK(t.status != 0);
	CHECK(run(&t, "echo kept") == 0 && strstr(t.out.p, "kept\r\n"));
	finish(&t);
}

/* Pipe (agent) mode: merged stdout/stderr, TERM=dumb, barriers split at
 * every offset around the read size. */
static void test_pipe(void)
{
	struct t t;
	CHECK(start(&t, false) == 0);
	CHECK(run(&t, "echo out; echo err >&2") == 0 && !strcmp(t.out.p, "out\nerr\n"));
	CHECK(run(&t, "echo $TERM $STING_NO_USER_RC") == 0 && !strcmp(t.out.p, "dumb 1\n"));
	CHECK(st_shell_write(t.sh, "x", 1) == -1);
	CHECK(st_shell_resize(t.sh, 1, 1) == -1);
	char cmd[128];
	int bad = 0;
	for (int n = 16384 - 40; n <= 16384 + 4; n++) {
		snprintf(cmd, sizeof cmd, "head -c %d /dev/zero | tr '\\0' a", n);
		if (run(&t, cmd) < 0 || t.out.n != (size_t)n || memchr(t.out.p, '\033', t.out.n))
			bad++;
	}
	CHECK(bad == 0);
	/* Big output, many reads. */
	CHECK(run(&t, "seq 1 200000 | wc -l") == 0 && !strcmp(t.out.p, "200000\n"));
	CHECK(run(&t, "seq 1 50000") == 0 && t.out.n == 288894);
	CHECK(run(&t, "ls /proc/self/fd | tr '\\n' ' '") == 0 && !strcmp(t.out.p, "0 1 2 3 "));
	finish(&t);
}

static void test_pipe_interrupt_and_kill(void)
{
	struct t t;
	CHECK(start(&t, false) == 0);
	st_loop_timer(t.loop, 200 * 1000000, send_intr, t.sh);
	CHECK(run(&t, "sleep 30") == 0 && t.status == 130);
	CHECK(run(&t, "echo ok") == 0 && !strcmp(t.out.p, "ok\n"));
	/* Timeout path: free while a command runs; the whole group dies
	 * (SIGTERM/SIGHUP, SIGKILL after 2 s even if it ignores them). */
	pid_t pid = st_shell_pid(t.sh);
	CHECK(st_shell_run(t.sh, "trap '' TERM HUP; sleep 60 & trap '' TERM HUP; sleep 60") == 0);
	run_for(t.loop, 300);
	int64_t t0 = st_mono_ns();
	st_shell_free(t.sh);
	t.sh = NULL;
	int gone = 0;
	for (int i = 0; i < 40 && !gone; i++) {
		run_for(t.loop, 100);
		gone = kill(-pid, 0) < 0 && errno == ESRCH;
	}
	CHECK(gone);
	CHECK(st_mono_ns() - t0 < 3500000000LL);
	CHECK(t.dones == 3 && !t.exited); /* no callbacks after free */
	st_loop_free(t.loop);
	st_buf_free(&t.out);
	st_buf_free(&t.cwd);
}

/* Free from inside a callback is deferred safely. */
static void test_free_in_callback(void)
{
	struct t t;
	CHECK(start(&t, false) == 0);
	t.free_on_output = 1;
	CHECK(st_shell_run(t.sh, "echo bye; sleep 5") == 0);
	run_for(t.loop, 3000);
	CHECK(t.sh == NULL && t.out.n > 0);
	run_for(t.loop, 100);
	st_loop_free(t.loop);
	st_buf_free(&t.out);
	st_buf_free(&t.cwd);
}

/* ~/.bashrc is sourced unless no_user_rc. */
static void test_user_rc(void)
{
	char home[] = "/tmp/sting-home-XXXXXX";
	CHECK(mkdtemp(home) != NULL);
	char rc[256];
	snprintf(rc, sizeof rc, "%s/.bashrc", home);
	FILE *f = fopen(rc, "w");
	fputs("alias ll='echo from-rc'\n", f);
	fclose(f);
	char *old = getenv("HOME") ? strdup(getenv("HOME")) : NULL;
	setenv("HOME", home, 1);
	struct t t;
	memset(&t, 0, sizeof t);
	t.loop = st_loop_new();
	st_shell_opts o = {.pty = true, .ud = &t, .on_output = on_output, .on_done = on_done, .on_exit = on_exit_};
	t.sh = st_shell_start(t.loop, &o);
	t.want = 1;
	CHECK(t.sh && run_for(t.loop, 5000));
	CHECK(t.aliases_has_ll);
	CHECK(run(&t, "ll") == 0 && !strcmp(t.out.p, "from-rc\r\n"));
	finish(&t);
	if (old) {
		setenv("HOME", old, 1);
		free(old);
	}
	unlink(rc);
	rmdir(home);
}

static void test_spawn_failure(void)
{
	char *old = getenv("PATH") ? strdup(getenv("PATH")) : NULL;
	setenv("PATH", "/nonexistent", 1);
	st_loop *l = st_loop_new();
	st_shell_opts o = {.pty = false};
	CHECK(st_shell_start(l, &o) == NULL);
	CHECK(strstr(st_errmsg(), "exec bash") != NULL);
	st_loop_free(l);
	if (old) {
		setenv("PATH", old, 1);
		free(old);
	}
}

int main(void)
{
	signal(SIGPIPE, SIG_IGN);
	test_pty_basics();
	test_pty_interrupt();
	test_pipe();
	test_pipe_interrupt_and_kill();
	test_free_in_callback();
	test_user_rc();
	test_spawn_failure();
	if (failures) {
		fprintf(stderr, "test_shell: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_shell: ok");
	return 0;
}
