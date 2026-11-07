/* rt.c - the sandbox runtime (spec/env.md section 8; Go sandbox/rt):
 * env, template, warm pool, /commit, the judge's sandboxes, /env, and the
 * commands built on them (`sting sandbox`, `sting env run|shell|commit`).
 *
 * Threads. Everything in st_rt belongs to the loop's thread except the
 * fields under mu (the env the session is on and the start result). One
 * worker thread runs the blocking steps in order (start, following the
 * ref, cloning sandboxes); each finished step is queued back and handled
 * on the loop (through an eventfd), which owns the pool and the parked
 * shells. Commits run on threads of their own; st_rt_free joins them.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <linux/openat2.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

#include "sting/alpine.h"
#include "sting/base.h"
#include "sting/cgroup.h"
#include "sting/config.h"
#include "sting/rt.h"
#include "sting/session.h"
#include "sting/store.h"

#include "cmd.h"
#include "host.h"
#include "sandbox_internal.h"

extern char **environ;

static char *xdup(const char *s)
{
	return st_xstrndup(s ? s : "", s ? strlen(s) : 0);
}

void st_rt_strv_free(char **v)
{
	if (!v)
		return;
	for (char **p = v; *p; p++)
		free(*p);
	free(v);
}

/* ------------------------------------------------------------ types */

/* A pool key, fenced by the runtime's observed env incarnation. */
struct key {
	char env[65];
	char *dir;
	bool no_net;
	int64_t bytes;
	int pct;
	uint64_t incarnation;
};

static bool key_eq(const struct key *a, const struct key *b)
{
	return !strcmp(a->env, b->env) && a->dir && b->dir && !strcmp(a->dir, b->dir) &&
	       a->no_net == b->no_net && a->bytes == b->bytes && a->pct == b->pct &&
	       a->incarnation == b->incarnation;
}

struct parked {
	st_rt *r;
	st_sandbox *sb;
	st_shell *sh;
	struct key k;
	bool dead; /* bash exited: removed on the next turn */
	struct parked *next;
};

enum job_kind {
	J_START,      /* start the runtime */
	J_FILL_PREP,  /* follow the ref before a fill step */
	J_NEW,        /* clone a sandbox (fill or agent) */
	J_AGENT_PREP, /* follow the ref, resolve the agent's directory */
	J_WARN,       /* deliver a warning line (loop only) */
	J_COMMIT,     /* a commit finished (loop only) */
	J_ENV_CHANGED, /* discard parked and starting shells of an old incarnation */
};

struct st_rt_req {
	st_rt *r;
	char *dir;
	st_sandbox_opts o;
	st_rt_agent_cb cb;
	void *ud;
	bool cancelled; /* loop only; queued work is removed under r->mu */
};

struct job {
	struct job *next;
	enum job_kind kind;
	st_rt_req *q;     /* J_AGENT_PREP, J_NEW for an agent */
	struct key k;     /* J_NEW: dir (and env) of the sandbox */
	st_sandbox_opts o;
	char tree[PATH_MAX];
	st_sandbox *sb;   /* J_NEW result */
	int err_kind;     /* 0 = ok */
	char *msg;        /* error, warning line or notice */
	char *notice;
	st_rt_commit_cb ccb;
	void *cud;
};

struct ready_cb {
	st_rt_ready_fn fn;
	void *ud;
};

struct reg {
	char *name;
	st_sandbox *sb;
};

struct st_rt {
	st_loop *loop;
	st_config conf;
	char *opt_env, *opt_project;
	st_rt_opts o;
	bool env;

	pthread_mutex_t mu; /* the fields marked (mu) */
	pthread_cond_t cv;

	/* worker */
	pthread_t th;
	bool th_started, th_stop;
	struct job *wq, *wq_tail; /* (mu) */
	/* finished steps for the loop */
	int efd;
	struct job *dq, *dq_tail; /* (mu) */

	/* start */
	bool begun;
	bool started;  /* (mu) */
	int err_kind;  /* (mu) */
	char *err_msg; /* (mu) */
	struct ready_cb *rcb;
	size_t n_rcb;
	int64_t budget;

	st_store *st;
	st_template *tmpl;
	char *root_dir;
	char *ref; /* the ref the env came from (NULL = an env id was given) */

	pthread_mutex_t env_mu; /* serializes following the ref */
	char state[16];         /* (mu) building, ram, disk, not built */
	char env_id[65];        /* (mu) "" before an env is loaded */
	st_use *use;            /* (mu) */
	st_use **uses;          /* (mu) every env loaded, held until free */
	size_t n_uses;
	uint64_t env_incarnation; /* (mu) advances even when a ref returns to an old env */

	/* pool (loop) */
	struct parked *pool;
	struct parked *starting;
	bool filling;
	bool closed;
	uint64_t reap_timer;

	struct reg *agents;
	size_t n_agents;

	pthread_t *cth; /* commit threads (mu) */
	size_t n_cth;
};

/* ------------------------------------------------------------ helpers */

/* Go absDir: dir absolute with symlinks resolved; "sandbox: lstat ..." */
static char *abs_dir(const char *dir)
{
	char *abs = realpath(dir && *dir ? dir : ".", NULL);
	if (!abs) {
		char e[128];
		char cwd[PATH_MAX];
		const char *d = dir && *dir ? dir : ".";
		if (d[0] != '/' && getcwd(cwd, sizeof cwd))
			st_seterr("sandbox: lstat %s/%s: %s", cwd, d, sb_errtext(errno, e));
		else
			st_seterr("sandbox: lstat %s: %s", d, sb_errtext(errno, e));
	}
	return abs;
}

int st_rt_budget(const st_config *conf, int64_t *out)
{
	if (conf->sandbox.ram_budget_bytes > 0) {
		*out = conf->sandbox.ram_budget_bytes;
		return 0;
	}
	if (conf->sandbox.ram_budget_percent == 0) {
		*out = 0;
		return 0;
	}
	int64_t total;
	if (st_mem_total(&total) < 0) {
		char m[512];
		snprintf(m, sizeof m, "%s", st_errmsg());
		st_seterr("sandbox: %s", m);
		return -1;
	}
	*out = total * conf->sandbox.ram_budget_percent / 100;
	return 0;
}

static void set_state(st_rt *r, const char *s)
{
	pthread_mutex_lock(&r->mu);
	snprintf(r->state, sizeof r->state, "%s", s);
	pthread_mutex_unlock(&r->mu);
}

/* ------------------------------------------------------------ queues */

static void job_free(struct job *j)
{
	if (!j)
		return;
	free(j->k.dir);
	free(j->msg);
	free(j->notice);
	free(j);
}

/* Queues j for the loop (or, without a loop, drops it). */
static void done_push(st_rt *r, struct job *j)
{
	pthread_mutex_lock(&r->mu);
	j->next = NULL;
	if (r->dq_tail)
		r->dq_tail->next = j;
	else
		r->dq = j;
	r->dq_tail = j;
	pthread_mutex_unlock(&r->mu);
	uint64_t one = 1;
	if (write(r->efd, &one, sizeof one) < 0) {
		/* the counter cannot overflow here; nothing to do */
	}
}

static void work_push(st_rt *r, struct job *j)
{
	pthread_mutex_lock(&r->mu);
	j->next = NULL;
	if (r->wq_tail)
		r->wq_tail->next = j;
	else
		r->wq = j;
	r->wq_tail = j;
	pthread_cond_broadcast(&r->cv);
	pthread_mutex_unlock(&r->mu);
}

static struct job *job_new(enum job_kind kind)
{
	struct job *j = st_xcalloc(1, sizeof *j);
	j->kind = kind;
	return j;
}

/* ------------------------------------------------------------ env */

static void warn_line(st_rt *r, const char *line)
{
	if (r->loop) {
		struct job *j = job_new(J_WARN);
		j->msg = xdup(line);
		done_push(r, j);
		return;
	}
	if (r->o.warn)
		r->o.warn(r->o.warn_ud, line);
	else
		fprintf(stderr, "%s\n", line);
}

/* Loads env id and makes it the one new sandboxes get (Go switchEnv).
 * The loop immediately invalidates parked and starting old incarnations.
 * Kind with st_err on failure. */
static int switch_env(st_rt *r, const char *id)
{
	st_use *u = st_store_load(r->st, id);
	if (!u)
		return ST_RT_ENV;
	pthread_mutex_lock(&r->mu);
	snprintf(r->env_id, sizeof r->env_id, "%s", id);
	r->use = u;
	bool changed = r->env_incarnation++ != 0;
	r->uses = st_xrealloc(r->uses, (r->n_uses + 1) * sizeof *r->uses);
	r->uses[r->n_uses++] = u;
	snprintf(r->state, sizeof r->state, "%s", st_tier_name(u->tier));
	pthread_mutex_unlock(&r->mu);
	if (changed && r->loop)
		done_push(r, job_new(J_ENV_CHANGED));
	return ST_RT_OK;
}

/* Follows the session's ref when another process (or a commit) moved it
 * (Go current). Fills tree/env_id of o from the current env (env mode). */
static int current(st_rt *r, st_sandbox_opts *o, char tree[PATH_MAX], char env_id[65],
		   uint64_t *incarnation)
{
	if (!r->env) {
		if (env_id)
			env_id[0] = '\0';
		if (incarnation)
			*incarnation = 0;
		return ST_RT_OK;
	}
	pthread_mutex_lock(&r->env_mu);
	int kind = ST_RT_OK;
	if (r->ref) {
		char id[65];
		int rc = st_store_ref(r->st, r->ref, id);
		pthread_mutex_lock(&r->mu);
		bool moved = rc == 1 && strcmp(id, r->env_id) != 0;
		pthread_mutex_unlock(&r->mu);
		if (moved)
			kind = switch_env(r, id);
	}
	if (kind == ST_RT_OK) {
		pthread_mutex_lock(&r->mu);
		if (tree)
			snprintf(tree, PATH_MAX, "%s", r->use->path);
		if (env_id)
			snprintf(env_id, 65, "%s", r->env_id);
		if (incarnation)
			*incarnation = r->env_incarnation;
		pthread_mutex_unlock(&r->mu);
		if (o && tree) {
			o->tree = tree;
			o->env_id = env_id;
		}
	}
	pthread_mutex_unlock(&r->env_mu);
	return kind;
}

/* Opens the store, builds the ref default when 8.4 says so, loads the
 * env (Go loadEnv). */
static int load_env(st_rt *r)
{
	st_store_opts so;
	st_store_opts_from_config(&r->conf, &so);
	char *wbuf = NULL;
	size_t wn = 0;
	FILE *w = r->loop ? open_memstream(&wbuf, &wn) : NULL;
	r->st = st_store_open(&so, w ? w : stderr);
	if (w) {
		fclose(w);
		for (char *p = wbuf, *nl; p && *p; p = nl + 1) {
			nl = strchr(p, '\n');
			if (!nl) {
				warn_line(r, p);
				break;
			}
			*nl = '\0';
			warn_line(r, p);
		}
		free(wbuf);
	}
	if (!r->st)
		return ST_RT_ENV;
	char id[65];
	const char *spec = r->opt_env;
	if (!spec || !*spec || !strcmp(spec, ST_DEFAULT_REF)) {
		r->ref = xdup(ST_DEFAULT_REF);
		set_state(r, "building");
		if (st_alpine_ensure(r->st, &r->conf, r->ref, r->o.report, id) < 0) {
			set_state(r, "not built");
			return ST_RT_ENV;
		}
	} else {
		if (st_store_resolve(r->st, spec, id) < 0)
			return ST_RT_ENV;
		char rid[65];
		if (st_valid_ref_name(spec) == 0 && st_store_ref(r->st, spec, rid) == 1)
			r->ref = xdup(spec);
		set_state(r, "building");
	}
	return switch_env(r, id);
}

static void start(st_rt *r)
{
	int kind = ST_RT_OK;
	if (st_rt_budget(&r->conf, &r->budget) < 0) {
		kind = ST_RT_SANDBOX;
		goto out;
	}
	st_template_conf c = {.env = r->env, .budget = r->budget};
	if (r->env) {
		kind = load_env(r);
		if (kind)
			goto out;
		c.self = r->conf.env.user && !strcmp(r->conf.env.user, "self");
		c.host_paths = r->conf.env.host_paths.v;
		c.n_host_paths = r->conf.env.host_paths.n;
		c.home_files = r->conf.env.home_files.v;
		c.n_home_files = r->conf.env.home_files.n;
		c.disk_tier = st_store_root(r->st, ST_TIER_DISK);
		if (st_store_has_ram(r->st))
			c.ram_tier = st_store_root(r->st, ST_TIER_RAM);
		r->root_dir = st_store_temp_path(r->st, r->use->tier, "template");
		c.root_dir = r->root_dir;
	}
	r->tmpl = st_template_start(&c);
	if (!r->tmpl) {
		kind = ST_RT_SANDBOX;
		goto out;
	}
	const char *reason = st_template_cgroup_reason(r->tmpl);
	if (reason && *reason) {
		st_buf b = {0};
		st_cgroup_warning(&b, reason);
		warn_line(r, b.p);
		st_buf_free(&b);
	}
out:
	pthread_mutex_lock(&r->mu);
	r->err_kind = kind;
	if (kind)
		r->err_msg = xdup(st_errmsg());
	r->started = true;
	pthread_cond_broadcast(&r->cv);
	pthread_mutex_unlock(&r->mu);
}

/* ------------------------------------------------------------ worker */

static void work(st_rt *r, struct job *j)
{
	switch (j->kind) {
	case J_START:
		start(r);
		break;
	case J_FILL_PREP:
		j->err_kind = current(r, NULL, NULL, NULL, NULL);
		break;
	case J_AGENT_PREP: {
		if (r->err_kind) {
			j->err_kind = r->err_kind;
			j->msg = xdup(r->err_msg);
			break;
		}
		j->err_kind = current(r, &j->o, j->tree, j->k.env, &j->k.incarnation);
		if (!j->err_kind) {
			j->k.dir = abs_dir(j->q->dir);
			if (!j->k.dir)
				j->err_kind = ST_RT_SANDBOX;
		}
		if (j->err_kind)
			j->msg = xdup(st_errmsg());
		break;
	}
	case J_NEW:
		if (r->env) {
			j->o.tree = j->tree;
			j->o.env_id = j->k.env;
		}
		j->sb = st_template_new(r->tmpl, j->k.dir, &j->o);
		if (!j->sb) {
			j->err_kind = ST_RT_SANDBOX;
			j->msg = xdup(st_errmsg());
		}
		break;
	default:
		break;
	}
}

static void *worker(void *arg)
{
	st_rt *r = arg;
	pthread_mutex_lock(&r->mu);
	for (;;) {
		while (!r->wq && !r->th_stop)
			pthread_cond_wait(&r->cv, &r->mu);
		if (r->th_stop)
			break;
		struct job *j = r->wq;
		r->wq = j->next;
		if (!r->wq)
			r->wq_tail = NULL;
		pthread_mutex_unlock(&r->mu);
		work(r, j);
		done_push(r, j);
		pthread_mutex_lock(&r->mu);
	}
	pthread_mutex_unlock(&r->mu);
	return NULL;
}

/* ------------------------------------------------------------ pool */

static void parked_free(struct parked *p)
{
	if (!p)
		return;
	if (p->sh)
		st_shell_free(p->sh);
	st_sandbox_free(p->sb);
	free(p->k.dir);
	free(p);
}

static bool pool_enabled(const st_rt *r)
{
	return r->conf.sandbox.pool > 0 && r->opt_project && r->o.shell && r->conf.sandbox.enabled;
}

/* The key and tree a new agent of the session would get now (Go poolKey),
 * captured together: current() may switch envs on another thread. */
static bool pool_key(st_rt *r, struct key *k, st_sandbox_opts *o, const char **tree)
{
	if (!pool_enabled(r))
		return false;
	char *abs = realpath(r->opt_project, NULL);
	if (!abs)
		return false;
	*k = (struct key){.dir = abs, .no_net = !r->conf.sandbox.network, .bytes = r->conf.sandbox.size_bytes,
			  .pct = r->conf.sandbox.size_percent};
	pthread_mutex_lock(&r->mu);
	snprintf(k->env, sizeof k->env, "%s", r->env_id);
	k->incarnation = r->env_incarnation;
	if (tree)
		*tree = r->use ? r->use->path : NULL; /* uses stay pinned until free */
	pthread_mutex_unlock(&r->mu);
	if (o)
		*o = (st_sandbox_opts){.size_bytes = k->bytes, .size_percent = k->pct, .no_net = k->no_net};
	return true;
}

static int count_key(st_rt *r, const struct key *k)
{
	int n = 0;
	for (struct parked *p = r->pool; p; p = p->next)
		n += !p->dead && key_eq(&p->k, k);
	return n;
}

/* Destroys the parked sandboxes whose key is not k (all with k NULL) and
 * the dead ones. */
static void purge(st_rt *r, const struct key *k)
{
	struct parked **pp = &r->pool;
	while (*pp) {
		struct parked *p = *pp;
		if (p->dead || !k || !key_eq(&p->k, k)) {
			*pp = p->next;
			parked_free(p);
		} else {
			pp = &p->next;
		}
	}
	if (r->starting && (r->starting->dead || !k || !key_eq(&r->starting->k, k))) {
		struct parked *p = r->starting;
		bool refill = !p->dead && k && !r->closed;
		r->starting = NULL;
		parked_free(p);
		if (refill)
			work_push(r, job_new(J_FILL_PREP));
		else
			r->filling = false;
	}
}

static void reap_cb(st_loop *l, void *ud)
{
	st_rt *r = ud;
	r->reap_timer = 0;
	struct parked **pp = &r->pool;
	while (*pp) {
		struct parked *p = *pp;
		if (p->dead) {
			*pp = p->next;
			parked_free(p);
		} else {
			pp = &p->next;
		}
	}
	if (r->starting && r->starting->dead) {
		parked_free(r->starting);
		r->starting = NULL;
		r->filling = false;
	}
}

static void kick(st_rt *r);

static void pool_output(void *ud, const char *data, size_t n)
{
	(void)ud;
	(void)data;
	(void)n;
}

/* The startup barrier of a sandbox being parked: it is ready. */
static void pool_done(void *ud, const st_shell_state *st)
{
	struct parked *p = ud;
	st_rt *r = p->r;
	(void)st;
	if (r->starting != p)
		return;
	r->starting = NULL;
	struct key k;
	bool keep = !r->closed && pool_key(r, &k, NULL, NULL);
	if (keep) {
		keep = key_eq(&p->k, &k);
		free(k.dir);
	}
	if (keep) {
		p->next = r->pool;
		r->pool = p;
	} else {
		parked_free(p);
	}
	/* the next fill step */
	struct job *j = job_new(J_FILL_PREP);
	work_push(r, j);
}

static void pool_exit(void *ud, int status)
{
	struct parked *p = ud;
	st_rt *r = p->r;
	(void)status;
	p->dead = true;
	if (!r->reap_timer)
		r->reap_timer = st_loop_timer(r->loop, 0, reap_cb, r);
}

/* Starts refilling unless that runs already (Go kick). */
static void kick(st_rt *r)
{
	if (!pool_enabled(r))
		return;
	pthread_mutex_lock(&r->mu);
	bool ok = r->started && !r->err_kind;
	pthread_mutex_unlock(&r->mu);
	if (!ok || r->filling || r->closed)
		return;
	r->filling = true;
	work_push(r, job_new(J_FILL_PREP));
}

static void fill_prep_done(st_rt *r, struct job *j)
{
	struct key k;
	st_sandbox_opts o;
	const char *tree = NULL;
	if (j->err_kind || r->closed || !pool_key(r, &k, &o, &tree)) {
		r->filling = false;
		return;
	}
	purge(r, &k);
	if (count_key(r, &k) >= r->conf.sandbox.pool) {
		free(k.dir);
		r->filling = false;
		return;
	}
	struct job *n = job_new(J_NEW);
	n->k = k;
	n->o = o;
	snprintf(n->tree, sizeof n->tree, "%s", tree ? tree : "");
	work_push(r, n);
}

static void fill_new_done(st_rt *r, struct job *j)
{
	if (!j->sb) {
		r->filling = false;
		return;
	}
	if (r->closed) {
		st_sandbox_free(j->sb);
		r->filling = false;
		return;
	}
	struct key k;
	if (!pool_key(r, &k, NULL, NULL)) {
		st_sandbox_free(j->sb);
		r->filling = false;
		return;
	}
	bool keep = key_eq(&j->k, &k);
	free(k.dir);
	if (!keep) {
		st_sandbox_free(j->sb);
		work_push(r, job_new(J_FILL_PREP));
		return;
	}
	struct parked *p = st_xcalloc(1, sizeof *p);
	p->r = r;
	p->sb = j->sb;
	p->k = j->k;
	j->k.dir = NULL;
	j->sb = NULL;
	st_shell_opts so = {0};
	char **env = NULL;
	r->o.shell(p->sb, &so, &env);
	so.ud = p;
	so.on_output = pool_output;
	so.on_done = pool_done;
	so.on_exit = pool_exit;
	r->starting = p;
	p->sh = st_shell_start(r->loop, &so);
	st_rt_strv_free(env);
	if (!p->sh) {
		r->starting = NULL;
		parked_free(p);
		r->filling = false;
	}
}

int st_rt_parked(st_rt *r)
{
	struct key k;
	if (!r || !pool_key(r, &k, NULL, NULL))
		return 0;
	int n = count_key(r, &k);
	free(k.dir);
	return n;
}

int st_rt_live(st_rt *r)
{
	return r && r->tmpl ? st_template_live(r->tmpl) : 0;
}

/* ------------------------------------------------------------ agents */

static void req_free(st_rt_req *q)
{
	free(q->dir);
	free(q);
}

static void agent_prep_done(st_rt *r, struct job *j)
{
	st_rt_req *q = j->q;
	if (q->cancelled || r->closed) {
		req_free(q);
		return;
	}
	if (j->err_kind) {
		q->cb(q->ud, NULL, NULL, j->err_kind, j->msg);
		req_free(q);
		return;
	}
	struct key k = {.no_net = q->o.no_net, .bytes = q->o.size_bytes, .pct = q->o.size_percent, .dir = j->k.dir};
	snprintf(k.env, sizeof k.env, "%s", j->k.env);
	k.incarnation = j->k.incarnation;
	struct parked **pp = &r->pool, *p = NULL;
	for (; *pp; pp = &(*pp)->next) {
		if (!(*pp)->dead && key_eq(&(*pp)->k, &k)) {
			p = *pp;
			*pp = p->next;
			break;
		}
	}
	if (p) {
		kick(r);
		st_sandbox *sb = p->sb;
		st_shell *sh = p->sh;
		st_shell_set_callbacks(sh, NULL, NULL, NULL, NULL); /* the taker sets its own */
		free(p->k.dir);
		free(p);
		q->cb(q->ud, sb, sh, ST_RT_OK, NULL);
		req_free(q);
		return;
	}
	struct job *n = job_new(J_NEW);
	n->q = q;
	n->k = k;
	j->k.dir = NULL;
	n->o = q->o;
	snprintf(n->tree, sizeof n->tree, "%s", j->tree);
	work_push(r, n);
	kick(r);
}

static void agent_new_done(st_rt *r, struct job *j)
{
	st_rt_req *q = j->q;
	if (q->cancelled || r->closed) {
		st_sandbox_free(j->sb);
		req_free(q);
		return;
	}
	q->cb(q->ud, j->sb, NULL, j->err_kind, j->msg);
	req_free(q);
}

st_rt_req *st_rt_agent(st_rt *r, const char *dir, const st_sandbox_opts *o, st_rt_agent_cb cb, void *ud)
{
	st_rt_req *q = st_xcalloc(1, sizeof *q);
	q->r = r;
	q->dir = xdup(dir);
	q->o = o ? *o : (st_sandbox_opts){0};
	q->o.tree = q->o.env_id = NULL;
	q->cb = cb;
	q->ud = ud;
	st_rt_begin(r);
	struct job *j = job_new(J_AGENT_PREP);
	j->q = q;
	j->o = q->o;
	work_push(r, j);
	return q;
}

void st_rt_cancel(st_rt_req *q)
{
	if (!q)
		return;
	st_rt *r = q->r;
	q->cancelled = true;
	pthread_mutex_lock(&r->mu);
	struct job **pp = &r->wq, *prev = NULL;
	while (*pp && (*pp)->q != q) {
		prev = *pp;
		pp = &(*pp)->next;
	}
	struct job *j = *pp;
	if (j) {
		*pp = j->next;
		if (r->wq_tail == j)
			r->wq_tail = prev;
	}
	pthread_mutex_unlock(&r->mu);
	if (j)
		done_push(r, j);
}

/* ------------------------------------------------------------ loop side */

static void run_ready(st_rt *r)
{
	pthread_mutex_lock(&r->mu);
	int kind = r->err_kind;
	char *msg = kind ? xdup(r->err_msg) : NULL;
	pthread_mutex_unlock(&r->mu);
	struct ready_cb *cbs = r->rcb;
	size_t n = r->n_rcb;
	r->rcb = NULL;
	r->n_rcb = 0;
	for (size_t i = 0; i < n; i++)
		cbs[i].fn(cbs[i].ud, kind, msg);
	free(cbs);
	free(msg);
}

static void handle(st_rt *r, struct job *j)
{
	switch (j->kind) {
	case J_START:
		run_ready(r);
		kick(r);
		break;
	case J_FILL_PREP:
		fill_prep_done(r, j);
		break;
	case J_AGENT_PREP:
		agent_prep_done(r, j);
		break;
	case J_NEW:
		if (j->q)
			agent_new_done(r, j);
		else
			fill_new_done(r, j);
		break;
	case J_WARN:
		if (r->o.warn)
			r->o.warn(r->o.warn_ud, j->msg);
		else
			fprintf(stderr, "%s\n", j->msg);
		break;
	case J_COMMIT:
		if (!j->err_kind)
			kick(r);
		if (j->ccb)
			j->ccb(j->cud, j->notice, j->err_kind ? j->msg : NULL);
		break;
	case J_ENV_CHANGED: {
		struct key k;
		if (pool_key(r, &k, NULL, NULL)) {
			purge(r, &k);
			free(k.dir);
		} else {
			purge(r, NULL);
		}
		kick(r);
		break;
	}
	}
	job_free(j);
}

static void on_efd(st_loop *l, int fd, uint32_t ev, void *ud)
{
	st_rt *r = ud;
	uint64_t v;
	if (read(fd, &v, sizeof v) < 0) {
		/* EAGAIN: nothing queued */
	}
	for (;;) {
		pthread_mutex_lock(&r->mu);
		struct job *j = r->dq;
		if (j) {
			r->dq = j->next;
			if (!r->dq)
				r->dq_tail = NULL;
		}
		pthread_mutex_unlock(&r->mu);
		if (!j)
			break;
		handle(r, j);
	}
}

/* ------------------------------------------------------------ lifecycle */

st_rt *st_rt_new(st_loop *loop, const st_config *conf, const st_rt_opts *o)
{
	st_rt *r = st_xcalloc(1, sizeof *r);
	r->loop = loop;
	r->conf = *conf;
	if (o)
		r->o = *o;
	r->opt_env = r->o.env && *r->o.env ? xdup(r->o.env) : NULL;
	r->opt_project = r->o.project && *r->o.project ? xdup(r->o.project) : NULL;
	r->env = !conf->sandbox.root || strcmp(conf->sandbox.root, "host") != 0;
	snprintf(r->state, sizeof r->state, "not built");
	pthread_mutex_init(&r->mu, NULL);
	pthread_mutex_init(&r->env_mu, NULL);
	pthread_cond_init(&r->cv, NULL);
	r->efd = -1;
	if (loop) {
		r->efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
		if (r->efd < 0 || st_loop_add_fd(loop, r->efd, ST_EV_READ, on_efd, r) < 0)
			st_die("rt: eventfd: %s", strerror(errno));
	}
	return r;
}

void st_rt_begin(st_rt *r)
{
	if (r->begun)
		return;
	r->begun = true;
	if (!r->loop) {
		start(r);
		return;
	}
	struct job *j = job_new(J_START);
	pthread_mutex_lock(&r->mu);
	j->next = r->wq; /* before anything queued earlier */
	r->wq = j;
	if (!r->wq_tail)
		r->wq_tail = j;
	pthread_mutex_unlock(&r->mu);
	if (pthread_create(&r->th, NULL, worker, r) != 0)
		st_die("rt: thread: %s", strerror(errno));
	r->th_started = true;
}

int st_rt_wait(st_rt *r)
{
	st_rt_begin(r);
	pthread_mutex_lock(&r->mu);
	while (!r->started)
		pthread_cond_wait(&r->cv, &r->mu);
	int kind = r->err_kind;
	if (kind)
		st_seterr("%s", r->err_msg);
	pthread_mutex_unlock(&r->mu);
	return kind;
}

static void ready_now(st_loop *l, void *ud);

void st_rt_when_ready(st_rt *r, st_rt_ready_fn fn, void *ud)
{
	r->rcb = st_xrealloc(r->rcb, (r->n_rcb + 1) * sizeof *r->rcb);
	r->rcb[r->n_rcb++] = (struct ready_cb){fn, ud};
	pthread_mutex_lock(&r->mu);
	bool started = r->started;
	pthread_mutex_unlock(&r->mu);
	/* Before the start finished, J_START's handling runs them. A start
	 * that finished earlier has run them already: run these next turn. */
	if (started)
		st_loop_defer(r->loop, ready_now, r);
}

static void ready_now(st_loop *l, void *ud)
{
	run_ready(ud);
}

bool st_rt_is_env(const st_rt *r)
{
	return r && r->env;
}

void st_rt_free(st_rt *r)
{
	if (!r)
		return;
	r->closed = true;
	if (r->th_started) {
		pthread_mutex_lock(&r->mu);
		r->th_stop = true;
		pthread_cond_broadcast(&r->cv);
		pthread_mutex_unlock(&r->mu);
		pthread_join(r->th, NULL);
	}
	pthread_mutex_lock(&r->mu);
	if (!r->started) { /* freed before the start ran: waiters give up */
		r->started = true;
		r->err_kind = ST_RT_SANDBOX;
		free(r->err_msg);
		r->err_msg = xdup("sandbox: closed");
		pthread_cond_broadcast(&r->cv);
	}
	pthread_t *cth = r->cth;
	size_t n_cth = r->n_cth;
	r->cth = NULL;
	r->n_cth = 0;
	pthread_mutex_unlock(&r->mu);
	for (size_t i = 0; i < n_cth; i++)
		pthread_join(cth[i], NULL);
	free(cth);
	/* steps nobody will handle: their sandboxes go */
	for (struct job *j = r->wq, *n; j; j = n) {
		n = j->next;
		if (j->q)
			req_free(j->q);
		job_free(j);
	}
	for (struct job *j = r->dq, *n; j; j = n) {
		n = j->next;
		st_sandbox_free(j->sb);
		if (j->q)
			req_free(j->q);
		job_free(j);
	}
	if (r->efd >= 0) {
		st_loop_del_fd(r->loop, r->efd);
		close(r->efd);
	}
	if (r->reap_timer)
		st_loop_cancel_timer(r->loop, r->reap_timer);
	purge(r, NULL);
	parked_free(r->starting);
	st_template_close(r->tmpl);
	for (size_t i = 0; i < r->n_uses; i++)
		st_use_release(r->uses[i]);
	free(r->uses);
	if (r->st && st_store_close(r->st) < 0)
		fprintf(stderr, "sting: %s\n", st_errmsg());
	for (size_t i = 0; i < r->n_agents; i++)
		free(r->agents[i].name);
	free(r->agents);
	free(r->rcb);
	free(r->root_dir);
	free(r->ref);
	free(r->err_msg);
	free(r->opt_env);
	free(r->opt_project);
	pthread_mutex_destroy(&r->mu);
	pthread_mutex_destroy(&r->env_mu);
	pthread_cond_destroy(&r->cv);
	free(r);
}

/* ------------------------------------------------------------ cold sandboxes */

static bool ready_ok(st_rt *r, int *kind)
{
	int k = st_rt_wait(r);
	if (kind)
		*kind = k;
	return k == ST_RT_OK;
}

st_sandbox *st_rt_sandbox(st_rt *r, const char *dir, const st_sandbox_opts *o, int *kind)
{
	int k;
	if (!ready_ok(r, &k)) {
		*kind = k;
		return NULL;
	}
	st_sandbox_opts so = o ? *o : (st_sandbox_opts){0};
	char tree[PATH_MAX], env_id[65];
	if (!so.tree) {
		so.tree = so.env_id = NULL;
		k = current(r, &so, tree, env_id, NULL);
		if (k) {
			*kind = k;
			return NULL;
		}
	}
	char *abs = abs_dir(dir);
	if (!abs) {
		*kind = ST_RT_SANDBOX;
		return NULL;
	}
	st_sandbox *sb = st_template_new(r->tmpl, abs, &so);
	free(abs);
	*kind = sb ? ST_RT_OK : ST_RT_SANDBOX;
	return sb;
}

/* ------------------------------------------------------------ registry */

void st_rt_register(st_rt *r, const char *name, st_sandbox *sb)
{
	for (size_t i = 0; i < r->n_agents; i++) {
		if (!strcmp(r->agents[i].name, name)) {
			r->agents[i].sb = sb;
			return;
		}
	}
	r->agents = st_xrealloc(r->agents, (r->n_agents + 1) * sizeof *r->agents);
	r->agents[r->n_agents++] = (struct reg){xdup(name), sb};
}

void st_rt_unregister(st_rt *r, const char *name, st_sandbox *sb)
{
	for (size_t i = 0; i < r->n_agents; i++) {
		if (!strcmp(r->agents[i].name, name) && r->agents[i].sb == sb) {
			free(r->agents[i].name);
			r->agents[i] = r->agents[--r->n_agents];
			return;
		}
	}
}

st_sandbox *st_rt_lookup(st_rt *r, const char *name)
{
	for (size_t i = 0; r && i < r->n_agents; i++)
		if (!strcmp(r->agents[i].name, name))
			return r->agents[i].sb;
	return NULL;
}

/* ------------------------------------------------------------ the walk */

/* What the walk of spec/env.md 8.8 needs from an agent's sandbox, copied
 * so it can run on another thread while the sandbox goes. */
struct walk_in {
	int fd; /* the root upper (O_PATH, owned) */
	char env_id[65];
	char **skip;
	size_t n_skip;
	char **made;
	size_t n_made;
};

struct rentry {
	char type;
	uint32_t mode;
	char *path;
	char *target;
};

struct walk {
	const struct walk_in *in;
	struct rentry *v;
	size_t n, cap;
};

static void strv_add(char ***v, size_t *n, const char *s, size_t len)
{
	*v = st_xrealloc(*v, (*n + 1) * sizeof **v);
	(*v)[(*n)++] = st_xstrndup(s, len);
}

static bool strv_has(char *const *v, size_t n, const char *s)
{
	for (size_t i = 0; i < n; i++)
		if (!strcmp(v[i], s))
			return true;
	return false;
}

/* p and its ancestors are directories Sting creates (Go markMade). */
static void mark_made(struct walk_in *w, const char *p)
{
	while (*p == '/')
		p++;
	size_t n = strlen(p);
	while (n && p[n - 1] == '/')
		n--;
	while (n) {
		char *s = st_xstrndup(p, n);
		if (!strv_has(w->made, w->n_made, s))
			strv_add(&w->made, &w->n_made, s, n);
		free(s);
		while (n && p[n - 1] != '/')
			n--;
		while (n && p[n - 1] == '/')
			n--;
	}
}

static void walk_in_free(struct walk_in *w)
{
	if (w->fd >= 0)
		close(w->fd);
	for (size_t i = 0; i < w->n_skip; i++)
		free(w->skip[i]);
	for (size_t i = 0; i < w->n_made; i++)
		free(w->made[i]);
	free(w->skip);
	free(w->made);
	*w = (struct walk_in){.fd = -1};
}

/* Fills w from sb; -1 with st_err for a host-mode sandbox. */
static int walk_prepare(st_sandbox *sb, struct walk_in *w)
{
	*w = (struct walk_in){.fd = -1};
	int up = st_sandbox_root_upper(sb);
	if (up < 0) {
		st_seterr("sandbox: not an env sandbox");
		return -1;
	}
	w->fd = fcntl(up, F_DUPFD_CLOEXEC, 3);
	if (w->fd < 0) {
		char e[128];
		st_seterr("sandbox: commit: %s", sb_errtext(errno, e));
		return -1;
	}
	snprintf(w->env_id, sizeof w->env_id, "%s", st_sandbox_env_id(sb));
	static const char *const sys[] = {"dev", "proc", "tmp", "var/tmp"};
	for (size_t i = 0; i < ST_ARRAY_LEN(sys); i++) {
		strv_add(&w->skip, &w->n_skip, sys[i], strlen(sys[i]));
		mark_made(w, sys[i]);
	}
	mark_made(w, "dev/shm");
	st_template *t = st_sandbox_template(sb);
	size_t n = 0;
	char **ids = st_template_identity_paths(t, &n);
	for (size_t i = 0; i < n; i++) {
		strv_add(&w->skip, &w->n_skip, ids[i], strlen(ids[i]));
		free(ids[i]);
	}
	free(ids);
	const char *lower = st_sandbox_lower(sb);
	size_t nh = 0;
	const char *const *hp = st_template_host_paths(t, &nh);
	for (size_t i = 0; i <= nh; i++) {
		const char *p = i == 0 ? lower : hp[i - 1];
		while (*p == '/')
			p++;
		strv_add(&w->skip, &w->n_skip, p, strlen(p));
		mark_made(w, p);
	}
	mark_made(w, st_template_home(t));
	return 0;
}

static void walk_add(struct walk *wk, size_t at, char type, uint32_t mode, const char *path, const char *target)
{
	if (wk->n == wk->cap) {
		wk->cap = wk->cap ? wk->cap * 2 : 64;
		wk->v = st_xrealloc(wk->v, wk->cap * sizeof *wk->v);
	}
	memmove(wk->v + at + 1, wk->v + at, (wk->n - at) * sizeof *wk->v);
	wk->v[at] = (struct rentry){type, mode, xdup(path), target ? xdup(target) : NULL};
	wk->n++;
}

static void walk_free(struct walk *wk)
{
	for (size_t i = 0; i < wk->n; i++) {
		free(wk->v[i].path);
		free(wk->v[i].target);
	}
	free(wk->v);
	*wk = (struct walk){0};
}

static void walk_err(const struct walk *wk, const char *op, const char *rel, int e)
{
	char t[128];
	st_seterr("sandbox: commit: %s /proc/self/fd/%d/%s: %s", op, wk->in->fd, rel, sb_errtext(e, t));
}

void (*st_rt_walk_hook)(const char *path, int upper);

/* Opens rel below the directory dirfd without following a symbolic link
 * in any component (openat2 RESOLVE_BENEATH|RESOLVE_NO_SYMLINKS), so a
 * directory the agent swaps for a link while Sting reads its upper layer
 * fails instead of escaping it. -1 with st_err ("sandbox: commit: openat2
 * <rel>: <error>"). */
static int open_beneath(int dirfd, const char *rel, int flags)
{
	if (!*rel)
		rel = ".";
	struct open_how how = {.flags = (uint64_t)(flags | O_NOFOLLOW | O_CLOEXEC),
			       .resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS | RESOLVE_NO_MAGICLINKS};
	long fd;
	do
		fd = syscall(SYS_openat2, dirfd, rel, &how, sizeof how);
	while (fd < 0 && errno == EINTR);
	if (fd < 0) {
		char t[128];
		st_seterr("sandbox: commit: openat2 %s: %s", rel, sb_errtext(errno, t));
		return -1;
	}
	return (int)fd;
}

/* The regular file rel below dirfd (open_beneath). */
static int open_regular(int dirfd, const char *rel)
{
	int fd = open_beneath(dirfd, rel, O_RDONLY);
	if (fd < 0)
		return -1;
	struct stat st;
	if (fstat(fd, &st) < 0) {
		int e = errno;
		char t[128];
		st_seterr("sandbox: commit: open %s: %s", rel, sb_errtext(e, t));
		close(fd);
		errno = e;
		return -1;
	}
	if (!S_ISREG(st.st_mode)) {
		st_seterr("sandbox: commit: open %s: not a regular file", rel);
		close(fd);
		return -1;
	}
	return fd;
}

/* Lists the upper directory rel; *any: whether it added an entry below.
 * Every name is looked up below the open directory, never through a path
 * the agent can change while the walk runs. */
static int walk_dir(struct walk *wk, const char *rel, bool *any)
{
	*any = false;
	int dfd = open_beneath(wk->in->fd, rel, O_RDONLY | O_DIRECTORY);
	if (dfd < 0)
		return -1;
	int lfd = fcntl(dfd, F_DUPFD_CLOEXEC, 3);
	DIR *d = lfd < 0 ? NULL : fdopendir(lfd);
	if (!d) {
		int e = errno;
		if (lfd >= 0)
			close(lfd);
		close(dfd);
		walk_err(wk, "open", rel, e);
		return -1;
	}
	char **names = NULL;
	size_t nn = 0;
	errno = 0;
	for (struct dirent *de; (de = readdir(d));) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		strv_add(&names, &nn, de->d_name, strlen(de->d_name));
	}
	int e = errno;
	closedir(d);
	int rc = 0;
	if (e) {
		walk_err(wk, "readdirent", rel, e);
		rc = -1;
	}
	st_buf p = {0};
	char t[PATH_MAX + 1], xp[64 + NAME_MAX];
	for (size_t i = 0; i < nn && rc == 0; i++) {
		st_buf_reset(&p);
		if (*rel)
			st_buf_printf(&p, "%s/", rel);
		st_buf_puts(&p, names[i]);
		if (strv_has(wk->in->skip, wk->in->n_skip, p.p))
			continue;
		struct stat st;
		if (fstatat(dfd, names[i], &st, AT_SYMLINK_NOFOLLOW) < 0) {
			walk_err(wk, "lstat", p.p, errno);
			rc = -1;
			break;
		}
		uint32_t mode = st.st_mode & 07777;
		if (S_ISREG(st.st_mode)) {
			walk_add(wk, wk->n, 'f', mode, p.p, NULL);
			*any = true;
		} else if (S_ISLNK(st.st_mode)) {
			ssize_t n = readlinkat(dfd, names[i], t, sizeof t - 1);
			if (n < 0) {
				walk_err(wk, "readlink", p.p, errno);
				rc = -1;
				break;
			}
			t[n] = '\0';
			walk_add(wk, wk->n, 'l', 0777, p.p, t);
			*any = true;
		} else if (S_ISCHR(st.st_mode)) {
			if (st.st_rdev == 0) {
				walk_add(wk, wk->n, 'w', 0, p.p, NULL);
				*any = true;
			}
		} else if (S_ISDIR(st.st_mode)) {
			char v[4];
			snprintf(xp, sizeof xp, "/proc/self/fd/%d/%s", dfd, names[i]);
			ssize_t xn = lgetxattr(xp, "user.overlay.opaque", v, sizeof v);
			bool opaque = xn == 1 && v[0] == 'y';
			size_t at = wk->n;
			bool sub;
			char *path = xdup(p.p);
			rc = walk_dir(wk, path, &sub);
			if (rc == 0 && (sub || opaque || !strv_has(wk->in->made, wk->in->n_made, path))) {
				walk_add(wk, at, opaque ? 'o' : 'd', mode, path, NULL);
				*any = true;
			}
			free(path);
		}
	}
	close(dfd);
	st_buf_free(&p);
	for (size_t i = 0; i < nn; i++)
		free(names[i]);
	free(names);
	return rc;
}

static int rentry_cmp(const void *a, const void *b)
{
	return strcmp(((const struct rentry *)a)->path, ((const struct rentry *)b)->path);
}

/* Go walk: the commit layer over the agent's tree (objects stored) and the
 * id of the resulting tree, whose manifest is published. The caller holds
 * the store's shared lock. *layer NULL-able. */
static int commit_walk(st_rt *r, const struct walk_in *in, st_manifest **layer, char tree_id[65])
{
	st_store *st = r->st;
	st_env *pe = st_store_env(st, in->env_id);
	if (!pe)
		return -1;
	struct walk wk = {.in = in};
	bool any;
	int rc = walk_dir(&wk, "", &any);
	if (rc == 0 && wk.n > 1)
		qsort(wk.v, wk.n, sizeof *wk.v, rentry_cmp);
	st_manifest *m = st_manifest_new(ST_KIND_LAYER);
	const char *kind[] = {"commit"}, *base[] = {pe->tree};
	st_manifest_add_meta(m, "kind", kind, 1);
	st_manifest_add_meta(m, "base", base, 1);
	st_tier tier = st_store_write_tier(st);
	for (size_t i = 0; rc == 0 && i < wk.n; i++) {
		const struct rentry *e = &wk.v[i];
		st_entry se = {.type = e->type, .mode = e->mode, .path = e->path, .target = e->target};
		if (e->type == 'f') {
			if (st_rt_walk_hook)
				st_rt_walk_hook(e->path, in->fd);
			int fd = open_regular(in->fd, e->path);
			if (fd < 0) {
				rc = -1;
				break;
			}
			st_object obj;
			rc = st_store_put_object_fd(st, tier, fd, e->mode, &obj);
			close(fd);
			if (rc < 0)
				break;
			se.size = obj.size;
			memcpy(se.sum, obj.sum, sizeof se.sum);
		}
		st_manifest_add(m, &se);
	}
	if (rc == 0 && wk.n == 0) {
		snprintf(tree_id, 65, "%s", pe->tree);
	} else if (rc == 0) {
		st_manifest *bm = st_store_tree_manifest(st, pe->tree);
		st_tree *t = bm ? st_tree_from_manifest(bm) : NULL;
		rc = t && st_tree_apply(t, m) == 0 ? 0 : -1;
		st_manifest *tm = rc == 0 ? st_tree_manifest(t) : NULL;
		if (tm)
			rc = st_store_put_manifest(st, tm, tree_id);
		st_manifest_free(tm);
		st_tree_free(t);
		st_manifest_free(bm);
	}
	walk_free(&wk);
	st_env_free(pe);
	if (rc < 0 || !layer)
		st_manifest_free(m);
	else
		*layer = m;
	return rc;
}

/* ------------------------------------------------------------ /commit */

/* Go Commit, on any thread. 0 with *notice, or -1 with st_err. */
static int commit_core(st_rt *r, const struct walk_in *in, bool is_env, const char *agent, const char *name,
		       char **notice)
{
	if (ready_ok(r, NULL) == false)
		return -1;
	if (!is_env || !r->st) {
		st_seterr("/commit: %s does not run in an environment (sandbox.root = \"host\")", agent);
		return -1;
	}
	if (current(r, NULL, NULL, NULL, NULL))
		return -1;
	if (!name || !*name)
		name = r->ref ? r->ref : ST_DEFAULT_REF;
	if (st_valid_ref_name(name) < 0)
		return -1;
	st_store *st = r->st;
	st_store_begin(st);
	st_manifest *layer = NULL;
	char tree_id[65], layer_id[65], env_id[65];
	int rc = commit_walk(r, in, &layer, tree_id);
	if (rc == 0)
		rc = st_store_put_manifest(st, layer, layer_id);
	if (rc == 0) {
		st_env e = {.parent = in->env_id, .layer = layer_id, .tree = tree_id};
		rc = st_store_put_env(st, &e, env_id);
	}
	if (rc == 0) {
		/* materialized under the fit rule of 2.8 */
		st_use *u = st_store_load(st, env_id);
		if (!u)
			rc = -1;
		st_use_release(u);
	}
	if (rc == 0) {
		char reason[300];
		snprintf(reason, sizeof reason, "commit %s", agent);
		int gen;
		bool changed;
		rc = st_store_update_ref(st, name, env_id, reason, &gen, &changed);
	}
	st_store_end(st);
	st_manifest_free(layer);
	if (rc < 0)
		return -1;
	st_buf b = {0};
	st_buf_printf(&b, "committed %s as %s %s", agent, name, env_id);
	*notice = b.p;
	return 0;
}

struct commit_arg {
	st_rt *r;
	struct walk_in in;
	bool is_env;
	char *agent, *name;
	st_rt_commit_cb cb;
	void *ud;
};

static void *commit_thread(void *arg)
{
	struct commit_arg *a = arg;
	struct job *j = job_new(J_COMMIT);
	j->ccb = a->cb;
	j->cud = a->ud;
	if (commit_core(a->r, &a->in, a->is_env, a->agent, a->name, &j->notice) < 0) {
		j->err_kind = ST_RT_SANDBOX;
		j->msg = xdup(st_errmsg());
	}
	walk_in_free(&a->in);
	free(a->agent);
	free(a->name);
	pthread_mutex_lock(&a->r->mu);
	bool closed = a->r->th_stop;
	pthread_mutex_unlock(&a->r->mu);
	if (closed)
		j->ccb = NULL;
	done_push(a->r, j);
	free(a);
	return NULL;
}

void st_rt_commit(st_rt *r, st_sandbox *sb, const char *agent, const char *name, st_rt_commit_cb cb, void *ud)
{
	struct commit_arg *a = st_xcalloc(1, sizeof *a);
	a->r = r;
	a->is_env = st_sandbox_is_env(sb);
	a->agent = xdup(agent);
	a->name = name ? xdup(name) : NULL;
	a->cb = cb;
	a->ud = ud;
	a->in.fd = -1;
	if (a->is_env && walk_prepare(sb, &a->in) < 0) {
		struct job *j = job_new(J_COMMIT);
		j->ccb = cb;
		j->cud = ud;
		j->err_kind = ST_RT_SANDBOX;
		j->msg = xdup(st_errmsg());
		done_push(r, j);
		free(a->agent);
		free(a->name);
		free(a);
		return;
	}
	st_rt_begin(r);
	pthread_t th;
	if (pthread_create(&th, NULL, commit_thread, a) != 0)
		st_die("rt: thread: %s", strerror(errno));
	pthread_mutex_lock(&r->mu);
	r->cth = st_xrealloc(r->cth, (r->n_cth + 1) * sizeof *r->cth);
	r->cth[r->n_cth++] = th;
	pthread_mutex_unlock(&r->mu);
}

int st_rt_commit_sync(st_rt *r, st_sandbox *sb, const char *agent, const char *name, char **notice)
{
	struct walk_in in = {.fd = -1};
	bool is_env = st_sandbox_is_env(sb);
	if (is_env && walk_prepare(sb, &in) < 0)
		return -1;
	int rc = commit_core(r, &in, is_env, agent, name, notice);
	walk_in_free(&in);
	if (rc == 0 && r->loop)
		kick(r);
	return rc;
}

/* ------------------------------------------------------------ judge */

static void release_use(void *ud)
{
	st_use_release(ud);
}

st_sandbox *st_rt_judge(st_rt *r, const char *dir, st_sandbox *agent, bool post, int *kind)
{
	st_sandbox_opts o = {.size_bytes = r->conf.sandbox.size_bytes, .size_percent = r->conf.sandbox.size_percent,
			     .no_net = true};
	if (!agent || !st_sandbox_is_env(agent))
		return st_rt_sandbox(r, dir, &o, kind);
	if (!ready_ok(r, kind))
		return NULL;
	*kind = ST_RT_SANDBOX;
	char *abs = abs_dir(dir);
	if (!abs)
		return NULL;
	char tree[PATH_MAX], env_id[65];
	snprintf(tree, sizeof tree, "%s", st_sandbox_tree(agent));
	snprintf(env_id, sizeof env_id, "%s", st_sandbox_env_id(agent));
	o.tree = tree;
	o.env_id = env_id;
	st_sandbox *sb = NULL;
	if (!post) {
		sb = st_template_new(r->tmpl, abs, &o);
		free(abs);
		if (sb)
			*kind = ST_RT_OK;
		return sb;
	}
	struct walk_in in;
	if (walk_prepare(agent, &in) < 0) {
		free(abs);
		return NULL;
	}
	char tree_id[65];
	st_store_begin(r->st);
	int rc = commit_walk(r, &in, NULL, tree_id);
	st_store_end(r->st);
	walk_in_free(&in);
	st_env *pe = rc == 0 ? st_store_env(r->st, env_id) : NULL;
	if (!pe) {
		free(abs);
		return NULL;
	}
	bool same = !strcmp(tree_id, pe->tree);
	st_env_free(pe);
	if (same) { /* no change: the agent's env root holds it */
		sb = st_template_new(r->tmpl, abs, &o);
		free(abs);
		if (sb)
			*kind = ST_RT_OK;
		return sb;
	}
	st_use *u = st_store_load_tree(r->st, tree_id, env_id);
	if (!u) {
		free(abs);
		return NULL;
	}
	o.tree = u->path;
	sb = st_template_new(r->tmpl, abs, &o);
	free(abs);
	if (!sb) {
		st_use_release(u);
		return NULL;
	}
	st_sandbox_at_close(sb, release_use, u);
	*kind = ST_RT_OK;
	return sb;
}

/* ------------------------------------------------------------ /env */

static void memory_line(st_rt *r, st_buf *out, const char *err)
{
	if (!r->tmpl) {
		st_buf_printf(out, "memory: no cgroup limits (%s)\n", err ? err : "no template");
		return;
	}
	st_cgroup_tree *cg = st_template_cgroup(r->tmpl);
	if (!cg) {
		st_buf_printf(out, "memory: no cgroup limits (%s)\n", st_template_cgroup_reason(r->tmpl));
		return;
	}
	uint64_t cur;
	if (st_cgroup_memory_current(cg, &cur) < 0) {
		st_buf_printf(out, "memory: no cgroup limits (%s)\n", st_errmsg());
		return;
	}
	char a[ST_FMT_MAX], b[ST_FMT_MAX];
	st_buf_printf(out, "memory: %s of %s in %d sandboxes\n", st_fmtsize((int64_t)cur, a),
		      st_fmtsize(r->budget, b), st_template_live(r->tmpl));
}

void st_rt_status(st_rt *r, st_buf *out)
{
	if (!r) {
		st_buf_puts(out, "env: none (sandbox.enabled = false)\npool: off\n");
		return;
	}
	pthread_mutex_lock(&r->mu);
	bool started = r->started;
	int err_kind = r->err_kind;
	char *err = r->err_msg ? xdup(r->err_msg) : NULL;
	pthread_mutex_unlock(&r->mu);
	if (!started && !r->env) {
		st_buf_puts(out, "env: none (sandbox.root = \"host\")\npool: starting\n");
		return;
	}
	if (started && !err_kind && r->env) {
		current(r, NULL, NULL, NULL, NULL); /* the line shows the current head (8.4) */
		struct key k;
		if (pool_key(r, &k, NULL, NULL)) {
			purge(r, &k);
			free(k.dir);
		}
	}
	pthread_mutex_lock(&r->mu);
	char env_id[65], state[16];
	snprintf(env_id, sizeof env_id, "%s", r->env_id);
	snprintf(state, sizeof state, "%s", r->state);
	pthread_mutex_unlock(&r->mu);
	if (!r->env)
		st_buf_puts(out, "env: none (sandbox.root = \"host\")\n");
	else if (!env_id[0])
		st_buf_printf(out, "env: %s - (%s)\n", r->ref ? r->ref : ST_DEFAULT_REF, state);
	else
		st_buf_printf(out, "env: %s %.12s (%s)\n", r->ref ? r->ref : "-", env_id, state);
	struct key k;
	if (pool_key(r, &k, NULL, NULL)) {
		st_buf_printf(out, "pool: %d of %d parked for %s\n", count_key(r, &k), (int)r->conf.sandbox.pool,
			      k.dir);
		free(k.dir);
	} else {
		st_buf_puts(out, "pool: off\n");
	}
	if (started && r->st) {
		char a[ST_FMT_MAX], b[ST_FMT_MAX], c[ST_FMT_MAX];
		int64_t disk = st_store_disk_usage(r->st);
		if (st_store_has_ram(r->st)) {
			int64_t u, cap;
			st_store_ram_usage(r->st, &u, &cap);
			st_buf_printf(out, "store: ram %s of %s, disk %s\n", st_fmtsize(u, a), st_fmtsize(cap, b),
				      st_fmtsize(disk, c));
		} else {
			st_buf_printf(out, "store: disk %s\n", st_fmtsize(disk, a));
		}
	}
	memory_line(r, out, started ? err : NULL);
	free(err);
}

void st_rt_oom_message(st_sandbox *sb, st_buf *out)
{
	st_cgroup_oom_message(out, (uint64_t)st_sandbox_size(sb));
}

/* ------------------------------------------------------------ commands */

static volatile sig_atomic_t ignored_sig;
static void ignore_sig(int s)
{
	ignored_sig = s;
}

/* Go oneShot: argv in a sandbox over dir from a runtime of its own, with
 * the caller's stdio; then the project changes on stderr, applied when
 * apply. Returns argv's status. */
static int one_shot(const st_config *conf, const char *env, const char *dir, const st_sandbox_opts *opts,
		    char **argv, bool apply)
{
	st_rt_opts ro = {.env = env, .report = stderr};
	st_rt *r = st_rt_new(NULL, conf, &ro);
	int kind = st_rt_wait(r);
	if (kind) {
		fprintf(stderr, kind == ST_RT_ENV ? "sting: env: %s\n" : "sting: %s\n", st_errmsg());
		st_rt_free(r);
		return 1;
	}
	st_sandbox *sb = st_rt_sandbox(r, dir, opts, &kind);
	if (!sb) {
		fprintf(stderr, kind == ST_RT_ENV ? "sting: env: %s\n" : "sting: %s\n", st_errmsg());
		st_rt_free(r);
		return 1;
	}
	/* The command shares this process group and terminal: ^C and ^\ are
	 * for it, not for us. A handler (not SIG_IGN) so the command gets the
	 * default disposition back at exec. */
	struct sigaction ign = {.sa_handler = ignore_sig}, oint, oquit;
	sigemptyset(&ign.sa_mask);
	sigaction(SIGINT, &ign, &oint);
	sigaction(SIGQUIT, &ign, &oquit);
	char **envv = st_sandbox_is_env(sb) ? st_sandbox_environ(sb, getenv("TERM")) : NULL;
	static const int fds[3] = {0, 1, 2};
	pid_t pid = st_sandbox_spawn(sb, argv, envv ? envv : environ, st_sandbox_lower(sb), fds, 3, false, false);
	st_rt_strv_free(envv);
	int status = 0;
	if (pid < 0) {
		sigaction(SIGINT, &oint, NULL);
		sigaction(SIGQUIT, &oquit, NULL);
		fprintf(stderr, "sting: %s\n", st_errmsg());
		st_sandbox_free(sb);
		st_rt_free(r);
		return 127;
	}
	int ws = 0;
	while (st_wait_child(pid, &ws, 0) < 0 && errno == EINTR) {
	}
	status = WIFSIGNALED(ws) ? 128 + WTERMSIG(ws) : WEXITSTATUS(ws);
	sigaction(SIGINT, &oint, NULL);
	sigaction(SIGQUIT, &oquit, NULL);
	bool oom = false;
	if (st_sandbox_oom_killed(sb, &oom) == 0 && oom) {
		st_buf m = {0};
		st_rt_oom_message(sb, &m);
		fprintf(stderr, "sting: sandbox: %s\n", m.p);
		st_buf_free(&m);
		st_sandbox_free(sb);
		st_rt_free(r);
		return 137;
	}
	st_change *ch;
	size_t n;
	if (st_sandbox_diff(sb, &ch, &n) < 0) {
		fprintf(stderr, "sting: %s\n", st_errmsg());
		st_sandbox_free(sb);
		st_rt_free(r);
		return 1;
	}
	for (size_t k = 0; k < n; k++)
		fprintf(stderr, "%s %s%s\n", ch[k].op.p, ch[k].path.p, ch[k].ignored ? " (ignored)" : "");
	st_changes_free(ch, n);
	if (apply) {
		long applied = st_sandbox_apply(sb, NULL, 0, NULL);
		if (applied < 0) {
			fprintf(stderr, "sting: %s\n", st_errmsg());
			st_sandbox_free(sb);
			st_rt_free(r);
			return 1;
		}
		fprintf(stderr, "applied %ld to %s\n", applied, st_sandbox_lower(sb));
	}
	st_sandbox_free(sb);
	st_rt_free(r);
	return status;
}

static void sandbox_usage(const st_config *c)
{
	fprintf(stderr,
		"usage: sting sandbox [--dir D] [--size S] [--apply] [--no-net] -- cmd [args...]\n"
		"  -apply\n"
		"    \twrite the changes to the directory after the command exits\n"
		"  -dir string\n"
		"    \tdirectory to overlay (default: current directory)\n"
		"  -no-net\n"
		"    \tno network: own network namespace, which also cuts off the host's abstract Unix sockets "
		"(sandbox.network = false)\n"
		"  -size string\n"
		"    \ttmpfs cap: N%% of MemAvailable, or bytes with an optional k, M, G or T suffix, "
		"1024-based (configuration: sandbox.size) (default \"%s\")\n",
		c->sandbox.size);
}

int cmd_sandbox(int argc, char **argv)
{
	const char *dir = "";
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
	char cwd[PATH_MAX];
	if (!*dir) {
		if (!getcwd(cwd, sizeof cwd)) {
			char e[128];
			fprintf(stderr, "sting sandbox: getwd: %s\n", sb_errtext(errno, e));
			return 1;
		}
		dir = cwd;
	}
	return one_shot(conf, NULL, dir, &opts, argv + i, apply);
}

int st_env_run(const st_config *conf, const char *env, int argc, char **argv)
{
	(void)argc;
	st_config c = *conf;
	c.sandbox.root = "env";
	char cwd[PATH_MAX];
	if (!getcwd(cwd, sizeof cwd)) {
		char e[128];
		fprintf(stderr, "sting: env: getwd: %s\n", sb_errtext(errno, e));
		return 1;
	}
	st_sandbox_opts o = {.size_bytes = c.sandbox.size_bytes, .size_percent = c.sandbox.size_percent,
			     .no_net = !c.sandbox.network};
	return one_shot(&c, env, cwd, &o, argv, false);
}

int st_env_shell(const st_config *conf, const char *env)
{
	char *argv[] = {"/bin/bash", "-l", NULL};
	return st_env_run(conf, env, 2, argv);
}

/* ---- sting env commit: /commit submitted to the session ---- */

struct submit {
	st_loop *loop;
	char id[ST_ID_LEN + 1];
	char *notice;
	char *err;
	bool over;
};

static void submit_event(void *ud, const st_envelope *env)
{
	struct submit *s = ud;
	if (s->over)
		return;
	if (!env) {
		s->over = true;
		st_loop_stop(s->loop);
		return;
	}
	if (!str_is(env->op, s->id) && !str_is(env->cause, s->id))
		return;
	if (env->kind == ST_KIND_NOTICE) {
		size_t n = env->body.notice.text.n;
		while (n && env->body.notice.text.p[n - 1] == '\n')
			n--;
		s->notice = st_xstrndup(env->body.notice.text.p, n);
	} else if (env->kind == ST_KIND_ERROR) {
		s->err = dupstr(env->body.error.message);
	} else {
		return;
	}
	s->over = true;
	st_loop_stop(s->loop);
}

int st_env_commit(const st_config *conf, const char *agent, const char *name)
{
	(void)conf;
	st_buf line = {0};
	st_buf_printf(&line, "/commit %s%s%s", agent, name ? " " : "", name ? name : "");
	char *path = ui_find_session(NULL);
	if (!path) {
		const char *m = st_errmsg();
		if (!strncmp(m, "attach: ", 8))
			m += 8;
		fprintf(stderr, "sting: env: %s\n", m);
		st_buf_free(&line);
		return 1;
	}
	char user[128], pr[160];
	snprintf(pr, sizeof pr, "human:%s", host_user_name(user, sizeof user));
	struct submit s = {.loop = st_loop_new()};
	st_hello h = {S(pr), S("sting/env"), S(STING_VERSION), S("")};
	st_envelope *w = NULL;
	st_client *cl = st_client_dial(s.loop, path, &h, &w, submit_event, &s);
	free(path);
	if (!cl) {
		fprintf(stderr, "sting: env: %s\n", st_errmsg());
		st_loop_free(s.loop);
		st_buf_free(&line);
		return 1;
	}
	char me[256];
	snprintf(me, sizeof me, "%.*s", (int)w->body.welcome.principal.n, w->body.welcome.principal.p);
	st_envelope_destroy(w);
	st_input in = {S(line.p), S("")};
	st_envelope *req = st_envelope_new(A(me[0] ? me : pr), A(ST_SESSION_DEFAULT_TARGET), NULL, ST_KIND_INPUT, &in);
	snprintf(s.id, sizeof s.id, "%.*s", (int)req->id.n, req->id.p);
	req->op = req->id;
	int rc = 1;
	if (st_client_send(cl, req) < 0) {
		fprintf(stderr, "sting: env: %s\n", st_errmsg());
	} else {
		while (!s.over)
			st_loop_run(s.loop);
		if (s.notice) {
			printf("%s\n", s.notice);
			rc = 0;
		} else if (s.err) {
			fprintf(stderr, "sting: env: %s\n", s.err);
		} else {
			fprintf(stderr, "sting: env: the session ended before answering %s\n", line.p);
		}
	}
	free(s.notice);
	free(s.err);
	st_client_close(cl);
	st_loop_free(s.loop);
	st_buf_free(&line);
	return rc;
}
