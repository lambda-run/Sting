/* test_build.c - the build sandbox (spec/env.md 3.6 "Build sandbox"; Go
 * sandbox/build_test.go): scripts run as root in an overlay of farms with
 * writes landing in the upper (whiteouts, opaque directories), the entry
 * into the root (pivot_root, /proc, /dev, devpts, scratch directories, no
 * capabilities, no new privileges, no network, no host path), exit,
 * signal, timeout and exec failure reporting, leftovers killed, many
 * lower layers, close. Needs a static busybox on the host (skipped
 * otherwise). Never touches the real stores: XDG_RUNTIME_DIR,
 * XDG_CACHE_HOME and HOME point into a temporary directory. */
#include "sting/base.h"
#include "sting/build.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

static int failures;
#define CHECK(c)                                                                          \
	do {                                                                              \
		if (!(c)) {                                                               \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                                       \
		}                                                                         \
	} while (0)

static char tmp[] = "/tmp/sting-build-test-XXXXXX";

static void sh(const char *fmt, ...) ST_PRINTF(1, 2);
static void sh(const char *fmt, ...)
{
	char cmd[8192];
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
	char t[4096];
	size_t n;
	while ((n = fread(t, 1, sizeof t, f)) > 0)
		st_buf_put(&b, t, n);
	fclose(f);
	if (!b.p)
		st_buf_put(&b, "", 0);
	return b.p;
}

static const char *const env[] = {"PATH=/usr/sbin:/usr/bin:/sbin:/bin", "APK_SCRIPT=post-install",
				  "APK_PACKAGE=test"};

/* Runs script with argv "lib/apk/exec/test-1.post-install" [arg]; the log
 * (stdout and stderr) is returned (malloc'd); *took in ms. */
static char *run(st_build *b, const char *script, int64_t timeout_ms, const char *arg, st_build_result *res,
		 int64_t *took)
{
	char logp[600];
	snprintf(logp, sizeof logp, "%s/log", tmp);
	int fd = open(logp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	const char *argv[] = {"lib/apk/exec/test-1.post-install", arg};
	int64_t t0 = st_mono_ns();
	int rc = st_build_run(b, script, strlen(script), argv, arg ? 2 : 1, env, 3, fd, timeout_ms * 1000000,
			      res);
	if (took)
		*took = (st_mono_ns() - t0) / 1000000;
	close(fd);
	if (rc < 0) {
		fprintf(stderr, "st_build_run: %s\n", st_errmsg());
		failures++;
		*res = (st_build_result){.exit = -1};
	}
	return slurp(logp);
}

static bool same_res(st_build_result r, int exit, int sig, bool timed_out)
{
	return r.exit == exit && r.signal == sig && r.timed_out == timed_out;
}

/* A fresh build over <tmp>/<name>/{upper,work}; the upper path in upper. */
static st_build *new_build(const char *name, char upper[512])
{
	char work[512];
	snprintf(upper, 512, "%s/%s/upper", tmp, name);
	snprintf(work, sizeof work, "%s/%s/work", tmp, name);
	sh("mkdir -p %s %s", upper, work);
	st_build *b = st_build_new(upper, work);
	if (!b) {
		fprintf(stderr, "st_build_new: %s\n", st_errmsg());
		exit(1);
	}
	return b;
}

static void test_script(const char *farm)
{
	sh("mkdir -p %s/etc/dir && : > %s/etc/dir/f && : > %s/etc/del", farm, farm, farm);
	char upper[512];
	st_build *b = new_build("script", upper);
	const char *farms[] = {farm};
	CHECK(st_build_set_lowers(b, farms, 1) == 0);
	static const char script[] = "#!/bin/sh\n"
				     "echo out \"$1\"\n"
				     "echo err >&2\n"
				     "[ \"$1\" = arg1 ] || exit 10\n"
				     "[ \"$APK_SCRIPT\" = post-install ] || exit 11\n"
				     "[ \"$(umask)\" = 0022 ] || exit 12\n"
				     "[ \"$(pwd)\" = / ] || exit 13\n"
				     "[ \"$(id -u)\" = 0 ] || exit 14\n"
				     "if read line; then exit 15; fi\n"
				     "[ -z \"$(cat /dev/null)\" ] || exit 16\n"
				     "echo x > /etc/x || exit 17\n"
				     "rm /etc/del && rm -r /etc/dir && mkdir /etc/dir || exit 18\n"
				     "echo done\n";
	st_build_result r;
	char *log = run(b, script, 10000, "arg1", &r, NULL);
	CHECK(same_res(r, 0, 0, false));
	CHECK(log && !strcmp(log, "out arg1\nerr\ndone\n"));
	free(log);
	CHECK(st_build_unmount(b) == 0);
	char p[700];
	snprintf(p, sizeof p, "%s/etc/x", upper);
	char *x = slurp(p);
	CHECK(x && !strcmp(x, "x\n"));
	free(x);
	/* userxattr upper: a whiteout is a 0/0 character device, an opaque
	 * directory carries user.overlay.opaque=y. */
	struct stat st;
	snprintf(p, sizeof p, "%s/etc/del", upper);
	CHECK(lstat(p, &st) == 0 && S_ISCHR(st.st_mode) && st.st_rdev == 0);
	char v[16];
	snprintf(p, sizeof p, "%s/etc/dir", upper);
	ssize_t n = getxattr(p, "user.overlay.opaque", v, sizeof v);
	CHECK(n == 1 && v[0] == 'y');
	/* Idempotent; running needs the overlay. */
	CHECK(st_build_unmount(b) == 0);
	const char *argv[] = {"x"};
	CHECK(st_build_run(b, "#!/bin/sh\n", 10, argv, 1, env, 3, -1, 1000000000, &r) < 0);
	CHECK(!strncmp(st_errmsg(), "sandbox: ", 9));

	/* The caller edits the upper while unmounted; a second farm on top
	 * shadows the first. */
	snprintf(p, sizeof p, "%s/etc/x", upper);
	sh("echo edited > %s && mkdir -p %s/top/etc && echo top > %s/top/etc/y && echo bottom > %s/etc/y", p, tmp,
	   tmp, farm);
	char top[600];
	snprintf(top, sizeof top, "%s/top", tmp);
	const char *two[] = {top, farm};
	CHECK(st_build_set_lowers(b, two, 2) == 0);
	log = run(b, "#!/bin/sh\ncat /etc/x /etc/y\n", 10000, NULL, &r, NULL);
	CHECK(same_res(r, 0, 0, false));
	CHECK(log && !strcmp(log, "edited\ntop\n"));
	free(log);
	CHECK(st_build_close(b) == 0);
	sh("rm -f %s/etc/y && rm -rf %s/etc/dir %s/etc/del", farm, farm, farm);
}

static void test_results(const char *farm)
{
	char upper[512];
	st_build *b = new_build("results", upper);
	const char *farms[] = {farm};
	CHECK(st_build_set_lowers(b, farms, 1) == 0);
	st_build_result r;
	int64_t took;
	free(run(b, "#!/bin/sh\nexit 3\n", 10000, NULL, &r, NULL));
	CHECK(same_res(r, 3, 0, false));
	free(run(b, "#!/bin/sh\nkill -TERM $$\nsleep 5\n", 10000, NULL, &r, NULL));
	CHECK(same_res(r, 0, 15, false));
	free(run(b, "#!/bin/sh\nsleep 5\n", 200, NULL, &r, &took));
	CHECK(r.timed_out && r.signal == 9 && took < 3000);
	/* A background child keeps the log pipe open; it is killed. */
	char *log = run(b, "#!/bin/sh\nsleep 30 &\necho started\n", 10000, NULL, &r, &took);
	CHECK(same_res(r, 0, 0, false) && log && !strcmp(log, "started\n") && took < 5000);
	free(log);
	/* Nothing is left: the PID namespace has the helper and this script. */
	log = run(b, "#!/bin/sh\nfor p in /proc/[0-9]*; do echo $p; done\necho self /proc/$$\n", 10000, NULL, &r,
		  NULL);
	CHECK(same_res(r, 0, 0, false));
	char l1[64] = "", l2[64] = "", l3[80] = "";
	int nl = log ? sscanf(log, "%63s %63s self %63s", l1, l2, l3) : 0;
	CHECK(nl == 3 && !strcmp(l1, "/proc/1") && !strcmp(l2, l3));
	CHECK(log && strstr(log, "self ") && !strchr(strstr(log, "self ") + 5, ' '));
	free(log);
	/* No network: only lo in the script's network namespace. */
	log = run(b, "#!/bin/sh\ncat /proc/net/dev\n", 10000, NULL, &r, NULL);
	CHECK(same_res(r, 0, 0, false));
	int ifaces = 0;
	for (char *s = log; s && *s;) {
		char *e = strchr(s, '\n');
		size_t len = e ? (size_t)(e - s) : strlen(s);
		char *colon = memchr(s, ':', len);
		if (colon && !memchr(s, '|', (size_t)(colon - s))) {
			ifaces++;
			const char *nm = s;
			while (*nm == ' ')
				nm++;
			CHECK(colon - nm == 2 && !strncmp(nm, "lo", 2));
		}
		s = e ? e + 1 : s + len;
	}
	CHECK(ifaces == 1);
	free(log);
	/* No #! line: exec fails as apk reports it. */
	log = run(b, "echo hi\n", 10000, NULL, &r, NULL);
	CHECK(same_res(r, 127, 0, false) && log && !strncmp(log, "execve: ", 8));
	free(log);
	/* A missing interpreter: the execve line with the error. */
	log = run(b, "#!/nonexistent/sh\n", 10000, NULL, &r, NULL);
	CHECK(same_res(r, 127, 0, false) && log && !strcmp(log, "execve: no such file or directory\n"));
	free(log);
	CHECK(st_build_close(b) == 0);
}

static void test_many_lowers(const char *farm)
{
	char upper[512];
	st_build *b = new_build("many", upper);
	/* More than 4000 bytes of lowerdir: mounted through descriptors. */
	const char *farms[31];
	char names[30][256];
	char a140[141];
	memset(a140, 'a', 140);
	a140[140] = '\0';
	for (int i = 0; i < 30; i++) {
		snprintf(names[i], sizeof names[i], "%s/many/%s%c", tmp, a140, 'A' + i);
		sh("mkdir -p %s", names[i]);
		farms[i] = names[i];
	}
	farms[30] = farm;
	CHECK(st_build_set_lowers(b, farms, 31) == 0);
	st_build_result r;
	char *log = run(b, "#!/bin/sh\necho ok\n", 10000, NULL, &r, NULL);
	CHECK(same_res(r, 0, 0, false) && log && !strcmp(log, "ok\n"));
	free(log);
	CHECK(st_build_close(b) == 0);
}

static void test_close(void)
{
	char upper[512], work[512], root[700], missing[600];
	snprintf(upper, sizeof upper, "%s/close/upper", tmp);
	snprintf(work, sizeof work, "%s/close", tmp);
	sh("mkdir -p %s", upper);
	st_build *b = st_build_new(upper, work);
	CHECK(b != NULL);
	snprintf(root, sizeof root, "%s-root", upper);
	struct stat st;
	CHECK(stat(root, &st) == 0);
	CHECK(st_build_close(b) == 0);
	CHECK(stat(root, &st) < 0 && errno == ENOENT);
	CHECK(st_build_close(NULL) == 0);
	snprintf(missing, sizeof missing, "%s/close/missing", tmp);
	CHECK(st_build_new(missing, work) == NULL);
	CHECK(!strncmp(st_errmsg(), "sandbox: ", 9));
	snprintf(root, sizeof root, "%s-root", missing);
	CHECK(stat(root, &st) < 0);
	CHECK(st_build_new("/nonexistent-sting-dir", work) == NULL);
	CHECK(!strcmp(st_errmsg(), "sandbox: stat /nonexistent-sting-dir: no such file or directory"));
}

/* Scripts enter the root like an agent sandbox: pivot_root with the old
 * root detached, a private /proc and /dev with devpts and the /dev
 * symlinks, 1777 scratch directories, no capabilities, no_new_privs; the
 * mount points land in the upper. */
static void test_entered_root(const char *farm)
{
	char upper[512];
	st_build *b = new_build("entered", upper);
	const char *farms[] = {farm};
	CHECK(st_build_set_lowers(b, farms, 1) == 0);
	char host[600];
	snprintf(host, sizeof host, "%s/hostdir", tmp);
	sh("mkdir -p %s", host);
	st_buf s = {0};
	st_buf_printf(&s,
		      "#!/bin/sh\n"
		      "test -e %s && echo FARM-VISIBLE\n"
		      "test -e %s && echo HOST-VISIBLE\n"
		      "test -e %s && echo UPPER-VISIBLE\n"
		      "echo mounts=$(cut -d' ' -f2 /proc/self/mounts | tr '\\n' ' ')\n"
		      "for d in /tmp /var/tmp /dev/shm; do echo $d=$(stat -c %%a $d); done\n"
		      "echo ptmx=$(readlink /dev/ptmx) fd=$(readlink /dev/fd) stderr=$(readlink /dev/stderr)\n"
		      "for n in null zero full random urandom tty; do test -c /dev/$n || echo MISSING $n; done\n"
		      "grep -E '^(Cap(Inh|Prm|Eff|Bnd|Amb)|NoNewPrivs):' /proc/self/status | tr '\\t\\n' '  '; echo\n",
		      farm, host, upper);
	st_build_result r;
	char *log = run(b, s.p, 10000, NULL, &r, NULL);
	st_buf_free(&s);
	CHECK(same_res(r, 0, 0, false));
	static const char *const want[] = {
		"mounts=/ /proc /dev/null /dev/zero /dev/full /dev/random /dev/urandom /dev/tty /dev/pts\n",
		"/tmp=1777\n/var/tmp=1777\n/dev/shm=1777\n",
		"ptmx=pts/ptmx fd=/proc/self/fd stderr=/proc/self/fd/2\n",
		"CapInh: 0000000000000000 CapPrm: 0000000000000000 CapEff: 0000000000000000 CapBnd: "
		"0000000000000000 CapAmb: 0000000000000000 NoNewPrivs: 1 \n",
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(want); i++) {
		if (!log || !strstr(log, want[i])) {
			fprintf(stderr, "log lacks %s---\n%s\n", want[i], log ? log : "");
			failures++;
		}
	}
	CHECK(log && !strstr(log, "VISIBLE") && !strstr(log, "MISSING"));
	free(log);
	CHECK(st_build_unmount(b) == 0);
	static const struct {
		const char *p;
		mode_t mode;
	} up[] = {{"proc", S_IFDIR | 0755}, {"dev", S_IFDIR | 0755}, {"dev/null", S_IFREG | 0644},
		  {"tmp", S_IFDIR | 01777}};
	for (size_t i = 0; i < ST_ARRAY_LEN(up); i++) {
		char p[700];
		snprintf(p, sizeof p, "%s/%s", upper, up[i].p);
		struct stat st;
		if (lstat(p, &st) < 0 || st.st_mode != up[i].mode) {
			fprintf(stderr, "upper %s: mode %o\n", up[i].p, (unsigned)st.st_mode);
			failures++;
		}
	}
	CHECK(st_build_close(b) == 0);
}

int main(void)
{
	const char *bb = NULL;
	static const char *const cands[] = {"/bin/busybox", "/usr/bin/busybox"};
	for (size_t i = 0; i < ST_ARRAY_LEN(cands) && !bb; i++)
		if (access(cands[i], X_OK) == 0)
			bb = cands[i];
	char ldd[600];
	snprintf(ldd, sizeof ldd, "ldd %s 2>&1 | grep -q 'not a dynamic executable'", bb ? bb : "/nonexistent");
	if (!bb || system(ldd) != 0) {
		printf("test_build: skipped (no static busybox)\n");
		return 0;
	}
	if (!mkdtemp(tmp))
		return 1;
	setenv("XDG_RUNTIME_DIR", tmp, 1);
	setenv("XDG_CACHE_HOME", tmp, 1);
	setenv("HOME", tmp, 1);
	/* The farm: busybox with every applet linked, a minimal /etc. */
	char farm[600];
	snprintf(farm, sizeof farm, "%s/farm", tmp);
	sh("mkdir -p %s/bin %s/etc && cp %s %s/bin/busybox && for a in $(%s --list); do "
	   "[ \"$a\" = busybox ] || ln -sf busybox %s/bin/$a; done",
	   farm, farm, bb, farm, bb, farm);
	test_script(farm);
	test_results(farm);
	test_many_lowers(farm);
	test_close();
	test_entered_root(farm);
	sh("chmod -R u+rwX %s 2>/dev/null; rm -rf %s", tmp, tmp);
	if (failures) {
		fprintf(stderr, "test_build: %d failures\n", failures);
		return 1;
	}
	printf("test_build: ok\n");
	return 0;
}
