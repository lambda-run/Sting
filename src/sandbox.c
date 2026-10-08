/* sandbox.c - rootless RAM overlay sandboxes (spec/protocol.md section 9).
 *
 * One sandbox = one init process: PID 1 of new user, mount and PID (and,
 * with no_net, network) namespaces, cloned by a short-lived helper of
 * sting and re-executed as `sting __sandbox-init <lower> <size>` with the
 * control socket on fd 3. sting writes its uid/gid maps (caller's ids
 * mapped to themselves, setgroups denied first) before init may exec. init
 * then, inside its namespaces (init_mounts):
 *   - makes every inherited mount read-only (except /proc, /sys, /dev),
 *   - mounts one size-capped tmpfs holding every writable layer: the
 *     project upper/work, discarded $HOME layers, fresh /tmp, /var/tmp,
 *     /dev/shm and an empty $XDG_RUNTIME_DIR (bind mounts of subdirs),
 *   - mounts overlay(lowerdir=<project>, upper, work, userxattr) over the
 *     project and over $HOME, so both keep their real paths while every
 *     write lands in RAM,
 *   - mounts a fresh /proc for its PID namespace,
 *   - drops every capability, sets no_new_privs, sends "ok" plus an fd of
 *     the tmpfs root to sting (SCM_RIGHTS) and waits for the control socket
 *     to close.
 * Layer paths are given as /proc/self/fd/N, so no path is ever escaped
 * inside mount options; lower fds are opened inside the new mount
 * namespace (overlay clones the lower mount and refuses one owned by
 * another namespace).
 *
 * Spawning does not go through init: sting forks a helper that joins
 * init's namespaces with setns(pidfd, ...) ("atomically moves the calling
 * thread into one or more of the same namespaces as the thread referred to
 * by fd", man-pages setns.2) and clones the target with CLONE_PARENT ("the
 * parent of the new child will be the same as that of the calling
 * process", clone.2). The target is born in the sandbox PID namespace yet
 * is an ordinary child of sting (waitable, pidfd-watchable, exact exit
 * status, inherited fds). Before exec it drops every capability and sets
 * PR_SET_NO_NEW_PRIVS.
 *
 * Destroy: SIGKILL to init (and the control socket closes). Killing PID 1
 * of a PID namespace kills every process in it (pid_namespaces(7)); the
 * tmpfs and overlays vanish with the mount namespace once sting has closed
 * its tmpfs root fd. If sting dies, the socket closes the same way.
 *
 * Diff walks upper/ through the tmpfs root fd sting holds (no access to the
 * sandbox's mount namespace needed). Whiteouts are character devices 0/0;
 * opaque directories carry the xattr "overlay.opaque" = "y", which with the
 * userxattr mount option lives in the "user." namespace
 * (reference/todo/docs/git.kernel.org/Documentation__filesystems__overlayfs.rst:147-156,
 * :882-884).
 */
#include "sting/sandbox.h"
#include "sting/config.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <linux/capability.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <time.h>
#include <unistd.h>

#include <poll.h>

#include "cmd.h"

extern char **environ;

#ifndef CLOSE_RANGE_CLOEXEC
#define CLOSE_RANGE_CLOEXEC (1U << 2)
#endif

/* mount_setattr(2) bits (values from <linux/mount.h>, which clashes with
 * glibc's <sys/mount.h>): struct mount_attr, MOUNT_ATTR_RDONLY 0x1. */
struct st_mount_attr {
	uint64_t attr_set, attr_clr, propagation, userns_fd;
};
#define ST_MOUNT_ATTR_RDONLY 0x1

#define CTL_FD 3               /* control socket in the init process */
#define READY_TIMEOUT_MS 10000 /* init must finish its mounts within this */
#define MAX_SPAWN_FDS 64

struct st_sandbox {
	char *lower; /* absolute, resolved */
	pid_t init;  /* in sting's PID namespace */
	int pidfd;   /* init's pidfd: setns target and kill handle */
	int ctl;     /* control socket; closing it shuts init down */
	int root;    /* tmpfs root holding every writable layer */
	bool no_net; /* spawned processes also join init's network namespace */
};

/* ---------------------------------------------------------------- utils */

static int write_file(const char *path, const char *s)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	size_t n = strlen(s);
	ssize_t w = write(fd, s, n);
	int e = errno;
	close(fd);
	if (w != (ssize_t)n) {
		errno = w < 0 ? e : EIO;
		return -1;
	}
	return 0;
}

/* pct percent of MemAvailable, the tmpfs cap when no byte size is given
 * (spec section 9, sandbox.size in spec/config.md). */
static int64_t mem_share(int pct)
{
	FILE *f = fopen("/proc/meminfo", "re");
	if (!f) {
		st_seterr("sandbox: /proc/meminfo: %s", strerror(errno));
		return -1;
	}
	char line[256];
	long long kb = -1;
	while (fgets(line, sizeof line, f))
		if (sscanf(line, "MemAvailable: %lld kB", &kb) == 1)
			break;
	fclose(f);
	if (kb <= 0) {
		st_seterr("sandbox: MemAvailable missing from /proc/meminfo");
		return -1;
	}
	return (int64_t)kb * 1024 / 100 * pct; /* Go: kb*1024/100*N */
}

static ssize_t read_full(int fd, void *p, size_t n)
{
	size_t got = 0;
	while (got < n) {
		ssize_t r = read(fd, (char *)p + got, n - got);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0)
			return -1;
		if (r == 0)
			break;
		got += (size_t)r;
	}
	return (ssize_t)got;
}

static void reap(pid_t pid)
{
	while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {
	}
}

/* ------------------------------------------------------------- creation */

/* Keep the namespace's capabilities across the init execve. A process gets
 * every capability in the user namespace it creates, but execve as a
 * non-root uid recomputes the sets and drops them; ambient capabilities
 * survive (capabilities(7), "Ambient capability set"). Mounting overlay
 * needs more than CAP_SYS_ADMIN (it creates and works in a mode-0 work
 * directory with the mounter's credentials). Async-signal-safe. */
static int keep_caps(void)
{
	struct __user_cap_header_struct h = {_LINUX_CAPABILITY_VERSION_3, 0};
	struct __user_cap_data_struct d[2];
	if (syscall(SYS_capget, &h, d) < 0)
		return -1;
	d[0].inheritable = d[0].permitted;
	d[1].inheritable = d[1].permitted;
	if (syscall(SYS_capset, &h, d) < 0)
		return -1;
	for (int cap = 0; cap < 64; cap++)
		if (d[cap / 32].permitted & (1u << (cap % 32)))
			prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_RAISE, cap, 0, 0);
	return prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_IS_SET, CAP_SYS_ADMIN, 0, 0) == 1 ? 0 : -1;
}

/* init after mounting: overlay keeps the mounter's credentials, so init
 * itself needs no capability any more. */
static void drop_caps(void)
{
	prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
	prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0);
	struct __user_cap_header_struct h = {_LINUX_CAPABILITY_VERSION_3, 0};
	struct __user_cap_data_struct d[2];
	memset(d, 0, sizeof d);
	syscall(SYS_capset, &h, d);
}

/* Message from init: "ok" with the tmpfs root fd, or "error: ...". */
static int recv_ready(int sock, int *fd_out)
{
	struct pollfd p = {sock, POLLIN, 0};
	int r;
	do
		r = poll(&p, 1, READY_TIMEOUT_MS);
	while (r < 0 && errno == EINTR);
	if (r == 0) {
		st_seterr("sandbox: init did not report within %d ms", READY_TIMEOUT_MS);
		return -1;
	}
	char msg[512];
	union {
		struct cmsghdr h;
		char b[CMSG_SPACE(sizeof(int))];
	} cbuf;
	struct iovec iov = {msg, sizeof msg - 1};
	struct msghdr mh = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = cbuf.b,
			    .msg_controllen = sizeof cbuf.b};
	ssize_t n;
	do
		n = recvmsg(sock, &mh, MSG_CMSG_CLOEXEC);
	while (n < 0 && errno == EINTR);
	if (n <= 0) {
		st_seterr("sandbox: init exited before reporting");
		return -1;
	}
	msg[n] = '\0';
	int fd = -1;
	struct cmsghdr *c = CMSG_FIRSTHDR(&mh);
	if (c && c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
		memcpy(&fd, CMSG_DATA(c), sizeof fd);
	if (strcmp(msg, "ok") != 0 || fd < 0) {
		if (fd >= 0)
			close(fd);
		st_seterr("sandbox: %s", msg);
		return -1;
	}
	*fd_out = fd;
	return 0;
}

/* Unprivileged maps: one line mapping our own euid/egid, setgroups denied
 * before gid_map (user_namespaces(7), "Defining user and group ID
 * mappings"). */
static int write_maps(pid_t pid)
{
	char path[64], map[64];
	snprintf(path, sizeof path, "/proc/%d/setgroups", (int)pid);
	if (write_file(path, "deny") < 0) {
		st_seterr("sandbox: writing setgroups: %s", strerror(errno));
		return -1;
	}
	snprintf(path, sizeof path, "/proc/%d/uid_map", (int)pid);
	snprintf(map, sizeof map, "%u %u 1", (unsigned)geteuid(), (unsigned)geteuid());
	if (write_file(path, map) < 0) {
		st_seterr("sandbox: writing uid_map: %s", strerror(errno));
		return -1;
	}
	snprintf(path, sizeof path, "/proc/%d/gid_map", (int)pid);
	snprintf(map, sizeof map, "%u %u 1", (unsigned)getegid(), (unsigned)getegid());
	if (write_file(path, map) < 0) {
		st_seterr("sandbox: writing gid_map: %s", strerror(errno));
		return -1;
	}
	return 0;
}

st_sandbox *st_sandbox_new(const char *lower, const st_sandbox_opts *opts)
{
	int64_t size_bytes = opts ? opts->size_bytes : 0;
	int pct = opts && opts->size_percent ? opts->size_percent : 50;
	bool no_net = opts && opts->no_net;
	char *abs = realpath(lower, NULL);
	if (!abs) {
		st_seterr("sandbox: %s: %s", lower, strerror(errno));
		return NULL;
	}
	struct stat st;
	char exe[PATH_MAX];
	ssize_t en = -1;
	if (stat(abs, &st) < 0 || !S_ISDIR(st.st_mode))
		st_seterr("sandbox: %s: not a directory", abs);
	else if (!strcmp(abs, "/"))
		st_seterr("sandbox: cannot overlay the root directory");
	else if (size_bytes < 0 || pct < 1 || pct > 100)
		st_seterr("sandbox: invalid size");
	else if (size_bytes == 0 && (size_bytes = mem_share(pct)) < 0) {
		/* st_err set */
	} else if ((en = readlink("/proc/self/exe", exe, sizeof exe - 1)) < 0)
		st_seterr("sandbox: /proc/self/exe: %s", strerror(errno));
	if (en < 0) {
		free(abs);
		return NULL;
	}
	exe[en] = '\0';
	char size_arg[32];
	snprintf(size_arg, sizeof size_arg, "%lld", (long long)size_bytes);
	char *argv[] = {"sting", "__sandbox-init", abs, size_arg, NULL};
	int flags = CLONE_NEWUSER | CLONE_NEWNS | CLONE_NEWPID | (no_net ? CLONE_NEWNET : 0);

	int sv[2], pp[2];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) < 0) {
		st_seterr("sandbox: socketpair: %s", strerror(errno));
		free(abs);
		return NULL;
	}
	if (pipe2(pp, O_CLOEXEC) < 0) {
		st_seterr("sandbox: pipe: %s", strerror(errno));
		close(sv[0]);
		close(sv[1]);
		free(abs);
		return NULL;
	}
	/* A short-lived helper clones init, so init is not sting's child: as
	 * PID 1 its exit waits until sting has reaped the sandboxed children
	 * (which are sting's), and sting must never block on that. */
	pid_t helper = fork();
	if (helper == 0) {
		/* Only async-signal-safe calls: sting may have other threads. */
		long pid = syscall(SYS_clone, flags | SIGCHLD, 0, 0, 0, 0);
		if (pid == 0) {
			if (sv[1] == CTL_FD)
				fcntl(CTL_FD, F_SETFD, 0);
			else
				dup2(sv[1], CTL_FD);
			char go;
			if (read(CTL_FD, &go, 1) != 1)
				_exit(1);
			if (keep_caps() < 0) {
				static const char c[] =
					"error: cannot keep namespace capabilities for sandbox init";
				send(CTL_FD, c, sizeof c - 1, MSG_NOSIGNAL);
				_exit(127);
			}
			execve(exe, argv, environ);
			static const char m[] = "error: cannot re-execute sting as sandbox init";
			send(CTL_FD, m, sizeof m - 1, MSG_NOSIGNAL);
			_exit(127);
		}
		int rec[2] = {(int)pid, pid < 0 ? errno : 0};
		ssize_t w = write(pp[1], rec, sizeof rec);
		_exit(w == (ssize_t)sizeof rec ? 0 : 1);
	}
	close(sv[1]);
	close(pp[1]);
	int ctl = sv[0];
	int rec[2] = {-1, helper < 0 ? errno : EIO};
	if (helper > 0) {
		read_full(pp[0], rec, sizeof rec);
		reap(helper);
	}
	close(pp[0]);
	if (rec[0] < 0) {
		st_seterr("sandbox: cannot create user+mount+pid%s namespaces (clone: %s); "
			  "unprivileged user namespaces are unavailable on this host (check "
			  "kernel.unprivileged_userns_clone, user.max_user_namespaces, "
			  "kernel.apparmor_restrict_unprivileged_userns)",
			  no_net ? "+net" : "", strerror(rec[1]));
		close(ctl);
		free(abs);
		return NULL;
	}
	pid_t pid = rec[0];
	int pidfd = (int)syscall(SYS_pidfd_open, pid, 0);
	int fd = -1;
	int bad = -1;
	if (pidfd < 0)
		st_seterr("sandbox: pidfd_open: %s", strerror(errno));
	else if (write_maps(pid) < 0) {
		/* st_err set */
	} else if (send(ctl, "g", 1, MSG_NOSIGNAL) != 1)
		st_seterr("sandbox: init vanished before start: %s", strerror(errno));
	else
		bad = recv_ready(ctl, &fd);
	if (bad) {
		if (pidfd >= 0) {
			syscall(SYS_pidfd_send_signal, pidfd, SIGKILL, NULL, 0);
			close(pidfd);
		} else {
			kill(pid, SIGKILL);
		}
		close(ctl);
		free(abs);
		return NULL;
	}
	st_sandbox *sb = st_xcalloc(1, sizeof *sb);
	*sb = (st_sandbox){abs, pid, pidfd, ctl, fd, no_net};
	return sb;
}

const char *st_sandbox_lower(const st_sandbox *sb)
{
	return sb->lower;
}

pid_t st_sandbox_init_pid(const st_sandbox *sb)
{
	return sb->init;
}

int st_sandbox_supported(void)
{
	static int state; /* 0 unknown, 1 yes, -1 no */
	static char why[512];
	if (!state) {
		char dir[] = "/tmp/sting-probe-XXXXXX";
		const char *tmp = getenv("TMPDIR");
		char path[PATH_MAX];
		snprintf(path, sizeof path, "%s/sting-probe-XXXXXX", tmp && tmp[0] ? tmp : "/tmp");
		char *d = mkdtemp(path);
		if (!d)
			d = mkdtemp(dir);
		if (!d) {
			snprintf(why, sizeof why, "sandbox: %s", strerror(errno));
			state = -1;
		} else {
			st_sandbox_opts o = {.size_bytes = 1 << 20};
			st_sandbox *sb = st_sandbox_new(d, &o);
			state = sb ? 1 : -1;
			if (!sb)
				snprintf(why, sizeof why, "%s", st_errmsg());
			st_sandbox_free(sb);
			rmdir(d);
		}
	}
	if (state < 0) {
		st_seterr("%s", why);
		return -1;
	}
	return 0;
}

/* Killing PID 1 of the sandbox kills every process in its PID namespace
 * (pid_namespaces(7)); the tmpfs and overlays go with the last reference
 * to the mount namespace. Never blocks: init is not sting's child. */
void st_sandbox_free(st_sandbox *sb)
{
	if (!sb)
		return;
	syscall(SYS_pidfd_send_signal, sb->pidfd, SIGKILL, NULL, 0);
	close(sb->ctl);
	close(sb->pidfd);
	close(sb->root);
	free(sb->lower);
	free(sb);
}

/* ----------------------------------------------------------------- init */

static void init_report(const char *fmt, const char *arg)
{
	char msg[512];
	int n = snprintf(msg, sizeof msg, fmt, arg, strerror(errno));
	if (n > (int)sizeof msg - 1)
		n = (int)sizeof msg - 1;
	send(CTL_FD, msg, (size_t)n, MSG_NOSIGNAL);
}

/* path is dir or below it. */
static bool within(const char *path, const char *dir)
{
	size_t n = strlen(dir);
	if (n == 1 && dir[0] == '/')
		return path[0] == '/';
	return !strncmp(path, dir, n) && (path[n] == '\0' || path[n] == '/');
}

struct mnt {
	char *at; /* mount point */
	bool rw;  /* per-mount option "rw" */
};

/* Mounts of the namespace as it is now (mountinfo fields 5 and 6, octal
 * escapes decoded), in mount order. */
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
		char *save, *tok = strtok_r(line, " ", &save);
		for (int i = 1; tok && i < 5; i++)
			tok = strtok_r(NULL, " ", &save);
		char *opts = tok ? strtok_r(NULL, " ", &save) : NULL;
		if (!opts)
			continue;
		char *o = tok;
		for (const char *s = tok; *s; s++) {
			if (s[0] == '\\' && s[1] >= '0' && s[1] <= '3' && s[2] >= '0' && s[2] <= '7' &&
			    s[3] >= '0' && s[3] <= '7') {
				*o++ = (char)((s[1] - '0') << 6 | (s[2] - '0') << 3 | (s[3] - '0'));
				s += 3;
			} else {
				*o++ = *s;
			}
		}
		*o = '\0';
		if (n == cap) {
			cap = cap ? cap * 2 : 64;
			v = st_xrealloc(v, cap * sizeof *v);
		}
		v[n++] = (struct mnt){st_xstrndup(tok, strlen(tok)), !strncmp(opts, "rw", 2) &&
									 (opts[2] == ',' || !opts[2])};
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

/* Every mount becomes read-only (mount_setattr(2), AT_RECURSIVE from /),
 * then /proc, /sys, /dev and the mounts below them get their writability
 * back when they had it. */
static int remount_readonly(const struct mnt *m, size_t n)
{
	struct st_mount_attr ro = {.attr_set = ST_MOUNT_ATTR_RDONLY};
	if (syscall(SYS_mount_setattr, AT_FDCWD, "/", AT_RECURSIVE, &ro, sizeof ro) < 0) {
		init_report("error: making the host filesystems read-only%s (mount_setattr needs "
			    "Linux >= 5.12): %s",
			    "");
		return -1;
	}
	struct st_mount_attr rw = {.attr_clr = ST_MOUNT_ATTR_RDONLY};
	for (size_t i = 0; i < n; i++) {
		if (!m[i].rw ||
		    !(within(m[i].at, "/proc") || within(m[i].at, "/sys") || within(m[i].at, "/dev")))
			continue;
		if (syscall(SYS_mount_setattr, AT_FDCWD, m[i].at, 0, &rw, sizeof rw) < 0 &&
		    errno != EACCES && errno != ENOENT && errno != EPERM) {
			init_report("error: restoring writability of %s: %s", m[i].at);
			return -1;
		}
	}
	return 0;
}

/* mkdir -p for a mount point that a fresh tmpfs may have hidden. */
static int ensure_dir(const char *path)
{
	char p[PATH_MAX];
	size_t n = strlen(path);
	if (n >= sizeof p) {
		errno = ENAMETOOLONG;
		return -1;
	}
	memcpy(p, path, n + 1);
	for (size_t i = 1; i <= n; i++) {
		if (p[i] != '/' && p[i] != '\0')
			continue;
		char c = p[i];
		p[i] = '\0';
		struct stat st;
		if (stat(p, &st) < 0 && (errno != ENOENT || mkdir(p, 0755) < 0))
			return -1;
		p[i] = c;
	}
	return 0;
}

static int mount_overlay(int lfd, int root, const char *layer, const char *target)
{
	char opt[256];
	snprintf(opt, sizeof opt,
		 "lowerdir=/proc/self/fd/%d,upperdir=/proc/self/fd/%d/%s/upper,"
		 "workdir=/proc/self/fd/%d/%s/work,userxattr",
		 lfd, root, layer, root, layer);
	if (ensure_dir(target) < 0 || mount("overlay", target, "overlay", MS_NOSUID | MS_NODEV, opt) < 0) {
		init_report("error: mounting overlayfs (userxattr: needs Linux >= 5.11) over %s: %s",
			    target);
		return -1;
	}
	return 0;
}

/* A mount point strictly below path (outside the project, which gets its
 * own overlay): such a mount is locked in a user namespace, and overlayfs
 * refuses a lower directory with locked mounts below it. */
static bool has_mounts_below(const struct mnt *mt, size_t n, const char *path, const char *lower)
{
	for (size_t i = 0; i < n; i++)
		if (within(mt[i].at, path) && strcmp(mt[i].at, path) != 0 && !within(mt[i].at, lower))
			return true;
	return false;
}

static bool is_mount_point(const struct mnt *mt, size_t n, const char *path)
{
	for (size_t i = 0; i < n; i++)
		if (!strcmp(mt[i].at, path))
			return true;
	return false;
}

struct home_ctx {
	const struct mnt *mt;
	size_t nmt;
	const char *lower;
	int root;
	int layers;
};

/* Discarded overlay over the host directory dfd at path; where mounts sit
 * below path, overlay each directory entry instead, descending only into
 * directories that contain mounts. Plain files and symlinks directly in
 * such directories, and the mounts themselves, stay read-only. */
static int overlay_home(struct home_ctx *c, int dfd, const char *path)
{
	if (!strcmp(path, c->lower))
		return 0; /* the project overlay covers it */
	if (!has_mounts_below(c->mt, c->nmt, path, c->lower)) {
		char layer[32], up[48], work[48];
		int n = c->layers++;
		snprintf(layer, sizeof layer, "home/%d", n);
		snprintf(up, sizeof up, "home/%d/upper", n);
		snprintf(work, sizeof work, "home/%d/work", n);
		struct stat st;
		if (fstat(dfd, &st) < 0 || mkdirat(c->root, layer, 0700) < 0 ||
		    mkdirat(c->root, up, 0700) < 0 || fchmodat(c->root, up, st.st_mode & 07777, 0) < 0 ||
		    mkdirat(c->root, work, 0700) < 0) {
			init_report("error: preparing the overlay for %s: %s", path);
			return -1;
		}
		return mount_overlay(dfd, c->root, layer, path);
	}
	int rd = openat(dfd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	DIR *d = rd < 0 ? NULL : fdopendir(rd);
	if (!d) {
		if (rd >= 0)
			close(rd);
		return 0; /* unreadable: stays read-only */
	}
	int rc = 0;
	struct dirent *de;
	while (rc == 0 && (de = readdir(d))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		char child[PATH_MAX];
		if (snprintf(child, sizeof child, "%s/%s", path, de->d_name) >= (int)sizeof child)
			continue;
		struct stat st;
		if (is_mount_point(c->mt, c->nmt, child) ||
		    fstatat(dirfd(d), de->d_name, &st, AT_SYMLINK_NOFOLLOW) < 0 || !S_ISDIR(st.st_mode))
			continue;
		int cfd = openat(dirfd(d), de->d_name, O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (cfd < 0)
			continue;
		rc = overlay_home(c, cfd, child);
		close(cfd);
	}
	closedir(d);
	return rc;
}

/* Inside the new mount namespace (spec section 9): everything read-only
 * but the project overlay, discarded $HOME overlays and fresh /tmp,
 * /var/tmp and /dev/shm. One size-capped tmpfs holds every writable layer,
 * so the cap bounds the sandbox's whole RAM use. Returns the tmpfs root fd
 * (its "proj/upper" is what Diff and Apply see) or -1 after reporting. */
static int init_mounts(const char *lower, long long size)
{
	/* No mount event may propagate back to the host. */
	if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) < 0) {
		init_report("error: making mounts private%s: %s", "");
		return -1;
	}
	size_t nmt = 0;
	struct mnt *mt = mount_table(&nmt);
	if (!mt) {
		init_report("error: reading /proc/self/mountinfo%s: %s", "");
		return -1;
	}
	int rc = -1, root = -1, lfd = -1, hfd = -1;
	char *home = NULL;
	const char *inner = NULL; /* bytewise-first mount point below the project */
	for (size_t i = 0; i < nmt; i++)
		if (within(mt[i].at, lower) && strcmp(mt[i].at, lower) != 0 &&
		    (!inner || strcmp(mt[i].at, inner) < 0))
			inner = mt[i].at;
	if (inner) {
		char msg[512];
		int n = snprintf(msg, sizeof msg, "%s contains mount points (%s)", lower, inner);
		send(CTL_FD, msg, n < (int)sizeof msg ? (size_t)n : sizeof msg - 1, MSG_NOSIGNAL);
		goto out;
	}
	if (remount_readonly(mt, nmt) < 0)
		goto out;
	/* The lower fds are opened inside this namespace: overlay clones the
	 * lower mount and refuses one owned by another namespace. */
	lfd = open(lower, O_PATH | O_DIRECTORY | O_CLOEXEC);
	struct stat ls;
	if (lfd < 0 || fstat(lfd, &ls) < 0) {
		init_report("error: %s: %s", lower);
		goto out;
	}
	/* $HOME gets discarded overlays unless it is the project itself or
	 * unusable; writes to a missing $HOME fail read-only. */
	const char *henv = getenv("HOME");
	home = henv && henv[0] == '/' ? realpath(henv, NULL) : NULL;
	struct stat hs;
	if (home && (!strcmp(home, "/") || !strcmp(home, lower) || stat(home, &hs) < 0 ||
		     !S_ISDIR(hs.st_mode) ||
		     (hfd = open(home, O_PATH | O_DIRECTORY | O_CLOEXEC)) < 0)) {
		free(home);
		home = NULL;
	}
	char opt[64];
	snprintf(opt, sizeof opt, "size=%lld,mode=0700", size);
	if (mount("tmpfs", lower, "tmpfs", MS_NOSUID | MS_NODEV, opt) < 0) {
		init_report("error: mounting tmpfs over %s: %s", lower);
		goto out;
	}
	root = open(lower, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	static const char *const dirs[] = {"proj", "proj/upper", "proj/work", "home",
					   "tmp", "vartmp", "shm"};
	for (size_t i = 0; root >= 0 && i < ST_ARRAY_LEN(dirs); i++) {
		if (mkdirat(root, dirs[i], 0700) < 0) {
			init_report("error: preparing the sandbox tmpfs%s: %s", "");
			goto out;
		}
	}
	if (root < 0 || fchmodat(root, "proj/upper", ls.st_mode & 07777, 0) < 0 ||
	    fchmodat(root, "tmp", 01777, 0) < 0 || fchmodat(root, "vartmp", 01777, 0) < 0 ||
	    fchmodat(root, "shm", 01777, 0) < 0) {
		init_report("error: preparing the sandbox tmpfs%s: %s", "");
		goto out;
	}
	/* An empty runtime dir hides the session socket, ssh/gpg agents and
	 * D-Bus (spec section 9, Containment). Looked up before the fresh
	 * scratch mounts, which may hide it (then it is re-created empty). */
	char rundir[PATH_MAX];
	const char *xdg = getenv("XDG_RUNTIME_DIR");
	if (xdg && xdg[0] == '/')
		snprintf(rundir, sizeof rundir, "%s", xdg);
	else
		snprintf(rundir, sizeof rundir, "/run/user/%u", (unsigned)getuid());
	struct stat rs;
	bool have_run = stat(rundir, &rs) == 0 && S_ISDIR(rs.st_mode);
	static const char *const scratch[][2] = {{"tmp", "/tmp"}, {"vartmp", "/var/tmp"},
						 {"shm", "/dev/shm"}};
	for (size_t i = 0; i < ST_ARRAY_LEN(scratch); i++) {
		struct stat st;
		if (lstat(scratch[i][1], &st) < 0 || !S_ISDIR(st.st_mode))
			continue; /* absent, or a symlink to one of the others */
		char src[64];
		snprintf(src, sizeof src, "/proc/self/fd/%d/%s", root, scratch[i][0]);
		if (mount(src, scratch[i][1], NULL, MS_BIND, NULL) < 0) {
			init_report("error: mounting a fresh %s: %s", scratch[i][1]);
			goto out;
		}
	}
	/* $HOME overlays first unless $HOME lies inside the project. */
	bool home_first = home && !within(home, lower);
	if (!home_first && mount_overlay(lfd, root, "proj", lower) < 0)
		goto out;
	struct home_ctx hc = {mt, nmt, lower, root, 0};
	if (home && overlay_home(&hc, hfd, home) < 0)
		goto out;
	if (home_first && mount_overlay(lfd, root, "proj", lower) < 0)
		goto out;
	/* The runtime dir cover comes after every overlay, so no $HOME or
	 * project overlay can stack on top of it and show the real one. */
	if (have_run) {
		char src[64];
		snprintf(src, sizeof src, "/proc/self/fd/%d/run", root);
		if (mkdirat(root, "run", 0700) < 0 || ensure_dir(rundir) < 0 ||
		    mount(src, rundir, NULL, MS_BIND, NULL) < 0) {
			init_report("error: hiding the runtime directory %s: %s", rundir);
			goto out;
		}
	}
	/* A /proc for the sandbox PID namespace: host processes disappear. */
	if (mount("proc", "/proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL) < 0) {
		init_report("error: mounting /proc for the sandbox PID namespace%s: %s", "");
		goto out;
	}
	rc = root;
out:
	free_table(mt, nmt);
	free(home);
	if (lfd >= 0)
		close(lfd);
	if (hfd >= 0)
		close(hfd);
	if (rc < 0 && root >= 0)
		close(root);
	return rc;
}

int st_sandbox_init_main(int argc, char **argv)
{
	if (argc != 3) {
		fprintf(stderr, "sting __sandbox-init: internal command, started by sting itself\n");
		return 2;
	}
	setsid(); /* off the terminal: Ctrl-C must not reach init */
	char *end;
	long long size = strtoll(argv[2], &end, 10);
	if (*end || size <= 0) {
		errno = EINVAL;
		init_report("error: bad size %s: %s", argv[2]);
		_exit(1);
	}
	int root = init_mounts(argv[1], size);
	if (root < 0)
		_exit(1);
	drop_caps();
	char ok[] = "ok";
	union {
		struct cmsghdr h;
		char b[CMSG_SPACE(sizeof(int))];
	} cbuf;
	memset(&cbuf, 0, sizeof cbuf);
	struct iovec iov = {ok, 2};
	struct msghdr mh = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = cbuf.b,
			    .msg_controllen = sizeof cbuf.b};
	struct cmsghdr *c = CMSG_FIRSTHDR(&mh);
	c->cmsg_level = SOL_SOCKET;
	c->cmsg_type = SCM_RIGHTS;
	c->cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(c), &root, sizeof root);
	if (sendmsg(CTL_FD, &mh, MSG_NOSIGNAL) < 0)
		_exit(1);
	close(root);
	/* sting sends nothing after start: any return (EOF) is shutdown.
	 * Exiting as PID 1 kills every process in the namespace. */
	char b;
	while (recv(CTL_FD, &b, 1, 0) < 0 && errno == EINTR) {
	}
	_exit(0);
}

/* ---------------------------------------------------------------- spawn */

enum { STAGE_PID, STAGE_SETNS, STAGE_CLONE, STAGE_PRIVS, STAGE_SETSID, STAGE_FDS, STAGE_CTTY,
       STAGE_CHDIR, STAGE_EXEC };

static const char *const stage_names[] = {"pid", "joining the sandbox namespaces", "clone",
					  "dropping privileges", "setsid", "setting up fds",
					  "TIOCSCTTY", "chdir", "exec"};

static ST_NORETURN void fail(int fd, int stage)
{
	int rec[2] = {stage, errno};
	ssize_t w = write(fd, rec, sizeof rec);
	(void)w;
	_exit(127);
}

/* No capability and no way to gain one: no_new_privs, ambient set
 * cleared, effective/permitted/inheritable zeroed. Async-signal-safe. */
static int drop_privs(void)
{
	struct __user_cap_header_struct h = {_LINUX_CAPABILITY_VERSION_3, 0};
	struct __user_cap_data_struct d[2];
	memset(d, 0, sizeof d);
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0 ||
	    prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0) < 0 ||
	    syscall(SYS_capset, &h, d) < 0)
		return -1;
	return 0;
}

/* The sandboxed process, already inside every sandbox namespace;
 * async-signal-safe calls only. Never returns. */
static ST_NORETURN void child_exec(char *const argv[], char *const envp[], const char *dir,
				   const int *fds, int n_fds, bool new_session, bool ctty,
				   const char *path, int errfd)
{
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = SIG_DFL;
	for (int s = 1; s < NSIG; s++)
		sigaction(s, &sa, NULL);
	sigset_t none;
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);
	if (drop_privs() < 0)
		fail(errfd, STAGE_PRIVS);
	if (new_session && setsid() < 0)
		fail(errfd, STAGE_SETSID);
	/* Move every source fd above the target range first, so placing
	 * fds[i] at i can never clobber a later source. */
	int base = n_fds > 3 ? n_fds : 3;
	int tmp[MAX_SPAWN_FDS];
	errfd = fcntl(errfd, F_DUPFD_CLOEXEC, base);
	for (int i = 0; i < n_fds; i++) {
		tmp[i] = fds[i] >= 0 ? fcntl(fds[i], F_DUPFD_CLOEXEC, base) : -1;
		if (fds[i] >= 0 && tmp[i] < 0)
			fail(errfd, STAGE_FDS);
	}
	for (int i = 0; i < n_fds; i++) {
		if (tmp[i] < 0)
			close(i);
		else if (dup2(tmp[i], i) < 0)
			fail(errfd, STAGE_FDS);
	}
	syscall(SYS_close_range, (unsigned)base, ~0U, CLOSE_RANGE_CLOEXEC);
	if (ctty && ioctl(0, TIOCSCTTY, 0) < 0)
		fail(errfd, STAGE_CTTY);
	if (chdir(dir) < 0)
		fail(errfd, STAGE_CHDIR);
	if (strchr(argv[0], '/')) {
		execve(argv[0], argv, envp);
		fail(errfd, STAGE_EXEC);
	}
	/* PATH search as execvp(3) does it, with stack buffers only. */
	int err = ENOENT;
	size_t alen = strlen(argv[0]);
	for (const char *p = path;; p++) {
		const char *e = strchr(p, ':');
		size_t dl = e ? (size_t)(e - p) : strlen(p);
		char buf[PATH_MAX];
		if (dl + alen + 3 <= sizeof buf) {
			if (dl == 0)
				buf[dl++] = '.';
			else
				memcpy(buf, p, dl);
			buf[dl] = '/';
			memcpy(buf + dl + 1, argv[0], alen + 1);
			execve(buf, argv, envp);
			if (errno == EACCES)
				err = EACCES;
			else if (errno != ENOENT && errno != ENOTDIR) {
				err = errno;
				break;
			}
		}
		if (!e)
			break;
		p = e;
	}
	errno = err;
	fail(errfd, STAGE_EXEC);
}

pid_t st_sandbox_spawn(void *ud, char *const argv[], char *const envp[], const char *dir,
		       const int *fds, int n_fds, bool new_session, bool ctty)
{
	st_sandbox *sb = ud;
	if (!argv || !argv[0] || !argv[0][0]) {
		st_seterr("sandbox spawn: empty argv");
		return -1;
	}
	if (n_fds < 0 || n_fds > MAX_SPAWN_FDS) {
		st_seterr("sandbox spawn: %d fds (max %d)", n_fds, MAX_SPAWN_FDS);
		return -1;
	}
	if (!envp)
		envp = environ;
	const char *path = "/usr/local/bin:/usr/bin:/bin";
	for (char *const *e = envp; *e; e++)
		if (!strncmp(*e, "PATH=", 5))
			path = *e + 5;
	const char *cwd = dir && dir[0] ? dir : sb->lower;
	/* pp: the helper reports the pid (or its failure); ep: the target
	 * reports a failure before exec, or closes it by exec'ing. */
	int pp[2], ep[2];
	if (pipe2(pp, O_CLOEXEC) < 0) {
		st_seterr("sandbox spawn: pipe: %s", strerror(errno));
		return -1;
	}
	if (pipe2(ep, O_CLOEXEC) < 0) {
		st_seterr("sandbox spawn: pipe: %s", strerror(errno));
		close(pp[0]);
		close(pp[1]);
		return -1;
	}
	int ns = CLONE_NEWUSER | CLONE_NEWNS | CLONE_NEWPID | (sb->no_net ? CLONE_NEWNET : 0);
	pid_t helper = fork();
	if (helper == 0) {
		/* setns(CLONE_NEWPID) only affects children: the helper clones
		 * the target into the sandbox PID namespace, with CLONE_PARENT so
		 * that sting (not the helper) is its parent. */
		close(ep[0]);
		if (setns(sb->pidfd, ns) < 0)
			fail(pp[1], STAGE_SETNS);
		long pid = syscall(SYS_clone, CLONE_PARENT, 0, 0, 0, 0);
		if (pid == 0)
			child_exec(argv, envp, cwd, fds, n_fds, new_session, ctty, path, ep[1]);
		if (pid < 0)
			fail(pp[1], STAGE_CLONE);
		int rec[2] = {STAGE_PID, (int)pid};
		ssize_t w = write(pp[1], rec, sizeof rec);
		_exit(w == (ssize_t)sizeof rec ? 0 : 1);
	}
	close(pp[1]);
	close(ep[1]);
	if (helper < 0) {
		st_seterr("sandbox spawn: fork: %s", strerror(errno));
		close(pp[0]);
		close(ep[0]);
		return -1;
	}
	int rec[2] = {STAGE_SETNS, EIO};
	ssize_t n = read_full(pp[0], rec, sizeof rec);
	close(pp[0]);
	reap(helper);
	if (n == (ssize_t)sizeof rec && rec[0] == STAGE_PID) {
		pid_t pid = rec[1];
		n = read_full(ep[0], rec, sizeof rec);
		close(ep[0]);
		if (n == 0)
			return pid; /* EOF: exec succeeded (close-on-exec) */
		reap(pid);
	} else {
		close(ep[0]);
	}
	if (n != (ssize_t)sizeof rec || rec[0] < 0 || rec[0] > STAGE_EXEC)
		st_seterr("sandbox spawn %s: child failed before exec", argv[0]);
	else if (rec[0] == STAGE_SETNS && rec[1] == ESRCH)
		st_seterr("sandbox spawn %s: the sandbox is gone", argv[0]);
	else if (rec[0] == STAGE_CHDIR)
		st_seterr("sandbox spawn %s: chdir %s: %s", argv[0], cwd, strerror(rec[1]));
	else
		st_seterr("sandbox spawn %s: %s: %s", argv[0], stage_names[rec[0]], strerror(rec[1]));
	return -1;
}

/* ----------------------------------------------------------------- diff */

struct walk {
	st_change *v;
	bool *dir; /* parallel to v: the change is a directory */
	size_t n, cap;
	st_buf path; /* current relative path */
	int lowerfd;
};

static void push_change(struct walk *w, const char *op, int64_t size, bool dir)
{
	if (w->n == w->cap) {
		w->cap = w->cap ? w->cap * 2 : 16;
		w->v = st_xrealloc(w->v, w->cap * sizeof *w->v);
		w->dir = st_xrealloc(w->dir, w->cap * sizeof *w->dir);
	}
	w->dir[w->n] = dir;
	w->v[w->n++] = (st_change){{st_xstrndup(w->path.p, w->path.n), w->path.n},
				   {(char *)op, strlen(op)},
				   size,
				   false};
}

static bool is_opaque(int dfd)
{
	char v[2];
	ssize_t n = fgetxattr(dfd, "user.overlay.opaque", v, sizeof v);
	return n == 1 && v[0] == 'y';
}

/* hidden: the lower layer is invisible here (opaque or new directory). */
static int walk_dir(struct walk *w, int dfd, bool hidden)
{
	DIR *d = fdopendir(dfd);
	if (!d) {
		st_seterr("sandbox diff: %s: %s", w->path.n ? w->path.p : "upper", strerror(errno));
		close(dfd);
		return -1;
	}
	size_t base = w->path.n;
	int rc = 0;
	struct dirent *de;
	while (rc == 0 && (errno = 0, de = readdir(d))) {
		const char *name = de->d_name;
		if (!strcmp(name, ".") || !strcmp(name, ".."))
			continue;
		w->path.n = base;
		if (base)
			st_buf_putc(&w->path, '/');
		st_buf_puts(&w->path, name);
		struct stat st, ls;
		if (fstatat(dirfd(d), name, &st, AT_SYMLINK_NOFOLLOW) < 0) {
			st_seterr("sandbox diff: %s: %s", w->path.p, strerror(errno));
			rc = -1;
			break;
		}
		bool below = !hidden && fstatat(w->lowerfd, w->path.p, &ls, AT_SYMLINK_NOFOLLOW) == 0;
		if (S_ISCHR(st.st_mode) && st.st_rdev == makedev(0, 0)) {
			push_change(w, "delete", 0, false);
		} else if (S_ISREG(st.st_mode) || S_ISLNK(st.st_mode)) {
			push_change(w, below ? "modify" : "add", (int64_t)st.st_size, false);
		} else if (S_ISDIR(st.st_mode)) {
			int sub = openat(dirfd(d), name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
			if (sub < 0) {
				st_seterr("sandbox diff: %s: %s", w->path.p, strerror(errno));
				rc = -1;
				break;
			}
			bool opaque = is_opaque(sub);
			if (opaque)
				push_change(w, "opaque", 0, true);
			else if (!below)
				push_change(w, "add", 0, true);
			else if ((st.st_mode & 07777) != (ls.st_mode & 07777))
				push_change(w, "modify", 0, true); /* chmod of a copied-up dir */
			rc = walk_dir(w, sub, hidden || opaque || !below);
		}
		/* FIFOs, sockets and real device nodes are not project content. */
	}
	if (rc == 0 && errno) {
		st_seterr("sandbox diff: readdir: %s", strerror(errno));
		rc = -1;
	}
	closedir(d);
	w->path.n = base;
	if (w->path.p)
		w->path.p[base] = '\0';
	return rc;
}

static int change_cmp(const void *a, const void *b)
{
	return strcmp(((const st_change *)a)->path.p, ((const st_change *)b)->path.p);
}

void st_changes_free(st_change *c, size_t n)
{
	for (size_t i = 0; i < n; i++)
		free(c[i].path.p);
	free(c);
}

int st_sandbox_diff(st_sandbox *sb, st_change **out, size_t *n_out)
{
	*out = NULL;
	*n_out = 0;
	struct walk w = {0};
	w.lowerfd = open(sb->lower, O_PATH | O_DIRECTORY | O_CLOEXEC);
	if (w.lowerfd < 0) {
		st_seterr("sandbox diff: %s: %s", sb->lower, strerror(errno));
		return -1;
	}
	int up = openat(sb->root, "proj/upper", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	int rc = -1;
	if (up < 0)
		st_seterr("sandbox diff: upper: %s", strerror(errno));
	else
		rc = walk_dir(&w, up, false);
	close(w.lowerfd);
	st_buf_free(&w.path);
	if (rc < 0) {
		st_changes_free(w.v, w.n);
		free(w.dir);
		return -1;
	}
	/* Walk order puts every directory before its contents, as
	 * st_mark_ignored needs; dir stays parallel to v until the sort. */
	st_mark_ignored(sb->lower, w.v, w.n, w.dir);
	free(w.dir);
	if (w.n > 1)
		qsort(w.v, w.n, sizeof *w.v, change_cmp);
	*out = w.v;
	*n_out = w.n;
	return 0;
}

/* --------------------------------------------------------------- ignore */

/* Path components that only ever hold tool caches. */
static const char *const cache_dirs[] = {"__pycache__", ".pytest_cache", ".mypy_cache",
					 ".ruff_cache",  ".hypothesis",   ".nyc_output"};

#define GIT_IGNORE_TIMEOUT_MS 5000 /* bounds the one git call of st_mark_ignored */

static bool has_suffix(const char *s, size_t n, const char *suf)
{
	size_t k = strlen(suf);
	return n >= k && !memcmp(s + n - k, suf, k);
}

/* p lies in a tool cache: a cache directory component, compiled Python, a
 * coverage data file, node_modules/.cache. */
static bool tool_cache(const char *p)
{
	const char *base = p;
	for (const char *s = p;;) {
		const char *e = strchr(s, '/');
		size_t n = e ? (size_t)(e - s) : strlen(s);
		for (size_t i = 0; i < ST_ARRAY_LEN(cache_dirs); i++)
			if (strlen(cache_dirs[i]) == n && !memcmp(s, cache_dirs[i], n))
				return true;
		if (!e) {
			base = s;
			break;
		}
		s = e + 1;
	}
	size_t bn = strlen(base);
	if (has_suffix(base, bn, ".pyc") || has_suffix(base, bn, ".pyo") || !strcmp(base, ".coverage"))
		return true;
	static const char nc[] = "node_modules/.cache";
	for (const char *q = p; (q = strstr(q, nc)); q++) {
		char after = q[sizeof nc - 1];
		if ((q == p || q[-1] == '/') && (after == '\0' || after == '/'))
			return true;
	}
	return false;
}

/* Runs `git -C dir check-ignore -z --stdin` on in (NUL-terminated paths
 * relative to dir, directories with a trailing '/') and appends the paths
 * the ignore rules exclude, NUL-terminated, to out. False when git is not
 * on PATH, fails (128: not a work tree) or outlives GIT_IGNORE_TIMEOUT_MS
 * (it is killed then). Tracked paths are never reported: check-ignore
 * consults the index. stdin is a socket so that a git that stops reading
 * means EPIPE (MSG_NOSIGNAL), not SIGPIPE. */
static bool git_ignored(const char *dir, const char *in, size_t n_in, st_buf *out)
{
	int sv[2], po[2];
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0)
		return false;
	if (pipe2(po, O_CLOEXEC) < 0) {
		close(sv[0]);
		close(sv[1]);
		return false;
	}
	posix_spawn_file_actions_t fa;
	posix_spawnattr_t at;
	posix_spawn_file_actions_init(&fa);
	posix_spawnattr_init(&at);
	posix_spawn_file_actions_adddup2(&fa, sv[1], 0);
	posix_spawn_file_actions_adddup2(&fa, po[1], 1);
	posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
	sigset_t none, all;
	sigemptyset(&none);
	sigfillset(&all);
	posix_spawnattr_setsigmask(&at, &none);
	posix_spawnattr_setsigdefault(&at, &all);
	posix_spawnattr_setflags(&at, (short)(POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF));
	char *argv[] = {"git", "-C", (char *)dir, "check-ignore", "-z", "--stdin", NULL};
	pid_t pid;
	int rc = posix_spawnp(&pid, "git", &fa, &at, argv, environ);
	posix_spawn_file_actions_destroy(&fa);
	posix_spawnattr_destroy(&at);
	close(sv[1]);
	close(po[1]);
	if (rc) {
		close(sv[0]);
		close(po[0]);
		return false;
	}
	/* Without pidfds the wait for the exit after stdout's EOF blocks. */
	int pidfd = (int)syscall(SYS_pidfd_open, pid, 0);
	fcntl(sv[0], F_SETFL, O_NONBLOCK);
	int64_t deadline = st_mono_ns() + GIT_IGNORE_TIMEOUT_MS * 1000000LL;
	struct pollfd p[3] = {{po[0], POLLIN, 0}, {sv[0], POLLOUT, 0}, {pidfd, POLLIN, 0}};
	size_t off = 0;
	bool late = false;
	while (p[0].fd >= 0 || p[2].fd >= 0) {
		int64_t left = (deadline - st_mono_ns()) / 1000000;
		if (left <= 0) {
			late = true;
			break;
		}
		int r = poll(p, 3, (int)left);
		if (r < 0 && errno != EINTR) {
			late = true;
			break;
		}
		if (r <= 0)
			continue;
		if (p[1].revents) {
			ssize_t w = send(sv[0], in + off, n_in - off, MSG_NOSIGNAL);
			if (w > 0)
				off += (size_t)w;
			if (off == n_in || (w < 0 && errno != EAGAIN && errno != EINTR)) {
				shutdown(sv[0], SHUT_WR);
				p[1].fd = -1;
			}
		}
		if (p[0].revents) {
			char buf[4096];
			ssize_t got = read(po[0], buf, sizeof buf);
			if (got > 0)
				st_buf_put(out, buf, (size_t)got);
			else if (got == 0 || errno != EINTR)
				p[0].fd = -1;
		}
		if (p[2].revents)
			p[2].fd = -1;
	}
	if (late)
		kill(pid, SIGKILL);
	int ws = 0;
	pid_t wr;
	while ((wr = waitpid(pid, &ws, 0)) < 0 && errno == EINTR) {
	}
	close(sv[0]);
	close(po[0]);
	if (pidfd >= 0)
		close(pidfd);
	return !late && wr == pid && WIFEXITED(ws) && WEXITSTATUS(ws) <= 1;
}

static int str_cmp(const void *a, const void *b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

void st_mark_ignored(const char *dir, st_change *c, size_t n, const bool *dirs)
{
	st_buf ask = {0};
	for (size_t i = 0; i < n; i++) {
		c[i].ignored = tool_cache(c[i].path.p);
		if (c[i].ignored)
			continue;
		st_buf_put(&ask, c[i].path.p, c[i].path.n);
		if (dirs && dirs[i])
			st_buf_putc(&ask, '/');
		st_buf_putc(&ask, '\0');
	}
	/* git's answer, split at the NULs, trailing '/' dropped, sorted */
	st_buf out = {0};
	char **set = NULL;
	size_t ns = 0;
	if (ask.n && git_ignored(dir, ask.p, ask.n, &out) && out.n) {
		size_t cap = 1;
		for (size_t k = 0; k < out.n; k++)
			cap += out.p[k] == '\0';
		set = st_xcalloc(cap, sizeof *set);
		for (size_t k = 0; k < out.n;) {
			char *q = out.p + k;
			size_t len = strlen(q);
			if (len && q[len - 1] == '/')
				q[len - 1] = '\0';
			if (len)
				set[ns++] = q;
			k += len + 1;
		}
		qsort(set, ns, sizeof *set, str_cmp);
	}
	st_buf_free(&ask);
	/* everything below an ignored directory is ignored */
	size_t *idirs = dirs ? st_xcalloc(n ? n : 1, sizeof *idirs) : NULL;
	size_t nid = 0;
	for (size_t i = 0; i < n; i++) {
		st_change *ch = &c[i];
		const char *key = ch->path.p;
		if (!ch->ignored && ns && bsearch(&key, set, ns, sizeof *set, str_cmp))
			ch->ignored = true;
		for (size_t k = 0; k < nid && !ch->ignored; k++) {
			const st_str *d = &c[idirs[k]].path;
			ch->ignored = ch->path.n > d->n && !memcmp(ch->path.p, d->p, d->n) &&
				      ch->path.p[d->n] == '/';
		}
		if (ch->ignored && dirs && dirs[i])
			idirs[nid++] = i;
	}
	free(idirs);
	free(set);
	st_buf_free(&out);
}

/* ---------------------------------------------------------------- apply */

/* Directory modes are set last, deepest first, so a read-only directory
 * never blocks writing its own children. */
struct fixups {
	struct fixup {
		char *path;
		mode_t mode;
	} *v;
	size_t n, cap;
};

static void fixup_add(struct fixups *f, const char *path, size_t n, mode_t mode)
{
	for (size_t i = 0; i < f->n; i++)
		if (strlen(f->v[i].path) == n && !memcmp(f->v[i].path, path, n))
			return;
	if (f->n == f->cap) {
		f->cap = f->cap ? f->cap * 2 : 16;
		f->v = st_xrealloc(f->v, f->cap * sizeof *f->v);
	}
	f->v[f->n++] = (struct fixup){st_xstrndup(path, n), mode};
}

static int depth_of(const char *p)
{
	int n = 0;
	for (; *p; p++)
		n += *p == '/';
	return n;
}

/* Deepest first, then bytewise path order. */
static int deep_cmp(const char *a, const char *b)
{
	int da = depth_of(a), db = depth_of(b);
	return da != db ? db - da : strcmp(a, b);
}

static int fixup_cmp(const void *a, const void *b)
{
	return deep_cmp(((const struct fixup *)a)->path, ((const struct fixup *)b)->path);
}

static int delete_cmp(const void *a, const void *b)
{
	return deep_cmp((*(const st_change *const *)a)->path.p,
			(*(const st_change *const *)b)->path.p);
}

/* rm -r of name in dfd; ENOENT is success. */
static int remove_at(int dfd, const char *name)
{
	if (unlinkat(dfd, name, 0) == 0 || errno == ENOENT)
		return 0;
	if (errno != EISDIR && errno != EPERM)
		return -1;
	int sub = openat(dfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (sub < 0)
		return -1;
	fchmod(sub, 0700); /* a read-only directory cannot be emptied */
	DIR *d = fdopendir(sub);
	if (!d) {
		close(sub);
		return -1;
	}
	int rc = 0;
	struct dirent *de;
	while (rc == 0 && (de = readdir(d)))
		if (strcmp(de->d_name, ".") && strcmp(de->d_name, ".."))
			rc = remove_at(dirfd(d), de->d_name);
	closedir(d);
	if (rc == 0 && unlinkat(dfd, name, AT_REMOVEDIR) < 0 && errno != ENOENT)
		rc = -1;
	return rc;
}

/* Open the directory holding path below dest, creating missing parents
 * (0700 now, upper's mode in the fixup pass). Never follows symlinks.
 * Sets *base to the last path component. */
static int open_parent(int dest, int upper, const char *path, struct fixups *fx,
		       const char **base)
{
	int fd = openat(dest, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	const char *p = path;
	const char *slash;
	while (fd >= 0 && (slash = strchr(p, '/'))) {
		char comp[NAME_MAX + 1];
		size_t cl = (size_t)(slash - p);
		if (cl > NAME_MAX) {
			close(fd);
			errno = ENAMETOOLONG;
			return -1;
		}
		memcpy(comp, p, cl);
		comp[cl] = '\0';
		int next = openat(fd, comp, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (next < 0 && errno == ENOENT && fx) {
			if (mkdirat(fd, comp, 0700) == 0 || errno == EEXIST) {
				struct stat us;
				size_t pl = (size_t)(slash - path);
				char prefix[PATH_MAX];
				mode_t mode = 0755;
				if (pl < sizeof prefix) {
					memcpy(prefix, path, pl);
					prefix[pl] = '\0';
					if (fstatat(upper, prefix, &us, AT_SYMLINK_NOFOLLOW) == 0 &&
					    S_ISDIR(us.st_mode))
						mode = us.st_mode & 07777;
				}
				fixup_add(fx, path, pl, mode);
				next = openat(fd, comp, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
			}
		}
		int e = errno;
		close(fd);
		errno = e;
		fd = next;
		p = slash + 1;
	}
	*base = p;
	return fd;
}

static int copy_fd(int in, int out)
{
	char buf[65536];
	for (;;) {
		ssize_t r = read(in, buf, sizeof buf);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0)
			return -1;
		if (r == 0)
			return 0;
		for (ssize_t off = 0; off < r;) {
			ssize_t w = write(out, buf + off, (size_t)(r - off));
			if (w < 0 && errno == EINTR)
				continue;
			if (w < 0)
				return -1;
			off += w;
		}
	}
}

static int apply_file(int dest, int upper, const st_change *c, const struct stat *us,
		      struct fixups *fx)
{
	const char *base;
	int pd = open_parent(dest, upper, c->path.p, fx, &base);
	if (pd < 0)
		return -1;
	struct stat ds;
	if (fstatat(pd, base, &ds, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(ds.st_mode) &&
	    remove_at(pd, base) < 0) {
		close(pd);
		return -1;
	}
	uint32_t r = 0;
	if (getrandom(&r, sizeof r, 0) != (ssize_t)sizeof r)
		r = (uint32_t)st_mono_ns();
	char tmp[NAME_MAX + 1];
	snprintf(tmp, sizeof tmp, ".%.200s.sting-%08x", base, (unsigned)r);
	int rc = -1;
	if (S_ISLNK(us->st_mode)) {
		char target[PATH_MAX];
		ssize_t tn = readlinkat(upper, c->path.p, target, sizeof target - 1);
		if (tn >= 0) {
			target[tn] = '\0';
			rc = symlinkat(target, pd, tmp);
		}
	} else {
		int in = openat(upper, c->path.p, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
		int out = in < 0 ? -1
				 : openat(pd, tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
					  0600);
		if (out >= 0) {
			rc = copy_fd(in, out);
			if (rc == 0)
				rc = fchmod(out, us->st_mode & 07777);
			if (close(out) < 0)
				rc = -1;
		}
		if (in >= 0)
			close(in);
	}
	if (rc == 0)
		rc = renameat(pd, tmp, pd, base);
	if (rc < 0) {
		int e = errno;
		unlinkat(pd, tmp, 0);
		errno = e;
	}
	close(pd);
	return rc;
}

static int apply_dir(int dest, int upper, const st_change *c, const struct stat *us,
		     bool opaque, struct fixups *fx)
{
	const char *base;
	int pd = open_parent(dest, upper, c->path.p, fx, &base);
	if (pd < 0)
		return -1;
	struct stat ds;
	int rc = 0;
	bool exists = fstatat(pd, base, &ds, AT_SYMLINK_NOFOLLOW) == 0;
	if (exists && !S_ISDIR(ds.st_mode)) {
		rc = unlinkat(pd, base, 0);
		exists = false;
	}
	if (rc == 0 && exists && opaque) {
		/* Emptied = removed and recreated (remove_at copes with
		 * read-only subtrees). */
		rc = remove_at(pd, base);
		exists = false;
	}
	if (rc == 0 && !exists)
		rc = mkdirat(pd, base, 0700);
	else if (rc == 0)
		rc = fchmodat(pd, base, 0700 | (ds.st_mode & 07777), 0);
	close(pd);
	if (rc == 0)
		fixup_add(fx, c->path.p, c->path.n, us->st_mode & 07777);
	return rc;
}

/* "a", "./a", "a/" and "<lower>/a" all name "a". */
static void rel_path(const st_sandbox *sb, const char *p, char *buf, size_t cap)
{
	size_t ll = strlen(sb->lower);
	if (!strncmp(p, sb->lower, ll) && (p[ll] == '/' || !p[ll]))
		p += ll;
	while (*p == '/' || (p[0] == '.' && p[1] == '/'))
		p += *p == '/' ? 1 : 2;
	size_t n = strlen(p);
	while (n && p[n - 1] == '/')
		n--;
	if (n >= cap)
		n = cap - 1;
	memcpy(buf, p, n);
	buf[n] = '\0';
}

static bool under(const char *path, const char *sel)
{
	size_t n = strlen(sel);
	return n == 0 || (!strncmp(path, sel, n) && (path[n] == '\0' || path[n] == '/'));
}

long st_sandbox_apply(st_sandbox *sb, const char *const *paths, size_t n_paths, const char *dest)
{
	st_change *ch;
	size_t n;
	if (st_sandbox_diff(sb, &ch, &n) < 0)
		return -1;
	const char *dpath = dest ? dest : sb->lower;
	long result = -1;
	int dfd = -1, upper = -1;
	const st_change **sel = st_xcalloc(n ? n : 1, sizeof *sel);
	struct fixups fx = {0};
	size_t ns = 0;
	char **rels = st_xcalloc(n_paths ? n_paths : 1, sizeof *rels);
	for (size_t i = 0; paths && i < n_paths; i++) {
		char rel[PATH_MAX];
		rel_path(sb, paths[i], rel, sizeof rel);
		rels[i] = st_xstrndup(rel, strlen(rel));
		bool any = false;
		for (size_t j = 0; j < n && !any; j++)
			any = under(ch[j].path.p, rels[i]);
		if (!any) {
			st_seterr("sandbox apply: %s: no such change", paths[i]);
			goto out;
		}
	}
	for (size_t j = 0; j < n; j++) {
		bool take = !paths && !ch[j].ignored; /* explicit paths include ignored ones */
		for (size_t i = 0; paths && i < n_paths && !take; i++)
			take = under(ch[j].path.p, rels[i]);
		if (take)
			sel[ns++] = &ch[j];
	}
	dfd = open(dpath, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dfd < 0) {
		st_seterr("sandbox apply: %s: %s", dpath, strerror(errno));
		goto out;
	}
	upper = openat(sb->root, "proj/upper", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (upper < 0) {
		st_seterr("sandbox apply: upper: %s", strerror(errno));
		goto out;
	}
	/* 1. deletes, deepest first */
	const st_change **dels = st_xcalloc(ns ? ns : 1, sizeof *dels);
	size_t nd = 0;
	for (size_t i = 0; i < ns; i++)
		if (!strcmp(sel[i]->op.p, "delete"))
			dels[nd++] = sel[i];
	qsort(dels, nd, sizeof *dels, delete_cmp);
	for (size_t i = 0; i < nd; i++) {
		const char *base;
		int pd = open_parent(dfd, upper, dels[i]->path.p, NULL, &base);
		if (pd < 0 && (errno == ENOENT || errno == ENOTDIR))
			continue; /* already absent */
		int rc = pd < 0 ? -1 : remove_at(pd, base);
		int e = errno;
		if (pd >= 0)
			close(pd);
		if (rc < 0) {
			st_seterr("sandbox apply: delete %s: %s", dels[i]->path.p, strerror(e));
			free(dels);
			goto out;
		}
	}
	free(dels);
	/* 2. opaque directories emptied, 3. directories, 4. files and
	 * symlinks; each pass in path order, so parents precede children. */
	for (int pass = 0; pass < 3; pass++) {
		for (size_t i = 0; i < ns; i++) {
			const st_change *c = sel[i];
			if (!strcmp(c->op.p, "delete"))
				continue;
			struct stat us;
			if (fstatat(upper, c->path.p, &us, AT_SYMLINK_NOFOLLOW) < 0) {
				st_seterr("sandbox apply: %s: %s", c->path.p, strerror(errno));
				goto out;
			}
			bool opaque = !strcmp(c->op.p, "opaque");
			bool dir = S_ISDIR(us.st_mode);
			int rc;
			if (pass == 0 && opaque)
				rc = apply_dir(dfd, upper, c, &us, true, &fx);
			else if (pass == 1 && dir && !opaque)
				rc = apply_dir(dfd, upper, c, &us, false, &fx);
			else if (pass == 2 && !dir)
				rc = apply_file(dfd, upper, c, &us, &fx);
			else
				continue;
			if (rc < 0) {
				st_seterr("sandbox apply: %s: %s", c->path.p, strerror(errno));
				goto out;
			}
		}
	}
	/* 5. directory modes, deepest first */
	if (fx.n)
		qsort(fx.v, fx.n, sizeof *fx.v, fixup_cmp);
	for (size_t i = 0; i < fx.n; i++) {
		if (fchmodat(dfd, fx.v[i].path, fx.v[i].mode, AT_SYMLINK_NOFOLLOW) < 0 &&
		    (errno != EOPNOTSUPP || fchmodat(dfd, fx.v[i].path, fx.v[i].mode, 0) < 0)) {
			st_seterr("sandbox apply: chmod %s: %s", fx.v[i].path, strerror(errno));
			goto out;
		}
	}
	result = (long)ns;
out:
	for (size_t i = 0; i < fx.n; i++)
		free(fx.v[i].path);
	free(fx.v);
	for (size_t i = 0; i < n_paths; i++)
		free(rels[i]);
	free(rels);
	if (upper >= 0)
		close(upper);
	if (dfd >= 0)
		close(dfd);
	free(sel);
	st_changes_free(ch, n);
	return result;
}

/* ------------------------------------------------------------ command */

static void sandbox_usage(const st_config *c)
{
	fprintf(stderr,
		"usage: sting sandbox [--dir D] [--size S] [--apply] [--no-net] -- cmd [args...]\n"
		"  -apply\n"
		"    \twrite the changes to the directory after the command exits\n"
		"  -dir string\n"
		"    \tdirectory to overlay (default: current directory)\n"
		"  -no-net\n"
		"    \tno network: own network namespace (also cuts off the host's abstract Unix sockets)\n"
		"  -size string\n"
		"    \ttmpfs cap: N%% of MemAvailable, or bytes with an optional k, M, G or T suffix, "
		"1024-based (default \"%s\")\n",
		c->sandbox.size);
}

int cmd_sandbox(int argc, char **argv)
{
	const char *dir = ".";
	/* sandbox.size and sandbox.network, under the flags (spec/config.md) */
	const st_config *conf = st_config_current();
	st_sandbox_opts opts = {.size_bytes = conf->sandbox.size_bytes,
				.size_percent = conf->sandbox.size_percent,
				.no_net = !conf->sandbox.network};
	bool apply = false;
	int i = 1;
	/* Flags as Go's flag package takes them: -x or --x, values as
	 * "-x v" or "-x=v"; parsing stops at "--" or the first argument. */
	for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
		if (!strcmp(argv[i], "--")) {
			i++;
			break;
		}
		const char *name = argv[i] + (argv[i][1] == '-' ? 2 : 1);
		const char *eq = strchr(name, '=');
		size_t nl = eq ? (size_t)(eq - name) : strlen(name);
		const char *val = eq ? eq + 1 : NULL;
		bool takes = (nl == 3 && !strncmp(name, "dir", 3)) || (nl == 4 && !strncmp(name, "size", 4));
		if (takes && !val) {
			if (i + 1 >= argc) {
				fprintf(stderr, "flag needs an argument: -%.*s\n", (int)nl, name);
				sandbox_usage(conf);
				return 2;
			}
			val = argv[++i];
		}
		if ((nl == 1 && name[0] == 'h') || (nl == 4 && !strncmp(name, "help", 4))) {
			sandbox_usage(conf);
			return 2;
		} else if (nl == 5 && !strncmp(name, "apply", 5) && !val) {
			apply = true;
		} else if (nl == 6 && !strncmp(name, "no-net", 6) && !val) {
			opts.no_net = true;
		} else if (nl == 3 && !strncmp(name, "dir", 3)) {
			dir = val;
		} else if (nl == 4 && !strncmp(name, "size", 4)) {
			if (st_config_parse_size(val, &opts.size_bytes, &opts.size_percent) < 0) {
				st_buf q = {0};
				st_config_quote(&q, val, strlen(val));
				fprintf(stderr,
					"sting sandbox: --size: %s is not a size (N%%, or bytes with an optional k, M, G "
					"or T suffix)\n",
					q.p);
				st_buf_free(&q);
				return 2;
			}
		} else {
			fprintf(stderr, "flag provided but not defined: -%.*s\n", (int)nl, name);
			sandbox_usage(conf);
			return 2;
		}
	}
	if (i >= argc) {
		sandbox_usage(conf);
		return 2;
	}
	st_sandbox *sb = st_sandbox_new(dir, &opts);
	if (!sb) {
		fprintf(stderr, "sting: %s\n", st_errmsg());
		return 1;
	}
	/* The terminal's Ctrl-C belongs to the command, not to us. */
	struct sigaction ign = {.sa_handler = SIG_IGN}, oint, oquit;
	sigaction(SIGINT, &ign, &oint);
	sigaction(SIGQUIT, &ign, &oquit);
	static const int fds[3] = {0, 1, 2};
	pid_t pid = st_sandbox_spawn(sb, argv + i, environ, st_sandbox_lower(sb), fds, 3, false,
				     false);
	int status = 1;
	if (pid < 0) {
		fprintf(stderr, "sting: %s\n", st_errmsg());
	} else {
		int ws = 0;
		while (waitpid(pid, &ws, 0) < 0 && errno == EINTR) {
		}
		status = WIFSIGNALED(ws) ? 128 + WTERMSIG(ws) : WEXITSTATUS(ws);
	}
	sigaction(SIGINT, &oint, NULL);
	sigaction(SIGQUIT, &oquit, NULL);
	st_change *ch;
	size_t n;
	if (st_sandbox_diff(sb, &ch, &n) < 0) {
		fprintf(stderr, "sting: %s\n", st_errmsg());
		st_sandbox_free(sb);
		return status ? status : 1;
	}
	for (size_t k = 0; k < n; k++)
		fprintf(stderr, "%s %s%s\n", ch[k].op.p, ch[k].path.p, ch[k].ignored ? " (ignored)" : "");
	st_changes_free(ch, n);
	if (apply) {
		long applied = st_sandbox_apply(sb, NULL, 0, NULL);
		if (applied < 0) {
			fprintf(stderr, "sting: %s\n", st_errmsg());
			status = status ? status : 1;
		} else {
			fprintf(stderr, "applied %ld to %s\n", applied, st_sandbox_lower(sb));
		}
	}
	st_sandbox_free(sb);
	return status;
}
