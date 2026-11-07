/* shell.c - persistent bash per spec/shell.md on the event loop
 * (include/sting/shell.h).
 *
 * Process layout: fd 0-2 = PTY slave (interactive) or /dev/null + one
 * output pipe (agent), fd 3 = command pipe (read end), fd 4 = state pipe
 * (write end), fd 5 = the rcfile. The bootstrap spec/sting.bash is embedded
 * at build time (build/gen/sting_bash.h), written to a memfd (or an
 * unlinked 0600 temp file) and started with the platform descriptor path
 * (Linux /proc/self/fd/5, Darwin /dev/fd/5) as --rcfile, or for login
 * sessions and --norc as `[-]bash --posix -i` with ENV at that path;
 * the rc closes fds 3-5 itself, so nothing leaks into
 * user commands, and it works inside RAM sandboxes (spec/shell.md
 * "Process setup", "Startup files").
 */
#include "sting/shell.h"
#include "sting/base.h"
#include "sting/term.h"
#include "shell_platform.h"

#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include "sting_bash.h" /* static const unsigned char sting_bash[] */

extern char **environ;

#define READ_CHUNK 16384
#define MAX_STATE (4u << 20) /* one state record; beyond this the shell is broken */
#define KILL_GRACE_NS (2LL * 1000000000)
#define BARRIER_MAX 64

/* Survives st_shell_free until the process is reaped (SIGKILL after 2 s). */
struct proc {
	st_loop *loop;
	st_shell *sh; /* NULL once freed */
	pid_t pid;
	uint64_t kill_timer;
};

struct st_shell {
	st_loop *loop;
	st_shell_opts o;
	struct proc *proc;
	int out_fd;   /* PTY master or output pipe read end */
	char pts[128]; /* PTY slave path ("" for pipe shells) */
	int cmd_fd;   /* fd 3 pipe, write end */
	int state_fd; /* fd 4 pipe, read end */

	char barrier[40]; /* "\033]6973;<nonce>;" */
	size_t nbarrier;
	char tail[BARRIER_MAX]; /* unforwarded possible barrier prefix */
	size_t ntail;
	char *rbuf; /* READ_CHUNK + BARRIER_MAX */

	unsigned barriers; /* barriers seen, not yet paired with a state */
	st_buf state_raw;  /* bytes from fd 4 (NUL-terminated records) */
	st_arena *state_arena;
	st_shell_state state;
	bool have_state;

	st_buf outq; /* pending PTY input (master writes) */
	st_buf cmdq; /* pending command records */
	bool busy;
	bool exited;
	bool in_cb;     /* inside a user callback */
	bool free_req;  /* st_shell_free called from a callback */
	bool out_eof, state_eof;
	int exit_status;
	bool exit_pending; /* child exited; deliver after draining output */
};

/* ---- process start ---- */

static void close_fd(int *fd)
{
	if (*fd >= 0)
		close(*fd);
	*fd = -1;
}

#if defined(__APPLE__)
#define host_spawn st_darwin_host_spawn
#else
static pid_t host_spawn(void *ud, char *const argv[], char *const envp[], const char *dir, const int *fds,
			int n_fds, bool setsid_, bool setctty)
{
	const char *program = ud ? ud : argv[0][0] == '-' ? argv[0] + 1 : argv[0];
	char *path = st_shell_program(program, envp, dir);
	if (!path) {
		st_seterr("exec %s: %s", program, strerror(errno));
		return -1;
	}
	/* Error pipe: the child reports exec failure as an errno. */
	int ep[2];
	if (st_pipe_cloexec(ep) < 0) {
		st_seterr("pipe: %s", strerror(errno));
		free(path);
		return -1;
	}
	pid_t pid = fork();
	if (pid < 0) {
		st_seterr("fork: %s", strerror(errno));
		close(ep[0]);
		close(ep[1]);
		free(path);
		return -1;
	}
	if (pid == 0) {
		sigset_t none;
		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, NULL);
		for (int s = 1; s < NSIG; s++)
			signal(s, SIG_DFL);
		if (setsid_)
			setsid();
		/* Move every source above the target range first, so a source
		 * that already sits on a target number is not clobbered. */
		int moved[16];
		int floor = n_fds > ep[1] ? n_fds : ep[1] + 1;
		for (int i = 0; i < n_fds && i < 16; i++)
			moved[i] = fds[i] >= 0 ? fcntl(fds[i], F_DUPFD_CLOEXEC, floor) : -1;
		for (int i = 0; i < n_fds && i < 16; i++) {
			if (moved[i] >= 0)
				dup2(moved[i], i); /* dup2 clears CLOEXEC on i */
			else
				close(i);
		}
		/* Nothing else survives exec (ep[1] is CLOEXEC already). */
		if (close_range((unsigned)n_fds, ~0U, CLOSE_RANGE_CLOEXEC) < 0)
			for (int fd = n_fds; fd < 65536; fd++)
				if (fd != ep[1])
					fcntl(fd, F_SETFD, FD_CLOEXEC);
		if (setctty && ioctl(0, TIOCSCTTY, 0) < 0)
			goto fail;
		if (dir && chdir(dir) < 0)
			goto fail;
		/* "-bash" is bash started as a login shell (argv[0] with a
		 * leading dash, as login(1) does): the program is "bash". */
		execve(path, argv, envp);
	fail:;
		int e = errno;
		ssize_t w = write(ep[1], &e, sizeof e);
		(void)w;
		_exit(127);
	}
	close(ep[1]);
	free(path);
	int e = 0;
	ssize_t r;
	do
		r = read(ep[0], &e, sizeof e);
	while (r < 0 && errno == EINTR);
	close(ep[0]);
	if (r == (ssize_t)sizeof e) {
		waitpid(pid, NULL, 0); /* exited 127 right after reporting */
		st_seterr("exec %s: %s", argv[0], strerror(e));
		return -1;
	}
	return pid;
}
#endif

/* The rcfile as an fd at offset 0: memfd, else an
 * unlinked 0600 temp file. CLOEXEC: the spawner moves it to fd 5. */
static int make_rc(void)
{
	int fd = -1;
#if defined(__linux__)
	fd = memfd_create("sting.bash", MFD_CLOEXEC);
#endif
	if (fd < 0) {
		const char *tmp = getenv("TMPDIR");
		char tpl[4096];
		snprintf(tpl, sizeof tpl, "%s/sting-rc-XXXXXX", tmp && *tmp ? tmp : "/tmp");
#if defined(__APPLE__)
		fd = mkstemp(tpl); /* mode 0600 */
		if (fd >= 0 && fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
			int saved = errno;
			close(fd);
			unlink(tpl);
			fd = -1;
			errno = saved;
		}
#else
		fd = mkostemp(tpl, O_CLOEXEC); /* mode 0600 */
#endif
		if (fd < 0) {
			st_seterr("rcfile: %s", strerror(errno));
			return -1;
		}
		unlink(tpl);
	}
	ssize_t w = write(fd, sting_bash, sizeof sting_bash);
	if (w != (ssize_t)sizeof sting_bash || lseek(fd, 0, SEEK_SET) != 0) {
		st_seterr("rcfile: %s", w < 0 ? strerror(errno) : "short write");
		close(fd);
		return -1;
	}
	return fd;
}

static bool has_key(const char *e, const char *key)
{
	size_t n = strlen(key);
	return !strncmp(e, key, n) && e[n] == '=';
}

/* STING_INJECT values, by startup mode (sting.bash). */
static const char *const inject_name[] = {
	[ST_STARTUP_NORC] = "norc",
	[ST_STARTUP_LOGIN] = "login",
	[ST_STARTUP_LOGIN_NOPROFILE] = "login-noprofile",
};

static char *env_var(const char *name, const char *value)
{
	size_t n = strlen(name), m = strlen(value);
	char *s = st_xmalloc(n + m + 2);
	memcpy(s, name, n);
	s[n] = '=';
	memcpy(s + n + 1, value, m + 1);
	return s;
}

/* The home directory bash would use: $HOME, else the passwd entry. */
static const char *home_dir(char *const *env)
{
	for (char *const *e = env; *e; e++)
		if (!strncmp(*e, "HOME=", 5))
			return *e + 5;
	struct passwd *pw = getpwuid(getuid());
	return pw && pw->pw_dir ? pw->pw_dir : "";
}

/* environ plus STING=1 and STING_NONCE (nonce_var), and STING_NO_USER_RC=1
 * plus TERM=dumb for agent shells (spec/shell.md). Interactive shells keep
 * the caller's TERM and get the startup-file variables sting.bash reads
 * (spec/shell.md "Startup files"): STING_RCFILE for --rcfile; for the posix
 * ENV injection through the platform fd-5 path, STING_INJECT, the caller's ENV as
 * STING_ORIG_ENV and, when HISTFILE is unset, HISTFILE=$HOME/.bash_history
 * with STING_UNEXPORT_HISTFILE=1. Strings from environ are borrowed; the
 * ones built here go to own[] (at most 4, NULL-filled): the caller frees
 * them and the returned array. */
static char **build_env(const st_shell_opts *o, char *nonce_var, char **own)
{
	char *const *base = o->env ? o->env : environ;
	size_t n = 0;
	for (char *const *e = base; *e; e++)
		n++;
	char **env = st_xcalloc(n + 11, sizeof *env);
	size_t k = 0, nown = 0;
	bool agent = !o->pty;
	bool inject = o->pty && o->startup != ST_STARTUP_RC;
	const char *orig_env = NULL;
	bool histfile = false;
	for (char *const *e = base; *e; e++) {
		if (has_key(*e, "STING") || has_key(*e, "STING_NONCE") || has_key(*e, "STING_NO_USER_RC") ||
		    has_key(*e, "STING_INJECT") || has_key(*e, "STING_RCFILE") || has_key(*e, "STING_ORIG_ENV") ||
		    has_key(*e, "STING_UNEXPORT_HISTFILE"))
			continue;
		if (agent && has_key(*e, "TERM"))
			continue;
		if (inject && has_key(*e, "ENV")) {
			orig_env = *e + 4;
			continue;
		}
		if (has_key(*e, "HISTFILE"))
			histfile = true;
		env[k++] = *e;
	}
	env[k++] = "STING=1";
	env[k++] = nonce_var;
	if (o->no_user_rc || agent)
		env[k++] = "STING_NO_USER_RC=1";
	if (agent)
		env[k++] = "TERM=dumb";
	if (o->pty && o->startup == ST_STARTUP_RC && o->rcfile)
		env[k++] = own[nown++] = env_var("STING_RCFILE", o->rcfile);
	if (inject) {
		env[k++] = "ENV=" ST_SHELL_RC_PATH;
		env[k++] = own[nown++] = env_var("STING_INJECT", inject_name[o->startup]);
		if (orig_env)
			env[k++] = own[nown++] = env_var("STING_ORIG_ENV", orig_env);
		if (!histfile) {
			const char *h = home_dir(base);
			char *v = st_xmalloc(strlen(h) + sizeof "HISTFILE=/.bash_history");
			snprintf(v, strlen(h) + sizeof "HISTFILE=/.bash_history", "HISTFILE=%s/.bash_history", h);
			env[k++] = own[nown++] = v;
			env[k++] = "STING_UNEXPORT_HISTFILE=1";
		}
	}
	env[k] = NULL;
	return env;
}

/* ---- output scanning ---- */

static void emit_output(st_shell *sh, const char *p, size_t n)
{
	if (!n || !sh->o.on_output)
		return;
	sh->in_cb = true;
	sh->o.on_output(sh->o.ud, p, n);
	sh->in_cb = false;
}

static void parse_state(st_shell *sh, const char *rec, size_t n)
{
	st_arena_free(sh->state_arena);
	sh->state_arena = st_arena_new(n + 256);
	st_arena *a = sh->state_arena;
	const char *f[5] = {"", "", "", "", ""};
	size_t fl[5] = {0};
	size_t i = 0;
	const char *start = rec;
	for (const char *p = rec; p <= rec + n && i < 5; p++) {
		if (p == rec + n || *p == 0x1f) {
			f[i] = start;
			fl[i] = (size_t)(p - start);
			i++;
			start = p + 1;
		}
	}
	sh->state.status = atoi(st_arena_strndup(a, f[0], fl[0]));
	sh->state.cwd = st_arena_strndup(a, f[1], fl[1]);
	sh->state.path = st_arena_strndup(a, f[2], fl[2]);
	for (int which = 0; which < 2; which++) {
		const char *s = f[3 + which];
		size_t sn = fl[3 + which];
		size_t cnt = 0;
		if (sn) {
			cnt = 1;
			for (size_t j = 0; j < sn; j++)
				cnt += s[j] == 0x1e;
		}
		const char **arr = st_arena_alloc(a, (cnt + 1) * sizeof *arr);
		size_t k = 0, from = 0;
		for (size_t j = 0; sn && j <= sn; j++) {
			if (j == sn || s[j] == 0x1e) {
				arr[k++] = st_arena_strndup(a, s + from, j - from);
				from = j + 1;
			}
		}
		if (which == 0) {
			sh->state.functions = arr;
			sh->state.n_functions = cnt;
		} else {
			sh->state.aliases = arr;
			sh->state.n_aliases = cnt;
		}
	}
	sh->have_state = true;
}

/* Pair barriers with state records; each pair finishes one command. */
static void try_complete(st_shell *sh)
{
	while (sh->barriers && !sh->free_req) {
		char *nul = memchr(sh->state_raw.p ? sh->state_raw.p : "", 0, sh->state_raw.n);
		if (!sh->state_raw.n || !nul)
			return;
		size_t len = (size_t)(nul - sh->state_raw.p);
		parse_state(sh, sh->state_raw.p, len);
		memmove(sh->state_raw.p, nul + 1, sh->state_raw.n - len - 1);
		sh->state_raw.n -= len + 1;
		sh->barriers--;
		sh->busy = false;
		if (sh->o.on_done) {
			sh->in_cb = true;
			sh->o.on_done(sh->o.ud, &sh->state);
			sh->in_cb = false;
		}
	}
}

/* Length of the barrier at p (n bytes available): >0 complete barrier
 * length with *status set, 0 = not a barrier, -1 = incomplete prefix. */
static long match_barrier(const st_shell *sh, const char *p, size_t n, int *status)
{
	size_t m = n < sh->nbarrier ? n : sh->nbarrier;
	if (memcmp(p, sh->barrier, m))
		return 0;
	if (n < sh->nbarrier)
		return -1;
	size_t i = sh->nbarrier;
	int v = 0;
	bool neg = false, digits = false;
	if (i < n && p[i] == '-') {
		neg = true;
		i++;
	}
	for (; i < n && i - sh->nbarrier < 12; i++) {
		if (p[i] >= '0' && p[i] <= '9') {
			v = v * 10 + (p[i] - '0');
			digits = true;
			continue;
		}
		if (p[i] == '\a' && digits) {
			*status = neg ? -v : v;
			return (long)(i + 1);
		}
		return 0;
	}
	return i - sh->nbarrier < 12 ? -1 : 0;
}

/* Scan buf (tail already prepended), forward everything that is not part
 * of a barrier, keep a possible barrier prefix at the end as the tail. */
static void scan(st_shell *sh, char *buf, size_t n)
{
	size_t from = 0, i = 0;
	while (i < n && !sh->free_req) {
		char *esc = memchr(buf + i, '\033', n - i);
		if (!esc)
			break;
		i = (size_t)(esc - buf);
		int status = 0;
		long m = match_barrier(sh, buf + i, n - i, &status);
		if (m == 0) {
			i++;
			continue;
		}
		if (m < 0) {
			emit_output(sh, buf + from, i - from);
			sh->ntail = n - i;
			memcpy(sh->tail, buf + i, sh->ntail);
			return;
		}
		emit_output(sh, buf + from, i - from);
		i += (size_t)m;
		from = i;
		sh->barriers++;
		try_complete(sh);
	}
	if (!sh->free_req)
		emit_output(sh, buf + from, n - from);
	sh->ntail = 0;
}

static void finalize(st_shell *sh);
static void deliver_exit(st_shell *sh);

/* Read once from the output fd; returns false at EOF/EIO. */
static bool read_output(st_shell *sh)
{
	memcpy(sh->rbuf, sh->tail, sh->ntail);
	ssize_t r = read(sh->out_fd, sh->rbuf + sh->ntail, READ_CHUNK);
	if (r < 0 && (errno == EAGAIN || errno == EINTR))
		return true;
	if (r <= 0) {
		/* EOF / EIO (PTY slave closed): flush any held bytes as output. */
		size_t t = sh->ntail;
		sh->ntail = 0;
		emit_output(sh, sh->rbuf, t);
		return false;
	}
	size_t n = sh->ntail + (size_t)r;
	sh->ntail = 0;
	scan(sh, sh->rbuf, n);
	return true;
}

static void on_out(st_loop *l, int fd, uint32_t ev, void *ud)
{
	st_shell *sh = ud;
	if (!read_output(sh)) {
		st_loop_del_fd(l, sh->out_fd);
		sh->out_eof = true;
		if (sh->exit_pending)
			deliver_exit(sh);
	}
	if (sh->free_req)
		finalize(sh);
}

static void kill_group(pid_t pid, int sig)
{
	if (pid > 0 && kill(-pid, sig) < 0)
		kill(pid, sig);
}

static void on_state(st_loop *l, int fd, uint32_t ev, void *ud)
{
	st_shell *sh = ud;
	char buf[4096];
	ssize_t r = read(fd, buf, sizeof buf);
	if (r < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	if (r <= 0 || sh->state_raw.n + (size_t)r > MAX_STATE) {
		/* EOF on fd 4 ends the shell (spec/shell.md): hang bash up. */
		st_loop_del_fd(l, fd);
		sh->state_eof = true;
		if (!sh->exited)
			kill_group(sh->proc->pid, SIGHUP);
		return;
	}
	st_buf_put(&sh->state_raw, buf, (size_t)r);
	try_complete(sh);
	if (sh->free_req)
		finalize(sh);
}

static void flush_q(st_shell *sh, int fd, st_buf *q)
{
	while (q->n) {
		ssize_t w = write(fd, q->p, q->n);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			if (errno != EAGAIN)
				q->n = 0; /* reader gone: the exit path reports it */
			break;
		}
		memmove(q->p, q->p + w, q->n - (size_t)w);
		q->n -= (size_t)w;
	}
}

static void on_cmd_writable(st_loop *l, int fd, uint32_t ev, void *ud)
{
	st_shell *sh = ud;
	flush_q(sh, fd, &sh->cmdq);
	if (!sh->cmdq.n)
		st_loop_mod_fd(l, fd, 0);
}

static void on_master_writable(st_shell *sh)
{
	flush_q(sh, sh->out_fd, &sh->outq);
	if (!sh->outq.n && !sh->out_eof)
		st_loop_mod_fd(sh->loop, sh->out_fd, ST_EV_READ);
}

static void on_master(st_loop *l, int fd, uint32_t ev, void *ud)
{
	st_shell *sh = ud;
	if (ev & ST_EV_WRITE)
		on_master_writable(sh);
	if (ev & (ST_EV_READ | ST_EV_HUP | ST_EV_ERROR))
		on_out(l, fd, ev, ud);
}

static void deliver_exit(st_shell *sh)
{
	sh->exit_pending = false;
	if (sh->o.on_exit) {
		sh->in_cb = true;
		sh->o.on_exit(sh->o.ud, sh->exit_status);
		sh->in_cb = false;
	}
}

static void on_kill_timer(st_loop *l, void *ud)
{
	struct proc *p = ud;
	p->kill_timer = 0;
	kill_group(p->pid, SIGKILL);
}

static void on_child(st_loop *l, int pid, int status, void *ud)
{
	struct proc *p = ud;
	if (p->kill_timer)
		st_loop_cancel_timer(l, p->kill_timer);
	p->kill_timer = 0;
	st_shell *sh = p->sh;
	if (!sh) {
		free(p);
		return;
	}
	sh->exited = true;
	sh->exit_status = status;
	sh->busy = false;
	/* Deliver every output byte bash wrote before exiting first. */
	if (!sh->out_eof) {
		int fl = fcntl(sh->out_fd, F_GETFL);
		fcntl(sh->out_fd, F_SETFL, fl | O_NONBLOCK);
		for (int i = 0; i < 256 && !sh->free_req; i++) {
			memcpy(sh->rbuf, sh->tail, sh->ntail);
			ssize_t r = read(sh->out_fd, sh->rbuf + sh->ntail, READ_CHUNK);
			if (r <= 0) {
				size_t t = sh->ntail;
				sh->ntail = 0;
				emit_output(sh, sh->rbuf, t);
				break;
			}
			size_t n = sh->ntail + (size_t)r;
			sh->ntail = 0;
			scan(sh, sh->rbuf, n);
		}
	}
	if (!sh->free_req)
		deliver_exit(sh);
	if (sh->free_req)
		finalize(sh);
}

static int set_nonblock(int fd)
{
	int fl = fcntl(fd, F_GETFL);
	return fl < 0 ? -1 : fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

st_shell *st_shell_start(st_loop *loop, const st_shell_opts *opts)
{
	st_shell *sh = st_xcalloc(1, sizeof *sh);
	sh->loop = loop;
	sh->o = *opts;
	sh->out_fd = sh->cmd_fd = sh->state_fd = -1;
	int rc = -1;
	sh->busy = true; /* until the startup barrier */
	int child_out = -1, cmdp[2] = {-1, -1}, statep[2] = {-1, -1}, devnull = -1;
	char nonce_var[32];

	/* Agent shells (and no_user_rc ones) never read the user's files. */
	if (!sh->o.pty || sh->o.no_user_rc) {
		sh->o.startup = ST_STARTUP_RC;
		sh->o.rcfile = NULL;
	}
	if (sh->o.startup != ST_STARTUP_RC && sh->o.spawn) {
		st_seterr("shell: login and --norc startup need the host spawner");
		free(sh);
		return NULL;
	}

	unsigned char rnd[8];
	if (st_random_bytes(rnd, sizeof rnd) < 0) {
		st_seterr("shell random: %s", strerror(errno));
		goto fail;
	}
	char nonce[17];
	for (int i = 0; i < 8; i++)
		snprintf(nonce + 2 * i, 3, "%02x", rnd[i]);
	sh->nbarrier = (size_t)snprintf(sh->barrier, sizeof sh->barrier, "\033]6973;%s;", nonce);
	snprintf(nonce_var, sizeof nonce_var, "STING_NONCE=%s", nonce);

	if (sh->o.pty) {
		sh->out_fd = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
		if (sh->out_fd < 0 || grantpt(sh->out_fd) < 0 || unlockpt(sh->out_fd) < 0) {
			st_seterr("pty: %s", strerror(errno));
			goto fail;
		}
		char name[128];
		if (st_shell_ptsname(sh->out_fd, name, sizeof name) < 0) {
			st_seterr("ptsname: %s", strerror(errno));
			goto fail;
		}
		child_out = open(name, O_RDWR | O_NOCTTY | O_CLOEXEC);
		if (child_out < 0) {
			st_seterr("open %s: %s", name, strerror(errno));
			goto fail;
		}
		snprintf(sh->pts, sizeof sh->pts, "%s", name);
		/* The user's terminal modes: those saved before Sting switched
		 * the terminal to raw mode, else the tty's current ones, else the
		 * kernel's cooked defaults (spec/shell.md). */
		const struct termios *saved = st_term_saved();
		struct termios tio;
		if (saved)
			tcsetattr(child_out, TCSANOW, saved);
		else if (isatty(0) && tcgetattr(0, &tio) == 0)
			tcsetattr(child_out, TCSANOW, &tio);
		if (sh->o.rows && sh->o.cols) {
			struct winsize ws = {.ws_row = sh->o.rows, .ws_col = sh->o.cols};
			ioctl(sh->out_fd, TIOCSWINSZ, &ws);
		}
	} else {
		int op[2];
		if (st_pipe_cloexec(op) < 0) {
			st_seterr("pipe: %s", strerror(errno));
			goto fail;
		}
		sh->out_fd = op[0];
		child_out = op[1];
		devnull = open("/dev/null", O_RDONLY | O_CLOEXEC);
		if (devnull < 0) {
			st_seterr("/dev/null: %s", strerror(errno));
			goto fail;
		}
	}
	if (st_pipe_cloexec(cmdp) < 0 || st_pipe_cloexec(statep) < 0) {
		st_seterr("pipe: %s", strerror(errno));
		goto fail;
	}
	rc = make_rc();
	if (rc < 0)
		goto fail;
	/* spec/shell.md "Startup files": a login bash never reads --rcfile, so
	 * login sessions and --norc start in posix mode, which reads only $ENV
	 * (build_env points it at fd 5); sting.bash leaves posix mode again. */
	char *own[4] = {0};
	char **env = build_env(&sh->o, nonce_var, own);
	char *bash = (char *)(sh->o.bash ? sh->o.bash : "bash");
	char *rc_argv[] = {bash, "--rcfile", ST_SHELL_RC_PATH, "-i", NULL};
	char *posix_argv[] = {bash, "--posix", "-i", NULL};
	char *login_argv[] = {"-bash", "--posix", "-i", NULL};
	char **argv = sh->o.startup == ST_STARTUP_RC     ? rc_argv
		      : sh->o.startup == ST_STARTUP_NORC ? posix_argv
							 : login_argv;
	int fds[6] = {sh->o.pty ? child_out : devnull, child_out, child_out, cmdp[0], statep[1], rc};
	st_spawn_fn spawn = sh->o.spawn ? sh->o.spawn : host_spawn;
	pid_t pid = spawn(sh->o.spawn ? sh->o.spawn_ud : bash, argv, env, sh->o.dir, fds, 6, true, sh->o.pty);
	free(env);
	sh->o.env = NULL; /* used only here */
	for (int i = 0; i < 4; i++)
		free(own[i]);
	close_fd(&child_out);
	close_fd(&devnull);
	close_fd(&cmdp[0]);
	close_fd(&statep[1]);
	close_fd(&rc);
	if (pid < 0)
		goto fail;
	sh->cmd_fd = cmdp[1];
	sh->state_fd = statep[0];
	set_nonblock(sh->out_fd);
	set_nonblock(sh->cmd_fd);
	set_nonblock(sh->state_fd);
	sh->rbuf = st_xmalloc(READ_CHUNK + BARRIER_MAX);
	sh->proc = st_xcalloc(1, sizeof *sh->proc);
	sh->proc->loop = loop;
	sh->proc->sh = sh;
	sh->proc->pid = pid;
	if (st_loop_watch_child(loop, pid, on_child, sh->proc) < 0) {
		kill_group(pid, SIGKILL);
		st_wait_child(pid, NULL, 0);
		free(sh->proc);
		free(sh->rbuf);
		goto fail;
	}
	if (st_loop_add_fd(loop, sh->out_fd, ST_EV_READ, on_master, sh) < 0 ||
	    st_loop_add_fd(loop, sh->cmd_fd, 0, on_cmd_writable, sh) < 0 ||
	    st_loop_add_fd(loop, sh->state_fd, ST_EV_READ, on_state, sh) < 0) {
		char msg[512];
		snprintf(msg, sizeof msg, "%s", st_errmsg());
		st_shell_free(sh);
		st_seterr("%s", msg);
		return NULL;
	}
	return sh;
fail:
	close_fd(&child_out);
	close_fd(&devnull);
	close_fd(&cmdp[0]);
	close_fd(&cmdp[1]);
	close_fd(&statep[0]);
	close_fd(&statep[1]);
	close_fd(&sh->out_fd);
	close_fd(&rc);
	free(sh);
	return NULL;
}

int st_shell_run(st_shell *sh, const char *cmd)
{
	if (sh->exited || sh->cmd_fd < 0) {
		st_seterr("shell: exited");
		return -1;
	}
	if (sh->busy) {
		st_seterr("shell: a command is already running");
		return -1;
	}
	/* A C string cannot carry NUL, so the record is always well formed. */
	st_buf_put(&sh->cmdq, cmd, strlen(cmd) + 1);
	sh->busy = true;
	flush_q(sh, sh->cmd_fd, &sh->cmdq);
	if (sh->cmdq.n)
		st_loop_mod_fd(sh->loop, sh->cmd_fd, ST_EV_WRITE);
	return 0;
}

int st_shell_write(st_shell *sh, const void *data, size_t n)
{
	if (!sh->o.pty || sh->exited || sh->out_eof) {
		st_seterr("shell: no PTY input");
		return -1;
	}
	if (sh->outq.n + n > MAX_STATE) {
		st_seterr("shell: PTY input backlog full");
		return -1;
	}
	st_buf_put(&sh->outq, data, n);
	flush_q(sh, sh->out_fd, &sh->outq);
	if (sh->outq.n)
		st_loop_mod_fd(sh->loop, sh->out_fd, ST_EV_READ | ST_EV_WRITE);
	return 0;
}

int st_shell_resize(st_shell *sh, uint16_t rows, uint16_t cols)
{
	if (!sh->o.pty) {
		st_seterr("shell: not a PTY");
		return -1;
	}
	struct winsize ws = {.ws_row = rows, .ws_col = cols};
	if (ioctl(sh->out_fd, TIOCSWINSZ, &ws) < 0) {
		st_seterr("TIOCSWINSZ: %s", strerror(errno));
		return -1;
	}
	sh->o.rows = rows;
	sh->o.cols = cols;
	return 0;
}

int st_shell_interrupt(st_shell *sh)
{
	if (sh->exited) {
		st_seterr("shell: exited");
		return -1;
	}
	if (sh->o.pty) {
		/* Exactly what Ctrl-C on a terminal does: the line discipline
		 * signals the PTY's foreground process group. */
		pid_t pg = tcgetpgrp(sh->out_fd);
		if (pg > 0 && kill(-pg, SIGINT) == 0)
			return 0;
		kill_group(sh->proc->pid, SIGINT);
		return 0;
	}
	/* Pipe shells have no job control: every command shares bash's group. */
	kill_group(sh->proc->pid, SIGINT);
	return 0;
}

bool st_shell_busy(const st_shell *sh)
{
	return sh->busy;
}

void st_shell_close_input(st_shell *sh)
{
	if (sh->cmd_fd < 0)
		return;
	st_loop_del_fd(sh->loop, sh->cmd_fd);
	close_fd(&sh->cmd_fd);
	sh->cmdq.n = 0;
}

int st_shell_take_typeahead(st_shell *sh, st_buf *out)
{
	if (!sh->pts[0])
		return 0;
	int fd = open(sh->pts, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		st_seterr("open %s: %s", sh->pts, strerror(errno));
		return -1;
	}
	struct termios t;
	if (tcgetattr(fd, &t) < 0) {
		st_seterr("tcgetattr %s: %s", sh->pts, strerror(errno));
		close(fd);
		return -1;
	}
	/* In canonical mode a partial line is not readable; switch to
	 * non-canonical, non-blocking reads for the drain, then restore. */
	struct termios raw = t;
	raw.c_lflag &= ~(tcflag_t)ICANON;
	raw.c_cc[VMIN] = 0;
	raw.c_cc[VTIME] = 0;
	if (tcsetattr(fd, TCSANOW, &raw) < 0) {
		st_seterr("tcsetattr %s: %s", sh->pts, strerror(errno));
		close(fd);
		return -1;
	}
	char buf[4096];
	size_t start = out->n;
	while (out->n - start < (1u << 20)) {
		ssize_t r = read(fd, buf, sizeof buf);
		if (r <= 0)
			break;
		st_buf_put(out, buf, (size_t)r);
	}
	int rc = 0;
	if (tcsetattr(fd, TCSANOW, &t) < 0) {
		st_seterr("tcsetattr %s: %s", sh->pts, strerror(errno));
		rc = -1;
	}
	close(fd);
	return rc;
}

const st_shell_state *st_shell_last_state(const st_shell *sh)
{
	return sh->have_state ? &sh->state : NULL;
}

pid_t st_shell_pid(const st_shell *sh)
{
	return sh->proc ? sh->proc->pid : -1;
}

void st_shell_set_callbacks(st_shell *sh, void *ud, void (*on_output)(void *, const char *, size_t),
			    void (*on_done)(void *, const st_shell_state *), void (*on_exit)(void *, int))
{
	sh->o.ud = ud;
	sh->o.on_output = on_output;
	sh->o.on_done = on_done;
	sh->o.on_exit = on_exit;
}

static void finalize(st_shell *sh)
{
	struct proc *p = sh->proc;
	if (sh->out_fd >= 0)
		st_loop_del_fd(sh->loop, sh->out_fd);
	if (sh->cmd_fd >= 0)
		st_loop_del_fd(sh->loop, sh->cmd_fd);
	if (sh->state_fd >= 0)
		st_loop_del_fd(sh->loop, sh->state_fd);
	close_fd(&sh->out_fd);
	close_fd(&sh->cmd_fd);
	close_fd(&sh->state_fd);
	if (p) {
		p->sh = NULL;
		if (!sh->exited) {
			/* Hang up: bash forwards SIGHUP to its jobs and exits; SIGTERM
			 * reaches agent commands (bash itself ignores it when
			 * interactive); SIGKILL after 2 s; the watch reaps. */
			kill_group(p->pid, SIGHUP);
			kill_group(p->pid, SIGTERM);
			kill_group(p->pid, SIGCONT);
			p->kill_timer = st_loop_timer(sh->loop, KILL_GRACE_NS, on_kill_timer, p);
		} else {
			free(p); /* already reaped by on_child */
		}
	}
	st_arena_free(sh->state_arena);
	st_buf_free(&sh->state_raw);
	st_buf_free(&sh->outq);
	st_buf_free(&sh->cmdq);
	free(sh->rbuf);
	free(sh);
}

void st_shell_free(st_shell *sh)
{
	if (!sh)
		return;
	if (sh->in_cb) {
		sh->free_req = true; /* finished when the callback returns */
		return;
	}
	finalize(sh);
}
