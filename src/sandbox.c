/* sandbox.c - rootless RAM overlay sandboxes (spec/protocol.md section 9,
 * spec/env.md section 8): the side in Sting's process (Go:
 * sandbox/template.go, sandbox.go, diff.go, ignore.go). The template
 * process, the inits and the started processes are in sandbox_tmpl.c;
 * sandbox.h describes the design.
 *
 * Sting holds, per sandbox, the init's pidfd and its end of the init's
 * socket (closing it shuts the sandbox down) and O_PATH descriptors of the
 * upper layers the init handed over: Diff and Apply walk the project's
 * upper layer through it, with no access to the sandbox's mount namespace
 * needed. Whiteouts are character devices 0/0; opaque directories carry
 * the xattr "overlay.opaque" = "y", which with the userxattr mount option
 * lives in the "user." namespace
 * (reference/todo/docs/git.kernel.org/Documentation__filesystems__overlayfs.rst:147-156,
 * :882-884).
 */
#include "sting/sandbox.h"
#include "sandbox_internal.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

extern char **environ;

#ifndef SYS_pidfd_send_signal
#define SYS_pidfd_send_signal 424
#endif

#define MAX_SPAWN_FDS 64

/* PATH inside every env sandbox (spec/env.md 4.3). */
#define ENV_PATH "/nix/profile/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"

struct st_template {
	pthread_mutex_t mu; /* one request at a time; guards everything below */
	int refs;           /* 1 until closed, plus one per sandbox */
	bool closed;
	pid_t pid;
	int ctl;
	struct sb_tmpl_conf c; /* owned strings */
	char *home, *user;     /* $HOME and $USER inside sandboxes */
	int64_t budget;
	st_cgroup_tree *cg;
	char *cg_reason;
	int leaf_n;
	st_sandbox **sbs; /* sandboxes not freed yet */
	size_t nsbs;
};

struct at_close {
	void (*fn)(void *ud);
	void *ud;
};

struct st_sandbox {
	char *lower; /* absolute, resolved */
	st_template *t;
	bool own; /* t was started for this sandbox alone (st_sandbox_new) */
	bool env;
	pid_t init;  /* in Sting's PID namespace */
	int pidfd;   /* init's pidfd */
	int ctl;     /* init's socket; closing it shuts init down */
	pthread_mutex_t mu; /* one request on ctl at a time */
	int upper;   /* O_PATH: the project's upper layer */
	int rupper;  /* O_PATH: env mode: the root's upper layer, else -1 */
	int64_t size;
	char *env_id, *tree;
	st_cgroup_leaf *leaf;
	struct at_close *atc;
	size_t natc;
};

/* ---------------------------------------------------------------- utils */

static char *xstrdup(const char *s)
{
	return st_xstrndup(s ? s : "", s ? strlen(s) : 0);
}

static char **strv_dup(const char *const *v, size_t n)
{
	char **o = st_xcalloc(n + 1, sizeof *o);
	for (size_t i = 0; i < n; i++)
		o[i] = xstrdup(v[i]);
	return o;
}

static void reap(pid_t pid)
{
	while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {
	}
}

/* Go path.Clean / filepath.Clean (slash-separated). */
static void clean_path(const char *in, st_buf *out)
{
	bool abs = in[0] == '/';
	st_buf_reset(out);
	if (abs)
		st_buf_putc(out, '/');
	size_t root = out->n;
	for (const char *s = in; *s;) {
		while (*s == '/')
			s++;
		const char *e = strchr(s, '/');
		size_t n = e ? (size_t)(e - s) : strlen(s);
		if (n == 0)
			break;
		if (n == 1 && s[0] == '.') {
			/* skip */
		} else if (n == 2 && s[0] == '.' && s[1] == '.') {
			size_t k = out->n;
			bool dotdot = k >= root + 2 && out->p[k - 1] == '.' && out->p[k - 2] == '.' &&
				      (k == root + 2 || out->p[k - 3] == '/');
			if (k > root && !dotdot) {
				while (k > root && out->p[k - 1] != '/')
					k--;
				if (k > root)
					k--;
				out->n = k;
				out->p[k] = '\0';
			} else if (!abs) {
				if (out->n > root)
					st_buf_putc(out, '/');
				st_buf_puts(out, "..");
			}
		} else {
			if (out->n > root)
				st_buf_putc(out, '/');
			st_buf_put(out, s, n);
		}
		s += n;
	}
	if (out->n == 0)
		st_buf_putc(out, '.');
}

/* lower made absolute and resolved (Go filepath.Abs + EvalSymlinks):
 * malloc'd, or NULL with st_err. */
static char *resolve_dir(const char *lower)
{
	st_buf in = {0}, abs = {0};
	if (lower[0] != '/') {
		char cwd[PATH_MAX];
		if (!getcwd(cwd, sizeof cwd)) {
			char t[128];
			st_seterr("sandbox: getwd: %s", sb_errtext(errno, t));
			return NULL;
		}
		st_buf_printf(&in, "%s/%s", cwd, lower);
	} else {
		st_buf_puts(&in, lower);
	}
	clean_path(in.p, &abs);
	st_buf_free(&in);
	char *r = realpath(abs.p, NULL);
	if (!r) {
		int e = errno;
		/* The component EvalSymlinks stops at. */
		char *p = abs.p;
		for (size_t i = 1; i <= abs.n; i++) {
			if (p[i] != '/' && p[i] != '\0')
				continue;
			char c = p[i];
			p[i] = '\0';
			struct stat st;
			if (lstat(p, &st) < 0) {
				e = errno;
				break;
			}
			p[i] = c;
		}
		char t[128];
		st_seterr("sandbox: lstat %s: %s", p, sb_errtext(e, t));
	}
	st_buf_free(&abs);
	return r;
}

/* Go hostNames: the caller's user and group names from the host's
 * passwd and group files, else $USER, else "user" (spec/env.md 8.3). */
static char *db_name(const char *file, unsigned id)
{
	FILE *f = fopen(file, "re");
	if (!f)
		return NULL;
	char want[16], *line = NULL, *out = NULL;
	size_t cap = 0;
	snprintf(want, sizeof want, "%u", id);
	while (!out && getline(&line, &cap, f) > 0) {
		line[strcspn(line, "\n")] = '\0';
		char *f1 = strchr(line, ':');
		char *f2 = f1 ? strchr(f1 + 1, ':') : NULL;
		if (!f2 || f1 == line)
			continue;
		char *end = strchr(f2 + 1, ':');
		size_t n = end ? (size_t)(end - f2 - 1) : strlen(f2 + 1);
		if (n == strlen(want) && !strncmp(f2 + 1, want, n))
			out = st_xstrndup(line, (size_t)(f1 - line));
	}
	free(line);
	fclose(f);
	return out;
}

/* Go homeDir: $HOME (absolute, symlinks resolved) when it is a directory
 * other than "/", else "". */
static char *home_dir(void)
{
	const char *h = getenv("HOME");
	char *r = h && h[0] ? resolve_dir(h) : NULL;
	struct stat st;
	if (!r || !strcmp(r, "/") || stat(r, &st) < 0 || !S_ISDIR(st.st_mode)) {
		free(r);
		return xstrdup("");
	}
	return r;
}

/* Go runtimeDir: $XDG_RUNTIME_DIR, else /run/user/<uid>, when it is a
 * directory other than "/", else "". */
static char *runtime_dir(void)
{
	const char *d = getenv("XDG_RUNTIME_DIR");
	char buf[64];
	if (!d || !d[0]) {
		snprintf(buf, sizeof buf, "/run/user/%u", (unsigned)getuid());
		d = buf;
	}
	char *r = resolve_dir(d);
	struct stat st;
	if (!r || !strcmp(r, "/") || stat(r, &st) < 0 || !S_ISDIR(st.st_mode)) {
		free(r);
		return xstrdup("");
	}
	return r;
}

/* pct percent of MemAvailable, ⌊X × N / 100⌋ (spec/env.md 8.5). */
static int64_t mem_share(int pct)
{
	FILE *f = fopen("/proc/meminfo", "re");
	if (!f) {
		char t[128];
		st_seterr("sandbox: open /proc/meminfo: %s", sb_errtext(errno, t));
		return -1;
	}
	char line[256];
	long long kb = -1;
	while (fgets(line, sizeof line, f))
		if (sscanf(line, "MemAvailable: %lld kB", &kb) == 1)
			break;
	fclose(f);
	if (kb < 0) {
		st_seterr("sandbox: MemAvailable missing from /proc/meminfo");
		return -1;
	}
	return (int64_t)kb * 1024 * pct / 100;
}

static void free_conf(struct sb_tmpl_conf *c)
{
	free(c->name);
	free(c->group);
	free(c->home);
	free(c->inside_home);
	sb_strv_free(c->home_files, c->n_home_files);
	sb_strv_free(c->host_paths, c->n_host_paths);
	free(c->ram_tier);
	free(c->disk_tier);
	free(c->root_dir);
	free(c->runtime_dir);
}

/* ------------------------------------------------------------ template */

static void tmpl_unref(st_template *t)
{
	pthread_mutex_lock(&t->mu);
	bool last = --t->refs == 0;
	pthread_mutex_unlock(&t->mu);
	if (!last)
		return;
	st_cgroup_close(t->cg);
	free(t->cg_reason);
	free(t->home);
	free(t->user);
	free(t->sbs);
	free_conf(&t->c);
	pthread_mutex_destroy(&t->mu);
	free(t);
}

static void remove_root(st_template *t)
{
	if (t->c.env && t->c.root_dir[0])
		rmdir(t->c.root_dir);
}

/* Sends req and receives the template's reply; mu held. 1 with the reply,
 * 0 when the template is gone. */
static int tmpl_call(st_template *t, const st_buf *req, const int *fds, int nfds, st_buf *rep, int *rfds,
		     int *nr)
{
	*nr = 0;
	if (t->closed || sb_send(t->ctl, req->p, req->n, fds, nfds) < 0)
		return 0;
	return sb_recv(t->ctl, rep, rfds, nr, 2) == 1 && rep->n > 0 ? 1 : 0;
}

st_template *st_template_start(const st_template_conf *cf)
{
	st_template *t = st_xcalloc(1, sizeof *t);
	pthread_mutex_init(&t->mu, NULL);
	t->refs = 1;
	t->ctl = -1;
	struct sb_tmpl_conf *c = &t->c;
	c->env = cf->env;
	c->self = cf->self;
	c->uid = getuid();
	c->gid = getgid();
	c->home_files = strv_dup(cf->home_files, cf->n_home_files);
	c->n_home_files = cf->n_home_files;
	c->host_paths = strv_dup(cf->host_paths, cf->n_host_paths);
	c->n_host_paths = cf->n_host_paths;
	c->ram_tier = xstrdup(cf->ram_tier);
	c->disk_tier = xstrdup(cf->disk_tier);
	c->root_dir = xstrdup(cf->root_dir);
	c->runtime_dir = cf->env ? xstrdup("") : runtime_dir();
	t->budget = cf->budget;
	const char *fallback = getenv("USER");
	if (!fallback || !fallback[0])
		fallback = "user";
	c->name = db_name("/etc/passwd", (unsigned)c->uid);
	c->group = db_name("/etc/group", (unsigned)c->gid);
	if (!c->name)
		c->name = xstrdup(fallback);
	if (!c->group)
		c->group = xstrdup(fallback);
	c->home = home_dir();
	t->home = xstrdup(c->home);
	t->user = xstrdup(c->name);
	int sv[2] = {-1, -1};
	if (c->env) {
		free(t->home);
		free(t->user);
		t->home = xstrdup("/root");
		t->user = xstrdup("root");
		if (c->self) {
			const char *h = getenv("HOME");
			if (!h || h[0] != '/') {
				st_seterr("sandbox: $HOME is not set");
				goto fail;
			}
			st_buf b = {0};
			clean_path(h, &b);
			free(t->home);
			t->home = xstrdup(b.p);
			st_buf_free(&b);
			free(t->user);
			t->user = xstrdup(c->name);
		}
		for (size_t i = 0; i < c->n_host_paths; i++) {
			const char *p = c->host_paths[i];
			struct stat st;
			if (sb_reserved(p)) {
				st_seterr("sandbox: %s: reserved inside the sandbox", p);
				goto fail;
			}
			if (stat(p, &st) < 0) {
				st_seterr("sandbox: env.host_paths: %s: no such file or directory", p);
				goto fail;
			}
		}
		/* os.MkdirAll(RootDir, 0700) */
		st_buf b = {0};
		clean_path(c->root_dir[0] ? c->root_dir : ".", &b);
		for (size_t i = 1; i <= b.n; i++) {
			if (b.p[i] != '/' && b.p[i] != '\0')
				continue;
			char ch = b.p[i];
			b.p[i] = '\0';
			struct stat st;
			if (stat(b.p, &st) < 0 && (mkdir(b.p, 0700) < 0 && errno != EEXIST)) {
				char e[128];
				st_seterr("sandbox: mkdir %s: %s", b.p, sb_errtext(errno, e));
				st_buf_free(&b);
				goto fail;
			}
			b.p[i] = ch;
		}
		st_buf_free(&b);
	}
	c->inside_home = xstrdup(t->home);
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) < 0) {
		char e[128];
		st_seterr("sandbox: socketpair: %s", sb_errtext(errno, e));
		goto fail;
	}
	pid_t pid = fork();
	if (pid == 0) {
		close(sv[0]);
		sb_template_main(c, sv[1]);
	}
	int fe = errno;
	close(sv[1]);
	t->ctl = sv[0];
	if (pid < 0) {
		st_buf b = {0};
		sb_clone_err(&b, fe);
		st_seterr("%s", b.p);
		st_buf_free(&b);
		goto fail;
	}
	t->pid = pid;
	/* The scope must hold the template before it clones anything; the
	 * template mounts meanwhile and enters the scope before it pivots. */
	bool use = false;
	if (t->budget > 0) {
		if (st_cgroup_start_scope(pid, (uint64_t)t->budget) == 0)
			t->cg = st_cgroup_open(pid);
		if (!t->cg)
			t->cg_reason = xstrdup(st_errmsg());
		use = t->cg != NULL;
	}
	st_buf req = {0}, rep = {0};
	st_buf_putc(&req, SB_T_CGROUP);
	sb_put_u64(&req, use);
	sb_send(t->ctl, req.p, req.n, NULL, 0); /* a failure shows in the reply */
	int r = sb_recv(t->ctl, &rep, NULL, NULL, 0);
	sb_dec d = {rep.p ? rep.p + 1 : NULL, rep.n ? rep.n - 1 : 0, false};
	if (r <= 0) {
		char e[128];
		st_seterr("sandbox: template exited during setup: %s", r == 0 ? "EOF" : sb_errtext(errno, e));
	} else if (rep.p[0] == SB_T_USERNS) {
		st_buf b = {0};
		sb_clone_err(&b, (int)sb_get_u64(&d));
		st_seterr("%s", b.p);
		st_buf_free(&b);
	} else if (rep.p[0] == SB_T_FAIL) {
		st_seterr("sandbox: %s", sb_get_str(&d));
	} else if (rep.p[0] != SB_T_READY) {
		st_seterr("sandbox: malformed control message");
	} else {
		const char *reason = sb_get_str(&d);
		if (reason[0] && t->cg) {
			st_cgroup_close(t->cg);
			t->cg = NULL;
			free(t->cg_reason);
			t->cg_reason = xstrdup(reason);
		}
		r = 2;
	}
	st_buf_free(&req);
	st_buf_free(&rep);
	if (r != 2) {
		close(t->ctl);
		t->ctl = -1;
		kill(pid, SIGKILL);
		reap(pid);
		goto fail;
	}
	if (!t->cg_reason)
		t->cg_reason = xstrdup("");
	return t;
fail:
	if (t->ctl >= 0)
		close(t->ctl);
	remove_root(t);
	t->closed = true;
	tmpl_unref(t);
	return NULL;
}

void st_template_close(st_template *t)
{
	if (!t)
		return;
	pthread_mutex_lock(&t->mu);
	if (t->closed) {
		pthread_mutex_unlock(&t->mu);
		return;
	}
	t->closed = true;
	close(t->ctl); /* the template kills every init and exits */
	t->ctl = -1;
	pthread_mutex_unlock(&t->mu);
	reap(t->pid);
	remove_root(t);
	tmpl_unref(t);
}

const char *st_template_cgroup_reason(const st_template *t)
{
	return t->cg_reason;
}

st_cgroup_tree *st_template_cgroup(const st_template *t)
{
	return t->cg;
}

bool st_template_env(const st_template *t)
{
	return t->c.env;
}

const char *st_template_home(const st_template *t)
{
	return t->home;
}

const char *st_template_user(const st_template *t)
{
	return t->user;
}

pid_t st_template_pid(const st_template *t)
{
	return t->pid;
}

static bool init_alive(const st_sandbox *sb)
{
	struct pollfd p = {sb->pidfd, POLLIN, 0};
	return poll(&p, 1, 0) == 0;
}

int st_template_live(st_template *t)
{
	pthread_mutex_lock(&t->mu);
	int n = 0;
	for (size_t i = 0; i < t->nsbs; i++)
		n += init_alive(t->sbs[i]);
	pthread_mutex_unlock(&t->mu);
	return n;
}

const char *const *st_template_host_paths(const st_template *t, size_t *n)
{
	*n = t->c.n_host_paths;
	return (const char *const *)t->c.host_paths;
}

char **st_template_identity_paths(const st_template *t, size_t *n)
{
	size_t k = 0, cap = 4 + t->c.n_home_files;
	char **v = st_xcalloc(cap + 1, sizeof *v);
	v[k++] = xstrdup("etc/hosts");
	v[k++] = xstrdup("etc/resolv.conf");
	if (t->c.self) {
		v[k++] = xstrdup("etc/passwd");
		v[k++] = xstrdup("etc/group");
	}
	st_buf in = {0}, out = {0};
	for (size_t i = 0; i < t->c.n_home_files; i++) {
		st_buf_reset(&in);
		st_buf_printf(&in, "%s/%s", t->home + 1, t->c.home_files[i]);
		clean_path(in.p, &out);
		v[k++] = xstrdup(out.p);
	}
	st_buf_free(&in);
	st_buf_free(&out);
	*n = k;
	return v;
}

int64_t st_template_size(const st_template *t, const st_sandbox_opts *o)
{
	int64_t size = o ? o->size_bytes : 0;
	if (size == 0) {
		int pct = o && o->size_percent ? o->size_percent : 50;
		size = mem_share(pct);
		if (size < 0)
			return -1;
	}
	if (size <= 0) {
		st_seterr("sandbox: bad size %lld", (long long)size);
		return -1;
	}
	if (t->budget > 0 && size > t->budget)
		size = t->budget;
	return size;
}

/* Go insideTree: a tree directory of a store tier as the template sees it
 * (/.sting/ram/... or /.sting/disk/...). */
static char *inside_tree(const st_template *t, const char *tree)
{
	const char *tiers[][2] = {{t->c.ram_tier, "/.sting/ram"}, {t->c.disk_tier, "/.sting/disk"}};
	st_buf a = {0}, b = {0};
	char *out = NULL;
	clean_path(tree, &b);
	for (size_t i = 0; i < 2 && !out; i++) {
		if (!tiers[i][0][0])
			continue;
		clean_path(tiers[i][0], &a);
		if (!strcmp(a.p, b.p)) {
			st_buf r = {0};
			st_buf_printf(&r, "%s/.", tiers[i][1]);
			out = r.p;
		} else if (!strncmp(b.p, a.p, a.n) && (b.p[a.n] == '/' || !strcmp(a.p, "/"))) {
			st_buf r = {0};
			st_buf_printf(&r, "%s/%s", tiers[i][1], b.p + a.n + (strcmp(a.p, "/") ? 1 : 0));
			out = r.p;
		}
	}
	st_buf_free(&a);
	st_buf_free(&b);
	if (!out)
		st_seterr("sandbox: tree %s is not in a store tier", tree);
	return out;
}

static void kill_init(int pidfd)
{
	syscall(SYS_pidfd_send_signal, pidfd, SIGKILL, NULL, 0);
}

st_sandbox *st_template_new(st_template *t, const char *lower, const st_sandbox_opts *o)
{
	char *abs = resolve_dir(lower), *tree = NULL;
	if (!abs)
		return NULL;
	struct stat st;
	char e[128];
	st_cgroup_leaf *leaf = NULL;
	if (stat(abs, &st) < 0) {
		st_seterr("sandbox: stat %s: %s", abs, sb_errtext(errno, e));
		goto fail;
	}
	if (!S_ISDIR(st.st_mode)) {
		st_seterr("sandbox: %s is not a directory", abs);
		goto fail;
	}
	if (!strcmp(abs, "/")) {
		st_seterr("sandbox: cannot overlay the root directory");
		goto fail;
	}
	if (t->c.env) {
		if (sb_reserved(abs)) {
			st_seterr("sandbox: %s: reserved inside the sandbox", abs);
			goto fail;
		}
		if (!o || !o->tree || !o->tree[0] || !o->env_id || !o->env_id[0]) {
			st_seterr("sandbox: no environment tree");
			goto fail;
		}
		tree = inside_tree(t, o->tree);
		if (!tree)
			goto fail;
		char **in;
		size_t nin;
		if (sb_points_below(abs, &in, &nin) < 0) {
			st_seterr("sandbox: open /proc/self/mountinfo: %s", sb_errtext(errno, e));
			goto fail;
		}
		if (nin) {
			st_seterr("sandbox: %s contains mount points (%s)", abs, in[0]);
			sb_strv_free(in, nin);
			goto fail;
		}
	}
	int64_t size = st_template_size(t, o);
	if (size < 0)
		goto fail;
	pthread_mutex_lock(&t->mu);
	int n = ++t->leaf_n;
	pthread_mutex_unlock(&t->mu);
	if (t->cg) {
		leaf = st_cgroup_leaf_new(t->cg, n, (uint64_t)size);
		if (!leaf) {
			st_seterr("sandbox: %s", st_errmsg());
			goto fail;
		}
	}
	st_buf req = {0}, rep = {0};
	st_buf_putc(&req, SB_T_NEW);
	sb_put_str(&req, abs);
	sb_put_str(&req, tree);
	sb_put_str(&req, t->c.env ? o->env_id : "");
	sb_put_u64(&req, o && o->no_net);
	sb_put_u64(&req, (uint64_t)size);
	sb_put_u64(&req, leaf != NULL);
	int lfd = leaf ? st_cgroup_leaf_fd(leaf) : -1, rf[2], nr;
	pthread_mutex_lock(&t->mu);
	int r = tmpl_call(t, &req, &lfd, leaf ? 1 : 0, &rep, rf, &nr);
	pthread_mutex_unlock(&t->mu);
	st_buf_free(&req);
	sb_dec d = {rep.p ? rep.p + 1 : NULL, rep.n ? rep.n - 1 : 0, false};
	pid_t pid = 0;
	if (!r) {
		st_seterr("sandbox: closed");
	} else if (rep.p[0] == SB_T_ERR) {
		const char *m = sb_get_str(&d);
		st_seterr("sandbox: %s", m[0] ? m : "closed");
	} else if (rep.p[0] != SB_T_SPAWNED || nr != 2 || (pid = (pid_t)sb_get_u64(&d)) <= 0 || d.err) {
		st_seterr("sandbox: malformed control message");
	} else {
		r = 2;
	}
	st_buf_free(&rep);
	if (r != 2) {
		sb_close_fds(rf, nr);
		goto fail;
	}
	st_sandbox *sb = st_xcalloc(1, sizeof *sb);
	*sb = (st_sandbox){.lower = abs,
			   .t = t,
			   .env = t->c.env,
			   .init = pid,
			   .pidfd = rf[1],
			   .ctl = rf[0],
			   .upper = -1,
			   .rupper = -1,
			   .size = size,
			   .env_id = xstrdup(t->c.env ? o->env_id : ""),
			   .tree = xstrdup(t->c.env ? o->tree : ""),
			   .leaf = leaf};
	free(tree);
	/* The init's report: its upper layers, or why it could not mount. */
	st_buf m = {0};
	int fds[2], nf = 0;
	int got = sb_recv(sb->ctl, &m, fds, &nf, 2);
	int want = sb->env ? 2 : 1;
	d = (sb_dec){m.p ? m.p + 1 : NULL, m.n ? m.n - 1 : 0, false};
	if (got <= 0)
		st_seterr("sandbox: init exited during setup: %s", got == 0 ? "EOF" : sb_errtext(errno, e));
	else if (m.n && m.p[0] == SB_I_FAIL)
		st_seterr("sandbox: %s", sb_get_str(&d));
	else if (m.n != 1 || m.p[0] != SB_I_READY || nf != want)
		st_seterr("sandbox: malformed control message");
	else
		got = 2;
	st_buf_free(&m);
	if (got != 2) {
		sb_close_fds(fds, nf);
		kill_init(sb->pidfd);
		close(sb->ctl);
		close(sb->pidfd);
		if (leaf)
			st_cgroup_leaf_destroy(leaf);
		free(sb->env_id);
		free(sb->tree);
		free(sb->lower);
		free(sb);
		return NULL;
	}
	sb->upper = fds[0];
	if (sb->env)
		sb->rupper = fds[1];
	pthread_mutex_init(&sb->mu, NULL);
	pthread_mutex_lock(&t->mu);
	t->refs++;
	t->sbs = st_xrealloc(t->sbs, (t->nsbs + 1) * sizeof *t->sbs);
	t->sbs[t->nsbs++] = sb;
	pthread_mutex_unlock(&t->mu);
	return sb;
fail:
	if (leaf)
		st_cgroup_leaf_destroy(leaf);
	free(tree);
	free(abs);
	return NULL;
}

/* ------------------------------------------------------------ sandboxes */

st_sandbox *st_sandbox_new(const char *lower, const st_sandbox_opts *opts)
{
	st_template_conf c = {0};
	st_template *t = st_template_start(&c);
	if (!t)
		return NULL;
	st_sandbox *sb = st_template_new(t, lower, opts);
	if (!sb) {
		st_template_close(t);
		return NULL;
	}
	sb->own = true;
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

int64_t st_sandbox_size(const st_sandbox *sb)
{
	return sb->size;
}

bool st_sandbox_is_env(const st_sandbox *sb)
{
	return sb->env;
}

const char *st_sandbox_env_id(const st_sandbox *sb)
{
	return sb->env_id;
}

const char *st_sandbox_tree(const st_sandbox *sb)
{
	return sb->tree;
}

st_template *st_sandbox_template(const st_sandbox *sb)
{
	return sb->t;
}

int st_sandbox_root_upper(const st_sandbox *sb)
{
	return sb->rupper;
}

char **st_sandbox_environ(const st_sandbox *sb, const char *term)
{
	if (!sb->env)
		return NULL;
	char **v = st_xcalloc(8, sizeof *v);
	st_buf b = {0};
	size_t k = 0;
	const char *const vars[][2] = {{"PATH", ENV_PATH},       {"HOME", sb->t->home},     {"USER", sb->t->user},
				       {"LOGNAME", sb->t->user}, {"SHELL", "/bin/bash"},    {"LANG", "C.UTF-8"},
				       {"TERM", term}};
	for (size_t i = 0; i < ST_ARRAY_LEN(vars); i++) {
		if (!vars[i][1] || !vars[i][1][0])
			continue;
		st_buf_reset(&b);
		st_buf_printf(&b, "%s=%s", vars[i][0], vars[i][1]);
		v[k++] = xstrdup(b.p);
	}
	st_buf_free(&b);
	return v;
}

int st_sandbox_oom_killed(st_sandbox *sb, bool *killed)
{
	*killed = false;
	return sb->leaf ? st_cgroup_leaf_oom_killed(sb->leaf, killed) : 0;
}

int st_sandbox_watch_oom(st_sandbox *sb, st_loop *loop, void (*fn)(void *ud), void *ud)
{
	return sb->leaf ? st_cgroup_leaf_watch_oom(sb->leaf, loop, fn, ud) : 0;
}

void st_sandbox_at_close(st_sandbox *sb, void (*fn)(void *ud), void *ud)
{
	sb->atc = st_xrealloc(sb->atc, (sb->natc + 1) * sizeof *sb->atc);
	sb->atc[sb->natc++] = (struct at_close){fn, ud};
}

int st_sandbox_supported(void)
{
	static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
	static int state; /* 0 unknown, 1 yes, -1 no */
	static char why[PATH_MAX + 512];
	pthread_mutex_lock(&mu);
	if (!state) {
		const char *tmp = getenv("TMPDIR");
		char path[PATH_MAX];
		snprintf(path, sizeof path, "%s/sting-probe-XXXXXX", tmp && tmp[0] ? tmp : "/tmp");
		char *d = mkdtemp(path);
		if (!d) {
			char e[128];
			snprintf(why, sizeof why, "sandbox: mkdirtemp %s: %s", path, sb_errtext(errno, e));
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
	int s = state;
	pthread_mutex_unlock(&mu);
	if (s < 0) {
		st_seterr("%s", why);
		return -1;
	}
	return 0;
}

void st_sandbox_free(st_sandbox *sb)
{
	if (!sb)
		return;
	st_template *t = sb->t;
	pthread_mutex_lock(&t->mu);
	for (size_t i = 0; i < t->nsbs; i++) {
		if (t->sbs[i] == sb) {
			t->sbs[i] = t->sbs[--t->nsbs];
			break;
		}
	}
	pthread_mutex_unlock(&t->mu);
	/* Killing PID 1 of the sandbox kills every process in its PID
	 * namespace (pid_namespaces(7)); the tmpfs and overlays go with the
	 * namespace and the descriptors held here. Init is not waited for: its
	 * exit completes once the caller has reaped its own children there. */
	close(sb->ctl);
	kill_init(sb->pidfd);
	if (sb->leaf)
		st_cgroup_leaf_destroy(sb->leaf);
	close(sb->pidfd);
	close(sb->upper);
	if (sb->rupper >= 0)
		close(sb->rupper);
	for (size_t i = 0; i < sb->natc; i++)
		sb->atc[i].fn(sb->atc[i].ud);
	free(sb->atc);
	if (sb->own)
		st_template_close(t);
	tmpl_unref(t);
	free(sb->env_id);
	pthread_mutex_destroy(&sb->mu);
	free(sb->tree);
	free(sb->lower);
	free(sb);
}

/* ---------------------------------------------------------------- spawn */

/* The pid a pidfd refers to in this process's PID namespace, from the
 * "Pid:" line of its fdinfo (Go pidfdPid); -1 with errno. */
static pid_t pidfd_pid(int pidfd)
{
	char p[64], buf[1024];
	snprintf(p, sizeof p, "/proc/self/fdinfo/%d", pidfd);
	int fd = open(p, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	ssize_t n = read(fd, buf, sizeof buf - 1);
	close(fd);
	if (n < 0)
		return -1;
	buf[n] = '\0';
	for (char *l = buf; l; l = strchr(l, '\n')) {
		if (*l == '\n')
			l++;
		long v;
		if (sscanf(l, "Pid: %ld", &v) == 1 && v > 0)
			return (pid_t)v;
	}
	errno = ESRCH;
	return -1;
}

/* The sandbox init starts the process (Go Sandbox.Spawn): it is the
 * init's child, in the sandbox's namespaces and cgroup leaf, and is
 * registered (st_child_register) so st_wait_child and
 * st_loop_watch_child get its status from the init. */
pid_t st_sandbox_spawn(void *ud, char *const argv[], char *const envp[], const char *dir,
		       const int *fds, int n_fds, bool new_session, bool ctty)
{
	st_sandbox *sb = ud;
	if (!argv || !argv[0] || !argv[0][0]) {
		st_seterr("proc: empty argv");
		return -1;
	}
	if (n_fds < 0 || n_fds > MAX_SPAWN_FDS) {
		st_seterr("sandbox: at most %d files", MAX_SPAWN_FDS);
		return -1;
	}
	char **own_env = NULL;
	if (!envp && sb->env)
		envp = own_env = st_sandbox_environ(sb, getenv("TERM")); /* no host variable passes through */
	if (!envp)
		envp = environ;
	size_t na = 0, ne = 0;
	while (argv[na])
		na++;
	while (envp[ne])
		ne++;
	st_buf req = {0}, rep = {0};
	st_buf_putc(&req, SB_I_SPAWN);
	sb_put_u64(&req, (new_session || ctty ? SB_X_SETSID : 0) | (ctty ? SB_X_CTTY : 0));
	sb_put_str(&req, dir && dir[0] ? dir : sb->lower);
	sb_put_strs(&req, (const char *const *)argv, na);
	sb_put_strs(&req, (const char *const *)envp, ne);
	sb_put_u64(&req, (uint64_t)n_fds);
	for (size_t i = 0; own_env && own_env[i]; i++)
		free(own_env[i]);
	free(own_env);
	int sp[2];
	if (pipe2(sp, O_CLOEXEC) < 0) {
		char e[128];
		st_seterr("sandbox: spawn: %s", sb_errtext(errno, e));
		st_buf_free(&req);
		return -1;
	}
	uint64_t mask = 0;
	int send_fds[MAX_SPAWN_FDS + 1], ns = 0;
	send_fds[ns++] = sp[1];
	for (int i = 0; i < n_fds; i++) {
		if (fds[i] >= 0) {
			mask |= 1ULL << i;
			send_fds[ns++] = fds[i];
		}
	}
	sb_put_u64(&req, mask);
	pid_t pid = -1;
	int rf[2], nr = 0;
	pthread_mutex_lock(&sb->mu);
	int r = sb->ctl >= 0 && sb_send(sb->ctl, req.p, req.n, send_fds, ns) == 0 ? 1 : 0;
	close(sp[1]);
	if (r)
		r = sb_recv(sb->ctl, &rep, rf, &nr, 2) == 1 && rep.n > 0;
	sb_dec d = {rep.p ? rep.p + 1 : NULL, rep.n ? rep.n - 1 : 0, false};
	if (!r) {
		st_seterr("sandbox: closed");
	} else if (rep.p[0] == SB_I_SPAWNERR) {
		const char *m = sb_get_str(&d);
		if (!strncmp(m, "sandbox: ", 9))
			m += 9;
		st_seterr("sandbox: %s", m[0] ? m : "spawn failed");
	} else if (rep.p[0] != SB_I_PID || nr != 1 || (sb_get_u64(&d), d.err)) {
		st_seterr("sandbox: malformed control message");
	} else {
		/* Init reaps nothing until the ack, so the child (alive or a
		 * zombie) still has its pid and the pidfd resolves it. */
		pid = pidfd_pid(rf[0]);
		int e = errno;
		char op = SB_I_ACK;
		bool acked = sb_send(sb->ctl, &op, 1, NULL, 0) == 0;
		if (pid < 0) {
			char t[128];
			syscall(SYS_pidfd_send_signal, rf[0], SIGKILL, NULL, 0);
			st_seterr("sandbox: spawn: %s", sb_errtext(e, t));
		} else if (!acked) {
			st_seterr("sandbox: closed");
			pid = -1;
		}
	}
	pthread_mutex_unlock(&sb->mu);
	sb_close_fds(rf, nr);
	st_buf_free(&req);
	st_buf_free(&rep);
	if (pid < 0) {
		close(sp[0]);
		return -1;
	}
	st_child_register(pid, sp[0]);
	return pid;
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
	int up = openat(sb->upper, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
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
	upper = openat(sb->upper, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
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
