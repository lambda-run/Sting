/* sandbox_util.c - helpers of sandbox_internal.h. */
#include "sandbox_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <linux/capability.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

const char *sb_errtext(int e, char out[128])
{
	snprintf(out, 128, "%s", strerror(e));
	for (char *p = out; *p; p++)
		if (*p >= 'A' && *p <= 'Z')
			*p = (char)(*p - 'A' + 'a');
	return out;
}

const char *sb_sysctl(const char *name, char out[128])
{
	char path[160];
	snprintf(path, sizeof path, "/proc/sys/%s", name);
	out[0] = '\0';
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return out;
	ssize_t n = read(fd, out, 127);
	close(fd);
	if (n < 0)
		n = 0;
	out[n] = '\0';
	char *s = out;
	while (*s == ' ' || *s == '\t' || *s == '\n')
		s++;
	memmove(out, s, strlen(s) + 1);
	size_t l = strlen(out);
	while (l && (out[l - 1] == ' ' || out[l - 1] == '\t' || out[l - 1] == '\n'))
		out[--l] = '\0';
	return out;
}

const char *sb_kernel_release(char out[128])
{
	sb_sysctl("kernel/osrelease", out);
	if (!out[0])
		snprintf(out, 128, "unknown");
	return out;
}

void sb_mount_err(st_buf *out, const char *what, int e)
{
	char t[128], s[128], r[128];
	st_buf_printf(out, "%s: %s", what, sb_errtext(e, t));
	bool overlay = !strncmp(what, "mount overlay", 13);
	switch (e) {
	case EPERM:
	case EACCES:
		if (!strcmp(sb_sysctl("kernel/apparmor_restrict_unprivileged_userns", s), "1"))
			st_buf_puts(out, " (AppArmor restricts unprivileged user namespaces: "
					 "kernel.apparmor_restrict_unprivileged_userns=1)");
		else if (overlay)
			st_buf_printf(out, " (kernel %s does not allow overlayfs in a user namespace; Linux >= 5.11 is required)",
				      sb_kernel_release(r));
		else
			st_buf_puts(out, " (no CAP_SYS_ADMIN in the new user namespace)");
		break;
	case ENODEV:
		st_buf_puts(out, " (filesystem type not available in this kernel)");
		break;
	case EINVAL:
		if (overlay)
			st_buf_printf(out, " (overlayfs rejected the options or the lower filesystem; userxattr needs Linux >= 5.11, kernel is %s)",
				      sb_kernel_release(r));
		break;
	}
}

void sb_clone_err(st_buf *out, int e)
{
	char t[128], s[128];
	st_buf_printf(out, "sandbox: cannot create user namespace: %s", sb_errtext(e, t));
	if (!strcmp(sb_sysctl("kernel/unprivileged_userns_clone", s), "0"))
		st_buf_puts(out, " (unprivileged user namespaces are disabled: kernel.unprivileged_userns_clone=0)");
	else if (!strcmp(sb_sysctl("user/max_user_namespaces", s), "0"))
		st_buf_puts(out, " (user namespaces are disabled: user.max_user_namespaces=0)");
	else if (e == ENOSPC)
		st_buf_puts(out, " (user.max_user_namespaces limit reached)");
	else if (!strcmp(sb_sysctl("kernel/apparmor_restrict_unprivileged_userns", s), "1"))
		st_buf_puts(out, " (AppArmor restricts unprivileged user namespaces: "
				 "kernel.apparmor_restrict_unprivileged_userns=1)");
	else if (e == EINVAL)
		st_buf_puts(out, " (kernel built without CONFIG_USER_NS)");
}

/* ---- framing ---- */

void sb_put_u64(st_buf *b, uint64_t v)
{
	unsigned char x[8];
	for (int i = 0; i < 8; i++)
		x[i] = (unsigned char)(v >> (8 * i));
	st_buf_put(b, x, 8);
}

void sb_put_strn(st_buf *b, const char *s, size_t n)
{
	unsigned char x[4] = {(unsigned char)n, (unsigned char)(n >> 8), (unsigned char)(n >> 16),
			      (unsigned char)(n >> 24)};
	st_buf_put(b, x, 4);
	st_buf_put(b, s, n);
	st_buf_putc(b, '\0');
}

void sb_put_str(st_buf *b, const char *s)
{
	sb_put_strn(b, s ? s : "", s ? strlen(s) : 0);
}

void sb_put_strs(st_buf *b, const char *const *v, size_t n)
{
	sb_put_u64(b, n);
	for (size_t i = 0; i < n; i++)
		sb_put_str(b, v[i]);
}

uint64_t sb_get_u64(sb_dec *d)
{
	if (d->err || d->n < 8) {
		d->err = true;
		return 0;
	}
	uint64_t v = 0;
	for (int i = 0; i < 8; i++)
		v |= (uint64_t)(unsigned char)d->p[i] << (8 * i);
	d->p += 8;
	d->n -= 8;
	return v;
}

const char *sb_get_str(sb_dec *d)
{
	if (d->err || d->n < 4) {
		d->err = true;
		return "";
	}
	const unsigned char *u = (const unsigned char *)d->p;
	size_t n = (size_t)u[0] | (size_t)u[1] << 8 | (size_t)u[2] << 16 | (size_t)u[3] << 24;
	if (d->n - 4 < n + 1 || d->p[4 + n] != '\0' || memchr(d->p + 4, '\0', n)) {
		d->err = true;
		return "";
	}
	const char *s = d->p + 4;
	d->p += 4 + n + 1;
	d->n -= 4 + n + 1;
	return s;
}

const char **sb_get_strs(sb_dec *d, size_t *n)
{
	uint64_t c = sb_get_u64(d);
	if (d->err || c > d->n / 5) {
		d->err = true;
		return NULL;
	}
	const char **v = st_xcalloc((size_t)c + 1, sizeof *v);
	for (size_t i = 0; i < c; i++)
		v[i] = sb_get_str(d);
	if (d->err) {
		free(v);
		return NULL;
	}
	*n = (size_t)c;
	return v;
}

int sb_send(int sock, const void *p, size_t n, const int *fds, int nfds)
{
	union {
		struct cmsghdr h;
		char b[CMSG_SPACE(sizeof(int) * SB_MAX_FDS)];
	} cbuf;
	memset(&cbuf, 0, sizeof cbuf);
	struct iovec iov = {(void *)p, n};
	struct msghdr mh = {.msg_iov = &iov, .msg_iovlen = 1};
	if (nfds > SB_MAX_FDS) {
		errno = EINVAL;
		return -1;
	}
	if (nfds > 0) {
		mh.msg_control = cbuf.b;
		mh.msg_controllen = CMSG_SPACE(sizeof(int) * (size_t)nfds);
		struct cmsghdr *c = CMSG_FIRSTHDR(&mh);
		c->cmsg_level = SOL_SOCKET;
		c->cmsg_type = SCM_RIGHTS;
		c->cmsg_len = CMSG_LEN(sizeof(int) * (size_t)nfds);
		memcpy(CMSG_DATA(c), fds, sizeof(int) * (size_t)nfds);
	}
	ssize_t w;
	do
		w = sendmsg(sock, &mh, MSG_NOSIGNAL);
	while (w < 0 && errno == EINTR);
	if (w < 0)
		return -1;
	if ((size_t)w != n) {
		errno = EMSGSIZE;
		return -1;
	}
	return 0;
}

int sb_recv(int sock, st_buf *out, int *fds, int *nfds, int max)
{
	if (nfds)
		*nfds = 0;
	st_buf_reset(out);
	ssize_t want;
	do
		want = recv(sock, NULL, 0, MSG_PEEK | MSG_TRUNC);
	while (want < 0 && errno == EINTR);
	if (want < 0)
		return -1;
	st_buf_grow(out, (size_t)want + 1);
	union {
		struct cmsghdr h;
		char b[CMSG_SPACE(sizeof(int) * SB_MAX_FDS)];
	} cbuf;
	struct iovec iov = {out->p, (size_t)want + 1};
	struct msghdr mh = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = cbuf.b,
			    .msg_controllen = sizeof cbuf.b};
	ssize_t r;
	do
		r = recvmsg(sock, &mh, MSG_CMSG_CLOEXEC);
	while (r < 0 && errno == EINTR);
	if (r < 0)
		return -1;
	int got = 0;
	for (struct cmsghdr *c = CMSG_FIRSTHDR(&mh); c; c = CMSG_NXTHDR(&mh, c)) {
		if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS)
			continue;
		size_t k = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
		for (size_t i = 0; i < k; i++) {
			int fd;
			memcpy(&fd, CMSG_DATA(c) + i * sizeof(int), sizeof fd);
			if (fds && got < max)
				fds[got++] = fd;
			else
				close(fd);
		}
	}
	if (nfds)
		*nfds = got;
	out->n = (size_t)r;
	out->p[r] = '\0';
	if (r == 0 && got == 0 && want == 0) {
		/* SEQPACKET: a zero-length read is the end of the stream. */
		return 0;
	}
	return 1;
}

void sb_close_fds(const int *fds, int n)
{
	for (int i = 0; i < n; i++)
		if (fds[i] >= 0)
			close(fds[i]);
}

#ifndef CLOSE_RANGE_UNSHARE
#define CLOSE_RANGE_UNSHARE (1U << 1)
#endif

int sb_isolate_fds(int keep)
{
	if (keep != 3) {
		if (dup3(keep, 3, O_CLOEXEC) < 0)
			_exit(127);
		close(keep);
	}
	int null = open("/dev/null", O_RDWR | O_CLOEXEC);
	for (int i = 0; i < 3; i++)
		if (null >= 0 && null != i)
			dup2(null, i);
	if (syscall(SYS_close_range, 4U, ~0U, 0U) < 0) {
		for (int fd = 4; fd < 65536; fd++)
			close(fd);
	}
	return 3;
}

void sb_helper_signals(void)
{
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = SIG_DFL;
	for (int s = 1; s < NSIG; s++)
		sigaction(s, &sa, NULL);
	sigset_t none;
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);
	sa.sa_handler = SIG_IGN;
	static const int term[] = {SIGINT, SIGQUIT, SIGTSTP, SIGTTIN, SIGTTOU, SIGHUP};
	for (size_t i = 0; i < ST_ARRAY_LEN(term); i++)
		sigaction(term[i], &sa, NULL);
}

int sb_write_file(const char *path, const char *s)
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

int sb_map_self(uid_t uid, gid_t gid, uid_t inside, gid_t inside_gid)
{
	char m[64];
	if (sb_write_file("/proc/self/setgroups", "deny") < 0)
		return -1;
	snprintf(m, sizeof m, "%u %u 1", (unsigned)inside, (unsigned)uid);
	if (sb_write_file("/proc/self/uid_map", m) < 0)
		return -1;
	snprintf(m, sizeof m, "%u %u 1", (unsigned)inside_gid, (unsigned)gid);
	return sb_write_file("/proc/self/gid_map", m);
}

int sb_drop_caps(const char **what)
{
	for (int c = 0; c < 64; c++) {
		if (prctl(PR_CAPBSET_DROP, c, 0, 0, 0) < 0) {
			if (errno == EINVAL)
				break;
			*what = "drop bounding capability";
			return -1;
		}
	}
	prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0);
	struct __user_cap_header_struct h = {_LINUX_CAPABILITY_VERSION_3, 0};
	struct __user_cap_data_struct d[2];
	memset(d, 0, sizeof d);
	if (syscall(SYS_capset, &h, d) < 0) {
		*what = "drop capabilities";
		return -1;
	}
	return 0;
}

struct sb_mount_attr {
	uint64_t attr_set, attr_clr, propagation, userns_fd;
};

int sb_mount_setattr(const char *path, unsigned flags, uint64_t set, uint64_t clr)
{
	struct sb_mount_attr a = {set, clr, 0, 0};
	return (int)syscall(SYS_mount_setattr, AT_FDCWD, path, flags, &a, sizeof a);
}
