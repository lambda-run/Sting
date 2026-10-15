/* sandbox_tmpl.c - the template process (spec/env.md 8.1, 8.6) and the
 * sandbox inits it forks (8.2), which start every process of their
 * sandbox (Go: sandbox/template_proc.go, init.go, envmounts.go,
 * mounts.go).
 *
 * Everything here runs in processes forked from Sting. The template is a
 * forked helper of Sting with its own user namespace (the caller mapped to
 * 0 with env.user = "root", to itself otherwise) and mount namespace; it
 * keeps every capability of that namespace because it never executes
 * anything. It is single-threaded and serves Sting's requests on fd 3 one
 * at a time: a new sandbox is a clone3 with new mount and PID namespaces
 * (a network namespace without network) into the sandbox's cgroup leaf.
 * The child is the sandbox init: it mounts the sandbox's layers
 * (mount_env_layers or mount_layers), drops every capability, sets
 * no_new_privs, hands Sting O_PATH descriptors of the upper layers over
 * its own socket and stays PID 1 of the sandbox until that socket ends:
 * it starts the processes Sting asks for (the agent shell, commands), so
 * they inherit its namespaces, cgroup leaf and empty capability sets,
 * reports their wait statuses, reaps orphans and holds the namespaces
 * alive across shell restarts.
 *
 * In env mode the template has two mount namespaces: the first keeps the
 * host's view, from which project directories are cloned on demand
 * (open_tree) and moved (move_mount) into the second, whose root is the
 * template root R.
 */
#include "sandbox_internal.h"
#include "sting/cgroup.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <sys/signalfd.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

#ifndef CLONE_PIDFD
#define CLONE_PIDFD 0x00001000
#endif
#ifndef CLONE_INTO_CGROUP
#define CLONE_INTO_CGROUP 0x200000000ULL
#endif
#ifndef SYS_clone3
#define SYS_clone3 435
#endif
#ifndef SYS_open_tree
#define SYS_open_tree 428
#endif
#ifndef SYS_move_mount
#define SYS_move_mount 429
#endif
#ifndef SYS_pidfd_send_signal
#define SYS_pidfd_send_signal 424
#endif
#ifndef AT_RECURSIVE
#define AT_RECURSIVE 0x8000
#endif
#ifndef CLOSE_RANGE_CLOEXEC
#define CLOSE_RANGE_CLOEXEC (1U << 2)
#endif
#define OPEN_TREE_CLONE_ 1
#define MOVE_MOUNT_F_EMPTY_PATH_ 0x4

/* struct clone_args of <linux/sched.h> (clone3(2)). */
struct sb_clone_args {
	uint64_t flags, pidfd, child_tid, parent_tid, exit_signal, stack, stack_size, tls, set_tid,
		set_tid_size, cgroup;
};

#define TEMPLATE_ROOT_SIZE "16m"
#define PROBE_XATTR "user.sting.probe"
#define SANDBOX_A "/.sting/a"
#define IDENTITY_DIRS "/.sting/id"

/* The device nodes every env sandbox gets (spec/env.md 8.1, 8.2). */
static const char *const dev_nodes[] = {"null", "zero", "full", "random", "urandom", "tty"};

struct hfile {
	char *rel;
	st_buf data;
	mode_t mode;
};

/* A live sandbox init. */
struct kid {
	pid_t pid;
	int pidfd;
};

/* The template process. */
static struct {
	const struct sb_tmpl_conf *c;
	int ns_host; /* env mode: the mount namespace with the host's view */
	int ns_root; /* env mode: the one whose root is R */
	st_buf hosts, resol;
	bool have_hosts, have_resol;
	struct hfile *files; /* env.home_files read before pivot_root */
	size_t nfiles;
	char **bound; /* project directories bound into R */
	size_t nbound;
	char **ids; /* identity layers made, by env id */
	size_t nids;
	struct kid *kids;
	size_t nkids, capkids;
} T;

/* The message of the last failure, isolated for HOME mount workers. */
static _Thread_local st_buf E;

/* ------------------------------------------------------------- errors */

static int errf(int e, const char *fmt, ...) ST_PRINTF(2, 3);
static int errf(int e, const char *fmt, ...)
{
	char msg[2 * PATH_MAX];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	st_buf_reset(&E);
	st_buf_puts(&E, msg);
	if (e) {
		char t[128];
		st_buf_printf(&E, ": %s", sb_errtext(e, t));
	}
	return -1;
}

static int mnterr(const char *what, int e)
{
	st_buf_reset(&E);
	sb_mount_err(&E, what, e);
	return -1;
}

/* Go's setattrErr after "<what>: ". */
static int setattr_err(const char *what, int e)
{
	char r[128];
	errf(e, "%s", what);
	if (e == ENOSYS)
		st_buf_printf(&E, " (mount_setattr needs Linux >= 5.12, kernel is %s)", sb_kernel_release(r));
	return -1;
}

void sb_probe_message(st_buf *out, const char *release)
{
	st_buf_printf(out,
		      "Linux 6.6 or later is needed: tmpfs on Linux %s cannot store the user.* extended "
		      "attributes overlayfs keeps in a RAM upper layer",
		      release);
}

/* ------------------------------------------------------------ helpers */

bool sb_under(const char *path, const char *dir)
{
	size_t n = strlen(dir);
	return !strncmp(path, dir, n) && (path[n] == '\0' || path[n] == '/');
}

bool sb_reserved(const char *p)
{
	return sb_under(p, "/.sting") || sb_under(p, "/proc") || sb_under(p, "/dev");
}

void sb_strv_free(char **v, size_t n)
{
	for (size_t i = 0; i < n; i++)
		free(v[i]);
	free(v);
}

struct mnt {
	char *at; /* mount point */
	bool rw;  /* per-mount option "rw" */
};

/* /proc/self/mountinfo (proc(5): field 5 is the mount point with octal
 * escapes, field 6 the per-mount options), in mount order. NULL with errno
 * when unreadable. */
static struct mnt *mount_table(size_t *count)
{
	FILE *f = fopen("/proc/self/mountinfo", "re");
	if (!f)
		return NULL;
	struct mnt *v = NULL;
	size_t n = 0, cap = 0;
	char *line = NULL;
	size_t lcap = 0;
	while (getline(&line, &lcap, f) > 0) {
		char *save, *tok = strtok_r(line, " \n", &save);
		for (int i = 1; tok && i < 5; i++)
			tok = strtok_r(NULL, " \n", &save);
		char *opts = tok ? strtok_r(NULL, " \n", &save) : NULL;
		if (!opts)
			continue;
		char *o = tok;
		for (const char *s = tok; *s; s++) {
			if (s[0] == '\\' && s[1] >= '0' && s[1] <= '3' && s[2] >= '0' && s[2] <= '7' && s[3] >= '0' &&
			    s[3] <= '7') {
				*o++ = (char)((s[1] - '0') << 6 | (s[2] - '0') << 3 | (s[3] - '0'));
				s += 3;
			} else {
				*o++ = *s;
			}
		}
		*o = '\0';
		bool rw = false;
		for (char *sv, *t = strtok_r(opts, ",", &sv); t; t = strtok_r(NULL, ",", &sv))
			rw |= !strcmp(t, "rw");
		if (n == cap) {
			cap = cap ? cap * 2 : 64;
			v = st_xrealloc(v, cap * sizeof *v);
		}
		v[n++] = (struct mnt){st_xstrndup(tok, strlen(tok)), rw};
	}
	free(line);
	fclose(f);
	*count = n;
	return v ? v : st_xcalloc(1, sizeof *v);
}

static void free_table(struct mnt *v, size_t n)
{
	for (size_t i = 0; i < n; i++)
		free(v[i].at);
	free(v);
}

static int str_cmp(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

/* Go pointsBelow over a table. */
static size_t points_below(const struct mnt *mt, size_t nmt, const char *dir, char ***out)
{
	size_t dl = strlen(dir), n = 0;
	char **v = NULL;
	for (size_t i = 0; i < nmt; i++) {
		if (strncmp(mt[i].at, dir, dl) != 0 || mt[i].at[dl] != '/')
			continue;
		v = st_xrealloc(v, (n + 1) * sizeof *v);
		v[n++] = st_xstrndup(mt[i].at, strlen(mt[i].at));
	}
	if (n > 1)
		qsort(v, n, sizeof *v, str_cmp);
	size_t k = 0;
	for (size_t i = 0; i < n; i++) {
		if (k && !strcmp(v[k - 1], v[i]))
			free(v[i]);
		else
			v[k++] = v[i];
	}
	*out = v;
	return k;
}

int sb_points_below(const char *dir, char ***out, size_t *n)
{
	size_t nmt;
	struct mnt *mt = mount_table(&nmt);
	*out = NULL;
	*n = 0;
	if (!mt)
		return -1;
	*n = points_below(mt, nmt, dir, out);
	free_table(mt, nmt);
	return 0;
}

static bool is_dir(const char *p)
{
	struct stat st;
	return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

/* Go os.MkdirAll: 0, or -1 with errno and failed = the path whose mkdir
 * failed. */
static int mkdir_all(const char *p, mode_t mode, char failed[PATH_MAX])
{
	struct stat st;
	snprintf(failed, PATH_MAX, "%s", p);
	if (stat(p, &st) == 0) {
		if (S_ISDIR(st.st_mode))
			return 0;
		errno = ENOTDIR;
		return -1;
	}
	char buf[PATH_MAX];
	size_t n = strlen(p);
	if (n >= sizeof buf) {
		errno = ENAMETOOLONG;
		return -1;
	}
	memcpy(buf, p, n + 1);
	while (n > 1 && buf[n - 1] == '/')
		buf[--n] = '\0';
	char *slash = strrchr(buf, '/');
	if (slash && slash != buf) {
		*slash = '\0';
		if (mkdir_all(buf, mode, failed) < 0)
			return -1;
	}
	if (mkdir(p, mode) < 0) {
		int e = errno;
		if (lstat(p, &st) == 0 && S_ISDIR(st.st_mode))
			return 0;
		snprintf(failed, PATH_MAX, "%s", p);
		errno = e;
		return -1;
	}
	return 0;
}

/* Go filepath.Dir for an absolute path. */
static void dir_of(const char *p, char out[PATH_MAX])
{
	snprintf(out, PATH_MAX, "%s", p);
	char *s = strrchr(out, '/');
	if (!s)
		snprintf(out, PATH_MAX, ".");
	else if (s == out)
		out[1] = '\0';
	else
		*s = '\0';
}

/* Creates p (a directory, or an empty file) and its missing parents
 * (0755), keeping what exists. */
static int mount_point(const char *p, bool dir)
{
	char parent[PATH_MAX], failed[PATH_MAX];
	if (dir)
		snprintf(parent, sizeof parent, "%s", p);
	else
		dir_of(p, parent);
	if (mkdir_all(parent, 0755, failed) < 0)
		return errf(errno, "mount point %s: mkdir %s", p, failed);
	if (!dir) {
		int fd = open(p, O_CREAT | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0644);
		if (fd < 0)
			return errf(errno, "mount point %s", p);
		close(fd);
	}
	return 0;
}

/* Binds src read-only on the existing target (recursively when rec). */
static int ro_bind(const char *src, const char *target, bool rec)
{
	char what[PATH_MAX + 16];
	snprintf(what, sizeof what, "bind %s", src);
	if (mount(src, target, NULL, MS_BIND | (rec ? MS_REC : 0), NULL) < 0)
		return mnterr(what, errno);
	if (sb_mount_setattr(target, rec ? AT_RECURSIVE : 0, SB_MOUNT_ATTR_RDONLY, 0) < 0) {
		snprintf(what, sizeof what, "make %s read-only", target);
		return setattr_err(what, errno);
	}
	return 0;
}

/* Binds the file src on target, created empty as a mount point. */
static int bind_file(const char *src, const char *target)
{
	if (mount_point(target, false) < 0)
		return -1;
	if (mount(src, target, NULL, MS_BIND, NULL) < 0) {
		char what[PATH_MAX + 16];
		snprintf(what, sizeof what, "bind %s", src);
		return mnterr(what, errno);
	}
	return 0;
}

/* Checks that tmpfs at dir stores user.* extended attributes, which
 * overlayfs needs in a RAM upper layer (spec/env.md 8.1 step 4). */
static int probe(const char *dir)
{
	if (setxattr(dir, PROBE_XATTR, "y", 1, 0) < 0) {
		char r[128];
		st_buf_reset(&E);
		sb_probe_message(&E, sb_kernel_release(r));
		return -1;
	}
	removexattr(dir, PROBE_XATTR);
	return 0;
}

static int read_file(const char *path, st_buf *out)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	st_buf_reset(out);
	char b[65536];
	for (;;) {
		ssize_t r = read(fd, b, sizeof b);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0) {
			int e = errno;
			close(fd);
			errno = e;
			return r < 0 ? -1 : 0;
		}
		st_buf_put(out, b, (size_t)r);
	}
}

static int write_all(int fd, const void *p, size_t n)
{
	const char *s = p;
	while (n) {
		ssize_t w = write(fd, s, n);
		if (w < 0 && errno == EINTR)
			continue;
		if (w < 0)
			return -1;
		s += w;
		n -= (size_t)w;
	}
	return 0;
}

/* Removes p and everything below it (os.RemoveAll; errors ignored). */
static void remove_all(const char *p)
{
	struct stat st;
	if (lstat(p, &st) < 0)
		return;
	if (S_ISDIR(st.st_mode)) {
		DIR *d = opendir(p);
		struct dirent *de;
		while (d && (de = readdir(d))) {
			if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
				continue;
			char c[PATH_MAX];
			if (snprintf(c, sizeof c, "%s/%s", p, de->d_name) < (int)sizeof c)
				remove_all(c);
		}
		if (d)
			closedir(d);
		rmdir(p);
	} else {
		unlink(p);
	}
}

static int open_path(const char *p)
{
	return open(p, O_PATH | O_DIRECTORY | O_CLOEXEC);
}

/* Go openDir: an O_PATH descriptor and, when requested, that directory's
 * mode. With missing non-NULL, ENOENT sets it without an error message. */
static int open_dir(const char *p, mode_t *mode, bool *missing)
{
	if (missing)
		*missing = false;
	int fd = open_path(p);
	if (fd < 0) {
		int e = errno;
		struct stat st;
		if (stat(p, &st) < 0) {
			e = errno;
			if (missing && e == ENOENT) {
				*missing = true;
				return -1;
			}
			return errf(e, "stat %s", p);
		}
		if (missing && e == ENOENT) {
			*missing = true;
			return -1;
		}
		return errf(e, "open %s", p);
	}
	if (!mode)
		return fd;
	struct stat st;
	if (fstat(fd, &st) < 0) {
		int e = errno;
		close(fd);
		if (missing && e == ENOENT) {
			*missing = true;
			return -1;
		}
		return errf(e, "stat %s", p);
	}
	*mode = st.st_mode & 07777;
	return fd;
}

/* Exact layer modes under init's temporary zero umask. Linux mkdir keeps
 * sticky but ignores setuid/setgid, which still need chmod. */
static int mkdir_layer(const char *path, mode_t mode)
{
	if (mkdir(path, mode) < 0)
		return -1;
	return mode & 06000 ? chmod(path, mode) : 0;
}

/* Mount resolves existing targets without a stat per overlay. Only paths
 * hidden by the fresh /tmp need directory creation and a retry. */
static int overlay(const char *target, int lowerfd, const char *upper, const char *work)
{
	char opt[2 * PATH_MAX + 96];
	snprintf(opt, sizeof opt, "lowerdir=/proc/self/fd/%d,upperdir=%s,workdir=%s,userxattr", lowerfd,
		 upper, work);
	int r = mount("overlay", target, "overlay", 0, opt);
	if (r < 0 && errno == ENOENT) {
		char failed[PATH_MAX];
		if (mkdir_all(target, 0755, failed) < 0)
			return errf(errno, "overlay target %s: mkdir %s", target, failed);
		r = mount("overlay", target, "overlay", 0, opt);
	}
	int e = errno;
	if (r < 0) {
		char what[PATH_MAX + 32];
		snprintf(what, sizeof what, "mount overlay on %s", target);
		return mnterr(what, e);
	}
	return 0;
}

static void send_msg(int sock, char op, const char *s)
{
	st_buf b = {0};
	st_buf_putc(&b, op);
	sb_put_str(&b, s);
	sb_send(sock, b.p, b.n, NULL, 0);
	st_buf_free(&b);
}

/* ======================================================== sandbox init */

/* What the init of one sandbox mounts. */
struct init_args {
	const char *project;
	const char *tree;   /* env: the tree inside R */
	const char *id_dir; /* env: its identity layer */
	char size[24];
};

/* Go ensureDir: p a directory with mode (created with its parents when
 * missing); an existing one is changed only when force is set and its
 * mode differs, so the root's upper layer gets no needless copy-up. */
static int ensure_dir(const char *p, mode_t mode, bool force)
{
	struct stat st;
	char parent[PATH_MAX], failed[PATH_MAX];
	if (stat(p, &st) == 0) {
		if (!force || (st.st_mode & 07777) == mode)
			return 0;
		if (chmod(p, mode) < 0)
			return errf(errno, "%s", p);
		return 0;
	}
	dir_of(p, parent);
	if (mkdir_all(parent, 0755, failed) < 0)
		return errf(errno, "%s: mkdir %s", p, failed);
	if (mkdir(p, 0700) < 0 || chmod(p, mode) < 0)
		return errf(errno, "%s", p);
	return 0;
}

/* r/dev (spec/env.md 8.2 step 4): the six nodes bound from the template, a
 * private devpts, the standard symlinks and dev/shm. */
static int mount_dev(const char *r)
{
	char dev[64], p[PATH_MAX], src[64];
	snprintf(dev, sizeof dev, "%s/dev", r);
	if (ensure_dir(dev, 0755, false) < 0)
		return -1;
	for (size_t i = 0; i < ST_ARRAY_LEN(dev_nodes); i++) {
		snprintf(src, sizeof src, "/.sting/dev/%s", dev_nodes[i]);
		snprintf(p, sizeof p, "%s/%s", dev, dev_nodes[i]);
		if (bind_file(src, p) < 0)
			return -1;
	}
	snprintf(p, sizeof p, "%s/pts", dev);
	if (ensure_dir(p, 0755, false) < 0)
		return -1;
	if (mount("devpts", p, "devpts", MS_NOSUID | MS_NOEXEC, "newinstance,ptmxmode=0666,mode=0620") < 0)
		return mnterr("mount devpts", errno);
	static const char *const links[][2] = {{"ptmx", "pts/ptmx"},
					       {"fd", "/proc/self/fd"},
					       {"stdin", "/proc/self/fd/0"},
					       {"stdout", "/proc/self/fd/1"},
					       {"stderr", "/proc/self/fd/2"}};
	for (size_t i = 0; i < ST_ARRAY_LEN(links); i++) {
		snprintf(p, sizeof p, "%s/%s", dev, links[i][0]);
		if (symlink(links[i][1], p) < 0 && errno != EEXIST)
			return errf(errno, "dev/%s", links[i][0]);
	}
	return 0;
}

/* Steps 1-6 of spec/env.md 8.2 in the init's mount namespace (a copy of
 * the template root R): the sandbox tmpfs, the root overlay over the
 * identity layer and the env tree, the project overlay at its real path,
 * /proc, /dev, the scratch directories, $HOME, the host paths, then
 * pivot_root into the root overlay. fds: the project's upper layer and
 * the root's upper layer. */
static int mount_env_layers(const struct init_args *a, int *fds, int *nf)
{
	const char *const r = SANDBOX_A "/r";
	const char *home = T.c->inside_home, *project = a->project;
	char opt[PATH_MAX + 128], p[PATH_MAX], failed[PATH_MAX];
	/* 1. */
	snprintf(opt, sizeof opt, "size=%s,mode=0755", a->size);
	if (mount("tmpfs", SANDBOX_A, "tmpfs", 0, opt) < 0)
		return mnterr("mount tmpfs", errno);
	static const char *const sub[] = {"u", "w", "pu", "pw", "r"};
	for (size_t i = 0; i < ST_ARRAY_LEN(sub); i++) {
		snprintf(p, sizeof p, SANDBOX_A "/%s", sub[i]);
		if (mkdir(p, 0755) < 0)
			return errf(errno, "tmpfs %s", sub[i]);
	}
	/* 2. */
	snprintf(opt, sizeof opt, "lowerdir=%s:%s,upperdir=" SANDBOX_A "/u,workdir=" SANDBOX_A "/w,userxattr",
		 a->id_dir, a->tree);
	if (mount("overlay", r, "overlay", 0, opt) < 0)
		return mnterr("mount overlay on /", errno);
	/* 3. The project is the template's bind at its real path; the overlay
	 * names it through a descriptor (paths may hold ',' or ':'). */
	mode_t lmode;
	int lowerfd = open_dir(project, &lmode, NULL);
	if (lowerfd < 0)
		return -1;
	int rc = -1;
	if (chmod(SANDBOX_A "/pu", lmode) < 0) {
		errf(errno, "chmod upper");
		goto out;
	}
	snprintf(p, sizeof p, "%s%s", r, project);
	if (mkdir_all(p, 0755, failed) < 0) {
		errf(errno, "mount point %s: mkdir %s", project, failed);
		goto out;
	}
	if (overlay(p, lowerfd, SANDBOX_A "/pu", SANDBOX_A "/pw") < 0)
		goto out;
	/* 4. */
	snprintf(p, sizeof p, "%s/proc", r);
	if (ensure_dir(p, 0555, false) < 0)
		goto out;
	if (mount("proc", p, "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL) < 0) {
		mnterr("mount proc", errno);
		goto out;
	}
	if (mount_dev(r) < 0)
		goto out;
	static const char *const scratch[] = {"/tmp", "/var/tmp", "/dev/shm"};
	for (size_t i = 0; i < ST_ARRAY_LEN(scratch); i++) {
		snprintf(p, sizeof p, "%s%s", r, scratch[i]);
		if (ensure_dir(p, 01777, true) < 0)
			goto out;
	}
	snprintf(p, sizeof p, "%s%s", r, home);
	struct stat st;
	if (lstat(p, &st) < 0) {
		int e = errno;
		char parent[PATH_MAX];
		dir_of(p, parent);
		if (e != ENOENT) {
			errf(e, "$HOME %s", home);
			goto out;
		}
		if (mkdir_all(parent, 0755, failed) < 0) {
			errf(errno, "$HOME %s: mkdir %s", home, failed);
			goto out;
		}
		if (mkdir(p, 0700) < 0 || chmod(p, 0700) < 0) {
			errf(errno, "$HOME %s", home);
			goto out;
		}
	}
	/* 5. */
	for (size_t i = 0; i < T.c->n_host_paths; i++) {
		const char *hp = T.c->host_paths[i];
		if (stat(hp, &st) < 0) {
			errf(errno, "host path %s", hp);
			goto out;
		}
		snprintf(p, sizeof p, "%s%s", r, hp);
		if (mount_point(p, S_ISDIR(st.st_mode)) < 0 || ro_bind(hp, p, true) < 0)
			goto out;
	}
	fds[0] = open_path(SANDBOX_A "/pu");
	if (fds[0] < 0) {
		errf(errno, "open upper");
		goto out;
	}
	fds[1] = open_path(SANDBOX_A "/u");
	if (fds[1] < 0) {
		errf(errno, "open root upper");
		close(fds[0]);
		goto out;
	}
	/* 6. pivot_root(".", ".") stacks the old root on the new one, so it
	 * can be detached without a directory in the root overlay. */
	if (chdir(r) < 0 || syscall(SYS_pivot_root, ".", ".") < 0 || umount2(".", MNT_DETACH) < 0 ||
	    chdir("/") < 0) {
		errf(errno, "pivot_root");
		close(fds[0]);
		close(fds[1]);
		goto out;
	}
	*nf = 2;
	rc = 0;
out:
	close(lowerfd);
	return rc;
}

/* Go mountScratch: the sandbox's single tmpfs on /tmp, the layer and
 * scratch directories in it, the scratch ones bound on /tmp, /var/tmp and
 * /dev/shm (1777, the latter two when they exist), which also hides the
 * tmpfs root. Returns an O_PATH descriptor of the tmpfs root. */
static int mount_scratch(const char *size, mode_t project_mode)
{
	static const char *const binds[][2] = {{"tmp", "/tmp"}, {"var-tmp", "/var/tmp"}, {"shm", "/dev/shm"}};
	bool use[3] = {true, is_dir("/var/tmp"), is_dir("/dev/shm")};
	char opt[64], p[PATH_MAX];
	snprintf(opt, sizeof opt, "mode=0700,size=%s", size);
	if (mount("tmpfs", "/tmp", "tmpfs", MS_NOSUID | MS_NODEV, opt) < 0)
		return mnterr("mount tmpfs", errno);
	int fd = open_path("/tmp");
	if (fd < 0)
		return errf(errno, "open tmpfs");
	static const char *const dirs[] = {"upper", "work", "home"};
	for (size_t i = 0; i < ST_ARRAY_LEN(dirs); i++) {
		snprintf(p, sizeof p, "/proc/self/fd/%d/%s", fd, dirs[i]);
		if (mkdir_layer(p, i == 0 ? project_mode : 0700) < 0) {
			errf(errno, "tmpfs %s", dirs[i]);
			close(fd);
			return -1;
		}
	}
	for (size_t i = 0; i < ST_ARRAY_LEN(binds); i++) {
		if (!use[i])
			continue;
		snprintf(p, sizeof p, "/proc/self/fd/%d/%s", fd, binds[i][0]);
		if (mkdir_layer(p, 01777) < 0) {
			errf(errno, "tmpfs %s", binds[i][0]);
			close(fd);
			return -1;
		}
		if (mount(p, binds[i][1], NULL, MS_BIND, NULL) < 0) {
			char what[64];
			snprintf(what, sizeof what, "bind scratch on %s", binds[i][1]);
			mnterr(what, errno);
			close(fd);
			return -1;
		}
	}
	return fd;
}

struct plan {
	char **v;
	size_t n, cap;
};

static void plan_add(struct plan *pl, const char *rel)
{
	if (pl->n == pl->cap)
		pl->v = st_xrealloc(pl->v, (pl->cap = pl->cap ? pl->cap * 2 : 32) * sizeof *pl->v);
	pl->v[pl->n++] = st_xstrndup(rel, strlen(rel));
}

/* Go homePlan's walk. */
static int home_walk(struct plan *pl, int homefd, const char *home, const char *lower, char **sub,
		     size_t nsub, const char *rel)
{
	int dfd = rel[0] ? openat(homefd, rel + 1, O_RDONLY | O_DIRECTORY | O_CLOEXEC)
			 : openat(homefd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	DIR *d = dfd < 0 ? NULL : fdopendir(dfd);
	if (!d) {
		int e = errno;
		if (dfd >= 0)
			close(dfd);
		return errf(e, "read %s%s", home, rel);
	}
	char **names = NULL;
	size_t nn = 0, ncap = 0;
	struct dirent *de;
	while ((errno = 0, de = readdir(d))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		if (nn == ncap)
			names = st_xrealloc(names, (ncap = ncap ? ncap * 2 : 32) * sizeof *names);
		names[nn++] = st_xstrndup(de->d_name, strlen(de->d_name));
	}
	int e = errno;
	closedir(d);
	if (e) {
		sb_strv_free(names, nn);
		return errf(e, "read %s%s", home, rel);
	}
	if (nn > 1)
		qsort(names, nn, sizeof *names, str_cmp);
	int rc = 0;
	for (size_t i = 0; rc == 0 && i < nn; i++) {
		char r[PATH_MAX], p[PATH_MAX];
		snprintf(r, sizeof r, "%s/%s", rel, names[i]);
		snprintf(p, sizeof p, "%s%s", home, r);
		struct stat st;
		if (fstatat(homefd, r + 1, &st, AT_SYMLINK_NOFOLLOW) < 0 || !S_ISDIR(st.st_mode) ||
		    !strcmp(p, lower))
			continue;
		bool mountp = bsearch(&(const char *){p}, sub, nsub, sizeof *sub, str_cmp) != NULL;
		bool inner = false;
		size_t pl_ = strlen(p);
		for (size_t j = 0; j < nsub && !inner; j++)
			inner = !strncmp(sub[j], p, pl_) && sub[j][pl_] == '/';
		if (mountp)
			continue;
		if (inner)
			rc = home_walk(pl, homefd, home, lower, sub, nsub, r);
		else
			plan_add(pl, r);
	}
	sb_strv_free(names, nn);
	return rc;
}

/* A discarded RAM overlay with flat upper/work directories named by the
 * private layer prefix. Removed entries are skipped before allocation. */
static int home_overlay(const char *layer, const char *target, const char *lower_path)
{
	mode_t mode;
	bool missing;
	int fd = open_dir(lower_path, &mode, &missing);
	if (fd < 0)
		return missing ? 0 : -1;
	char p[PATH_MAX], w[PATH_MAX];
	snprintf(p, sizeof p, "%s-upper", layer);
	snprintf(w, sizeof w, "%s-work", layer);
	const char *dirs[] = {p, w};
	for (size_t i = 0; i < ST_ARRAY_LEN(dirs); i++) {
		if (mkdir_layer(dirs[i], i == 0 ? mode : 0700) < 0) {
			errf(errno, "tmpfs %s", dirs[i]);
			close(fd);
			return -1;
		}
	}
	int rc = overlay(target, fd, p, w);
	close(fd);
	return rc;
}

struct home_worker {
	const struct plan *plan;
	const char *scratch, *home;
	int homefd;
	size_t first, stride;
	st_buf error;
};

static int mount_home_entry(const struct home_worker *w, size_t i)
{
	char layer[96], target[PATH_MAX], lp[PATH_MAX];
	snprintf(layer, sizeof layer, "%s/home/%zu", w->scratch, i);
	snprintf(target, sizeof target, "%s%s", w->home, w->plan->v[i]);
	snprintf(lp, sizeof lp, "/proc/self/fd/%d%s", w->homefd, w->plan->v[i]);
	return home_overlay(layer, target, lp);
}

static void *mount_home_worker(void *arg)
{
	struct home_worker *w = arg;
	st_buf saved = E;
	E = (st_buf){0};
	for (size_t i = w->first; i < w->plan->n; i += w->stride)
		if (mount_home_entry(w, i) < 0)
			break;
	/* Transfer ownership before the thread exits; TLS does not free buffers.
	 * Saving/restoring also isolates stripes run by the calling thread. */
	w->error = E;
	E = saved;
	return NULL;
}

/* The plan excludes submounts and its entries are disjoint. pthreads share
 * the init's mount namespace and descriptors; join them before mounting a
 * deeper project or returning to init's capability drop. */
static int mount_home_plan(const struct plan *pl, const char *scratch, const char *home, int homefd)
{
	if (!pl->n)
		return 0;
	enum { WORKERS = 16 };
	size_t limit = pl->n >= 128 ? 16 : pl->n >= 64 ? 8 : 4;
	size_t n = pl->n < limit ? pl->n : limit;
	struct home_worker w[WORKERS];
	for (size_t i = 0; i < n; i++)
		w[i] = (struct home_worker){pl, scratch, home, homefd, i, n, {0}};
	if (n == 1)
		return mount_home_entry(&w[0], 0);
	pthread_t th[WORKERS];
	bool started[WORKERS];
	for (size_t i = 1; i < n; i++)
		started[i] = pthread_create(&th[i], NULL, mount_home_worker, &w[i]) == 0;
	mount_home_worker(&w[0]);
	/* Resource limits may prevent a pthread: its stripe still runs, without
	 * losing plans or abandoning any successfully started worker. */
	for (size_t i = 1; i < n; i++)
		if (!started[i])
			mount_home_worker(&w[i]);
	for (size_t i = 1; i < n; i++)
		if (started[i])
			pthread_join(th[i], NULL);
	int rc = 0;
	for (size_t i = 0; i < n; i++) {
		if (w[i].error.n) {
			if (rc == 0)
				st_buf_reset(&E);
			else
				st_buf_putc(&E, '\n');
			st_buf_put(&E, w[i].error.p, w[i].error.n);
			rc = -1;
		}
		st_buf_free(&w[i].error);
	}
	return rc;
}

/* A host-mode sandbox (spec/protocol.md section 9; spec/env.md 8.6) in
 * the fresh mount namespace cloned from the template, where every
 * inherited mount is already read-only and the runtime directory covered:
 * a fresh /proc, the size-capped tmpfs on /tmp holding every layer and
 * bound on /tmp, /var/tmp and /dev/shm, discarded overlays over $HOME (or
 * its entries when submounts lie below it), and the project's overlay.
 * Overlays are stacked shallowest path first, lowerdir naming the real
 * directories through descriptors opened before any mount. fds: the
 * project's upper layer. */
static int mount_layers(const struct init_args *a, int *fds, int *nf)
{
	const char *lower = a->project, *home = T.c->home;
	mode_t lmode;
	int lowerfd = open_dir(lower, &lmode, NULL), homefd = -1, scratch = -1, rc = -1;
	struct plan pl = {0};
	char **sub = NULL, **inside = NULL;
	size_t nsub = 0, ninside = 0, nmt = 0;
	struct mnt *mt = NULL;
	if (lowerfd < 0)
		return -1;
	/* No commands run before init is ready. Restore this at every exit so
	 * sandboxed processes retain the caller's umask. */
	mode_t old_mask = umask(0);
	if (home[0] && strcmp(home, lower) != 0 && (homefd = open_dir(home, NULL, NULL)) < 0)
		goto out;
	mt = mount_table(&nmt);
	if (!mt) {
		errf(errno, "open /proc/self/mountinfo");
		goto out;
	}
	/* overlayfs refuses a lower directory with (locked) mounts below it. */
	ninside = points_below(mt, nmt, lower, &inside);
	if (ninside) {
		errf(0, "%s contains mount points (%s)", lower, inside[0]);
		goto out;
	}
	/* A /proc for the sandbox's PID namespace hides every host process;
	 * the kernel requires the flags locked on the existing /proc. */
	if (mount("proc", "/proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL) < 0) {
		mnterr("mount proc", errno);
		goto out;
	}
	if (homefd >= 0) {
		nsub = points_below(mt, nmt, home, &sub);
		if (!nsub)
			plan_add(&pl, "");
		else if (home_walk(&pl, homefd, home, lower, sub, nsub, "") < 0)
			goto out;
	}
	scratch = mount_scratch(a->size, lmode);
	if (scratch < 0)
		goto out;
	char sp[64], p[PATH_MAX], w[PATH_MAX];
	snprintf(sp, sizeof sp, "/proc/self/fd/%d", scratch);
	bool project_first = homefd < 0 || (!strncmp(home, lower, strlen(lower)) && home[strlen(lower)] == '/');
	for (int pass = 0; pass < 3; pass++) {
		bool proj = pass == (project_first ? 0 : 2);
		if (proj) {
			snprintf(p, sizeof p, "%s/upper", sp);
			snprintf(w, sizeof w, "%s/work", sp);
			if (overlay(lower, lowerfd, p, w) < 0)
				goto out;
		} else if (pass == 1 && homefd >= 0) {
			if (mount_home_plan(&pl, sp, home, homefd) < 0)
				goto out;
		}
	}
	snprintf(p, sizeof p, "%s/upper", sp);
	fds[0] = open_path(p);
	if (fds[0] < 0) {
		errf(errno, "open upper");
		goto out;
	}
	if (chdir("/") < 0) {
		errf(errno, "chdir /");
		close(fds[0]);
		goto out;
	}
	*nf = 1;
	rc = 0;
out:
	umask(old_mask);
	if (mt)
		free_table(mt, nmt);
	sb_strv_free(sub, nsub);
	sb_strv_free(inside, ninside);
	sb_strv_free(pl.v, pl.n);
	if (scratch >= 0)
		close(scratch);
	if (homefd >= 0)
		close(homefd);
	close(lowerfd);
	return rc;
}

/* ---- processes started by the init (Go initState.spawn) ---- */

/* A process started on request: its status descriptor gets its raw wait
 * status when init reaps it. */
struct proc {
	pid_t pid;
	int status_fd; /* -1: reaped silently (failed start) */
};

static struct proc *procs;
static size_t nprocs, capprocs;

/* Collects exited children (as PID 1 the namespace's orphans included)
 * and reports the ones started on request. Returns false once init has
 * no child left (ECHILD). */
static bool init_reap(int flags)
{
	for (;;) {
		int ws;
		pid_t pid = waitpid(-1, &ws, flags);
		if (pid < 0 && errno == EINTR)
			continue;
		if (pid < 0)
			return false;
		if (pid == 0)
			return true;
		for (size_t i = 0; i < nprocs; i++) {
			if (procs[i].pid != pid)
				continue;
			if (procs[i].status_fd >= 0) {
				ssize_t w = write(procs[i].status_fd, &ws, sizeof ws);
				(void)w;
				close(procs[i].status_fd);
			}
			procs[i] = procs[--nprocs];
			break;
		}
		flags = WNOHANG;
	}
}

/* Go proc.LookPath in the sandbox: name in each directory of the PATH of
 * envp, the first non-directory with an execute bit. */
static bool look_path(const char *name, char *const *envp, char out[PATH_MAX])
{
	const char *path = "";
	for (char *const *e = envp; *e; e++)
		if (!strncmp(*e, "PATH=", 5))
			path = *e + 5;
	for (const char *p = path;;) {
		const char *e = strchr(p, ':');
		size_t dl = e ? (size_t)(e - p) : strlen(p);
		if (dl + strlen(name) + 3 <= PATH_MAX) {
			if (dl == 0)
				snprintf(out, PATH_MAX, "./%s", name);
			else
				snprintf(out, PATH_MAX, "%.*s/%s", (int)dl, p, name);
			struct stat st;
			if (stat(out, &st) == 0 && !S_ISDIR(st.st_mode) && (st.st_mode & 0111))
				return true;
		}
		if (!e)
			return false;
		p = e + 1;
	}
}

/* The started process, a child of init: signals back to their defaults,
 * then setsid, its files at 0..n-1, the controlling terminal, the
 * directory, exec. A failure before exec reaches init as an errno on
 * errfd. It holds no capability (init dropped them all). */
static ST_NORETURN void exec_child(uint64_t flags, const char *dir, const char *path, char *const *argv,
				   char *const *envp, const int *files, int n, int errfd)
{
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = SIG_DFL;
	for (int s = 1; s < NSIG; s++)
		sigaction(s, &sa, NULL);
	sigset_t none;
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);
	prctl(PR_SET_PDEATHSIG, SIGKILL);
	int e = 0;
	if ((flags & SB_X_SETSID) && setsid() < 0)
		goto fail;
	/* Every source above the target range first, so placing files[i] at
	 * i never clobbers a later source. */
	int base = n > 3 ? n : 3, tmp[SB_MAX_FDS];
	errfd = fcntl(errfd, F_DUPFD_CLOEXEC, base);
	if (errfd < 0)
		_exit(127);
	for (int i = 0; i < n; i++) {
		tmp[i] = files[i] >= 0 ? fcntl(files[i], F_DUPFD_CLOEXEC, base) : -1;
		if (files[i] >= 0 && tmp[i] < 0)
			goto fail;
	}
	for (int i = 0; i < n; i++) {
		if (tmp[i] < 0)
			close(i);
		else if (dup2(tmp[i], i) < 0)
			goto fail;
	}
	syscall(SYS_close_range, (unsigned)base, ~0U, CLOSE_RANGE_CLOEXEC);
	if ((flags & SB_X_CTTY) && ioctl(0, TIOCSCTTY, 0) < 0)
		goto fail;
	if (chdir(dir) < 0)
		goto fail;
	execve(path, argv, envp);
fail:
	e = errno;
	ssize_t w = write(errfd, &e, sizeof e);
	(void)w;
	_exit(127);
}

static void spawn_err(int sock, const char *msg)
{
	send_msg(sock, SB_I_SPAWNERR, msg);
}

/* SB_I_SPAWN. Returns false when the connection is gone. */
static bool init_spawn(int sock, sb_dec *d, int *fds, int nfds)
{
	uint64_t flags = sb_get_u64(d);
	const char *dir = sb_get_str(d);
	size_t na = 0, ne = 0;
	const char **argv = sb_get_strs(d, &na);
	const char **envp = sb_get_strs(d, &ne);
	uint64_t nfiles = sb_get_u64(d), mask = sb_get_u64(d);
	int want = 1;
	for (uint64_t i = 0; nfiles <= 64 && i < nfiles; i++)
		want += (mask >> i) & 1;
	bool ok = true;
	if (d->err || !argv || !envp || na == 0 || nfiles > 64 || nfds != want) {
		spawn_err(sock, "sandbox: bad spawn request");
		goto out;
	}
	int files[SB_MAX_FDS];
	for (int i = 0, next = 1; i < (int)nfiles; i++)
		files[i] = (mask >> i) & 1 ? fds[next++] : -1;
	char found[PATH_MAX];
	const char *path = argv[0];
	if (!strchr(path, '/')) {
		if (!look_path(path, (char *const *)envp, found)) {
			st_buf m = {0};
			st_buf_printf(&m, "proc: %s: not found in PATH", path);
			spawn_err(sock, m.p);
			st_buf_free(&m);
			goto out;
		}
		path = found;
	}
	int ep[2];
	if (pipe2(ep, O_CLOEXEC) < 0) {
		errf(errno, "sandbox: spawn: pipe");
		spawn_err(sock, E.p);
		goto out;
	}
	pid_t pid = fork();
	if (pid == 0)
		exec_child(flags, dir, path, (char *const *)argv, (char *const *)envp, files, (int)nfiles, ep[1]);
	int fe = errno;
	close(ep[1]);
	int e = 0;
	ssize_t r = pid < 0 ? -1 : 0;
	if (pid > 0)
		do
			r = read(ep[0], &e, sizeof e);
		while (r < 0 && errno == EINTR);
	close(ep[0]);
	char t[128];
	if (pid < 0 || r == (ssize_t)sizeof e) {
		if (pid > 0)
			while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {
			}
		st_buf m = {0};
		st_buf_printf(&m, "%s: %s", argv[0], sb_errtext(pid < 0 ? fe : e, t));
		spawn_err(sock, m.p);
		st_buf_free(&m);
		goto out;
	}
	if (nprocs == capprocs) {
		capprocs = capprocs ? 2 * capprocs : 8;
		procs = st_xrealloc(procs, capprocs * sizeof *procs);
	}
	/* The child cannot have been reaped yet (init reaps only in its loop),
	 * so the pidfd refers to it even if it already exited. */
	int pidfd = (int)syscall(SYS_pidfd_open, pid, 0);
	if (pidfd < 0) {
		errf(errno, "sandbox: pidfd_open");
		kill(pid, SIGKILL);
		procs[nprocs++] = (struct proc){pid, -1};
		spawn_err(sock, E.p);
		goto out;
	}
	procs[nprocs++] = (struct proc){pid, fds[0]};
	fds[0] = -1;
	st_buf b = {0};
	st_buf_putc(&b, SB_I_PID);
	sb_put_u64(&b, (uint64_t)pid);
	ok = sb_send(sock, b.p, b.n, &pidfd, 1) == 0;
	st_buf_free(&b);
	close(pidfd);
	/* No reaping until Sting has resolved the child's pid through the
	 * pidfd (a reaped child no longer has one): Sting sends nothing else
	 * in between, so anything but the ack ends the connection. */
	if (ok) {
		st_buf ack = {0};
		int afds[SB_MAX_FDS], na_ = 0;
		ok = sb_recv(sock, &ack, afds, &na_, SB_MAX_FDS) == 1 && ack.n == 1 && ack.p[0] == SB_I_ACK;
		sb_close_fds(afds, na_);
		st_buf_free(&ack);
	}
out:
	sb_close_fds(fds, nfds);
	free(argv);
	free(envp);
	return ok;
}

/* The sandbox init (spec/env.md 8.2, 8.6): PID 1 of the sandbox's PID
 * namespace, forked by the template with its end of the init socket as
 * sock. */
static ST_NORETURN void init_main(int sock, const struct init_args *a)
{
	prctl(PR_SET_PDEATHSIG, SIGKILL);
	prctl(PR_SET_NAME, "sting-sandbox");
	if (sock != 3) {
		if (dup3(sock, 3, O_CLOEXEC) < 0)
			_exit(1);
		close(sock);
	}
	sock = 3;
	if (syscall(SYS_close_range, 4U, ~0U, 0U) < 0)
		for (int fd = 4; fd < 1024; fd++)
			close(fd);
	if (getpid() != 1) {
		send_msg(sock, SB_I_FAIL, "init is not pid 1 of a new pid namespace");
		_exit(1);
	}
	int fds[2] = {-1, -1}, nf = 0;
	int rc = T.c->env ? mount_env_layers(a, fds, &nf) : mount_layers(a, fds, &nf);
	if (rc == 0) {
		/* Init holds the namespace's capabilities only to mount. Its
		 * children copy its credentials: sandbox processes can never
		 * unmount the overlay to reach the disk, nor gain privileges
		 * through exec. */
		const char *what = "drop capabilities";
		if (sb_drop_caps(&what) < 0)
			rc = errf(errno, "%s", what);
		else if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0)
			rc = errf(errno, "prctl(PR_SET_NO_NEW_PRIVS)");
	}
	if (rc < 0) {
		send_msg(sock, SB_I_FAIL, E.p ? E.p : "");
		_exit(1);
	}
	/* SIGCHLD arrives on a signalfd (blocked here; children unblock). The
	 * template ignores it (its inits are reaped by the kernel): back to
	 * the default, or the kernel would reap init's children too. */
	struct sigaction dfl = {.sa_handler = SIG_DFL};
	sigaction(SIGCHLD, &dfl, NULL);
	sigset_t chld;
	sigemptyset(&chld);
	sigaddset(&chld, SIGCHLD);
	sigprocmask(SIG_BLOCK, &chld, NULL);
	int sfd = signalfd(-1, &chld, SFD_CLOEXEC | SFD_NONBLOCK);
	if (sfd < 0) {
		errf(errno, "signalfd");
		send_msg(sock, SB_I_FAIL, E.p);
		_exit(1);
	}
	char op = SB_I_READY;
	if (sb_send(sock, &op, 1, fds, nf) < 0)
		_exit(1);
	sb_close_fds(fds, nf);
	st_buf m = {0};
	int rf[SB_MAX_FDS], nrf;
	for (;;) {
		struct pollfd p[2] = {{sock, POLLIN, 0}, {sfd, POLLIN, 0}};
		if (poll(p, 2, -1) < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (p[1].revents) {
			struct signalfd_siginfo si;
			while (read(sfd, &si, sizeof si) > 0) {
			}
			init_reap(WNOHANG);
		}
		if (!p[0].revents)
			continue;
		int r = sb_recv(sock, &m, rf, &nrf, SB_MAX_FDS);
		if (r <= 0 || m.n == 0 || m.p[0] == SB_I_SHUTDOWN) {
			if (r > 0)
				sb_close_fds(rf, nrf);
			break;
		}
		sb_dec d = {m.p + 1, m.n - 1, false};
		if (m.p[0] == SB_I_SPAWN) {
			if (!init_spawn(sock, &d, rf, nrf))
				break;
		} else {
			sb_close_fds(rf, nrf);
		}
	}
	/* Shutdown: kill(-1) from PID 1 reaches every other process of the
	 * namespace, whatever its session or parent; everything orphaned
	 * re-parents to init, so ECHILD means the namespace is empty. */
	do
		kill(-1, SIGKILL);
	while (init_reap(0));
	_exit(0);
}

/* ===================================================== template process */

/* Reads what the identity layer copies from the host (spec/env.md 8.3)
 * while the host is still visible. */
static void read_host_files(void)
{
	T.have_hosts = read_file("/etc/hosts", &T.hosts) == 0;
	T.have_resol = read_file("/etc/resolv.conf", &T.resol) == 0;
	const char *home = T.c->home;
	if (!home[0])
		return;
	for (size_t i = 0; i < T.c->n_home_files; i++) {
		const char *f = T.c->home_files[i];
		char p[PATH_MAX];
		snprintf(p, sizeof p, "%s/%s", home, f);
		struct stat st;
		if (stat(p, &st) < 0 || !S_ISREG(st.st_mode))
			continue;
		st_buf data = {0};
		if (read_file(p, &data) < 0) {
			st_buf_free(&data);
			continue;
		}
		T.files = st_xrealloc(T.files, (T.nfiles + 1) * sizeof *T.files);
		T.files[T.nfiles++] = (struct hfile){st_xstrndup(f, strlen(f)), data, st.st_mode & 07777};
	}
}

/* Waits for Sting's SB_T_CGROUP and enters the scope's D/template when
 * asked; reason gets why limits are unavailable. */
static int cgroup_step(int ctl, st_buf *reason)
{
	st_buf m = {0};
	int r = sb_recv(ctl, &m, NULL, NULL, 0);
	bool ok = r == 1 && m.n >= 2 && m.p[0] == SB_T_CGROUP;
	bool use = ok && m.p[1] == 1;
	st_buf_free(&m);
	if (!ok)
		return errf(0, "malformed control message");
	if (!use)
		return 0;
	st_cgroup_tree *t = st_cgroup_open(getpid());
	int rc = t ? st_cgroup_enter_template(t) : -1;
	if (rc < 0)
		st_buf_puts(reason, st_errmsg());
	st_cgroup_close(t);
	return 0;
}

/* Go readOnlyHost: every mount read-only, then write access restored on
 * the mounts at or under /proc, /sys and /dev that had it (device nodes,
 * PTYs and /proc stay usable). mount_setattr leaves locked flags alone. */
static int read_only_host(const struct mnt *mt, size_t n)
{
	if (sb_mount_setattr("/", AT_RECURSIVE, SB_MOUNT_ATTR_RDONLY, 0) < 0)
		return setattr_err("make mounts read-only", errno);
	for (size_t i = 0; i < n; i++) {
		const char *p = mt[i].at;
		if (!mt[i].rw || !(sb_under(p, "/proc") || sb_under(p, "/sys") || sb_under(p, "/dev")))
			continue;
		if (sb_mount_setattr(p, AT_NO_AUTOMOUNT | AT_SYMLINK_NOFOLLOW, 0, SB_MOUNT_ATTR_RDONLY) < 0) {
			if (errno == ENOENT || errno == EACCES)
				continue; /* not reachable by path, so not by sandbox processes either */
			return errf(errno, "keep %s writable", p);
		}
	}
	return 0;
}

/* spec/env.md 8.6: every inherited mount read-only once, an empty tmpfs
 * over $XDG_RUNTIME_DIR, the host root kept. */
static int setup_host(int ctl, st_buf *reason)
{
	if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) < 0)
		return mnterr("make mounts private", errno);
	size_t n;
	struct mnt *mt = mount_table(&n);
	if (!mt)
		return errf(errno, "open /proc/self/mountinfo");
	int rc = read_only_host(mt, n);
	free_table(mt, n);
	if (rc < 0)
		return -1;
	const char *dir = T.c->runtime_dir[0] ? T.c->runtime_dir : "/tmp";
	if (mount("tmpfs", dir, "tmpfs", MS_NOSUID | MS_NODEV, "mode=0700,size=1m") < 0) {
		char what[PATH_MAX + 32];
		snprintf(what, sizeof what, "mount tmpfs on %s", dir);
		return mnterr(what, errno);
	}
	if (probe(dir) < 0)
		return -1;
	if (!T.c->runtime_dir[0])
		umount2(dir, MNT_DETACH);
	return cgroup_step(ctl, reason);
}

/* The mount plan of spec/env.md 8.1. */
static int setup_env(int ctl, st_buf *reason)
{
	const char *R = T.c->root_dir;
	char p[PATH_MAX];
	T.ns_host = open("/proc/self/ns/mnt", O_RDONLY | O_CLOEXEC);
	if (T.ns_host < 0)
		return errf(errno, "open /proc/self/ns/mnt");
	if (unshare(CLONE_NEWNS) < 0)
		return errf(errno, "unshare mount namespace");
	T.ns_root = open("/proc/self/ns/mnt", O_RDONLY | O_CLOEXEC);
	if (T.ns_root < 0)
		return errf(errno, "open /proc/self/ns/mnt");
	/* 1. */
	if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) < 0)
		return mnterr("make mounts private", errno);
	read_host_files();
	/* 2. */
	if (mount("tmpfs", R, "tmpfs", 0, "mode=0755,size=" TEMPLATE_ROOT_SIZE) < 0) {
		snprintf(p, sizeof p, "mount tmpfs on %s", R);
		return mnterr(p, errno);
	}
	/* 3. */
	static const char *const dirs[] = {"/.sting", "/.sting/id", "/.sting/dev", "/.sting/a", "/.sting/old", "/proc"};
	for (size_t i = 0; i < ST_ARRAY_LEN(dirs); i++) {
		snprintf(p, sizeof p, "%s%s", R, dirs[i]);
		if (mkdir(p, 0755) < 0)
			return errf(errno, "mkdir %s", p);
	}
	const char *tiers[][2] = {{T.c->ram_tier, "/.sting/ram"}, {T.c->disk_tier, "/.sting/disk"}};
	for (size_t i = 0; i < 2; i++) {
		if (!tiers[i][0][0])
			continue;
		snprintf(p, sizeof p, "%s%s", R, tiers[i][1]);
		if (mkdir(p, 0755) < 0)
			return errf(errno, "mkdir %s", p);
		if (ro_bind(tiers[i][0], p, false) < 0)
			return -1;
	}
	for (size_t i = 0; i < ST_ARRAY_LEN(dev_nodes); i++) {
		char src[32];
		snprintf(src, sizeof src, "/dev/%s", dev_nodes[i]);
		snprintf(p, sizeof p, "%s/.sting/dev/%s", R, dev_nodes[i]);
		if (bind_file(src, p) < 0)
			return -1;
	}
	snprintf(p, sizeof p, "%s/proc", R);
	if (mount("/proc", p, NULL, MS_BIND | MS_REC, NULL) < 0)
		return mnterr("bind /proc", errno);
	for (size_t i = 0; i < T.c->n_host_paths; i++) {
		const char *hp = T.c->host_paths[i];
		struct stat st;
		if (stat(hp, &st) < 0)
			return errf(0, "env.host_paths: %s: no such file or directory", hp);
		snprintf(p, sizeof p, "%s%s", R, hp);
		if (mount_point(p, S_ISDIR(st.st_mode)) < 0 || ro_bind(hp, p, true) < 0)
			return -1;
	}
	/* 4. */
	snprintf(p, sizeof p, "%s" SANDBOX_A, R);
	if (probe(p) < 0)
		return -1;
	if (cgroup_step(ctl, reason) < 0)
		return -1;
	/* 5. */
	char old[PATH_MAX];
	snprintf(old, sizeof old, "%s/.sting/old", R);
	if (chdir(R) < 0 || syscall(SYS_pivot_root, R, old) < 0 || chdir("/") < 0 ||
	    umount2("/.sting/old", MNT_DETACH) < 0)
		return errf(errno, "pivot_root");
	return 0;
}

/* Binds a project directory at its real path in R (spec/env.md 8.1 step
 * 3, on demand): cloned (open_tree, non-recursive) in the namespace with
 * the host's view and moved into R's. */
static int bind_project(const char *project)
{
	for (size_t i = 0; i < T.nbound; i++)
		if (!strcmp(T.bound[i], project))
			return 0;
	char what[PATH_MAX + 16], failed[PATH_MAX];
	snprintf(what, sizeof what, "bind %s", project);
	if (setns(T.ns_host, CLONE_NEWNS) < 0)
		return errf(errno, "setns");
	int fd = (int)syscall(SYS_open_tree, AT_FDCWD, project, OPEN_TREE_CLONE_ | O_CLOEXEC);
	int e = errno;
	if (setns(T.ns_root, CLONE_NEWNS) < 0 || chdir("/") < 0)
		_exit(1); /* cannot go back to R: the template is unusable */
	if (fd < 0)
		return mnterr(what, e);
	int rc = 0;
	if (mkdir_all(project, 0755, failed) < 0)
		rc = errf(errno, "mount point %s: mkdir %s", project, failed);
	else if (syscall(SYS_move_mount, fd, "", AT_FDCWD, project, MOVE_MOUNT_F_EMPTY_PATH_) < 0)
		rc = mnterr(what, errno);
	close(fd);
	if (rc == 0) {
		T.bound = st_xrealloc(T.bound, (T.nbound + 1) * sizeof *T.bound);
		T.bound[T.nbound++] = st_xstrndup(project, strlen(project));
	}
	return rc;
}

static mode_t mode_of(const char *p, mode_t def)
{
	struct stat st;
	return stat(p, &st) == 0 ? st.st_mode & 07777 : def;
}

/* Creates rel's missing directories in the identity layer dir with the
 * modes the tree gives them (overlayfs takes a directory's attributes
 * from its topmost layer); new ones are 0755, $HOME and below 0700. */
static int id_mkdirs(const char *dir, const char *tree, const char *rel)
{
	if (!rel[0] || !strcmp(rel, "."))
		return 0;
	const char *home = T.c->inside_home + 1;
	char cur[PATH_MAX] = "";
	size_t cl = 0;
	for (const char *s = rel; *s;) {
		const char *e = strchr(s, '/');
		size_t n = e ? (size_t)(e - s) : strlen(s);
		if (n) {
			if (cl + n + 2 > sizeof cur)
				return errf(ENAMETOOLONG, "mkdir %s", rel);
			if (cl)
				cur[cl++] = '/';
			memcpy(cur + cl, s, n);
			cl += n;
			cur[cl] = '\0';
			char p[2 * PATH_MAX + 2], tp[2 * PATH_MAX + 2];
			snprintf(p, sizeof p, "%s/%s", dir, cur);
			struct stat st;
			if (lstat(p, &st) < 0) {
				snprintf(tp, sizeof tp, "%s/%s", tree, cur);
				mode_t mode = mode_of(tp, sb_under(cur, home) ? 0700 : 0755);
				if (mkdir(p, 0700) < 0 || chmod(p, mode) < 0)
					return errf(errno, "mkdir %s", p);
			}
		}
		s += n;
		if (*s == '/')
			s++;
	}
	return 0;
}

static int id_put(const char *dir, const char *tree, const char *rel, const char *data, size_t n, mode_t mode)
{
	char parent[PATH_MAX], p[PATH_MAX];
	snprintf(parent, sizeof parent, "%s", rel);
	char *s = strrchr(parent, '/');
	if (s)
		*s = '\0';
	else
		parent[0] = '\0';
	if (id_mkdirs(dir, tree, parent) < 0)
		return -1;
	snprintf(p, sizeof p, "%s/%s", dir, rel);
	int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return errf(errno, "open %s", p);
	int w = write_all(fd, data, n);
	int e = errno;
	close(fd);
	if (w < 0)
		return errf(e, "write %s", p);
	if (chmod(p, mode) < 0)
		return errf(errno, "chmod %s", p);
	return 0;
}

/* Go addEntry: line appended to a passwd/group file unless an entry with
 * that name or id exists. */
static void add_entry(st_buf *file, const char *name, unsigned id, const char *line)
{
	char want[16];
	snprintf(want, sizeof want, "%u", id);
	size_t nl = strlen(name), wl = strlen(want);
	for (size_t i = 0; i < file->n;) {
		const char *l = file->p + i;
		const char *e = memchr(l, '\n', file->n - i);
		size_t len = e ? (size_t)(e - l) : file->n - i;
		const char *c1 = memchr(l, ':', len);
		size_t f0 = c1 ? (size_t)(c1 - l) : len;
		if (f0 == nl && !memcmp(l, name, nl))
			return;
		if (c1) {
			const char *f1 = c1 + 1, *end = l + len;
			const char *c2 = memchr(f1, ':', (size_t)(end - f1));
			if (c2) {
				const char *f2 = c2 + 1;
				const char *c3 = memchr(f2, ':', (size_t)(end - f2));
				size_t l2 = c3 ? (size_t)(c3 - f2) : (size_t)(end - f2);
				if (l2 == wl && !memcmp(f2, want, wl))
					return;
			}
		}
		i += len + 1;
	}
	if (file->n && file->p[file->n - 1] != '\n')
		st_buf_putc(file, '\n');
	st_buf_puts(file, line);
}

static int write_identity(const char *dir, const char *tree)
{
	if (mkdir(dir, 0755) < 0)
		return errf(errno, "mkdir %s", dir);
	if (T.have_hosts && id_put(dir, tree, "etc/hosts", T.hosts.p ? T.hosts.p : "", T.hosts.n, 0644) < 0)
		return -1;
	if (T.have_resol && id_put(dir, tree, "etc/resolv.conf", T.resol.p ? T.resol.p : "", T.resol.n, 0644) < 0)
		return -1;
	const struct sb_tmpl_conf *c = T.c;
	char p[PATH_MAX];
	if (c->self) {
		st_buf f = {0}, line = {0};
		snprintf(p, sizeof p, "%s/etc/passwd", tree);
		read_file(p, &f);
		st_buf_printf(&line, "%s:x:%u:%u:%s:%s:/bin/bash\n", c->name, (unsigned)c->uid, (unsigned)c->gid,
			      c->name, c->inside_home);
		add_entry(&f, c->name, (unsigned)c->uid, line.p);
		int rc = id_put(dir, tree, "etc/passwd", f.p ? f.p : "", f.n, mode_of(p, 0644));
		st_buf_reset(&f);
		st_buf_reset(&line);
		if (rc == 0) {
			snprintf(p, sizeof p, "%s/etc/group", tree);
			read_file(p, &f);
			st_buf_printf(&line, "%s:x:%u:\n", c->group, (unsigned)c->gid);
			add_entry(&f, c->group, (unsigned)c->gid, line.p);
			rc = id_put(dir, tree, "etc/group", f.p ? f.p : "", f.n, mode_of(p, 0644));
		}
		st_buf_free(&f);
		st_buf_free(&line);
		if (rc < 0)
			return -1;
	}
	if (T.nfiles) {
		const char *home = c->inside_home + 1;
		if (id_mkdirs(dir, tree, home) < 0)
			return -1;
		for (size_t i = 0; i < T.nfiles; i++) {
			snprintf(p, sizeof p, "%s/%s", home, T.files[i].rel);
			if (id_put(dir, tree, p, T.files[i].data.p ? T.files[i].data.p : "", T.files[i].data.n,
				   T.files[i].mode) < 0)
				return -1;
		}
	}
	return 0;
}

/* The identity layer of an env (spec/env.md 8.3), made once; dir gets its
 * path. */
static int identity(const char *env_id, const char *tree, char dir[PATH_MAX])
{
	if (!env_id[0] || strpbrk(env_id, "/."))
		return errf(0, "bad env id \"%s\"", env_id);
	snprintf(dir, PATH_MAX, IDENTITY_DIRS "/%s", env_id);
	for (size_t i = 0; i < T.nids; i++)
		if (!strcmp(T.ids[i], env_id))
			return 0;
	remove_all(dir);
	if (write_identity(dir, tree) < 0) {
		remove_all(dir);
		st_buf msg = {0};
		st_buf_printf(&msg, "identity layer: %s", E.p);
		st_buf_free(&E);
		E = msg;
		return -1;
	}
	T.ids = st_xrealloc(T.ids, (T.nids + 1) * sizeof *T.ids);
	T.ids[T.nids++] = st_xstrndup(env_id, strlen(env_id));
	return 0;
}

/* Forgets the inits that have exited. */
static void prune(void)
{
	size_t k = 0;
	for (size_t i = 0; i < T.nkids; i++) {
		struct pollfd p = {T.kids[i].pidfd, POLLIN, 0};
		if (poll(&p, 1, 0) == 1) {
			close(T.kids[i].pidfd);
			continue;
		}
		T.kids[k++] = T.kids[i];
	}
	T.nkids = k;
}

/* SB_T_NEW: a sandbox init (spec/env.md 8.2) with new mount and PID
 * namespaces (and network for no-network sandboxes), in its cgroup
 * leaf. */
static void do_new(int ctl, sb_dec *d, int *fds, int nfds)
{
	const char *project = sb_get_str(d), *tree = sb_get_str(d), *env_id = sb_get_str(d);
	bool no_net = sb_get_u64(d) == 1;
	uint64_t size = sb_get_u64(d);
	bool leaf = sb_get_u64(d) == 1;
	if (d->err || nfds != (leaf ? 1 : 0) || !project[0]) {
		sb_close_fds(fds, nfds);
		send_msg(ctl, SB_T_ERR, "malformed control message");
		return;
	}
	int leaffd = leaf ? fds[0] : -1;
	struct init_args a = {project, tree, NULL, ""};
	snprintf(a.size, sizeof a.size, "%llu", (unsigned long long)size);
	char id[PATH_MAX];
	if (T.c->env && (bind_project(project) < 0 || identity(env_id, tree, id) < 0)) {
		sb_close_fds(fds, nfds);
		send_msg(ctl, SB_T_ERR, E.p);
		return;
	}
	a.id_dir = id;
	int sv[2];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) < 0) {
		errf(errno, "socketpair");
		sb_close_fds(fds, nfds);
		send_msg(ctl, SB_T_ERR, E.p);
		return;
	}
	prune();
	int pidfd = -1;
	struct sb_clone_args ca = {
		.flags = CLONE_NEWNS | CLONE_NEWPID | (no_net ? CLONE_NEWNET : 0) | CLONE_PIDFD |
			 (leaf ? CLONE_INTO_CGROUP : 0),
		.pidfd = (uint64_t)(uintptr_t)&pidfd,
		.exit_signal = SIGCHLD,
		.cgroup = leaf ? (uint64_t)leaffd : 0,
	};
	long pid = syscall(SYS_clone3, &ca, sizeof ca);
	if (pid == 0) {
		close(sv[0]);
		init_main(sv[1], &a);
	}
	int e = errno;
	close(sv[1]);
	if (leaf)
		close(leaffd); /* the init and its children are in the leaf */
	if (pid < 0) {
		close(sv[0]);
		errf(e, "start the sandbox init");
		send_msg(ctl, SB_T_ERR, E.p);
		return;
	}
	if (T.nkids == T.capkids) {
		T.capkids = T.capkids ? 2 * T.capkids : 8;
		T.kids = st_xrealloc(T.kids, T.capkids * sizeof *T.kids);
	}
	T.kids[T.nkids++] = (struct kid){(pid_t)pid, pidfd};
	st_buf b = {0};
	st_buf_putc(&b, SB_T_SPAWNED);
	sb_put_u64(&b, (uint64_t)pid);
	int out[2] = {sv[0], pidfd};
	sb_send(ctl, b.p, b.n, out, 2);
	st_buf_free(&b);
	close(sv[0]);
}

/* Kills every init (and with it its PID namespace); the inits'
 * PR_SET_PDEATHSIG does the same if the template dies. */
static void kill_all(void)
{
	for (size_t i = 0; i < T.nkids; i++)
		syscall(SYS_pidfd_send_signal, T.kids[i].pidfd, SIGKILL, NULL, 0);
}

ST_NORETURN void sb_template_main(const struct sb_tmpl_conf *c, int ctl)
{
	ctl = sb_isolate_fds(ctl);
	/* Terminal signals for the caller's process group must not end the
	 * template; inits are reaped by the kernel. */
	sb_helper_signals();
	struct sigaction ign = {.sa_handler = SIG_IGN};
	sigaction(SIGCHLD, &ign, NULL);
	prctl(PR_SET_NAME, "sting-template");
	T.c = c;
	T.ns_host = T.ns_root = -1;
	uid_t inside = c->uid;
	gid_t inside_g = c->gid;
	if (c->env && !c->self)
		inside = 0, inside_g = 0;
	if (unshare(CLONE_NEWUSER | CLONE_NEWNS) < 0 || sb_map_self(c->uid, c->gid, inside, inside_g) < 0) {
		st_buf b = {0};
		st_buf_putc(&b, SB_T_USERNS);
		sb_put_u64(&b, (uint64_t)errno);
		sb_send(ctl, b.p, b.n, NULL, 0);
		_exit(1);
	}
	/* The new credentials made the process non-dumpable; Sting reads its
	 * sandboxes through /proc/<init>/root. */
	prctl(PR_SET_DUMPABLE, 1, 0, 0, 0);
	st_buf reason = {0};
	int rc = c->env ? setup_env(ctl, &reason) : setup_host(ctl, &reason);
	st_buf b = {0};
	st_buf_putc(&b, rc < 0 ? SB_T_FAIL : SB_T_READY);
	sb_put_str(&b, rc < 0 ? E.p : reason.p);
	if (sb_send(ctl, b.p, b.n, NULL, 0) < 0 || rc < 0)
		_exit(1);
	st_buf m = {0};
	int fds[SB_MAX_FDS], nfds;
	for (;;) {
		int r = sb_recv(ctl, &m, fds, &nfds, SB_MAX_FDS);
		if (r <= 0 || m.n == 0) {
			if (r > 0)
				sb_close_fds(fds, nfds);
			break;
		}
		sb_dec d = {m.p + 1, m.n - 1, false};
		if (m.p[0] == SB_T_NEW)
			do_new(ctl, &d, fds, nfds);
		else
			sb_close_fds(fds, nfds);
	}
	kill_all();
	_exit(0);
}
