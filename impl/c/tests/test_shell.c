/* test_shell.c - persistent bash (spec/shell.md) with real bash. */
#include "sting/base.h"
#include "sting/loop.h"
#include "sting/shell.h"
#include "shell_platform.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <libproc.h>
#include <sys/proc_info.h>
#endif

extern char **environ;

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
	DIR *d = opendir(ST_SHELL_FD_PATH);
	if (!d) {
		CHECK(d != NULL);
		return -1;
	}
	for (struct dirent *e; (e = readdir(d));)
		n += e->d_name[0] != '.';
	closedir(d);
	return n - 1; /* the DIR itself */
}

#if defined(__APPLE__)
/* Darwin has no /proc/PID/fd symlinks. Inspect the real child through
 * libproc: its idle PTY shell needs tty/pipe descriptors, not a regular
 * bootstrap file (including an unlinked one at an unexpected fd). */
static void check_no_bootstrap_fd(st_shell *sh)
{
	struct proc_fdinfo fds[64];
	int pid = st_shell_pid(sh);
	int bytes = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, fds, sizeof fds);
	CHECK(bytes > 0 && bytes < (int)sizeof fds);
	if (bytes <= 0 || bytes >= (int)sizeof fds)
		return;
	for (size_t i = 0; i < (size_t)bytes / sizeof fds[0]; i++) {
		if (fds[i].proc_fdtype == PROX_FDTYPE_VNODE) {
			struct vnode_fdinfowithpath info;
			int got = proc_pidfdinfo(pid, fds[i].proc_fd, PROC_PIDFDVNODEPATHINFO, &info, sizeof info);
			CHECK(got == sizeof info);
			if (got == sizeof info)
				CHECK(!S_ISREG(info.pvip.vip_vi.vi_stat.vst_mode));
		}
	}
}
#endif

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
	/* A child shell uses builtins so observer directory fds don't alter
	 * the count (Darwin ls retains an extra directory descriptor). */
	CHECK(run(&t, "sh -c 'for f in " ST_SHELL_FD_PATH "/*; do if test -e \"$f\"; then printf \"%s \" \"${f##*/}\"; fi; done'") == 0);
	CHECK(!strcmp(t.out.p, "0 1 2 "));
	/* Nor into bash itself beyond its tty (255) and the two record fds. */
#if defined(__linux__)
	CHECK(run(&t, "for f in /proc/$$/fd/*; do readlink $f; done | grep -c -e memfd -e sting-rc") == 0);
	CHECK(!strcmp(t.out.p, "0\r\n"));
#elif defined(__APPLE__)
	check_no_bootstrap_fd(t.sh);
#endif
	CHECK(run(&t, "[ -e " ST_SHELL_FD_PATH "/5 ] && echo open || echo closed") == 0);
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
	CHECK(run(&t, "seq 1 200000 | wc -l | tr -d '[:blank:]'") == 0 && !strcmp(t.out.p, "200000\n"));
	CHECK(run(&t, "seq 1 50000") == 0 && t.out.n == 288894);
	CHECK(run(&t, "sh -c 'for f in " ST_SHELL_FD_PATH "/*; do if test -e \"$f\"; then printf \"%s \" \"${f##*/}\"; fi; done'") == 0 && !strcmp(t.out.p, "0 1 2 "));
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

/* ---- startup files (spec/shell.md "Startup files") ---- */

static void put_file(const char *dir, const char *name, const char *content)
{
	char p[512];
	snprintf(p, sizeof p, "%s/%s", dir, name);
	FILE *f = fopen(p, "w");
	fputs(content, f);
	fclose(f);
}

static void read_log(const char *home, st_buf *b)
{
	char p[512];
	snprintf(p, sizeof p, "%s/log", home);
	st_buf_reset(b);
	FILE *f = fopen(p, "r");
	if (f) {
		char buf[4096];
		size_t n = fread(buf, 1, sizeof buf, f);
		st_buf_put(b, buf, n);
		fclose(f);
	}
	st_buf_put(b, "", 1);
	b->n--;
	unlink(p);
}

/* Starts an interactive shell in mode s, runs probe, ends it through end of
 * input (as /quit does) and returns the probe's output (CRLF from the PTY
 * turned into LF) in out and the startup/logout files' log in log. */
static void session(st_shell_startup s, const char *rcfile, const char *home, st_buf *out, st_buf *log)
{
	/* Public STING_* configuration belongs to the caller. Only temporary
	 * shell-bootstrap variables must disappear after startup. */
	static const char probe[] =
		"shopt -q login_shell && echo login=on || echo login=off; "
		"shopt -oq posix && echo posix=on || echo posix=off; "
		"shopt -q inherit_errexit && echo inherit_errexit=on || echo inherit_errexit=off; "
		"echo \"ENV=${ENV-<unset>} exported=$(printenv ENV || echo no)\"; "
		"echo \"HISTFILE=${HISTFILE-<unset>} exported=$(printenv HISTFILE || echo no)\"; "
		"echo \"argv0=$0\"; "
		"compgen -v STING_ | grep -x -e STING_INJECT -e STING_RCFILE -e STING_ORIG_ENV "
		"-e STING_UNEXPORT_HISTFILE -e STING_NO_USER_RC || echo no-sting-vars; "
		"echo log:; cat ~/log 2>/dev/null; rm -f ~/log";
	struct t t;
	memset(&t, 0, sizeof t);
	t.loop = st_loop_new();
	st_shell_opts o = {.pty = true, .dir = home, .startup = s, .rcfile = rcfile, .ud = &t,
			   .on_output = on_output, .on_done = on_done, .on_exit = on_exit_};
	t.sh = st_shell_start(t.loop, &o);
	t.want = 1;
	CHECK(t.sh && run_for(t.loop, 10000));
	st_buf_reset(out);
	if (t.sh && run(&t, probe) == 0) {
		for (size_t i = 0; i < t.out.n; i++)
			if (t.out.p[i] != '\r')
				st_buf_put(out, t.out.p + i, 1);
	}
	st_buf_put(out, "", 1);
	out->n--;
	if (t.sh) {
		st_shell_close_input(t.sh);
		CHECK(run_for(t.loop, 5000) && t.exited);
		CHECK(t.exited && t.exit_status == 0);
	}
	finish(&t);
	read_log(home, log);
}

static pid_t never_spawn(void *ud, char *const argv[], char *const envp[], const char *dir, const int *fds,
			 int n_fds, bool setsid_, bool setctty)
{
	return -1;
}

static void test_startup_files(void)
{
	char home[] = "/tmp/sting-home-XXXXXX";
	CHECK(mkdtemp(home) != NULL);
	put_file(home, ".bashrc", "echo bashrc >> ~/log\n");
	put_file(home, "custom-rc", "echo custom-rc >> ~/log\n");
	put_file(home, ".bash_profile", "echo bash_profile >> ~/log\n");
	put_file(home, ".bash_login", "echo bash_login >> ~/log\n");
	put_file(home, ".profile", "echo profile >> ~/log\n");
	put_file(home, ".bash_logout", "echo bash_logout >> ~/log\n");
	put_file(home, "orig-env", "echo orig-env-sourced >> ~/log\n");
	char *old_home = getenv("HOME") ? strdup(getenv("HOME")) : NULL;
	char *old_hist = getenv("HISTFILE") ? strdup(getenv("HISTFILE")) : NULL;
	char *old_env = getenv("ENV") ? strdup(getenv("ENV")) : NULL;
	setenv("HOME", home, 1);
	unsetenv("HISTFILE");
	unsetenv("ENV");
	/* Stale injection variables from the caller never reach bash. */
	setenv("STING_INJECT", "login", 1);
	setenv("STING_RCFILE", "/nonexistent", 1);
	st_buf out = {0}, log = {0}, want = {0};

	/* Interactive: ~/.bashrc, no logout file, bash's own startup. */
	session(ST_STARTUP_RC, NULL, home, &out, &log);
	CHECK(strstr(out.p, "login=off\nposix=off\n"));
	CHECK(strstr(out.p, "ENV=<unset> exported=no\n"));
	CHECK(strstr(out.p, "HISTFILE=<unset> exported=no\n") || strstr(out.p, "/.bash_history exported=no\n"));
	CHECK(strstr(out.p, "argv0=bash\n"));
	CHECK(strstr(out.p, "no-sting-vars\nlog:\nbashrc\n"));
	CHECK(!strcmp(log.p, ""));

	/* --rcfile FILE replaces ~/.bashrc. */
	session(ST_STARTUP_RC, "custom-rc", home, &out, &log);
	CHECK(strstr(out.p, "no-sting-vars\nlog:\ncustom-rc\n"));

	/* --norc: nothing, posix mode left, HISTFILE set but not exported. */
	session(ST_STARTUP_NORC, NULL, home, &out, &log);
	st_buf_reset(&want);
	st_buf_printf(&want,
		      "login=off\nposix=off\ninherit_errexit=off\nENV=<unset> exported=no\n"
		      "HISTFILE=%s/.bash_history exported=no\nargv0=bash\nno-sting-vars\nlog:\n",
		      home);
	CHECK(!strcmp(out.p, want.p));
	if (strcmp(out.p, want.p))
		fprintf(stderr, "norc got:\n%s\nwant:\n%s\n", out.p, want.p);
	CHECK(!strcmp(log.p, ""));

	/* Login: the first of the profile files, ~/.bash_logout at the end. */
	setenv("ENV", "orig-env", 1);
	session(ST_STARTUP_LOGIN, "custom-rc", home, &out, &log);
	st_buf_reset(&want);
	st_buf_printf(&want,
		      "login=on\nposix=off\ninherit_errexit=off\nENV=orig-env exported=orig-env\n"
		      "HISTFILE=%s/.bash_history exported=no\nargv0=-bash\nno-sting-vars\nlog:\nbash_profile\n",
		      home);
	CHECK(!strcmp(out.p, want.p));
	if (strcmp(out.p, want.p))
		fprintf(stderr, "login got:\n%s\nwant:\n%s\n", out.p, want.p);
	CHECK(!strcmp(log.p, "bash_logout\n"));
	unsetenv("ENV");

	/* An exported HISTFILE stays as it is. */
	setenv("HISTFILE", "/tmp/sting-test-hist", 1);
	session(ST_STARTUP_LOGIN, NULL, home, &out, &log);
	CHECK(strstr(out.p, "HISTFILE=/tmp/sting-test-hist exported=/tmp/sting-test-hist\n"));
	unsetenv("HISTFILE");

	/* The chain moves on past missing files only. */
	char p[512];
	snprintf(p, sizeof p, "%s/.bash_profile", home);
	unlink(p);
	session(ST_STARTUP_LOGIN, NULL, home, &out, &log);
	CHECK(strstr(out.p, "log:\nbash_login\n"));
	snprintf(p, sizeof p, "%s/.bash_login", home);
	unlink(p);
	session(ST_STARTUP_LOGIN, NULL, home, &out, &log);
	CHECK(strstr(out.p, "log:\nprofile\n"));
	if (geteuid() != 0) {
		/* Exists but unreadable: bash reports it and the chain stops. */
		put_file(home, ".bash_login", "echo bash_login >> ~/log\n");
		snprintf(p, sizeof p, "%s/.bash_login", home);
		chmod(p, 0);
		session(ST_STARTUP_LOGIN, NULL, home, &out, &log);
		CHECK(strstr(out.p, "log:\n") && !strstr(out.p, "profile\n") && !strstr(out.p, "bash_login\n"));
		unlink(p);
	}

	/* --noprofile: no profile files, still a login shell with logout. */
	session(ST_STARTUP_LOGIN_NOPROFILE, NULL, home, &out, &log);
	CHECK(strstr(out.p, "login=on\nposix=off\n"));
	CHECK(strstr(out.p, "no-sting-vars\nlog:\n") && !strstr(out.p, "profile\n"));
	CHECK(!strcmp(log.p, "bash_logout\n"));

	/* Agent shells ignore the startup options: --rcfile, never the user's
	 * files. */
	struct t t;
	memset(&t, 0, sizeof t);
	t.loop = st_loop_new();
	st_shell_opts ao = {.pty = false, .dir = home, .startup = ST_STARTUP_LOGIN, .rcfile = "custom-rc", .ud = &t,
			    .on_output = on_output, .on_done = on_done, .on_exit = on_exit_};
	t.sh = st_shell_start(t.loop, &ao);
	t.want = 1;
	CHECK(t.sh && run_for(t.loop, 5000));
	if (t.sh)
		CHECK(run(&t, "shopt -q login_shell && echo login; shopt -oq posix && echo posix; echo \"$0\"; "
			      "cat ~/log 2>/dev/null | wc -l | tr -d '[:blank:]'") == 0 &&
		      !strcmp(t.out.p, "bash\n0\n"));
	finish(&t);

	/* Login modes need the host spawner (they exec "-bash"). */
	st_loop *l = st_loop_new();
	st_shell_opts bad = {.pty = true, .startup = ST_STARTUP_LOGIN, .spawn = never_spawn};
	CHECK(st_shell_start(l, &bad) == NULL);
	st_loop_free(l);

	unsetenv("STING_INJECT");
	unsetenv("STING_RCFILE");
	if (old_home)
		setenv("HOME", old_home, 1);
	if (old_hist)
		setenv("HISTFILE", old_hist, 1);
	if (old_env)
		setenv("ENV", old_env, 1);
	free(old_home);
	free(old_hist);
	free(old_env);
	st_buf_free(&out);
	st_buf_free(&log);
	st_buf_free(&want);
	static const char *const files[] = {".bashrc", "custom-rc", ".profile", ".bash_logout", "orig-env",
					    ".bash_history", ".sh_history"};
	for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
		snprintf(p, sizeof p, "%s/%s", home, files[i]);
		unlink(p);
	}
	CHECK(rmdir(home) == 0);
}

static void test_host_spawn_paths_and_descriptors(void)
{
	char *bash = st_shell_program("bash", environ, NULL);
	CHECK(bash != NULL);
	if (!bash)
		return;
	char home[PATH_MAX];
	const char *tmp = getenv("TMPDIR");
	snprintf(home, sizeof home, "%s/sting spawn-XXXXXX", tmp && *tmp ? tmp : "/tmp");
	CHECK(mkdtemp(home) != NULL);
	char executable[PATH_MAX + sizeof "/bash"];
	snprintf(executable, sizeof executable, "%s/bash", home);
	CHECK(symlink(bash, executable) == 0);
	char home_env[PATH_MAX + 6];
	snprintf(home_env, sizeof home_env, "HOME=%s", home);
	char *env[] = {home_env, "PATH=.:/usr/bin:/bin", "TERM=xterm", NULL};
	int source = open("/dev/null", O_RDONLY);
	CHECK(source >= 0);
	int inherited = fcntl(source, F_DUPFD, 64); /* deliberately not CLOEXEC */
	CHECK(inherited >= 64);
	close(source);
	for (int login = 0; login < 2; login++) {
		struct t t = {0};
		t.loop = st_loop_new();
		st_shell_opts options = {.pty = login != 0, .dir = home, .env = env,
			.bash = login ? "./bash" : NULL,
			.startup = login ? ST_STARTUP_LOGIN_NOPROFILE : ST_STARTUP_RC,
			.ud = &t, .on_output = on_output, .on_done = on_done, .on_exit = on_exit_};
		t.sh = st_shell_start(t.loop, &options);
		t.want = 1;
		CHECK(t.sh != NULL);
		if (t.sh) {
			CHECK(run_for(t.loop, 5000));
			CHECK(run(&t, "echo selected-child-bash") == 0);
			CHECK(!strcmp(t.out.p, login ? "selected-child-bash\r\n" : "selected-child-bash\n"));
			char command[256];
			snprintf(command, sizeof command, "[ -e " ST_SHELL_FD_PATH "/%d ] && echo leaked || echo closed", inherited);
			CHECK(run(&t, command) == 0);
			CHECK(!strcmp(t.out.p, login ? "closed\r\n" : "closed\n"));
			if (login) {
				CHECK(run(&t, "shopt -q login_shell && echo login") == 0);
				CHECK(!strcmp(t.out.p, "login\r\n"));
				CHECK(run(&t, "[ \"$HISTFILE\" = \"$HOME/.bash_history\" ] && echo private-history") == 0);
				CHECK(!strcmp(t.out.p, "private-history\r\n"));
			}
		}
		finish(&t);
	}
	close(inherited);
	/* An explicit child PATH must not fall back to the parent's Bash. */
	st_loop *loop = st_loop_new();
	char *bad_env[] = {"PATH=/nonexistent", NULL};
	st_shell_opts bad = {.env = bad_env};
	CHECK(st_shell_start(loop, &bad) == NULL);
	CHECK(strstr(st_errmsg(), "exec bash") != NULL);
	st_loop_free(loop);
	unlink(executable);
	char history[PATH_MAX + sizeof "/.bash_history"];
	snprintf(history, sizeof history, "%s/.bash_history", home);
	unlink(history);
	CHECK(rmdir(home) == 0);
	free(bash);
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
	test_host_spawn_paths_and_descriptors();
	test_startup_files();
	if (failures) {
		fprintf(stderr, "test_shell: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_shell: ok");
	return 0;
}
