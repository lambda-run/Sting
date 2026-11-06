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
#include <sys/stat.h>
#include <sys/types.h>
#include <pwd.h>
#include "sting/base.h"
#include "sting/rt.h"
#include "sting/sandbox.h"
#include "sting/json.h"
#include "sting/vmclient.h"
#include "sting/vmrequest.h"
#include "sting/vmreply.h"
#include "sting/vmwindows.h"
#include "sting/vmhello.h"

/* A guest-side sandbox: one persistent target/workspace + the config to
 * open a fresh serialized session per operation. */
struct st_sandbox {
	st_vmclient_config cfg;
	char lower[1024];
	char target_hex[33]; /* wsPath suffix */
	int64_t size;
	bool closed;
	st_vmclient *uploaded; /* retained only during create+upload */
};

static const char broker_sock[] = "/tmp/sting-vz.sock";
static const char ws_root[] = "/var/sting/ws";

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
	snprintf(path, sizeof path, "%s/ca.crt", root);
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

/* Open one serialized session for an operation; callers close it. */
static st_vmclient *sandbox_conn(const st_sandbox *sb)
{
	return st_vmclient_connect(&sb->cfg);
}

/* Send a non-channel admit and take the reply's outcome. */
static int admit_control(st_vmclient *c, const st_vmrequest *req, st_vmreply *out)
{
	return st_vmclient_admit(c, req, out);
}

/* ---- the runtime (sting/rt.h): real sandbox lifecycle over the guest ---- */

struct st_rt {
	st_vmclient_config cfg;
};

st_rt *st_rt_new(st_loop *loop, const st_config *conf, const st_rt_opts *o)
{
	(void)loop; (void)conf; (void)o;
	st_rt *r = calloc(1, sizeof *r);
	if (!r)
		return NULL;
	r->cfg.sock = broker_sock;
	r->cfg.allowed = 15u; /* ST_VMREQUEST_ALL */
	return r;
}

void st_rt_begin(st_rt *r) { (void)r; }
int st_rt_wait(st_rt *r) { (void)r; return 0; }
void st_rt_when_ready(st_rt *r, st_rt_ready_fn fn, void *ud)
{
	(void)r;
	fn(ud, ST_RT_OK, NULL);
}
bool st_rt_is_env(const st_rt *r) { (void)r; return false; }
void st_rt_free(st_rt *r) { free(r); }

st_rt_req *st_rt_agent(st_rt *r, const char *dir, const st_sandbox_opts *o, st_rt_agent_cb cb,
		       void *ud)
{
	(void)r; (void)dir; (void)o;
	cb(ud, NULL, NULL, ST_RT_SANDBOX, "guest agent sessions are not yet wired");
	return NULL;
}
void st_rt_cancel(st_rt_req *q) { (void)q; }

st_sandbox *st_rt_sandbox(st_rt *r, const char *dir, const st_sandbox_opts *o, int *kind)
{
	(void)r; (void)dir; (void)o;
	*kind = ST_RT_SANDBOX;
	st_seterr("sandbox: runtime-driven sandboxes are not yet wired");
	return NULL;
}
int st_rt_parked(st_rt *r) { (void)r; return 0; }
int st_rt_live(st_rt *r) { (void)r; return 0; }
void st_rt_register(st_rt *r, const char *name, st_sandbox *sb)
{
	(void)r; (void)name; (void)sb;
}
void st_rt_unregister(st_rt *r, const char *name, st_sandbox *sb)
{
	(void)r; (void)name; (void)sb;
}
st_sandbox *st_rt_lookup(st_rt *r, const char *name)
{
	(void)r; (void)name;
	return NULL;
}
void st_rt_commit(st_rt *r, st_sandbox *sb, const char *agent, const char *name,
		  st_rt_commit_cb cb, void *ud)
{
	(void)r; (void)sb; (void)agent; (void)name;
	cb(ud, NULL, "commit is not yet wired");
}
int st_rt_commit_sync(st_rt *r, st_sandbox *sb, const char *agent, const char *name,
		      char **notice)
{
	(void)r; (void)sb; (void)agent; (void)name;
	*notice = NULL;
	st_seterr("commit is not yet wired");
	return -1;
}
st_sandbox *st_rt_judge(st_rt *r, const char *dir, st_sandbox *agent, bool post, int *kind)
{
	(void)r; (void)dir; (void)agent; (void)post;
	*kind = ST_RT_SANDBOX;
	st_seterr("judge is not yet wired");
	return NULL;
}
void st_rt_status(st_rt *r, st_buf *out)
{
	(void)r;
	st_buf_puts(out, "guest-broker sandbox backend");
	st_buf_putc(out, '\n');
}
void st_rt_oom_message(st_sandbox *sb, st_buf *out)
{
	(void)sb;
	st_buf_puts(out, "sandbox out of memory (guest cgroup limit)\n");
}
int st_rt_budget(const st_config *conf, int64_t *out)
{
	(void)conf; (void)out;
	return -1;
}
void (*st_rt_walk_hook)(const char *path, int upper);
int st_env_run(const st_config *conf, const char *env, int argc, char **argv)
{
	(void)conf; (void)env; (void)argc; (void)argv;
	fprintf(stderr, "sting: guest env run is not yet wired\n");
	return 1;
}
int st_env_shell(const st_config *conf, const char *env)
{
	(void)conf; (void)env;
	fprintf(stderr, "sting: guest env shell is not yet wired\n");
	return 1;
}
int st_env_commit(const st_config *conf, const char *agent, const char *name)
{
	(void)conf; (void)agent; (void)name;
	fprintf(stderr, "sting: guest env commit is not yet wired\n");
	return 1;
}

/* ---- sandboxes (sting/sandbox.h) over the guest broker ---- */

static st_vmrequest mkreq(const st_sandbox *sb, uint8_t op)
{
	st_vmrequest r;
	memset(&r, 0, sizeof r);
	r.operation = op;
	r.binding = sb->cfg.binding;
	memcpy(r.target, sb->cfg.target, 16);
	return r;
}

/* Recursive lower walk: provision dirs/links and record regular files for
 * streaming. ctx carries the accumulation buffers and the workspace prefix. */
struct upload_walk {
	st_buf *dirs, *links, *files;
	const char *wspref;
	int err;
};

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
			st_buf_printf(w->dirs, "mkdir -p '%s/%s';", w->wspref, nrel);
			r_walk(root, nrel, depth + 1, w);
		} else if (S_ISLNK(st.st_mode)) {
			char tgt[600];
			ssize_t m = readlink(nfull, tgt, sizeof tgt - 1);
			if (m > 0) {
				tgt[m] = 0;
				st_buf_printf(w->links, "ln -sfn '%s' '%s/%s';",
					      tgt, w->wspref, nrel);
			}
		} else if (S_ISREG(st.st_mode)) {
			st_buf_put(w->files, nrel, strlen(nrel) + 1);
		}
	}
	closedir(d);
	return w->err;
}

/* Build the 3-lane exec request for a shell command in the workspace. */
static void sh_exec(st_vmrequest *req, const char *cmd)
{
	memset(&req->body.exec, 0, sizeof req->body.exec);
	req->operation = 2;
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
	{1, 65536, ST_VMWINDOWS_SEND},
	{2, 65536, ST_VMWINDOWS_RECEIVE},
	{3, 65536, ST_VMWINDOWS_RECEIVE},
};

/* Upload the host project into the guest workspace: provision directories
 * and links through one exec, then stream each regular file over stdin.
 * Each exec consumes its session, so every one opens a fresh conn.
 * Mirrors Go sandbox.upload. */
static int upload_exec(st_sandbox *sb, const char *cmd, int (*stream)(st_vmexec *, void *), void *ud)
{
	st_vmclient *c = sandbox_conn(sb);
	if (!c)
		return -1;
	st_vmrequest req = mkreq(sb, 2 /* exec */);
	sh_exec(&req, cmd);
	st_vmexec *ex = st_vmclient_exec(c, &req, exec_lanes, 3);
	if (!ex) {
		st_vmclient_close(c);
		return -1;
	}
	st_vmexec_grant(ex, 2, 65536);
	st_vmexec_grant(ex, 3, 65536);
	int rc = 0;
	if (stream && stream(ex, ud) < 0)
		rc = -1;
	if (!rc)
		st_vmexec_send_end(ex, 1);
	bool ended[4] = {0};
	while (!ended[2] || !ended[3]) {
		st_vmdata2_event ev;
		if (st_vmexec_recv(ex, &ev) < 0)
			break;
		if (ev.kind == ST_VMWIRE_END)
			ended[ev.channel] = true;
	}
	st_vmexec_send_drained(ex, 2);
	st_vmexec_send_drained(ex, 3);
	st_vmreply reply;
	if (rc == 0 && st_vmexec_reply(ex, &reply) == 0 && reply.outcome != 0)
		rc = 1;
	st_vmexec_close(ex);
	st_vmclient_close(c);
	return rc;
}

struct file_upload { int fd; };
static int stream_file(st_vmexec *ex, void *ud)
{
	struct file_upload *f = ud;
	char buf[8192];
	ssize_t n;
	while ((n = read(f->fd, buf, sizeof buf)) > 0) {
		if (st_vmexec_send_data(ex, 1, (const uint8_t *)buf, n) < 0)
			return -1;
	}
	return n < 0 ? -1 : 0;
}

static int sandbox_upload(st_sandbox *sb)
{
	char ws[600];
	ws_path(sb, ws, sizeof ws);
	st_buf prov = {0}, dirs = {0}, links = {0}, files = {0};
	struct upload_walk w = { &dirs, &links, &files, ws, 0 };
	r_walk(sb->lower, "", 0, &w);
	st_buf_printf(&prov, "cd '%s';", ws);
	st_buf_put(&prov, dirs.p, dirs.n);
	st_buf_put(&prov, links.p, links.n);
	int rc = 0;
	/* Provision exec (skip when the project is file-only: no dirs/links). */
	if (dirs.n || links.n)
		rc = upload_exec(sb, prov.p, NULL, NULL);
	/* Stream each regular file's bytes over stdin. */
	for (size_t i = 0; rc == 0 && i < files.n;) {
		const char *rel = files.p + i;
		i += strlen(rel) + 1;
		char nfull[1200], cmd[1400];
		snprintf(nfull, sizeof nfull, "%s/%s", sb->lower, rel);
		int fd = open(nfull, O_RDONLY);
		if (fd < 0)
			continue;
		struct stat st;
		fstat(fd, &st);
		snprintf(cmd, sizeof cmd, "cd '%s' && cat > '%s' && chmod %o '%s'",
			 ws, rel, st.st_mode & 0777, rel);
		struct file_upload f = { fd };
		rc = upload_exec(sb, cmd, stream_file, &f);
		close(fd);
	}
	st_buf_free(&prov);
	st_buf_free(&dirs);
	st_buf_free(&links);
	st_buf_free(&files);
	return rc;
}

st_sandbox *st_sandbox_new(const char *lower, const st_sandbox_opts *opts)
{
	(void)opts;
	if (!lower || !*lower) {
		st_seterr("sandbox: empty lower");
		return NULL;
	}
	st_sandbox *sb = calloc(1, sizeof *sb);
	if (!sb)
		return NULL;
	realpath(lower, sb->lower);
	sb->cfg.sock = broker_sock;
	sb->cfg.allowed = 15u;
	st_vmtls_identity id;
	if (default_identity(&id) < 0) {
		st_seterr("sandbox: cannot load vmvz TLS identity");
		free(sb);
		return NULL;
	}
	/* Mint a random target id. */
	int rfd = open("/dev/urandom", O_RDONLY);
	if (rfd < 0 || read(rfd, sb->cfg.target, 16) != 16) {
		free_identity(&id);
		free(sb);
		return NULL;
	}
	close(rfd);
	for (int i = 0; i < 16; i++)
		snprintf(sb->target_hex + i * 2, 3, "%02x", sb->cfg.target[i]);
	sb->cfg.identity = &id;
	st_vmclient *c = st_vmclient_connect(&sb->cfg);
	free_identity(&id);
	if (!c) {
		free(sb);
		return NULL;
	}
	/* Create the sandbox: a direct non-channel admit. */
	st_vmrequest req = mkreq(sb, 1 /* create */);
	st_vmreply reply;
	if (admit_control(c, &req, &reply) < 0) {
		st_vmclient_close(c);
		free(sb);
		return NULL;
	}
	st_vmclient_close(c);
	/* Upload the host project (each exec opens a fresh conn). */
	if (sandbox_upload(sb) < 0) {
		free(sb);
		return NULL;
	}
	return sb;
}

const char *st_sandbox_lower(const st_sandbox *sb) { return sb->lower; }
pid_t st_sandbox_init_pid(const st_sandbox *sb) { (void)sb; return 1; }
int64_t st_sandbox_size(const st_sandbox *sb) { return sb->size; }
bool st_sandbox_is_env(const st_sandbox *sb) { (void)sb; return false; }
const char *st_sandbox_env_id(const st_sandbox *sb) { (void)sb; return ""; }
const char *st_sandbox_tree(const st_sandbox *sb) { (void)sb; return ""; }
st_template *st_sandbox_template(const st_sandbox *sb) { (void)sb; return NULL; }
char **st_sandbox_environ(const st_sandbox *sb, const char *term)
{
	(void)sb; (void)term;
	return NULL;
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
	return access(broker_sock, R_OK | W_OK) == 0 ? 0 : -1;
}

/* Exec argv → wire exec body. Builds a /bin/sh -c wrapper joining argv. */
static void spawn_exec(st_vmrequest *req, char *const argv[], const char *dir)
{
	/* Join argv into one sh -c command (simple quoting for now). */
	static char cmd[2048];
	size_t off = 0;
	if (dir && *dir)
		off += snprintf(cmd + off, sizeof cmd - off, "cd '%s' && ", dir);
	for (char *const *a = argv; *a; a++)
		off += snprintf(cmd + off, sizeof cmd - off, "%s%s", a == argv ? "'" : " '", *a);
	off += snprintf(cmd + off, sizeof cmd - off, "'");
	(void)off;
	sh_exec(req, cmd);
}

pid_t st_sandbox_spawn(void *ud, char *const argv[], char *const envp[], const char *dir,
		       const int *fds, int n_fds, bool setsid, bool setctty)
{
	(void)envp; (void)fds; (void)n_fds; (void)setsid; (void)setctty;
	st_sandbox *sb = ud;
	if (sb->closed || !argv || !argv[0])
		return -1;
	st_vmclient *c = sandbox_conn(sb);
	if (!c)
		return -1;
	char ws[600];
	ws_path(sb, ws, sizeof ws);
	st_vmrequest req = mkreq(sb, 2);
	spawn_exec(&req, argv, ws);
	st_vmexec *ex = st_vmclient_exec(c, &req, exec_lanes, 3);
	if (!ex) {
		st_vmclient_close(c);
		return -1;
	}
	st_vmexec_grant(ex, 2, 65536);
	st_vmexec_grant(ex, 3, 65536);
	st_vmexec_send_end(ex, 1);
	bool ended[4] = {0};
	while (!ended[2] || !ended[3]) {
		st_vmdata2_event ev;
		if (st_vmexec_recv(ex, &ev) < 0)
			break;
		if (ev.kind == ST_VMWIRE_DATA && ev.size && ev.channel == 2)
			write(STDOUT_FILENO, ev.data, ev.size);
		else if (ev.kind == ST_VMWIRE_DATA && ev.size && ev.channel == 3)
			write(STDERR_FILENO, ev.data, ev.size);
		else if (ev.kind == ST_VMWIRE_END)
			ended[ev.channel] = true;
	}
	st_vmexec_send_drained(ex, 2);
	st_vmexec_send_drained(ex, 3);
	st_vmreply reply;
	st_vmexec_reply(ex, &reply);
	st_vmexec_close(ex);
	st_vmclient_close(c);
	/* The guest child already ran to completion (a synchronous exec);
	 * callers waitpid on the returned pid. Fork a proxy child that exits
	 * with the exec's outcome so waitpid reports it truthfully. */
	pid_t pid = fork();
	if (pid < 0)
		return -1;
	if (pid == 0) {
		int code = reply.outcome == 0 ? reply.exit_code : 255;
		_exit(code < 0 ? 255 : (code > 127 ? 127 : code));
	}
	return pid;
}

/* The broker's diff op writes /var/sting/diff-<target>.json in the guest;
 * the entries come back over a second session cat-ing the sidecar, then
 * parse into st_change[]. */
int st_sandbox_diff(st_sandbox *sb, st_change **out, size_t *n_out)
{
	*out = NULL;
	*n_out = 0;
	if (sb->closed)
		return -1;
	st_vmclient *c = sandbox_conn(sb);
	if (!c)
		return -1;
	st_vmrequest req = mkreq(sb, 3 /* diff */);
	st_vmreply reply;
	if (admit_control(c, &req, &reply) < 0) {
		st_vmclient_close(c);
		return -1;
	}
	st_vmclient_close(c);
	/* Read the sidecar over a fresh session. */
	char cmd[700];
	snprintf(cmd, sizeof cmd, "cat /var/sting/diff-%s.json", sb->target_hex);
	c = sandbox_conn(sb);
	if (!c)
		return -1;
	st_vmrequest req2 = mkreq(sb, 2 /* exec */);
	sh_exec(&req2, cmd);
	st_buf json = {0};
	int rc = st_vmclient_exec_capture(c, &req2, exec_lanes, 3, &json);
	st_vmclient_close(c);
	if (rc != 0 || !json.n)
		return -1;
	st_arena *a = st_arena_new(4096);
	if (!a) {
		st_buf_free(&json);
		return -1;
	}
	st_json *root = st_json_parse(a, json.p, json.n);
	if (!root || root->type != ST_JSON_OBJECT) {
		st_buf_free(&json);
		st_arena_free(a);
		return -1;
	}
	st_json *entries = st_json_get(root, "entries");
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
	*out = ch;
	*n_out = cap;
	st_arena_free(a);
	st_buf_free(&json);
	return 0;
}
/* st_changes_free is defined by ignore.c for the shared st_change type. */
/* Fetch one workspace file's bytes over a session exec. */
static int fetch_file(st_sandbox *sb, const char *rel, st_buf *out)
{
	char ws[600], cmd[1400];
	ws_path(sb, ws, sizeof ws);
	snprintf(cmd, sizeof cmd, "cat '%s/%s'", ws, rel);
	st_vmclient *c = sandbox_conn(sb);
	if (!c)
		return -1;
	st_vmrequest req = mkreq(sb, 2);
	sh_exec(&req, cmd);
	int rc = st_vmclient_exec_capture(c, &req, exec_lanes, 3, out);
	st_vmclient_close(c);
	return rc == 0 ? 0 : -1;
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
		/* add/modify: fetch content and write it back. */
		st_buf content = {0};
		if (fetch_file(sb, rel, &content) < 0) {
			st_buf_free(&content);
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
		int fd = open(dpath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (fd >= 0) {
			ssize_t w = write(fd, content.p, content.n);
			close(fd);
			if (w == (ssize_t)content.n)
				applied++;
		}
		st_buf_free(&content);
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
		st_vmrequest req = mkreq(sb, 4 /* destroy */);
		st_vmreply reply;
		admit_control(c, &req, &reply);
		st_vmclient_close(c);
	}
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
int cmd_env(int argc, char **argv)
{
	(void)argc; (void)argv;
	return cmd_unavailable("env");
}
int cmd_sandbox(int argc, char **argv)
{
	(void)argc; (void)argv;
	return cmd_unavailable("sandbox");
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
