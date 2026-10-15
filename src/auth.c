/* auth.c - access-only native adapter for the bundled sting-auth engine.
 * The helper owns legacy imports, durable accounts, OAuth and refresh leases.
 * Native code only retains environment API keys and resolved access tokens. */
#include "sting/auth.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cmd.h"
#include "sting/auth_helper.h"
#include "sting/auth_resolver.h"
#include "sting/json.h"

#define AUTH_OUTPUT_MAX (8u << 20)
#define AUTH_TIMEOUT_NS (60LL * 1000000000)
#define AUTH_POLL_NS (20LL * 1000000)

static char *dup0(const char *s)
{
	return st_xstrndup(s ? s : "", s ? strlen(s) : 0);
}

void st_cred_clear(st_cred *c)
{
	if (!c)
		return;
	free(c->provider);
	if (c->token)
		explicit_bzero(c->token, strlen(c->token));
	free(c->token);
	free(c->account_id);
	free(c->source);
	free(c->credential_id);
	memset(c, 0, sizeof *c);
}

void st_creds_free(st_cred *v, size_t n)
{
	for (size_t i = 0; i < n; i++)
		st_cred_clear(&v[i]);
	free(v);
}

void st_cred_copy(st_cred *dst, const st_cred *src)
{
	*dst = *src;
	dst->provider = dup0(src->provider);
	dst->token = dup0(src->token);
	dst->account_id = dup0(src->account_id);
	dst->source = dup0(src->source);
	dst->credential_id = dup0(src->credential_id);
}

bool st_cred_oauth(const st_cred *c)
{
	return c && !strcmp(c->kind, "oauth");
}

bool st_cred_expired(const st_cred *c, int64_t now_ms)
{
	return st_cred_oauth(c) && c->expires_ms > 0 && now_ms >= c->expires_ms;
}

static const char *canonical(const char *provider)
{
	if (!strcmp(provider, "claude"))
		return "anthropic";
	if (!strcmp(provider, "codex") || !strcmp(provider, "chatgpt"))
		return "openai-codex";
	return provider;
}

/* JSON strings must survive the C-string API without losing a suffix. */
static const char *string_field(const st_json *v, const char *key)
{
	st_json *f = st_json_get(v, key);
	return f && f->type == ST_JSON_STRING && strlen(f->s) == f->n ? f->s : NULL;
}

static char *credential_identity(const st_json *row)
{
	st_json *id = st_json_get(row, "credential_id");
	if (id && id->type == ST_JSON_NUMBER && id->is_int) {
		char decimal[32];
		int n = snprintf(decimal, sizeof decimal, "%lld", (long long)id->i);
		return st_xstrndup(decimal, (size_t)n);
	}
	return dup0(string_field(row, "credential_id"));
}

static int parse_credentials(const char *text, const char *provider, st_cred **out, size_t *n)
{
	*out = NULL;
	*n = 0;
	st_arena *a = st_arena_new(0);
	st_json *root = st_json_parse(a, text, strlen(text));
	if (!root || root->type != ST_JSON_ARRAY) {
		st_seterr("auth: sting-auth resolve did not return a credential array");
		st_arena_free(a);
		return -1;
	}
	st_cred *v = st_xcalloc(root->n, sizeof *v);
	size_t count = 0;
	for (st_json *row = root->child; row; row = row->next) {
		const char *p = string_field(row, "provider");
		const char *kind = string_field(row, "kind");
		const char *token = string_field(row, "token");
		if (!p || !*p || !kind || (strcmp(kind, "oauth") && strcmp(kind, "api_key")) || !token || !*token ||
		    (strcmp(p, provider) && (strcmp(provider, "openai") || strcmp(p, "openai-codex")))) {
			st_seterr("auth: sting-auth returned an invalid credential for %s", provider);
			st_creds_free(v, count);
			st_arena_free(a);
			return -1;
		}
		st_cred *c = &v[count++];
		c->provider = dup0(p);
		memcpy(c->kind, kind, strlen(kind) + 1);
		c->token = dup0(token);
		c->account_id = dup0(string_field(row, "account_id"));
		c->source = dup0(string_field(row, "source"));
		c->credential_id = credential_identity(row);
		st_json_get_int(row, "expires_ms", &c->expires_ms);
	}
	st_arena_free(a);
	*out = v;
	*n = count;
	return 0;
}

static char *env_key(const char *provider, const char **name)
{
	const char *const anthropic[] = {"STING_ANTHROPIC_API_KEY", "ANTHROPIC_API_KEY"};
	const char *const openai[] = {"STING_OPENAI_API_KEY", "OPENAI_API_KEY"};
	const char *const *names = !strcmp(provider, "anthropic") ? anthropic : !strcmp(provider, "openai") ? openai : NULL;
	if (!names)
		return NULL;
	for (size_t i = 0; i < 2; i++) {
		const char *s = getenv(names[i]);
		if (!s)
			continue;
		s += strspn(s, " \t\r\n");
		size_t len = strlen(s);
		while (len && strchr(" \t\r\n", s[len - 1]))
			len--;
		if (len) {
			*name = names[i];
			return st_xstrndup(s, len);
		}
	}
	return NULL;
}

int st_auth_sources(const char *provider, st_cred **out, size_t *n)
{
	*out = NULL;
	*n = 0;
	if (!provider || !*provider) {
		st_seterr("auth: missing provider");
		return -1;
	}
	provider = canonical(provider);
	const char *name = NULL;
	char *key = env_key(provider, &name);
	if (key) {
		/* Explicit native environment keys override the provider, not merely
		 * its first pool entry. Do not start/wait for the OAuth engine. */
		st_cred *v = st_xcalloc(1, sizeof *v);
		v->provider = dup0(provider);
		memcpy(v->kind, "api_key", sizeof "api_key");
		v->token = key;
		v->account_id = dup0("");
		v->credential_id = dup0("");
		st_buf source = {0};
		st_buf_printf(&source, "env:%s", name);
		v->source = source.p;
		*out = v;
		*n = 1;
		return 0;
	}
	const char *session = getenv("STING_AUTH_SESSION_ID");
	char *text = NULL;
	int rc = st_auth_resolver_json(provider, session, &text);
	if (rc < 0 || !text) {
		free(text);
		return -1;
	}
	st_cred *resolved = NULL;
	size_t nr = 0;
	rc = parse_credentials(text, provider, &resolved, &nr);
	explicit_bzero(text, strlen(text));
	free(text);
	if (rc < 0)
		return -1;
	*out = resolved;
	*n = nr;
	return 0;
}

struct st_auth_op {
	st_loop *loop;
	st_auth_cb cb;
	void *ud;
	st_cred cred;
	char *session;
	st_buf output;
	pid_t pid;
	int fd;
	uint64_t timer;
	int64_t deadline;
	bool started, completing;
};

static void close_output(st_auth_op *op)
{
	if (op->fd >= 0) {
		st_loop_del_fd(op->loop, op->fd);
		close(op->fd);
		op->fd = -1;
	}
}

static void stop_child(st_auth_op *op)
{
	if (op->pid > 0) {
		kill(-op->pid, SIGKILL);
		kill(op->pid, SIGKILL);
		while (waitpid(op->pid, NULL, 0) < 0 && errno == EINTR)
			;
		op->pid = -1;
	}
}

static void destroy_op(st_auth_op *op)
{
	if (op->timer)
		st_loop_cancel_timer(op->loop, op->timer);
	close_output(op);
	stop_child(op);
	st_cred_clear(&op->cred);
	free(op->session);
	if (op->output.p)
		explicit_bzero(op->output.p, op->output.n);
	st_buf_free(&op->output);
	free(op);
}

static void complete(st_auth_op *op, const st_cred *fresh, const char *err)
{
	op->completing = true;
	if (op->timer) {
		st_loop_cancel_timer(op->loop, op->timer);
		op->timer = 0;
	}
	close_output(op);
	stop_child(op);
	if (op->cb)
		op->cb(op->ud, fresh, err);
	destroy_op(op);
}

static void resolved(st_auth_op *op)
{
	st_cred *v = NULL;
	size_t n = 0;
	if (!op->output.p || parse_credentials(op->output.p, op->cred.provider, &v, &n) < 0) {
		complete(op, NULL, "auth: invalid sting-auth refresh response");
		return;
	}
	const st_cred *fresh = NULL;
	for (size_t i = 0; i < n; i++) {
		bool same = *op->cred.credential_id ? !strcmp(v[i].credential_id, op->cred.credential_id) :
			(*op->cred.account_id ? !strcmp(v[i].account_id, op->cred.account_id) :
			 !strcmp(v[i].source, op->cred.source));
		if (same && !strcmp(v[i].provider, op->cred.provider) && st_cred_oauth(&v[i])) {
			fresh = &v[i];
			break;
		}
	}
	complete(op, fresh, fresh ? NULL : "auth: credential disappeared while resolving rejected token");
	st_creds_free(v, n);
}

static bool drain_output(st_auth_op *op)
{
	char data[4096];
	while (op->fd >= 0) {
		ssize_t nr = read(op->fd, data, sizeof data);
		if (nr < 0 && errno == EINTR)
			continue;
		if (nr < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
			return true;
		if (nr < 0) {
			complete(op, NULL, "auth: cannot read sting-auth refresh response");
			return false;
		}
		if (!nr) {
			close_output(op);
			return true;
		}
		if ((size_t)nr > AUTH_OUTPUT_MAX - op->output.n) {
			complete(op, NULL, "auth: sting-auth refresh response exceeds 8 MiB");
			return false;
		}
		st_buf_put(&op->output, data, (size_t)nr);
	}
	return true;
}

static void output_ready(st_loop *loop, int fd, uint32_t events, void *ud)
{
	drain_output(ud);
}

static int start_child(st_auth_op *op)
{
	const char *args[] = {"resolve", op->cred.provider, "--all", "--rejected-token-env", "STING_AUTH_REJECTED_TOKEN", "--json", "--session", op->session};
	size_t count = op->session ? ST_ARRAY_LEN(args) : ST_ARRAY_LEN(args) - 2;
	int output, input;
	pid_t pid = st_auth_helper_spawn(count, args, &output, &input,
		"STING_AUTH_REJECTED_TOKEN", op->cred.token);
	if (pid < 0)
		return -1;
	/* A noninteractive resolve reads EOF on stdin; only the parent owns pipes. */
	close(input);
	op->pid = pid;
	op->fd = output;
	int flags = fcntl(op->fd, F_GETFL);
	if (flags < 0 || fcntl(op->fd, F_SETFL, flags | O_NONBLOCK) < 0 ||
	    st_loop_add_fd(op->loop, op->fd, ST_EV_READ, output_ready, op) < 0)
		return -1;
	return 0;
}

static void poll_child(st_loop *loop, void *ud)
{
	st_auth_op *op = ud;
	op->timer = 0;
	if (!op->started) {
		op->started = true;
		if (!st_cred_oauth(&op->cred)) {
			complete(op, NULL, "auth: API keys cannot be refreshed; update the key or log in again");
			return;
		}
		if (start_child(op) < 0) {
			complete(op, NULL, "auth: could not start sting-auth refresh");
			return;
		}
		op->deadline = st_mono_ns() + AUTH_TIMEOUT_NS;
	}
	if (!drain_output(op))
		return;
	int status = 0;
	pid_t waited = waitpid(op->pid, &status, WNOHANG);
	if (waited < 0 && errno != EINTR) {
		complete(op, NULL, "auth: could not wait for sting-auth refresh");
		return;
	}
	if (waited > 0) {
		kill(-op->pid, SIGKILL);
		op->pid = -1;
		if (!drain_output(op))
			return;
		if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
			char message[128];
			snprintf(message, sizeof message, "auth: sting-auth resolve exited with status %d",
				 WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status));
			complete(op, NULL, message);
		} else {
			resolved(op);
		}
		return;
	}
	if (st_mono_ns() >= op->deadline) {
		complete(op, NULL, "auth: sting-auth refresh timed out after 60 seconds");
		return;
	}
	op->timer = st_loop_timer(loop, AUTH_POLL_NS, poll_child, op);
}

st_auth_op *st_auth_refresh(st_loop *loop, const st_cred *c, st_auth_cb cb, void *ud)
{
	st_auth_op *op = st_xcalloc(1, sizeof *op);
	op->loop = loop;
	op->cb = cb;
	op->ud = ud;
	op->pid = -1;
	op->fd = -1;
	st_cred_copy(&op->cred, c);
	const char *session = getenv("STING_AUTH_SESSION_ID");
	if (session && *session)
		op->session = dup0(session);
	op->timer = st_loop_timer(loop, 0, poll_child, op);
	return op;
}

void st_auth_cancel(st_auth_op *op)
{
	if (!op)
		return;
	op->cb = NULL;
	if (!op->completing)
		destroy_op(op);
}

/* Exec preserves the helper's terminal IO, exit status and signal behavior. */
static int auth_command(int argc, char **argv)
{
	return st_auth_helper_exec((size_t)argc, (const char *const *)argv);
}

int cmd_login(int argc, char **argv) { return auth_command(argc, argv); }
int cmd_providers(int argc, char **argv) { return auth_command(argc, argv); }
int cmd_accounts(int argc, char **argv) { return auth_command(argc, argv); }
int cmd_logout(int argc, char **argv) { return auth_command(argc, argv); }
int cmd_usage(int argc, char **argv) { return auth_command(argc, argv); }
int cmd_check(int argc, char **argv) { return auth_command(argc, argv); }
