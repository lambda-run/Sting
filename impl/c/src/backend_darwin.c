/* backend_darwin.c - the Darwin sandbox backend over the guest broker.
 * Darwin has no Linux user/mount namespaces, overlayfs, tmpfs caps or
 * cgroup v2, so no local backend is built; instead every sandbox is a
 * persistent Linux-guest workspace driven over the authenticated v2 wire
 * (st_vmclient → the guest vmbroker). This file is compiled only on
 * Darwin (see Makefile LINUX_ONLY_SRC). */
#define _DARWIN_C_SOURCE
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <poll.h>
#include <stdatomic.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/xattr.h>
#include <pwd.h>
#include "sting/base.h"
#include "sting/rt.h"
#include "sting/sandbox.h"
#include "sting/json.h"
#include "sting/http.h"
#include "sting/vmclient.h"
#include "sting/vmrequest.h"
#include "sting/vmreply.h"
#include "sting/vmwindows.h"
#include "sting/vmhello.h"
#include "sting/session.h"
#include "sting/store.h"
#include "sting/build.h"
#include "sting/alpine.h"
#include "host.h"
#include <signal.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <sys/un.h>

extern char **environ;

static st_vmrequest mkreq(const st_sandbox *, uint8_t op);
static int spawn_exec(st_vmrequest *req, const st_sandbox *sb, char *const argv[],
	char *const envp[], const char *dir);
static st_sandbox *env_sandbox_mode(const st_config *, const char *env, bool unconf);
static void env_op_error(st_sandbox *sb);
static const st_vmwindows_channel exec_lanes[3];

/* Upload-time snapshot of one host path — Apply's baseline: the host file's
 * current digest is verified against this before a fetched change may
 * overwrite it (matching Go vmupload.Entry + hostBaseline). */
typedef struct {
	char *path;          /* canonical relative path */
	uint8_t digest[32];  /* sha256 of regular-file content at upload */
	int64_t size;
	uint32_t mode;
	uint8_t kind;        /* 'f' file, 'd' dir, 'l' link */
	char *target;        /* link text for 'l' */
} st_manifest_entry;

/* A guest-side sandbox: one persistent target/workspace + the config to
 * open a fresh serialized session per operation. */
struct st_sandbox {
	st_vmclient_config cfg;
	st_vmtls_identity id;
	char lower[1024];
	char target_hex[33]; /* wsPath suffix */
	int64_t size;
	bool no_net;
	bool is_env; /* seeded from a named guest env (LOAD) — clean exec env */
	char env_id[65]; /* the LOADed env name, "" when none */
	bool unconfined; /* provisioning: execs run in the broker's context */
	bool closed;
	st_vmclient *uploaded; /* retained only during create+upload */
	st_manifest_entry *manifest; /* upload-time host snapshot */
	size_t n_manifest;
};

static const char broker_sock[] = "/.local/share/sting/vmvz/vz.sock";
static const char ws_root[] = "/var/sting/ws";
static const char deployment_file[] = "/.local/share/sting/vmvz/deployment.json";

static char *load_pem(const char *path, size_t *n_out);

static int unhex(const char *s, uint8_t *out, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		int hi = s[2 * i], lo = s[2 * i + 1];
		hi = hi >= '0' && hi <= '9' ? hi - '0' : hi >= 'a' && hi <= 'f' ? hi - 'a' + 10 : -1;
		lo = lo >= '0' && lo <= '9' ? lo - '0' : lo >= 'a' && lo <= 'f' ? lo - 'a' + 10 : -1;
		if (hi < 0 || lo < 0)
			return -1;
		out[i] = (uint8_t)(hi << 4 | lo);
	}
	return s[2 * n] == '\0' ? 0 : -1;
}

/* The deployment's bootstrap document (Go loadDeployment): the broker
 * socket plus the binding and the create/diff digests the admission policy
 * must match. Absent or malformed files are not fatal — the bare socket
 * default stands (Go backendConfig). cfg->sock points into `sockbuf`. */
static void load_deployment(st_vmclient_config *cfg, char *sockbuf, size_t sockcap)
{
	const char *home = getenv("HOME");
	if (!home || !*home)
		home = getpwuid(getuid())->pw_dir;
	if (!home)
		return;
	char path[1100];
	snprintf(path, sizeof path, "%s%s", home, deployment_file);
	size_t n;
	char *data = load_pem(path, &n);
	if (!data)
		return;
	st_arena *a = st_arena_new(4096);
	st_json *j = st_json_parse(a, data, n);
	free(data);
	if (!j)
		goto out;
	const char *sock = st_json_get_str(j, "sock");
	if (sock && *sock)
		snprintf(sockbuf, sockcap, "%s", sock);
	st_json *b = st_json_get(j, "binding");
	const char *sess = b ? st_json_get_str(b, "session") : NULL;
	const char *inc = b ? st_json_get_str(b, "incarnation") : NULL;
	const char *tgt = st_json_get_str(j, "target");
	const char *proj = st_json_get_str(j, "project");
	const char *env = st_json_get_str(j, "environment");
	const char *base = st_json_get_str(j, "baseline");
	if (sess && inc && tgt && proj && env && base &&
	    unhex(sess, cfg->binding.session, 16) == 0 &&
	    unhex(inc, cfg->binding.incarnation, 16) == 0 &&
	    unhex(tgt, cfg->target, 16) == 0 &&
	    unhex(proj, cfg->project, 32) == 0 &&
	    unhex(env, cfg->environment, 32) == 0 &&
	    unhex(base, cfg->baseline, 32) == 0)
		cfg->sock = sockbuf;
out:
	st_arena_free(a);
}

/* Process-wide backend config, resolved once (Go backend{}). */
static struct {
	pthread_mutex_t mu;
	bool loaded;
	char sock[512];
	st_vmclient_config cfg;
} backend = {PTHREAD_MUTEX_INITIALIZER, false, {0}, {0}};

static const st_vmclient_config *backend_cfg(void)
{
	pthread_mutex_lock(&backend.mu);
	if (!backend.loaded) {
		const char *home = getenv("HOME");
		if (!home || !*home)
			home = getpwuid(getuid())->pw_dir;
		if (home)
			snprintf(backend.sock, sizeof backend.sock, "%s%s", home, broker_sock);
		else
			snprintf(backend.sock, sizeof backend.sock, "/tmp/sting-vz.sock");
		memset(&backend.cfg, 0, sizeof backend.cfg);
		backend.cfg.sock = backend.sock;
		backend.cfg.allowed = ST_VMREQUEST_ALL;
		load_deployment(&backend.cfg, backend.sock, sizeof backend.sock);
		backend.cfg.sock = backend.sock;
		backend.loaded = true;
	}
	pthread_mutex_unlock(&backend.mu);
	return &backend.cfg;
}

/* Load a PEM file's bytes; returns malloc'd, NUL-terminated, or NULL. */
static char *load_pem(const char *path, size_t *n_out)
{
	int fd = open(path, O_RDONLY);
	if (fd < 0)
		return NULL;
	struct stat st;
	if (fstat(fd, &st) < 0 || st.st_size < 0 || st.st_size > 1 << 16) {
		close(fd);
		return NULL;
	}
	char *b = malloc(st.st_size + 1);
	if (!b) {
		close(fd);
		return NULL;
	}
	ssize_t n = read(fd, b, st.st_size);
	close(fd);
	if (n != st.st_size) {
		free(b);
		return NULL;
	}
	b[n] = 0;
	*n_out = n;
	return b;
}

/* The deployment's pinned client identity, like Go defaultIdentity:
 * ~/.local/share/sting/vmvz/tls/{client.crt,client.key,ca.crt}. */
static int default_identity(st_vmtls_identity *id)
{
	const char *home = getenv("HOME");
	if (!home || !*home)
		home = getpwuid(getuid())->pw_dir;
	if (!home)
		return -1;
	char root[1024];
	snprintf(root, sizeof root, "%s/.local/share/sting/vmvz/tls", home);
	char path[1100];
	size_t n;
	snprintf(path, sizeof path, "%s/client.crt", root);
	id->certificate = load_pem(path, &n);
	id->certificate_n = n;
	snprintf(path, sizeof path, "%s/client.key", root);
	id->private_key = load_pem(path, &n);
	id->private_key_n = n;
	snprintf(path, sizeof path, "%s/broker.crt", root);
	id->peer_certificate = load_pem(path, &n);
	id->peer_certificate_n = n;
	id->peer_name = "broker.sting.invalid";
	if (!id->certificate || !id->private_key || !id->peer_certificate) {
		free((void *)id->certificate);
		free((void *)id->private_key);
		free((void *)id->peer_certificate);
		return -1;
	}
	return 0;
}

static void free_identity(st_vmtls_identity *id)
{
	free((void *)id->certificate);
	free((void *)id->private_key);
	free((void *)id->peer_certificate);
}

/* wsPath is the sandbox's workspace mount inside the guest —
 * /var/sting/ws/ws-<target>, matching Go. */
static void ws_path(const st_sandbox *sb, char *out, size_t n)
{
	snprintf(out, n, "%s/ws-%s", ws_root, sb->target_hex);
}

/* Check out one serialized session for an operation — a warm pooled conn
 * for this deployment when the pool has one, else a fresh connect; callers
 * release it with st_vmclient_put. The dial/TLS/hello/admission chain runs
 * once per conn instead of once per op. */
static st_vmclient *sandbox_conn(const st_sandbox *sb)
{
	st_vmclient *c = st_vmclient_take(&sb->cfg);
	return c;
}

/* shellQ parity: append 's' as a single-quoted token, escaping embedded
 * quotes as '\'' — safe for /bin/sh -c interpolation in the guest. */
static void shq_into(st_buf *b, const char *s)
{
	st_buf_putc(b, '\'');
	for (const char *p = s; *p; p++) {
		if (*p == '\'')
			st_buf_put(b, "'\\''", 4);
		else
			st_buf_putc(b, *p);
	}
	st_buf_putc(b, '\'');
}

/* Send a non-channel admit and take the reply's outcome. */
static int admit_control(st_vmclient *c, const st_vmrequest *req, st_vmreply *out)
{
	if (st_vmclient_admit(c, req, out) < 0)
		return -1;
	if (out->outcome != ST_VMREPLY_SUCCESS) {
		st_seterr("sandbox: broker rejected the request (outcome %u)", out->outcome);
		return -1;
	}
	return 0;
}

/* ---- the runtime (sting/rt.h): real sandbox lifecycle over the guest ---- */

struct reg { char *name; st_sandbox *sb; };
struct st_rt {
	st_loop *loop;
	const st_config *conf; /* judge sandboxes read sandbox.size (Go r.conf) */
	st_vmclient_config cfg;
	bool env;           /* sandbox.root != "host" (spec/env.md 8.6) */
	char env_name[65];  /* the session's named env (rt opts .env), "" = none */
	struct reg *agents; /* session's named agent sandboxes */
	size_t n_agents;
};

st_rt *st_rt_new(st_loop *loop, const st_config *conf, const st_rt_opts *o)
{
	st_rt *r = calloc(1, sizeof *r);
	if (!r)
		return NULL;
	r->loop = loop;
	r->conf = conf;
	r->cfg = *backend_cfg();
	/* Go rt.New: env mode unless the config pins the host. The session's
	 * env (o->env) selects the guest env agent sandboxes LOAD before
	 * CREATE — an empty name means fresh workspaces. */
	r->env = !conf->sandbox.root || strcmp(conf->sandbox.root, "host") != 0;
	if (r->env && o && o->env)
		snprintf(r->env_name, sizeof r->env_name, "%s", o->env);
	return r;
}

void st_rt_begin(st_rt *r) { (void)r; }
int st_rt_wait(st_rt *r) { (void)r; return 0; }
void st_rt_when_ready(st_rt *r, st_rt_ready_fn fn, void *ud)
{
	(void)r;
	fn(ud, ST_RT_OK, NULL);
}
bool st_rt_is_env(const st_rt *r) { return r && r->env; }
void st_rt_free(st_rt *r)
{
	if (!r)
		return;
	for (size_t i = 0; i < r->n_agents; i++)
		free(r->agents[i].name);
	free(r->agents);
	free(r);
}

/* An agent workspace request: the guest sandbox is created off the loop
 * (the TLS connect and the project upload block on the broker) on a detached
 * worker, and the callback is always delivered on the loop through
 * st_loop_post — matching rt.c's job/done-queue contract where cb never
 * runs inside st_rt_agent. Ownership follows http.c's resolve_job:
 *   RUNNING -> POSTED    (worker finished first: the posted task frees)
 *   RUNNING -> CANCELLED (cancelled first: the worker frees, never posts) */
enum { REQ_RUNNING, REQ_POSTED, REQ_CANCELLED };

struct st_rt_req {
	_Atomic int state;
	st_loop *loop;
	st_rt_agent_cb cb;
	void *ud;
	char *dir;
	st_sandbox_opts o;
	st_sandbox *sb;
	int kind;
	char *msg;
};

static void req_free(struct st_rt_req *q)
{
	st_sandbox_free(q->sb);
	free(q->msg);
	free(q->dir);
	free(q);
}

static void agent_deliver(st_loop *l, void *ud)
{
	struct st_rt_req *q = ud;
	if (atomic_load(&q->state) == REQ_CANCELLED) {
		req_free(q);
		return;
	}
	st_rt_agent_cb cb = q->cb;
	void *ud2 = q->ud;
	st_sandbox *sb = q->sb;
	int kind = q->kind;
	char *msg = q->msg;
	q->sb = NULL;
	q->msg = NULL;
	req_free(q);
	cb(ud2, sb, NULL, kind, msg);
	free(msg);
}

static void *agent_thread(void *ud)
{
	struct st_rt_req *q = ud;
	q->sb = st_sandbox_new(q->dir, &q->o);
	if (q->sb) {
		q->kind = ST_RT_OK;
	} else {
		q->kind = ST_RT_SANDBOX;
		q->msg = strdup(st_errmsg());
	}
	int expect = REQ_RUNNING;
	if (atomic_compare_exchange_strong(&q->state, &expect, REQ_POSTED))
		st_loop_post(q->loop, agent_deliver, q);
	else
		req_free(q); /* cancelled while the worker ran */
	return NULL;
}

st_rt_req *st_rt_agent(st_rt *r, const char *dir, const st_sandbox_opts *o, st_rt_agent_cb cb,
		       void *ud)
{
	struct st_rt_req *q = calloc(1, sizeof *q);
	if (!q)
		return NULL;
	atomic_init(&q->state, REQ_RUNNING);
	q->loop = r->loop;
	q->cb = cb;
	q->ud = ud;
	q->dir = strdup(dir);
	q->o = o ? *o : (st_sandbox_opts){0};
	/* Go rt.envOpts: env mode seeds the sandbox from the session's named
	 * env unless the caller picked one; empty means a fresh workspace. */
	if (r->env && r->env_name[0] && (!q->o.env_id || !*q->o.env_id))
		q->o.env_id = r->env_name;
	q->o.tree = NULL; /* a host-materialized tree is a Linux store concept */
	pthread_t th;
	if (pthread_create(&th, NULL, agent_thread, q) != 0) {
		free(q->dir);
		free(q);
		return NULL;
	}
	pthread_detach(th);
	return q;
}

void st_rt_cancel(st_rt_req *q)
{
	if (!q)
		return;
	/* REQ_CANCELLED wins over both transitions: a worker still RUNNING frees
	 * the req itself, a POSTED one is dropped by the delivery task. */
	atomic_store(&q->state, REQ_CANCELLED);
}

st_sandbox *st_rt_sandbox(st_rt *r, const char *dir, const st_sandbox_opts *o, int *kind)
{
	st_sandbox_opts eo = o ? *o : (st_sandbox_opts){0};
	if (r->env && r->env_name[0] && (!eo.env_id || !*eo.env_id))
		eo.env_id = r->env_name;
	st_sandbox *sb = st_sandbox_new(dir, &eo);
	if (!sb) {
		*kind = ST_RT_SANDBOX;
		return NULL;
	}
	*kind = ST_RT_OK;
	return sb;
}
int st_rt_parked(st_rt *r) { (void)r; return 0; }
int st_rt_live(st_rt *r) { (void)r; return 0; }
void st_rt_register(st_rt *r, const char *name, st_sandbox *sb)
{
	for (size_t i = 0; i < r->n_agents; i++)
		if (!strcmp(r->agents[i].name, name)) {
			r->agents[i].sb = sb;
			return;
		}
	struct reg *n = realloc(r->agents, (r->n_agents + 1) * sizeof *n);
	if (!n)
		return;
	r->agents = n;
	r->agents[r->n_agents].name = strdup(name);
	r->agents[r->n_agents].sb = sb;
	r->n_agents++;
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
/* A commit/load env ref rides the control ops on sb's target: the broker
 * snapshots ws-<target> into envs/<name> (commit) or seeds it back (load). */
static int env_op(st_sandbox *sb, uint8_t op, const char *name)
{
	st_vmclient *c = sandbox_conn(sb);
	if (!c)
		return -1;
	st_vmrequest req = mkreq(sb, op);
	req.body.name = (st_vmrequest_bytes){(const uint8_t *)name, strlen(name)};
	st_vmreply reply;
	int rc = admit_control(c, &req, &reply);
	st_vmclient_put(c);
	/* A failed LOAD/COMMIT parks its reason in the target's env sidecar
	 * like ManageEnv — the reply carries only the outcome. */
	if (rc < 0)
		env_op_error(sb);
	return rc;
}
int st_rt_commit_sync(st_rt *r, st_sandbox *sb, const char *agent, const char *name,
		      char **notice)
{
	(void)r;
	*notice = NULL;
	if (!sb || sb->closed) {
		st_seterr("commit: no sandbox");
		return -1;
	}
	if (!name || !*name)
		name = ST_DEFAULT_REF;
	if (env_op(sb, ST_VMREQUEST_COMMIT, name) < 0)
		return -1;
	st_buf b = {0};
	st_buf_printf(&b, "committed %s as %s", agent, name);
	*notice = b.p;
	return 0;
}
/* Async commit mirrors st_rt_agent's req machine: the guest round-trip runs
 * on a detached worker and the callback is always delivered on the loop. */
struct commit_work {
	_Atomic int state;
	st_loop *loop;
	st_rt_commit_cb cb;
	void *ud;
	st_sandbox *sb;
	char *agent, *name, *notice, *err;
};
static void commit_work_free(struct commit_work *w)
{
	free(w->agent);
	free(w->name);
	free(w->notice);
	free(w->err);
	free(w);
}
static void commit_deliver(st_loop *l, void *ud)
{
	struct commit_work *w = ud;
	(void)l;
	if (atomic_load(&w->state) == REQ_CANCELLED) {
		commit_work_free(w);
		return;
	}
	st_rt_commit_cb cb = w->cb;
	void *u = w->ud;
	char *notice = w->notice, *err = w->err;
	w->notice = w->err = NULL;
	commit_work_free(w);
	cb(u, notice, err);
	free(notice);
	free(err);
}
static void *commit_thread(void *ud)
{
	struct commit_work *w = ud;
	if (!w->sb || st_rt_commit_sync(NULL, w->sb, w->agent, w->name, &w->notice) < 0)
		w->err = strdup(st_errmsg());
	int expect = REQ_RUNNING;
	if (atomic_compare_exchange_strong(&w->state, &expect, REQ_POSTED))
		st_loop_post(w->loop, commit_deliver, w);
	else
		commit_work_free(w);
	return NULL;
}
void st_rt_commit(st_rt *r, st_sandbox *sb, const char *agent, const char *name,
		  st_rt_commit_cb cb, void *ud)
{
	struct commit_work *w = calloc(1, sizeof *w);
	if (!w) {
		cb(ud, NULL, "out of memory");
		return;
	}
	atomic_init(&w->state, REQ_RUNNING);
	w->loop = r->loop;
	w->cb = cb;
	w->ud = ud;
	w->sb = sb;
	w->agent = strdup(agent);
	w->name = name ? strdup(name) : NULL;
	pthread_t th;
	if (pthread_create(&th, NULL, commit_thread, w) != 0) {
		commit_work_free(w);
		cb(ud, NULL, "commit thread failed");
		return;
	}
	pthread_detach(th);
}
st_sandbox *st_rt_judge(st_rt *r, const char *dir, st_sandbox *agent, bool post, int *kind)
{
	(void)agent; (void)post;
	/* Go rt.Judge: a network-isolated sandbox over dir at the configured
	 * size; envOpts applies the session's named env the same way Agent
	 * does. */
	st_sandbox_opts eo = {.no_net = true,
			      .size_bytes = r->conf->sandbox.size_bytes,
			      .size_percent = r->conf->sandbox.size_percent};
	if (r->env && r->env_name[0])
		eo.env_id = r->env_name;
	st_sandbox *sb = st_sandbox_new(dir, &eo);
	if (!sb) {
		*kind = ST_RT_SANDBOX;
		return NULL;
	}
	*kind = ST_RT_OK;
	return sb;
}
void st_rt_status(st_rt *r, st_buf *out)
{
	/* Go rt.Status: the env line reports the guest env store, not a Linux
	 * template — sandboxes are workspaces unless sandbox.root = "host". */
	if (r->env)
		st_buf_puts(out, "env: guest env store (named snapshots)\n");
	else
		st_buf_puts(out, "env: none (sandbox.root = \"host\")\n");
	if (st_sandbox_supported() == 0)
		st_buf_puts(out, "sandbox: guest backend ready\n");
	else
		st_buf_printf(out, "sandbox: %s\n", st_errmsg());
}
void st_rt_oom_message(st_sandbox *sb, st_buf *out)
{
	(void)sb;
	st_buf_puts(out, "sandbox out of memory (guest cgroup limit)\n");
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
	/* Host RAM is not the guest's: the percent applies to the per-sandbox
	 * memory contract the client negotiates (the deployment's guest cap). */
	*out = ((int64_t)1 << 30) * conf->sandbox.ram_budget_percent / 100;
	return 0;
}
void (*st_rt_walk_hook)(const char *path, int upper);

/* A sandbox seeded from a named guest env: LoadSandbox registers the env
 * for the target — rootfs-marked envs (.sting-rootfs) make CreateSandbox
 * build an env-mode sandbox layered on the immutable tree, unmarked envs
 * get the snapshot copy into ws-<target>. A NULL env means a fresh seeded
 * workspace — `sting env run` without an env. */
static st_sandbox *env_sandbox(const st_config *conf, const char *env)
{
	return env_sandbox_mode(conf, env, false);
}

/* A throwaway sandbox for env management ops; unconf sets the create's
 * UNCONFINED flag so its execs run in the broker's context — provisioning
 * work (env installs, the build helper) needs the broker root writable. */
static st_sandbox *env_sandbox_mode(const st_config *conf, const char *env, bool unconf)
{
	st_sandbox *sb = calloc(1, sizeof *sb);
	if (!sb)
		return NULL;
	sb->cfg = *backend_cfg();
	if (default_identity(&sb->id) < 0) {
		free(sb);
		return NULL;
	}
	arc4random_buf(sb->cfg.target + 8, 8);
	for (int i = 0; i < 16; i++)
		snprintf(sb->target_hex + i * 2, 3, "%02x", sb->cfg.target[i]);
	sb->size = conf->sandbox.size_bytes > (int64_t)1 << 30
		? conf->sandbox.size_bytes : (int64_t)1 << 30;
	sb->no_net = !conf->sandbox.network;
	sb->unconfined = unconf;
	sb->cfg.identity = &sb->id;
	/* Per-op conns come from the warm pool: a completed admit leaves the
	 * session live, so LOAD and CREATE may share one pooled conn. */
	if (env && *env && env_op(sb, ST_VMREQUEST_LOAD, env) < 0) {
		free_identity(&sb->id);
		free(sb);
		return NULL;
	}
	sb->is_env = env && *env;
	if (sb->is_env)
		snprintf(sb->env_id, sizeof sb->env_id, "%s", env);
	st_vmclient *c = sandbox_conn(sb);
	if (!c) {
		free_identity(&sb->id);
		free(sb);
		return NULL;
	}
	st_vmrequest cre = mkreq(sb, ST_VMREQUEST_CREATE);
	st_vmreply reply;
	int ok = admit_control(c, &cre, &reply);
	st_vmclient_put(c);
	if (ok < 0) {
		free_identity(&sb->id);
		free(sb);
		return NULL;
	}
	return sb;
}

/* Go oneShot: after the command the project changes list on stderr —
 * identical uploads drop to baseline so a clean run prints nothing. */
static int env_list_changes(st_sandbox *sb)
{
	st_change *ch;
	size_t n;
	if (st_sandbox_diff(sb, &ch, &n) < 0) {
		fprintf(stderr, "sting: %s\n", st_errmsg());
		return -1;
	}
	for (size_t k = 0; k < n; k++)
		fprintf(stderr, "%s %s%s\n", ch[k].op.p, ch[k].path.p,
			ch[k].ignored ? " (ignored)" : "");
	st_changes_free(ch, n);
	return 0;
}

/* Wire reply → wait-style status: signaled children report 128+signal
 * like waitpid, exited ones their code; a failed outcome is -1 since no
 * child status exists (Go remoteProcess maps a failed outcome to 127 at
 * the spawn-proxy level instead). */
static int reply_status(const st_vmreply *r)
{
	if (r->outcome != ST_VMREPLY_SUCCESS)
		return -1;
	if (r->termination == ST_VMREPLY_EXITED)
		return r->exit_code;
	if (r->termination == ST_VMREPLY_SIGNALED)
		return 128 + (int)r->signal;
	return -1;
}

/* Terminal signal forwarding: on Linux the exec'd command shares sting's
 * process group and ^C reaches it from the terminal; on Darwin the child
 * runs in the guest, outside every host group, so the frontend catches
 * SIGINT/SIGQUIT and forwards the guest-numbered byte over the exec's
 * channel-0 control lane. The broker delivers it to the child's process
 * group and the real reaped status rides the completion reply. */
static volatile sig_atomic_t guest_sig;

static void on_guest_sig(int sig) { guest_sig = sig; }

/* Darwin signal numbers diverge from Linux for the BSD-extended set —
 * SIGUSR1 is 30 here, 10 there; SIGBUS 10 here, 7 there — so the whole
 * range is spelled out rather than ranged. Zero means no guest equivalent
 * (SIGEMT, SIGINFO): the signal is dropped, never mistranslated. */
static int guest_sig_linux(int sig)
{
	switch (sig) {
	case SIGHUP: case SIGINT: case SIGQUIT: case SIGILL:
	case SIGTRAP: case SIGABRT: case SIGFPE: case SIGKILL:
	case SIGSEGV: case SIGPIPE: case SIGALRM: case SIGTERM:
		return sig;
	case SIGBUS:    return 7;
	case SIGSYS:    return 31;
	case SIGURG:    return 23;
	case SIGSTOP:   return 19;
	case SIGTSTP:   return 20;
	case SIGCONT:   return 18;
	case SIGCHLD:   return 17;
	case SIGTTIN:   return 21;
	case SIGTTOU:   return 22;
	case SIGIO:     return 29;
	case SIGXCPU:   return 24;
	case SIGXFSZ:   return 25;
	case SIGVTALRM: return 26;
	case SIGPROF:   return 27;
	case SIGWINCH:  return 28;
	case SIGUSR1:   return 10;
	case SIGUSR2:   return 12;
	}
	return 0;
}

/* Forward a caught terminal signal to the guest exec group. */
static void guest_sig_send(st_vmexec *ex)
{
	if (!guest_sig)
		return;
	int sig = guest_sig_linux(guest_sig);
	guest_sig = 0;
	if (sig)
		st_vmexec_sendq_signal(ex, (uint8_t)sig);
}

/* Install the forwarding handler for one exec pump; restore afterwards.
 * A NULL prev installs, a NULL sa restores — the paired calls bracket the
 * pump loop so callers' own dispositions survive outside it. */
static void guest_sig_watch(struct sigaction *oint, struct sigaction *oquit)
{
	struct sigaction sa = {.sa_handler = on_guest_sig};
	sigemptyset(&sa.sa_mask);
	guest_sig = 0;
	sigaction(SIGINT, &sa, oint);
	sigaction(SIGQUIT, &sa, oquit);
}

/* Restore the saved dispositions, then re-deliver a caught signal under
 * them: on Linux the terminal's signal reaches every process in the
 * group, so a caller that dies on ^C must still die — the swallow is only
 * a forwarding hop, not a disposition change. Callers that ignored the
 * signal (cmd_sandbox's SIG_IGN) absorb it and proceed to report the
 * child's status. */
static void guest_sig_unwatch(const struct sigaction *oint, const struct sigaction *oquit)
{
	sigaction(SIGINT, oint, NULL);
	sigaction(SIGQUIT, oquit, NULL);
	if (guest_sig)
		raise(guest_sig);
	guest_sig = 0;
}

/* Interactive exec: stdin is pumped to channel 1 between exec polls so a
 * real shell reads the terminal instead of a one-shot stdin buffer. */
static int env_interactive(st_sandbox *sb, char *const argv[])
{
	st_vmclient *c = sandbox_conn(sb);
	if (!c)
		return -1;
	st_vmrequest req = mkreq(sb, ST_VMREQUEST_EXEC);
	char **envp = sb->is_env ? st_sandbox_environ(sb, getenv("TERM")) : environ;
	spawn_exec(&req, sb, argv, envp, st_sandbox_lower(sb));
	st_vmexec *ex = st_vmclient_exec(c, &req, exec_lanes, 3);
	if (sb->is_env) {
		for (size_t i = 0; envp[i]; i++)
			free(envp[i]);
		free(envp);
	}
	if (!ex) {
		st_vmclient_put(c);
		return -1;
	}
	st_vmexec_sendq_grant(ex, 2, ST_VMWINDOW_MAX);
	st_vmexec_sendq_grant(ex, 3, ST_VMWINDOW_MAX);
	bool stdin_open = true, drained[4] = {0};
	uint64_t send_credit = 0; /* broker-granted ch1 send window */
	struct sigaction oint, oquit;
	guest_sig_watch(&oint, &oquit);
	while (!st_vmexec_settled(ex)) {
		guest_sig_send(ex);
		if (stdin_open && send_credit &&
		    st_vmexec_sendq_pending(ex) < ST_VMWINDOW_MAX) {
			struct pollfd pfd = {STDIN_FILENO, POLLIN, 0};
			if (poll(&pfd, 1, 0) > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) {
				uint8_t buf[8192];
				size_t cap = send_credit < sizeof buf ? (size_t)send_credit : sizeof buf;
				ssize_t n = read(STDIN_FILENO, buf, cap);
				if (n <= 0) {
					if (st_vmexec_sendq_end(ex, 1) < 0)
						break;
					stdin_open = false;
				} else if (st_vmexec_sendq_data(ex, 1, buf, (size_t)n) < 0) {
					break;
				} else {
					send_credit -= (uint64_t)n;
				}
			}
		}
		st_vmdata2_event ev;
		int rc = st_vmexec_poll(ex, &ev);
		if (rc < 0)
			break;
		if (rc == 1)
			continue;
		if (ev.kind == ST_VMWIRE_REPLY)
			break; /* ReplyFailed stashed; st_vmexec_reply drains it */
		if (ev.kind == ST_VMWIRE2_CREDIT && ev.channel == 1) {
			send_credit += ev.credit;
		} else if (ev.kind == ST_VMWIRE_DATA && ev.size && (ev.channel == 2 || ev.channel == 3)) {
			write(ev.channel == 2 ? STDOUT_FILENO : STDERR_FILENO, ev.data, ev.size);
			uint32_t room;
			if (st_vmexec_recv_room(ex, ev.channel, &room) && room)
				st_vmexec_sendq_grant(ex, ev.channel, room);
		} else if (ev.kind == ST_VMWIRE_END && ev.channel < 4 && !drained[ev.channel]) {
			drained[ev.channel] = true;
			st_vmexec_sendq_drained(ex, ev.channel);
		}
	}
	st_vmexec_sendq_flush(ex);
	guest_sig_unwatch(&oint, &oquit);
	st_vmreply reply;
	st_vmexec_reply(ex, &reply);
	st_vmexec_close(ex);
	st_vmclient_put(c);
	return reply_status(&reply);
}

/* `sting env run|shell` build the sandbox like Go's r.Sandbox(dir,
 * o.EnvID): a named env LOADs and replaces the project upload, an empty
 * env means a fresh workspace with the current directory uploaded. */
static st_sandbox *env_run_sandbox(const st_config *conf, const char *env)
{
	char cwd[PATH_MAX];
	if (!getcwd(cwd, sizeof cwd)) {
		st_seterr("getwd: %s", strerror(errno));
		return NULL;
	}
	st_sandbox_opts o = {.size_bytes = conf->sandbox.size_bytes,
			     .size_percent = conf->sandbox.size_percent,
			     .no_net = !conf->sandbox.network,
			     .env_id = env && *env ? env : NULL};
	return st_sandbox_new(cwd, &o);
}

int st_env_run(const st_config *conf, const char *env, int argc, char **argv)
{
	(void)argc;
	st_sandbox *sb = env_run_sandbox(conf, env);
	if (!sb) {
		fprintf(stderr, "sting: env: %s\n", st_errmsg());
		return 1;
	}
	static const int fds[3] = {0, 1, 2};
	/* Env sandboxes get a clean env (Go sb.Environ: no host variable
	 * passes through); a fresh workspace inherits the host environ. */
	char **envp = sb->is_env ? st_sandbox_environ(sb, getenv("TERM")) : environ;
	pid_t pid = st_sandbox_spawn(sb, argv, envp, st_sandbox_lower(sb), fds, 3, false, false);
	if (sb->is_env) {
		for (size_t i = 0; envp[i]; i++)
			free(envp[i]);
		free(envp);
	}
	int ws = 0;
	if (pid < 0) {
		fprintf(stderr, "sting: %s\n", st_errmsg());
		st_sandbox_free(sb);
		return 127;
	}
	while (st_wait_child(pid, &ws, 0) < 0 && errno == EINTR) {
	}
	int status = WIFSIGNALED(ws) ? 128 + WTERMSIG(ws) : WEXITSTATUS(ws);
	if (env_list_changes(sb) < 0) {
		st_sandbox_free(sb);
		return 1;
	}
	st_sandbox_free(sb);
	return status;
}
int st_env_shell(const st_config *conf, const char *env)
{
	st_sandbox *sb = env_run_sandbox(conf, env);
	if (!sb) {
		fprintf(stderr, "sting: env: %s\n", st_errmsg());
		return 1;
	}
	char *argv[] = {"/bin/bash", "-l", NULL};
	int rc = env_interactive(sb, argv);
	if (rc >= 0 && env_list_changes(sb) < 0)
		rc = -1;
	st_sandbox_free(sb);
	return rc < 0 ? 1 : rc;
}

/* `sting env commit` submits /commit to the running session, identical to
 * rt.c: the session's host commits the agent's registered sandbox. */
struct env_submit {
	st_loop *loop;
	char id[ST_ID_LEN + 1];
	char *notice;
	char *err;
	bool over;
};
static void env_submit_event(void *ud, const st_envelope *env)
{
	struct env_submit *s = ud;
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
		s->notice = strndup(env->body.notice.text.p, n);
	} else if (env->kind == ST_KIND_ERROR) {
		s->err = strdup(env->body.error.message.p);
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
	struct env_submit s = {.loop = st_loop_new()};
	st_hello h = {S(pr), S("sting/env"), S(STING_VERSION), S("")};
	st_envelope *w = NULL;
	st_client *cl = st_client_dial(s.loop, path, &h, &w, env_submit_event, &s);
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

/* ---- sandboxes (sting/sandbox.h) over the guest broker ---- */

static st_vmrequest mkreq(const st_sandbox *sb, uint8_t op)
{
	st_vmrequest r;
	memset(&r, 0, sizeof r);
	r.operation = op;
	r.binding = sb->cfg.binding;
	memcpy(r.target, sb->cfg.target, 16);
	if (op == ST_VMREQUEST_CREATE) {
		memcpy(r.body.create.project, sb->cfg.project, 32);
		memcpy(r.body.create.environment, sb->cfg.environment, 32);
		r.body.create.contract.capabilities = ST_VM_REQUIRED;
		r.body.create.flags = sb->no_net ? 0 : ST_VMCREATE_SHARE_NETNS;
		if (sb->unconfined)
			r.body.create.flags |= ST_VMCREATE_UNCONFINED;
		r.body.create.contract.memory = sb->size;
		r.body.create.contract.pids = 64;
	} else if (op == ST_VMREQUEST_DIFF) {
		memcpy(r.body.baseline, sb->cfg.baseline, 32);
	}
	return r;
}

/* Recursive lower walk collecting the upload-time manifest (Apply's
 * baseline). Its DFS order — a dir lands before its children — is also
 * the tar stream's emit order. */
struct upload_walk {
	st_manifest_entry *m;
	size_t mlen, mcap;
	int err;
};

/* Hash a regular file's bytes into e->digest; -1 on read/hash failure. */
static int file_digest(const char *full, st_manifest_entry *e)
{
	int fd = open(full, O_RDONLY);
	uint32_t fix = 0;
	/* Borrow owner-read like tar_open/Go's gbReadFile: a suid-only helper
	 * (busybox's bbsuid, mode 6111) has no read bit but must hash like any
	 * other file — skip only what stays unreadable after the borrow. */
	if (fd < 0 && errno == EACCES && !(e->mode & 0400) &&
	    chmod(full, e->mode | 0400) == 0) {
		fix = e->mode;
		fd = open(full, O_RDONLY);
	}
	if (fd < 0)
		return -1;
	st_sha256_ctx *h = st_sha256_new();
	char buf[8192];
	ssize_t n;
	while ((n = read(fd, buf, sizeof buf)) > 0)
		st_sha256_update(h, buf, n);
	close(fd);
	if (fix)
		chmod(full, fix);
	int r = (n < 0 || !h || st_sha256_final(h, e->digest) < 0) ? -1 : 0;
	st_sha256_free(h);
	return r;
}

/* Append one walk entry to the manifest; -1 on allocation failure. */
static int manifest_add(struct upload_walk *w, const char *rel, char kind,
	const struct stat *st, const char *target)
{
	if (w->mlen == w->mcap) {
		size_t nc = w->mcap ? w->mcap * 2 : 64;
		st_manifest_entry *n = realloc(w->m, nc * sizeof *n);
		if (!n)
			return -1;
		w->m = n;
		w->mcap = nc;
	}
	st_manifest_entry *e = &w->m[w->mlen];
	memset(e, 0, sizeof *e);
	e->path = strdup(rel);
	if (!e->path)
		return -1;
	e->kind = kind;
	e->mode = st->st_mode & 07777;
	e->size = st->st_size;
	if (target) {
		e->target = strdup(target);
		if (!e->target) {
			free(e->path);
			return -1;
		}
	}
	w->mlen++;
	return 0;
}

static int r_walk(const char *root, const char *rel, int depth, struct upload_walk *w)
{
	if (depth > 32 || w->err)
		return -1;
	char full[1200];
	snprintf(full, sizeof full, "%s/%s", root, rel);
	DIR *d = opendir(full);
	if (!d)
		return -1;
	struct dirent *de;
	while ((de = readdir(d))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		char nrel[600], nfull[1200];
		snprintf(nrel, sizeof nrel, "%s%s%s", rel, *rel ? "/" : "", de->d_name);
		snprintf(nfull, sizeof nfull, "%s/%s", root, nrel);
		struct stat st;
		if (lstat(nfull, &st) < 0)
			continue;
		if (S_ISDIR(st.st_mode)) {
			if (manifest_add(w, nrel, 'd', &st, NULL) < 0)
				w->err = -1;
			r_walk(root, nrel, depth + 1, w);
		} else if (S_ISLNK(st.st_mode)) {
			char tgt[600];
			ssize_t m = readlink(nfull, tgt, sizeof tgt - 1);
			if (m > 0) {
				tgt[m] = 0;
				if (manifest_add(w, nrel, 'l', &st, tgt) < 0)
					w->err = -1;
			}
		} else if (S_ISREG(st.st_mode)) {
			if (manifest_add(w, nrel, 'f', &st, NULL) < 0) {
				w->err = -1;
			} else if (file_digest(nfull, &w->m[w->mlen - 1]) < 0) {
				/* An unreadable payload (setuid-only files like
				 * busybox's bbsuid, mode 6111) can be neither
				 * hashed nor tarred: drop the entry the way
				 * tar_emit's unreadable-file skip does, without
				 * w->err killing every later r_walk call. */
				fprintf(stderr, "sting: skipping unreadable file %s\n", nfull);
				free(w->m[w->mlen - 1].path);
				w->mlen--;
			}
		}
	}
	closedir(d);
	return w->err;
}

/* Build the 3-lane exec request for a shell command in the workspace. */
static void sh_exec(st_vmrequest *req, const char *cmd)
{
	memset(&req->body.exec, 0, sizeof req->body.exec);
	req->operation = ST_VMREQUEST_EXEC;
	req->body.exec.input = 1;
	req->body.exec.output = 2;
	req->body.exec.error = 3;
	req->body.exec.argc = 3;
	static const char sh[] = "/bin/sh", cf[] = "-c";
	req->body.exec.argv[0] = (st_vmrequest_bytes){(const uint8_t *)sh, sizeof sh - 1};
	req->body.exec.argv[1] = (st_vmrequest_bytes){(const uint8_t *)cf, sizeof cf - 1};
	req->body.exec.argv[2] = (st_vmrequest_bytes){(const uint8_t *)cmd, strlen(cmd)};
	req->body.exec.cwd = (st_vmrequest_bytes){(const uint8_t *)"", 0};
}

static const st_vmwindows_channel exec_lanes[3] = {
	{1, ST_VMWINDOW_MAX, ST_VMWINDOWS_SEND},
	{2, ST_VMWINDOW_MAX, ST_VMWINDOWS_RECEIVE},
	{3, ST_VMWINDOW_MAX, ST_VMWINDOWS_RECEIVE},
};

/* One sh -c exec in the sandbox: open a fresh session (each exec consumes
 * its conn's admission), optionally stream channel 1 through the pump,
 * then drain the output lanes and take the reply's exit status. */
static int upload_exec(st_sandbox *sb, const char *cmd, int (*stream)(st_vmexec *, void *), void *ud)
{
	st_vmclient *c = sandbox_conn(sb);
	if (!c)
		return -1;
	st_vmrequest req = mkreq(sb, ST_VMREQUEST_EXEC);
	sh_exec(&req, cmd);
	st_vmexec *ex = st_vmclient_exec(c, &req, exec_lanes, 3);
	if (!ex) {
		st_vmclient_put(c);
		return -1;
	}
	st_vmexec_sendq_grant(ex, 2, ST_VMWINDOW_MAX);
	st_vmexec_sendq_grant(ex, 3, ST_VMWINDOW_MAX);
	bool drained[4] = {0};
	int rc = 0;
	/* Streaming owns the channel-1 credit window end to end (the pump's
	 * send_credit discipline): it waits on the broker's grants and never
	 * sends beyond them. */
	if (stream && stream(ex, ud) < 0)
		rc = -1;
	/* END even on a failed stream: the guest reader must see stdin close
	 * or the exec never settles and the drain below hangs. */
	st_vmexec_sendq_end(ex, 1);
	while (!st_vmexec_settled(ex)) {
		st_vmdata2_event ev;
		int prc = st_vmexec_poll(ex, &ev);
		if (prc < 0)
			break;
		if (prc == 1)
			continue;
		if (ev.kind == ST_VMWIRE_REPLY)
			break; /* ReplyFailed stashed; st_vmexec_reply drains it */
		if (ev.kind == ST_VMWIRE_DATA && ev.size && ev.channel < 4) {
			uint32_t room;
			if (st_vmexec_recv_room(ex, ev.channel, &room) && room)
				st_vmexec_sendq_grant(ex, ev.channel, room);
		}
		if (ev.kind == ST_VMWIRE_END && ev.channel < 4 && !drained[ev.channel]) {
			drained[ev.channel] = true;
			st_vmexec_sendq_drained(ex, ev.channel);
		}
	}
	st_vmexec_sendq_flush(ex);
	st_vmreply reply;
	if (rc == 0 && st_vmexec_reply(ex, &reply) == 0 &&
	    (reply.outcome != ST_VMREPLY_SUCCESS || reply.termination != ST_VMREPLY_EXITED || reply.exit_code != 0))
		rc = 1;
	st_vmexec_close(ex);
	st_vmclient_put(c);
	return rc;
}

/* Send bytes on channel 1 strictly inside the broker's credit window:
 * wait on the peer's grants (and drain early ENDs) between sends — a
 * send larger than the window fences the session. fill() writes up to
 * cap bytes into buf, returning the count, 0 at end-of-stream and -1 on
 * error. */
static int credit_send(st_vmexec *ex, ssize_t (*fill)(void *, uint8_t *, size_t), void *ud)
{
	uint64_t credit = 0;
	bool drained[4] = {0};
	uint8_t buf[8192];
	for (;;) {
		while (credit && st_vmexec_sendq_pending(ex) < ST_VMWINDOW_MAX) {
			size_t cap = credit < sizeof buf ? (size_t)credit : sizeof buf;
			ssize_t n = fill(ud, buf, cap);
			if (n <= 0)
				return n < 0 ? -1 : 0;
			if (st_vmexec_sendq_data(ex, 1, buf, (size_t)n) < 0)
				return -1;
			credit -= (uint64_t)n;
		}
		st_vmdata2_event ev;
		int rc = st_vmexec_poll(ex, &ev);
		if (rc < 0)
			return -1;
		if (rc == 1)
			continue;
		if (ev.kind == ST_VMWIRE_REPLY)
			return -1; /* ReplyFailed stashed; the caller's reply drains it */
		if (ev.kind == ST_VMWIRE2_CREDIT && ev.channel == 1) {
			credit += ev.credit;
			continue;
		}
		if (ev.kind == ST_VMWIRE_END && ev.channel < 4 && !drained[ev.channel]) {
			drained[ev.channel] = true;
			st_vmexec_sendq_drained(ex, ev.channel);
		}
	}
}

/* fd/mem adapter keeping send_credit's callers on the pump: src >= 0
 * streams the fd; src < 0 sends n bytes from mem. */
struct credit_src {
	int fd;
	const uint8_t *mem;
	size_t n, off;
};
static ssize_t credit_fill(void *ud, uint8_t *buf, size_t cap)
{
	struct credit_src *s = ud;
	if (s->fd >= 0)
		return read(s->fd, buf, cap);
	size_t left = s->n - s->off;
	if (!left)
		return 0;
	if (cap > left)
		cap = left;
	memcpy(buf, s->mem + s->off, cap);
	s->off += cap;
	return (ssize_t)cap;
}
static int send_credit(st_vmexec *ex, int src, const uint8_t *mem, size_t n)
{
	struct credit_src s = { src, mem, n, 0 };
	return credit_send(ex, credit_fill, &s);
}

/* POSIX ustar producer for the upload stream: one 512-byte header per
 * manifest entry (dirs carry a trailing '/', links a linkname), file
 * content 512-padded, and a two-block zero trailer. tar_fill emits bytes
 * lazily as the credit pump drains them — the tree never buffers in RAM.
 * gb additionally decodes the build protocol's placeholder xattrs: a
 * whiteout/devnode placeholder file becomes a device entry and an opaque
 * directory gets a SCHILY xattr pax record (Go's gbHostTar). */
struct tar_src {
	const char *root;
	const st_manifest_entry *manifest;
	size_t n_manifest;
	bool gb;
	size_t idx;         /* next manifest entry to emit */
	int fd;             /* regular file being streamed, or -1 */
	uint64_t left;      /* its content bytes still owed to the stream */
	size_t pad;         /* alignment zeros still owed */
	uint8_t pend[2048]; /* pending header blocks or zero trailer */
	size_t poff, plen;
	bool tail;          /* trailer already queued */
	bool err;
	uint32_t fixmode;   /* mode borrowed for read, nonzero when set */
	char fixpath[2200]; /* the borrowed file, restored on close */
};

/* Open a manifest file for the stream, borrowing owner-read when the mode
 * denies it: farm entries are hardlinks to objects the store keeps under
 * their manifest mode (an execute-only suid helper has no read bit), so
 * read needs a chmod the close restores — verify checks the inode mode. */
static int tar_open(struct tar_src *t, const char *full, uint32_t mode)
{
	int fd = open(full, O_RDONLY);
	if (fd < 0 && errno == EACCES && !(mode & 0400) &&
	    chmod(full, mode | 0400) == 0) {
		fd = open(full, O_RDONLY);
		if (fd >= 0) {
			t->fixmode = mode;
			snprintf(t->fixpath, sizeof t->fixpath, "%s", full);
		}
	}
	return fd;
}

static void tar_close(struct tar_src *t)
{
	if (t->fd < 0)
		return;
	close(t->fd);
	t->fd = -1;
	if (t->fixmode) {
		chmod(t->fixpath, t->fixmode);
		t->fixmode = 0;
	}
}

/* Encode v as n-1 zero-padded octal digits + NUL into an n-byte field. */
static void tar_oct(uint8_t *f, size_t n, uint64_t v)
{
	char tmp[24];
	snprintf(tmp, sizeof tmp, "%0*llo", (int)(n - 1), (unsigned long long)v);
	memcpy(f, tmp, n - 1);
}

/* ustar name fields: rel >100 chars splits at a '/' — prefix <=155 at
 * offset 345, name <=100 at offset 0. -1 when no boundary works. */
static int tar_name(uint8_t h[512], const char *rel)
{
	size_t n = strlen(rel);
	if (n <= 100) {
		memcpy(h, rel, n);
		return 0;
	}
	const char *cut = NULL;
	for (const char *s = rel; s[1]; s++)
		if (*s == '/' && s - rel <= 155 && n - (s - rel) - 1 <= 100)
			cut = s;
	if (!cut)
		return -1;
	memcpy(h, cut + 1, n - (size_t)(cut - rel) - 1);
	memcpy(h + 345, rel, (size_t)(cut - rel));
	return 0;
}

/* Xattr names bridging an overlay upper between the guest's Linux fs and
 * the host, which cannot recreate device nodes (Go sandbox/guestbuild.go).
 */
#define GB_WHITEOUT_XATTR "user.overlay.whiteout"
#define GB_DEVNODE_XATTR "user.sting.devnode"
#define GB_OPAQUE_XATTR "user.overlay.opaque"

#ifdef __APPLE__
#define gb_getxattr(path, name, buf, n) getxattr(path, name, buf, n, 0, XATTR_NOFOLLOW)
#else
#define gb_getxattr(path, name, buf, n) getxattr(path, name, buf, n)
#endif

/* Finish a ustar header block: magic, checksum and plen accounting. */
static void tar_seal(uint8_t *h)
{
	memcpy(h + 257, "ustar\0" "00", 8); /* POSIX magic + version */
	memset(h + 148, ' ', 8);            /* checksum fields count as spaces */
	unsigned sum = 0;
	for (int i = 0; i < 512; i++)
		sum += h[i];
	char chk[8];
	snprintf(chk, sizeof chk, "%06o", sum);
	memcpy(h + 148, chk, 6);
	h[154] = '\0'; /* six digits, NUL, space */
}

/* Queue a 'x' pax header + one "SCHILY.xattr.<name>=<value>" record ahead
 * of the entry header (Go archive/tar's xattr encoding). The record's
 * length field covers its own digits; returns the bytes pend advanced, 0
 * on overflow. */
static size_t tar_pax_xattr(uint8_t *pend, const char *name, const char *value)
{
	size_t kv = strlen("SCHILY.xattr.") + strlen(name) + 1 + strlen(value);
	size_t rn = kv + 3;
	for (;; rn++) {
		size_t d = 1;
		for (size_t x = rn; x >= 10; x /= 10)
			d++;
		if (rn == d + kv + 2)
			break; /* len = digits(len) + ' ' + kv + '\n' */
	}
	uint8_t rec[256];
	int w = snprintf((char *)rec, sizeof rec, "%zu SCHILY.xattr.%s=%s\n", rn, name, value);
	if (w < 0 || (size_t)w >= sizeof rec)
		return 0;
	uint8_t *h = pend;
	memset(h, 0, 512);
	memcpy(h, "pax", 3);
	tar_oct(h + 100, 8, 0644);
	tar_oct(h + 124, 12, (uint64_t)rn);
	tar_oct(h + 136, 12, 0);
	h[156] = 'x';
	tar_seal(h);
	memset(pend + 512, 0, 512);
	memcpy(pend + 512, rec, (size_t)w);
	return 1024;
}

/* Build e's header in t->pend; for 'f' also open the file and arm the
 * content stream. 0 emitted, 1 skipped (unreadable/unstattable), -1
 * unencodable. */
static int tar_emit(struct tar_src *t, const st_manifest_entry *e)
{
	char type = '0';
	const char *link = NULL;
	uint64_t size = 0, mtime = 0;
	uint64_t devmaj = 0, devmin = 0;
	char full[2200], name[1100];
	snprintf(full, sizeof full, "%s/%s", t->root, e->path);
	snprintf(name, sizeof name, "%s%s", e->path, e->kind == 'd' ? "/" : "");
	struct stat st;
	if (lstat(full, &st) < 0)
		return 1;
	mtime = (uint64_t)st.st_mtime;
	t->plen = 0;
	if (e->kind == 'd') {
		type = '5';
		if (t->gb && gb_getxattr(full, GB_OPAQUE_XATTR, NULL, 0) >= 0) {
			t->plen = tar_pax_xattr(t->pend, GB_OPAQUE_XATTR, "y");
			if (!t->plen)
				return -1;
		}
	} else if (e->kind == 'l') {
		type = '2';
		link = e->target ? e->target : "";
		if (strlen(link) > 100)
			return -1; /* ustar linkname is unsplittable */
	} else {
		bool node = false;
		if (t->gb) {
			/* Placeholder files round-trip as device entries. */
			if (gb_getxattr(full, GB_WHITEOUT_XATTR, NULL, 0) >= 0) {
				type = '3'; /* char 0/0 is the overlay whiteout */
				node = true;
			} else {
				char dv[32];
				ssize_t dn = gb_getxattr(full, GB_DEVNODE_XATTR, dv, sizeof dv - 1);
				if (dn > 0) {
					unsigned maj, min;
					char k;
					dv[dn] = 0;
					if (sscanf(dv, "%c:%u:%u", &k, &maj, &min) == 3 &&
					    (k == 'c' || k == 'b')) {
						type = k == 'c' ? '3' : '4';
						devmaj = maj;
						devmin = min;
						node = true;
					}
				}
			}
		}
		if (!node) {
			t->fd = tar_open(t, full, (uint32_t)st.st_mode & 07777);
			if (t->fd < 0)
				return 1; /* unreadable: skip, as the old per-file loop did */
			if (fstat(t->fd, &st) < 0) {
				tar_close(t);
				return 1;
			}
			size = (uint64_t)st.st_size;
			mtime = (uint64_t)st.st_mtime;
			t->left = size;
			t->pad = (512 - size % 512) % 512;
		}
	}
	uint8_t *h = t->pend + t->plen;
	memset(h, 0, 512);
	/* A dir's trailing '/' is conventional, not load-bearing (typeflag '5'
	 * carries the kind): drop it when it is the one char over the limit. */
	if (tar_name(h, name) < 0 &&
	    (e->kind != 'd' || tar_name(h, e->path) < 0))
		return -1;
	tar_oct(h + 100, 8, e->mode);
	tar_oct(h + 108, 8, 0);            /* uid */
	tar_oct(h + 116, 8, 0);            /* gid */
	tar_oct(h + 124, 12, size);
	tar_oct(h + 136, 12, mtime);
	h[156] = (uint8_t)type;
	if (link)
		memcpy(h + 157, link, strlen(link));
	if (devmaj || devmin) {
		tar_oct(h + 329, 8, devmaj);
		tar_oct(h + 337, 8, devmin);
	}
	tar_seal(h);
	t->plen += 512;
	return 0;
}

/* Produce up to cap archive bytes; 0 once the trailer has drained. */
static ssize_t tar_fill(void *ud, uint8_t *buf, size_t cap)
{
	struct tar_src *t = ud;
	size_t off = 0;
	while (off < cap) {
		if (t->err)
			return -1;
		if (t->poff < t->plen) {
			size_t k = t->plen - t->poff;
			if (k > cap - off)
				k = cap - off;
			memcpy(buf + off, t->pend + t->poff, k);
			t->poff += k;
			off += k;
			if (t->poff == t->plen)
				t->poff = t->plen = 0;
			continue;
		}
		if (t->fd >= 0) {
			if (t->left) {
				size_t k = t->left < cap - off ? (size_t)t->left : cap - off;
				ssize_t n = read(t->fd, buf + off, k);
				if (n <= 0) {
					t->err = true; /* file shrank mid-stream */
					return -1;
				}
				t->left -= (uint64_t)n;
				off += (size_t)n;
				continue;
			}
			if (t->pad) {
				size_t k = t->pad < cap - off ? t->pad : cap - off;
				memset(buf + off, 0, k);
				t->pad -= k;
				off += k;
				continue;
			}
			tar_close(t);
			continue;
		}
		if (t->idx < t->n_manifest) {
			int r = tar_emit(t, &t->manifest[t->idx++]);
			if (r < 0) {
				t->err = true;
				return -1;
			}
			continue; /* emitted (header queued) or skipped */
		}
		if (!t->tail) {
			memset(t->pend, 0, sizeof t->pend);
			t->plen = sizeof t->pend;
			t->tail = true;
			continue;
		}
		break;
	}
	return (ssize_t)off;
}

static int stream_tar(st_vmexec *ex, void *ud)
{
	return credit_send(ex, tar_fill, ud);
}

/* Upload the host project into the guest workspace: ONE exec carries the
 * whole tree as a ustar stream on the stdin lane into busybox tar — a
 * per-file exec costs a full serialized session each, and a large tree's
 * provision script does not fit an exec argv (Go uploadTree). */
static int sandbox_upload(st_sandbox *sb)
{
	char ws[600];
	ws_path(sb, ws, sizeof ws);
	struct upload_walk w = {0};
	r_walk(sb->lower, "", 0, &w);
	sb->manifest = w.m;
	sb->n_manifest = w.mlen;
	if (!w.mlen)
		return 0;
	st_buf cmd = {0};
	st_buf_puts(&cmd, "umask 022; mkdir -p ");
	shq_into(&cmd, ws);
	st_buf_puts(&cmd, " && cd ");
	shq_into(&cmd, ws);
	st_buf_puts(&cmd, " && exec busybox tar -xf -");
	struct tar_src t = { .root = sb->lower, .manifest = sb->manifest,
		.n_manifest = sb->n_manifest, .fd = -1 };
	int rc = upload_exec(sb, cmd.p, stream_tar, &t);
	tar_close(&t);
	st_buf_free(&cmd);
	return rc;
}

st_sandbox *st_sandbox_new(const char *lower, const st_sandbox_opts *opts)
{
	if (!lower || !*lower) {
		st_seterr("sandbox: empty lower");
		return NULL;
	}
	st_sandbox *sb = calloc(1, sizeof *sb);
	if (!sb)
		return NULL;
	/* Go's absDir resolves the lower with EvalSymlinks: a missing or
	 * dangling project dir fails the sandbox before any guest work. */
	if (!realpath(lower, sb->lower)) {
		st_seterr("sandbox: lstat %s: %s", lower, strerror(errno));
		free(sb);
		return NULL;
	}
	sb->cfg = *backend_cfg();
	if (default_identity(&sb->id) < 0) {
		st_seterr("sandbox: cannot load vmvz TLS identity");
		free(sb);
		return NULL;
	}
	/* cfg.target is the deployment's namespace: its high half is the
	 * deployment ID, the low half this instance's ID. Every sandbox gets a
	 * distinct instance so concurrent agent/judge workspaces never share a
	 * guest ws, while staying inside the deployment's namespace (Go New). */
	arc4random_buf(sb->cfg.target + 8, 8);
	for (int i = 0; i < 16; i++)
		snprintf(sb->target_hex + i * 2, 3, "%02x", sb->cfg.target[i]);
	sb->size = opts && opts->size_bytes > (int64_t)1 << 30 ? opts->size_bytes : (int64_t)1 << 30;
	sb->no_net = opts && opts->no_net;
	sb->cfg.identity = &sb->id;
	/* Env mode (Go sandbox.New's opts.EnvID): LOAD binds the named guest
	 * env to this target — a rootfs-marked env makes CreateSandbox build an
	 * env-mode sandbox on the immutable tree, an unmarked env seeds the
	 * snapshot into ws-<target>. The env replaces the project upload. */
	sb->is_env = opts && opts->env_id && *opts->env_id;
	if (sb->is_env) {
		snprintf(sb->env_id, sizeof sb->env_id, "%s", opts->env_id);
		if (env_op(sb, ST_VMREQUEST_LOAD, sb->env_id) < 0) {
			free_identity(&sb->id);
			free(sb);
			return NULL;
		}
	}
	st_vmclient *c = sandbox_conn(sb);
	if (!c) {
		free_identity(&sb->id);
		free(sb);
		return NULL;
	}
	/* Create the sandbox: a direct non-channel admit carrying the project,
	 * environment and contract digests the policy admits. */
	st_vmrequest req = mkreq(sb, ST_VMREQUEST_CREATE);
	st_vmreply reply;
	if (admit_control(c, &req, &reply) < 0) {
		st_vmclient_put(c);
		free_identity(&sb->id);
		free(sb);
		return NULL;
	}
	st_vmclient_put(c);
	/* Upload the host project (each exec checks out a session for its
	 * data phase); env-mode workspaces run on the env's tree instead. A
	 * failed upload still owes the guest a Destroy — without it the
	 * created sandbox survives until the broker's lease TTL reaps it. */
	if (!sb->is_env && sandbox_upload(sb) < 0) {
		st_sandbox_free(sb);
		return NULL;
	}
	return sb;
}

const char *st_sandbox_lower(const st_sandbox *sb) { return sb->lower; }
const char *st_sandbox_view(const st_sandbox *sb)
{
	static char v[700];
	ws_path(sb, v, sizeof v);
	return v;
}
pid_t st_sandbox_init_pid(const st_sandbox *sb) { (void)sb; return 1; }
int64_t st_sandbox_size(const st_sandbox *sb) { return sb->size; }
bool st_sandbox_is_env(const st_sandbox *sb) { return sb && sb->is_env; }
const char *st_sandbox_env_id(const st_sandbox *sb) { return sb ? sb->env_id : ""; }
const char *st_sandbox_tree(const st_sandbox *sb) { (void)sb; return ""; }
st_template *st_sandbox_template(const st_sandbox *sb) { (void)sb; return NULL; }
/* The env sandbox's exec env — Go's Darwin Environ: TERM plus the guest
 * PATH, no host variable passes through. */
char **st_sandbox_environ(const st_sandbox *sb, const char *term)
{
	(void)sb;
	char **v = st_xcalloc(3, sizeof *v);
	st_buf b = {0};
	st_buf_printf(&b, "TERM=%s", term && *term ? term : "dumb");
	v[0] = strdup(b.p);
	v[1] = strdup("PATH=/bin:/usr/bin:/sbin");
	st_buf_free(&b);
	return v;
}
int st_sandbox_root_upper(const st_sandbox *sb) { (void)sb; return -1; }
int st_sandbox_oom_killed(st_sandbox *sb, bool *killed)
{
	(void)sb;
	*killed = false;
	return 0;
}
int st_sandbox_watch_oom(st_sandbox *sb, st_loop *loop, void (*fn)(void *ud), void *ud)
{
	(void)sb; (void)loop; (void)fn; (void)ud;
	return 0;
}
void st_sandbox_at_close(st_sandbox *sb, void (*fn)(void *ud), void *ud)
{
	(void)sb; (void)fn; (void)ud;
}
int st_sandbox_supported(void)
{
	/* Go Supported(): dial the deployment-resolved socket — a stale socket
	 * file from a dead broker must report unsupported, not just exist. */
	struct sockaddr_un sa = {.sun_family = AF_UNIX};
	snprintf(sa.sun_path, sizeof sa.sun_path, "%s", backend_cfg()->sock);
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;
	int rc = connect(fd, (struct sockaddr *)&sa, sizeof sa);
	close(fd);
	return rc;
}

/* Exec argv → wire exec body: a real argv vector and workspace cwd, matching
 * the Go broker's proc.Spec{Argv, Dir} — no shell quoting to corrupt. */
static int env_entry_cmp(const void *a, const void *b)
{
	const st_vmrequest_env *x = a, *y = b;
	size_t n = x->name.size < y->name.size ? x->name.size : y->name.size;
	int c = memcmp(x->name.data, y->name.data, n);
	return c ? c : (x->name.size < y->name.size ? -1 : x->name.size > y->name.size);
}

/* Insert NAME=VALUE into an exec env; a later duplicate name wins. Name
 * and value pointers are borrowed — they must outlive the request. */
static void env_put(st_vmrequest_env *env, size_t *en,
		    const char *name, size_t nl, const char *val)
{
	size_t dup = *en;
	for (size_t m = 0; m < *en; m++)
		if (env[m].name.size == nl && !memcmp(env[m].name.data, name, nl)) {
			dup = m;
			break;
		}
	if (dup == *en && *en >= ST_VMREQUEST_ITEMS)
		return;
	env[dup] = (st_vmrequest_env){
		{(const uint8_t *)name, nl}, {(const uint8_t *)val, strlen(val)}};
	*en += dup == *en;
}

/* Build an exec request. dir is a host path inside the project; the wire
 * cwd is workspace-relative ("" selects the root). envp "NAME=VALUE"
 * entries are deduped later-wins and sent in strictly ascending order —
 * the wire grammar rejects unsorted names. Net-enabled sandboxes also
 * get the proxy env vars. -1 when dir escapes root. */
static int spawn_exec(st_vmrequest *req, const st_sandbox *sb, char *const argv[],
	char *const envp[], const char *dir)
{
	const char *root = sb ? sb->lower : NULL;
	memset(&req->body.exec, 0, sizeof req->body.exec);
	req->operation = ST_VMREQUEST_EXEC;
	req->body.exec.input = 1;
	req->body.exec.output = 2;
	req->body.exec.error = 3;
	size_t i = 0;
	for (; argv[i] && i < ST_VMREQUEST_ITEMS - 1; i++)
		req->body.exec.argv[i] = (st_vmrequest_bytes){
			(const uint8_t *)argv[i], strlen(argv[i])};
	req->body.exec.argc = i;
	const char *cwd = "";
	if (dir && *dir && root && *root) {
		size_t rn = strlen(root);
		if (strncmp(dir, root, rn) || (dir[rn] && dir[rn] != '/'))
			return -1;
		cwd = dir[rn] ? dir + rn + 1 : "";
	}
	req->body.exec.cwd = (st_vmrequest_bytes){(const uint8_t *)cwd, strlen(cwd)};
	size_t en = 0;
	if (envp)
		for (size_t k = 0; envp[k]; k++) {
			const char *e = envp[k], *eq = strchr(e, '=');
			if (eq && eq != e)
				env_put(req->body.exec.env, &en, e, (size_t)(eq - e), eq + 1);
		}
	/* PATH-less execs (env run/shell pass no envp) get the workspace
	 * toolchain PATH so argv[0] resolves inside the sandbox — the default
	 * Go's provisioning execs send. */
	bool has_path = false;
	for (size_t k = 0; k < en; k++) {
		const st_vmrequest_env *e = &req->body.exec.env[k];
		if (e->name.size == 4 && !memcmp(e->name.data, "PATH", 4))
			has_path = true;
	}
	if (!has_path)
		env_put(req->body.exec.env, &en, "PATH", 4, "/bin:/sbin:/usr/bin:/usr/sbin");
	/* Networking on the no-NIC guest is the broker's loopback HTTP
	 * CONNECT proxy (Go spawnExec): the sandbox shares the broker's
	 * netns, so the proxy env vars are the reachability contract —
	 * vzlaunch bridges each CONNECT to the host over vsock :1026. */
	if (sb && !sb->no_net) {
		env_put(req->body.exec.env, &en, "STING_NET", 9, "1");
		env_put(req->body.exec.env, &en, "http_proxy", 10, "http://127.0.0.1:40002");
		env_put(req->body.exec.env, &en, "https_proxy", 11, "http://127.0.0.1:40002");
		env_put(req->body.exec.env, &en, "all_proxy", 9, "http://127.0.0.1:40002");
		const char *nh = getenv("STING_NET_HOST");
		if (nh && *nh)
			env_put(req->body.exec.env, &en, "STING_NET_HOST", 14, nh);
	}
	qsort(req->body.exec.env, en, sizeof req->body.exec.env[0], env_entry_cmp);
	req->body.exec.envc = en;
	return 0;
}

/* Pump the shell's live fds over the exec lanes in a helper process: fds[3]
 * (the shell's command pipe read-end) feeds stdin lane 1, and lane 3
 * (bash's fd4 state via sting-sh) is written to fds[4] (the shell's state
 * pipe write-end). The helper owns the exec until it settles; killing the
 * returned pid closes the conn and terminates the guest process. */
/* s with the first occurrence of pat replaced by rep; NULL without a match. */
static char *subst(const char *s, const char *pat, const char *rep)
{
	const char *p = strstr(s, pat);
	if (!p)
		return NULL;
	size_t pre = (size_t)(p - s), pn = strlen(pat), rn = strlen(rep),
	       tail = strlen(p + pn) + 1;
	char *out = malloc(pre + rn + tail);
	memcpy(out, s, pre);
	memcpy(out + pre, rep, rn);
	memcpy(out + pre + rn, p + pn, tail);
	return out;
}

static pid_t spawn_shell(st_sandbox *sb, char *const argv[], char *const envp[],
	const char *dir, const int *fds, int n_fds)
{
	/* Materialize any regular-file fd >= 3 (the rcfile) into the guest
	 * workspace and rewrite /dev/fd/N references in an argv copy, like Go's
	 * materializeFiles — the caller's argv strings cannot grow in place. */
	size_t nargv = 0;
	for (char *const *a = argv; *a; a++)
		nargv++;
	char **av = calloc(nargv + 1, sizeof *av);
	for (size_t i = 0; i < nargv; i++)
		av[i] = strdup(argv[i]);
	char wsdir[700];
	snprintf(wsdir, sizeof wsdir, "%s/ws-%s", ws_root, sb->target_hex);
	for (int i = 3; i < n_fds; i++) {
		int f = fds[i];
		if (f < 0)
			continue;
		struct stat st;
		if (fstat(f, &st) < 0 || !S_ISREG(st.st_mode))
			continue; /* pipes are live channels, not bytes */
		char gpath[700];
		snprintf(gpath, sizeof gpath, "%s/.sting-files/fd-%d", wsdir, i);
		char cmd[1600];
		snprintf(cmd, sizeof cmd, "mkdir -p '%s/.sting-files' && cat > '%s'", wsdir, gpath);
		st_vmrequest req = mkreq(sb, ST_VMREQUEST_EXEC);
		spawn_exec(&req, sb, (char *const []){"/bin/sh", "-c", cmd, NULL}, NULL, "");
		st_vmclient *c = sandbox_conn(sb);
		if (!c) continue;
		st_vmexec *ux = st_vmclient_exec(c, &req, exec_lanes, 3);
		if (ux) {
			st_vmexec_sendq_grant(ux, 2, ST_VMWINDOW_MAX); st_vmexec_sendq_grant(ux, 3, ST_VMWINDOW_MAX);
			lseek(f, 0, SEEK_SET);
			if (send_credit(ux, f, NULL, 0) < 0) {
				st_vmexec_close(ux); st_vmclient_put(c); continue;
			}
			st_vmexec_sendq_end(ux, 1);
			while (!st_vmexec_settled(ux)) { st_vmdata2_event ev; int prc = st_vmexec_poll(ux, &ev); if (prc < 0) break; if (prc == 1) continue; if (ev.kind == ST_VMWIRE_REPLY) break; if (ev.kind == ST_VMWIRE_END) st_vmexec_sendq_drained(ux, ev.channel); }
			st_vmexec_sendq_flush(ux);
			st_vmreply rp; st_vmexec_reply(ux, &rp);
			st_vmexec_close(ux);
		}
		st_vmclient_put(c);
		/* Rewrite "/dev/fd/<i>" and "/proc/self/fd/<i>" refs in av to gpath. */
		char pat1[40], pat2[40];
		snprintf(pat1, sizeof pat1, "/dev/fd/%d", i);
		snprintf(pat2, sizeof pat2, "/proc/self/fd/%d", i);
		for (char **a = av; *a; a++) {
			char *nw = subst(*a, pat1, gpath);
			if (!nw)
				nw = subst(*a, pat2, gpath);
			if (nw) {
				free(*a);
				*a = nw;
			}
		}
	}
	/* argv → sting-sh + the original argv (bash --rcfile fd5 -i). */
	pid_t pid = fork();
	if (pid < 0) {
		for (size_t i = 0; i < nargv; i++)
			free(av[i]);
		free(av);
		return -1;
	}
	if (pid == 0) {
		/* Helper: run the exec and bridge the shell's pipes to the lanes.
		 * The pump lives for the shell's whole lifetime; every fd
		 * inherited at fork stays pinned until it exits. A stray copy
		 * of a request/listener socket keeps a peer-visible conn
		 * ESTABLISHED after the parent's close — the peer waits for an
		 * EOF that never comes. Keep only stdio and the pipe set the
		 * caller passed for this shell. */
		for (int fd = 3; fd < getdtablesize(); fd++) {
			bool keep = false;
			for (int i = 0; i < n_fds && !keep; i++)
				keep = fds[i] == fd;
			if (!keep)
				close(fd);
		}
		/* A fresh conn, never the pool: the child's inherited pool state
		 * (mutex, idle conns on just-swept fds) is untrusted after fork. */
		st_vmclient *c = st_vmclient_connect(&sb->cfg);
		if (!c) _exit(1);
		char **nav = calloc(64, sizeof *nav);
		nav[0] = "/sbin/sting-sh";
		int j = 1;
		for (char **a = av; *a && j < 63; a++) nav[j++] = *a;
		nav[j] = NULL;
		st_vmrequest req = mkreq(sb, ST_VMREQUEST_EXEC);
		if (spawn_exec(&req, sb, nav, envp, dir) < 0)
			_exit(1);
		st_vmexec *ex = st_vmclient_exec(c, &req, exec_lanes, 3);
		if (!ex) _exit(1);
		st_vmexec_sendq_grant(ex, 2, ST_VMWINDOW_MAX);
		st_vmexec_sendq_grant(ex, 3, ST_VMWINDOW_MAX);
		/* fds[3] = cmdR → ch1; ch3 → fds[4] = stateW. One process drives
		 * both directions: TLS session state cannot be split across a
		 * fork boundary, so cmdR feeding and the receive pump multiplex
		 * on poll() here instead of forking a feeder. */
		int cmdR = n_fds > 3 ? fds[3] : -1;
		int stateW = n_fds > 4 ? fds[4] : -1;
		bool fed_end = false;
		if (cmdR < 0) {
			st_vmexec_sendq_end(ex, 1);
			fed_end = true;
		} else {
			fcntl(cmdR, F_SETFL, O_NONBLOCK);
		}
		bool drained[4] = {0};
		/* The wire forbids a Data frame before the peer's Credit2 grants
		 * send window: feed cmdR only inside the broker's ch1 credit. */
		uint64_t send_credit = 0;
		/* Output backlog for the local out/state pipes: a blocking write
		 * would freeze the pump on a large-output command, so bytes queue
		 * here and drain only when the peer pipe reports POLLOUT. */
		st_buf outq = {0}, stateq = {0};
		size_t outq_off = 0, stateq_off = 0;
		/* st_vmwindow_release frees buffered bytes but never returns credit:
		 * each DATA consumed is re-granted below so a stream longer than the
		 * 64 KiB receive window keeps flowing. */
		if (n_fds > 1 && fds[1] >= 0) fcntl(fds[1], F_SETFL, O_NONBLOCK);
		if (stateW >= 0) fcntl(stateW, F_SETFL, O_NONBLOCK);
		struct sigaction oint, oquit;
		guest_sig_watch(&oint, &oquit);
		while (!st_vmexec_settled(ex)) {
			guest_sig_send(ex);
			int sfd = st_vmexec_fd(ex);
			if (st_vmexec_sendq_flush(ex) < 0)
				break;
			bool outq_pend = outq_off < outq.n;
			bool stateq_pend = stateq_off < stateq.n;
			/* POLLOUT on sfd only while the outbox holds bytes: otherwise
			 * an always-writable socket would spin the whole pump. */
			bool tx_pend = st_vmexec_sendq_pending(ex) != 0;
			struct pollfd pfds[4] = {
				{sfd, POLLIN | (tx_pend ? POLLOUT : 0), 0},
				{cmdR, POLLIN | POLLHUP, 0},
				{n_fds > 1 ? fds[1] : -1, outq_pend ? POLLOUT : 0, 0},
				{stateW, stateq_pend ? POLLOUT : 0, 0},
			};
			if (sfd < 0) break;
			if (poll(pfds, 4, -1) < 0 && errno != EINTR)
				break;
			if (outq_pend && (pfds[2].revents & (POLLOUT | POLLERR | POLLHUP))) {
				ssize_t w = write(fds[1], outq.p + outq_off, outq.n - outq_off);
				if (w > 0) outq_off += (size_t)w;
				if (outq_off == outq.n) { outq.n = outq_off = 0; }
			}
			if (stateq_pend && (pfds[3].revents & (POLLOUT | POLLERR | POLLHUP))) {
				ssize_t w = write(stateW, stateq.p + stateq_off, stateq.n - stateq_off);
				if (w > 0) stateq_off += (size_t)w;
				if (stateq_off == stateq.n) { stateq.n = stateq_off = 0; }
			}
			bool in_hup = cmdR >= 0 && (pfds[1].revents & POLLHUP);
			if (cmdR >= 0 && (pfds[1].revents & (POLLIN | POLLHUP)) &&
			    st_vmexec_sendq_pending(ex) < ST_VMWINDOW_MAX) {
				char buf[8192];
				size_t cap = send_credit < sizeof buf ? (size_t)send_credit : sizeof buf;
				if (cap == 0) {
					/* No committed send credit: only a real EOF may close the
					 * lane — never send byte data on zero credit (it fences).
					 * Fall through to the exec poll: its receive pass is the
					 * only place a re-grant can arrive — skipping it here would
					 * livelock on cmdR's level-triggered POLLIN. */
					if (in_hup) {
						if (st_vmexec_sendq_end(ex, 1) < 0)
							break;
						fed_end = true;
						close(cmdR);
						cmdR = -1;
					}
				} else {
					ssize_t rn = read(cmdR, buf, cap);
					if (rn > 0) {
						if (st_vmexec_sendq_data(ex, 1, (uint8_t *)buf, (size_t)rn) < 0)
							break;
						send_credit -= (uint64_t)rn;
					} else if (rn == 0 || (rn < 0 && errno != EAGAIN && errno != EINTR)) {
						if (st_vmexec_sendq_end(ex, 1) < 0)
							break;
						fed_end = true;
						close(cmdR);
						cmdR = -1;
					}
				}
			}
			/* OpenSSL buffers decrypted plaintext poll() cannot see on sfd:
			 * st_vmexec_poll drains any complete frame every pass and idles
			 * out non-fencing instead of blocking for a full frame. */
			st_vmdata2_event ev;
			int rr = st_vmexec_poll(ex, &ev);
			if (rr < 0)
				break;
			if (rr > 0)
				continue; /* idle: loop back and keep the pipes moving */
			if (ev.kind == ST_VMWIRE_REPLY)
				break; /* ReplyFailed stashed; st_vmexec_reply drains it */
			if (ev.kind == ST_VMWIRE2_CREDIT && ev.channel == 1) {
				send_credit += ev.credit;
				continue;
			}
			if (ev.kind == ST_VMWIRE_DATA && ev.size && ev.channel == 2 && n_fds > 1 && fds[1] >= 0) {
				uint32_t room;
				st_buf_put(&outq, ev.data, ev.size);
				/* st_vmwindow_release frees buffered bytes but never returns
				 * credit: re-grant the freed room (limit-credit-buffered) so a
				 * stream longer than the 64 KiB window keeps flowing without
				 * over-topping the producer's pending send. */
				if (st_vmexec_recv_room(ex, 2, &room) && room)
					st_vmexec_sendq_grant(ex, 2, room);
			} else if (ev.kind == ST_VMWIRE_DATA && ev.size && ev.channel == 3 && stateW >= 0) {
				uint32_t room;
				st_buf_put(&stateq, ev.data, ev.size);
				if (st_vmexec_recv_room(ex, 3, &room) && room)
					st_vmexec_sendq_grant(ex, 3, room);
			} else if (ev.kind == ST_VMWIRE_END && ev.channel < 4 && !drained[ev.channel]) {
				drained[ev.channel] = true;
				st_vmexec_sendq_drained(ex, ev.channel);
			}
		}
		if (!fed_end)
			st_vmexec_sendq_end(ex, 1);
		st_vmexec_sendq_flush(ex);
		st_vmreply reply;
		st_vmexec_reply(ex, &reply);
		/* Best-effort final drain of queued output before the child exits. */
		if (outq_off < outq.n && n_fds > 1 && fds[1] >= 0)
			write(fds[1], outq.p + outq_off, outq.n - outq_off);
		if (stateq_off < stateq.n && stateW >= 0)
			write(stateW, stateq.p + stateq_off, stateq.n - stateq_off);
		st_buf_free(&outq);
		st_buf_free(&stateq);
		st_vmexec_close(ex);
		st_vmclient_close(c); /* raw connect above; the pool is untrusted post-fork */
		_exit(reply.outcome == ST_VMREPLY_SUCCESS ? 0 : 1);
	}
	for (size_t i = 0; i < nargv; i++)
		free(av[i]);
	free(av);
	return pid;
}

pid_t st_sandbox_spawn(void *ud, char *const argv[], char *const envp[], const char *dir,
		       const int *fds, int n_fds, bool setsid, bool setctty)
{
	(void)setsid; (void)setctty;
	st_sandbox *sb = ud;
	if (sb->closed || !argv || !argv[0])
		return -1;
	/* A shell spawn (fds[3]+ = the cmd/state/rcfile pipes) is a persistent
	 * exec over sting-sh, not a synchronous one-shot. */
	if (n_fds > 3)
		return spawn_shell(sb, argv, envp, dir, fds, n_fds);
	st_vmclient *c = sandbox_conn(sb);
	if (!c)
		return -1;
	char ws[600];
	ws_path(sb, ws, sizeof ws);
	st_vmrequest req = mkreq(sb, ST_VMREQUEST_EXEC);
	if (spawn_exec(&req, sb, argv, envp, dir) < 0) {
		st_vmclient_put(c);
		st_seterr("sandbox: spawn dir outside the project");
		return -1;
	}
	st_vmexec *ex = st_vmclient_exec(c, &req, exec_lanes, 3);
	if (!ex) {
		st_vmclient_put(c);
		return -1;
	}
	st_vmexec_sendq_grant(ex, 2, ST_VMWINDOW_MAX);
	st_vmexec_sendq_grant(ex, 3, ST_VMWINDOW_MAX);
	/* fds[0] is the child's stdin source (Linux dup2 contract): feed its
	 * bytes over ch1 within the broker's send credit like env_interactive;
	 * an invalid/absent fd means the child's stdin is already EOF. */
	bool stdin_open = n_fds > 0 && fds[0] >= 0, drained[4] = {0};
	uint64_t send_credit = 0;
	if (!stdin_open)
		st_vmexec_sendq_end(ex, 1);
	struct sigaction oint, oquit;
	guest_sig_watch(&oint, &oquit);
	while (!st_vmexec_settled(ex)) {
		guest_sig_send(ex);
		/* Stage stdin behind the outbox instead of entering a blocking
		 * send: a wedged write would park the loop while inbound lanes
		 * flood, deadlocking the transport against the broker's own
		 * blocked writes. The queue cap is the local backpressure. */
		if (stdin_open && send_credit &&
		    st_vmexec_sendq_pending(ex) < ST_VMWINDOW_MAX) {
			struct pollfd pfd = {fds[0], POLLIN, 0};
			if (poll(&pfd, 1, 0) > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) {
				uint8_t buf[8192];
				size_t cap = send_credit < sizeof buf ? (size_t)send_credit : sizeof buf;
				ssize_t n = read(fds[0], buf, cap);
				if (n <= 0) {
					if (st_vmexec_sendq_end(ex, 1) < 0)
						break;
					stdin_open = false;
				} else if (st_vmexec_sendq_data(ex, 1, buf, (size_t)n) < 0) {
					break;
				} else {
					send_credit -= (uint64_t)n;
				}
			}
		}
		st_vmdata2_event ev;
		/* st_vmexec_poll flushes the outbox then wakes on its 20ms
		 * bound between frames, so neither a queued send nor a caught
		 * terminal signal waits on the long receive deadline. */
		int rc = st_vmexec_poll(ex, &ev);
		if (rc < 0)
			break;
		if (rc == 1)
			continue;
		if (ev.kind == ST_VMWIRE_REPLY)
			break; /* ReplyFailed stashed; st_vmexec_reply drains it */
		if (ev.kind == ST_VMWIRE2_CREDIT && ev.channel == 1) {
			send_credit += ev.credit;
		} else if ((ev.kind == ST_VMWIRE_DATA && ev.size && ev.channel == 2) ||
		    (ev.kind == ST_VMWIRE_DATA && ev.size && ev.channel == 3)) {
			write(ev.channel == 2 ? STDOUT_FILENO : STDERR_FILENO, ev.data, ev.size);
			uint32_t room;
			if (st_vmexec_recv_room(ex, ev.channel, &room) && room)
				st_vmexec_sendq_grant(ex, ev.channel, room);
		} else if (ev.kind == ST_VMWIRE_END && ev.channel < 4 && !drained[ev.channel]) {
			drained[ev.channel] = true;
			st_vmexec_sendq_drained(ex, ev.channel);
		}
	}
	st_vmexec_sendq_flush(ex);
	guest_sig_unwatch(&oint, &oquit);
	st_vmreply reply;
	st_vmexec_reply(ex, &reply);
	st_vmexec_close(ex);
	st_vmclient_put(c);
	/* The guest child already ran to completion (a synchronous exec);
	 * callers waitpid on the returned pid. Fork a proxy child that exits
	 * with the exec's outcome so waitpid reports it truthfully. */
	pid_t pid = fork();
	if (pid < 0)
		return -1;
	if (pid == 0) {
		/* Wire termination → wait status: signaled children report
		 * 128+signal like a real waitpid, exit codes pass through
		 * untruncated, and a failed outcome reports 127 — the
		 * can't-execute convention a missing command gets. */
		int code;
		if (reply.outcome != ST_VMREPLY_SUCCESS)
			code = 127;
		else if (reply.termination == ST_VMREPLY_EXITED)
			code = reply.exit_code;
		else if (reply.termination == ST_VMREPLY_SIGNALED)
			code = 128 + (int)reply.signal;
		else
			code = 127;
		_exit(code & 0xff);
	}
	return pid;
}

/* The broker's diff op writes /var/sting/pub/diff-<target>.json in the
 * guest; the entries come back over a second session cat-ing the sidecar,
 * then parse into st_change[]. */
static int fetch_entry(st_sandbox *sb, const char *rel, st_buf *out,
	uint32_t *mode, char **link, bool *is_dir);

int st_sandbox_diff(st_sandbox *sb, st_change **out, size_t *n_out)
{
	*out = NULL;
	*n_out = 0;
	if (sb->closed)
		return -1;
	st_vmclient *c = sandbox_conn(sb);
	if (!c)
		return -1;
	st_vmrequest req = mkreq(sb, ST_VMREQUEST_DIFF);
	st_vmreply reply;
	if (admit_control(c, &req, &reply) < 0) {
		st_vmclient_put(c);
		return -1;
	}
	st_vmclient_put(c);
	/* Read the sidecar over a fresh session — real argv, no shell quoting. */
	char sidecar[700];
	snprintf(sidecar, sizeof sidecar, "/var/sting/pub/diff-%s.json", sb->target_hex);
	c = sandbox_conn(sb);
	if (!c)
		return -1;
	st_vmrequest req2 = mkreq(sb, ST_VMREQUEST_EXEC);
	char *catargs[] = {"/bin/cat", sidecar, NULL};
	spawn_exec(&req2, sb, catargs, NULL, "");
	st_buf json = {0};
	int rc = st_vmclient_exec_capture(c, &req2, exec_lanes, 3, &json);
	st_vmclient_put(c);
	if (rc != 0 || !json.n) {
		st_buf_free(&json);
		return -1;
	}
	st_arena *a = st_arena_new(4096);
	if (!a) {
		st_buf_free(&json);
		return -1;
	}
	st_json *root = st_json_parse(a, json.p, json.n);
	if (!root) {
		st_buf_free(&json);
		st_arena_free(a);
		return -1;
	}
	/* The broker's sidecar is a bare []types.Change array; an
	 * {"entries": [...]} object form is accepted too. */
	st_json *entries = root->type == ST_JSON_ARRAY ? root :
		root->type == ST_JSON_OBJECT ? st_json_get(root, "entries") : NULL;
	size_t cap = 0;
	st_change *ch = NULL;
	if (entries && entries->type == ST_JSON_ARRAY) {
		for (st_json *e = entries->child; e; e = e->next) {
			const char *path = st_json_get_str(e, "path");
			const char *op = st_json_get_str(e, "op");
			if (!path || !op)
				continue;
			int64_t size = 0;
			st_json_get_int(e, "size", &size);
			st_change *n = realloc(ch, (cap + 1) * sizeof *n);
			if (!n) {
				st_changes_free(ch, cap);
				st_arena_free(a);
				st_buf_free(&json);
				return -1;
			}
			ch = n;
			ch[cap].path.p = st_xstrndup(path, strlen(path));
			ch[cap].path.n = strlen(path);
			ch[cap].op.p = st_xstrndup(op, strlen(op));
			ch[cap].op.n = strlen(op);
			ch[cap].size = size;
			ch[cap].ignored = st_json_true(st_json_get(e, "ignored"));
			cap++;
		}
	}
	/* Fold the upload baseline out of the raw diff: the guest overlay's
	 * lower is empty, so every uploaded entry shows as an "add" next to
	 * real guest writes. A manifest path with identical content is the
	 * baseline, not a change; different content is a modify, not an add.
	 * (The broker's sandbox lower is the empty ws dir — the upload lands
	 * in the upper — while the host manifest is the semantic baseline.) */
	size_t w = 0;
	for (size_t i = 0; i < cap; i++) {
		st_change *e = &ch[i];
		char rel[600];
		if (e->path.n >= sizeof rel) {
			ch[w++] = *e;
			continue;
		}
		snprintf(rel, sizeof rel, "%.*s", (int)e->path.n, e->path.p);
		const st_manifest_entry *m = NULL;
		for (size_t k = 0; k < sb->n_manifest; k++)
			if (!strcmp(sb->manifest[k].path, rel)) { m = &sb->manifest[k]; break; }
		if (!m || strncmp(e->op.p, "add", e->op.n)) {
			ch[w++] = *e;
			continue;
		}
		if (m->kind != 'f' || (int64_t)e->size == m->size) {
			/* Non-file baseline kinds (dir/link) have no bytes to compare;
			 * same-size files need a digest check. */
			if (m->kind == 'f') {
				st_buf content = {0};
				uint32_t mode = 0; char *link = NULL; bool is_dir = false;
				int fr = fetch_entry(sb, rel, &content, &mode, &link, &is_dir);
				uint8_t dig[32];
				if (fr == 0 && !is_dir && !link && content.n == (size_t)m->size) {
					st_sha256_ctx *h = st_sha256_new();
					st_sha256_update(h, content.p, content.n);
					int hr = h ? st_sha256_final(h, dig) : -1;
					st_sha256_free(h);
					if (hr == 0 && !memcmp(dig, m->digest, 32)) {
						st_buf_free(&content);
						free(link);
						free(e->path.p); free(e->op.p);
						continue; /* identical to the upload: baseline */
					}
				}
				st_buf_free(&content);
				free(link);
			} else {
				/* dir/link baseline entry: unchanged, drop from the diff */
				free(e->path.p); free(e->op.p);
				continue;
			}
		}
		/* manifest path with diverged content: relabel add → modify */
		free(e->op.p);
		e->op.p = st_xstrndup("modify", 6);
		e->op.n = 6;
		ch[w++] = *e;
	}
	cap = w;
	*out = ch;
	*n_out = cap;
	st_arena_free(a);
	st_buf_free(&json);
	return 0;
}
/* st_changes_free is defined by ignore.c for the shared st_change type. */
/* Fetch one workspace entry over a session exec — Go Conn.Fetch parity:
 * `sh -c` types the path (L link / D dir / F file) then streams content.
 * Returns (out bytes, mode, link target, isDir); -1 on failure. */
static int fetch_entry(st_sandbox *sb, const char *rel, st_buf *out,
	uint32_t *mode, char **link, bool *is_dir)
{
	*mode = 0; *link = NULL; *is_dir = false;
	char ws[1200];
	ws_path(sb, ws, sizeof ws);
	size_t wl = strlen(ws);
	if (wl + 1 + strlen(rel) >= sizeof ws)
		return -1;
	ws[wl] = '/';
	strcpy(ws + wl + 1, rel);
	st_vmclient *c = sandbox_conn(sb);
	if (!c)
		return -1;
	st_vmrequest req = mkreq(sb, ST_VMREQUEST_EXEC);
	st_buf cmd = {0};
	st_buf_puts(&cmd, "p=");
	shq_into(&cmd, ws);
	st_buf_puts(&cmd,
		"; if [ -L \"$p\" ]; then printf 'L %s\\n' \"$(readlink -- \"$p\")\";"
		"elif [ -d \"$p\" ]; then printf 'D %s\\n' \"$(stat -c %a -- \"$p\")\";"
		"else printf 'F %s\\n' \"$(stat -c %a -- \"$p\")\"; cat -- \"$p\"; fi");
	sh_exec(&req, cmd.p);
	int rc = st_vmclient_exec_capture(c, &req, exec_lanes, 3, out);
	st_buf_free(&cmd);
	st_vmclient_put(c);
	if (rc != 0 || out->n == 0)
		return -1;
	char *nl = memchr(out->p, '\n', out->n);
	if (!nl)
		return -1;
	size_t headn = nl - out->p;
	char head[8];
	if (headn >= sizeof head)
		return -1;
	memcpy(head, out->p, headn);
	head[headn] = 0;
	if (headn >= 2 && (head[0] == 'L' || head[0] == 'D' || head[0] == 'F') && head[1] == ' ') {
		if (head[0] == 'L') {
			*is_dir = false;
			*link = strndup((char *)out->p + 2, headn - 2);
			return *link ? 0 : -1;
		}
		*mode = (uint32_t)strtoul(head + 2, NULL, 8);
		*is_dir = head[0] == 'D';
		if (*is_dir) {
			out->n = 0;
			return 0;
		}
		/* Shift past the 'F %a\n' header; content follows. */
		size_t off = headn + 1;
		memmove(out->p, out->p + off, out->n - off);
		out->n -= off;
		return 0;
	}
	return -1;
}

/* Canonical-path check matching Go vmupload.canonical: a guest-supplied rel
 * must be a non-empty, bounded, relative path with no empty/dot/dot-dot
 * segments — never an absolute or dereferenced host name. */
static int canonical_rel(const char *rel)
{
	if (!rel || !*rel || strlen(rel) > 1024 ||
	    rel[0] == '/' || rel[0] == '\\')
		return -1;
	int depth = 0;
	for (const char *seg = rel; ; ) {
		const char *end = seg;
		while (*end && *end != '/')
			end++;
		size_t len = end - seg;
		if (len == 0 || (len == 1 && seg[0] == '.') ||
		    (len == 2 && seg[0] == '.' && seg[1] == '.'))
			return -1;
		depth++;
		if (depth > 32)
			return -1;
		if (!*end)
			return 0;
		seg = end + 1;
	}
}

/* Baseline conflict: the host path's current digest must equal the
 * upload-time manifest entry before a fetched change may overwrite it —
 * a host-side edit since upload conflicts and refuses the publish.
 * (Go vmupload.hostBaseline.Conflict) */
static bool manifest_conflict(const st_sandbox *sb, const char *rel)
{
	if (!sb->manifest)
		return false; /* no baseline captured: trusted destination only */
	for (size_t i = 0; i < sb->n_manifest; i++) {
		const st_manifest_entry *e = &sb->manifest[i];
		if (strcmp(e->path, rel) == 0) {
			if (e->kind != 'f')
				return false;
			char full[1200];
			snprintf(full, sizeof full, "%s/%s", sb->lower, rel);
			int fd = open(full, O_RDONLY);
			if (fd < 0)
				return false;
			uint8_t dig[32];
			st_sha256_ctx *h = st_sha256_new();
			char buf[8192];
			ssize_t n;
			while ((n = read(fd, buf, sizeof buf)) > 0)
				st_sha256_update(h, buf, n);
			close(fd);
			int fr = h ? st_sha256_final(h, dig) : -1;
			st_sha256_free(h);
			return n < 0 || fr < 0 || memcmp(dig, e->digest, 32) != 0;
		}
	}
	return false; /* path not in baseline: add — no conflict */
}

long st_sandbox_apply(st_sandbox *sb, const char *const *paths, size_t n_paths, const char *dest)
{
	if (sb->closed)
		return -1;
	if (!dest || !*dest)
		dest = sb->lower;
	st_change *changes = NULL;
	size_t n_changes = 0;
	if (st_sandbox_diff(sb, &changes, &n_changes) < 0)
		return -1;
	long applied = 0;
	for (size_t i = 0; i < n_changes; i++) {
		const st_change *ch = &changes[i];
		if (ch->ignored)
			continue;
		char rel[600];
		snprintf(rel, sizeof rel, "%.*s", (int)ch->path.n, ch->path.p);
		if (canonical_rel(rel) < 0)
			continue;
		/* Selection filter: paths[] limits which changes publish. */
		if (n_paths) {
			bool sel = false;
			for (size_t k = 0; k < n_paths; k++) {
				if (!paths[k] || !*paths[k])
					continue;
				if (!strcmp(paths[k], ".") || !strcmp(paths[k], rel) ||
				    (strncmp(rel, paths[k], strlen(paths[k])) == 0 &&
				     rel[strlen(paths[k])] == '/'))
					sel = true;
			}
			if (!sel)
				continue;
		}
		char dpath[1200];
		snprintf(dpath, sizeof dpath, "%s/%s", dest, rel);
		/* Canonical-path guard: stay inside dest. */
		char rd[1200], rr[1200];
		if (!realpath(dest, rd))
			continue;
		if (realpath(dpath, rr) && strncmp(rr, rd, strlen(rd)) != 0)
			continue;
		if (!strncmp(ch->op.p, "delete", ch->op.n) ||
		    !strncmp(ch->op.p, "opaque", ch->op.n)) {
			remove(dpath);
			applied++;
			continue;
		}
		/* add/modify: fetch content/mode/target and publish atomically. */
		st_buf content = {0};
		uint32_t mode = 0;
		char *link = NULL;
		bool is_dir = false;
		if (fetch_entry(sb, rel, &content, &mode, &link, &is_dir) < 0) {
			st_buf_free(&content);
			continue;
		}
		/* Baseline conflict: an existing host file's digest must match
		 * the upload-time manifest before overwrite (Go applyWrite). */
		if (manifest_conflict(sb, rel)) {
			st_buf_free(&content);
			free(link);
			continue;
		}
		/* Ensure parent dirs exist. */
		char *slash = strrchr(dpath, '/');
		if (slash && slash != dpath) {
			*slash = 0;
			for (char *q = dpath + 1; *q; q++) {
				if (*q == '/') {
					*q = 0;
					mkdir(dpath, 0755);
					*q = '/';
				}
			}
			mkdir(dpath, 0755);
			*slash = '/';
		}
		if (is_dir) {
			mkdir(dpath, mode ? mode : 0755);
			applied++;
		} else if (link) {
			char staged[1200];
			snprintf(staged, sizeof staged, "%s/.st-stage-%d-%ld", dest, (int)getpid(), applied);
			unlink(staged);
			if (symlink(link, staged) == 0 && rename(staged, dpath) == 0)
				applied++;
			else
				unlink(staged);
		} else {
			char staged[1200];
			snprintf(staged, sizeof staged, "%s/.st-stage-%d-%ld", dest, (int)getpid(), applied);
			int fd = open(staged, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
			bool ok = false;
			if (fd >= 0) {
				ssize_t w = write(fd, content.p, content.n);
				ok = w == (ssize_t)content.n && fsync(fd) == 0;
				close(fd);
				if (ok) {
					if (mode)
						chmod(staged, mode);
					ok = rename(staged, dpath) == 0;
				}
				if (!ok)
					unlink(staged);
			}
			if (ok)
				applied++;
		}
		st_buf_free(&content);
		free(link);
	}
	st_changes_free(changes, n_changes);
	return applied;
}

/* Guest→guest variant of Apply: publish the sandbox's changes into another
 * guest sandbox (the throwaway's workspace) — used for the post-change
 * check tree when both trees live in the VM, where a host path means
 * nothing. */
long st_sandbox_apply_to(st_sandbox *sb, st_sandbox *dest_sb)
{
	if (sb->closed || !dest_sb || dest_sb->closed)
		return -1;
	st_change *changes = NULL;
	size_t n_changes = 0;
	/* tree_apply's destination is a sibling judge sandbox seeded from the
	 * same project — the folded diff is what its upload baseline lacks. */
	if (st_sandbox_diff(sb, &changes, &n_changes) < 0)
		return -1;
	long applied = 0;
	for (size_t i = 0; i < n_changes; i++) {
		const st_change *ch = &changes[i];
		if (ch->ignored)
			continue;
		char rel[600];
		snprintf(rel, sizeof rel, "%.*s", (int)ch->path.n, ch->path.p);
		if (canonical_rel(rel) < 0)
			continue;
		if (!strncmp(ch->op.p, "delete", ch->op.n) ||
		    !strncmp(ch->op.p, "opaque", ch->op.n)) {
			st_sandbox_guest_rm(dest_sb, rel);
			applied++;
			continue;
		}
		st_buf content = {0};
		uint32_t mode = 0;
		char *link = NULL;
		bool is_dir = false;
		if (fetch_entry(sb, rel, &content, &mode, &link, &is_dir) < 0) {
			st_buf_free(&content);
			continue;
		}
		int rc = 0;
		if (is_dir)
			rc = st_sandbox_guest_mkdir(dest_sb, rel, mode ? mode : 0755);
		else if (link)
			rc = st_sandbox_guest_ln(dest_sb, link, rel);
		else
			rc = st_sandbox_guest_write(dest_sb, rel, (const uint8_t *)content.p, content.n,
						    mode ? mode : 0644);
		if (rc == 0)
			applied++;
		st_buf_free(&content);
		free(link);
	}
	st_changes_free(changes, n_changes);
	return applied;
}
void st_sandbox_free(st_sandbox *sb)
{
	if (!sb)
		return;
	st_vmclient *c = sandbox_conn(sb);
	if (c) {
		st_vmrequest req = mkreq(sb, ST_VMREQUEST_DESTROY);
		st_vmreply reply;
		admit_control(c, &req, &reply);
		st_vmclient_put(c);
	}
	for (size_t i = 0; i < sb->n_manifest; i++) {
		free(sb->manifest[i].path);
		free(sb->manifest[i].target);
	}
	free(sb->manifest);
	free_identity(&sb->id);
	free(sb);
}

void st_rt_strv_free(char **v)
{
	if (!v)
		return;
	for (char **p = v; *p; p++)
		free(*p);
	free(v);
}

/* ---- weak command entries: guest-backed env/sandbox commands wire in
 * alongside the sandbox API; report the boundary until then. ---- */
static int cmd_unavailable(const char *name)
{
	fprintf(stderr, "sting: %s guest-backend command is not yet wired\n", name);
	return 2;
}

/* ---- guest-backed file tools (agent.c's fd ops route here on Darwin) ---- */

bool st_sandbox_is_guest(const st_sandbox *sb) { return sb != NULL; }

/* Run a /bin/sh -c command in the workspace with the guest PATH, capturing
 * stdout; returns the exit status or -1 on transport failure. */
int st_sandbox_guest_exec(st_sandbox *sb, char *const argv[], const uint8_t *stdin_data,
			  size_t stdin_n, st_buf *out)
{
	st_vmclient *c = sandbox_conn(sb);
	if (!c)
		return -1;
	st_vmrequest req = mkreq(sb, ST_VMREQUEST_EXEC);
	char **envp = sb->is_env ? st_sandbox_environ(sb, getenv("TERM")) : NULL;
	spawn_exec(&req, sb, argv, envp, "");
	st_vmexec *ex = st_vmclient_exec(c, &req, exec_lanes, 3);
	if (envp) {
		for (size_t i = 0; envp[i]; i++)
			free(envp[i]);
		free(envp);
	}
	if (!ex) { st_vmclient_put(c); return -1; }
	st_vmexec_sendq_grant(ex, 2, ST_VMWINDOW_MAX); st_vmexec_sendq_grant(ex, 3, ST_VMWINDOW_MAX);
	if (stdin_data && stdin_n && send_credit(ex, -1, stdin_data, stdin_n) < 0) {
		st_vmexec_close(ex);
		st_vmclient_put(c);
		st_seterr("sandbox: could not feed the exec's stdin");
		return -1;
	}
	st_vmexec_sendq_end(ex, 1);
	bool drained[4] = {0};
	while (!st_vmexec_settled(ex)) {
		st_vmdata2_event ev;
		int prc = st_vmexec_poll(ex, &ev);
		if (prc < 0)
			break;
		if (prc == 1)
			continue;
		if (ev.kind == ST_VMWIRE_REPLY)
			break; /* ReplyFailed stashed; st_vmexec_reply drains it */
		if (ev.kind == ST_VMWIRE_DATA && ev.size && (ev.channel == 2 || ev.channel == 3)) {
			if (out)
				st_buf_put(out, ev.data, ev.size);
			uint32_t room;
			if (st_vmexec_recv_room(ex, ev.channel, &room) && room)
				st_vmexec_sendq_grant(ex, ev.channel, room);
		}
		if (ev.kind == ST_VMWIRE_END && ev.channel < 4 && !drained[ev.channel]) {
			drained[ev.channel] = true;
			st_vmexec_sendq_drained(ex, ev.channel);
		}
	}
	st_vmexec_sendq_flush(ex);
	st_vmreply reply;
	st_vmexec_reply(ex, &reply);
	st_vmexec_close(ex);
	st_vmclient_put(c);
	return reply_status(&reply);
}

/* One /bin/sh -c command in the workspace; out captures stdout, returns the
 * exit status. cmd is built by the caller with shq_into quoting. */
static int guest_sh(st_sandbox *sb, const char *cmd, const uint8_t *in, size_t in_n, st_buf *out)
{
	/* The exec namespace's umask can be hostile (e.g. 0777), which makes
	 * mkdir -p produce non-traversable dirs: wrap every helper command in
	 * umask 022 so created dirs/files have sane default permissions. */
	st_buf w = {0};
	st_buf_puts(&w, "umask 022; ");
	st_buf_puts(&w, cmd);
	int rc = st_sandbox_guest_exec(sb, (char *const []){"/bin/sh", "-c", (char *)w.p, NULL}, in, in_n, out);
	st_buf_free(&w);
	return rc;
}

static int guest_read(st_sandbox *sb, const char *rel, st_buf *out, size_t cap)
{
	st_buf cmd = {0};
	st_buf_put(&cmd, "cd '", 4);
	char ws[600]; ws_path(sb, ws, sizeof ws);
	st_buf_put(&cmd, ws, strlen(ws));
	st_buf_put(&cmd, "' && head -c ", 13);
	char num[16]; snprintf(num, sizeof num, "%zu", cap);
	st_buf_put(&cmd, num, strlen(num));
	st_buf_put(&cmd, " 2>&1 ", 6);
	shq_into(&cmd, rel);
	int rc = guest_sh(sb, cmd.p, NULL, 0, out);
	free(cmd.p);
	return rc;
}
int st_sandbox_guest_read(st_sandbox *sb, const char *rel, st_buf *out, size_t cap) { return guest_read(sb, rel, out, cap); }

static int guest_write(st_sandbox *sb, const char *rel, const uint8_t *data, size_t n, unsigned mode)
{
	st_buf cmd = {0};
	char ws[600]; ws_path(sb, ws, sizeof ws);
	st_buf_put(&cmd, "cd '", 4); st_buf_put(&cmd, ws, strlen(ws));
	st_buf_put(&cmd, "' && d=$(dirname ", 17);
	shq_into(&cmd, rel);
	st_buf_put(&cmd, "); mkdir -p \"$d\" && cat > ", 26);
	shq_into(&cmd, rel);
	char m[16]; snprintf(m, sizeof m, " && chmod %o ", mode);
	st_buf_put(&cmd, m, strlen(m));
	shq_into(&cmd, rel);
	int rc = guest_sh(sb, cmd.p, data, n, NULL);
	free(cmd.p);
	return rc;
}
int st_sandbox_guest_write(st_sandbox *sb, const char *rel, const uint8_t *d, size_t n, unsigned m) { return guest_write(sb, rel, d, n, m); }

static int guest_simple(st_sandbox *sb, const char *fmt, const char *rel, unsigned mode)
{
	st_buf cmd = {0};
	char ws[600]; ws_path(sb, ws, sizeof ws);
	st_buf_put(&cmd, "cd '", 4); st_buf_put(&cmd, ws, strlen(ws));
	st_buf_put(&cmd, "' && ", 5);
	st_buf_put(&cmd, fmt, strlen(fmt));
	st_buf_putc(&cmd, ' ');
	shq_into(&cmd, rel);
	if (mode != ~0u) { char m[16]; snprintf(m, sizeof m, " %o", mode); st_buf_put(&cmd, m, strlen(m)); st_buf_putc(&cmd, ' '); shq_into(&cmd, rel); }
	return guest_sh(sb, cmd.p, NULL, 0, NULL);
}
int st_sandbox_guest_stat(st_sandbox *sb, const char *rel, st_buf *out)
{
	st_buf cmd = {0};
	char ws[600]; ws_path(sb, ws, sizeof ws);
	st_buf_put(&cmd, "cd '", 4); st_buf_put(&cmd, ws, strlen(ws));
	st_buf_put(&cmd, "' && stat -c '%F|%s|%a|%Y' ", 27);
	shq_into(&cmd, rel);
	int rc = guest_sh(sb, cmd.p, NULL, 0, out);
	free(cmd.p);
	return rc;
}
int st_sandbox_guest_mkdir(st_sandbox *sb, const char *rel, unsigned mode) { return guest_simple(sb, "mkdir -p", rel, mode); }
int st_sandbox_guest_rm(st_sandbox *sb, const char *rel) { return guest_simple(sb, "rm -rf", rel, ~0u); }
int st_sandbox_guest_chmod(st_sandbox *sb, const char *rel, unsigned mode) { return guest_simple(sb, "chmod", rel, mode); }
int st_sandbox_guest_readlink(st_sandbox *sb, const char *rel, st_buf *out)
{
	st_buf cmd = {0};
	char ws[600]; ws_path(sb, ws, sizeof ws);
	st_buf_put(&cmd, "cd '", 4); st_buf_put(&cmd, ws, strlen(ws));
	st_buf_put(&cmd, "' && readlink ", 13);
	shq_into(&cmd, rel);
	int rc = guest_sh(sb, cmd.p, NULL, 0, out);
	free(cmd.p);
	return rc;
}
int st_sandbox_guest_ln(st_sandbox *sb, const char *target, const char *rel)
{
	st_buf cmd = {0};
	char ws[600]; ws_path(sb, ws, sizeof ws);
	st_buf_put(&cmd, "cd '", 4); st_buf_put(&cmd, ws, strlen(ws));
	st_buf_put(&cmd, "' && ln -snf ", 13);
	shq_into(&cmd, target);
	st_buf_putc(&cmd, ' ');
	shq_into(&cmd, rel);
	int rc = guest_sh(sb, cmd.p, NULL, 0, NULL);
	free(cmd.p);
	return rc;
}
int st_sandbox_guest_mv(st_sandbox *sb, const char *from, const char *to)
{
	st_buf cmd = {0};
	char ws[600]; ws_path(sb, ws, sizeof ws);
	st_buf_put(&cmd, "cd '", 4); st_buf_put(&cmd, ws, strlen(ws));
	st_buf_put(&cmd, "' && mv ", 8);
	shq_into(&cmd, from);
	st_buf_putc(&cmd, ' ');
	shq_into(&cmd, to);
	int rc = guest_sh(sb, cmd.p, NULL, 0, NULL);
	free(cmd.p);
	return rc;
}
static int env_err(const char *m)
{
	fprintf(stderr, "sting: env: %s\n", m);
	return 1;
}
static int env_dispatch(const st_config *conf, int argc, char **argv);
int cmd_env(int argc, char **argv)
{
	if (argc < 2)
		return env_err("usage: sting env run [ENV] -- CMD... | shell [ENV] | commit AGENT [NAME]");
	st_config *conf;
	if (st_config_load(st_config_options(), &conf) < 0) {
		fprintf(stderr, "sting: %s\n", st_errmsg());
		return 2;
	}
	st_config_print_diags(conf, stderr, false);
	st_config_set_current(conf);
	int status = env_dispatch(conf, argc - 1, argv + 1);
	st_config_set_current(NULL);
	st_config_free(conf);
	return status;
}
/* List/manage result documents ride /var/sting/pub/env-<target>.json — the
 * same sidecar channel as the diff entries — read back over a second
 * session's cat exec on a throwaway provisioning sandbox: the ops are
 * broker-side, but the sidecar read needs a live target. */

/* Read the reason a failed LOAD/COMMIT parked in sb's env sidecar, like
 * Go Conn.EnvError — the failed target never lived, so a throwaway
 * sandbox runs the cat. Overwrites errmsg only when the broker recorded
 * a real error; a stale or absent sidecar keeps the admit error. */
static void env_op_error(st_sandbox *sb)
{
	st_sandbox *th = env_sandbox(st_config_current(), NULL);
	if (!th)
		return;
	char sidecar[700];
	snprintf(sidecar, sizeof sidecar, "/var/sting/pub/env-%s.json", sb->target_hex);
	st_vmclient *c = sandbox_conn(th);
	if (c) {
		st_vmrequest req = mkreq(th, ST_VMREQUEST_EXEC);
		char *catargs[] = {"/bin/cat", sidecar, NULL};
		spawn_exec(&req, th, catargs, NULL, "");
		st_buf json = {0};
		if (st_vmclient_exec_capture(c, &req, exec_lanes, 3, &json) == 0 && json.n) {
			st_arena *a = st_arena_new(4096);
			st_json *root = a ? st_json_parse(a, json.p, json.n) : NULL;
			const char *e = root ? st_json_get_str(root, "error") : NULL;
			if (e && *e)
				st_seterr("%s", e);
			st_arena_free(a);
		}
		st_buf_free(&json);
		st_vmclient_put(c);
	}
	st_sandbox_free(th);
}
static st_json *env_doc(const st_config *conf, uint8_t op, uint8_t action,
			const char *name, const char *name2,
			st_arena **ap, st_sandbox **sbp)
{
	*ap = NULL;
	*sbp = NULL;
	st_sandbox *sb = env_sandbox(conf, NULL);
	if (!sb)
		return NULL;
	st_vmclient *c = sandbox_conn(sb);
	if (!c)
		goto fail;
	st_vmrequest req = mkreq(sb, op);
	if (op == ST_VMREQUEST_MANAGE) {
		req.body.manage.action = action;
		req.body.manage.name = (st_vmrequest_bytes){
			(const uint8_t *)name, name ? strlen(name) : 0};
		req.body.manage.name2 = (st_vmrequest_bytes){
			(const uint8_t *)name2, name2 ? strlen(name2) : 0};
	}
	st_vmreply reply;
	int arc = admit_control(c, &req, &reply);
	st_vmclient_put(c);
	char admit_err[256] = {0};
	if (arc < 0)
		snprintf(admit_err, sizeof admit_err, "%s", st_errmsg());
	/* A failed MANAGE leaves its reason in the sidecar (the reply carries
	 * no message): still fetch it so callers can print doc.error. */
	if (arc < 0 && op != ST_VMREQUEST_MANAGE)
		goto fail;
	char sidecar[700];
	snprintf(sidecar, sizeof sidecar, "/var/sting/pub/env-%s.json", sb->target_hex);
	c = sandbox_conn(sb);
	if (!c)
		goto fail;
	st_vmrequest req2 = mkreq(sb, ST_VMREQUEST_EXEC);
	char *catargs[] = {"/bin/cat", sidecar, NULL};
	spawn_exec(&req2, sb, catargs, NULL, "");
	st_buf json = {0};
	int rc = st_vmclient_exec_capture(c, &req2, exec_lanes, 3, &json);
	st_vmclient_put(c);
	if (rc != 0 || !json.n) {
		st_buf_free(&json);
		goto fail;
	}
	st_arena *a = st_arena_new(4096);
	st_json *root = a ? st_json_parse(a, json.p, json.n) : NULL;
	st_buf_free(&json);
	if (root) {
		const char *e = st_json_get_str(root, "error");
		if (arc < 0 && !(e && *e)) {
			/* Transport-level admit failure or a stale sidecar: the
			 * doc is not this op's failure reason — report the admit. */
			st_seterr("%s", admit_err[0] ? admit_err : "env: request failed");
			st_arena_free(a);
			goto fail;
		}
		*ap = a;
		*sbp = sb;
		return root;
	}
	st_arena_free(a);
fail:
	st_sandbox_free(sb);
	return NULL;
}

/* A failed MANAGE op's doc.error is the reason the broker parked in the
 * sidecar; callers print it over the bare outcome code the reply carried. */
static int env_doc_err(const st_json *doc)
{
	const char *e = st_json_get_str(doc, "error");
	return e && *e ? env_err(e) : 0;
}

struct env_row { /* one envs[] member of a ListEnvs document */
	const char *name;
	int64_t bytes, files, mtime;
	st_json *problems;
};
static int env_row_cmp(const void *x, const void *y)
{
	return strcmp(((const struct env_row *)x)->name,
		      ((const struct env_row *)y)->name);
}
static size_t env_rows(const st_json *doc, struct env_row **out)
{
	*out = NULL;
	st_json *envs = st_json_get(doc, "envs");
	if (!envs || envs->type != ST_JSON_ARRAY)
		return 0;
	struct env_row *rows = st_xcalloc(envs->n ? envs->n : 1, sizeof *rows);
	size_t n = 0;
	for (st_json *e = envs->child; e; e = e->next) {
		const char *name = st_json_get_str(e, "name");
		if (!name)
			continue;
		rows[n].name = name;
		st_json_get_int(e, "bytes", &rows[n].bytes);
		st_json_get_int(e, "files", &rows[n].files);
		st_json_get_int(e, "mtime", &rows[n].mtime);
		rows[n].problems = st_json_get(e, "problems");
		n++;
	}
	qsort(rows, n, sizeof *rows, env_row_cmp);
	*out = rows;
	return n;
}
static void env_mtime(int64_t mtime, char *out, size_t cap)
{
	time_t t = (time_t)mtime;
	struct tm tm;
	localtime_r(&t, &tm);
	strftime(out, cap, "%Y-%m-%d %H:%M", &tm);
}

static int env_guest_ls(const st_config *conf)
{
	st_arena *a;
	st_sandbox *sb;
	st_json *doc = env_doc(conf, ST_VMREQUEST_LIST, 0, NULL, NULL, &a, &sb);
	if (!doc) {
		fprintf(stderr, "sting: env: %s\n", st_errmsg());
		return 1;
	}
	struct env_row *rows;
	size_t n = env_rows(doc, &rows);
	for (size_t i = 0; i < n; i++) {
		char when[32];
		env_mtime(rows[i].mtime, when, sizeof when);
		printf("%s\t%lld bytes\t%lld files\t%s\n", rows[i].name,
		       (long long)rows[i].bytes, (long long)rows[i].files, when);
	}
	free(rows);
	st_arena_free(a);
	st_sandbox_free(sb);
	return 0;
}

static int env_guest_show(const st_config *conf, int n, char **args)
{
	if (n != 1)
		return env_err("usage: sting env show NAME");
	st_arena *a;
	st_sandbox *sb;
	st_json *doc = env_doc(conf, ST_VMREQUEST_MANAGE, ST_VMMANAGE_STAT,
			       args[0], NULL, &a, &sb);
	if (!doc) {
		fprintf(stderr, "sting: env: %s\n", st_errmsg());
		return 1;
	}
	if (env_doc_err(doc)) {
		st_arena_free(a);
		st_sandbox_free(sb);
		return 1;
	}
	int64_t files = 0, bytes = 0, mtime = 0;
	st_json_get_int(doc, "files", &files);
	st_json_get_int(doc, "bytes", &bytes);
	st_json_get_int(doc, "mtime", &mtime);
	char when[32];
	env_mtime(mtime, when, sizeof when);
	printf("Name: %s\nSize: %lld bytes\nFiles: %lld\nModified: %s\n",
	       st_json_get_str(doc, "name"), (long long)bytes,
	       (long long)files, when);
	st_json *entries = st_json_get(doc, "entries");
	if (st_json_true(st_json_get(doc, "truncated")))
		printf("(manifest truncated at %zu entries)\n",
		       entries && entries->type == ST_JSON_ARRAY ? entries->n : 0);
	if (entries && entries->type == ST_JSON_ARRAY)
		for (st_json *e = entries->child; e; e = e->next) {
			const char *path = st_json_get_str(e, "path");
			const char *kind = st_json_get_str(e, "kind");
			if (!path)
				continue;
			if (kind && !strcmp(kind, "dir"))
				printf("%s/\n", path);
			else {
				int64_t size = 0;
				st_json_get_int(e, "size", &size);
				printf("%s\t%lld\n", path, (long long)size);
			}
		}
	st_arena_free(a);
	st_sandbox_free(sb);
	return 0;
}

struct env_chg { /* one changes[] member of a ManageEnv diff document */
	const char *op, *path;
	int64_t size;
};
static int env_chg_cmp(const void *x, const void *y)
{
	return strcmp(((const struct env_chg *)x)->path,
		      ((const struct env_chg *)y)->path);
}
static int env_guest_diff(const st_config *conf, int n, char **args)
{
	if (n != 2)
		return env_err("usage: sting env diff A B");
	st_arena *a;
	st_sandbox *sb;
	st_json *doc = env_doc(conf, ST_VMREQUEST_MANAGE, ST_VMMANAGE_DIFF,
			       args[0], args[1], &a, &sb);
	if (!doc) {
		fprintf(stderr, "sting: env: %s\n", st_errmsg());
		return 1;
	}
	if (env_doc_err(doc)) {
		st_arena_free(a);
		st_sandbox_free(sb);
		return 1;
	}
	st_json *changes = st_json_get(doc, "changes");
	size_t cap = changes && changes->type == ST_JSON_ARRAY ? changes->n : 0;
	struct env_chg *ch = st_xcalloc(cap ? cap : 1, sizeof *ch);
	size_t m = 0;
	if (cap)
		for (st_json *e = changes->child; e; e = e->next) {
			const char *op = st_json_get_str(e, "op");
			const char *path = st_json_get_str(e, "path");
			if (!op || !path)
				continue;
			ch[m].op = op;
			ch[m].path = path;
			st_json_get_int(e, "size", &ch[m].size);
			m++;
		}
	qsort(ch, m, sizeof *ch, env_chg_cmp);
	for (size_t i = 0; i < m; i++)
		if (ch[i].size > 0)
			printf("%s\t%s\t%lld\n", ch[i].op, ch[i].path,
			       (long long)ch[i].size);
		else
			printf("%s\t%s\n", ch[i].op, ch[i].path);
	free(ch);
	st_arena_free(a);
	st_sandbox_free(sb);
	return 0;
}

static int env_guest_gc(const st_config *conf)
{
	st_arena *a;
	st_sandbox *sb;
	st_json *doc = env_doc(conf, ST_VMREQUEST_MANAGE, ST_VMMANAGE_GC,
			       NULL, NULL, &a, &sb);
	if (!doc) {
		fprintf(stderr, "sting: env: %s\n", st_errmsg());
		return 1;
	}
	if (env_doc_err(doc)) {
		st_arena_free(a);
		st_sandbox_free(sb);
		return 1;
	}
	size_t n = 0;
	st_json *removed = st_json_get(doc, "removed");
	if (removed && removed->type == ST_JSON_ARRAY)
		for (st_json *e = removed->child; e; e = e->next) {
			const char *name = st_json_str(e);
			if (!name)
				continue;
			printf("removed %s\n", name);
			n++;
		}
	printf("%zu entries removed\n", n);
	st_arena_free(a);
	st_sandbox_free(sb);
	return 0;
}

static int env_guest_verify(const st_config *conf)
{
	st_arena *a;
	st_sandbox *sb;
	st_json *doc = env_doc(conf, ST_VMREQUEST_LIST, 0, NULL, NULL, &a, &sb);
	if (!doc) {
		fprintf(stderr, "sting: env: %s\n", st_errmsg());
		return 1;
	}
	struct env_row *rows;
	size_t n = env_rows(doc, &rows), problems = 0;
	for (size_t i = 0; i < n; i++) {
		st_json *pr = rows[i].problems;
		if (!pr || pr->type != ST_JSON_ARRAY || !pr->child) {
			printf("ok: %s\n", rows[i].name);
			continue;
		}
		problems++;
		printf("corrupt: %s (", rows[i].name);
		for (st_json *p = pr->child; p; p = p->next) {
			const char *s = st_json_str(p);
			printf("%s%s", p == pr->child ? "" : ", ", s ? s : "?");
		}
		printf(")\n");
	}
	printf("%zu envs checked, %zu with problems\n", n, problems);
	free(rows);
	st_arena_free(a);
	st_sandbox_free(sb);
	if (problems) {
		fprintf(stderr, "sting: env: env store integrity problems found\n");
		return 1;
	}
	return 0;
}

static int env_guest_rollback(const st_config *conf, int n, char **args)
{
	if (n != 1)
		return env_err("usage: sting env rollback NAME");
	st_arena *a;
	st_sandbox *sb;
	st_json *doc = env_doc(conf, ST_VMREQUEST_MANAGE, ST_VMMANAGE_ROLLBACK,
			       args[0], NULL, &a, &sb);
	if (!doc) {
		fprintf(stderr, "sting: env: env %s: %s\n", args[0], st_errmsg());
		return 1;
	}
	if (env_doc_err(doc)) {
		st_arena_free(a);
		st_sandbox_free(sb);
		return 1;
	}
	int64_t files = 0, bytes = 0;
	st_json_get_int(doc, "files", &files);
	st_json_get_int(doc, "bytes", &bytes);
	printf("rolled back %s to the previous generation (%lld bytes, %lld files)\n",
	       st_json_get_str(doc, "name"), (long long)bytes, (long long)files);
	st_arena_free(a);
	st_sandbox_free(sb);
	return 0;
}
/* ---- guest build sandbox (st_build_* over the guestbuild protocol) ----
 * alpine_install's package scripts are Linux binaries run against a Linux
 * rootfs, so the build executes inside the VZ guest exactly like Go's
 * build_darwin.go: a dedicated unconfined sandbox serves one long-lived
 * exec of /sbin/sting-vmbroker __sandbox-guestbuild, driven by framed ops
 * on the exec lanes — u32-LE length, an op byte, then uvarint numbers and
 * length-prefixed strings (Go's encdec.go). The helper mounts the root
 * overlay on its own tmpfs (userns overlays accept only owned
 * superblocks), so layers cross the lane as tars: SetLowers pushes
 * not-yet-seen farms plus the current host upper, Unmount pulls the guest
 * upper back, and the host upper tracks the overlay's upper across the
 * cycle exactly as on Linux. */
enum {
	GB_LOWERS = 'L', GB_RUN = 'R', GB_UNMOUNT = 'U', GB_QUIT = 'Q',
	GB_READY = 'Y', GB_OK = 'K', GB_ERR = 'E', GB_LOG = 'O',
	GB_RESULT = 'X', GB_PULL = 'P',
};

struct st_build {
	st_sandbox *sb;
	st_vmclient *conn;
	st_vmexec *ex;
	char *upper;
	char **seen;
	size_t n_seen, cap_seen;
	st_buf reasm, diag;
	bool mounted;
};

/* uvarint + length-prefixed-string codec (Go enc{num,str,strs}). */
static void gb_num(st_buf *b, uint64_t v)
{
	uint8_t tmp[10];
	size_t n = 0;
	do {
		tmp[n++] = (uint8_t)v | 0x80;
		v >>= 7;
	} while (v);
	tmp[n - 1] &= 0x7f;
	st_buf_put(b, tmp, n);
}
static void gb_str(st_buf *b, const void *p, size_t n)
{
	gb_num(b, n);
	st_buf_put(b, p, n);
}
static void gb_strs(st_buf *b, const char *const *ss, size_t n)
{
	gb_num(b, n);
	for (size_t i = 0; i < n; i++)
		gb_str(b, ss[i], strlen(ss[i]));
}
static const uint8_t *gb_getnum(const uint8_t *p, const uint8_t *e, uint64_t *v)
{
	uint64_t x = 0;
	unsigned s = 0;
	while (p < e) {
		uint8_t c = *p++;
		x |= (uint64_t)(c & 0x7f) << s;
		if (!(c & 0x80)) {
			*v = x;
			return p;
		}
		if ((s += 7) > 63)
			return NULL;
	}
	return NULL;
}
static const uint8_t *gb_getstr(const uint8_t *p, const uint8_t *e,
				const uint8_t **s, size_t *n)
{
	uint64_t v;
	p = gb_getnum(p, e, &v);
	if (!p || v > (uint64_t)(e - p))
		return NULL;
	*s = p;
	*n = (size_t)v;
	return p + v;
}

/* One framed payload on the request lane: u32-LE length + bytes. */
static int gb_send(st_build *b, const st_buf *payload)
{
	uint32_t n = (uint32_t)payload->n;
	uint8_t le[4] = {(uint8_t)n, (uint8_t)(n >> 8), (uint8_t)(n >> 16),
			 (uint8_t)(n >> 24)};
	st_buf f = {0};
	st_buf_put(&f, le, 4);
	st_buf_put(&f, payload->p, payload->n);
	int rc = send_credit(b->ex, -1, (const uint8_t *)f.p, f.n);
	st_buf_free(&f);
	return rc;
}

/* The next reply frame's op and payload in out, polling the output lanes
 * until one reassembles; channel 3 accumulates the helper's diagnostics.
 * A settled exec means the helper exited: its reply ends the build. */
static int gb_next(st_build *b, int64_t deadline, uint8_t *op, st_buf *out)
{
	for (;;) {
		if (b->reasm.n >= 4) {
			const uint8_t *p = (const uint8_t *)b->reasm.p;
			uint32_t len = (uint32_t)p[0] | (uint32_t)p[1] << 8 |
				(uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
			if (!len || len > (1u << 30)) {
				st_seterr("sandbox: guest build: bad frame");
				return -1;
			}
			if (b->reasm.n - 4 >= len) {
				*op = p[4];
				st_buf_put(out, p + 5, len - 1);
				memmove(b->reasm.p, p + 4 + len, b->reasm.n - 4 - len);
				b->reasm.n -= 4 + len;
				return 0;
			}
		}
		if (st_vmexec_settled(b->ex)) {
			st_vmreply reply;
			if (st_vmexec_reply(b->ex, &reply) == 0)
				st_seterr("sandbox: guest build: helper exited %d/%d: %s",
					reply.outcome, reply.exit_code, b->diag.p ? b->diag.p : "");
			else
				st_seterr("sandbox: guest build: helper exited");
			return -1;
		}
		st_vmdata2_event ev;
		if (st_vmexec_recv_deadline(b->ex, &ev, deadline) < 0) {
			st_seterr("sandbox: guest build: reply timed out");
			return -1;
		}
		if (ev.kind == ST_VMWIRE_REPLY) {
			st_vmreply reply;
			if (st_vmexec_reply(b->ex, &reply) == 0)
				st_seterr("sandbox: guest build: helper refused: %d", reply.outcome);
			else
				st_seterr("sandbox: guest build: helper refused");
			return -1;
		}
		if (ev.kind == ST_VMWIRE_DATA && ev.size && ev.channel < 4) {
			if (ev.channel == 2)
				st_buf_put(&b->reasm, ev.data, ev.size);
			else if (ev.channel == 3)
				st_buf_put(&b->diag, ev.data, ev.size);
			uint32_t room;
			if (st_vmexec_recv_room(b->ex, ev.channel, &room) && room)
				st_vmexec_sendq_grant(b->ex, ev.channel, room);
		}
		if (ev.kind == ST_VMWIRE_END && ev.channel < 4)
			st_vmexec_sendq_drained(b->ex, ev.channel);
	}
}

/* Send one op and wait for its reply; gbErr surfaces its message. */
static int gb_request(st_build *b, const st_buf *payload, uint8_t want,
		      int64_t deadline, st_buf *out)
{
	if (gb_send(b, payload) < 0)
		return -1;
	uint8_t op;
	for (;;) {
		if (gb_next(b, deadline, &op, out) < 0)
			return -1;
		if (op == GB_ERR) {
			st_seterr("sandbox: guest build: %.*s", (int)out->n,
				out->p ? out->p : "");
			return -1;
		}
		if (op == want)
			return 0;
		out->n = 0;
	}
}

/* Walk root and emit its ustar into out — the gb variant decodes the
 * placeholder xattrs back into device entries and opaque pax records. */
static int gb_tar_dir(const char *root, st_buf *out)
{
	struct upload_walk w = {0};
	r_walk(root, "", 0, &w);
	struct tar_src t = { .root = root, .manifest = w.m,
		.n_manifest = w.mlen, .gb = true, .fd = -1 };
	uint8_t buf[8192];
	ssize_t k;
	while ((k = tar_fill(&t, buf, sizeof buf)) > 0)
		st_buf_put(out, buf, (size_t)k);
	tar_close(&t);
	for (size_t i = 0; i < w.mlen; i++) {
		free(w.m[i].path);
		free(w.m[i].target);
	}
	free(w.m);
	if (k < 0) {
		st_seterr("sandbox: guest build: tar of %s failed", root);
		return -1;
	}
	return 0;
}

/* octal field of a ustar header. */
static uint64_t tar_octal(const uint8_t *h, size_t n)
{
	uint64_t v = 0;
	for (size_t i = 0; i < n && h[i]; i++) {
		if (h[i] == ' ')
			continue;
		if (h[i] < '0' || h[i] > '7')
			break;
		v = v * 8 + (uint64_t)(h[i] - '0');
	}
	return v;
}

/* Pull-time xattr collector: SCHILY.xattr.<name>=<value> records a 'x'
 * header carried for the following entry. */
struct gb_xattr {
	char *name;
	char *val;
};

/* mkdir -p including path's last component. */
static int gb_mkdir_p(const char *path, uint32_t mode)
{
	char tmp[1200];
	snprintf(tmp, sizeof tmp, "%s", path);
	for (char *p = tmp + 1; *p; p++) {
		if (*p != '/')
			continue;
		*p = 0;
		if (mkdir(tmp, 0755) < 0 && errno != EEXIST)
			return -1;
		*p = '/';
	}
	if (mkdir(tmp, mode) < 0 && errno != EEXIST)
		return -1;
	return 0;
}

/* mkdir -p of path's parent directories. */
static int gb_mkdir_parents(const char *path)
{
	char tmp[1200];
	snprintf(tmp, sizeof tmp, "%s", path);
	char *sl = strrchr(tmp, '/');
	if (!sl)
		return 0;
	*sl = 0;
	return gb_mkdir_p(tmp, 0755);
}

/* rm -rf one path; ENOENT is success. */
static int gb_rm_tree(const char *path)
{
	struct stat st;
	if (lstat(path, &st) < 0)
		return errno == ENOENT ? 0 : -1;
	if (!S_ISDIR(st.st_mode))
		return unlink(path);
	DIR *d = opendir(path);
	if (!d)
		return -1;
	struct dirent *de;
	int rc = 0;
	while ((de = readdir(d))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		char p[1200];
		snprintf(p, sizeof p, "%s/%s", path, de->d_name);
		if (gb_rm_tree(p) < 0)
			rc = -1;
	}
	closedir(d);
	if (rc || rmdir(path) < 0)
		return -1;
	return 0;
}

/* Replace dir's contents with the entries of the pulled tar (Go's
 * gbHostUntar): device nodes cannot be recreated on the host, so they
 * land as zero-size placeholder files carrying the marker xattrs the next
 * push encodes back. */
static int gb_untar(const uint8_t *data, size_t n, const char *dir)
{
	DIR *dd = opendir(dir);
	if (!dd)
		return -1;
	struct dirent *de;
	while ((de = readdir(dd))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		char p[1200];
		snprintf(p, sizeof p, "%s/%s", dir, de->d_name);
		if (gb_rm_tree(p) < 0) {
			closedir(dd);
			return -1;
		}
	}
	closedir(dd);
	char *pax_path = NULL, *pax_link = NULL;
	struct gb_xattr *xattrs = NULL;
	size_t n_xattr = 0, cap_xattr = 0;
	struct gb_dirmode {
		char *path;
		uint32_t mode;
	} *dirs = NULL;
	size_t n_dirs = 0, cap_dirs = 0;
	int rc = -1;
	size_t off = 0;
	while (off + 512 <= n) {
		const uint8_t *h = data + off;
		if (!h[0])
			break; /* zero block: trailer */
		if (memcmp(h + 257, "ustar", 5))
			break;
		uint64_t size = tar_octal(h + 124, 12);
		uint32_t mode = (uint32_t)tar_octal(h + 100, 8) & 07777;
		char type = (char)h[156];
		const uint8_t *body = h + 512;
		off += 512 + ((size + 511) / 512) * 512;
		if (off > n)
			break;
		if (type == 'x') {
			/* "<len> key=value\n" records; keep path/linkpath and
			 * SCHILY.xattr.* for the next entry. */
			const uint8_t *q = body, *qe = body + size;
			while (q < qe) {
				uint64_t rl = 0;
				size_t i = 0;
				while (q + i < qe && q[i] >= '0' && q[i] <= '9')
					rl = rl * 10 + (q[i++] - '0');
				if (q + i >= qe || q[i] != ' ' || !rl || q + rl > qe)
					break;
				const uint8_t *kvp = q + i + 1;
				size_t kvn = (size_t)rl - i - 2;
				const uint8_t *eq = memchr(kvp, '=', kvn);
				q += rl;
				if (!eq || !kvn)
					continue;
				size_t kn = (size_t)(eq - kvp);
				const uint8_t *vv = eq + 1;
				size_t vn = kvn - kn - 1;
				if (kn == 4 && !memcmp(kvp, "path", 4)) {
					free(pax_path);
					pax_path = strndup((const char *)vv, vn);
				} else if (kn == 8 && !memcmp(kvp, "linkpath", 8)) {
					free(pax_link);
					pax_link = strndup((const char *)vv, vn);
				} else if (kn > 13 && !memcmp(kvp, "SCHILY.xattr.", 13)) {
					if (n_xattr == cap_xattr) {
						cap_xattr = cap_xattr ? cap_xattr * 2 : 4;
						xattrs = realloc(xattrs, cap_xattr * sizeof *xattrs);
					}
					xattrs[n_xattr].name = strndup((const char *)kvp + 13, kn - 13);
					xattrs[n_xattr].val = strndup((const char *)vv, vn);
					n_xattr++;
				}
			}
			continue;
		}
		char raw[1100];
		if (h[345])
			snprintf(raw, sizeof raw, "%.155s/%.100s", (const char *)h + 345,
				 (const char *)h);
		else
			snprintf(raw, sizeof raw, "%.100s", (const char *)h);
		const char *rel = pax_path ? pax_path : raw;
		free(pax_path);
		pax_path = NULL;
		const char *lnk = pax_link;
		pax_link = NULL;
		/* The guest is trusted, but a path escape is a bug, not data. */
		if (!rel[0] || rel[0] == '/' || strstr(rel, "..")) {
			st_seterr("sandbox: guest build: tar entry %s escapes", rel);
			goto out;
		}
		char target[1200];
		snprintf(target, sizeof target, "%s/%s", dir, rel);
		if (type == '5') {
			if (gb_mkdir_p(target, 0755) < 0)
				goto out;
			if (n_dirs == cap_dirs) {
				cap_dirs = cap_dirs ? cap_dirs * 2 : 64;
				dirs = realloc(dirs, cap_dirs * sizeof *dirs);
				if (!dirs)
					goto out;
			}
			dirs[n_dirs].path = strdup(target);
			dirs[n_dirs].mode = mode;
			n_dirs++;
		} else if (type == '0' || type == '\0') {
			if (gb_mkdir_parents(target) < 0)
				goto out;
			int fd = open(target, O_WRONLY | O_CREAT | O_TRUNC, 0666);
			if (fd < 0)
				goto out;
			const uint8_t *d = body;
			uint64_t left = size;
			int werr = 0;
			while (left) {
				size_t chunk = left > (64 << 10) ? (64 << 10) : (size_t)left;
				ssize_t w = write(fd, d, chunk);
				if (w <= 0) {
					werr = errno;
					break;
				}
				left -= (uint64_t)w;
				d += w;
			}
			if (!werr && fchmod(fd, mode) < 0)
				werr = errno;
			close(fd);
			if (werr) {
				errno = werr;
				goto out;
			}
		} else if (type == '2') {
			char lnkbuf[1100];
			if (!lnk) {
				snprintf(lnkbuf, sizeof lnkbuf, "%.100s", (const char *)h + 157);
				lnk = lnkbuf;
			}
			if (gb_mkdir_parents(target) < 0)
				goto out;
			unlink(target);
			if (symlink(lnk, target) < 0)
				goto out;
		} else if (type == '6') {
			if (gb_mkdir_parents(target) < 0)
				goto out;
			unlink(target);
			if (mkfifo(target, mode) < 0)
				goto out;
		} else if (type == '3' || type == '4') {
			/* A device node becomes a placeholder file with the
			 * marker xattr the push side re-encodes. */
			if (gb_mkdir_parents(target) < 0)
				goto out;
			unlink(target);
			int fd = open(target, O_WRONLY | O_CREAT | O_EXCL, 0600);
			if (fd < 0)
				goto out;
			close(fd);
			chmod(target, mode);
			uint64_t maj = tar_octal(h + 329, 8), min = tar_octal(h + 337, 8);
			char xv[40];
			const char *xn;
			if (type == '3' && !maj && !min) {
				xn = GB_WHITEOUT_XATTR;
				snprintf(xv, sizeof xv, "y");
			} else {
				xn = GB_DEVNODE_XATTR;
				snprintf(xv, sizeof xv, "%c:%llu:%llu", type == '3' ? 'c' : 'b',
					(unsigned long long)maj, (unsigned long long)min);
			}
			if (setxattr(target, xn, xv, strlen(xv), 0, XATTR_NOFOLLOW) < 0)
				goto out;
		}
		for (size_t k = 0; k < n_xattr; k++)
			if (setxattr(target, xattrs[k].name, xattrs[k].val,
				     strlen(xattrs[k].val), 0, XATTR_NOFOLLOW) < 0)
				goto out;
		for (size_t k = 0; k < n_xattr; k++) {
			free(xattrs[k].name);
			free(xattrs[k].val);
		}
		n_xattr = 0;
	}
	rc = 0;
	for (size_t k = n_dirs; k > 0; k--)
		chmod(dirs[k - 1].path, dirs[k - 1].mode);
out:
	free(pax_path);
	free(pax_link);
	for (size_t k = 0; k < n_xattr; k++) {
		free(xattrs[k].name);
		free(xattrs[k].val);
	}
	free(xattrs);
	for (size_t k = 0; k < n_dirs; k++)
		free(dirs[k].path);
	free(dirs);
	return rc;
}

/* Open the dedicated unconfined sandbox the build helper exec runs on. */
static st_sandbox *gb_sandbox(void)
{
	st_config zc = {0};
	return env_sandbox_mode(&zc, NULL, true);
}

st_build *st_build_new(const char *upper, const char *work)
{
	(void)work; /* the workspace seed only; the overlay lives in the guest */
	char path[1024];
	if (!realpath(upper, path)) {
		st_seterr("sandbox: %s", upper);
		return NULL;
	}
	struct stat st;
	if (stat(path, &st) < 0 || !S_ISDIR(st.st_mode)) {
		st_seterr("sandbox: %s is not a directory", path);
		return NULL;
	}
	st_build *b = calloc(1, sizeof *b);
	if (!b)
		return NULL;
	b->upper = strdup(path);
	b->sb = gb_sandbox();
	if (!b->upper || !b->sb)
		goto fail;
	b->conn = sandbox_conn(b->sb);
	if (!b->conn)
		goto fail;
	st_vmrequest req = mkreq(b->sb, ST_VMREQUEST_EXEC);
	if (spawn_exec(&req, b->sb,
		       (char *const[]){"/sbin/sting-vmbroker", "__sandbox-guestbuild", NULL},
		       NULL, "") < 0)
		goto fail;
	b->ex = st_vmclient_exec(b->conn, &req, exec_lanes, 3);
	if (!b->ex)
		goto fail;
	st_vmexec_sendq_grant(b->ex, 2, ST_VMWINDOW_MAX);
	st_vmexec_sendq_grant(b->ex, 3, 65536);
	uint8_t op;
	st_buf out = {0};
	if (gb_next(b, st_mono_ns() + 60LL * 1000000000, &op, &out) == 0 &&
	    op == GB_READY) {
		st_buf_free(&out);
		return b;
	}
	st_seterr("sandbox: guest build: helper did not come up%s%s",
		out.n ? ": " : "", out.n ? out.p : "");
	st_buf_free(&out);
fail:
	st_build_close(b);
	return NULL;
}

static bool gb_seen(st_build *b, const char *f)
{
	for (size_t i = 0; i < b->n_seen; i++)
		if (!strcmp(b->seen[i], f))
			return true;
	return false;
}

int st_build_set_lowers(st_build *b, const char *const *farms, size_t n)
{
	if (!n) {
		st_seterr("sandbox: no lower layers");
		return -1;
	}
	st_buf payload = {0};
	st_buf_putc(&payload, GB_LOWERS);
	gb_num(&payload, n);
	for (size_t i = 0; i < n; i++)
		gb_str(&payload, farms[i], strlen(farms[i]));
	size_t fresh = 0;
	for (size_t i = 0; i < n; i++)
		if (!gb_seen(b, farms[i]))
			fresh++;
	gb_num(&payload, fresh);
	for (size_t i = 0; i < n; i++) {
		if (gb_seen(b, farms[i]))
			continue;
		st_buf tar = {0};
		if (gb_tar_dir(farms[i], &tar) < 0) {
			st_buf_free(&payload);
			return -1;
		}
		gb_str(&payload, farms[i], strlen(farms[i]));
		gb_str(&payload, tar.p, tar.n);
		st_buf_free(&tar);
	}
	st_buf upper = {0};
	if (gb_tar_dir(b->upper, &upper) < 0) {
		st_buf_free(&payload);
		return -1;
	}
	gb_str(&payload, upper.p, upper.n);
	st_buf_free(&upper);
	st_buf out = {0};
	int rc = gb_request(b, &payload, GB_OK, st_mono_ns() + 600LL * 1000000000, &out);
	st_buf_free(&payload);
	st_buf_free(&out);
	if (rc < 0)
		return -1;
	for (size_t i = 0; i < n; i++) {
		if (gb_seen(b, farms[i]))
			continue;
		if (b->n_seen == b->cap_seen) {
			b->cap_seen = b->cap_seen ? b->cap_seen * 2 : 8;
			b->seen = realloc(b->seen, b->cap_seen * sizeof *b->seen);
		}
		b->seen[b->n_seen++] = strdup(farms[i]);
	}
	b->mounted = true;
	return 0;
}

int st_build_unmount(st_build *b)
{
	if (!b->mounted)
		return 0;
	st_buf payload = {0}, out = {0};
	st_buf_putc(&payload, GB_UNMOUNT);
	int rc = gb_request(b, &payload, GB_PULL, st_mono_ns() + 600LL * 1000000000, &out);
	b->mounted = false;
	if (rc < 0) {
		st_buf_free(&out);
		return -1;
	}
	const uint8_t *tar;
	size_t tn;
	const uint8_t *e = gb_getstr((const uint8_t *)out.p,
				     (const uint8_t *)out.p + out.n, &tar, &tn);
	if (!e || e != (const uint8_t *)out.p + out.n) {
		st_buf_free(&out);
		st_seterr("sandbox: guest build: bad pull");
		return -1;
	}
	rc = gb_untar(tar, tn, b->upper);
	st_buf_free(&out);
	if (rc < 0) {
		st_seterr("sandbox: guest build: pull: %s", strerror(errno));
		return -1;
	}
	return 0;
}

int st_build_run(st_build *b, const void *script, size_t n, const char *const *argv,
		 size_t argc, const char *const *env, size_t envc, int log_fd,
		 int64_t timeout_ns, st_build_result *res)
{
	if (!argc) {
		st_seterr("sandbox: empty argv");
		return -1;
	}
	st_buf payload = {0};
	st_buf_putc(&payload, GB_RUN);
	gb_str(&payload, script, n);
	gb_strs(&payload, argv, argc);
	gb_strs(&payload, env, envc);
	gb_num(&payload, timeout_ns > 0 ? (uint64_t)timeout_ns : 0);
	if (gb_send(b, &payload) < 0) {
		st_buf_free(&payload);
		return -1;
	}
	st_buf_free(&payload);
	/* The helper enforces the real timeout; the host bound only fences a
	 * wedged exec — the script timeout plus a generous grace. */
	int64_t deadline = st_mono_ns() +
		(timeout_ns > 0 ? timeout_ns + 120LL * 1000000000 : 3600LL * 1000000000);
	for (;;) {
		uint8_t op;
		st_buf out = {0};
		if (gb_next(b, deadline, &op, &out) < 0)
			return -1;
		if (op == GB_LOG) {
			if (log_fd >= 0)
				write(log_fd, out.p, out.n);
		} else if (op == GB_RESULT) {
			const uint8_t *p = (const uint8_t *)out.p,
				      *e = (const uint8_t *)out.p + out.n;
			uint64_t ex = 0, sig = 0, to = 0;
			p = gb_getnum(p, e, &ex);
			if (p)
				p = gb_getnum(p, e, &sig);
			if (p)
				p = gb_getnum(p, e, &to);
			st_buf_free(&out);
			if (!p) {
				st_seterr("sandbox: guest build: bad result");
				return -1;
			}
			res->exit = (int)ex;
			res->signal = (int)sig;
			res->timed_out = to == 1;
			return 0;
		} else if (op == GB_ERR) {
			st_seterr("sandbox: guest build: %.*s", (int)out.n, out.p ? out.p : "");
			st_buf_free(&out);
			return -1;
		}
		st_buf_free(&out);
	}
}

int st_build_close(st_build *b)
{
	int first = 0;
	if (b->mounted) {
		b->mounted = false;
		if (st_build_unmount(b) < 0)
			first = -1;
	}
	if (b->ex) {
		st_buf quit = {0};
		st_buf_putc(&quit, GB_QUIT);
		gb_send(b, &quit); /* best effort: a dead helper lost its lane */
		st_buf_free(&quit);
		st_vmexec_sendq_end(b->ex, 1);
		st_vmexec_sendq_flush(b->ex);
		st_vmexec_close(b->ex);
	}
	if (b->conn)
		st_vmclient_put(b->conn);
	if (b->sb)
		st_sandbox_free(b->sb);
	for (size_t i = 0; i < b->n_seen; i++)
		free(b->seen[i]);
	free(b->seen);
	free(b->upper);
	st_buf_free(&b->reasm);
	st_buf_free(&b->diag);
	free(b);
	return first;
}

/* ---- env build: host-store pipeline + guest env install ----
 * `env build` stages into the host content-addressed store like Linux —
 * the same store options and st_alpine_build — then publishes the
 * materialized tree into the guest env store: envs/<name>.tmp streams in
 * as one tar over an unconfined exec, .sting-rootfs marks it a rootfs env
 * for the broker's Load, a replaced env keeps gens/<name> for rollback
 * and the tmp dir renames into place (the same swap Go's installEnv
 * runs). */
static int env_guest_install(const st_config *conf, st_store *st, const char *name)
{
	char id[65];
	int r = st_store_ref(st, name, id);
	if (r < 0)
		return env_err(st_errmsg());
	if (r == 0)
		return env_err("build did not set the ref");
	st_use *u = st_store_load(st, id);
	if (!u)
		return env_err(st_errmsg());
	st_sandbox *sb = env_sandbox_mode(conf, NULL, true);
	if (!sb) {
		st_use_release(u);
		return env_err("could not create the provisioning sandbox");
	}
	struct upload_walk w = {0};
	r_walk(u->path, "", 0, &w);
	st_buf cmd = {0};
	char env[700], tmp[720], gen[700], gens[700];
	snprintf(env, sizeof env, "%s/envs/%s", ws_root, name);
	snprintf(tmp, sizeof tmp, "%s.tmp", env); /* Commit's envs/<name>.tmp */
	snprintf(gen, sizeof gen, "%s/gens/%s", ws_root, name);
	snprintf(gens, sizeof gens, "%s/gens", ws_root);
	st_buf_puts(&cmd, "umask 022; mkdir -p ");
	shq_into(&cmd, gens);
	st_buf_puts(&cmd, " && rm -rf ");
	shq_into(&cmd, tmp);
	st_buf_puts(&cmd, " && mkdir -p ");
	shq_into(&cmd, tmp);
	st_buf_puts(&cmd, " && cd ");
	shq_into(&cmd, tmp);
	/* chown -R flattens the host uids tar preserved: a rootfs wants root
	 * ownership anyway and env sandboxes run in a user namespace where
	 * store inodes are only writable when owner-matched — foreign-owned
	 * lowers cannot copy up (Go's installEnv does the same). */
	st_buf_puts(&cmd, " && busybox tar -xf - && touch .sting-rootfs && chown -R 0:0 . && cd / && rm -rf ");
	shq_into(&cmd, gen);
	st_buf_puts(&cmd, " && if test -e ");
	shq_into(&cmd, env);
	st_buf_puts(&cmd, "; then mv ");
	shq_into(&cmd, env);
	st_buf_puts(&cmd, " ");
	shq_into(&cmd, gen);
	st_buf_puts(&cmd, "; fi && mv ");
	shq_into(&cmd, tmp);
	st_buf_puts(&cmd, " ");
	shq_into(&cmd, env);
	struct tar_src t = { .root = u->path, .manifest = w.m,
		.n_manifest = w.mlen, .fd = -1 };
	int rc = upload_exec(sb, cmd.p, stream_tar, &t);
	tar_close(&t);
	for (size_t i = 0; i < w.mlen; i++) {
		free(w.m[i].path);
		free(w.m[i].target);
	}
	free(w.m);
	st_buf_free(&cmd);
	st_sandbox_free(sb);
	st_use_release(u);
	if (rc != 0)
		return env_err("the guest env install failed");
	fprintf(stderr, "installed %s into the guest env store\n", name);
	return 0;
}

static int env_guest_build(const st_config *conf, int n, char **args)
{
	const char *name = ST_DEFAULT_REF;
	int i = 0;
	if (n > 0 && (!strcmp(args[0], "--name") || !strncmp(args[0], "--name=", 7))) {
		if (args[0][6] == '=') {
			name = args[0] + 7;
			i = 1;
		} else {
			if (n < 2)
				return env_err("usage: sting env build [--name N] [PKG...]");
			name = args[1];
			i = 2;
		}
	}
	for (int j = i; j < n; j++)
		if (args[j][0] == '-')
			return env_err("usage: sting env build [--name N] [PKG...]");
	if (st_valid_ref_name(name) < 0)
		return env_err(st_errmsg());
	st_store_opts o;
	st_store_opts_from_config(conf, &o);
	st_store *st = st_store_open(&o, stderr);
	if (!st)
		return env_err(st_errmsg());
	int status = st_alpine_build(st, conf, name, (const char *const *)(args + i),
				     (size_t)(n - i), stdout, stderr);
	fflush(stdout);
	if (status == 0)
		status = env_guest_install(conf, st, name);
	if (st_store_close(st) < 0 && status == 0)
		return env_err(st_errmsg());
	return status;
}

static int env_dispatch(const st_config *conf, int argc, char **argv)
{
	const char *sub = argv[0];
	char **rest = argv + 1;
	int n = argc - 1;
	if (!strcmp(sub, "run")) {
		const char *env = NULL;
		if (n > 0 && strcmp(rest[0], "--")) {
			env = rest[0];
			rest++;
			n--;
		}
		if (n < 2 || strcmp(rest[0], "--"))
			return env_err("usage: sting env run [ENV] -- CMD...");
		return st_env_run(conf, env, n - 1, rest + 1);
	}
	if (!strcmp(sub, "shell")) {
		if (n > 1)
			return env_err("usage: sting env shell [ENV]");
		return st_env_shell(conf, n == 1 ? rest[0] : NULL);
	}
	if (!strcmp(sub, "commit")) {
		if (n < 1 || n > 2)
			return env_err("usage: sting env commit AGENT [NAME]");
		return st_env_commit(conf, rest[0], n == 2 ? rest[1] : NULL);
	}
	if (!strcmp(sub, "ls"))
		return env_guest_ls(conf);
	if (!strcmp(sub, "show"))
		return env_guest_show(conf, n, rest);
	if (!strcmp(sub, "diff"))
		return env_guest_diff(conf, n, rest);
	if (!strcmp(sub, "rollback"))
		return env_guest_rollback(conf, n, rest);
	if (!strcmp(sub, "gc"))
		return env_guest_gc(conf);
	if (!strcmp(sub, "verify"))
		return env_guest_verify(conf);
	if (!strcmp(sub, "build"))
		return env_guest_build(conf, n, rest);
	fprintf(stderr, "sting: env: %s is not supported on the guest sandbox backend\n", sub);
	return 2;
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
		"    \tno network: private guest sandbox netns (sandbox.network = false)\n"
		"  -size string\n"
		"    \tmemory cap: bytes with an optional k, M, G or T suffix (configuration: sandbox.size) (default \"%s\")\n",
		c->sandbox.size);
}
int cmd_sandbox(int argc, char **argv)
{
	const char *dir = "";
	const st_config *conf = st_config_current();
	st_sandbox_opts opts = {.size_bytes = conf->sandbox.size_bytes,
				.size_percent = conf->sandbox.size_percent,
				.no_net = !conf->sandbox.network};
	bool apply = false;
	int i = 1;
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
				fprintf(stderr, "sting sandbox: --size: %s is not a size\n", val);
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
			fprintf(stderr, "sting: getwd: %s\n", strerror(errno));
			return 1;
		}
		dir = cwd;
	}
	/* The command shares this process group and terminal: ^C and ^\ are
	 * for it, not for us. */
	struct sigaction ign = {.sa_handler = SIG_IGN}, oint, oquit;
	sigemptyset(&ign.sa_mask);
	sigaction(SIGINT, &ign, &oint);
	sigaction(SIGQUIT, &ign, &oquit);
	st_sandbox *sb = st_sandbox_new(dir, &opts);
	if (!sb) {
		sigaction(SIGINT, &oint, NULL);
		sigaction(SIGQUIT, &oquit, NULL);
		fprintf(stderr, "sting: %s\n", st_errmsg());
		return 1;
	}
	static const int fds[3] = {0, 1, 2};
	pid_t pid = st_sandbox_spawn(sb, argv + i, environ, st_sandbox_lower(sb), fds, 3, false, false);
	int ws = 0;
	if (pid < 0) {
		sigaction(SIGINT, &oint, NULL);
		sigaction(SIGQUIT, &oquit, NULL);
		fprintf(stderr, "sting: %s\n", st_errmsg());
		st_sandbox_free(sb);
		return 127;
	}
	while (st_wait_child(pid, &ws, 0) < 0 && errno == EINTR) {
	}
	int status = WIFSIGNALED(ws) ? 128 + WTERMSIG(ws) : WEXITSTATUS(ws);
	sigaction(SIGINT, &oint, NULL);
	sigaction(SIGQUIT, &oquit, NULL);
	st_change *ch;
	size_t n;
	if (st_sandbox_diff(sb, &ch, &n) < 0) {
		fprintf(stderr, "sting: %s\n", st_errmsg());
		st_sandbox_free(sb);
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
			return 1;
		}
		fprintf(stderr, "applied %ld to %s\n", applied, st_sandbox_lower(sb));
	}
	st_sandbox_free(sb);
	return status;
}
int cmd_apk_test(int argc, char **argv)
{
	(void)argc; (void)argv;
	return cmd_unavailable("__apk-test");
}
int cmd_apk_version(int argc, char **argv)
{
	(void)argc; (void)argv;
	return cmd_unavailable("__apk-version");
}
