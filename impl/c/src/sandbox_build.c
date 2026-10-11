/* sandbox_build.c - the build sandbox for Alpine package scripts
 * (spec/env.md section 3.6 "Build sandbox"; Go sandbox/build.go).
 *
 * st_build_new forks a helper that unshares user (caller -> 0:0), mount,
 * network and PID namespaces and forks again; the grandchild is pid 1 of
 * the new PID namespace and serves requests on the control socket; the
 * middle process only waits for it (sting's child, killed with it through
 * PR_SET_PDEATHSIG; the helper dies with the middle the same way). The
 * helper never executes another program image itself, so it keeps the
 * namespace's capabilities. It mounts only the root overlay; each script
 * is forked from it into a mount namespace of its own, enters the root as
 * an agent sandbox does (fresh /proc, /dev nodes and devpts, pivot_root,
 * no capabilities, no new privileges) and is executed from a sealed memfd.
 *
 *   host -> helper   'L' farms | 'U' | 'X' argv env timeout_ns (fds: memfd, log) | 'Q'
 *   helper -> host   'K' [exit signal timed_out] | 'E' message
 */
#include "sting/build.h"
#include "sandbox_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef MFD_EXEC
#define MFD_EXEC 0x0010U
#endif
#ifndef UMOUNT_NOFOLLOW
#define UMOUNT_NOFOLLOW 0x8
#endif

#define BUILD_MAX_OPTS 4000  /* plain overlay options beyond this use /proc/self/fd/N */
#define BUILD_PAGE_OPTS 4095 /* mount(2) data is one page */
#define BUILD_EXEC_FAILED 127

static const char *const build_devices[] = {"null", "zero", "full", "random", "urandom", "tty"};

struct st_build {
	pthread_mutex_t mu;
	char *root;
	int ctl;      /* -1 once closed */
	pid_t middle; /* sting's child */
};

/* ------------------------------------------------------------ helper side */

struct helper {
	int ctl;
	const char *upper, *work, *root;
	bool mounted;
	char *mounts[2 + ST_ARRAY_LEN(build_devices)];
	int nmounts;
	st_buf msg;
};

static void h_send(struct helper *h, const st_buf *b)
{
	sb_send(h->ctl, b->p, b->n, NULL, 0);
}

static void h_reply_err(struct helper *h, const char *msg)
{
	st_buf b = {0};
	st_buf_putc(&b, 'E');
	sb_put_str(&b, msg);
	h_send(h, &b);
	st_buf_free(&b);
}

static void h_reply(struct helper *h, int rc, st_buf *err)
{
	if (rc < 0) {
		h_reply_err(h, err->p ? err->p : "failed");
		return;
	}
	st_buf b = {0};
	st_buf_putc(&b, 'K');
	h_send(h, &b);
	st_buf_free(&b);
}

/* kill(-1) from pid 1 reaches every other process of the namespace;
 * orphans re-parent to pid 1, so ECHILD means it is empty. */
static void kill_all(void)
{
	for (;;) {
		kill(-1, SIGKILL);
		if (waitpid(-1, NULL, __WALL) < 0 && errno != EINTR)
			return;
	}
}

static int h_unmount(struct helper *h, st_buf *err)
{
	h->mounted = false;
	kill_all();
	int rc = 0;
	char *left[ST_ARRAY_LEN(h->mounts)];
	int nl = 0;
	char t[128];
	for (int i = h->nmounts - 1; i >= 0; i--) {
		char *p = h->mounts[i];
		int r = umount2(p, UMOUNT_NOFOLLOW);
		if (r < 0 && errno == EBUSY)
			r = umount2(p, UMOUNT_NOFOLLOW | MNT_DETACH);
		if (r < 0 && (errno == EINVAL || errno == ENOENT))
			r = 0;
		if (r < 0) {
			if (rc == 0) {
				st_buf_reset(err);
				st_buf_printf(err, "umount %s: %s", p, sb_errtext(errno, t));
			}
			rc = -1;
			left[nl++] = p;
		} else {
			free(p);
		}
	}
	h->nmounts = 0;
	for (int i = nl - 1; i >= 0; i--)
		h->mounts[h->nmounts++] = left[i];
	return rc;
}

static int open_dir_at(int dirfd, const char *dir, const char *name, st_buf *err)
{
	char t[128];
	if (mkdirat(dirfd, name, 0755) < 0 && errno != EEXIST) {
		st_buf_printf(err, "mkdir %s/%s: %s", dir, name, sb_errtext(errno, t));
		return -1;
	}
	int fd = openat(dirfd, name, O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		st_buf_printf(err, "open %s/%s: %s", dir, name, sb_errtext(errno, t));
	return fd;
}

static int open_file_at(int dirfd, const char *path, const char *name, st_buf *err)
{
	char t[128];
	int fd = openat(dirfd, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
	if (fd >= 0)
		close(fd);
	else if (errno != EEXIST) {
		st_buf_printf(err, "create %s: %s", path, sb_errtext(errno, t));
		return -1;
	}
	fd = openat(dirfd, name, O_PATH | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) {
		st_buf_printf(err, "open %s: %s", path, sb_errtext(errno, t));
		return -1;
	}
	struct stat st;
	if (fstat(fd, &st) < 0 || S_ISDIR(st.st_mode) || S_ISLNK(st.st_mode)) {
		int e = errno;
		close(fd);
		if (S_ISDIR(st.st_mode) || S_ISLNK(st.st_mode))
			st_buf_printf(err, "%s: not a file", path);
		else
			st_buf_printf(err, "%s: %s", path, sb_errtext(e, t));
		return -1;
	}
	return fd;
}

/* The script child's entry into the root (spec/env.md 3.6, "Build
 * sandbox"), in its own mount namespace: a fresh /proc, /dev with the six
 * nodes bound from the host, devpts, then pivot_root into the root with
 * the old root detached, the /dev symlinks and the 1777 scratch
 * directories. Mount points are opened under the root without following
 * symlinks and mounted on through their descriptors, so nothing a script
 * left in the upper redirects a mount outside the root (Go buildEnter). */
static int ensure_dir_1777(const char *p, st_buf *err)
{
	char t[128];
	struct stat st;
	int r;
	if (stat(p, &st) == 0) {
		r = (st.st_mode & 07777) == 01777 ? 0 : chmod(p, 01777);
	} else {
		char parent[PATH_MAX];
		snprintf(parent, sizeof parent, "%s", p);
		char *slash = strrchr(parent, '/');
		r = 0;
		if (slash && slash != parent) {
			*slash = '\0';
			if (mkdir(parent, 0755) < 0 && errno != EEXIST)
				r = -1;
		}
		if (r == 0)
			r = mkdir(p, 0700);
		if (r == 0)
			r = chmod(p, 01777);
	}
	if (r < 0)
		st_buf_printf(err, "%s: %s", p, sb_errtext(errno, t));
	return r;
}

static int build_enter(const char *root, st_buf *err)
{
	char t[128], fdp[64], what[PATH_MAX + 128];
	if (mount("", "/", "", MS_REC | MS_PRIVATE, NULL) < 0) {
		sb_mount_err(err, "make mounts private", errno);
		return -1;
	}
	int rootfd = open(root, O_PATH | O_DIRECTORY | O_CLOEXEC);
	if (rootfd < 0) {
		st_buf_printf(err, "open %s: %s", root, sb_errtext(errno, t));
		return -1;
	}
	int procfd = open_dir_at(rootfd, root, "proc", err);
	if (procfd < 0)
		return -1;
	snprintf(fdp, sizeof fdp, "/proc/self/fd/%d", procfd);
	if (mount("proc", fdp, "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL) < 0) {
		sb_mount_err(err, "mount proc", errno);
		return -1;
	}
	close(procfd);
	int devfd = open_dir_at(rootfd, root, "dev", err);
	if (devfd < 0)
		return -1;
	for (size_t i = 0; i < ST_ARRAY_LEN(build_devices); i++) {
		char target[PATH_MAX + 32];
		snprintf(target, sizeof target, "%s/dev/%s", root, build_devices[i]);
		int fd = open_file_at(devfd, target, build_devices[i], err);
		if (fd < 0)
			return -1;
		snprintf(fdp, sizeof fdp, "/proc/self/fd/%d", fd);
		snprintf(what, sizeof what, "/dev/%s", build_devices[i]);
		if (mount(what, fdp, NULL, MS_BIND, NULL) < 0) {
			char w2[64];
			snprintf(w2, sizeof w2, "bind /dev/%s", build_devices[i]);
			sb_mount_err(err, w2, errno);
			return -1;
		}
		close(fd);
	}
	snprintf(what, sizeof what, "%s/dev", root);
	int ptsfd = open_dir_at(devfd, what, "pts", err);
	if (ptsfd < 0)
		return -1;
	snprintf(fdp, sizeof fdp, "/proc/self/fd/%d", ptsfd);
	if (mount("devpts", fdp, "devpts", MS_NOSUID | MS_NOEXEC, "newinstance,ptmxmode=0666,mode=0620") < 0) {
		sb_mount_err(err, "mount devpts", errno);
		return -1;
	}
	close(ptsfd);
	close(devfd);
	/* From here on the root is the only filesystem view. */
	if (fchdir(rootfd) < 0 || syscall(SYS_pivot_root, ".", ".") < 0 || umount2(".", MNT_DETACH) < 0 ||
	    chdir("/") < 0) {
		st_buf_printf(err, "pivot_root: %s", sb_errtext(errno, t));
		return -1;
	}
	close(rootfd);
	static const char *const links[][2] = {{"ptmx", "pts/ptmx"},
					       {"fd", "/proc/self/fd"},
					       {"stdin", "/proc/self/fd/0"},
					       {"stdout", "/proc/self/fd/1"},
					       {"stderr", "/proc/self/fd/2"}};
	for (size_t i = 0; i < ST_ARRAY_LEN(links); i++) {
		snprintf(what, sizeof what, "/dev/%s", links[i][0]);
		if (symlink(links[i][1], what) < 0 && errno != EEXIST) {
			st_buf_printf(err, "dev/%s: %s", links[i][0], sb_errtext(errno, t));
			return -1;
		}
	}
	static const char *const scratch[] = {"/tmp", "/var/tmp", "/dev/shm"};
	for (size_t i = 0; i < ST_ARRAY_LEN(scratch); i++)
		if (ensure_dir_1777(scratch[i], err) < 0)
			return -1;
	return 0;
}

static bool has_sep(const char *s)
{
	return strpbrk(s, ",:\\") != NULL;
}

static int h_set_lowers(struct helper *h, const char **farms, size_t n, st_buf *err)
{
	if (h_unmount(h, err) < 0)
		return -1;
	if (n == 0) {
		st_buf_puts(err, "no lower layers");
		return -1;
	}
	st_buf o = {0};
	st_buf_puts(&o, "lowerdir=");
	bool plain = !has_sep(h->upper) && !has_sep(h->work);
	for (size_t i = 0; i < n; i++) {
		if (i)
			st_buf_putc(&o, ':');
		st_buf_puts(&o, farms[i]);
		plain = plain && !has_sep(farms[i]);
	}
	st_buf_printf(&o, ",upperdir=%s,workdir=%s,userxattr", h->upper, h->work);
	plain = plain && o.n <= BUILD_MAX_OPTS;
	int *fds = st_xcalloc(n + 2, sizeof *fds);
	size_t nfd = 0;
	int rc = -1;
	char t[128];
	if (!plain) {
		st_buf_reset(&o);
		for (size_t i = 0; i < n + 2; i++) {
			const char *p = i < n ? farms[i] : i == n ? h->upper : h->work;
			int fd = open(p, O_PATH | O_DIRECTORY | O_CLOEXEC);
			if (fd < 0) {
				st_buf_printf(err, "open %s: %s", p, sb_errtext(errno, t));
				goto out;
			}
			fds[nfd++] = fd;
		}
		st_buf_puts(&o, "lowerdir=");
		for (size_t i = 0; i < n; i++)
			st_buf_printf(&o, "%s/proc/self/fd/%d", i ? ":" : "", fds[i]);
		st_buf_printf(&o, ",upperdir=/proc/self/fd/%d,workdir=/proc/self/fd/%d,userxattr", fds[n],
			      fds[n + 1]);
		if (o.n > BUILD_PAGE_OPTS) {
			st_buf_printf(err, "too many lower layers (%zu) for one overlay mount", n);
			goto out;
		}
	}
	if (mount("overlay", h->root, "overlay", 0, o.p) < 0) {
		char what[PATH_MAX + 32];
		snprintf(what, sizeof what, "mount overlay on %s", h->root);
		sb_mount_err(err, what, errno);
		goto out;
	}
	h->mounts[h->nmounts++] = st_xstrndup(h->root, strlen(h->root));
	h->mounted = true;
	rc = 0;
out:
	sb_close_fds(fds, (int)nfd);
	free(fds);
	st_buf_free(&o);
	return rc;
}

static void h_run(struct helper *h, sb_dec *d, int *fds, int nfds)
{
	size_t argc = 0, envc = 0;
	const char **argv = sb_get_strs(d, &argc);
	const char **env = sb_get_strs(d, &envc);
	uint64_t timeout = sb_get_u64(d);
	char t[128];
	if (d->err || !argv || !env || argc == 0 || nfds != 2) {
		h_reply_err(h, "sandbox: protocol error");
		goto out;
	}
	if (!h->mounted) {
		h_reply_err(h, "the root overlay is not mounted (SetLowers first)");
		goto out;
	}
	int memfd = fds[0], logw = fds[1];
	/* Stdin is the host's /dev/null opened read-only: the node the root's
	 * dev/null is bound from. */
	int null = open("/dev/null", O_RDONLY | O_CLOEXEC);
	if (null < 0) {
		st_buf e = {0};
		st_buf_printf(&e, "open /dev/null: %s", sb_errtext(errno, t));
		h_reply_err(h, e.p);
		st_buf_free(&e);
		goto out;
	}
	int ep[2];
	if (pipe2(ep, O_CLOEXEC) < 0) {
		h_reply_err(h, "pipe failed");
		close(null);
		goto out;
	}
	pid_t pid = fork();
	if (pid == 0) {
		close(ep[0]);
		prctl(PR_SET_PDEATHSIG, SIGKILL);
		struct sigaction sa;
		memset(&sa, 0, sizeof sa);
		sa.sa_handler = SIG_DFL;
		for (int s = 1; s < NSIG; s++)
			sigaction(s, &sa, NULL);
		sigset_t none;
		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, NULL);
		setsid();
		/* Sources above 0-3 first, so placing them cannot clobber. */
		int src[4] = {fcntl(null, F_DUPFD_CLOEXEC, 10), fcntl(logw, F_DUPFD_CLOEXEC, 10),
			      fcntl(logw, F_DUPFD_CLOEXEC, 10), fcntl(memfd, F_DUPFD_CLOEXEC, 10)};
		int e = 0;
		for (int i = 0; i < 4 && !e; i++)
			if (src[i] < 0 || dup2(src[i], i) < 0)
				e = errno;
		if (!e && unshare(CLONE_NEWNS) < 0)
			e = errno;
		if (!e) {
			/* Enter the root, then give up every privilege; a failure
			 * is "build sandbox: <error>" and status 126. */
			st_buf err = {0};
			const char *what = NULL;
			int rc = build_enter(h->root, &err);
			if (rc == 0 && sb_drop_caps(&what) < 0) {
				st_buf_printf(&err, "%s: %s", what, sb_errtext(errno, t));
				rc = -1;
			}
			if (rc == 0 && prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0) {
				st_buf_printf(&err, "prctl(PR_SET_NO_NEW_PRIVS): %s", sb_errtext(errno, t));
				rc = -1;
			}
			if (rc < 0) {
				st_buf line = {0};
				st_buf_printf(&line, "build sandbox: %s\n", err.p ? err.p : "");
				ssize_t w = write(2, line.p, line.n);
				(void)w;
				_exit(126);
			}
			execve("/proc/self/fd/3", (char *const *)argv, (char *const *)env);
			e = errno;
		}
		ssize_t w = write(ep[1], &e, sizeof e);
		(void)w;
		_exit(BUILD_EXEC_FAILED);
	}
	close(ep[1]);
	close(null);
	if (pid < 0) {
		close(ep[0]);
		st_buf e = {0};
		st_buf_printf(&e, "fork: %s", sb_errtext(errno, t));
		h_reply_err(h, e.p);
		st_buf_free(&e);
		goto out;
	}
	int xe = 0;
	ssize_t got;
	do
		got = read(ep[0], &xe, sizeof xe);
	while (got < 0 && errno == EINTR);
	close(ep[0]);
	if (got == (ssize_t)sizeof xe) {
		while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {
		}
		char line[200];
		int ln = snprintf(line, sizeof line, "execve: %s\n", sb_errtext(xe, t));
		ssize_t w = write(logw, line, (size_t)ln);
		(void)w;
		st_buf b = {0};
		st_buf_putc(&b, 'K');
		sb_put_u64(&b, BUILD_EXEC_FAILED);
		sb_put_u64(&b, 0);
		sb_put_u64(&b, 0);
		h_send(h, &b);
		st_buf_free(&b);
		goto out;
	}
	/* Only the script and its descendants hold the log pipe now. */
	sb_close_fds(fds, nfds);
	nfds = 0;
	int pidfd = (int)syscall(SYS_pidfd_open, pid, 0);
	int64_t deadline = timeout ? st_mono_ns() + (int64_t)(timeout > (uint64_t)INT64_MAX / 2 ? (uint64_t)INT64_MAX / 2 : timeout) : 0;
	bool timed_out = false;
	int ws = 0;
	for (;;) {
		pid_t r = waitpid(pid, &ws, WNOHANG);
		if (r == pid)
			break;
		if (r < 0 && errno != EINTR)
			break;
		int ms = -1;
		if (deadline) {
			int64_t left = deadline - st_mono_ns();
			if (left <= 0) {
				timed_out = true;
				kill(-pid, SIGKILL);
				kill(-1, SIGKILL);
				while (waitpid(pid, &ws, 0) < 0 && errno == EINTR) {
				}
				break;
			}
			ms = (int)((left + 999999) / 1000000);
		}
		struct pollfd p = {pidfd, POLLIN, 0};
		if (pidfd >= 0)
			poll(&p, 1, ms);
		else
			usleep(1000);
	}
	if (pidfd >= 0)
		close(pidfd);
	/* Leftovers would keep the log pipe open (and the root busy). */
	kill_all();
	uint64_t ex = 0, sig = 0;
	if (WIFEXITED(ws))
		ex = (uint64_t)WEXITSTATUS(ws);
	else if (WIFSIGNALED(ws))
		sig = (uint64_t)WTERMSIG(ws);
	st_buf b = {0};
	st_buf_putc(&b, 'K');
	sb_put_u64(&b, ex);
	sb_put_u64(&b, sig);
	sb_put_u64(&b, timed_out);
	h_send(h, &b);
	st_buf_free(&b);
out:
	sb_close_fds(fds, nfds);
	free(argv);
	free(env);
}

static ST_NORETURN void helper_main(int ctl, const char *upper, const char *work, const char *root)
{
	struct helper h = {.ctl = ctl, .upper = upper, .work = work, .root = root};
	char t[128];
	if (mount("", "/", "", MS_REC | MS_PRIVATE, NULL) < 0) {
		st_buf e = {0};
		sb_mount_err(&e, "make / private", errno);
		h_reply_err(&h, e.p);
		_exit(1);
	}
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0) {
		st_buf e = {0};
		st_buf_printf(&e, "prctl(PR_SET_NO_NEW_PRIVS): %s", sb_errtext(errno, t));
		h_reply_err(&h, e.p);
		_exit(1);
	}
	umask(022);
	h_reply(&h, 0, NULL);
	int fds[SB_MAX_FDS];
	for (;;) {
		int nfds = 0;
		int r = sb_recv(ctl, &h.msg, fds, &nfds, SB_MAX_FDS);
		if (r <= 0 || h.msg.n == 0) {
			sb_close_fds(fds, nfds);
			break;
		}
		char op = h.msg.p[0];
		sb_dec d = {h.msg.p + 1, h.msg.n - 1, false};
		if (op == 'X') {
			h_run(&h, &d, fds, nfds);
			continue;
		}
		sb_close_fds(fds, nfds);
		st_buf err = {0};
		if (op == 'L') {
			size_t n = 0;
			const char **farms = sb_get_strs(&d, &n);
			if (!farms)
				h_reply_err(&h, "sandbox: protocol error");
			else
				h_reply(&h, h_set_lowers(&h, farms, n, &err), &err);
			free(farms);
		} else if (op == 'U') {
			h_reply(&h, h_unmount(&h, &err), &err);
		} else if (op == 'Q') {
			h_reply(&h, h_unmount(&h, &err), &err);
			_exit(0);
		} else {
			h_reply_err(&h, "sandbox: protocol error");
		}
		st_buf_free(&err);
	}
	st_buf err = {0};
	h_unmount(&h, &err);
	_exit(0);
}

/* -------------------------------------------------------------- host side */

static int abs_dir(const char *p, char **out)
{
	char t[128];
	st_buf b = {0};
	if (p[0] != '/') {
		char cwd[PATH_MAX];
		if (!getcwd(cwd, sizeof cwd)) {
			st_seterr("sandbox: getwd: %s", sb_errtext(errno, t));
			return -1;
		}
		st_buf_printf(&b, "%s/%s", cwd, p);
	} else {
		st_buf_puts(&b, p);
	}
	/* filepath.Clean: collapse "//", "/./" and trailing "/" (".." kept
	 * lexically resolved). */
	char *s = b.p, *o = b.p;
	for (char *q = s; *q;) {
		while (*q == '/')
			q++;
		char *e = q;
		while (*e && *e != '/')
			e++;
		size_t n = (size_t)(e - q);
		if (n == 0)
			break;
		if (n == 1 && q[0] == '.') {
		} else if (n == 2 && q[0] == '.' && q[1] == '.') {
			while (o > s && *--o != '/') {
			}
		} else {
			*o++ = '/';
			memmove(o, q, n);
			o += n;
		}
		q = e;
	}
	if (o == s)
		*o++ = '/';
	*o = '\0';
	b.n = (size_t)(o - s);
	struct stat st;
	if (stat(b.p, &st) < 0) {
		st_seterr("sandbox: stat %s: %s", b.p, sb_errtext(errno, t));
		st_buf_free(&b);
		return -1;
	}
	if (!S_ISDIR(st.st_mode)) {
		st_seterr("sandbox: %s is not a directory", b.p);
		st_buf_free(&b);
		return -1;
	}
	*out = b.p;
	return 0;
}

static void reap_child(pid_t pid, int *status)
{
	int ws = 0;
	while (waitpid(pid, &ws, 0) < 0 && errno == EINTR) {
	}
	if (status)
		*status = ws;
}

/* Reads one reply: 0 with d positioned after the opcode, or -1. */
static int b_reply(st_build *b, st_buf *msg, sb_dec *d)
{
	int fds[SB_MAX_FDS], nfds = 0;
	char t[128];
	int r = sb_recv(b->ctl, msg, fds, &nfds, SB_MAX_FDS);
	sb_close_fds(fds, nfds);
	if (r <= 0) {
		st_seterr("sandbox: build helper exited: %s", r < 0 ? sb_errtext(errno, t) : "EOF");
		return -1;
	}
	if (msg->n == 0) {
		st_seterr("sandbox: protocol error");
		return -1;
	}
	*d = (sb_dec){msg->p + 1, msg->n - 1, false};
	if (msg->p[0] == 'K')
		return 0;
	if (msg->p[0] == 'E') {
		const char *m = sb_get_str(d);
		if (d->err)
			st_seterr("sandbox: protocol error");
		else
			st_seterr("sandbox: %s", m);
		return -1;
	}
	st_seterr("sandbox: protocol error");
	return -1;
}

static int b_call(st_build *b, const st_buf *req)
{
	char t[128];
	if (b->ctl < 0) {
		st_seterr("sandbox: build sandbox is closed");
		return -1;
	}
	if (sb_send(b->ctl, req->p, req->n, NULL, 0) < 0) {
		st_seterr("sandbox: build helper exited: %s", sb_errtext(errno, t));
		return -1;
	}
	st_buf msg = {0};
	sb_dec d;
	int rc = b_reply(b, &msg, &d);
	st_buf_free(&msg);
	return rc;
}

st_build *st_build_new(const char *upper_dir, const char *work_dir)
{
	char *upper = NULL, *work = NULL;
	char t[128];
	if (abs_dir(upper_dir, &upper) < 0)
		return NULL;
	if (abs_dir(work_dir, &work) < 0) {
		free(upper);
		return NULL;
	}
	st_buf rb = {0};
	st_buf_printf(&rb, "%s-root", upper);
	char *root = rb.p;
	if (mkdir(root, 0755) < 0) {
		/* Left by a killed build: reusable when it is an empty directory. */
		if (errno != EEXIST)
			goto mkfail;
		rmdir(root);
		if (mkdir(root, 0755) < 0)
			goto mkfail;
	}
	int sv[2];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) < 0) {
		st_seterr("sandbox: socketpair: %s", sb_errtext(errno, t));
		rmdir(root);
		goto fail;
	}
	pid_t parent = getpid();
	uid_t uid = getuid();
	gid_t gid = getgid();
	pid_t middle = fork();
	if (middle == 0) {
		prctl(PR_SET_PDEATHSIG, SIGKILL);
		if (getppid() != parent)
			_exit(1);
		close(sv[0]);
		sb_isolate_fds(sv[1]);
		sb_helper_signals();
		int e = 0;
		if (unshare(CLONE_NEWUSER | CLONE_NEWNS | CLONE_NEWPID | CLONE_NEWNET) < 0)
			e = errno;
		else if (sb_map_self(uid, gid, 0, 0) < 0)
			e = errno;
		if (e) {
			st_buf m = {0};
			st_buf_putc(&m, 'C');
			sb_put_u64(&m, (uint64_t)e);
			sb_send(3, m.p, m.n, NULL, 0);
			_exit(1);
		}
		pid_t helper = fork();
		if (helper == 0) {
			prctl(PR_SET_PDEATHSIG, SIGKILL);
			helper_main(3, upper, work, root);
		}
		if (helper < 0) {
			st_buf m = {0};
			st_buf_putc(&m, 'C');
			sb_put_u64(&m, (uint64_t)errno);
			sb_send(3, m.p, m.n, NULL, 0);
			_exit(1);
		}
		close(3);
		int ws = 0;
		while (waitpid(helper, &ws, 0) < 0 && errno == EINTR) {
		}
		_exit(WIFEXITED(ws) ? WEXITSTATUS(ws) : 128 + WTERMSIG(ws));
	}
	close(sv[1]);
	if (middle < 0) {
		st_buf e = {0};
		sb_clone_err(&e, errno);
		st_seterr("%s", e.p);
		st_buf_free(&e);
		close(sv[0]);
		rmdir(root);
		goto fail;
	}
	st_build *b = st_xcalloc(1, sizeof *b);
	pthread_mutex_init(&b->mu, NULL);
	b->root = root;
	b->ctl = sv[0];
	b->middle = middle;
	st_buf msg = {0};
	int fds[SB_MAX_FDS], nfds = 0;
	int r = sb_recv(b->ctl, &msg, fds, &nfds, SB_MAX_FDS);
	sb_close_fds(fds, nfds);
	int rc = -1;
	if (r > 0 && msg.n >= 1 && msg.p[0] == 'C') {
		sb_dec d = {msg.p + 1, msg.n - 1, false};
		st_buf e = {0};
		sb_clone_err(&e, (int)sb_get_u64(&d));
		st_seterr("%s", e.p);
		st_buf_free(&e);
	} else if (r > 0 && msg.n >= 1 && msg.p[0] == 'K') {
		rc = 0;
	} else if (r > 0 && msg.n >= 1 && msg.p[0] == 'E') {
		sb_dec d = {msg.p + 1, msg.n - 1, false};
		st_seterr("sandbox: %s", sb_get_str(&d));
	} else {
		st_seterr("sandbox: build helper exited: %s", r < 0 ? sb_errtext(errno, t) : "EOF");
	}
	st_buf_free(&msg);
	if (rc < 0) {
		close(b->ctl);
		kill(middle, SIGKILL);
		reap_child(middle, NULL);
		rmdir(root);
		pthread_mutex_destroy(&b->mu);
		free(b);
		goto fail;
	}
	free(upper);
	free(work);
	return b;
mkfail:
	st_seterr("sandbox: mkdir %s: %s", root, sb_errtext(errno, t));
fail:
	free(root);
	free(upper);
	free(work);
	return NULL;
}

int st_build_set_lowers(st_build *b, const char *const *farms, size_t n)
{
	if (n == 0) {
		st_seterr("sandbox: no lower layers");
		return -1;
	}
	st_buf req = {0};
	st_buf_putc(&req, 'L');
	sb_put_u64(&req, n);
	for (size_t i = 0; i < n; i++) {
		char *a = NULL;
		if (farms[i][0] == '/') {
			sb_put_str(&req, farms[i]);
			continue;
		}
		char cwd[PATH_MAX];
		if (!getcwd(cwd, sizeof cwd)) {
			char t[128];
			st_seterr("sandbox: getwd: %s", sb_errtext(errno, t));
			st_buf_free(&req);
			return -1;
		}
		st_buf ab = {0};
		st_buf_printf(&ab, "%s/%s", cwd, farms[i]);
		a = ab.p;
		sb_put_str(&req, a);
		free(a);
	}
	pthread_mutex_lock(&b->mu);
	int rc = b_call(b, &req);
	pthread_mutex_unlock(&b->mu);
	st_buf_free(&req);
	return rc;
}

int st_build_unmount(st_build *b)
{
	st_buf req = {0};
	st_buf_putc(&req, 'U');
	pthread_mutex_lock(&b->mu);
	int rc = b_call(b, &req);
	pthread_mutex_unlock(&b->mu);
	st_buf_free(&req);
	return rc;
}

/* A sealed close-on-exec memfd holding script (exec allowed even with
 * vm.memfd_noexec=1; Linux < 6.3 has no MFD_EXEC and allows exec). */
static int script_memfd(const void *script, size_t n)
{
	char t[128];
	int fd = (int)syscall(SYS_memfd_create, "build-script", MFD_CLOEXEC | MFD_ALLOW_SEALING | MFD_EXEC);
	if (fd < 0 && errno == EINVAL)
		fd = (int)syscall(SYS_memfd_create, "build-script", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	if (fd < 0) {
		st_seterr("sandbox: memfd_create: %s", sb_errtext(errno, t));
		return -1;
	}
	for (size_t off = 0; off < n;) {
		ssize_t w = write(fd, (const char *)script + off, n - off);
		if (w < 0 && errno == EINTR)
			continue;
		if (w < 0) {
			st_seterr("sandbox: write script memfd: %s", sb_errtext(errno, t));
			close(fd);
			return -1;
		}
		off += (size_t)w;
	}
	if (fcntl(fd, F_ADD_SEALS, F_SEAL_SEAL | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE) < 0) {
		st_seterr("sandbox: seal script memfd: %s", sb_errtext(errno, t));
		close(fd);
		return -1;
	}
	return fd;
}

int st_build_run(st_build *b, const void *script, size_t n, const char *const *argv, size_t argc,
		 const char *const *env, size_t envc, int log_fd, int64_t timeout_ns,
		 st_build_result *res)
{
	char t[128];
	if (argc == 0) {
		st_seterr("sandbox: empty argv");
		return -1;
	}
	pthread_mutex_lock(&b->mu);
	int rc = -1, memfd = -1, null = -1;
	st_buf req = {0}, msg = {0};
	if (b->ctl < 0) {
		st_seterr("sandbox: build sandbox is closed");
		goto out;
	}
	memfd = script_memfd(script, n);
	if (memfd < 0)
		goto out;
	if (log_fd < 0) {
		null = open("/dev/null", O_WRONLY | O_CLOEXEC);
		if (null < 0) {
			st_seterr("sandbox: /dev/null: %s", sb_errtext(errno, t));
			goto out;
		}
		log_fd = null;
	}
	st_buf_putc(&req, 'X');
	sb_put_strs(&req, argv, argc);
	sb_put_strs(&req, env, envc);
	sb_put_u64(&req, timeout_ns > 0 ? (uint64_t)timeout_ns : 0);
	int fds[2] = {memfd, log_fd};
	if (sb_send(b->ctl, req.p, req.n, fds, 2) < 0) {
		st_seterr("sandbox: build helper exited: %s", sb_errtext(errno, t));
		goto out;
	}
	sb_dec d;
	if (b_reply(b, &msg, &d) < 0)
		goto out;
	st_build_result r = {0};
	r.exit = (int)sb_get_u64(&d);
	r.signal = (int)sb_get_u64(&d);
	r.timed_out = sb_get_u64(&d) == 1;
	if (d.err) {
		st_seterr("sandbox: protocol error");
		goto out;
	}
	*res = r;
	rc = 0;
out:
	pthread_mutex_unlock(&b->mu);
	if (memfd >= 0)
		close(memfd);
	if (null >= 0)
		close(null);
	st_buf_free(&req);
	st_buf_free(&msg);
	return rc;
}

int st_build_close(st_build *b)
{
	if (!b)
		return 0;
	pthread_mutex_lock(&b->mu);
	int rc = 0;
	char t[128];
	if (b->ctl >= 0) {
		st_buf req = {0}, msg = {0};
		st_buf_putc(&req, 'Q');
		if (sb_send(b->ctl, req.p, req.n, NULL, 0) == 0) {
			int fds[SB_MAX_FDS], nfds = 0;
			sb_recv(b->ctl, &msg, fds, &nfds, SB_MAX_FDS);
			sb_close_fds(fds, nfds);
		}
		st_buf_free(&req);
		st_buf_free(&msg);
		close(b->ctl);
		b->ctl = -1;
		int ws = 0;
		reap_child(b->middle, &ws);
		if (WIFEXITED(ws) && WEXITSTATUS(ws) != 0) {
			st_seterr("sandbox: build helper: exit status %d", WEXITSTATUS(ws));
			rc = -1;
		} else if (WIFSIGNALED(ws)) {
			char sn[64];
			snprintf(sn, sizeof sn, "%s", strsignal(WTERMSIG(ws)));
			sn[0] = (char)(sn[0] >= 'A' && sn[0] <= 'Z' ? sn[0] - 'A' + 'a' : sn[0]);
			st_seterr("sandbox: build helper: signal: %s", sn);
			rc = -1;
		}
	}
	if (rmdir(b->root) < 0 && errno != ENOENT && rc == 0) {
		st_seterr("sandbox: remove %s: %s", b->root, sb_errtext(errno, t));
		rc = -1;
	}
	pthread_mutex_unlock(&b->mu);
	pthread_mutex_destroy(&b->mu);
	free(b->root);
	free(b);
	return rc;
}
