/* test_cli.c - bin/sting as the user's shell (spec/shell.md "Running as the
 * user's shell"): bash delegation, usage errors, and the terminal's login
 * startup, ~/.bash_logout and rule 6 fallback on a real PTY. Runs from the
 * repo root against ./bin/sting (make test builds it first). */
#include "sting/base.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

static int failures;
#define CHECK(c)                                                                          \
	do {                                                                              \
		if (!(c)) {                                                               \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                                       \
		}                                                                         \
	} while (0)

static char bin[4096];
static char home[] = "/tmp/sting-cli-XXXXXX";

/* ---- piped runs ---- */

struct res {
	int status;
	st_buf out, err;
};

static void drain(int fd, st_buf *b)
{
	char buf[4096];
	ssize_t r;
	while ((r = read(fd, buf, sizeof buf)) > 0)
		st_buf_put(b, buf, (size_t)r);
	st_buf_put(b, "", 1);
	b->n--;
}

/* Runs bin/sting with argv (argv[0] as given), stdin from in (NULL =
 * /dev/null), stdout/stderr collected through files (no tty anywhere). */
static void run(struct res *r, char *const argv[], const char *in, char *const env[])
{
	memset(r, 0, sizeof *r);
	FILE *o = tmpfile(), *e = tmpfile();
	int ip[2];
	CHECK(pipe(ip) == 0);
	pid_t pid = fork();
	if (pid == 0) {
		dup2(ip[0], 0);
		dup2(fileno(o), 1);
		dup2(fileno(e), 2);
		close(ip[1]);
		if (env)
			execve(bin, argv, env);
		else
			execv(bin, argv);
		_exit(99);
	}
	close(ip[0]);
	if (in) {
		ssize_t w = write(ip[1], in, strlen(in));
		(void)w;
	}
	close(ip[1]);
	int st;
	waitpid(pid, &st, 0);
	r->status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
	rewind(o);
	rewind(e);
	drain(fileno(o), &r->out);
	drain(fileno(e), &r->err);
	fclose(o);
	fclose(e);
}

static void res_free(struct res *r)
{
	st_buf_free(&r->out);
	st_buf_free(&r->err);
}

#define ARGS(...) ((char *const[]){__VA_ARGS__, NULL})

static void expect(char *const argv[], const char *in, int status, const char *out, const char *err)
{
	struct res r;
	run(&r, argv, in, NULL);
	bool ok = r.status == status && (!out || !strcmp(r.out.p, out)) && (!err || !strcmp(r.err.p, err));
	if (!ok) {
		fprintf(stderr, "  argv:");
		for (int i = 0; argv[i]; i++)
			fprintf(stderr, " [%s]", argv[i]);
		fprintf(stderr, "\n  status %d (want %d)\n  stdout %s\n  stderr %s\n", r.status, status, r.out.p,
			r.err.p);
	}
	CHECK(ok);
	res_free(&r);
}

static void test_delegation(void)
{
	/* Everything after the global options goes to bash unchanged. */
	expect(ARGS("sting", "-c", "echo \"$0|$*\"; exit 7", "zero", "a", "b c"), NULL, 7, "zero|a b c\n", "");
	expect(ARGS("sting", "--set", "a=b", "--config=x", "--set=c=d", "--config", "y", "-c", "echo \"$0|$*\"", "z",
		    "--model"),
	       NULL, 0, "z|--model\n", "");
	expect(ARGS("sting", "-c", "shopt login_shell; echo $0"), NULL, 0, "login_shell    \toff\nbash\n", "");
	/* A login shell (argv[0] with a dash, as login, sshd and tmux start it). */
	expect(ARGS("-sting", "-c", "shopt -q login_shell && echo login; echo $0"), NULL, 0, "login\n-bash\n", "");
	expect(ARGS("sting", "-lc", "shopt -q login_shell && echo login"), NULL, 0, "login\n", "");
	/* No terminal: stdin is the script, as with bash. */
	expect(ARGS("sting"), "echo from-stdin $((6*7))\n", 0, "from-stdin 42\n", "");
	expect(ARGS("sting", "-l", "-i"), "echo x\n", 0, NULL, NULL);
	expect(ARGS("sting", "-s", "p1"), "echo \"$1\"\n", 0, "p1\n", "");
	/* A script operand, even one named like a subcommand, runs by path. */
	char script[512];
	snprintf(script, sizeof script, "%s/ask", home);
	FILE *f = fopen(script, "w");
	fputs("echo script \"$@\"\nexit 5\n", f);
	fclose(f);
	expect(ARGS("sting", script, "x"), NULL, 5, "script x\n", "");
	expect(ARGS("sting", "/nonexistent/script"), NULL, 127, "",
	       "bash: /nonexistent/script: No such file or directory\n");
	unlink(script);
	/* bash's own options and errors. */
	expect(ARGS("sting", "--bogus"), NULL, 2, NULL, NULL);
	expect(ARGS("sting", "-o", "posix", "-c", "shopt -oq posix && echo posix"), NULL, 0, "posix\n", "");
}

static void test_usage(void)
{
	static const char only[] = "only applies to the interactive terminal\n";
	char want[128];
	const char *const opts[] = {"--session", "--model", "--no-sandbox", "--no-net"};
	for (int i = 0; i < 4; i++) {
		snprintf(want, sizeof want, "sting: %s %s", opts[i], only);
		/* Without a terminal. */
		expect(ARGS("sting", (char *)opts[i], "v"), NULL, 2, "", want);
		/* Mixed with bash arguments, in bash's leading options. */
		expect(ARGS("sting", "-x", (char *)opts[i], "-c", "true"), NULL, 2, "", want);
	}
	expect(ARGS("sting", "--model=x", "-c", "true"), NULL, 2, "", "sting: --model only applies to the interactive terminal\n");
	/* -o and --rcfile take a value; after the first operand nothing is ours. */
	expect(ARGS("sting", "-o", "--model", "-c", "true"), NULL, 2, "", NULL);
	expect(ARGS("sting", "-xo", "posix", "--no-net", "-c", "true"), NULL, 2, "",
	       "sting: --no-net only applies to the interactive terminal\n");
	expect(ARGS("sting", "--rcfile", "--session", "-c", "echo ok"), NULL, 0, "ok\n", "");
	expect(ARGS("sting", "-c", "echo \"$1\"", "x", "--no-sandbox"), NULL, 0, "--no-sandbox\n", "");
	/* Missing values. */
	expect(ARGS("sting", "--session"), NULL, 2, "", "sting: flag needs an argument: --session\n");
	expect(ARGS("sting", "-l", "--model"), NULL, 2, "", "sting: flag needs an argument: --model\n");
	expect(ARGS("sting", "--config"), NULL, 2, "", "sting: flag needs an argument: --config\n");
	expect(ARGS("sting", "--set"), NULL, 2, "", "sting: flag needs an argument: --set\n");
	/* No bash on PATH. */
	struct res r;
	run(&r, ARGS("sting", "-c", "true"), NULL, ARGS("PATH=/nonexistent", "HOME=/"));
	CHECK(r.status == 127 && !strcmp(r.err.p, "sting: bash not found in PATH\n") && !r.out.n);
	res_free(&r);
	/* bash on PATH but not executable. */
	char dir[512], fake[600];
	snprintf(dir, sizeof dir, "%s/bin", home);
	mkdir(dir, 0755);
	snprintf(fake, sizeof fake, "%s/bash", dir);
	FILE *f = fopen(fake, "w");
	fclose(f);
	chmod(fake, 0644);
	char path[600];
	snprintf(path, sizeof path, "PATH=%s", dir);
	if (geteuid() != 0) {
		run(&r, ARGS("sting", "-c", "true"), NULL, ARGS(path));
		CHECK(r.status == 126 && !strcmp(r.err.p, "sting: bash: permission denied\n"));
		res_free(&r);
	}
	unlink(fake);
	rmdir(dir);
}

static void test_own_commands(void)
{
	struct res r;
	run(&r, ARGS("sting", "--help"), NULL, NULL);
	CHECK(r.status == 0 && !strncmp(r.out.p, "usage: sting", 12) && !r.err.n);
	struct res h;
	run(&h, ARGS("sting", "--set", "a=b", "help"), NULL, NULL);
	CHECK(h.status == 0 && !strcmp(h.out.p, r.out.p));
	res_free(&h);
	run(&h, ARGS("sting", "-h"), NULL, NULL);
	CHECK(h.status == 0 && !strcmp(h.out.p, r.out.p));
	res_free(&h);
	res_free(&r);
	run(&r, ARGS("sting", "--version"), NULL, NULL);
	CHECK(r.status == 0 && !strncmp(r.out.p, "sting ", 6));
	struct res v;
	run(&v, ARGS("sting", "version"), NULL, NULL);
	CHECK(v.status == 0 && !strcmp(v.out.p, r.out.p));
	res_free(&v);
	run(&v, ARGS("sting", "-V"), NULL, NULL);
	CHECK(v.status == 0 && !strcmp(v.out.p, r.out.p));
	res_free(&v);
	res_free(&r);
	/* Elsewhere -h/--version are bash's: bash --version prints bash's. */
	run(&r, ARGS("sting", "--version", "-c", "true"), NULL, NULL);
	CHECK(strstr(r.out.p, "GNU bash") != NULL);
	res_free(&r);
	/* sting shell never delegates. */
	expect(ARGS("sting", "shell", "-c", "x"), NULL, 2, "", "sting: shell: not a terminal option: -c\n");
	expect(ARGS("sting", "shell", "--rcfile"), NULL, 2, "", "sting: flag needs an argument: --rcfile\n");
	run(&r, ARGS("sting", "shell"), NULL, NULL);
	CHECK(r.status == 1 && strstr(r.err.p, "must be a terminal"));
	res_free(&r);
	run(&r, ARGS("sting", "shell", "--help"), NULL, NULL);
	CHECK(r.status == 0 && !strncmp(r.out.p, "usage: sting shell ", 19));
	res_free(&r);
	/* Subcommands run with their arguments. */
	expect(ARGS("sting", "classify", "ls -l"), NULL, 0, NULL, NULL);
}

/* ---- the terminal on a PTY ---- */

struct pty {
	int master;
	pid_t pid;
	st_buf out;
	int status;
};

static void put(const char *name, const char *content)
{
	char p[512];
	snprintf(p, sizeof p, "%s/%s", home, name);
	FILE *f = fopen(p, "w");
	fputs(content, f);
	fclose(f);
}

static void rm(const char *name)
{
	char p[512];
	snprintf(p, sizeof p, "%s/%s", home, name);
	unlink(p);
}

/* The log the startup files write ("" if none); removes it. */
static char *take_log(void)
{
	char p[512];
	snprintf(p, sizeof p, "%s/log", home);
	st_buf b = {0};
	int fd = open(p, O_RDONLY);
	if (fd >= 0) {
		drain(fd, &b);
		close(fd);
	}
	st_buf_put(&b, "", 1);
	unlink(p);
	return b.p;
}

static int pty_start(struct pty *t, char *const argv[])
{
	memset(t, 0, sizeof *t);
	t->master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (t->master < 0 || grantpt(t->master) || unlockpt(t->master))
		return -1;
	struct winsize ws = {.ws_row = 30, .ws_col = 100};
	ioctl(t->master, TIOCSWINSZ, &ws);
	char name[128];
	ptsname_r(t->master, name, sizeof name);
	char hv[600], rv[600];
	snprintf(hv, sizeof hv, "HOME=%s", home);
	snprintf(rv, sizeof rv, "XDG_RUNTIME_DIR=%s", home);
	t->pid = fork();
	if (t->pid == 0) {
		setsid();
		int s = open(name, O_RDWR);
		ioctl(s, TIOCSCTTY, 0);
		dup2(s, 0);
		dup2(s, 1);
		dup2(s, 2);
		if (s > 2)
			close(s);
		char pathv[4096];
		snprintf(pathv, sizeof pathv, "PATH=%s", getenv("PATH") ? getenv("PATH") : "/usr/bin:/bin");
		char *env[] = {hv, rv, pathv, "TERM=xterm-256color", "LANG=C.UTF-8", NULL};
		execve(bin, argv, env);
		_exit(99);
	}
	return t->pid > 0 ? 0 : -1;
}

static bool seen(const struct pty *t, const char *s)
{
	return t->out.p && memmem(t->out.p, t->out.n, s, strlen(s)) != NULL;
}

/* Reads PTY output until want shows up, the process exits or ms pass.
 * Returns true when the process has exited (status in t->status). */
static bool pty_pump(struct pty *t, int ms, const char *want)
{
	int64_t until = st_mono_ns() + (int64_t)ms * 1000000;
	while (st_mono_ns() < until) {
		if (want && seen(t, want))
			return false;
		struct pollfd p = {t->master, POLLIN, 0};
		if (poll(&p, 1, 50) > 0) {
			char buf[4096];
			ssize_t r = read(t->master, buf, sizeof buf);
			if (r > 0)
				st_buf_put(&t->out, buf, (size_t)r);
		}
		int st;
		if (waitpid(t->pid, &st, WNOHANG) == t->pid) {
			t->status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
			t->pid = 0;
			return true;
		}
	}
	return false;
}

static void pty_type(struct pty *t, const char *s)
{
	ssize_t w = write(t->master, s, strlen(s));
	(void)w;
}

static void pty_end(struct pty *t)
{
	if (t->pid > 0) {
		kill(t->pid, SIGKILL);
		waitpid(t->pid, NULL, 0);
	}
	close(t->master);
	st_buf_free(&t->out);
}

/* Waits for Sting's screen: the status line names the session. */
static bool ready(struct pty *t)
{
	pty_pump(t, 15000, "default");
	return seen(t, "default");
}

static void test_login_terminal(void)
{
	put(".bash_profile", "echo bash_profile >> ~/log\n");
	put(".profile", "echo profile >> ~/log\n");
	put(".bashrc", "echo bashrc >> ~/log\n");
	put(".bash_logout", "echo bash_logout >> ~/log\n");

	/* Login (argv[0] "-sting"): the profile, then ~/.bash_logout on /quit. */
	struct pty t;
	CHECK(pty_start(&t, ARGS("-sting")) == 0);
	CHECK(ready(&t));
	char *log = take_log();
	CHECK(!strcmp(log, "bash_profile\n"));
	free(log);
	pty_type(&t, "/quit\r");
	CHECK(pty_pump(&t, 8000, NULL) && t.status == 0);
	log = take_log();
	CHECK(!strcmp(log, "bash_logout\n"));
	free(log);
	pty_end(&t);

	/* `exit 4` typed at the prompt: bash's own exit, logout file, status. */
	CHECK(pty_start(&t, ARGS("sting", "--login")) == 0);
	CHECK(ready(&t));
	free(take_log());
	pty_type(&t, "exit 4\r");
	CHECK(pty_pump(&t, 8000, NULL) && t.status == 4);
	log = take_log();
	CHECK(!strcmp(log, "bash_logout\n"));
	free(log);
	pty_end(&t);

	/* Ctrl-D on the empty line ends a -l session the same way. */
	CHECK(pty_start(&t, ARGS("sting", "-li")) == 0);
	CHECK(ready(&t));
	free(take_log());
	pty_type(&t, "\x04");
	CHECK(pty_pump(&t, 8000, NULL) && t.status == 0);
	log = take_log();
	CHECK(!strcmp(log, "bash_logout\n"));
	free(log);
	pty_end(&t);

	/* Not a login: ~/.bashrc, no logout file. */
	CHECK(pty_start(&t, ARGS("sting")) == 0);
	CHECK(ready(&t));
	log = take_log();
	CHECK(!strcmp(log, "bashrc\n"));
	free(log);
	pty_type(&t, "/quit\r");
	CHECK(pty_pump(&t, 8000, NULL) && t.status == 0);
	log = take_log();
	CHECK(!strcmp(log, ""));
	free(log);
	pty_end(&t);

	/* --noprofile and --norc. */
	CHECK(pty_start(&t, ARGS("-sting", "--noprofile")) == 0);
	CHECK(ready(&t));
	log = take_log();
	CHECK(!strcmp(log, ""));
	free(log);
	pty_type(&t, "/quit\r");
	CHECK(pty_pump(&t, 8000, NULL) && t.status == 0);
	log = take_log();
	CHECK(!strcmp(log, "bash_logout\n"));
	free(log);
	pty_end(&t);
	CHECK(pty_start(&t, ARGS("sting", "--norc")) == 0);
	CHECK(ready(&t));
	log = take_log();
	CHECK(!strcmp(log, ""));
	free(log);
	pty_type(&t, "/quit\r");
	pty_pump(&t, 8000, NULL);
	pty_end(&t);
	put("other-rc", "echo other-rc >> ~/log\n");
	char rcpath[600];
	snprintf(rcpath, sizeof rcpath, "%s/other-rc", home);
	CHECK(pty_start(&t, ARGS("sting", "--init-file", rcpath)) == 0);
	CHECK(ready(&t));
	log = take_log();
	CHECK(!strcmp(log, "other-rc\n"));
	free(log);
	pty_type(&t, "/quit\r");
	pty_pump(&t, 8000, NULL);
	pty_end(&t);
	rm("other-rc");

	/* Terminal usage errors once the terminal would start. */
	CHECK(pty_start(&t, ARGS("sting", "--no-sandbox", "--no-net")) == 0);
	CHECK(pty_pump(&t, 8000, NULL) && t.status == 2);
	CHECK(seen(&t, "sting: --no-net needs the sandbox\r\n"));
	pty_end(&t);
	CHECK(pty_start(&t, ARGS("sting", "--model", "gpt")) == 0);
	CHECK(pty_pump(&t, 8000, NULL) && t.status == 2);
	CHECK(seen(&t, "sting: --model: model \"gpt\" is not anthropic/<id> or openai/<id>\r\n"));
	pty_end(&t);
	free(take_log());
}

/* Rule 6: the terminal cannot start (here bash exits during startup inside
 * Sting only), so Sting says why and becomes bash with the same arguments,
 * minus its own terminal-only options. */
static void test_fallback(void)
{
	put(".bash_profile", "echo bash_profile >> ~/log\nif [ -n \"$STING\" ]; then exit 3; fi\n");
	struct pty t;
	CHECK(pty_start(&t, ARGS("-sting", "--no-net")) == 0);
	pty_pump(&t, 15000, "sting: cannot start the terminal: shell exited during startup (status 3)");
	CHECK(seen(&t, "sting: cannot start the terminal: shell exited during startup (status 3)\r\n"));
	pty_pump(&t, 1000, NULL);
	pty_type(&t, "echo \"fallback $((6*7)) $0 $STING\"; shopt -q login_shell && echo login-on\r");
	pty_pump(&t, 5000, "fallback 42 -bash \r\n");
	CHECK(seen(&t, "fallback 42 -bash \r\n"));
	CHECK(seen(&t, "login-on\r\n"));
	pty_type(&t, "exit 6\r");
	CHECK(pty_pump(&t, 5000, NULL) && t.status == 6);
	/* The profile's `exit` in Sting's bash runs ~/.bash_logout too, as in
	 * any login bash. */
	char *log = take_log();
	CHECK(!strcmp(log, "bash_profile\nbash_logout\nbash_profile\nbash_logout\n"));
	if (strcmp(log, "bash_profile\nbash_logout\nbash_profile\nbash_logout\n"))
		fprintf(stderr, "fallback log: %s\n", log);
	free(log);
	pty_end(&t);
}

int main(void)
{
	signal(SIGPIPE, SIG_IGN);
	if (!realpath("bin/sting", bin)) {
		fprintf(stderr, "test_cli: bin/sting: %s (run from the repo root after make)\n", strerror(errno));
		return 1;
	}
	if (!mkdtemp(home)) {
		perror("mkdtemp");
		return 1;
	}
	test_delegation();
	test_usage();
	test_own_commands();
	test_login_terminal();
	test_fallback();
	static const char *const files[] = {".bash_profile", ".profile", ".bashrc", ".bash_logout",
					    ".bash_history", ".sh_history", "log"};
	for (size_t i = 0; i < sizeof files / sizeof files[0]; i++)
		rm(files[i]);
	char cmd[600];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", home);
	if (system(cmd) != 0)
		failures++;
	if (failures) {
		fprintf(stderr, "test_cli: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_cli: ok");
	return 0;
}
