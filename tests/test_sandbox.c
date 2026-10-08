/* test_sandbox.c - real-kernel RAM sandboxes: isolation, exact diff, apply,
 * RAM backing and size cap, PTY spawn, errors, no leftover processes. */
#include "sting/base.h"
#include "sting/sandbox.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <limits.h>
#include <stddef.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static int failures;
#define CHECK(c)                                                                          \
	do {                                                                              \
		if (!(c)) {                                                               \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                                       \
		}                                                                         \
	} while (0)

static char tmproot[256];

static st_sandbox *new_sb(const char *lower, int64_t size)
{
	st_sandbox_opts o = {.size_bytes = size};
	return st_sandbox_new(lower, &o);
}

static void sh(const char *fmt, ...) ST_PRINTF(1, 2);
static void sh(const char *fmt, ...)
{
	char cmd[4096];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(cmd, sizeof cmd, fmt, ap);
	va_end(ap);
	if (system(cmd) != 0) {
		fprintf(stderr, "setup failed: %s\n", cmd);
		exit(1);
	}
}

static char *slurp(const char *path)
{
	FILE *f = fopen(path, "re");
	if (!f)
		return NULL;
	st_buf b = {0};
	char tmp[4096];
	size_t n;
	while ((n = fread(tmp, 1, sizeof tmp, f)) > 0)
		st_buf_put(&b, tmp, n);
	fclose(f);
	if (!b.p)
		st_buf_put(&b, "", 0);
	return b.p;
}

static bool file_is(const char *dir, const char *rel, const char *want)
{
	char p[1024];
	snprintf(p, sizeof p, "%s/%s", dir, rel);
	char *got = slurp(p);
	bool ok = got && !strcmp(got, want);
	free(got);
	return ok;
}

static bool exists(const char *dir, const char *rel)
{
	char p[1024];
	struct stat st;
	snprintf(p, sizeof p, "%s/%s", dir, rel);
	return lstat(p, &st) == 0;
}

static int run_in(st_sandbox *sb, const char *script)
{
	char *argv[] = {"sh", "-c", (char *)script, NULL};
	int fds[3] = {0, 1, 2};
	pid_t pid = st_sandbox_spawn(sb, argv, environ, NULL, fds, 3, false, false);
	if (pid < 0) {
		fprintf(stderr, "spawn: %s\n", st_errmsg());
		return -1;
	}
	int ws;
	while (waitpid(pid, &ws, 0) < 0 && errno == EINTR) {
	}
	return WIFEXITED(ws) ? WEXITSTATUS(ws) : 128 + WTERMSIG(ws);
}

static void make_lower(const char *dir)
{
	sh("rm -rf %s && mkdir -p %s/d %s/d2 %s/keep && printf A > %s/a && printf F > %s/d/f && "
	   "printf G > %s/d2/g && ln -s a %s/sym && chmod 755 %s/keep",
	   dir, dir, dir, dir, dir, dir, dir, dir, dir);
}

static const char *script =
	"set -e; printf new > new.txt; printf B > a; rm d2/g; rm -rf d; mkdir d; printf x > d/h;"
	"mkdir -p n/m; printf yy > n/m/z; ln -s new.txt link2; chmod 700 keep;"
	"mkdir ro; printf r > ro/x; chmod 555 ro";

/* ---- exact diff, host untouched ---- */
static void test_diff(void)
{
	char lower[512];
	snprintf(lower, sizeof lower, "%s/proj", tmproot);
	make_lower(lower);
	st_sandbox *sb = new_sb(lower, 64 << 20);
	CHECK(sb != NULL);
	if (!sb) {
		fprintf(stderr, "sandbox: %s\n", st_errmsg());
		return;
	}
	CHECK(run_in(sb, script) == 0);
	/* host untouched */
	CHECK(file_is(lower, "a", "A"));
	CHECK(file_is(lower, "d/f", "F"));
	CHECK(file_is(lower, "d2/g", "G"));
	CHECK(!exists(lower, "new.txt") && !exists(lower, "n") && !exists(lower, "ro"));
	st_change *ch;
	size_t n;
	CHECK(st_sandbox_diff(sb, &ch, &n) == 0);
	static const struct {
		const char *path, *op;
		int64_t size;
	} want[] = {
		{"a", "modify", 1},      {"d", "opaque", 0},     {"d/h", "add", 1},
		{"d2/g", "delete", 0},   {"keep", "modify", 0},  {"link2", "add", 7},
		{"n", "add", 0},         {"n/m", "add", 0},      {"n/m/z", "add", 2},
		{"new.txt", "add", 3},   {"ro", "add", 0},       {"ro/x", "add", 1},
	};
	CHECK(n == ST_ARRAY_LEN(want));
	for (size_t i = 0; i < n && i < ST_ARRAY_LEN(want); i++) {
		bool ok = !strcmp(ch[i].path.p, want[i].path) && !strcmp(ch[i].op.p, want[i].op) &&
			  ch[i].size == want[i].size && ch[i].path.n == strlen(want[i].path);
		if (!ok)
			fprintf(stderr, "diff[%zu] = %s %s %lld\n", i, ch[i].op.p, ch[i].path.p,
				(long long)ch[i].size);
		CHECK(ok);
	}
	st_changes_free(ch, n);

	/* apply a subset to a copy; unknown path rejects everything */
	char copy[512];
	snprintf(copy, sizeof copy, "%s/copy", tmproot);
	sh("rm -rf %s && cp -a %s %s", copy, lower, copy);
	const char *bogus[] = {"a", "nope"};
	CHECK(st_sandbox_apply(sb, bogus, 2, copy) == -1);
	CHECK(strstr(st_errmsg(), "nope: no such change") != NULL);
	CHECK(file_is(copy, "a", "A"));
	const char *subset[] = {"n", lower /* absolute "<lower>/new.txt" form below */};
	char absnew[600];
	snprintf(absnew, sizeof absnew, "%s/new.txt", lower);
	subset[1] = absnew;
	CHECK(st_sandbox_apply(sb, subset, 2, copy) == 4);
	CHECK(file_is(copy, "n/m/z", "yy") && file_is(copy, "new.txt", "new"));
	CHECK(file_is(copy, "a", "A") && file_is(copy, "d/f", "F"));

	/* apply everything to the lower dir (the default) */
	CHECK(st_sandbox_apply(sb, NULL, 0, NULL) == 12);
	CHECK(file_is(lower, "a", "B"));
	CHECK(!exists(lower, "d/f") && file_is(lower, "d/h", "x"));
	CHECK(!exists(lower, "d2/g") && exists(lower, "d2"));
	CHECK(file_is(lower, "new.txt", "new") && file_is(lower, "n/m/z", "yy"));
	CHECK(file_is(lower, "ro/x", "r"));
	char p[600], target[64];
	snprintf(p, sizeof p, "%s/link2", lower);
	ssize_t tn = readlink(p, target, sizeof target - 1);
	CHECK(tn == 7 && !memcmp(target, "new.txt", 7));
	struct stat st;
	snprintf(p, sizeof p, "%s/keep", lower);
	CHECK(stat(p, &st) == 0 && (st.st_mode & 07777) == 0700);
	snprintf(p, sizeof p, "%s/ro", lower);
	CHECK(stat(p, &st) == 0 && (st.st_mode & 07777) == 0555);
	/* no temp files left behind */
	sh("! find %s -name '.*.sting-*' | grep -q .", lower);
	sh("chmod -R u+w %s", lower);
	st_sandbox_free(sb);
}

struct want_ignored {
	const char *path;
	bool ignored;
};

/* The change list is exactly want (path -> ignored), in any order. */
static bool ignored_marks(const st_change *ch, size_t n, const struct want_ignored *want,
			  size_t nw)
{
	bool ok = n == nw;
	for (size_t i = 0; i < n; i++) {
		size_t k = 0;
		while (k < nw && strcmp(want[k].path, ch[i].path.p) != 0)
			k++;
		if (k == nw || want[k].ignored != ch[i].ignored) {
			fprintf(stderr, "ignored mark: %s %s ignored=%d\n", ch[i].op.p, ch[i].path.p,
				ch[i].ignored);
			ok = false;
		}
	}
	return ok;
}

/* ---- diff marks what the project's ignore rules and the tool-cache list
 * exclude; apply without paths skips those, with paths applies them (Go
 * TestIgnoredChanges) ---- */
static void test_ignored_changes(void)
{
	if (system("command -v git >/dev/null 2>&1") != 0) {
		fprintf(stderr, "test_sandbox: ignored changes skipped (git not installed)\n");
		return;
	}
	char lower[512];
	snprintf(lower, sizeof lower, "%s/ign", tmproot);
	sh("rm -rf %s && mkdir -p %s/sub && cd %s && printf '*.log\\nbuild/\\n' > .gitignore && "
	   "printf 'gen/\\n' > sub/.gitignore && printf 'tracked\\n' > keep.log && "
	   "printf 'x = 1\\n' > src.py && git init -q && "
	   "git add -f .gitignore sub/.gitignore keep.log src.py && "
	   "git -c user.email=t@t -c user.name=t commit -qm init",
	   lower, lower, lower);
	st_sandbox *sb = new_sb(lower, 16 << 20);
	CHECK(sb != NULL);
	if (!sb) {
		fprintf(stderr, "sandbox: %s\n", st_errmsg());
		return;
	}
	CHECK(run_in(sb, "echo y >> src.py; echo more >> keep.log; echo l > new.log; "
			 "mkdir -p build/o sub/gen __pycache__ pkg/.pytest_cache/v node_modules/.cache/x\n"
			 "echo o > build/o/a.o; echo g > sub/gen/f; echo c > __pycache__/src.cpython-311.pyc; "
			 "echo p > pkg/.pytest_cache/v/n; echo m > node_modules/.cache/x/m\n"
			 "echo n > notes.txt; echo c > .coverage; echo q > pkg/mod.pyc") == 0);
	static const struct want_ignored want[] = {
		{"src.py", false},
		{"keep.log", false},
		{"notes.txt", false},
		{"pkg", false},
		{"node_modules", false},
		{"sub/gen", true},
		{"sub/gen/f", true},
		{"new.log", true},
		{"build", true},
		{"build/o", true},
		{"build/o/a.o", true},
		{"__pycache__", true},
		{"__pycache__/src.cpython-311.pyc", true},
		{"pkg/.pytest_cache", true},
		{"pkg/.pytest_cache/v", true},
		{"pkg/.pytest_cache/v/n", true},
		{".coverage", true},
		{"pkg/mod.pyc", true},
		{"node_modules/.cache", true},
		{"node_modules/.cache/x", true},
		{"node_modules/.cache/x/m", true},
	};
	st_change *ch;
	size_t n;
	CHECK(st_sandbox_diff(sb, &ch, &n) == 0);
	CHECK(ignored_marks(ch, n, want, ST_ARRAY_LEN(want)));
	st_changes_free(ch, n);
	long applied = st_sandbox_apply(sb, NULL, 0, NULL);
	if (applied != 5)
		fprintf(stderr, "apply all: %ld %s\n", applied, applied < 0 ? st_errmsg() : "");
	CHECK(applied == 5);
	static const char *const skipped[] = {"new.log", "build", "__pycache__", ".coverage",
					      "sub/gen"};
	for (size_t i = 0; i < ST_ARRAY_LEN(skipped); i++) {
		if (exists(lower, skipped[i]))
			fprintf(stderr, "ignored %s applied\n", skipped[i]);
		CHECK(!exists(lower, skipped[i]));
	}
	const char *explicit_paths[] = {"new.log", "build"};
	applied = st_sandbox_apply(sb, explicit_paths, 2, NULL);
	if (applied != 4)
		fprintf(stderr, "explicit ignored paths: %ld %s\n", applied,
			applied < 0 ? st_errmsg() : "");
	CHECK(applied == 4);
	CHECK(file_is(lower, "build/o/a.o", "o\n"));
	st_sandbox_free(sb);
}

/* ---- outside a git work tree, or without git, only the cache list
 * applies (Go TestIgnoredWithoutGit) ---- */
static void test_ignored_without_git(void)
{
	char lower[512];
	snprintf(lower, sizeof lower, "%s/ignnogit", tmproot);
	sh("rm -rf %s && mkdir -p %s", lower, lower);
	st_sandbox *sb = new_sb(lower, 16 << 20);
	CHECK(sb != NULL);
	if (!sb) {
		fprintf(stderr, "sandbox: %s\n", st_errmsg());
		return;
	}
	CHECK(run_in(sb, "echo l > a.log; mkdir __pycache__; echo c > __pycache__/a.pyc") == 0);
	static const struct want_ignored want[] = {
		{"a.log", false}, {"__pycache__", true}, {"__pycache__/a.pyc", true}};
	st_change *ch;
	size_t n;
	CHECK(st_sandbox_diff(sb, &ch, &n) == 0);
	CHECK(ignored_marks(ch, n, want, ST_ARRAY_LEN(want))); /* no repo */
	st_changes_free(ch, n);
	if (system("command -v git >/dev/null 2>&1") == 0)
		sh("cd %s && printf '*.log\\n' > .gitignore && git init -q && git add -f .gitignore && "
		   "git -c user.email=t@t -c user.name=t commit -qm init",
		   lower);
	/* git cannot be found */
	const char *old = getenv("PATH");
	char *path = old ? st_xstrndup(old, strlen(old)) : NULL;
	char empty[600];
	snprintf(empty, sizeof empty, "%s/nopath", tmproot);
	mkdir(empty, 0700);
	setenv("PATH", empty, 1);
	CHECK(st_sandbox_diff(sb, &ch, &n) == 0);
	CHECK(ignored_marks(ch, n, want, ST_ARRAY_LEN(want))); /* no git */
	st_changes_free(ch, n);
	if (path)
		setenv("PATH", path, 1);
	else
		unsetenv("PATH");
	free(path);
	st_sandbox_free(sb);
}

/* ---- two sandboxes on one project do not see each other ---- */
static void test_isolation(void)
{
	char lower[512];
	snprintf(lower, sizeof lower, "%s/iso", tmproot);
	make_lower(lower);
	st_sandbox *a = new_sb(lower, 16 << 20);
	st_sandbox *b = new_sb(lower, 16 << 20);
	CHECK(a && b);
	if (!a || !b)
		return;
	CHECK(run_in(a, "printf one > only-a") == 0);
	CHECK(run_in(b, "test ! -e only-a && test \"$(cat a)\" = A") == 0);
	CHECK(run_in(a, "test \"$(cat only-a)\" = one") == 0);
	/* sting itself reaches the merged view through /proc/<init>/root (the
	 * agent's read/write/edit tools and the judge rely on this) */
	char via[800];
	snprintf(via, sizeof via, "/proc/%d/root%s/via-proc", (int)st_sandbox_init_pid(a), lower);
	FILE *f = fopen(via, "we");
	CHECK(f && fputs("vp", f) >= 0 && fclose(f) == 0);
	CHECK(run_in(a, "test \"$(cat via-proc)\" = vp") == 0);
	CHECK(!exists(lower, "via-proc"));
	snprintf(via, sizeof via, "/proc/%d/root%s", (int)st_sandbox_init_pid(a), lower);
	CHECK(file_is(via, "only-a", "one"));
	/* the project path is the real path inside */
	char probe[700];
	snprintf(probe, sizeof probe, "test \"$(pwd -P)\" = '%s'", lower);
	CHECK(run_in(a, probe) == 0);
	/* the rest of /tmp is a fresh, empty tmpfs: the project's siblings
	 * are not visible, and writes there never reach the host */
	snprintf(probe, sizeof probe, "test ! -e '%s/outside-host' && printf h > '%s/outside'",
		 tmproot, tmproot);
	sh("printf x > %s/outside-host", tmproot);
	CHECK(run_in(a, probe) == 0);
	CHECK(!exists(tmproot, "outside"));
	st_sandbox_free(a);
	st_sandbox_free(b);
	CHECK(!exists(lower, "only-a"));
}

/* ---- tmpfs in RAM with a hard cap ---- */
static void test_ram(void)
{
	char lower[512];
	snprintf(lower, sizeof lower, "%s/ram", tmproot);
	make_lower(lower);
	st_sandbox *sb = new_sb(lower, 1 << 20);
	CHECK(sb != NULL);
	if (!sb)
		return;
	char path[64];
	snprintf(path, sizeof path, "/proc/%d/mountinfo", (int)st_sandbox_init_pid(sb));
	char *mi = slurp(path);
	CHECK(mi != NULL);
	/* inside: tmpfs and then overlay mounted at the project path */
	char needle[700];
	snprintf(needle, sizeof needle, " %s rw,nosuid,nodev", lower);
	char *t = mi ? strstr(mi, needle) : NULL;
	CHECK(t && strstr(t, " - tmpfs ") && strstr(t, "size=1024k"));
	char *o = t ? strstr(t + 1, needle) : NULL;
	CHECK(o && strstr(o, " - overlay ") && strstr(o, "userxattr"));
	free(mi);
	/* the host sees no new mount */
	mi = slurp("/proc/self/mountinfo");
	CHECK(mi && !strstr(mi, needle));
	free(mi);
	/* 4 MiB into a 1 MiB sandbox fails with ENOSPC; nothing reaches disk */
	CHECK(run_in(sb, "dd if=/dev/zero of=big bs=1M count=4 2>/dev/null") != 0);
	CHECK(!exists(lower, "big"));
	st_sandbox_free(sb);
}

/* ---- PTY child is a session leader with a controlling tty ---- */
static void test_pty(void)
{
	char lower[512];
	snprintf(lower, sizeof lower, "%s/pty", tmproot);
	make_lower(lower);
	st_sandbox *sb = new_sb(lower, 16 << 20);
	CHECK(sb != NULL);
	if (!sb)
		return;
	int m = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
	CHECK(m >= 0 && grantpt(m) == 0 && unlockpt(m) == 0);
	int s = open(ptsname(m), O_RDWR | O_NOCTTY | O_CLOEXEC);
	CHECK(s >= 0);
	char *argv[] = {"sh", "-c", "test -t 0 && printf 'tty:%s\\n' \"$(ps -o tty= -p $$)\"; "
				    "cat a",
			NULL};
	int fds[3] = {s, s, s};
	pid_t pid = st_sandbox_spawn(sb, argv, environ, NULL, fds, 3, true, true);
	CHECK(pid > 0);
	close(s);
	st_buf out = {0};
	char buf[256];
	for (;;) {
		struct pollfd p = {m, POLLIN, 0};
		if (poll(&p, 1, 5000) <= 0)
			break;
		ssize_t r = read(m, buf, sizeof buf);
		if (r <= 0)
			break;
		st_buf_put(&out, buf, (size_t)r);
	}
	int ws;
	waitpid(pid, &ws, 0);
	CHECK(WIFEXITED(ws) && WEXITSTATUS(ws) == 0);
	CHECK(out.p && strstr(out.p, "tty:pts/") && strstr(out.p, "A"));
	st_buf_free(&out);
	close(m);
	st_sandbox_free(sb);
}

/* ---- precise errors, no fallback ---- */
static void test_errors(void)
{
	CHECK(new_sb("/nonexistent/sting", 0) == NULL);
	CHECK(strstr(st_errmsg(), "No such file") != NULL);
	CHECK(new_sb("/", 0) == NULL);
	CHECK(strstr(st_errmsg(), "root directory") != NULL);
	char lower[512];
	snprintf(lower, sizeof lower, "%s/err", tmproot);
	make_lower(lower);
	st_sandbox *sb = new_sb(lower, 1 << 20);
	CHECK(sb != NULL);
	if (!sb)
		return;
	char *argv[] = {"no-such-program-sting", NULL};
	int fds[3] = {0, 1, 2};
	CHECK(st_sandbox_spawn(sb, argv, environ, NULL, fds, 3, false, false) == -1);
	CHECK(strstr(st_errmsg(), "exec: No such file") != NULL);
	char *ok[] = {"true", NULL};
	CHECK(st_sandbox_spawn(sb, ok, environ, "/nonexistent-dir", fds, 3, false, false) == -1);
	CHECK(strstr(st_errmsg(), "chdir /nonexistent-dir") != NULL);
	st_sandbox_free(sb);
}

static ino_t userns_of(pid_t pid)
{
	char p[64];
	struct stat st;
	snprintf(p, sizeof p, "/proc/%d/ns/user", (int)pid);
	return stat(p, &st) == 0 ? st.st_ino : 0;
}

static bool zombie(long pid)
{
	char p[64];
	snprintf(p, sizeof p, "/proc/%ld/stat", pid);
	char *s = slurp(p);
	char *rp = s ? strrchr(s, ')') : NULL;
	bool z = !rp || rp[2] == 'Z' || rp[2] == 'X';
	free(s);
	return z;
}

static int count_in_ns(ino_t ns)
{
	int n = 0;
	DIR *d = opendir("/proc");
	struct dirent *de;
	while (d && (de = readdir(d))) {
		char *end;
		long pid = strtol(de->d_name, &end, 10);
		if (!*end && pid > 0 && userns_of((pid_t)pid) == ns && !zombie(pid))
			n++;
	}
	if (d)
		closedir(d);
	return n;
}

/* ---- destroy leaves no process behind, even ones that escaped via setsid ---- */
static void test_no_leftovers(void)
{
	char lower[512];
	snprintf(lower, sizeof lower, "%s/left", tmproot);
	make_lower(lower);
	st_sandbox *sb = new_sb(lower, 1 << 20);
	CHECK(sb != NULL);
	if (!sb)
		return;
	pid_t init = st_sandbox_init_pid(sb);
	ino_t ns = userns_of(init);
	CHECK(ns != 0 && ns != userns_of(getpid()));
	char *argv[] = {"sh", "-c", "setsid sleep 1000 & sleep 1000 & sleep 1000", NULL};
	int fds[3] = {-1, 1, 2};
	pid_t pid = st_sandbox_spawn(sb, argv, environ, NULL, fds, 3, true, false);
	CHECK(pid > 0);
	for (int i = 0; i < 200 && count_in_ns(ns) < 4; i++)
		usleep(5000);
	CHECK(count_in_ns(ns) >= 4); /* init + 3 sleeps (+ sh unless it exec'd the last) */
	int64_t t0 = st_mono_ns();
	st_sandbox_free(sb);
	int ws;
	CHECK(waitpid(pid, &ws, 0) == pid && WIFSIGNALED(ws) && WTERMSIG(ws) == SIGKILL);
	/* init (not our child) finishes exiting once its namespace is empty
	 * and is reaped by the host's reaper */
	for (int i = 0; i < 400 && (count_in_ns(ns) || kill(init, 0) == 0); i++)
		usleep(5000);
	CHECK(count_in_ns(ns) == 0);
	CHECK(kill(init, 0) < 0 && errno == ESRCH);
	printf("test_sandbox: destroy with %s processes, until init is gone: %.2f ms\n", ">=4",
	       (st_mono_ns() - t0) / 1e6);
}

/* ---- creation latency and spawn latency (reported, not asserted) ---- */
static void bench(void)
{
	char lower[512];
	snprintf(lower, sizeof lower, "%s/bench", tmproot);
	make_lower(lower);
	enum { N = 20 };
	int64_t create = 0, spawn = 0, destroy = 0;
	for (int i = 0; i < N; i++) {
		int64_t t0 = st_mono_ns();
		st_sandbox *sb = new_sb(lower, 1 << 20);
		int64_t t1 = st_mono_ns();
		CHECK(sb != NULL);
		if (!sb)
			return;
		char *argv[] = {"/bin/true", NULL};
		int fds[3] = {-1, -1, -1};
		pid_t pid = st_sandbox_spawn(sb, argv, environ, NULL, fds, 3, false, false);
		int64_t t2 = st_mono_ns();
		CHECK(pid > 0);
		waitpid(pid, NULL, 0);
		int64_t t3 = st_mono_ns();
		st_sandbox_free(sb);
		create += t1 - t0;
		spawn += t2 - t1;
		destroy += st_mono_ns() - t3;
	}
	printf("test_sandbox: mean over %d: create %.2f ms, spawn (to exec) %.2f ms, destroy %.2f ms\n",
	       N, create / 1e6 / N, spawn / 1e6 / N, destroy / 1e6 / N);
}

/* ---- nothing written in a sandbox reaches the host disk (spec section 9) ---- */
static char real_home[1024];

/* The real $HOME of whoever runs the tests: writes anywhere in it either
 * land in a discarded overlay or fail read-only (when submounts force
 * per-entry overlays); either way nothing appears on disk. */
static void test_real_home(void)
{
	if (!real_home[0])
		return;
	char lower[512];
	snprintf(lower, sizeof lower, "%s/realhome", tmproot);
	make_lower(lower);
	char saved[1024];
	snprintf(saved, sizeof saved, "%s", getenv("HOME"));
	setenv("HOME", real_home, 1);
	int64_t t0 = st_mono_ns();
	st_sandbox *sb = new_sb(lower, 16 << 20);
	int64_t t1 = st_mono_ns();
	if (!sb) {
		setenv("HOME", saved, 1);
		CHECK(sb != NULL);
		return;
	}
	CHECK(run_in(sb, "{ printf p > \"$HOME/.sting-test-probe\"; mkdir -p \"$HOME/.cache\" &&"
			 " printf p > \"$HOME/.cache/.sting-test-probe\"; } 2>/dev/null; true") == 0);
	setenv("HOME", saved, 1);
	st_sandbox_free(sb);
	CHECK(!exists(real_home, ".sting-test-probe") && !exists(real_home, ".cache/.sting-test-probe"));
	printf("test_sandbox: create with the real HOME (%s): %.1f ms\n", real_home, (t1 - t0) / 1e6);
}

static void test_host_writes(void)
{
	char lower[512], home[512];
	snprintf(lower, sizeof lower, "%s/hostw", tmproot);
	snprintf(home, sizeof home, "%s/home", tmproot);
	make_lower(lower);
	sh("rm -rf %s && mkdir -p %s/.cache && printf rc > %s/.rc", home, home, home);
	setenv("HOME", home, 1);
	st_sandbox *sb = new_sb(lower, 16 << 20);
	CHECK(sb != NULL);
	if (!sb)
		return;
	/* scratch dirs and $HOME are writable and readable inside... */
	CHECK(run_in(sb, "set -e; printf t > /tmp/sting-w; printf v > /var/tmp/sting-w;"
			 "printf s > /dev/shm/sting-w; printf h > \"$HOME/.cache/w\";"
			 "printf n > \"$HOME/new\"; test \"$(cat \"$HOME/.rc\")\" = rc;"
			 "test \"$(cat /tmp/sting-w)\" = t; echo ok > /dev/null") == 0);
	/* ...everything else is read-only */
	CHECK(run_in(sb, "touch /var/sting-w 2>&1 | grep -q 'Read-only file system'") == 0);
	CHECK(run_in(sb, "printf p > proj") == 0);
	st_change *ch;
	size_t n;
	CHECK(st_sandbox_diff(sb, &ch, &n) == 0);
	CHECK(n == 1 && !strcmp(ch[0].path.p, "proj")); /* only the project is a change */
	st_changes_free(ch, n);
	st_sandbox_free(sb);
	CHECK(!exists("/tmp", "sting-w") && !exists("/var/tmp", "sting-w"));
	CHECK(!exists("/dev/shm", "sting-w"));
	CHECK(!exists(home, ".cache/w") && !exists(home, "new") && !exists(lower, "proj"));
}

/* ---- helper modes of this binary, run inside sandboxes ---- */

/* `test_sandbox __probe <what> <arg>`: exit 0 when the probe succeeds. */
static int probe_main(const char *what, const char *arg)
{
	if (!strcmp(what, "kill"))
		return kill((pid_t)atoi(arg), 0) == 0 ? 0 : 1;
	int fd = -1;
	if (!strcmp(what, "tcp")) {
		struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)atoi(arg)),
					.sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
		fd = socket(AF_INET, SOCK_STREAM, 0);
		return fd >= 0 && connect(fd, (struct sockaddr *)&a, sizeof a) == 0 ? 0 : 1;
	}
	struct sockaddr_un u = {.sun_family = AF_UNIX};
	socklen_t len;
	if (!strcmp(what, "abstract")) {
		size_t n = strlen(arg);
		memcpy(u.sun_path + 1, arg, n); /* leading NUL: abstract namespace */
		len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n);
	} else {
		snprintf(u.sun_path, sizeof u.sun_path, "%s", arg);
		len = sizeof u;
	}
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	return fd >= 0 && connect(fd, (struct sockaddr *)&u, len) == 0 ? 0 : 1;
}

/* Run this test binary inside the sandbox as a probe. It is handed over
 * as fd 3 and executed through /proc/self/fd/3, because its own path may
 * be hidden there (a build under /tmp lands on the sandbox's fresh /tmp). */
static int probe(st_sandbox *sb, const char *what, const char *arg)
{
	int exe = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
	char *argv[] = {"/proc/self/fd/3", "__probe", (char *)what, (char *)arg, NULL};
	int fds[4] = {0, 1, 2, exe};
	pid_t pid = exe < 0 ? -1 : st_sandbox_spawn(sb, argv, environ, NULL, fds, 4, false, false);
	if (exe >= 0)
		close(exe);
	if (pid < 0) {
		fprintf(stderr, "probe spawn: %s\n", st_errmsg());
		return -1;
	}
	int ws;
	while (waitpid(pid, &ws, 0) < 0 && errno == EINTR) {
	}
	return WIFEXITED(ws) ? WEXITSTATUS(ws) : 128 + WTERMSIG(ws);
}

static int listen_on(int domain, const void *addr, socklen_t len)
{
	int fd = socket(domain, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0 || bind(fd, addr, len) < 0 || listen(fd, 4) < 0) {
		perror("listen");
		exit(1);
	}
	return fd;
}

/* ---- containment (spec section 9): host processes invisible and
 * unkillable, the runtime dir (session socket) hidden, no capabilities
 * and no_new_privs, the overlay cannot be unmounted, --no-net cuts TCP and
 * abstract Unix sockets ---- */
static void test_containment(void)
{
	char lower[512], run[512];
	snprintf(lower, sizeof lower, "%s/contain", tmproot);
	snprintf(run, sizeof run, "%s/run", tmproot);
	make_lower(lower);
	sh("rm -rf %s && mkdir -m 700 %s", run, run);
	setenv("XDG_RUNTIME_DIR", run, 1);
	/* a session-like socket in the runtime dir, an abstract one and TCP */
	struct sockaddr_un su = {.sun_family = AF_UNIX};
	snprintf(su.sun_path, sizeof su.sun_path, "%.90s/default.sock", run);
	int s1 = listen_on(AF_UNIX, &su, sizeof su);
	struct sockaddr_un ab = {.sun_family = AF_UNIX};
	char abname[64];
	snprintf(abname, sizeof abname, "sting-test-%d", (int)getpid());
	memcpy(ab.sun_path + 1, abname, strlen(abname));
	int s2 = listen_on(AF_UNIX, &ab,
			   (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + strlen(abname)));
	struct sockaddr_in ti = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
	int s3 = listen_on(AF_INET, &ti, sizeof ti);
	socklen_t tl = sizeof ti;
	getsockname(s3, (struct sockaddr *)&ti, &tl);
	char port[16], hostpid[16];
	snprintf(port, sizeof port, "%d", ntohs(ti.sin_port));
	pid_t victim = fork();
	if (victim == 0) {
		pause();
		_exit(0);
	}
	snprintf(hostpid, sizeof hostpid, "%d", (int)victim);

	st_sandbox *sb = new_sb(lower, 16 << 20);
	CHECK(sb != NULL);
	if (sb) {
		/* the host side really works */
		CHECK(probe_main("unix", su.sun_path) == 0 && probe_main("kill", hostpid) == 0);
		/* host pids: absent from /proc and unkillable */
		char cmd[1400];
		snprintf(cmd, sizeof cmd,
			 "test ! -e /proc/%s && tr '\\0' ' ' < /proc/1/cmdline | grep -q __sandbox-init",
			 hostpid);
		CHECK(run_in(sb, cmd) == 0);
		CHECK(probe(sb, "kill", hostpid) == 1);
		CHECK(run_in(sb, "test \"$(ls /proc | grep -c '^[0-9]')\" -le 6") == 0);
		/* the runtime dir is an empty private directory: no session socket */
		snprintf(cmd, sizeof cmd, "test -z \"$(ls -A '%s')\" && printf x > '%s/w'", run, run);
		CHECK(run_in(sb, cmd) == 0);
		CHECK(probe(sb, "unix", su.sun_path) == 1);
		CHECK(!exists(run, "w"));
		/* no capabilities, no way to gain any */
		CHECK(run_in(sb, "grep -q '^NoNewPrivs:\t1$' /proc/self/status && "
				 "test $(grep -c '^Cap\\(Inh\\|Prm\\|Eff\\|Amb\\):\t0000000000000000$' "
				 "/proc/self/status) = 4") == 0);
		/* the overlay (and the hidden tmpfs under it) stay mounted */
		snprintf(cmd, sizeof cmd, "! umount '%s' 2>/dev/null && ! umount -l '%s' 2>/dev/null",
			 lower, lower);
		CHECK(run_in(sb, cmd) == 0);
		/* the remaining exposure without --no-net: network and abstract sockets */
		CHECK(probe(sb, "tcp", port) == 0);
		CHECK(probe(sb, "abstract", abname) == 0);
		st_sandbox_free(sb);
	}
	/* a runtime dir inside $HOME stays hidden: the cover is mounted after
	 * the $HOME overlay */
	char hrun[600];
	snprintf(hrun, sizeof hrun, "%s/rt", getenv("HOME"));
	sh("rm -rf %s && mkdir -m 700 %s && printf s > %s/secret", hrun, hrun, hrun);
	setenv("XDG_RUNTIME_DIR", hrun, 1);
	sb = new_sb(lower, 16 << 20);
	CHECK(sb != NULL);
	if (sb) {
		char cmd[1400];
		snprintf(cmd, sizeof cmd, "test -d '%s' && test -z \"$(ls -A '%s')\"", hrun, hrun);
		CHECK(run_in(sb, cmd) == 0);
		st_sandbox_free(sb);
	}
	sh("rm -rf %s", hrun);
	st_sandbox_opts nonet = {.size_bytes = 16 << 20, .no_net = true};
	sb = st_sandbox_new(lower, &nonet);
	CHECK(sb != NULL);
	if (sb) {
		CHECK(probe(sb, "tcp", port) == 1);
		CHECK(probe(sb, "abstract", abname) == 1);
		CHECK(run_in(sb, "printf p > proj-nonet") == 0); /* still a working sandbox */
		st_sandbox_free(sb);
	}
	kill(victim, SIGKILL);
	waitpid(victim, NULL, 0);
	close(s1);
	close(s2);
	close(s3);
	unsetenv("XDG_RUNTIME_DIR");
}

/* ---- $HOME with a mount inside: per-entry overlays, the mount and the
 * files beside it stay read-only. A helper user+mount namespace mounts a
 * tmpfs on an existing top-level directory (not under /tmp, which every
 * sandbox replaces), builds a HOME there and mounts another tmpfs inside
 * it, so the sandbox sees locked mounts exactly like real submounts. ---- */
static void test_home_submount(void)
{
	char lower[512], home[512];
	snprintf(lower, sizeof lower, "%s/hsub", tmproot);
	make_lower(lower);
	const char *base = NULL;
	static const char *const bases[] = {"/mnt", "/srv", "/opt", "/media"};
	struct stat st;
	for (size_t i = 0; i < ST_ARRAY_LEN(bases) && !base; i++)
		if (stat(bases[i], &st) == 0 && S_ISDIR(st.st_mode))
			base = bases[i];
	CHECK(base != NULL);
	if (!base)
		return;
	snprintf(home, sizeof home, "%s/home2", base);
	fflush(NULL); /* the child exits through _exit after its own output */
	pid_t pid = fork();
	if (pid == 0) {
		char map[64];
		unsigned uid = (unsigned)geteuid(), gid = (unsigned)getegid();
		FILE *f;
		if (unshare(CLONE_NEWUSER | CLONE_NEWNS) < 0)
			_exit(10);
		if (!(f = fopen("/proc/self/setgroups", "w")) || fputs("deny", f) < 0 || fclose(f))
			_exit(11);
		snprintf(map, sizeof map, "%u %u 1", uid, uid);
		if (!(f = fopen("/proc/self/uid_map", "w")) || fputs(map, f) < 0 || fclose(f))
			_exit(12);
		snprintf(map, sizeof map, "%u %u 1", gid, gid);
		if (!(f = fopen("/proc/self/gid_map", "w")) || fputs(map, f) < 0 || fclose(f))
			_exit(13);
		if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) < 0 ||
		    mount("tmpfs", base, "tmpfs", 0, "size=4m") < 0)
			_exit(14);
		sh("mkdir -p %s/mnt/deep %s/dir && printf f > %s/file", home, home, home);
		char at[600];
		snprintf(at, sizeof at, "%s/mnt/deep", home);
		if (mount("tmpfs", at, "tmpfs", 0, "size=1m") < 0)
			_exit(15);
		sh("printf m > %s/mnt/deep/in-mount", home);
		setenv("HOME", home, 1);
		st_sandbox *sb = new_sb(lower, 16 << 20);
		if (!sb) {
			fprintf(stderr, "nested sandbox: %s\n", st_errmsg());
			_exit(15);
		}
		int bad = 0;
		bad |= run_in(sb, "set -e; H=\"$HOME\"; printf d > \"$H/dir/w\";"
				  "! { printf x > \"$H/mnt/w\"; } 2>/dev/null;"
				  "test \"$(cat \"$H/mnt/deep/in-mount\")\" = m;"
				  "! { printf z > \"$H/mnt/deep/w\"; } 2>/dev/null;"
				  "! { printf z > \"$H/file\"; } 2>/dev/null;"
				  "! { printf z > \"$H/top\"; } 2>/dev/null;"
				  "test \"$(cat \"$H/file\")\" = f") != 0;
		st_sandbox_free(sb);
		bad |= exists(home, "dir/w") || exists(home, "mnt/w") || exists(home, "mnt/deep/w");
		bad |= exists(home, "top");
		/* a project containing a mount point is refused precisely */
		char proj[600];
		snprintf(proj, sizeof proj, "%s/mnt", home);
		bad |= new_sb(proj, 1 << 20) != NULL;
		bad |= strstr(st_errmsg(), "contains mount points (") == NULL;
		fflush(NULL);
		_exit(bad ? 1 : 0);
	}
	int ws = -1;
	CHECK(pid > 0 && waitpid(pid, &ws, 0) == pid);
	if (!WIFEXITED(ws) || WEXITSTATUS(ws))
		fprintf(stderr, "home submount child: status %d\n", WEXITSTATUS(ws));
	CHECK(WIFEXITED(ws) && WEXITSTATUS(ws) == 0);
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "__sandbox-init"))
		return st_sandbox_init_main(argc - 1, argv + 1);
	if (argc == 4 && !strcmp(argv[1], "__probe"))
		return probe_main(argv[2], argv[3]);
	snprintf(real_home, sizeof real_home, "%s", getenv("HOME") ? getenv("HOME") : "");
	snprintf(tmproot, sizeof tmproot, "/tmp/sting-test-sandbox-XXXXXX");
	if (!mkdtemp(tmproot)) {
		perror("mkdtemp");
		return 1;
	}
	/* A small HOME keeps sandbox creation independent of this machine's
	 * real home (test_real_home covers that one). */
	char h[300];
	snprintf(h, sizeof h, "%s/h", tmproot);
	mkdir(h, 0700);
	setenv("HOME", h, 1);
	test_diff();
	test_ignored_changes();
	test_ignored_without_git();
	test_isolation();
	test_ram();
	test_pty();
	test_errors();
	test_no_leftovers();
	test_host_writes();
	test_home_submount();
	test_containment();
	test_real_home();
	bench();
	sh("chmod -R u+w %s; rm -rf %s", tmproot, tmproot);
	if (failures) {
		fprintf(stderr, "test_sandbox: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_sandbox: ok");
	return 0;
}
