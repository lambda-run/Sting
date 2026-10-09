/* test_sandbox.c - real-kernel RAM sandboxes: isolation, exact diff, apply,
 * RAM backing and size cap, PTY spawn, errors, no leftover processes. */
#include "sting/base.h"
#include "sting/sandbox.h"
#include "sandbox_internal.h"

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
static char diskroot[400]; /* on disk, outside /tmp */

/* STING_TEST_SANDBOX_ROOT=env runs every test sandbox on an env (the
 * shared template over the test store below); host-only tests skip. */
static bool env_mode;

/* A store-shaped directory with one tree (Go env_test.go testStore): a
 * static busybox with every applet, bash with its libraries, a minimal
 * /etc. */
#define TEST_ENV_ID "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
static struct {
	char base[512], ram[600], disk[600], tree[800];
	int state; /* 0 not built, 1 built, -1 unavailable */
	st_template *t;
	int tstate;
} es;

static void sh(const char *fmt, ...) ST_PRINTF(1, 2);

static bool env_store(void)
{
	if (es.state)
		return es.state > 0;
	es.state = -1;
	if (system("command -v busybox >/dev/null && command -v bash >/dev/null && "
		   "ldd \"$(command -v busybox)\" 2>&1 | grep -q 'not a dynamic executable'") != 0) {
		fprintf(stderr, "test_sandbox: no test env (no static busybox or no bash)\n");
		return false;
	}
	snprintf(es.base, sizeof es.base, "%s/envstore", tmproot);
	snprintf(es.ram, sizeof es.ram, "%s/ram", es.base);
	snprintf(es.disk, sizeof es.disk, "%s/disk", es.base);
	snprintf(es.tree, sizeof es.tree, "%s/trees/" TEST_ENV_ID, es.ram);
	sh("set -e; T='%s'; mkdir -p '%s' '%s/tmp' \"$T/etc\" \"$T/bin\"; B=$(command -v busybox);"
	   "cp \"$B\" \"$T/bin/busybox\"; chmod 755 \"$T/bin/busybox\";"
	   "for p in $(\"$B\" --list-full); do [ \"$p\" = bin/busybox ] && continue;"
	   " mkdir -p \"$T/$(dirname \"$p\")\"; ln -s /bin/busybox \"$T/$p\" 2>/dev/null || true; done;"
	   "S=$(command -v bash); rm -f \"$T/bin/bash\"; cp \"$S\" \"$T/bin/bash\"; chmod 755 \"$T/bin/bash\";"
	   "for f in $(ldd \"$S\" | grep -o '/[^ ]*'); do mkdir -p \"$T$(dirname \"$f\")\";"
	   " cp \"$f\" \"$T$f\"; chmod 755 \"$T$f\"; done;"
	   "printf 'root:x:0:0:root:/root:/bin/sh\\nnobody:x:65534:65534:nobody:/:/sbin/nologin\\n' > \"$T/etc/passwd\";"
	   "printf 'root:x:0:\\nnogroup:x:65534:\\n' > \"$T/etc/group\";"
	   "printf 'from the env tree\\n' > \"$T/etc/env-marker\"; chmod 644 \"$T\"/etc/*;"
	   "mkdir -p \"$T/root\" \"$T/tmp\" \"$T/var/tmp\" \"$T/home\"; chmod 700 \"$T/root\";"
	   "chmod 1777 \"$T/tmp\" \"$T/var/tmp\"; chmod 755 \"$T/home\"",
	   es.tree, es.disk, es.ram);
	es.state = 1;
	return true;
}

/* A template configuration over the test store; root_dir must hold
 * PATH_MAX bytes. */
static st_template_conf env_conf(char *root_dir, const char *tag)
{
	snprintf(root_dir, PATH_MAX, "%s/tmp/%d-%s-template", es.ram, (int)getpid(), tag);
	return (st_template_conf){.env = true, .ram_tier = es.ram, .disk_tier = es.disk, .root_dir = root_dir};
}

/* The shared env template of env mode. */
static st_template *env_template(void)
{
	static char root[PATH_MAX];
	if (!es.tstate) {
		es.tstate = -1;
		if (env_store()) {
			st_template_conf c = env_conf(root, "shared");
			es.t = st_template_start(&c);
			if (es.t)
				es.tstate = 1;
			else
				fprintf(stderr, "env template: %s\n", st_errmsg());
		}
	}
	return es.t;
}

static st_sandbox *new_sb(const char *lower, int64_t size)
{
	st_sandbox_opts o = {.size_bytes = size};
	if (!env_mode)
		return st_sandbox_new(lower, &o);
	st_template *t = env_template();
	if (!t)
		return NULL;
	o.tree = es.tree;
	o.env_id = TEST_ENV_ID;
	return st_template_new(t, lower, &o);
}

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
	while (st_wait_child(pid, &ws, 0) < 0 && errno == EINTR) {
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
	/* processes are the init's children (spec/env.md 8.2) */
	CHECK(run_in(a, "test \"$PPID\" = 1 && test \"$(cat /proc/1/comm)\" = sting-sandbox") == 0);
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
	/* inside: host mode: the sandbox tmpfs on /tmp; env mode: the root
	 * overlay (its tmpfs is below the root); the project overlay at the
	 * project path */
	char needle[700];
	snprintf(needle, sizeof needle, " %s rw", lower);
	if (env_mode) {
		char *r = mi ? strstr(mi, " / / rw") : NULL;
		CHECK(r && strstr(r, " - overlay ") && strstr(r, "lowerdir=/.sting/id/" TEST_ENV_ID ":/.sting/ram/trees/"));
	} else {
		char *t = mi ? strstr(mi, " /tmp rw,nosuid,nodev") : NULL;
		CHECK(t && strstr(t, " - tmpfs ") && strstr(t, "size=1024k"));
	}
	char *o = mi ? strstr(mi, needle) : NULL;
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
	/* tty_nr (field 7 of /proc/<pid>/stat) is non-zero with a controlling
	 * terminal; portable to busybox (env mode's test tree) */
	char *argv[] = {"sh", "-c", "test -t 0 && [ $(sed 's/.*) //' /proc/$$/stat | cut -d' ' -f5) != 0 ] && "
				    "echo tty:pts/; cat a",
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
	st_wait_child(pid, &ws, 0);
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
	CHECK(!strcmp(st_errmsg(), "sandbox: lstat /nonexistent: no such file or directory"));
	CHECK(new_sb("/", 0) == NULL);
	CHECK(!strcmp(st_errmsg(), "sandbox: cannot overlay the root directory"));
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
	CHECK(!strcmp(st_errmsg(), "sandbox: proc: no-such-program-sting: not found in PATH"));
	char *ok[] = {"true", NULL};
	CHECK(st_sandbox_spawn(sb, ok, environ, "/nonexistent-dir", fds, 3, false, false) == -1);
	CHECK(!strcmp(st_errmsg(), "sandbox: true: no such file or directory"));
	char *noexec[] = {"/etc/passwd", NULL};
	CHECK(st_sandbox_spawn(sb, noexec, environ, NULL, fds, 3, false, false) == -1);
	CHECK(!strcmp(st_errmsg(), "sandbox: /etc/passwd: permission denied"));
	st_sandbox_free(sb);
}

static ino_t ns_of(pid_t pid, const char *kind)
{
	char p[64];
	struct stat st;
	snprintf(p, sizeof p, "/proc/%d/ns/%s", (int)pid, kind);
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
		if (!*end && pid > 0 && ns_of((pid_t)pid, "pid") == ns && !zombie(pid))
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
	ino_t ns = ns_of(init, "pid");
	CHECK(ns != 0 && ns != ns_of(getpid(), "pid"));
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
	CHECK(st_wait_child(pid, &ws, 0) == pid && WIFSIGNALED(ws) && WTERMSIG(ws) == SIGKILL);
	/* init (the template's child) finishes exiting once its namespace is
	 * empty and is reaped by the template */
	for (int i = 0; i < 400 && (count_in_ns(ns) || kill(init, 0) == 0); i++)
		usleep(5000);
	CHECK(count_in_ns(ns) == 0);
	CHECK(kill(init, 0) < 0 && errno == ESRCH);
	printf("test_sandbox: destroy with %s processes, until init is gone: %.2f ms\n", ">=4",
	       (st_mono_ns() - t0) / 1e6);
}

/* ---- latencies (reported, not asserted): a cold sandbox from a running
 * template (Go's BenchmarkTemplateNew: 23 ms median on the reference
 * host), the first exec in it, destroy; and st_sandbox_new, which starts
 * a template of its own ---- */
static int cmp_i64(const void *a, const void *b)
{
	int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
	return x < y ? -1 : x > y;
}

static void bench_template(st_template *t, const char *what, const char *lower)
{
	enum { N = 30 };
	int64_t create[N], spawn[N], destroy[N];
	for (int i = 0; i < N; i++) {
		st_sandbox_opts o = {.size_bytes = 1 << 20};
		if (st_template_env(t))
			o.tree = es.tree, o.env_id = TEST_ENV_ID;
		int64_t t0 = st_mono_ns();
		st_sandbox *sb = st_template_new(t, lower, &o);
		int64_t t1 = st_mono_ns();
		CHECK(sb != NULL);
		if (!sb) {
			fprintf(stderr, "bench: %s\n", st_errmsg());
			return;
		}
		char *argv[] = {"/bin/true", NULL};
		int fds[3] = {-1, -1, -1};
		pid_t pid = st_sandbox_spawn(sb, argv, environ, NULL, fds, 3, false, false);
		int64_t t2 = st_mono_ns();
		CHECK(pid > 0);
		st_wait_child(pid, NULL, 0);
		int64_t t3 = st_mono_ns();
		st_sandbox_free(sb);
		create[i] = t1 - t0;
		spawn[i] = t2 - t1;
		destroy[i] = st_mono_ns() - t3;
	}
	qsort(create, N, sizeof *create, cmp_i64);
	qsort(spawn, N, sizeof *spawn, cmp_i64);
	qsort(destroy, N, sizeof *destroy, cmp_i64);
	printf("test_sandbox: %s, median over %d: cold sandbox from the template %.2f ms (Go: 23 ms), "
	       "first exec %.2f ms, destroy %.2f ms\n",
	       what, N, create[N / 2] / 1e6, spawn[N / 2] / 1e6, destroy[N / 2] / 1e6);
}

static void bench(void)
{
	char lower[512];
	snprintf(lower, sizeof lower, "%s/bench", tmproot);
	make_lower(lower);
	st_template_conf hc = {0};
	st_template *t = st_template_start(&hc);
	CHECK(t != NULL);
	if (t)
		bench_template(t, "host mode", lower);
	st_template_close(t);
	if (env_store()) {
		char root[PATH_MAX];
		st_template_conf ec = env_conf(root, "bench");
		t = st_template_start(&ec);
		CHECK(t != NULL);
		if (t)
			bench_template(t, "env mode", lower);
		st_template_close(t);
	}
	enum { N = 10 };
	int64_t create = 0;
	for (int i = 0; i < N; i++) {
		st_sandbox_opts o = {.size_bytes = 1 << 20};
		int64_t t0 = st_mono_ns();
		st_sandbox *sb = st_sandbox_new(lower, &o);
		create += st_mono_ns() - t0;
		CHECK(sb != NULL);
		st_sandbox_free(sb);
	}
	printf("test_sandbox: st_sandbox_new (own template, host mode), mean over %d: %.2f ms\n", N,
	       create / 1e6 / N);
}

/* ---- nothing written in a sandbox reaches the host disk (spec section 9) ---- */
static char real_home[1024];
static char real_runtime[1024]; /* $XDG_RUNTIME_DIR ("" = unset), for the scope request */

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
	while (st_wait_child(pid, &ws, 0) < 0 && errno == EINTR) {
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
	/* On disk, outside /tmp (which every host-mode sandbox replaces). */
	snprintf(run, sizeof run, "%s/run", diskroot);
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
		char cmd[2400];
		snprintf(cmd, sizeof cmd,
			 "test ! -e /proc/%s && test \"$(cat /proc/1/comm)\" = sting-sandbox",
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
	/* a runtime dir inside $HOME stays hidden: the template's cover is a
	 * mount below $HOME, which the $HOME overlays leave in place */
	char hrun[700], dhome[600], saved[600];
	snprintf(dhome, sizeof dhome, "%s/home", diskroot);
	snprintf(hrun, sizeof hrun, "%s/rt", dhome);
	snprintf(saved, sizeof saved, "%s", getenv("HOME"));
	sh("rm -rf %s && mkdir -p -m 700 %s && printf s > %s/secret", dhome, hrun, hrun);
	setenv("XDG_RUNTIME_DIR", hrun, 1);
	setenv("HOME", dhome, 1);
	sb = new_sb(lower, 16 << 20);
	CHECK(sb != NULL);
	if (sb) {
		char cmd[2400];
		snprintf(cmd, sizeof cmd, "test -d '%s' && test -z \"$(ls -A '%s')\"", hrun, hrun);
		CHECK(run_in(sb, cmd) == 0);
		st_sandbox_free(sb);
	}
	CHECK(!exists(dhome, "w"));
	setenv("HOME", saved, 1);
	sh("rm -rf %s", dhome);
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
	if (real_runtime[0])
		setenv("XDG_RUNTIME_DIR", real_runtime, 1);
	else
		unsetenv("XDG_RUNTIME_DIR");
}

/* ---- $HOME with a mount inside: zero/one/many per-entry overlays, with
 * the mount and files beside it read-only. A helper user+mount namespace
 * builds HOME on a top-level tmpfs (not under /tmp, which sandboxes replace)
 * and mounts another tmpfs inside it, matching locked real submounts. ---- */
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
		bad |= run_in(sb, "set -e; set -- /proc/1/task/*; test \"$#\" -eq 1;"
				  "H=\"$HOME\"; printf d > \"$H/dir/w\";"
				  "! { printf x > \"$H/mnt/w\"; } 2>/dev/null;"
				  "test \"$(cat \"$H/mnt/deep/in-mount\")\" = m;"
				  "! { printf z > \"$H/mnt/deep/w\"; } 2>/dev/null;"
				  "! { printf z > \"$H/file\"; } 2>/dev/null;"
				  "! { printf z > \"$H/top\"; } 2>/dev/null;"
				  "test \"$(cat \"$H/file\")\" = f") != 0;
		st_sandbox_free(sb);
		bad |= exists(home, "dir/w") || exists(home, "mnt/w") || exists(home, "mnt/deep/w");
		bad |= exists(home, "top");
		/* More than four disjoint entries exercise every worker's repeated
		 * stripe, including a directory beside a deeper submount. */
		for (int i = 0; i < 9; i++) {
			char dir[640];
			snprintf(dir, sizeof dir, "%s/dir%d", home, i);
			mode_t mode = i % 2 ? 0750 : 0700;
			if (i >= 2 && i <= 4)
				mode = (mode_t)(i == 2 ? 04770 : i == 3 ? 02770 : 01770);
			if (mkdir(dir, mode) < 0 || chmod(dir, mode) < 0)
				_exit(16);
		}
		sh("mkdir -p %s/mnt/side && printf s > %s/mnt/side/seed", home, home);
		mode_t old_mask = umask(0077);
		sb = new_sb(lower, 16 << 20);
		umask(old_mask);
		if (!sb) {
			fprintf(stderr, "parallel HOME sandbox: %s\n", st_errmsg());
			_exit(16);
		}
		bad |= run_in(sb, "set -e; set -- /proc/1/task/*; test \"$#\" -eq 1; H=\"$HOME\";"
				  "for d in dir dir0 dir1 dir2 dir3 dir4 dir5 dir6 dir7 dir8 mnt/side;"
				  "do printf d > \"$H/$d/w\"; test \"$(cat \"$H/$d/w\")\" = d; done;"
				  "test \"$(umask)\" = 0077;"
				  "test \"$(stat -c %a \"$H/dir0/w\")\" = 600;"
				  "test \"$(stat -c %a \"$H/dir0\")\" = 700;"
				  "test \"$(stat -c %a \"$H/dir1\")\" = 750;"
				  "test \"$(stat -c %a \"$H/dir2\")\" = 4770;"
				  "test \"$(stat -c %a \"$H/dir3\")\" = 2770;"
				  "test \"$(stat -c %a \"$H/dir4\")\" = 1770;"
				  "test \"$(cat \"$H/mnt/side/seed\")\" = s;"
				  "test \"$(cat \"$H/mnt/deep/in-mount\")\" = m;"
				  "! { printf z > \"$H/mnt/deep/w\"; } 2>/dev/null;"
				  "! { printf z > \"$H/top\"; } 2>/dev/null") != 0;
		st_sandbox_free(sb);
		for (int i = 0; i < 9; i++) {
			char rel[64];
			snprintf(rel, sizeof rel, "dir%d/w", i);
			bad |= exists(home, rel);
		}
		bad |= exists(home, "dir/w") || exists(home, "mnt/side/w");
		bad |= exists(home, "mnt/deep/w") || exists(home, "top");

		/* A project below a parallel HOME overlay is mounted only after
		 * every worker finishes, and only its own writes enter Diff. */
		char nested[640];
		snprintf(nested, sizeof nested, "%s/dir0/project", home);
		make_lower(nested);
		sb = new_sb(nested, 16 << 20);
		if (!sb) {
			fprintf(stderr, "nested parallel HOME sandbox: %s\n", st_errmsg());
			_exit(16);
		}
		bad |= run_in(sb, "set -e; set -- /proc/1/task/*; test \"$#\" -eq 1;"
				  "test \"$(cat a)\" = A; printf p > parallel-project;"
				  "printf d > \"$HOME/dir8/w\"") != 0;
		st_change *changes = NULL;
		size_t nchanges = 0;
		int diff_rc = st_sandbox_diff(sb, &changes, &nchanges);
		bad |= diff_rc < 0 || nchanges != 1;
		if (diff_rc == 0) {
			if (nchanges == 1)
				bad |= strcmp(changes[0].path.p, "parallel-project") != 0;
			st_changes_free(changes, nchanges);
		}
		st_sandbox_free(sb);
		bad |= exists(nested, "parallel-project") || exists(home, "dir8/w");

		/* With no eligible directories, HOME stays read-only without
		 * spawning any namespace worker. The original submount survives. */
		sh("rm -rf %s/dir %s/dir? %s/mnt/side", home, home, home);
		sb = new_sb(lower, 16 << 20);
		if (!sb) {
			fprintf(stderr, "empty HOME plan sandbox: %s\n", st_errmsg());
			_exit(16);
		}
		bad |= run_in(sb, "set -e; set -- /proc/1/task/*; test \"$#\" -eq 1;"
				  "test \"$(cat \"$HOME/mnt/deep/in-mount\")\" = m;"
				  "! { printf z > \"$HOME/mnt/deep/w\"; } 2>/dev/null;"
				  "! { printf z > \"$HOME/top\"; } 2>/dev/null;"
				  "printf p > zero-plan-project") != 0;
		st_sandbox_free(sb);
		bad |= exists(home, "mnt/deep/w") || exists(home, "top");
		bad |= exists(lower, "zero-plan-project");
		/* a project containing a mount point is refused precisely */
		char proj[600];
		snprintf(proj, sizeof proj, "%s/mnt", home);
		bad |= new_sb(proj, 1 << 20) != NULL;
		fflush(NULL);
		_exit(bad ? 1 : 0);
	}
	int ws = -1;
	CHECK(pid > 0 && waitpid(pid, &ws, 0) == pid);
	if (!WIFEXITED(ws) || WEXITSTATUS(ws))
		fprintf(stderr, "home submount child: status %d\n", WEXITSTATUS(ws));
	CHECK(WIFEXITED(ws) && WEXITSTATUS(ws) == 0);
}

/* ================================================= env mode (spec/env.md 8) */

/* Runs script with sh in an env sandbox with its 8.2 environment (TERM
 * dumb), cwd the project; output (stdout and stderr) in out. */
static int run_env(st_sandbox *sb, const char *text, st_buf *out)
{
	int p[2];
	if (pipe2(p, O_CLOEXEC) < 0)
		return -1;
	char **env = st_sandbox_environ(sb, "dumb");
	char *argv[] = {"sh", "-c", (char *)text, NULL};
	int fds[3] = {-1, p[1], p[1]};
	pid_t pid = st_sandbox_spawn(sb, argv, env, st_sandbox_lower(sb), fds, 3, false, false);
	for (size_t i = 0; env && env[i]; i++)
		free(env[i]);
	free(env);
	close(p[1]);
	st_buf_reset(out);
	char b[4096];
	ssize_t n;
	while ((n = read(p[0], b, sizeof b)) > 0 || (n < 0 && errno == EINTR))
		if (n > 0)
			st_buf_put(out, b, (size_t)n);
	close(p[0]);
	if (!out->p)
		st_buf_put(out, "", 0);
	if (pid < 0) {
		fprintf(stderr, "spawn: %s\n", st_errmsg());
		return -1;
	}
	int ws;
	while (st_wait_child(pid, &ws, 0) < 0 && errno == EINTR) {
	}
	return WIFEXITED(ws) ? WEXITSTATUS(ws) : 128 + WTERMSIG(ws);
}

static void check_has(const st_buf *out, const char *want)
{
	if (!strstr(out->p, want)) {
		fprintf(stderr, "missing %s", want);
		if (want[strlen(want) - 1] != '\n')
			fputc('\n', stderr);
		failures++;
	}
}

/* The host's name for an id in a passwd/group file, else $USER, else
 * "user" (spec/env.md 8.3). */
static void host_name(const char *file, unsigned id, char out[256])
{
	char want[16], line[1024];
	snprintf(want, sizeof want, "%u", id);
	const char *u = getenv("USER");
	snprintf(out, 256, "%s", u && u[0] ? u : "user");
	FILE *f = fopen(file, "re");
	while (f && fgets(line, sizeof line, f)) {
		char *s = line, *fld[3] = {0};
		for (int i = 0; i < 3 && s; i++) {
			fld[i] = s;
			s = strchr(s, ':');
			if (s)
				*s++ = '\0';
		}
		if (fld[2] && fld[0][0] && !strcmp(fld[2], want)) {
			snprintf(out, 256, "%s", fld[0]);
			break;
		}
	}
	if (f)
		fclose(f);
}

/* The inside view of an env sandbox (spec/env.md 8.2): the root from the
 * env, the project at its real path, a private /proc and /dev, the
 * scratch directories, $HOME, the host paths read-only, nothing else of
 * the host, only the 8.2 variables; then /diff and /apply on this layout
 * (Go TestEnvInsideView). */
static void test_env_inside_view(void)
{
	char data[600], home[600], lower[600], root[PATH_MAX], saved[600];
	snprintf(data, sizeof data, "%s/hostdata", tmproot);
	snprintf(home, sizeof home, "%s/ehome", tmproot);
	snprintf(lower, sizeof lower, "%s/eview", tmproot);
	sh("rm -rf %s %s %s && mkdir -p %s %s %s && printf 'host data\\n' > %s/data.txt && "
	   "printf '[user]\\n\\tname = t\\n' > %s/.gitconfig && chmod 640 %s/.gitconfig && "
	   "printf 'project\\n' > %s/proj.txt",
	   data, home, lower, data, home, lower, data, home, home, lower);
	snprintf(saved, sizeof saved, "%s", getenv("HOME"));
	setenv("HOME", home, 1);
	st_template_conf c = env_conf(root, "view");
	const char *hp[] = {data}, *hf[] = {".gitconfig", ".missing"};
	c.host_paths = hp;
	c.n_host_paths = 1;
	c.home_files = hf;
	c.n_home_files = 2;
	st_template *t = st_template_start(&c);
	setenv("HOME", saved, 1);
	CHECK(t != NULL);
	if (!t) {
		fprintf(stderr, "template: %s\n", st_errmsg());
		return;
	}
	CHECK(st_template_env(t) && !strcmp(st_template_home(t), "/root") && !strcmp(st_template_user(t), "root"));
	st_sandbox_opts o = {.size_bytes = 8 << 20, .tree = es.tree, .env_id = TEST_ENV_ID};
	st_sandbox *sb = st_template_new(t, lower, &o);
	CHECK(sb != NULL);
	if (!sb) {
		fprintf(stderr, "sandbox: %s\n", st_errmsg());
		st_template_close(t);
		return;
	}
	CHECK(st_sandbox_is_env(sb) && !strcmp(st_sandbox_env_id(sb), TEST_ENV_ID));
	CHECK(!strcmp(st_sandbox_tree(sb), es.tree) && st_sandbox_size(sb) == 8 << 20);
	CHECK(st_sandbox_root_upper(sb) >= 0);
	const char *rtd = getenv("XDG_RUNTIME_DIR");
	char rt[300];
	if (rtd && rtd[0])
		snprintf(rt, sizeof rt, "%s", rtd);
	else
		snprintf(rt, sizeof rt, "/run/user/%u", (unsigned)getuid());
	char *hosts = slurp("/etc/hosts");
	st_buf prog = {0}, out = {0};
	st_buf_printf(&prog,
		      "cat /etc/env-marker\n"
		      "echo pwd=$(pwd)\n"
		      "cat proj.txt\n"
		      "echo id=$(id -u):$(id -g)\n"
		      "echo pid1=$(cat /proc/1/comm) ppid=$PPID\n"
		      "test -e /proc/%d && echo HOST-PROC-VISIBLE\n"
		      "test -c /dev/null && echo > /dev/null && echo devnull\n"
		      "for n in zero full random urandom tty; do test -c /dev/$n || echo MISSING $n; done\n"
		      "echo ptmx=$(readlink /dev/ptmx) fd=$(readlink /dev/fd) stdin=$(readlink /dev/stdin)\n"
		      "grep -q ' /dev/pts devpts ' /proc/mounts && echo devpts\n"
		      "for d in /tmp /var/tmp /dev/shm; do echo $d=$(stat -c %%a $d); echo x > $d/f && echo wrote $d; done\n"
		      "echo home=$HOME:$(stat -c %%a $HOME):$USER:$LOGNAME:$SHELL:$LANG:$TERM\n"
		      "echo x > $HOME/f && echo wrote-home\n"
		      "cat $HOME/.gitconfig; echo gitconfig=$(stat -c %%a $HOME/.gitconfig)\n"
		      "test -e $HOME/.missing && echo MISSING-COPIED\n"
		      "cat %s/data.txt\n"
		      "echo x > %s/w 2>/dev/null && echo HOSTPATH-WRITABLE\n"
		      "test -e %s && echo HOST-HOME-VISIBLE\n"
		      "test -e %s && echo RUNTIME-VISIBLE\n"
		      "test -e /.sting && echo STING-VISIBLE\n"
		      "test -e /sys/fs/cgroup/cgroup.procs && echo SYS-VISIBLE\n"
		      "echo env=$(env | cut -d= -f1 | sort | tr '\\n' ' ')\n"
		      "grep -E '^Cap(Inh|Prm|Eff|Amb|Bnd):' /proc/self/status | tr '\\t\\n' '  '; echo\n"
		      "grep NoNewPrivs /proc/self/status | tr '\\t' ' '\n"
		      "cmp -s /etc/hosts /dev/stdin <<'EOF' && echo hosts-copied\n%sEOF\n"
		      "echo new > new.txt\n",
		      (int)getpid(), data, data, home, rt, hosts ? hosts : "");
	int before = failures;
	int status = run_env(sb, prog.p, &out);
	CHECK(status == 0);
	char want[1200];
	static const char *const fixed[] = {
		"from the env tree\n", "project\n", "id=0:0\n", "pid1=sting-sandbox ppid=1\n", "devnull\n",
		"ptmx=pts/ptmx fd=/proc/self/fd stdin=/proc/self/fd/0\n", "devpts\n",
		"/tmp=1777\nwrote /tmp\n", "/var/tmp=1777\nwrote /var/tmp\n", "/dev/shm=1777\nwrote /dev/shm\n",
		"home=/root:700:root:root:/bin/bash:C.UTF-8:dumb\n", "wrote-home\n", "name = t\n",
		"gitconfig=640\n", "host data\n", "env=HOME LANG LOGNAME PATH PWD SHELL SHLVL TERM USER\n",
		("CapInh: 0000000000000000 CapPrm: 0000000000000000 CapEff: 0000000000000000 CapBnd: "
		 "0000000000000000 CapAmb: 0000000000000000"),
		"NoNewPrivs: 1\n"};
	for (size_t i = 0; i < ST_ARRAY_LEN(fixed); i++)
		check_has(&out, fixed[i]);
	snprintf(want, sizeof want, "pwd=%s\n", lower);
	check_has(&out, want);
	if (hosts && hosts[0])
		check_has(&out, "hosts-copied");
	static const char *const bad[] = {"MISSING", "HOST-PROC-VISIBLE", "HOSTPATH-WRITABLE", "HOST-HOME-VISIBLE",
					  "RUNTIME-VISIBLE", "STING-VISIBLE", "SYS-VISIBLE"};
	for (size_t i = 0; i < ST_ARRAY_LEN(bad); i++) {
		if (strstr(out.p, bad[i])) {
			fprintf(stderr, "unexpected %s\n", bad[i]);
			failures++;
		}
	}
	if (failures != before)
		fprintf(stderr, "inside:\n%s", out.p);
	/* the root's writes are in its upper layer, not in the tree */
	struct stat st;
	CHECK(fstatat(st_sandbox_root_upper(sb), "root/f", &st, AT_SYMLINK_NOFOLLOW) == 0);
	CHECK(!exists(es.tree, "root/f"));
	/* /diff and /apply on the new layout: only the project's change */
	st_change *ch;
	size_t n;
	CHECK(st_sandbox_diff(sb, &ch, &n) == 0 && n == 1 && !strcmp(ch[0].path.p, "new.txt") &&
	      !strcmp(ch[0].op.p, "add"));
	st_changes_free(ch, n);
	CHECK(!exists(lower, "new.txt") && !exists(data, "w"));
	CHECK(st_sandbox_apply(sb, NULL, 0, NULL) == 1 && file_is(lower, "new.txt", "new\n"));
	/* the sandbox's view through /proc/<init>/root, as the agent's tools use it */
	char via[900];
	snprintf(via, sizeof via, "/proc/%d/root%s", (int)st_sandbox_init_pid(sb), lower);
	CHECK(file_is(via, "proj.txt", "project\n"));
	snprintf(via, sizeof via, "/proc/%d/root/etc", (int)st_sandbox_init_pid(sb));
	CHECK(file_is(via, "env-marker", "from the env tree\n"));
	free(hosts);
	st_buf_free(&prog);
	st_buf_free(&out);
	st_sandbox_free(sb);
	st_template_close(t);
}

/* env.user = "self": the caller is itself inside, with a passwd entry and
 * $HOME at the caller's path (Go TestEnvUserSelf). */
static void test_env_user_self(void)
{
	char home[600], lower[600], root[PATH_MAX], saved[600];
	snprintf(home, sizeof home, "%s/shome", tmproot);
	snprintf(lower, sizeof lower, "%s/sproj", tmproot);
	sh("rm -rf %s %s && mkdir -p %s %s", home, lower, home, lower);
	snprintf(saved, sizeof saved, "%s", getenv("HOME"));
	setenv("HOME", home, 1);
	st_template_conf c = env_conf(root, "self");
	c.self = true;
	st_template *t = st_template_start(&c);
	setenv("HOME", saved, 1);
	CHECK(t != NULL);
	if (!t)
		return;
	st_sandbox_opts o = {.size_bytes = 4 << 20, .tree = es.tree, .env_id = TEST_ENV_ID};
	st_sandbox *sb = st_template_new(t, lower, &o);
	CHECK(sb != NULL);
	if (sb) {
		st_buf out = {0};
		int status = run_env(sb,
				     "echo id=$(id -u):$(id -g) home=$HOME:$(stat -c %a $HOME) user=$USER; "
				     "grep -c . /etc/passwd; tail -n 1 /etc/passwd; tail -n 1 /etc/group; "
				     "echo x > $HOME/f && echo ok",
				     &out);
		char name[256], group[256], want[4096];
		host_name("/etc/passwd", (unsigned)getuid(), name);
		host_name("/etc/group", (unsigned)getgid(), group);
		unsigned uid = (unsigned)getuid(), gid = (unsigned)getgid();
		snprintf(want, sizeof want, "id=%u:%u home=%s:700 user=%s\n3\n%s:x:%u:%u:%s:%s:/bin/bash\n%s:x:%u:\nok\n",
			 uid, gid, home, name, name, uid, gid, name, home, group, gid);
		if (status != 0 || strcmp(out.p, want) != 0)
			fprintf(stderr, "user self: got %s want %s", out.p, want);
		CHECK(status == 0 && !strcmp(out.p, want));
		size_t n;
		char **ids = st_template_identity_paths(t, &n);
		CHECK(n == 4 && !strcmp(ids[2], "etc/passwd") && !strcmp(ids[3], "etc/group"));
		for (size_t i = 0; i < n; i++)
			free(ids[i]);
		free(ids);
		st_buf_free(&out);
		st_sandbox_free(sb);
	}
	st_template_close(t);
}

/* A no-network env sandbox has its own network namespace with only lo
 * (Go TestEnvNoNet). */
static void test_env_no_net(void)
{
	char lower[600];
	snprintf(lower, sizeof lower, "%s/enonet", tmproot);
	sh("rm -rf %s && mkdir -p %s", lower, lower);
	for (int no_net = 0; no_net < 2; no_net++) {
		st_sandbox_opts o = {.size_bytes = 1 << 20, .no_net = no_net, .tree = es.tree, .env_id = TEST_ENV_ID};
		st_sandbox *sb = st_template_new(env_template(), lower, &o);
		CHECK(sb != NULL);
		if (!sb)
			continue;
		st_buf out = {0};
		run_env(sb, "tail -n +3 /proc/net/dev | cut -d: -f1 | tr -d ' ' | tr '\\n' ' '", &out);
		ino_t self = ns_of(getpid(), "net"), inside = ns_of(st_sandbox_init_pid(sb), "net");
		if (no_net)
			CHECK(!strcmp(out.p, "lo ") && inside != self);
		else
			CHECK(inside == self);
		st_buf_free(&out);
		st_sandbox_free(sb);
	}
}

/* Errors of spec/env.md 8.1 and 8.2 (Go TestEnvErrors). */
static void test_env_errors(void)
{
	st_template *t = env_template();
	st_sandbox_opts o = {.tree = es.tree, .env_id = TEST_ENV_ID};
	CHECK(st_template_new(t, "/proc/self", &o) == NULL && strstr(st_errmsg(), "reserved inside the sandbox"));
	st_sandbox_opts none = {.size_bytes = 1 << 20};
	CHECK(st_template_new(t, tmproot, &none) == NULL && !strcmp(st_errmsg(), "sandbox: no environment tree"));
	st_sandbox_opts away = {.size_bytes = 1 << 20, .tree = tmproot, .env_id = TEST_ENV_ID};
	char want[600];
	snprintf(want, sizeof want, "sandbox: tree %s is not in a store tier", tmproot);
	CHECK(st_template_new(t, tmproot, &away) == NULL && !strcmp(st_errmsg(), want));
	char root[PATH_MAX];
	st_template_conf c = env_conf(root, "err");
	const char *missing[] = {"/nonexistent-sting"}, *reserved[] = {"/dev/null"};
	c.host_paths = missing;
	c.n_host_paths = 1;
	CHECK(st_template_start(&c) == NULL &&
	      !strcmp(st_errmsg(), "sandbox: env.host_paths: /nonexistent-sting: no such file or directory"));
	c.host_paths = reserved;
	CHECK(st_template_start(&c) == NULL && !strcmp(st_errmsg(), "sandbox: /dev/null: reserved inside the sandbox"));
	c.n_host_paths = 0;
	c.self = true;
	char saved[600];
	snprintf(saved, sizeof saved, "%s", getenv("HOME"));
	unsetenv("HOME");
	CHECK(st_template_start(&c) == NULL && !strcmp(st_errmsg(), "sandbox: $HOME is not set"));
	setenv("HOME", saved, 1);
	/* the kernel probe's message (spec/env.md 8.1 step 4) */
	st_buf m = {0};
	sb_probe_message(&m, "6.1.0");
	CHECK(!strcmp(m.p, "Linux 6.6 or later is needed: tmpfs on Linux 6.1.0 cannot store the user.* "
			   "extended attributes overlayfs keeps in a RAM upper layer"));
	st_buf_free(&m);
}

/* The template and every sandbox cloned from it are gone after close
 * (Go TestEnvTemplateClose). */
static void test_env_template_close(void)
{
	char root[PATH_MAX], lower[600];
	snprintf(lower, sizeof lower, "%s/eclose", tmproot);
	sh("rm -rf %s && mkdir -p %s", lower, lower);
	st_template_conf c = env_conf(root, "close");
	st_template *t = st_template_start(&c);
	CHECK(t != NULL);
	if (!t)
		return;
	st_sandbox_opts o = {.size_bytes = 1 << 20, .tree = es.tree, .env_id = TEST_ENV_ID};
	st_sandbox *sb = st_template_new(t, lower, &o);
	CHECK(sb != NULL);
	if (!sb) {
		st_template_close(t);
		return;
	}
	pid_t pid = st_sandbox_init_pid(sb), tpid = st_template_pid(t);
	CHECK(st_template_live(t) == 1);
	st_template_close(t);
	/* the sandbox object stays usable for what needs no process */
	st_change *ch;
	size_t n;
	CHECK(st_sandbox_diff(sb, &ch, &n) == 0 && n == 0);
	st_changes_free(ch, n);
	char *argv[] = {"true", NULL};
	int fds[3] = {-1, -1, -1};
	CHECK(st_sandbox_spawn(sb, argv, NULL, NULL, fds, 3, false, false) < 0 &&
	      !strcmp(st_errmsg(), "sandbox: closed"));
	st_sandbox_free(sb);
	for (int i = 0; i < 400 && kill(pid, 0) == 0; i++)
		usleep(5000);
	CHECK(kill(pid, 0) < 0 && kill(tpid, 0) < 0);
	struct stat st;
	CHECK(stat(root, &st) < 0 && errno == ENOENT);
}

/* With the RAM budget the template runs in a systemd scope and each
 * sandbox, its init and every process started in it, in its own leaf
 * with memory.max = its size (spec/env.md 8.5). */
static void test_cgroups(void)
{
	char lower[600];
	snprintf(lower, sizeof lower, "%s/cg", tmproot);
	sh("rm -rf %s && mkdir -p %s", lower, lower);
	st_template_conf c = {.budget = 256 << 20};
	st_template *t = st_template_start(&c);
	CHECK(t != NULL);
	if (!t)
		return;
	if (st_template_cgroup_reason(t)[0]) {
		printf("test_sandbox: cgroups skipped (%s)\n", st_template_cgroup_reason(t));
		st_template_close(t);
		return;
	}
	CHECK(st_template_cgroup(t) != NULL);
	st_sandbox_opts o = {.size_bytes = 512 << 20}; /* capped at the budget */
	st_sandbox *sb = st_template_new(t, lower, &o);
	CHECK(sb != NULL);
	if (sb) {
		CHECK(st_sandbox_size(sb) == 256 << 20);
		char cmd[1400], path[64];
		snprintf(path, sizeof path, "/proc/%d/cgroup", (int)st_sandbox_init_pid(sb));
		char *cg = slurp(path);
		CHECK(cg && strstr(cg, "/a1\n"));
		/* a started process is in the same leaf; the leaf's limit */
		snprintf(cmd, sizeof cmd,
			 "grep -q '/a1$' /proc/self/cgroup && "
			 "test \"$(cat /sys/fs/cgroup$(cut -d: -f3 /proc/self/cgroup)/memory.max)\" = %d",
			 256 << 20);
		CHECK(run_in(sb, cmd) == 0);
		bool killed = true;
		CHECK(st_sandbox_oom_killed(sb, &killed) == 0 && !killed);
		if (cg)
			printf("test_sandbox: cgroups: init and processes in %s", strrchr(cg, ':') + 1);
		free(cg);
		st_sandbox_free(sb);
	}
	st_template_close(t);
}

static void env_tests(void)
{
	if (!env_store())
		return;
	test_env_inside_view();
	test_env_user_self();
	test_env_no_net();
	test_env_errors();
	test_env_template_close();
}

int main(int argc, char **argv)
{
	if (argc == 4 && !strcmp(argv[1], "__probe"))
		return probe_main(argv[2], argv[3]);
	const char *mode = getenv("STING_TEST_SANDBOX_ROOT");
	env_mode = mode && !strcmp(mode, "env");
	snprintf(real_home, sizeof real_home, "%s", getenv("HOME") ? getenv("HOME") : "");
	snprintf(real_runtime, sizeof real_runtime, "%s", getenv("XDG_RUNTIME_DIR") ? getenv("XDG_RUNTIME_DIR") : "");
	snprintf(tmproot, sizeof tmproot, "/tmp/sting-test-sandbox-XXXXXX");
	if (!mkdtemp(tmproot)) {
		perror("mkdtemp");
		return 1;
	}
	char cwd[300];
	if (!getcwd(cwd, sizeof cwd))
		return 1;
	snprintf(diskroot, sizeof diskroot, "%s/.sting-test-sandbox-XXXXXX", cwd);
	if (!mkdtemp(diskroot)) {
		perror("mkdtemp");
		return 1;
	}
	/* A small HOME keeps sandbox creation independent of this machine's
	 * real home (test_real_home covers that one). */
	char h[300];
	snprintf(h, sizeof h, "%s/h", tmproot);
	mkdir(h, 0700);
	setenv("HOME", h, 1);
	if (env_mode && !env_template()) {
		fprintf(stderr, "test_sandbox: env mode needs the test env\n");
		return 1;
	}
	printf("test_sandbox: %s mode\n", env_mode ? "env" : "host");
	test_diff();
	test_ignored_changes();
	test_ignored_without_git();
	test_isolation();
	test_ram();
	test_pty();
	test_errors();
	test_no_leftovers();
	if (!env_mode) {
		test_host_writes();
		test_home_submount();
		test_containment();
		test_real_home();
	}
	env_tests();
	test_cgroups();
	bench();
	st_template_close(es.t);
	sh("chmod -R u+w %s %s; rm -rf %s %s", tmproot, diskroot, tmproot, diskroot);
	if (failures) {
		fprintf(stderr, "test_sandbox: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_sandbox: ok");
	return 0;
}
