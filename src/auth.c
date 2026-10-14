/* auth.c - credential sources, OAuth refresh with atomic write-back, and
 * `sting login claude|codex` (include/sting/auth.h, spec/protocol.md 7).
 *
 * Protocol constants are copied from the cloned reference sources under
 * /home/secemp9/Sting/reference/todo/repos (paths below are relative to it)
 * and match auth/oauth.go on the go branch.
 */
#include "sting/auth.h"

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "cmd.h"
#include "sting/http.h"
#include "sting/json.h"

/* can1357__oh-my-pi/packages/catalog/src/compat/rules/auth/anthropic.kdl:8
 * (base64 of this id), NousResearch__hermes-agent/agent/
 * anthropic_credentials.py:36. */
#define ANTHROPIC_CLIENT_ID "9d1c250a-e61b-44d9-88ed-5944d1962f5e"
/* anthropic.kdl:9 */
#define ANTHROPIC_AUTHORIZE_URL "https://claude.ai/oauth/authorize"
/* anthropic.kdl:19 and :36 (code exchange and refresh) */
#define ANTHROPIC_TOKEN_URL "https://api.anthropic.com/v1/oauth/token"
/* anthropic.kdl:18 (callback port=54545 path="/callback") */
#define ANTHROPIC_REDIRECT "http://localhost:54545/callback"
#define ANTHROPIC_PORT 54545
/* anthropic.kdl:13-14 */
#define ANTHROPIC_SCOPES \
	"org:create_api_key user:profile user:inference user:sessions:claude_code user:mcp_servers user:file_upload"
/* Refresh headers: anthropic.kdl:38-41, SDK version from oh-my-pi
 * packages/ai/src/providers/claude-code-fingerprint.ts:17. */
#define ANTHROPIC_REFRESH_BETA "oauth-2025-04-20"
#define ANTHROPIC_REFRESH_UA "anthropic-sdk-typescript/0.112.1 userOAuthProvider"

/* openai__codex/codex-rs/login/src/auth/manager.rs:1718 (CLIENT_ID) */
#define OPENAI_CLIENT_ID "app_EMoamEEZ73f0CkXaXp7hrann"
/* codex-rs/login/src/server.rs:605 ({issuer}/oauth/authorize) */
#define OPENAI_AUTHORIZE_URL "https://auth.openai.com/oauth/authorize"
/* codex-rs/login/src/auth/manager.rs:212 (REFRESH_TOKEN_URL) */
#define OPENAI_TOKEN_URL "https://auth.openai.com/oauth/token"
/* oh-my-pi .../rules/auth/openai-codex.kdl:15-16: the only allowlisted URI */
#define OPENAI_REDIRECT "http://localhost:1455/auth/callback"
#define OPENAI_PORT 1455
/* codex-rs/login/src/server.rs:608-610 */
#define OPENAI_SCOPES "openid profile email offline_access api.connectors.read api.connectors.invoke"
/* codex-rs/login/src/auth/default_client.rs:42 (DEFAULT_ORIGINATOR) */
#define CODEX_ORIGINATOR "codex_cli_rs"

#define MAX_STORE (4u << 20)

static char *token_url_override[2];

static int prov_index(const char *provider)
{
	return !strcmp(provider, "openai");
}

void st_auth_set_token_url(const char *provider, const char *url)
{
	int i = prov_index(provider);
	free(token_url_override[i]);
	token_url_override[i] = url ? st_xstrndup(url, strlen(url)) : NULL;
}

static const char *token_url(const char *provider)
{
	int i = prov_index(provider);
	if (token_url_override[i])
		return token_url_override[i];
	return i ? OPENAI_TOKEN_URL : ANTHROPIC_TOKEN_URL;
}

/* ---- credentials ---- */

static char *dup0(const char *s)
{
	return st_xstrndup(s ? s : "", s ? strlen(s) : 0);
}

void st_cred_clear(st_cred *c)
{
	free(c->token);
	free(c->account_id);
	free(c->source);
	free(c->refresh);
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
	dst->token = dup0(src->token);
	dst->account_id = dup0(src->account_id);
	dst->source = dup0(src->source);
	dst->refresh = dup0(src->refresh);
}

bool st_cred_oauth(const st_cred *c)
{
	return !strcmp(c->kind, "oauth");
}

/* auth/auth.go Credential.Expired: only a passed expiry counts. */
bool st_cred_expired(const st_cred *c, int64_t now_ms)
{
	return st_cred_oauth(c) && c->expires_ms > 0 && now_ms >= c->expires_ms;
}

static int64_t now_ms(void)
{
	return st_now_ns() / 1000000;
}

/* ---- paths ---- */

static const char *home(void)
{
	const char *h = getenv("HOME");
	if (h && *h)
		return h;
	struct passwd *pw = getpwuid(getuid());
	return pw ? pw->pw_dir : "/";
}

static const char *trimmed_env(const char *name, char *buf, size_t n)
{
	const char *v = getenv(name);
	if (!v)
		return NULL;
	while (*v == ' ' || *v == '\t' || *v == '\n' || *v == '\r')
		v++;
	size_t l = strlen(v);
	while (l && (v[l - 1] == ' ' || v[l - 1] == '\t' || v[l - 1] == '\n' || v[l - 1] == '\r'))
		l--;
	if (!l || l >= n)
		return NULL;
	memcpy(buf, v, l);
	buf[l] = '\0';
	return buf;
}

const char *st_auth_sting_path(void)
{
	static char p[4096];
	const char *x = getenv("XDG_CONFIG_HOME");
	if (x && *x)
		snprintf(p, sizeof p, "%s/sting/auth.json", x);
	else
		snprintf(p, sizeof p, "%s/.config/sting/auth.json", home());
	return p;
}

/* $CLAUDE_CONFIG_DIR/.credentials.json or ~/.claude/.credentials.json
 * (hermes-agent agent/anthropic_credentials.py:337-344). */
const char *st_auth_claude_path(void)
{
	static char p[4096];
	char d[3800];
	if (trimmed_env("CLAUDE_CONFIG_DIR", d, sizeof d))
		snprintf(p, sizeof p, "%s/.credentials.json", d);
	else
		snprintf(p, sizeof p, "%s/.claude/.credentials.json", home());
	return p;
}

/* $CODEX_HOME/auth.json or ~/.codex/auth.json (codex-rs/utils/home-dir/
 * src/lib.rs:5-17, login/src/auth/storage.rs:162-164). */
const char *st_auth_codex_path(void)
{
	static char p[4096];
	char d[3800];
	if (trimmed_env("CODEX_HOME", d, sizeof d))
		snprintf(p, sizeof p, "%s/auth.json", d);
	else
		snprintf(p, sizeof p, "%s/.codex/auth.json", home());
	return p;
}

/* 0 read, 1 absent, -1 error. */
static int read_file(const char *path, st_buf *out)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		if (errno == ENOENT || errno == ENOTDIR)
			return 1;
		st_seterr("auth: %s: %s", path, strerror(errno));
		return -1;
	}
	char tmp[4096];
	for (;;) {
		ssize_t r = read(fd, tmp, sizeof tmp);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0) {
			st_seterr("auth: %s: %s", path, strerror(errno));
			close(fd);
			return -1;
		}
		if (!r)
			break;
		if (out->n + (size_t)r > MAX_STORE) {
			st_seterr("auth: %s: larger than %u bytes", path, MAX_STORE);
			close(fd);
			return -1;
		}
		st_buf_put(out, tmp, (size_t)r);
	}
	close(fd);
	if (!out->p)
		st_buf_put(out, "", 0);
	return 0;
}

/* Parse a store file; *root NULL when the file is absent. */
static int load_json(const char *path, st_arena *a, st_buf *data, st_json **root)
{
	*root = NULL;
	int r = read_file(path, data);
	if (r)
		return r < 0 ? -1 : 0;
	st_json *v = st_json_parse(a, data->p, data->n);
	if (!v) {
		st_seterr("auth: %s: %s", path, st_errmsg());
		return -1;
	}
	if (v->type != ST_JSON_OBJECT) {
		st_seterr("auth: %s: not a JSON object", path);
		return -1;
	}
	*root = v;
	return 0;
}

/* ---- JWT ---- */

st_json *st_jwt_claims(st_arena *a, const char *jwt)
{
	if (!jwt)
		return NULL;
	const char *d1 = strchr(jwt, '.');
	const char *d2 = d1 ? strchr(d1 + 1, '.') : NULL;
	if (!d2 || strchr(d2 + 1, '.'))
		return NULL;
	size_t n = (size_t)(d2 - d1 - 1);
	while (n && d1[n] == '=')
		n--;
	/* base64url without padding (codex-rs/login/src/token_data.rs:128-140) */
	size_t pn = (n + 3) / 4 * 4;
	char *s = st_xmalloc(pn + 1);
	for (size_t i = 0; i < n; i++) {
		char c = d1[1 + i];
		s[i] = c == '-' ? '+' : c == '_' ? '/' : c;
	}
	for (size_t i = n; i < pn; i++)
		s[i] = '=';
	uint8_t *out = st_xmalloc(st_b64_decoded_max(pn) + 1);
	long len = st_b64_decode(s, pn, out);
	free(s);
	st_json *v = NULL;
	if (len > 0) {
		char *text = st_arena_strndup(a, (const char *)out, (size_t)len);
		v = st_json_parse(a, text, (size_t)len);
		if (v && v->type != ST_JSON_OBJECT)
			v = NULL;
	}
	free(out);
	return v;
}

/* claims["https://api.openai.com/auth"].chatgpt_account_id
 * (codex-rs/login/src/token_data.rs:72-99). */
static const char *chatgpt_account_id(st_json *claims)
{
	return st_json_get_str(st_json_get(claims, "https://api.openai.com/auth"), "chatgpt_account_id");
}

static int64_t jwt_exp_ms(st_json *claims)
{
	int64_t exp;
	if (st_json_get_int(claims, "exp", &exp) < 0 || exp <= 0)
		return 0;
	return exp * 1000;
}

/* ---- sources ---- */

typedef struct {
	st_cred *v;
	size_t n, cap;
} cred_list;

static st_cred *push(cred_list *l, const char *provider, const char *kind, const char *token,
		     const char *source)
{
	if (l->n == l->cap) {
		l->cap = l->cap ? l->cap * 2 : 4;
		l->v = st_xrealloc(l->v, l->cap * sizeof *l->v);
	}
	st_cred *c = &l->v[l->n++];
	memset(c, 0, sizeof *c);
	snprintf(c->provider, sizeof c->provider, "%s", provider);
	snprintf(c->kind, sizeof c->kind, "%s", kind);
	c->token = dup0(token);
	c->source = dup0(source);
	c->account_id = dup0("");
	c->refresh = dup0("");
	return c;
}

static void set_str(char **dst, const char *v)
{
	free(*dst);
	*dst = dup0(v);
}

static int read_sting(const char *provider, cred_list *l)
{
	st_arena *a = st_arena_new(0);
	st_buf data = {0};
	st_json *root;
	int rc = load_json(st_auth_sting_path(), a, &data, &root);
	st_json *arr = st_json_get(root, provider);
	if (rc == 0 && arr && arr->type != ST_JSON_ARRAY && arr->type != ST_JSON_NULL) {
		st_seterr("auth: %s: %s is not an array", st_auth_sting_path(), provider);
		rc = -1;
	}
	if (rc == 0 && arr && arr->type == ST_JSON_ARRAY) {
		int i = 0;
		for (st_json *e = arr->child; e; e = e->next, i++) {
			const char *access = st_json_get_str(e, "access");
			if (!access || !*access)
				continue;
			const char *kind = st_json_get_str(e, "kind");
			char src[32];
			snprintf(src, sizeof src, "sting#%d", i);
			st_cred *c = push(l, provider, kind && *kind ? kind : "oauth", access, src);
			const char *refresh = st_json_get_str(e, "refresh");
			const char *acct = st_json_get_str(e, "account_id");
			if (refresh)
				set_str(&c->refresh, refresh);
			if (acct)
				set_str(&c->account_id, acct);
			int64_t exp;
			if (st_json_get_int(e, "expires", &exp) == 0 && exp > 0)
				c->expires_ms = exp;
		}
	}
	st_buf_free(&data);
	st_arena_free(a);
	return rc;
}

/* {"claudeAiOauth":{accessToken, refreshToken, expiresAt (ms), ...}}
 * (hermes-agent agent/anthropic_credentials.py:226-235, 441-447). */
static int read_claude(cred_list *l)
{
	st_arena *a = st_arena_new(0);
	st_buf data = {0};
	st_json *root;
	int rc = load_json(st_auth_claude_path(), a, &data, &root);
	st_json *o = st_json_get(root, "claudeAiOauth");
	const char *access = st_json_get_str(o, "accessToken");
	if (rc == 0 && access && *access) {
		st_cred *c = push(l, "anthropic", "oauth", access, "claude-code");
		const char *refresh = st_json_get_str(o, "refreshToken");
		if (refresh)
			set_str(&c->refresh, refresh);
		int64_t exp;
		if (st_json_get_int(o, "expiresAt", &exp) == 0 && exp > 0)
			c->expires_ms = exp;
	}
	st_buf_free(&data);
	st_arena_free(a);
	return rc;
}

/* AuthDotJson {OPENAI_API_KEY, tokens{id_token, access_token, refresh_token,
 * account_id}, last_refresh} (codex-rs/login/src/auth/storage.rs:47-73,
 * login/src/token_data.rs:10-25). */
static int read_codex(cred_list *l)
{
	st_arena *a = st_arena_new(0);
	st_buf data = {0};
	st_json *root;
	int rc = load_json(st_auth_codex_path(), a, &data, &root);
	st_json *t = st_json_get(root, "tokens");
	const char *access = st_json_get_str(t, "access_token");
	const char *key = st_json_get_str(root, "OPENAI_API_KEY");
	if (rc == 0 && access && *access) {
		st_cred *c = push(l, "openai", "oauth", access, "codex");
		const char *refresh = st_json_get_str(t, "refresh_token");
		if (refresh)
			set_str(&c->refresh, refresh);
		st_json *claims = st_jwt_claims(a, access);
		const char *acct = st_json_get_str(t, "account_id");
		if (!acct || !*acct) /* codex-rs/login/src/auth/manager.rs:886-891 */
			acct = chatgpt_account_id(st_jwt_claims(a, st_json_get_str(t, "id_token")));
		if (!acct || !*acct)
			acct = chatgpt_account_id(claims);
		if (acct)
			set_str(&c->account_id, acct);
		c->expires_ms = jwt_exp_ms(claims);
	} else if (rc == 0 && key && *key) {
		push(l, "openai", "api_key", key, "codex");
	}
	st_buf_free(&data);
	st_arena_free(a);
	return rc;
}

int st_auth_sources(const char *provider, st_cred **out, size_t *n)
{
	*out = NULL;
	*n = 0;
	bool openai = !strcmp(provider, "openai");
	if (!openai && strcmp(provider, "anthropic")) {
		st_seterr("auth: unknown provider \"%s\"", provider);
		return -1;
	}
	cred_list l = {0};
	static const char *const names[2][2] = {{"STING_ANTHROPIC_API_KEY", "ANTHROPIC_API_KEY"},
						{"STING_OPENAI_API_KEY", "OPENAI_API_KEY"}};
	for (int i = 0; i < 2; i++) {
		char buf[4096];
		const char *v = trimmed_env(names[openai][i], buf, sizeof buf);
		if (v) {
			char src[64];
			snprintf(src, sizeof src, "env:%s", names[openai][i]);
			push(&l, provider, "api_key", v, src);
			explicit_bzero(buf, sizeof buf);
			break;
		}
	}
	if (read_sting(provider, &l) < 0 || (openai ? read_codex(&l) : read_claude(&l)) < 0) {
		st_creds_free(l.v, l.n);
		return -1;
	}
	*out = l.v;
	*n = l.n;
	return 0;
}

/* ---- atomic JSON patching ---- */

static st_json *member(st_arena *a, st_json *obj, const char *key)
{
	st_json *m = st_json_get(obj, key);
	if (m)
		return m;
	m = st_arena_alloc(a, sizeof *m);
	m->key = st_arena_strndup(a, key, strlen(key));
	m->key_n = strlen(key);
	st_json **tail = &obj->child;
	while (*tail)
		tail = &(*tail)->next;
	*tail = m;
	obj->n++;
	return m;
}

static void set_json_str(st_arena *a, st_json *obj, const char *key, const char *v)
{
	st_json *m = member(a, obj, key);
	st_json *keep_next = m->next;
	const char *k = m->key;
	size_t kn = m->key_n;
	memset(m, 0, sizeof *m);
	m->next = keep_next, m->key = k, m->key_n = kn;
	m->type = ST_JSON_STRING;
	m->s = st_arena_strndup(a, v, strlen(v));
	m->n = strlen(v);
}

static void set_json_int(st_arena *a, st_json *obj, const char *key, int64_t v)
{
	st_json *m = member(a, obj, key);
	st_json *keep_next = m->next;
	const char *k = m->key;
	size_t kn = m->key_n;
	memset(m, 0, sizeof *m);
	m->next = keep_next, m->key = k, m->key_n = kn;
	m->type = ST_JSON_NUMBER;
	char tmp[24];
	snprintf(tmp, sizeof tmp, "%lld", (long long)v);
	m->s = st_arena_strndup(a, tmp, strlen(tmp));
	m->n = strlen(tmp);
	m->is_int = true;
	m->i = v;
}

/* An object member that must be an object (created when absent/null). */
static st_json *object_member(st_arena *a, st_json *obj, const char *key)
{
	st_json *m = member(a, obj, key);
	if (m->type == ST_JSON_NULL) {
		m->type = ST_JSON_OBJECT;
		m->child = NULL;
		m->n = 0;
	}
	return m->type == ST_JSON_OBJECT ? m : NULL;
}

/* temp file in the same directory, same mode, fsync, rename, fsync dir */
static int write_atomic(const char *path, const char *data, size_t n, mode_t mode)
{
	char tmp[4200];
	const char *slash = strrchr(path, '/');
	size_t dl = slash ? (size_t)(slash - path) : 0;
	snprintf(tmp, sizeof tmp, "%.*s%s.%s.XXXXXX", (int)dl, path, slash ? "/" : "", slash ? slash + 1 : path);
	int fd = mkostemp(tmp, O_CLOEXEC);
	if (fd < 0) {
		st_seterr("auth: create temp file for %s: %s", path, strerror(errno));
		return -1;
	}
	int rc = fchmod(fd, mode);
	size_t off = 0;
	while (rc == 0 && off < n) {
		ssize_t w = write(fd, data + off, n - off);
		if (w < 0 && errno == EINTR)
			continue;
		if (w < 0)
			rc = -1;
		else
			off += (size_t)w;
	}
	if (rc == 0)
		rc = fsync(fd);
	if (close(fd) < 0)
		rc = -1;
	if (rc == 0)
		rc = rename(tmp, path);
	if (rc < 0) {
		st_seterr("auth: write %s: %s", path, strerror(errno));
		unlink(tmp);
		return -1;
	}
	char dir[4200];
	snprintf(dir, sizeof dir, "%.*s", slash ? (int)(dl ? dl : 1) : 1, slash ? path : ".");
	int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dfd >= 0) {
		fsync(dfd);
		close(dfd);
	}
	return 0;
}

/* Rewrite the JSON object in path through fn, keeping every member fn does
 * not touch (and their order). Indented files stay indented (two spaces, as
 * codex-rs serde_json::to_string_pretty); a trailing newline is kept. */
static int patch_file(const char *path, int (*fn)(st_arena *a, st_json *root, void *ud), void *ud)
{
	st_arena *a = st_arena_new(0);
	st_buf data = {0}, out = {0};
	st_json *root;
	int rc = load_json(path, a, &data, &root);
	struct stat sb;
	if (rc == 0 && !root) {
		st_seterr("auth: %s disappeared", path);
		rc = -1;
	}
	if (rc == 0 && stat(path, &sb) < 0) {
		st_seterr("auth: %s: %s", path, strerror(errno));
		rc = -1;
	}
	if (rc == 0)
		rc = fn(a, root, ud);
	if (rc == 0) {
		if (memmem(data.p, data.n, "\n ", 2))
			st_json_write_pretty(&out, root, "  ");
		else
			st_json_write(&out, root);
		if (data.n && data.p[data.n - 1] == '\n')
			st_buf_putc(&out, '\n');
		rc = write_atomic(path, out.p, out.n, sb.st_mode & 07777);
	}
	explicit_bzero(data.p, data.n);
	explicit_bzero(out.p, out.n);
	st_buf_free(&data);
	st_buf_free(&out);
	st_arena_free(a);
	return rc;
}

/* ---- token endpoint ---- */

typedef struct {
	char *access, *refresh, *id_token;
	int64_t expires_in;
	char *account_uuid, *email;
} token_resp;

static void token_resp_clear(token_resp *t)
{
	free(t->access);
	free(t->refresh);
	free(t->id_token);
	free(t->account_uuid);
	free(t->email);
	memset(t, 0, sizeof *t);
}

typedef void (*token_cb)(void *ud, const token_resp *t, const char *err);

typedef struct {
	st_http *http;
	int status;
	st_buf body;
	token_cb cb;
	void *ud;
} token_req;

static void tok_head(void *ud, const st_http_response *r)
{
	token_req *t = ud;
	t->status = r->status;
}

static void tok_body(void *ud, const char *p, size_t n)
{
	token_req *t = ud;
	if (t->body.n + n <= (1u << 20))
		st_buf_put(&t->body, p, n);
}

static char *opt_dup(const char *s)
{
	return s && *s ? st_xstrndup(s, strlen(s)) : NULL;
}

static void tok_done(void *ud, const char *err, st_http_stage stage)
{
	token_req *t = ud;
	token_resp tr = {0};
	char msg[256] = "";
	st_arena *a = st_arena_new(0);
	st_json *v = err ? NULL : st_json_parse(a, t->body.p ? t->body.p : "", t->body.n);
	if (err) {
		snprintf(msg, sizeof msg, "auth: token request: %s", err);
	} else if (t->status / 100 != 2) {
		/* The body is never shown (it may echo secrets); only the error code
		 * (auth/oauth.go TokenError). */
		st_json *e = st_json_get(v, "error");
		const char *code = st_json_str(e);
		if (!code && e) {
			code = st_json_get_str(e, "code");
			if (!code)
				code = st_json_get_str(e, "type");
		}
		if (code)
			snprintf(msg, sizeof msg, "auth: token endpoint returned %d (%.64s)", t->status, code);
		else
			snprintf(msg, sizeof msg, "auth: token endpoint returned %d", t->status);
	} else if (!st_json_get_str(v, "access_token") || !*st_json_get_str(v, "access_token")) {
		snprintf(msg, sizeof msg, "auth: token endpoint returned no access_token");
	} else {
		/* anthropic.kdl:22-30; codex-rs/login/src/auth/manager.rs:1710-1715 */
		tr.access = opt_dup(st_json_get_str(v, "access_token"));
		tr.refresh = opt_dup(st_json_get_str(v, "refresh_token"));
		tr.id_token = opt_dup(st_json_get_str(v, "id_token"));
		st_json_get_int(v, "expires_in", &tr.expires_in);
		st_json *acct = st_json_get(v, "account");
		tr.account_uuid = opt_dup(st_json_get_str(acct, "uuid"));
		tr.email = opt_dup(st_json_get_str(acct, "email_address"));
	}
	explicit_bzero(t->body.p, t->body.n);
	st_buf_free(&t->body);
	st_arena_free(a);
	token_cb cb = t->cb;
	void *cud = t->ud;
	free(t);
	cb(cud, msg[0] ? NULL : &tr, msg[0] ? msg : NULL);
	token_resp_clear(&tr);
}

static token_req *post_token(st_loop *l, const char *url, const char *headers, const char *body, token_cb cb,
			     void *ud)
{
	token_req *t = st_xcalloc(1, sizeof *t);
	t->cb = cb;
	t->ud = ud;
	st_http_request rq = {.method = "POST", .url = url, .headers = headers, .body = body,
			      .body_n = strlen(body), .idle_timeout_ns = 30LL * 1000000000};
	st_http_handler h = {.ud = t, .on_head = tok_head, .on_body = tok_body, .on_done = tok_done};
	t->http = st_http_start(l, &rq, &h);
	if (!t->http) {
		free(t);
		return NULL;
	}
	return t;
}

static void cancel_token(token_req *t)
{
	if (!t)
		return;
	st_http_cancel(t->http);
	explicit_bzero(t->body.p, t->body.n);
	st_buf_free(&t->body);
	free(t);
}

static void jw_kv(st_jw *w, const char *k, const char *v)
{
	st_jw_key(w, k);
	st_jw_cstr(w, v);
}

/* ---- refresh (single flight per source) ---- */

typedef struct flight flight;
struct st_auth_op {
	st_auth_op *next;
	flight *f;
	st_auth_cb cb;
	void *ud;
};
struct flight {
	flight *next;
	st_loop *loop;
	st_cred cred;
	token_req *req;
	st_auth_op *waiters;
};
static flight *flights;

static void unlink_flight(flight *f)
{
	for (flight **p = &flights; *p; p = &(*p)->next)
		if (*p == f) {
			*p = f->next;
			return;
		}
}

typedef struct {
	const st_cred *fresh;
	const token_resp *tr;
	int idx;
	const char *now_rfc3339;
} wb_ctx;

static int wb_claude(st_arena *a, st_json *root, void *ud)
{
	wb_ctx *c = ud;
	st_json *o = object_member(a, root, "claudeAiOauth");
	if (!o) {
		st_seterr("auth: claudeAiOauth is not an object");
		return -1;
	}
	set_json_str(a, o, "accessToken", c->fresh->token);
	set_json_str(a, o, "refreshToken", c->fresh->refresh);
	if (c->fresh->expires_ms)
		set_json_int(a, o, "expiresAt", c->fresh->expires_ms); /* epoch ms */
	return 0;
}

/* codex-rs/login/src/auth/manager.rs:1599-1623 (persist_tokens): replace
 * the tokens that came back, stamp last_refresh. */
static int wb_codex(st_arena *a, st_json *root, void *ud)
{
	wb_ctx *c = ud;
	st_json *t = object_member(a, root, "tokens");
	if (!t) {
		st_seterr("auth: tokens is not an object");
		return -1;
	}
	if (c->tr->id_token)
		set_json_str(a, t, "id_token", c->tr->id_token);
	set_json_str(a, t, "access_token", c->fresh->token);
	set_json_str(a, t, "refresh_token", c->fresh->refresh);
	set_json_str(a, root, "last_refresh", c->now_rfc3339);
	return 0;
}

static int wb_sting(st_arena *a, st_json *root, void *ud)
{
	wb_ctx *c = ud;
	st_json *arr = st_json_get(root, c->fresh->provider);
	st_json *e = arr && arr->type == ST_JSON_ARRAY ? arr->child : NULL;
	for (int i = 0; e && i < c->idx; i++)
		e = e->next;
	if (!e || e->type != ST_JSON_OBJECT) {
		st_seterr("auth: %s changed while refreshing", st_auth_sting_path());
		return -1;
	}
	set_json_str(a, e, "access", c->fresh->token);
	set_json_str(a, e, "refresh", c->fresh->refresh);
	if (c->fresh->expires_ms)
		set_json_int(a, e, "expires", c->fresh->expires_ms);
	return 0;
}

/* Go time.RFC3339Nano in UTC: fractional seconds without trailing zeros. */
static void rfc3339_now(char *out, size_t n)
{
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	struct tm tm;
	gmtime_r(&ts.tv_sec, &tm);
	char frac[16] = "";
	if (ts.tv_nsec) {
		snprintf(frac, sizeof frac, ".%09ld", ts.tv_nsec);
		size_t l = strlen(frac);
		while (l > 1 && frac[l - 1] == '0')
			frac[--l] = '\0';
	}
	snprintf(out, n, "%04d-%02d-%02dT%02d:%02d:%02d%sZ", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
		 tm.tm_hour, tm.tm_min, tm.tm_sec, frac);
}

static int write_back(const st_cred *old, const st_cred *fresh, const token_resp *tr)
{
	char ts[64];
	rfc3339_now(ts, sizeof ts);
	wb_ctx c = {fresh, tr, 0, ts};
	if (!strcmp(old->source, "claude-code"))
		return patch_file(st_auth_claude_path(), wb_claude, &c);
	if (!strcmp(old->source, "codex"))
		return patch_file(st_auth_codex_path(), wb_codex, &c);
	if (!strncmp(old->source, "sting#", 6)) {
		c.idx = atoi(old->source + 6);
		return patch_file(st_auth_sting_path(), wb_sting, &c);
	}
	st_seterr("auth: cannot write back to source \"%s\"", old->source);
	return -1;
}

static void deliver(flight *f, const st_cred *fresh, const char *err)
{
	unlink_flight(f);
	st_auth_op *w = f->waiters;
	f->waiters = NULL;
	while (w) {
		st_auth_op *next = w->next;
		w->f = NULL;
		if (w->cb)
			w->cb(w->ud, fresh, err);
		free(w);
		w = next;
	}
	st_cred_clear(&f->cred);
	free(f);
}

static void refreshed(void *ud, const token_resp *tr, const char *err)
{
	flight *f = ud;
	f->req = NULL;
	char msg[512];
	if (err) {
		snprintf(msg, sizeof msg, "refresh %s credential from %s: %s", f->cred.provider, f->cred.source, err);
		deliver(f, NULL, msg);
		return;
	}
	st_cred fresh;
	st_cred_copy(&fresh, &f->cred);
	set_str(&fresh.token, tr->access);
	if (tr->refresh)
		set_str(&fresh.refresh, tr->refresh);
	fresh.expires_ms = tr->expires_in > 0 ? now_ms() + tr->expires_in * 1000 : 0;
	if (!strcmp(fresh.provider, "openai")) {
		st_arena *a = st_arena_new(0);
		int64_t exp = jwt_exp_ms(st_jwt_claims(a, tr->access));
		if (exp)
			fresh.expires_ms = exp;
		const char *id = chatgpt_account_id(st_jwt_claims(a, tr->id_token));
		if (id && *id && !*fresh.account_id)
			set_str(&fresh.account_id, id);
		st_arena_free(a);
	}
	if (write_back(&f->cred, &fresh, tr) < 0) {
		snprintf(msg, sizeof msg, "%s", st_errmsg());
		deliver(f, NULL, msg);
	} else {
		deliver(f, &fresh, NULL);
	}
	st_cred_clear(&fresh);
}

static void fail_async(st_loop *l, void *ud)
{
	flight *f = ud;
	char msg[512];
	snprintf(msg, sizeof msg, "%s", f->cred.token); /* token field reused for the message */
	deliver(f, NULL, msg);
}

st_auth_op *st_auth_refresh(st_loop *l, const st_cred *c, st_auth_cb cb, void *ud)
{
	st_auth_op *op = st_xcalloc(1, sizeof *op);
	op->cb = cb;
	op->ud = ud;
	for (flight *f = flights; f; f = f->next)
		if (!strcmp(f->cred.source, c->source) && !strcmp(f->cred.provider, c->provider)) {
			op->f = f;
			op->next = f->waiters;
			f->waiters = op;
			return op;
		}
	flight *f = st_xcalloc(1, sizeof *f);
	f->loop = l;
	st_cred_copy(&f->cred, c);
	f->next = flights;
	flights = f;
	op->f = f;
	f->waiters = op;
	const char *err = NULL;
	char ebuf[300];
	if (!st_cred_oauth(c) || !c->refresh || !*c->refresh) {
		snprintf(ebuf, sizeof ebuf, "auth: %s token from %s is expired and has no refresh token; log in again",
			 c->provider, c->source);
		err = ebuf;
	} else {
		st_buf hdr = {0}, body = {0};
		st_jw w;
		st_jw_init(&w, &body);
		st_jw_obj(&w);
		if (!strcmp(c->provider, "anthropic")) {
			/* oh-my-pi packages/ai/src/registry/engine/refresh.ts:76-82 (JSON per
			 * anthropic.kdl:36), headers anthropic.kdl:38-41. */
			jw_kv(&w, "grant_type", "refresh_token");
			jw_kv(&w, "client_id", ANTHROPIC_CLIENT_ID);
			jw_kv(&w, "refresh_token", c->refresh);
			st_buf_puts(&hdr, "Content-Type: application/json\r\nAccept: application/json\r\n"
					  "anthropic-beta: " ANTHROPIC_REFRESH_BETA "\r\nUser-Agent: " ANTHROPIC_REFRESH_UA
					  "\r\n");
		} else {
			/* codex-rs/login/src/oauth/client.rs:80-88, 108-110 and
			 * auth/manager.rs:1638: JSON of a BTreeMap (sorted keys). */
			jw_kv(&w, "client_id", OPENAI_CLIENT_ID);
			jw_kv(&w, "grant_type", "refresh_token");
			jw_kv(&w, "refresh_token", c->refresh);
			st_buf_puts(&hdr, "Content-Type: application/json\r\nAccept: application/json\r\n");
		}
		st_jw_end_obj(&w);
		f->req = post_token(l, token_url(c->provider), hdr.p, body.p, refreshed, f);
		explicit_bzero(body.p, body.n);
		st_buf_free(&body);
		st_buf_free(&hdr);
		if (!f->req) {
			snprintf(ebuf, sizeof ebuf, "refresh %s credential: %s", c->provider, st_errmsg());
			err = ebuf;
		}
	}
	if (err) {
		/* Deliver asynchronously: callers never see cb before this returns. */
		set_str(&f->cred.token, err);
		st_loop_defer(l, fail_async, f);
	}
	return op;
}

void st_auth_cancel(st_auth_op *op)
{
	if (!op)
		return;
	flight *f = op->f;
	if (!f) { /* being delivered: just silence it */
		op->cb = NULL;
		return;
	}
	for (st_auth_op **p = &f->waiters; *p; p = &(*p)->next)
		if (*p == op) {
			*p = op->next;
			break;
		}
	free(op);
	if (!f->waiters && f->req) {
		cancel_token(f->req);
		unlink_flight(f);
		st_cred_clear(&f->cred);
		free(f);
	}
}

/* ---- sting login claude|codex ---- */

typedef struct {
	const char *provider, *authorize, *client_id, *redirect, *path, *scopes, *extra;
	int port;
	size_t verifier_len;
	bool hex_state, exchange_json;
} login_spec;

/* Anthropic: oh-my-pi anthropic.kdl:6-34; verifier = base64url(96 random
 * bytes) (packages/ai/src/registry/oauth/pkce.ts:5-18); state = 16 random
 * bytes hex (registry/oauth/callback-server.ts:213-221); code=true after the
 * standard params (registry/engine/oauth-code.ts:147-158); JSON exchange.
 * OpenAI: codex-rs/login/src/server.rs:586-618 (authorize params),
 * login/src/oauth/pkce.rs:14-28 (64-byte verifier), oauth/authorization.rs:
 * 44-48 (32-byte base64url state), server.rs:816 (form exchange). */
static const login_spec specs[2] = {
	{"anthropic", ANTHROPIC_AUTHORIZE_URL, ANTHROPIC_CLIENT_ID, ANTHROPIC_REDIRECT, "/callback", ANTHROPIC_SCOPES,
	 "code=true", ANTHROPIC_PORT, 96, true, true},
	{"openai", OPENAI_AUTHORIZE_URL, OPENAI_CLIENT_ID, OPENAI_REDIRECT, "/auth/callback", OPENAI_SCOPES,
	 "id_token_add_organizations=true&codex_cli_simplified_flow=true&originator=" CODEX_ORIGINATOR, OPENAI_PORT,
	 64, false, false},
};

static void b64url(st_buf *b, const uint8_t *p, size_t n)
{
	size_t start = b->n;
	st_b64_encode(b, p, n);
	while (b->n > start && b->p[b->n - 1] == '=')
		b->n--;
	b->p[b->n] = '\0';
	for (size_t i = start; i < b->n; i++)
		b->p[i] = b->p[i] == '+' ? '-' : b->p[i] == '/' ? '_' : b->p[i];
}

static void randbytes(uint8_t *p, size_t n)
{
	size_t got = 0;
	while (got < n) {
		ssize_t r = getrandom(p + got, n - got, 0);
		if (r < 0)
			st_die("getrandom failed");
		got += (size_t)r;
	}
}

/* Go url.QueryEscape: unreserved kept, space as '+', the rest %XX. */
static void query_escape(st_buf *b, const char *s)
{
	static const char hex[] = "0123456789ABCDEF";
	for (; *s; s++) {
		unsigned char c = (unsigned char)*s;
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
		    c == '_' || c == '.' || c == '~')
			st_buf_putc(b, (char)c);
		else if (c == ' ')
			st_buf_putc(b, '+');
		else {
			char e[3] = {'%', hex[c >> 4], hex[c & 15]};
			st_buf_put(b, e, 3);
		}
	}
}

static int hexval(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

/* Value of key in a query string (percent/plus decoded) into out. */
static bool query_get(const char *q, const char *key, char *out, size_t n)
{
	size_t kl = strlen(key);
	while (q && *q) {
		const char *amp = strchr(q, '&');
		size_t l = amp ? (size_t)(amp - q) : strlen(q);
		if (l > kl && !strncmp(q, key, kl) && q[kl] == '=') {
			size_t o = 0;
			for (size_t i = kl + 1; i < l && o + 1 < n; i++) {
				char c = q[i];
				if (c == '+')
					c = ' ';
				else if (c == '%' && i + 2 < l + 1 && hexval(q[i + 1]) >= 0 && hexval(q[i + 2]) >= 0) {
					c = (char)(hexval(q[i + 1]) * 16 + hexval(q[i + 2]));
					i += 2;
				}
				out[o++] = c;
			}
			out[o] = '\0';
			return true;
		}
		q = amp ? amp + 1 : NULL;
	}
	return false;
}

typedef struct {
	st_loop *loop;
	const login_spec *spec;
	char verifier[160], state[64];
	int lfd;
	int cfd;
	char creq[8192];
	size_t creq_n;
	char line[8192];
	size_t line_n;
	bool exchanging;
	int rc;
} login_ctx;

typedef struct {
	const login_spec *spec;
	const token_resp *tr;
	int idx;
	st_buf *acct_json;
	char account_id[256];
	int64_t expires;
} store_ctx;

static int store_account(st_arena *a, st_json *root, void *ud)
{
	store_ctx *s = ud;
	st_json *arr = member(a, root, s->spec->provider);
	if (arr->type == ST_JSON_NULL) {
		arr->type = ST_JSON_ARRAY;
		arr->child = NULL;
		arr->n = 0;
	}
	if (arr->type != ST_JSON_ARRAY) {
		st_seterr("auth: %s: %s is not an array", st_auth_sting_path(), s->spec->provider);
		return -1;
	}
	st_json *v = st_json_parse(a, st_arena_strndup(a, s->acct_json->p, s->acct_json->n), s->acct_json->n);
	if (!v)
		return -1;
	/* add, or replace the entry with the same account id (auth/login.go
	 * storeAccount) */
	st_json **slot = &arr->child;
	int i = 0;
	for (; *slot; slot = &(*slot)->next, i++) {
		const char *id = st_json_get_str(*slot, "account_id");
		if (s->account_id[0] && id && !strcmp(id, s->account_id))
			break;
	}
	if (*slot) {
		v->next = (*slot)->next;
	} else {
		arr->n++;
	}
	*slot = v;
	s->idx = i;
	return 0;
}

static void login_finish(login_ctx *c, int rc)
{
	c->rc = rc;
	st_loop_stop(c->loop);
}

static void exchanged(void *ud, const token_resp *tr, const char *err)
{
	login_ctx *c = ud;
	if (err) {
		fprintf(stderr, "sting login: exchange: %s\n", err);
		login_finish(c, 1);
		return;
	}
	store_ctx s = {.spec = c->spec, .tr = tr};
	int64_t expires = tr->expires_in > 0 ? now_ms() + tr->expires_in * 1000 : 0;
	const char *acct = tr->account_uuid, *email = tr->email;
	st_arena *a = st_arena_new(0);
	if (!strcmp(c->spec->provider, "openai")) {
		st_json *idc = st_jwt_claims(a, tr->id_token);
		acct = chatgpt_account_id(idc);
		if (!acct || !*acct)
			acct = chatgpt_account_id(st_jwt_claims(a, tr->access));
		email = st_json_get_str(idc, "email");
		int64_t exp = jwt_exp_ms(st_jwt_claims(a, tr->access));
		if (exp)
			expires = exp;
	}
	snprintf(s.account_id, sizeof s.account_id, "%s", acct ? acct : "");
	/* account fields in auth/auth.go order: kind, access, refresh, expires,
	 * account_id, email (omitempty except kind/access) */
	st_buf js = {0};
	st_jw w;
	st_jw_init(&w, &js);
	st_jw_obj(&w);
	jw_kv(&w, "kind", "oauth");
	jw_kv(&w, "access", tr->access);
	if (tr->refresh)
		jw_kv(&w, "refresh", tr->refresh);
	if (expires) {
		st_jw_key(&w, "expires");
		st_jw_int(&w, expires);
	}
	if (acct && *acct)
		jw_kv(&w, "account_id", acct);
	if (email && *email)
		jw_kv(&w, "email", email);
	st_jw_end_obj(&w);
	s.acct_json = &js;
	const char *path = st_auth_sting_path();
	char dir[4096];
	snprintf(dir, sizeof dir, "%s", path);
	int rc = 0;
	for (char *p = dir + 1; *p; p++) /* mkdir -p, 0700 */
		if (*p == '/') {
			*p = '\0';
			if (mkdir(dir, 0700) < 0 && errno != EEXIST)
				rc = -1;
			*p = '/';
		}
	char *slash = strrchr(dir, '/');
	*slash = '\0';
	if (rc == 0 && access(path, F_OK) < 0)
		rc = write_atomic(path, "{}\n", 3, 0600);
	if (rc == 0)
		rc = patch_file(path, store_account, &s);
	if (rc == 0)
		rc = chmod(path, 0600);
	explicit_bzero(js.p, js.n);
	st_buf_free(&js);
	if (rc < 0) {
		fprintf(stderr, "sting login: %s\n", st_errmsg());
		st_arena_free(a);
		login_finish(c, 1);
		return;
	}
	printf("Logged in to %s%s%s%s; stored as sting#%d in %s\n", c->spec->provider, email && *email ? " (" : "",
	       email && *email ? email : "", email && *email ? ")" : "", s.idx, path);
	st_arena_free(a);
	login_finish(c, 0);
}

static void got_code(login_ctx *c, const char *code, const char *state)
{
	if (c->exchanging)
		return;
	if (!*code) {
		fprintf(stderr, "sting login: no authorization code\n");
		login_finish(c, 1);
		return;
	}
	if (*state && strcmp(state, c->state)) {
		fprintf(stderr, "sting login: state mismatch (possible CSRF); try again\n");
		login_finish(c, 1);
		return;
	}
	c->exchanging = true;
	const login_spec *s = c->spec;
	st_buf body = {0};
	const char *hdr;
	if (s->exchange_json) {
		/* oh-my-pi registry/engine/oauth-code.ts:198-211 + anthropic.kdl:19-20 */
		st_jw w;
		st_jw_init(&w, &body);
		st_jw_obj(&w);
		jw_kv(&w, "grant_type", "authorization_code");
		jw_kv(&w, "client_id", s->client_id);
		jw_kv(&w, "code", code);
		jw_kv(&w, "redirect_uri", s->redirect);
		jw_kv(&w, "code_verifier", c->verifier);
		jw_kv(&w, "state", c->state);
		st_jw_end_obj(&w);
		hdr = "Content-Type: application/json\r\nAccept: application/json\r\n";
	} else {
		/* codex-rs/login/src/oauth/client.rs:62-72 */
		const char *kv[] = {"grant_type", "authorization_code", "client_id", s->client_id, "code", code,
				    "redirect_uri", s->redirect, "code_verifier", c->verifier};
		for (size_t i = 0; i < ST_ARRAY_LEN(kv); i += 2) {
			if (i)
				st_buf_putc(&body, '&');
			query_escape(&body, kv[i]);
			st_buf_putc(&body, '=');
			query_escape(&body, kv[i + 1]);
		}
		hdr = "Content-Type: application/x-www-form-urlencoded\r\nAccept: application/json\r\n";
	}
	if (!post_token(c->loop, token_url(s->provider), hdr, body.p, exchanged, c)) {
		fprintf(stderr, "sting login: %s\n", st_errmsg());
		login_finish(c, 1);
	}
	explicit_bzero(body.p, body.n);
	st_buf_free(&body);
}

/* A pasted redirect URL, "code#state" or bare code (auth/login.go
 * readPasted; oh-my-pi registry/engine/oauth-code.ts:182-186). */
static void pasted(login_ctx *c, char *s)
{
	while (*s == ' ' || *s == '\t')
		s++;
	size_t l = strlen(s);
	while (l && (s[l - 1] == ' ' || s[l - 1] == '\r'))
		s[--l] = '\0';
	if (!l)
		return;
	char code[4096] = "", state[256] = "";
	const char *q = strchr(s, '?');
	if (q && query_get(q + 1, "code", code, sizeof code) && *code) {
		query_get(q + 1, "state", state, sizeof state);
		got_code(c, code, state);
		return;
	}
	char *hash = strchr(s, '#');
	if (hash) {
		*hash = '\0';
		snprintf(state, sizeof state, "%s", hash + 1);
	}
	snprintf(code, sizeof code, "%s", s);
	got_code(c, code, state);
}

static void on_stdin(st_loop *l, int fd, uint32_t ev, void *ud)
{
	login_ctx *c = ud;
	ssize_t r = read(fd, c->line + c->line_n, sizeof c->line - 1 - c->line_n);
	if (r <= 0) {
		st_loop_del_fd(l, fd);
		return;
	}
	c->line_n += (size_t)r;
	c->line[c->line_n] = '\0';
	char *nl;
	while ((nl = strchr(c->line, '\n'))) {
		*nl = '\0';
		pasted(c, c->line);
		size_t rest = c->line_n - (size_t)(nl + 1 - c->line);
		memmove(c->line, nl + 1, rest + 1);
		c->line_n = rest;
	}
	if (c->line_n == sizeof c->line - 1)
		c->line_n = 0;
}

static void reply(int fd, const char *status, const char *msg)
{
	char out[512];
	int n = snprintf(out, sizeof out,
			 "HTTP/1.1 %s\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: %zu\r\n"
			 "Connection: close\r\n\r\n%s",
			 status, strlen(msg), msg);
	ssize_t w = send(fd, out, (size_t)n, MSG_NOSIGNAL);
	(void)w;
}

/* GET <path>?code=&state= on the callback port (auth/login.go serveCallback). */
static void on_client(st_loop *l, int fd, uint32_t ev, void *ud)
{
	login_ctx *c = ud;
	ssize_t r = read(fd, c->creq + c->creq_n, sizeof c->creq - 1 - c->creq_n);
	if (r > 0) {
		c->creq_n += (size_t)r;
		c->creq[c->creq_n] = '\0';
		if (!strstr(c->creq, "\r\n") && c->creq_n < sizeof c->creq - 1)
			return;
	}
	st_loop_del_fd(l, fd);
	c->cfd = -1;
	char method[8] = "", target[8000] = "";
	const char *status = "404 Not Found", *msg = "not found";
	char code[4096] = "", state[256] = "", err[256] = "";
	bool hit = false;
	if (sscanf(c->creq, "%7s %7999s", method, target) == 2 && !strcmp(method, "GET")) {
		char *q = strchr(target, '?');
		if (q)
			*q++ = '\0';
		if (!strcmp(target, c->spec->path)) {
			hit = true;
			status = "200 OK";
			msg = "Sting login complete. You can close this tab.";
			if (q && query_get(q, "error", err, sizeof err) && *err) {
				status = "400 Bad Request";
				msg = "Login failed.";
			}
			if (q) {
				query_get(q, "code", code, sizeof code);
				query_get(q, "state", state, sizeof state);
			}
		}
	}
	reply(fd, status, msg);
	close(fd);
	c->creq_n = 0;
	if (hit && *err) {
		fprintf(stderr, "sting login: authorization failed: %s\n", err);
		login_finish(c, 1);
	} else if (hit) {
		got_code(c, code, state);
	}
}

static void on_listen(st_loop *l, int fd, uint32_t ev, void *ud)
{
	login_ctx *c = ud;
	int cfd = accept4(fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
	if (cfd < 0)
		return;
	if (c->cfd >= 0) { /* one callback at a time */
		close(cfd);
		return;
	}
	c->cfd = cfd;
	c->creq_n = 0;
	st_loop_add_fd(l, cfd, ST_EV_READ, on_client, c);
}

static void login_timeout(st_loop *l, void *ud)
{
	fprintf(stderr, "sting login: timed out after 10 minutes\n");
	login_finish(ud, 1);
}

int cmd_login(int argc, char **argv)
{
	const char *which = argc > 1 ? argv[1] : "";
	const login_spec *spec = NULL;
	if (!strcmp(which, "claude") || !strcmp(which, "anthropic"))
		spec = &specs[0];
	else if (!strcmp(which, "codex") || !strcmp(which, "chatgpt") || !strcmp(which, "openai"))
		spec = &specs[1];
	if (!spec) {
		fprintf(stderr, "usage: sting login claude|codex\n");
		return 2;
	}
	login_ctx *c = st_xcalloc(1, sizeof *c);
	c->spec = spec;
	c->cfd = -1;
	c->rc = 1;
	uint8_t rnd[96];
	st_buf v = {0}, u = {0};
	randbytes(rnd, spec->verifier_len);
	b64url(&v, rnd, spec->verifier_len);
	snprintf(c->verifier, sizeof c->verifier, "%s", v.p);
	uint8_t sum[32];
	if (st_sha256(c->verifier, strlen(c->verifier), sum) < 0) {
		fprintf(stderr, "sting login: %s\n", st_errmsg());
		return 1;
	}
	st_buf_reset(&v);
	b64url(&v, sum, 32); /* challenge */
	randbytes(rnd, spec->hex_state ? 16 : 32);
	if (spec->hex_state) {
		for (int i = 0; i < 16; i++)
			snprintf(c->state + 2 * i, 3, "%02x", rnd[i]);
	} else {
		st_buf sb = {0};
		b64url(&sb, rnd, 32);
		snprintf(c->state, sizeof c->state, "%s", sb.p);
		st_buf_free(&sb);
	}
	/* codex-rs/login/src/oauth/authorization.rs:21-42; oh-my-pi
	 * registry/engine/oauth-code.ts:147-158 */
	st_buf_printf(&u, "%s?client_id=", spec->authorize);
	query_escape(&u, spec->client_id);
	st_buf_puts(&u, "&response_type=code&redirect_uri=");
	query_escape(&u, spec->redirect);
	st_buf_puts(&u, "&scope=");
	query_escape(&u, spec->scopes);
	st_buf_printf(&u, "&code_challenge=%s&code_challenge_method=S256&state=", v.p);
	query_escape(&u, c->state);
	st_buf_printf(&u, "&%s", spec->extra);

	c->loop = st_loop_new();
	c->lfd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	int one = 1;
	setsockopt(c->lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
	struct sockaddr_in sa = {.sin_family = AF_INET, .sin_port = htons((uint16_t)spec->port),
				 .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
	bool listening = bind(c->lfd, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(c->lfd, 4) == 0;
	int lerr = errno;
	printf("Open this URL in a browser and sign in:\n\n  %s\n\n", u.p);
	if (listening) {
		st_loop_add_fd(c->loop, c->lfd, ST_EV_READ, on_listen, c);
	} else {
		printf("(callback port %d unavailable: %s)\n", spec->port, strerror(lerr));
		close(c->lfd);
		c->lfd = -1;
	}
	printf("Waiting for the browser redirect; or paste the final redirect URL or code here and press Enter:\n");
	fflush(stdout);
	st_loop_add_fd(c->loop, 0, ST_EV_READ, on_stdin, c);
	st_loop_timer(c->loop, 600LL * 1000000000, login_timeout, c);
	st_loop_run(c->loop);
	int rc = c->rc;
	st_loop_free(c->loop);
	if (c->lfd >= 0)
		close(c->lfd);
	if (c->cfd >= 0)
		close(c->cfd);
	st_buf_free(&v);
	st_buf_free(&u);
	explicit_bzero(c, sizeof *c);
	free(c);
	return rc;
}
