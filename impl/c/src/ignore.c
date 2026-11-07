/* ignore.c - the change "ignored" classification of spec/protocol.md
 * section 9 (Go sandbox/ignore.go): tool caches, the project's gitignore
 * rules through one bounded `git check-ignore` call, and everything below
 * an ignored directory. Portable: no sandbox/namespace dependencies. */

#include "sting/sandbox.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "platform.h"
#include "sting/base.h"

extern char **environ;

void st_changes_free(st_change *c, size_t n)
{
	for (size_t i = 0; i < n; i++)
		free(c[i].path.p);
	free(c);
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
#if defined(__APPLE__)
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0)
		return false;
	for (int i = 0; i < 2; i++)
		fcntl(sv[i], F_SETFD, FD_CLOEXEC);
#else
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0)
		return false;
#endif
#if defined(__APPLE__)
	int one = 1;
	setsockopt(sv[0], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
	if (st_pipe_cloexec(po) < 0) {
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
#if defined(__linux__)
	/* Without pidfds the wait for the exit after stdout's EOF blocks. */
	int pidfd = (int)syscall(SYS_pidfd_open, pid, 0);
#else
	/* No pidfd: the pipe's EOF plus the kill deadline bound the wait. */
	int pidfd = -1;
#endif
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
#if defined(__APPLE__)
			/* stdin is a socket so that a git that stops reading
			 * means EPIPE (SO_NOSIGPIPE), not SIGPIPE. */
			ssize_t w = send(sv[0], in + off, n_in - off, 0);
#else
			ssize_t w = send(sv[0], in + off, n_in - off, MSG_NOSIGNAL);
#endif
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

