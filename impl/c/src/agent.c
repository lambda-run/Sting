/* agent.c - the agent actor (spec/protocol.md section 8, agent.h).
 *
 * Same loop, tools, prompts, limits and published events as the Go package
 * agent (worktrees/go/agent): model turn -> schema-validated tool calls ->
 * results, until the model calls done and the judge passes the claim. Five
 * failed verdicts, a model error, or four consecutive tool-less turns end
 * the task as failed; control{cancel} ends it as cancelled.
 *
 * Everything runs on the event loop: the model call, the agent shell
 * (bash inside the RAM sandbox), the judge and the `tokens` meter are
 * callbacks; the actor handler never blocks. Steps between callbacks are
 * scheduled with a zero-delay timer (cancellable, unlike st_loop_defer), so
 * stopping the actor can always tear everything down.
 */
#include "sting/agent.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#if !defined(__APPLE__)
#include <linux/openat2.h>
#endif
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "sting/fs.h"
#include "sting/signals.h"
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cmd.h"
#include "sting/json.h"
#include "sting/http.h"
#include "sting/judge.h"
#include "sting/llm.h"
#include "sting/loop.h"
#include "sting/rt.h"
#include "sting/sandbox.h"
#include "sting/shell.h"

extern char **environ;

#define MAX_NUDGES 3          /* consecutive tool-less turns tolerated */
#define MAX_RETRIES 3         /* retryable model errors per call */
#define RETRY_BASE_NS 500000000LL
#define DEFAULT_LINES 2000    /* read limit */
#define METER_PERIOD_NS 1000000000LL
/* Evidence bounds (bytes); with the judge's diff (32 KiB) and content
 * (128 KiB) caps a bundle stays under about 230 KiB. */
#define EVIDENCE_CLAIM (8 << 10)       /* each of done.summary and done.evidence */
#define EVIDENCE_POST_EDIT (16 << 10)  /* commands after the last edit */
#define EVIDENCE_COMMAND (2 << 10)     /* one command's output */
#define EVIDENCE_TRANSCRIPT (24 << 10) /* the whole transcript */
#define EVIDENCE_ENTRY (2 << 10)       /* one transcript entry's output */
#define EVIDENCE_CHANGES 200           /* change-list entries */
#define HALF_CAP (ST_AGENT_OUTPUT_CAP / 2)
#define MAX_FILE (256u << 20) /* read/edit refuse larger files */

/* Harness credentials never passed to agent shells. */
static const char *const secret_env[] = {"STING_ANTHROPIC_API_KEY", "ANTHROPIC_API_KEY",
					 "STING_OPENAI_API_KEY", "OPENAI_API_KEY",
					 "STING_AUTH_BRIDGE_TOKEN", "STING_AUTH_GATEWAY_TOKEN"};

static st_str S(const char *s)
{
	return (st_str){(char *)s, s ? strlen(s) : 0};
}

static char *xdup(const char *s)
{
	return s ? st_xstrndup(s, strlen(s)) : NULL;
}

static bool str_is(st_str s, const char *lit)
{
	return s.n == strlen(lit) && !memcmp(s.p, lit, s.n);
}

/* ================================================================ tools */

#define T(lit) {(char *)(lit), sizeof(lit) - 1}

static const st_tool_spec tool_specs[] = {
	{T("bash"),
	 T("Run a command in your persistent bash shell (cwd, variables and functions persist between calls). "
	   "stdin is /dev/null; stdout and stderr are merged; output is capped at 64 KiB (head and tail kept). "
	   "Use it to inspect, build, test and verify. The call fails with status cancelled after timeout_s and the shell is restarted."),
	 T("{\"type\":\"object\",\"properties\":{"
	   "\"cmd\":{\"type\":\"string\",\"minLength\":1,\"description\":\"bash command line\"},"
	   "\"timeout_s\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":1800,\"description\":\"seconds before the command is killed (default: the timeout the system prompt states)\"}"
	   "},\"required\":[\"cmd\"],\"additionalProperties\":false}")},
	{T("read"),
	 T("Read a text file with line numbers (cat -n style). Paths are relative to the project root or absolute inside it."),
	 T("{\"type\":\"object\",\"properties\":{"
	   "\"path\":{\"type\":\"string\",\"minLength\":1},"
	   "\"offset\":{\"type\":\"integer\",\"minimum\":1,\"description\":\"first line to show, 1-based (default 1)\"},"
	   "\"limit\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":100000,\"description\":\"number of lines (default 2000)\"}"
	   "},\"required\":[\"path\"],\"additionalProperties\":false}")},
	{T("write"),
	 T("Create or overwrite a file with exactly content (parent directories are created). Prefer edit for changes to existing files."),
	 T("{\"type\":\"object\",\"properties\":{"
	   "\"path\":{\"type\":\"string\",\"minLength\":1},"
	   "\"content\":{\"type\":\"string\"}"
	   "},\"required\":[\"path\",\"content\"],\"additionalProperties\":false}")},
	{T("edit"),
	 T("Replace exactly one occurrence of old with new in a file. Zero or several occurrences is an error: include enough surrounding lines in old to make it unique."),
	 T("{\"type\":\"object\",\"properties\":{"
	   "\"path\":{\"type\":\"string\",\"minLength\":1},"
	   "\"old\":{\"type\":\"string\",\"minLength\":1},"
	   "\"new\":{\"type\":\"string\"}"
	   "},\"required\":[\"path\",\"old\",\"new\"],\"additionalProperties\":false}")},
	{T("done"),
	 T("Claim the task is complete. This does not end the task: an independent judge checks your diff for placeholders, enumerates the requirements "
	   "of the task and of the docstrings/comments of the code you touched, and checks each requirement and claim against the evidence. A failed verdict comes back as this tool's result; fix every listed problem and call done again."),
	 T("{\"type\":\"object\",\"properties\":{"
	   "\"summary\":{\"type\":\"string\",\"minLength\":1,\"description\":\"what was done, as checkable claims\"},"
	   "\"evidence\":{\"type\":\"string\",\"minLength\":1,\"description\":\"one line per requirement (from the task and from the docstrings/comments of the touched code): requirement -> check command -> result (exit status/output); then the build/tests run after your last edit with their exit statuses; then, for any defective verifier check, \\\"check <id> is defective because …\\\" with the command output that proves it\"}"
	   "},\"required\":[\"summary\",\"evidence\"],\"additionalProperties\":false}")},
};

const st_tool_spec *st_agent_tools(size_t *n)
{
	*n = ST_ARRAY_LEN(tool_specs);
	return tool_specs;
}

/* ---- JSON Schema subset: object, string, integer, boolean; properties,
 * required, additionalProperties, enum, minLength, minimum, maximum ---- */

static size_t utf8_len(const char *s, size_t n)
{
	size_t c = 0;
	for (size_t i = 0; i < n; i++)
		c += ((unsigned char)s[i] & 0xc0) != 0x80;
	return c;
}

static int key_cmp(const void *a, const void *b)
{
	return strcmp((*(st_json *const *)a)->key, (*(st_json *const *)b)->key);
}

static void schema_fail(st_buf *errs, const char *at, const char *fmt, ...) ST_PRINTF(3, 4);
static void schema_fail(st_buf *errs, const char *at, const char *fmt, ...)
{
	if (errs->n)
		st_buf_puts(errs, "; ");
	st_buf_puts(errs, at);
	st_buf_puts(errs, ": ");
	char m[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(m, sizeof m, fmt, ap);
	va_end(ap);
	st_buf_puts(errs, m);
}

static void schema_check(const st_json *s, const char *path, const st_json *v, st_buf *errs)
{
	const char *at = path[0] ? path : "arguments";
	const char *type = st_json_get_str(s, "type");
	if (!type)
		type = "";
	int64_t lim;
	if (!strcmp(type, "object")) {
		if (v->type != ST_JSON_OBJECT) {
			schema_fail(errs, at, "must be an object");
			return;
		}
		const st_json *req = st_json_get(s, "required");
		for (const st_json *r = req ? req->child : NULL; r; r = r->next)
			if (!st_json_get(v, r->s))
				schema_fail(errs, at, "missing required property \"%s\"", r->s);
		const st_json **keys = st_xcalloc(v->n ? v->n : 1, sizeof *keys);
		size_t nk = 0;
		for (const st_json *m = v->child; m; m = m->next)
			keys[nk++] = m;
		qsort(keys, nk, sizeof *keys, key_cmp);
		const st_json *props = st_json_get(s, "properties");
		const st_json *addl = st_json_get(s, "additionalProperties");
		for (size_t i = 0; i < nk; i++) {
			const st_json *p = st_json_get(props, keys[i]->key);
			if (!p) {
				if (addl && addl->type == ST_JSON_FALSE)
					schema_fail(errs, at, "unknown property \"%s\"", keys[i]->key);
				continue;
			}
			st_buf sub = {0};
			if (path[0]) {
				st_buf_puts(&sub, path);
				st_buf_putc(&sub, '.');
			}
			st_buf_puts(&sub, keys[i]->key);
			schema_check(p, sub.p, keys[i], errs);
			st_buf_free(&sub);
		}
		free(keys);
	} else if (!strcmp(type, "string")) {
		if (v->type != ST_JSON_STRING) {
			schema_fail(errs, at, "must be a string");
			return;
		}
		if (!st_json_get_int(s, "minLength", &lim) && (int64_t)utf8_len(v->s, v->n) < lim)
			schema_fail(errs, at, "must be at least %lld characters", (long long)lim);
		const st_json *en = st_json_get(s, "enum");
		if (en && en->n) {
			bool ok = false;
			st_buf list = {0};
			for (const st_json *e = en->child; e; e = e->next) {
				ok |= e->n == v->n && !memcmp(e->s, v->s, v->n);
				if (list.n)
					st_buf_puts(&list, ", ");
				st_buf_puts(&list, e->s);
			}
			if (!ok)
				schema_fail(errs, at, "must be one of %s", list.p);
			st_buf_free(&list);
		}
	} else if (!strcmp(type, "integer")) {
		if (v->type != ST_JSON_NUMBER) {
			schema_fail(errs, at, "must be an integer");
			return;
		}
		if (!v->is_int) {
			schema_fail(errs, at, "must be an integer, got %.*s", (int)v->n, v->s);
			return;
		}
		if (!st_json_get_int(s, "minimum", &lim) && v->i < lim)
			schema_fail(errs, at, "must be >= %lld", (long long)lim);
		if (!st_json_get_int(s, "maximum", &lim) && v->i > lim)
			schema_fail(errs, at, "must be <= %lld", (long long)lim);
	} else if (!strcmp(type, "boolean")) {
		if (v->type != ST_JSON_TRUE && v->type != ST_JSON_FALSE)
			schema_fail(errs, at, "must be a boolean");
	} else {
		schema_fail(errs, at, "schema type \"%s\" is not supported", type);
	}
}

int st_agent_validate(const char *tool, const char *args, size_t n)
{
	const st_tool_spec *spec = NULL;
	for (size_t i = 0; i < ST_ARRAY_LEN(tool_specs); i++)
		if (!strcmp(tool_specs[i].name.p, tool))
			spec = &tool_specs[i];
	if (!spec) {
		st_seterr("unknown tool \"%s\" (available: bash, read, write, edit, done)", tool);
		return -1;
	}
	st_arena *a = st_arena_new(4096);
	st_json *schema = st_json_parse(a, spec->schema.p, spec->schema.n);
	if (!schema)
		st_die("agent: tool %s schema: %s", tool, st_errmsg());
	st_json *v = st_json_parse(a, args, n);
	if (!v) {
		st_seterr("arguments are not JSON: %s", st_errmsg());
		st_arena_free(a);
		return -1;
	}
	st_buf errs = {0};
	schema_check(schema, "", v, &errs);
	st_arena_free(a);
	if (errs.n) {
		st_seterr("%s", errs.p);
		st_buf_free(&errs);
		return -1;
	}
	return 0;
}

/* ================================================================ meter */

/* Provider-confirmed usage of every agent and judge call on one actor
 * system; a TokenRate sample every second while calls run, plus one when
 * the last call ends. */
struct meter {
	st_system *sys;
	st_loop *loop;
	int refs, active;
	int64_t total_in, total_out, last_in, last_out, last_tick;
	uint64_t timer;
	struct meter *next;
};

static struct meter *meters;

static struct meter *meter_get(st_system *sys)
{
	for (struct meter *m = meters; m; m = m->next) {
		if (m->sys == sys) {
			m->refs++;
			return m;
		}
	}
	struct meter *m = st_xcalloc(1, sizeof *m);
	m->sys = sys;
	m->loop = st_system_loop(sys);
	m->refs = 1;
	m->next = meters;
	meters = m;
	return m;
}

static void meter_put(struct meter *m)
{
	if (--m->refs > 0)
		return;
	if (m->timer)
		st_loop_cancel_timer(m->loop, m->timer);
	for (struct meter **p = &meters; *p; p = &(*p)->next) {
		if (*p == m) {
			*p = m->next;
			break;
		}
	}
	free(m);
}

static void meter_sample(struct meter *m)
{
	int64_t now = st_mono_ns();
	int64_t ms = (now - m->last_tick) / 1000000;
	if (ms <= 0)
		ms = 1;
	st_token_rate r = {
		.window_ms = ms,
		.in_milli_ps = (m->total_in - m->last_in) * 1000000 / ms,
		.out_milli_ps = (m->total_out - m->last_out) * 1000000 / ms,
		.total_in = m->total_in,
		.total_out = m->total_out,
		.active_calls = m->active,
	};
	m->last_tick = now;
	m->last_in = m->total_in;
	m->last_out = m->total_out;
	st_publish(m->sys, st_envelope_new((st_address){S("tokens"), 0}, (st_address){0}, NULL,
					   ST_KIND_TOKEN_RATE, &r));
}

static void meter_tick(st_loop *l, void *ud)
{
	struct meter *m = ud;
	m->timer = 0;
	meter_sample(m);
	if (m->active > 0)
		m->timer = st_loop_timer(l, METER_PERIOD_NS, meter_tick, m);
}

static void meter_begin(struct meter *m)
{
	if (m->active++ > 0)
		return;
	m->last_tick = st_mono_ns();
	m->last_in = m->total_in;
	m->last_out = m->total_out;
	m->timer = st_loop_timer(m->loop, METER_PERIOD_NS, meter_tick, m);
}

/* A call abandoned while the actor stops: no sample (the system may be
 * shutting down). */
static void meter_abort(struct meter *m)
{
	if (--m->active > 0)
		return;
	if (m->timer)
		st_loop_cancel_timer(m->loop, m->timer);
	m->timer = 0;
}

static void meter_end(struct meter *m, const st_usage *u)
{
	if (u) {
		m->total_in += u->input_tokens + u->cache_read_tokens + u->cache_write_tokens;
		m->total_out += u->output_tokens;
	}
	if (--m->active > 0)
		return;
	if (m->timer)
		st_loop_cancel_timer(m->loop, m->timer);
	m->timer = 0;
	meter_sample(m);
}

/* ============================================================ workspace */

struct touched {
	char *rel;
	char *data; /* NULL: absent before the first change */
	size_t n;
};

/* Where tools act: a sandbox (or the real directory), a root fd confining
 * file tools to the project, and the agent shell. */
struct ws {
	st_sandbox *sb;
	st_rt *rt;    /* where sb came from (NULL without a sandbox) */
	bool own_rt;  /* rt was started for this workspace alone */
	char *name;   /* the agent, as registered for /commit */
	st_shell *sh;
	bool ready;   /* startup barrier seen */
	st_root root;   /* the project as the sandbox sees it (host fd or guest sb) */
	char *dir;    /* project path (inside and outside the sandbox) */
	char *view;   /* host path of the sandbox's view of dir */
	char *cwd;    /* the shell's last cwd */
	struct touched *t; /* no sandbox: originals of files the tools changed */
	size_t nt;
};

#if defined(__APPLE__)
/* The strict primitive (spec/fs-beneath.md) has no O_PATH: the descriptor
 * users below only need a real handle for *at calls, fstat and further
 * descent. Its NOFOLLOW_ANY rejects every symlink component. */
#define ST_ROOT_DIR_FLAGS (O_RDONLY | O_DIRECTORY | O_CLOEXEC)
#define ST_BENEATH_DIR (O_RDONLY | O_DIRECTORY)
#define ST_BENEATH_STAT O_RDONLY
#else
#define ST_ROOT_DIR_FLAGS (O_PATH | O_DIRECTORY | O_CLOEXEC)
#define ST_BENEATH_DIR (O_PATH | O_DIRECTORY)
#define ST_BENEATH_STAT O_PATH
#endif

static int open_beneath(int root, const char *rel, int flags, mode_t mode)
{
#if defined(__APPLE__)
	return st_fs_open_beneath(root, (st_str){(char *)rel, strlen(rel)}, flags, (uint32_t)mode);
#else
	struct open_how how = {.flags = (uint64_t)(flags | O_CLOEXEC), .mode = mode,
			       .resolve = RESOLVE_BENEATH | RESOLVE_NO_MAGICLINKS};
	return (int)syscall(SYS_openat2, root, rel, &how, sizeof how);
#endif
}

/* Up to MAX_FILE bytes of a regular file below root: 1 read, 0 not a
 * regular file or absent, -1 error (errno). A guest root reads via an exec. */
static int read_rel(st_root root, const char *rel, st_buf *out, size_t cap)
{
	if (root.gsb) {
		if (st_sandbox_guest_read(root.gsb, rel, out, cap) < 0)
			return errno == ENOENT || errno == ELOOP ? 0 : -1;
		st_buf got = {0};
		if (st_sandbox_guest_stat(root.gsb, rel, &got) == 0 && got.p &&
		    strncmp(got.p, "regular", 7) == 0) {
			free(got.p);
			return 1;
		}
		free(got.p);
		return 0;
	}
	int fd = open_beneath(root.fd, rel, O_RDONLY | O_NOFOLLOW | O_NONBLOCK, 0);
	if (fd < 0)
		return errno == ENOENT || errno == ELOOP ? 0 : -1;
	struct stat st;
	if (fstat(fd, &st) < 0) {
		int e = errno;
		close(fd);
		errno = e;
		return -1;
	}
	if (!S_ISREG(st.st_mode)) {
		close(fd);
		errno = 0;
		return 0;
	}
	st_buf_reset(out);
	st_buf_put(out, "", 0);
	char buf[65536];
	while (out->n < cap) {
		size_t want = cap - out->n < sizeof buf ? cap - out->n : sizeof buf;
		ssize_t r = read(fd, buf, want);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0) {
			int e = errno;
			close(fd);
			errno = e;
			return -1;
		}
		if (r == 0)
			break;
		st_buf_put(out, buf, (size_t)r);
	}
	close(fd);
	return 1;
}

static void remember(struct ws *w, const char *rel)
{
	if (w->sb)
		return;
	for (size_t i = 0; i < w->nt; i++)
		if (!strcmp(w->t[i].rel, rel))
			return;
	st_buf b = {0};
	int r = read_rel(w->root, rel, &b, MAX_FILE);
	w->t = st_xrealloc(w->t, (w->nt + 1) * sizeof *w->t);
	w->t[w->nt++] = (struct touched){xdup(rel), r == 1 ? (b.p ? b.p : xdup("")) : NULL,
					 r == 1 ? b.n : 0};
	if (r != 1)
		st_buf_free(&b);
}

static int touched_cmp(const void *a, const void *b)
{
	return strcmp(((const struct touched *)a)->rel, ((const struct touched *)b)->rel);
}

/* The change list: the sandbox's upper layer, or (without a sandbox) the
 * files the file tools changed; both with ignored changes marked. */
static int ws_diff(struct ws *w, st_change **out, size_t *n)
{
	if (w->sb)
		return st_sandbox_diff(w->sb, out, n);
	qsort(w->t, w->nt, sizeof *w->t, touched_cmp);
	st_change *v = st_xcalloc(w->nt ? w->nt : 1, sizeof *v);
	size_t k = 0;
	st_buf now = {0};
	for (size_t i = 0; i < w->nt; i++) {
		int r = read_rel(w->root, w->t[i].rel, &now, MAX_FILE);
		const char *op = NULL;
		if (r != 1 && w->t[i].data)
			op = "delete";
		else if (r == 1 && !w->t[i].data)
			op = "add";
		else if (r == 1 && (now.n != w->t[i].n || memcmp(now.p, w->t[i].data, now.n)))
			op = "modify";
		if (op)
			v[k++] = (st_change){{xdup(w->t[i].rel), strlen(w->t[i].rel)}, S(op),
					     strcmp(op, "delete") ? (int64_t)now.n : 0, false};
	}
	st_buf_free(&now);
	st_mark_ignored(w->dir, v, k, NULL);
	*out = v;
	*n = k;
	return 0;
}

struct ws_read {
	struct ws *w;
	st_root lower; /* sandbox: the project below the overlay */
};

/* st_judge_read_fn: the content before the agent (the lower layer, or the
 * remembered original without a sandbox) or now. */
static int ws_read(void *ud, const char *path, bool old, st_buf *out)
{
	struct ws_read *r = ud;
	if (!old)
		return read_rel(r->w->root, path, out, ST_JUDGE_MAX_FILE);
	if (r->w->sb)
		return read_rel(r->lower, path, out, ST_JUDGE_MAX_FILE);
	for (size_t i = 0; i < r->w->nt; i++) {
		const struct touched *t = &r->w->t[i];
		if (strcmp(t->rel, path) != 0)
			continue;
		if (!t->data)
			return 0;
		st_buf_reset(out);
		st_buf_put(out, t->data, t->n);
		return 1;
	}
	return 0;
}

/* The change list the judge sees (ignored changes left out) and what it
 * sees of it (added lines, diff, post-change contents). */
static int ws_changes(struct ws *w, st_change **ch, size_t *n, st_judge_files *files)
{
	if (ws_diff(w, ch, n) < 0)
		return -1;
	size_t kept = 0;
	for (size_t i = 0; i < *n; i++) {
		if ((*ch)[i].ignored)
			free((*ch)[i].path.p);
		else
			(*ch)[kept++] = (*ch)[i];
	}
	*n = kept;
	struct ws_read r = {w, {0, -1}};
	if (w->sb) {
		/* old=true reads the original (the uploaded baseline). With a
		 * guest sandbox the lower layer is the host project dir — the
		 * sandbox's merged view only holds the *current* content, so
		 * reading it back would return post-change bytes and make the
		 * verifier's cache key unstable across claims. */
		r.lower.gsb = NULL;
		r.lower.fd = open(w->dir, ST_ROOT_DIR_FLAGS);
		if (r.lower.fd < 0) {
			st_seterr("%s: %s", w->dir, strerror(errno));
			st_changes_free(*ch, *n);
			return -1;
		}
	}
	int rc = st_judge_collect(files, *ch, *n, ws_read, &r);
	if (r.lower.fd >= 0)
		close(r.lower.fd);
	if (rc < 0)
		st_changes_free(*ch, *n);
	return rc;
}

static bool is_secret(const char *kv)
{
	for (size_t i = 0; i < ST_ARRAY_LEN(secret_env); i++) {
		size_t n = strlen(secret_env[i]);
		if (!strncmp(kv, secret_env[i], n) && kv[n] == '=')
			return true;
	}
	return false;
}

/* st_spawn_fn for agent shells: the environment minus the harness's API keys
 * and auth capabilities, then the sandbox (or posix_spawn on the host). */
static pid_t ws_spawn(void *ud, char *const argv[], char *const envp[], const char *dir,
		      const int *fds, int n_fds, bool setsid_, bool ctty)
{
	struct ws *w = ud;
	size_t n = 0;
	for (char *const *e = envp; *e; e++)
		n++;
	char **env = st_xcalloc(n + 1, sizeof *env);
	size_t k = 0;
	for (char *const *e = envp; *e; e++)
		if (!is_secret(*e))
			env[k++] = *e;
	pid_t pid;
	if (w->sb) {
		pid = st_sandbox_spawn(w->sb, argv, env, dir, fds, n_fds, setsid_, ctty);
		free(env);
		return pid;
	}
	/* Sources first moved above the target range, so placing fds[i] at i
	 * cannot clobber a later source. */
	int moved[16];
	posix_spawn_file_actions_t fa;
	posix_spawnattr_t at;
	posix_spawn_file_actions_init(&fa);
	posix_spawnattr_init(&at);
	int bad = n_fds > (int)ST_ARRAY_LEN(moved);
	for (int i = 0; !bad && i < n_fds; i++) {
		moved[i] = fds[i] >= 0 ? fcntl(fds[i], F_DUPFD_CLOEXEC, n_fds) : -1;
		bad |= fds[i] >= 0 && moved[i] < 0;
	}
	for (int i = 0; !bad && i < n_fds; i++) {
		if (moved[i] >= 0)
			posix_spawn_file_actions_adddup2(&fa, moved[i], i);
		else
			posix_spawn_file_actions_addclose(&fa, i);
	}
	if (dir)
		posix_spawn_file_actions_addchdir_np(&fa, dir);
	sigset_t none;
	sigemptyset(&none);
	posix_spawnattr_setsigmask(&at, &none);
	sigset_t all;
	sigfillset(&all);
	posix_spawnattr_setsigdefault(&at, &all);
	posix_spawnattr_setflags(&at, (short)(POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF |
					      (setsid_ ? POSIX_SPAWN_SETSID : 0)));
	int rc = bad ? EMFILE : posix_spawnp(&pid, argv[0], &fa, &at, argv, env);
	for (int i = 0; i < n_fds && i < (int)ST_ARRAY_LEN(moved); i++)
		if (!bad && moved[i] >= 0)
			close(moved[i]);
	posix_spawn_file_actions_destroy(&fa);
	posix_spawnattr_destroy(&at);
	free(env);
	if (rc) {
		st_seterr("spawn %s: %s", argv[0], strerror(rc));
		return -1;
	}
	return pid;
}

/* st_spawn_fn in a sandbox (ud): the environment minus the API keys. */
static pid_t sb_spawn(void *ud, char *const argv[], char *const envp[], const char *dir, const int *fds,
		      int n_fds, bool setsid_, bool ctty)
{
	size_t n = 0;
	for (char *const *e = envp; *e; e++)
		n++;
	char **env = st_xcalloc(n + 1, sizeof *env);
	size_t k = 0;
	for (char *const *e = envp; *e; e++)
		if (!is_secret(*e))
			env[k++] = *e;
	pid_t pid = st_sandbox_spawn(ud, argv, env, dir, fds, n_fds, setsid_, ctty);
	free(env);
	return pid;
}

void st_agent_shell_opts(st_sandbox *sb, st_shell_opts *o, char ***env)
{
	*o = (st_shell_opts){.pty = false, .dir = st_sandbox_lower(sb), .no_user_rc = true, .spawn = sb_spawn,
			     .spawn_ud = sb};
	*env = NULL;
	if (st_sandbox_is_env(sb)) {
		*env = st_sandbox_environ(sb, "dumb");
		o->env = *env;
		o->bash = "/bin/bash"; /* the env's bash, never a nix:bash on PATH */
	}
}

/* ================================================= specification checks */

/* Go agent/checks.go: the verifier's checks run against the agent's
 * result, each in a fresh pipe shell inside a throwaway sandbox without
 * network. A check that changes project files is invalid and the
 * throwaway is rebuilt, so later checks never see its writes; the agent's
 * own sandbox is only read (its changes are replayed into the throwaway). */

#define CHECK_STDERR "/tmp/.sting-check.stderr" /* the throwaway's private /tmp */
#define CHECK_STDERR_WAIT_NS 5000000000LL

/* ".ddd" with trailing zeros removed, "" for 0 (Go Duration fractions). */
static void frac_digits(char *out, size_t cap, uint64_t f, int digits)
{
	out[0] = '\0';
	if (!f)
		return;
	char d[24];
	snprintf(d, sizeof d, "%0*llu", digits, (unsigned long long)f);
	size_t n = strlen(d);
	while (n && d[n - 1] == '0')
		n--;
	d[n] = '\0';
	snprintf(out, cap, ".%s", d);
}

/* Go time.Duration.String ("20s", "2m0s", "300ms"). */
static void go_duration(char *out, size_t cap, int64_t d)
{
	uint64_t u = d < 0 ? (uint64_t)0 - (uint64_t)d : (uint64_t)d;
	const char *sign = d < 0 ? "-" : "";
	char frac[32];
	if (!u) {
		snprintf(out, cap, "0s");
	} else if (u < 1000) {
		snprintf(out, cap, "%s%lluns", sign, (unsigned long long)u);
	} else if (u < 1000000000ULL) {
		bool micro = u < 1000000;
		uint64_t unit = micro ? 1000 : 1000000;
		frac_digits(frac, sizeof frac, u % unit, micro ? 3 : 6);
		snprintf(out, cap, "%s%llu%s%s", sign, (unsigned long long)(u / unit), frac,
			 micro ? "µs" : "ms");
	} else {
		frac_digits(frac, sizeof frac, u % 1000000000ULL, 9);
		unsigned long long s = u / 1000000000ULL, h = s / 3600, m = s / 60 % 60;
		s %= 60;
		if (h)
			snprintf(out, cap, "%s%lluh%llum%llu%ss", sign, h, m, s, frac);
		else if (m)
			snprintf(out, cap, "%s%llum%llu%ss", sign, m, s, frac);
		else
			snprintf(out, cap, "%s%llu%ss", sign, s, frac);
	}
}

/* A command's output within limit bytes: head and tail, the middle elided
 * and marked, cut on UTF-8 boundaries (Go shell capture). */
struct capture {
	st_buf head;
	char *tail; /* ring of limit - limit/2 bytes */
	size_t tn, start, total, limit;
};

static void cap_init(struct capture *c, size_t limit)
{
	*c = (struct capture){.limit = limit};
	c->tail = st_xmalloc(limit - limit / 2);
}

static void cap_free(struct capture *c)
{
	st_buf_free(&c->head);
	free(c->tail);
	*c = (struct capture){0};
}

static void cap_add(struct capture *c, const char *b, size_t n)
{
	c->total += n;
	size_t hcap = c->limit / 2, tcap = c->limit - hcap;
	if (c->head.n < hcap) {
		size_t k = hcap - c->head.n < n ? hcap - c->head.n : n;
		st_buf_put(&c->head, b, k);
		b += k;
		n -= k;
	}
	while (n) {
		if (c->tn < tcap) {
			size_t k = tcap - c->tn < n ? tcap - c->tn : n;
			memcpy(c->tail + c->tn, b, k);
			c->tn += k;
			b += k;
			n -= k;
			continue;
		}
		if (n >= tcap) {
			memcpy(c->tail, b + n - tcap, tcap);
			c->start = 0;
			return;
		}
		for (size_t i = 0; i < n; i++) {
			c->tail[c->start] = b[i];
			c->start = (c->start + 1) % tcap;
		}
		return;
	}
}

/* utf8.FullRune on p[0..n) (n > 0, p[0] a rune start). */
static bool full_rune(const unsigned char *p, size_t n)
{
	unsigned char c = p[0];
	size_t need = c < 0x80 ? 1 : c >= 0xc2 && c < 0xe0 ? 2 : c >= 0xe0 && c < 0xf0 ? 3 : c >= 0xf0 && c < 0xf5 ? 4 : 1;
	if (n >= need)
		return true;
	unsigned char lo = c == 0xe0 ? 0xa0 : c == 0xf0 ? 0x90 : 0x80;
	unsigned char hi = c == 0xed ? 0x9f : c == 0xf4 ? 0x8f : 0xbf;
	if (n > 1 && (p[1] < lo || p[1] > hi))
		return true;
	if (n > 2 && (p[2] < 0x80 || p[2] > 0xbf))
		return true;
	return false;
}

/* Returns whether the output was cut. */
static bool cap_bytes(const struct capture *c, st_buf *out)
{
	st_buf t = {0};
	st_buf_put(&t, c->tail + c->start, c->tn - c->start);
	st_buf_put(&t, c->tail, c->start);
	const char *h = c->head.p ? c->head.p : "";
	size_t hn = c->head.n;
	if (c->total <= c->limit) {
		st_buf_put(out, h, hn);
		st_buf_put(out, t.p, t.n);
		st_buf_free(&t);
		return false;
	}
	/* cutRuneEnd: drop a trailing incomplete sequence */
	for (size_t i = hn; i > 0 && i + 4 > hn; i--) {
		const unsigned char *p = (const unsigned char *)h + i - 1;
		if ((*p & 0xc0) != 0x80) {
			if (!full_rune(p, hn - (i - 1)))
				hn = i - 1;
			break;
		}
	}
	size_t ts = 0;
	while (ts < t.n && ((unsigned char)t.p[ts] & 0xc0) == 0x80)
		ts++;
	st_buf_put(out, h, hn);
	st_buf_printf(out, "\n[… %zu bytes elided …]\n", c->total - hn - (t.n - ts));
	st_buf_put(out, t.p + ts, t.n - ts);
	st_buf_free(&t);
	return true;
}

/* A sandbox's changes fingerprinted: "op size[ sha256]" per path, sorted. */
struct snap {
	char **path, **val;
	size_t n;
};

static void snap_free(struct snap *s)
{
	for (size_t i = 0; i < s->n; i++) {
		free(s->path[i]);
		free(s->val[i]);
	}
	free(s->path);
	free(s->val);
	*s = (struct snap){0};
}

/* Ignored changes (tool caches a check may leave behind) are not project
 * files and are left out. */
static int snapshot(st_sandbox *sb, st_root root, struct snap *s)
{
	*s = (struct snap){0};
	st_change *ch;
	size_t n;
	if (st_sandbox_diff(sb, &ch, &n) < 0)
		return -1;
	s->path = st_xcalloc(n ? n : 1, sizeof *s->path);
	s->val = st_xcalloc(n ? n : 1, sizeof *s->val);
	st_buf data = {0};
	int rc = 0;
	for (size_t i = 0; i < n && rc == 0; i++) {
		if (ch[i].ignored)
			continue;
		st_buf v = {0};
		st_buf_printf(&v, "%.*s %lld", (int)ch[i].op.n, ch[i].op.p, (long long)ch[i].size);
		int r = read_rel(root, ch[i].path.p, &data, ST_JUDGE_MAX_FILE);
		uint8_t h[32];
		if (r < 0) {
			st_seterr("%s: %s", ch[i].path.p, strerror(errno));
			rc = -1;
		} else if (r == 1 && st_sha256(data.p, data.n, h) < 0) {
			rc = -1;
		} else if (r == 1) {
			st_buf_putc(&v, ' ');
			for (size_t k = 0; k < sizeof h; k++)
				st_buf_printf(&v, "%02x", h[k]);
		}
		s->path[s->n] = st_xstrndup(ch[i].path.p, ch[i].path.n);
		s->val[s->n++] = v.p;
	}
	st_buf_free(&data);
	st_changes_free(ch, n);
	if (rc < 0)
		snap_free(s);
	return rc;
}

static const char *snap_get(const struct snap *s, const char *path)
{
	for (size_t i = 0; i < s->n; i++)
		if (!strcmp(s->path[i], path))
			return s->val[i];
	return NULL;
}

static bool snap_equal(const struct snap *a, const struct snap *b)
{
	if (a->n != b->n)
		return false;
	for (size_t i = 0; i < a->n; i++)
		if (strcmp(a->path[i], b->path[i]) || strcmp(a->val[i], b->val[i]))
			return false;
	return true;
}

static int path_cmp(const void *a, const void *b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* The paths whose fingerprint changed, sorted, at most five named. */
static void changed_paths(st_buf *out, const struct snap *before, const struct snap *after)
{
	const char **p = st_xcalloc(before->n + after->n + 1, sizeof *p);
	size_t n = 0;
	for (size_t i = 0; i < after->n; i++) {
		const char *v = snap_get(before, after->path[i]);
		if (!v || strcmp(v, after->val[i]))
			p[n++] = after->path[i];
	}
	for (size_t i = 0; i < before->n; i++)
		if (!snap_get(after, before->path[i]))
			p[n++] = before->path[i];
	qsort(p, n, sizeof *p, path_cmp);
	for (size_t i = 0; i < n && i < 5; i++) {
		if (i)
			st_buf_puts(out, ", ");
		st_buf_puts(out, p[i]);
	}
	if (n > 5)
		st_buf_printf(out, ", … %zu more", n - 5);
	free(p);
}

enum check_stage { CK_START, CK_CMD, CK_STDERR, CK_OVER };

struct st_check_run {
	st_loop *loop;
	char *dir;
	st_check_sandbox_fn make;
	void *make_ud;
	st_check_tree_fn tree;
	void *tree_ud;
	int64_t timeout, deadline;
	st_check *checks;
	st_check_outcome *runs;
	size_t n, i;
	st_sandbox *tb; /* the throwaway */
	st_root tb_root; /* the project as the throwaway sees it */
	struct snap base;
	st_shell *sh;
	enum check_stage stage;
	struct capture out;
	st_buf err;
	uint64_t timer; /* the current stage's deadline */
	uint64_t next;  /* zero-delay step (shells are not freed in their callbacks) */
	char budget_s[32]; /* the budget as Go prints it */
	st_check_run_cb cb;
	void *ud;
};

static void set_note(st_check_outcome *o, const char *fmt, ...) ST_PRINTF(2, 3);
static void set_note(st_check_outcome *o, const char *fmt, ...)
{
	st_buf b = {0};
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);
	st_buf_grow(&b, (size_t)n + 1);
	va_start(ap, fmt);
	vsnprintf(b.p, (size_t)n + 1, fmt, ap);
	va_end(ap);
	free(o->note);
	o->note = b.p;
}

static void throwaway_free(struct st_check_run *r)
{
	if (r->tb_root.fd >= 0)
		close(r->tb_root.fd);
	r->tb_root = (st_root){0, -1};
	st_sandbox_free(r->tb);
	r->tb = NULL;
	snap_free(&r->base);
}

/* A sandbox over the project made into the tree to test, and the
 * fingerprint of its changes. */
static int throwaway(struct st_check_run *r)
{
	if (r->make) {
		r->tb = r->make(r->make_ud);
	} else {
		st_sandbox_opts o = {.no_net = true};
		r->tb = st_sandbox_new(r->dir, &o);
	}
	if (!r->tb)
		return -1;
	char view[PATH_MAX + 64];
	if (st_sandbox_is_guest(r->tb))
		snprintf(view, sizeof view, "%s", st_sandbox_view(r->tb));
	else
		snprintf(view, sizeof view, "/proc/%d/root%s", (int)st_sandbox_init_pid(r->tb),
			 st_sandbox_lower(r->tb));
	r->tb_root.gsb = r->tb;
	r->tb_root.fd = st_sandbox_is_guest(r->tb) ? -1 : open(view, ST_ROOT_DIR_FLAGS);
	if (r->tb_root.fd < 0 && !st_sandbox_is_guest(r->tb)) {
		st_seterr("%s: %s", view, strerror(errno));
		throwaway_free(r);
		return -1;
	}
	if ((r->tree && r->tree(r->tree_ud, r->tb_root, view) < 0) ||
	    snapshot(r->tb, r->tb_root, &r->base) < 0) {
		throwaway_free(r);
		return -1;
	}
	return 0;
}

/* st_spawn_fn for check shells: the environment minus the harness's API
 * keys, with PYTHONDONTWRITEBYTECODE=1, inside the throwaway. */
static pid_t check_spawn(void *ud, char *const argv[], char *const envp[], const char *dir,
			 const int *fds, int n_fds, bool setsid_, bool ctty)
{
	struct st_check_run *r = ud;
	static const char pyc[] = "PYTHONDONTWRITEBYTECODE=";
	size_t n = 0;
	for (char *const *e = envp; *e; e++)
		n++;
	char **env = st_xcalloc(n + 2, sizeof *env);
	size_t k = 0;
	for (char *const *e = envp; *e; e++)
		if (!is_secret(*e) && strncmp(*e, pyc, sizeof pyc - 1) != 0)
			env[k++] = *e;
	env[k] = (char *)"PYTHONDONTWRITEBYTECODE=1";
	pid_t pid = st_sandbox_spawn(r->tb, argv, env, dir, fds, n_fds, setsid_, ctty);
	free(env);
	return pid;
}

static void ck_start(struct st_check_run *r);

static void ck_deliver(struct st_check_run *r)
{
	throwaway_free(r);
	cap_free(&r->out);
	st_buf_free(&r->err);
	free(r->dir);
	st_checks_free(r->checks, r->n);
	st_check_run_cb cb = r->cb;
	void *ud = r->ud;
	st_check_outcome *runs = r->runs;
	size_t n = r->n;
	free(r);
	cb(ud, runs, n);
}

static void ck_take_stdout(struct st_check_run *r)
{
	st_check_outcome *o = &r->runs[r->i];
	st_buf b = {0};
	cap_bytes(&r->out, &b);
	free(o->out);
	o->out = b.p ? b.p : xdup("");
	o->out_n = b.n;
}

/* The current run is over: its shell goes; a check that changed project
 * files is invalid (its output discarded) and the throwaway is rebuilt. */
static void ck_finish(struct st_check_run *r)
{
	if (r->timer)
		st_loop_cancel_timer(r->loop, r->timer);
	if (r->next)
		st_loop_cancel_timer(r->loop, r->next);
	r->timer = r->next = 0;
	r->stage = CK_OVER;
	if (r->sh)
		st_shell_free(r->sh);
	r->sh = NULL;
	st_check_outcome *o = &r->runs[r->i];
	struct snap after;
	int rc = snapshot(r->tb, r->tb_root, &after);
	if (rc == 0 && snap_equal(&after, &r->base)) {
		snap_free(&after);
		r->i++;
		ck_start(r);
		return;
	}
	st_buf paths = {0};
	if (rc < 0)
		st_buf_printf(&paths, "could not list changes: %s", st_errmsg());
	else
		changed_paths(&paths, &r->base, &after);
	st_check_outcome_free(o);
	*o = (st_check_outcome){.status = ST_CHECK_INVALID, .exit = -1};
	set_note(o, "the check changed project files (%s); its result is discarded",
		 paths.p ? paths.p : "");
	st_buf_free(&paths);
	snap_free(&after);
	throwaway_free(r);
	if (throwaway(r) < 0) {
		for (size_t j = r->i + 1; j < r->n; j++)
			set_note(&r->runs[j], "throwaway sandbox: %s", st_errmsg());
		ck_deliver(r);
		return;
	}
	r->i++;
	ck_start(r);
}

static void ck_finish_cb(st_loop *l, void *ud)
{
	struct st_check_run *r = ud;
	r->next = 0;
	ck_finish(r);
}

/* From a shell callback: finish on the next loop turn. */
static void ck_later(struct st_check_run *r)
{
	r->stage = CK_OVER;
	if (r->timer)
		st_loop_cancel_timer(r->loop, r->timer);
	r->timer = 0;
	if (!r->next)
		r->next = st_loop_timer(r->loop, 0, ck_finish_cb, r);
}

static void ck_timer(st_loop *l, void *ud)
{
	struct st_check_run *r = ud;
	r->timer = 0;
	st_check_outcome *o = &r->runs[r->i];
	if (r->stage == CK_START || r->stage == CK_CMD) {
		ck_take_stdout(r);
		if (st_mono_ns() >= r->deadline) {
			set_note(o, "stopped: the %s budget for all checks was used up", r->budget_s);
		} else {
			char d[64];
			go_duration(d, sizeof d, r->timeout);
			o->status = ST_CHECK_FAIL;
			set_note(o, "timed out after %s", d);
		}
	}
	ck_finish(r);
}

static void ck_output(void *ud, const char *data, size_t n)
{
	struct st_check_run *r = ud;
	if (r->stage == CK_CMD) {
		cap_add(&r->out, data, n);
	} else if (r->stage == CK_STDERR) {
		size_t room = ST_AGENT_CHECK_STDERR_CAP + 256 - r->err.n;
		st_buf_put(&r->err, data, n < room ? n : room);
	}
}

static void ck_done(void *ud, const st_shell_state *st)
{
	struct st_check_run *r = ud;
	const st_check *c = &r->checks[r->i];
	st_check_outcome *o = &r->runs[r->i];
	if (r->stage == CK_START) {
		/* A subshell, so `exit` ends the check rather than the shell; the
		 * newline ends a trailing comment in the command; stderr goes to
		 * a file so stdout can be compared on its own. */
		st_buf cmd = {0};
		st_buf_printf(&cmd, "( %s\n) 2>" CHECK_STDERR, c->command);
		r->stage = CK_CMD;
		int rc = st_shell_run(r->sh, cmd.p);
		st_buf_free(&cmd);
		if (rc < 0) {
			set_note(o, "check shell: %s", st_errmsg());
			ck_later(r);
		}
		return;
	}
	if (r->stage == CK_CMD) {
		ck_take_stdout(r);
		o->exit = st->status;
		char note[256];
		o->status = st_judge_compare(c, o->exit, o->out, o->out_n, r->out.total > r->out.limit,
					     note, sizeof note);
		if (note[0])
			set_note(o, "%s", note);
		if (r->timer)
			st_loop_cancel_timer(r->loop, r->timer);
		r->timer = 0;
		int64_t left = r->deadline - st_mono_ns();
		char head[64];
		snprintf(head, sizeof head, "head -c %d " CHECK_STDERR, ST_AGENT_CHECK_STDERR_CAP);
		r->stage = CK_STDERR;
		if (left <= 0 || st_shell_run(r->sh, head) < 0) {
			ck_later(r);
			return;
		}
		r->timer = st_loop_timer(r->loop, left < CHECK_STDERR_WAIT_NS ? left : CHECK_STDERR_WAIT_NS,
					 ck_timer, r);
		return;
	}
	if (r->stage == CK_STDERR) {
		free(o->err);
		o->err = st_xstrndup(r->err.p ? r->err.p : "", r->err.n);
		o->err_n = r->err.n;
		ck_later(r);
	}
}

static void ck_exit(void *ud, int status)
{
	struct st_check_run *r = ud;
	if (r->stage == CK_START || r->stage == CK_CMD) {
		ck_take_stdout(r);
		set_note(&r->runs[r->i], "check shell: shell: exited");
	}
	if (r->stage != CK_OVER)
		ck_later(r);
}

/* Start run i (or, past the budget, mark the rest not run). */
static void ck_start(struct st_check_run *r)
{
	if (r->i >= r->n) {
		ck_deliver(r);
		return;
	}
	int64_t left = r->deadline - st_mono_ns();
	if (left <= 0) {
		for (size_t j = r->i; j < r->n; j++)
			set_note(&r->runs[j], "the %s budget for all checks was used up", r->budget_s);
		ck_deliver(r);
		return;
	}
	cap_free(&r->out);
	cap_init(&r->out, ST_AGENT_CHECK_OUTPUT_CAP);
	st_buf_reset(&r->err);
	r->stage = CK_START;
	st_shell_opts o;
	char **env;
	st_agent_shell_opts(r->tb, &o, &env);
	o.dir = r->dir;
	o.spawn = check_spawn;
	o.spawn_ud = r;
	o.ud = r;
	o.on_output = ck_output;
	o.on_done = ck_done;
	o.on_exit = ck_exit;
	r->sh = st_shell_start(r->loop, &o);
	st_rt_strv_free(env);
	if (!r->sh) {
		set_note(&r->runs[r->i], "check shell: %s", st_errmsg());
		ck_finish(r);
		return;
	}
	r->timer = st_loop_timer(r->loop, left < r->timeout ? left : r->timeout, ck_timer, r);
}

static void ck_begin(st_loop *l, void *ud)
{
	struct st_check_run *r = ud;
	r->next = 0;
	if (!r->n) {
		ck_deliver(r);
		return;
	}
	if (throwaway(r) < 0) {
		for (size_t j = 0; j < r->n; j++)
			set_note(&r->runs[j], "throwaway sandbox: %s", st_errmsg());
		ck_deliver(r);
		return;
	}
	ck_start(r);
}

st_check_run *st_agent_run_checks(st_loop *loop, const char *dir, const st_check *checks, size_t n,
				  st_check_sandbox_fn make, void *make_ud, st_check_tree_fn tree,
				  void *tree_ud, int64_t timeout_ns, int64_t budget_ns, st_check_run_cb cb,
				  void *ud)
{
	struct st_check_run *r = st_xcalloc(1, sizeof *r);
	r->loop = loop;
	r->dir = xdup(dir);
	r->make = make;
	r->make_ud = make_ud;
	r->tree = tree;
	r->tree_ud = tree_ud;
	r->timeout = timeout_ns;
	r->deadline = st_mono_ns() + budget_ns;
	go_duration(r->budget_s, sizeof r->budget_s, budget_ns);
	r->tb_root = (st_root){0, -1};
	r->stage = CK_OVER;
	r->n = n;
	r->checks = st_xcalloc(n ? n : 1, sizeof *r->checks);
	r->runs = st_xcalloc(n ? n : 1, sizeof *r->runs);
	for (size_t i = 0; i < n; i++) {
		st_check_copy(&r->checks[i], &checks[i]);
		r->runs[i] = (st_check_outcome){.status = ST_CHECK_NOT_RUN, .exit = -1};
	}
	r->cb = cb;
	r->ud = ud;
	r->next = st_loop_timer(loop, 0, ck_begin, r);
	return r;
}

void st_check_run_cancel(st_check_run *r)
{
	if (!r)
		return;
	if (r->timer)
		st_loop_cancel_timer(r->loop, r->timer);
	if (r->next)
		st_loop_cancel_timer(r->loop, r->next);
	if (r->sh)
		st_shell_free(r->sh);
	throwaway_free(r);
	cap_free(&r->out);
	st_buf_free(&r->err);
	st_checks_free(r->checks, r->n);
	for (size_t i = 0; i < r->n; i++)
		st_check_outcome_free(&r->runs[i]);
	free(r->runs);
	free(r->dir);
	free(r);
}

/* ---- the trees the checks run on ---- */

/* Post-change tree with the agent's sandbox: its changes replayed. */
static int tree_apply(void *ud, st_root root, const char *view)
{
	if (root.gsb)
		/* The throwaway is a guest sandbox: the ws view path is a guest
		 * path — applying to it as a host dest writes nothing. Fetch each
		 * change over the wire and write it into the throwaway. */
		return st_sandbox_apply_to(ud, root.gsb) < 0 ? -1 : 0;
	return st_sandbox_apply(ud, NULL, 0, view) < 0 ? -1 : 0;
}

/* Pre-change tree without the agent's sandbox: the remembered original of
 * every file the file tools changed written back (files they created
 * removed); changes made through bash cannot be undone. */
static int tree_restore(void *ud, st_root root, const char *view)
{
	const struct ws *w = ud;
	for (size_t i = 0; i < w->nt; i++) {
		const struct touched *t = &w->t[i];
		int rc;
		if (!t->data) {
			const char *slash = strrchr(t->rel, '/');
			int dir = root.gsb ? -2 : root.fd;
			if (slash) {
				char *parent = st_xstrndup(t->rel, (size_t)(slash - t->rel));
				dir = root.gsb ? -2 : open_beneath(root.fd, parent, ST_BENEATH_DIR, 0);
				free(parent);
			}
			const char *base = slash ? slash + 1 : t->rel;
			rc = root.gsb ? st_sandbox_guest_rm(root.gsb, t->rel) < 0 ? -1 : 0
				: (dir < 0 ? -1 : unlinkat(dir, base, 0));
			if (!root.gsb) {
				if (rc < 0 && errno == EISDIR)
					rc = unlinkat(dir, base, AT_REMOVEDIR);
				if (rc < 0 && errno == ENOENT)
					rc = 0;
				int e = errno;
				if (dir >= 0 && dir != root.fd)
					close(dir);
				errno = e;
			} else if (rc < 0 && errno == ENOENT)
				rc = 0;
		} else {
			int fd = root.gsb ? -2 : open_beneath(root.fd, t->rel, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
			if (root.gsb) {
				rc = st_sandbox_guest_write(root.gsb, t->rel, (const uint8_t *)t->data, t->n, 0644) < 0 ? -1 : 0;
			} else {
				rc = fd < 0 ? -1 : 0;
				for (size_t off = 0; rc == 0 && off < t->n;) {
					ssize_t k = write(fd, t->data + off, t->n - off);
					if (k < 0 && errno == EINTR)
						continue;
					if (k < 0)
						rc = -1;
					else
						off += (size_t)k;
				}
				int e = errno;
				if (fd >= 0)
					close(fd);
				errno = e;
			}
		}
		if (rc < 0) {
			st_seterr("restore %s: %s", t->rel, strerror(errno));
			return -1;
		}
	}
	return 0;
}

/* ================================================================ agent */

struct logent {
	int seq;
	char *name, *args, *status, *output;
	size_t output_n;
	char *cmd; /* bash only ("" otherwise) */
	int exit;  /* bash exit status; -1 when it did not complete or not bash */
};

struct pend {
	char *op, *text;
};

struct callctx {
	struct agent *a; /* NULL once the agent gave up on the call */
	st_llm_call *call;
};

enum phase { PH_IDLE, PH_START, PH_WS, PH_TURN, PH_TOOLS, PH_RETRY };

/* A task's verifier checks, and their runs on the pre-change tree, kept
 * while the verifier's input (key: its prompt) is unchanged, so repeated
 * done calls are measured against the same checks and neither the
 * verifier nor the pre-change runs are paid for again. */
struct check_cache {
	bool set;
	st_buf key;
	st_check *checks;
	size_t n;
	st_check_result *bad;
	size_t n_bad;
	st_check_outcome *pre; /* NULL until the pre-change runs completed */
};

static void cache_clear(struct check_cache *c)
{
	st_buf_free(&c->key);
	for (size_t i = 0; c->pre && i < c->n; i++)
		st_check_outcome_free(&c->pre[i]);
	free(c->pre);
	st_checks_free(c->checks, c->n);
	st_check_results_free(c->bad, c->n_bad);
	*c = (struct check_cache){0};
}

struct vjob;

struct run {
	char *op, *model;
	st_buf task; /* every text of the task, "\n\n"-joined */
	char **merged;
	size_t n_merged;
	struct logent *log;
	size_t n_log;
	int failures, nudges, attempt;
	char *claim_summary, *claim_evidence;
	bool cancelled;
	enum phase phase;
	/* the turn in flight */
	struct callctx *llm;
	struct vjob *job; /* the claim being evaluated */
	struct check_cache checks;
	st_arena *turn; /* the turn's tool calls */
	st_part *calls;
	size_t n_calls, next;
	st_part *results;
	size_t n_results;
	const char *end;
	char *end_detail;
	/* the bash call in flight */
	bool bash, bash_waiting;
	uint64_t bash_timer;
	uint64_t retry_timer;
	int bash_timeout;
	st_buf head;      /* first OUTPUT_CAP bytes */
	char *tail;       /* ring of the last HALF_CAP bytes */
	size_t total;
};

struct agent {
	st_actor *self;
	st_system *sys;
	st_loop *loop;
	char *name, *model, *judge_model, *dir; /* judge_model NULL = the task's model */
	bool judge, spec_checks, sandbox, net;
	int64_t size;     /* sandbox tmpfs bytes, 0 = size_pct of MemAvailable */
	int size_pct;
	int64_t max_tokens, bash_timeout, max_failures;
	struct meter *meter;
	struct ws *ws;
	st_config conf;          /* the configuration (own runtime) */
	st_rt *rt;               /* the session's runtime (NULL: own) */
	struct ws *ws_pending;   /* waiting for its sandbox */
	st_rt_req *ws_req;
	st_arena *conv_arena;
	st_message *conv;
	size_t n_conv, cap_conv;
	struct run *cur, *last;
	struct pend *pending;
	size_t n_pending;
	uint64_t kick;
	uint64_t restart; /* pending shell restart timer */
	struct ondemand *ods;
};

/* An on-demand judge call (judge.req). */
struct ondemand {
	struct agent *a;
	struct vjob *j;
	char *op;
	struct ondemand *next;
};

static void step(st_loop *l, void *ud);

static void kick(struct agent *a)
{
	if (!a->kick)
		a->kick = st_loop_timer(a->loop, 0, step, a);
}

static void emit(struct agent *a, const char *op, st_kind k, const void *body)
{
	st_publish(a->sys, st_envelope_new(st_actor_address(a->self), (st_address){0}, op, k, body));
}

static void emit_op(struct agent *a, const char *op, const char *state, const char *detail)
{
	st_op_update u = {S(state), S(detail ? detail : "")};
	emit(a, op, ST_KIND_OP_STATE, &u);
}

static void emit_state(struct agent *a, const char *op, const char *state, const char *detail)
{
	st_agent_state s = {S(a->name), S(state), S(detail ? detail : "")};
	emit(a, op, ST_KIND_AGENT_STATE, &s);
}

static void emit_error(struct agent *a, const char *op, const char *code, const char *msg,
		       bool retryable)
{
	st_error e = {.code = S(code), .message = S(msg), .retryable = retryable};
	emit(a, op, ST_KIND_ERROR, &e);
}

static void emit_judge_error(struct agent *a, const char *op, const char *message, const st_done *done)
{
	st_error error = {.code = S("judge"), .message = S(message)};
	if (done) {
		error.upstream_attempts = done->upstream_attempts;
		error.has_upstream_attempts = done->has_upstream_attempts;
	}
	emit(a, op, ST_KIND_ERROR, &error);
}

/* ---- conversation ---- */

static st_str cstr(struct agent *a, const char *s, size_t n)
{
	return (st_str){st_arena_strndup(a->conv_arena, s ? s : "", n), n};
}

static st_str ccopy(struct agent *a, st_str s)
{
	return cstr(a, s.p, s.n);
}

/* Append parts to the conversation, merging into a trailing user message
 * so roles keep alternating. */
static void append_user(struct agent *a, const st_part *parts, size_t n)
{
	if (!n)
		return;
	st_message *last = a->n_conv ? &a->conv[a->n_conv - 1] : NULL;
	size_t old = last && str_is(last->role, "user") ? last->n_parts : 0;
	st_part *v = st_arena_alloc(a->conv_arena, (old + n) * sizeof *v);
	if (old)
		memcpy(v, last->parts, old * sizeof *v);
	for (size_t i = 0; i < n; i++) {
		const st_part *p = &parts[i];
		v[old + i] = (st_part){ccopy(a, p->type), ccopy(a, p->text), ccopy(a, p->call_id),
				       ccopy(a, p->name), ccopy(a, p->args), ccopy(a, p->status),
				       ccopy(a, p->signature)};
	}
	if (old) {
		last->parts = v;
		last->n_parts = old + n;
		return;
	}
	if (a->n_conv == a->cap_conv) {
		a->cap_conv = a->cap_conv ? a->cap_conv * 2 : 16;
		a->conv = st_xrealloc(a->conv, a->cap_conv * sizeof *a->conv);
	}
	a->conv[a->n_conv++] = (st_message){cstr(a, "user", 4), v, n};
}

static void append_user_text(struct agent *a, const char *text)
{
	st_part p = {.type = S("text"), .text = S(text)};
	append_user(a, &p, 1);
}

static void append_assistant(struct agent *a, const st_message *m)
{
	st_part *v = st_arena_alloc(a->conv_arena, m->n_parts * sizeof *v);
	for (size_t i = 0; i < m->n_parts; i++) {
		const st_part *p = &m->parts[i];
		v[i] = (st_part){ccopy(a, p->type), ccopy(a, p->text), ccopy(a, p->call_id),
				 ccopy(a, p->name), ccopy(a, p->args), ccopy(a, p->status),
				 ccopy(a, p->signature)};
	}
	if (a->n_conv == a->cap_conv) {
		a->cap_conv = a->cap_conv ? a->cap_conv * 2 : 16;
		a->conv = st_xrealloc(a->conv, a->cap_conv * sizeof *a->conv);
	}
	a->conv[a->n_conv++] = (st_message){cstr(a, "assistant", 9), v, m->n_parts};
}

/* ---- system prompt (same text as Go agent/prompt.go) ---- */

static void system_prompt(st_buf *b, const char *dir, bool sandboxed, bool no_net, int64_t bash_timeout)
{
	st_buf_puts(b, "You are a Sting agent: an autonomous software engineer working inside the Sting harness. You complete the task you are given, completely, and you prove it.\n\n# Environment\n");
	st_buf_printf(b, "- Project directory: %s. Relative tool paths resolve against it; the bash shell starts there.\n", dir);
	if (sandboxed)
		st_buf_puts(b, "- You run in a RAM sandbox: an overlay over the project. Everything you write lands in memory as a proposal; the real disk is untouched until a human applies your changes. Write freely inside the project, but do not rely on files outside it persisting.\n");
	else
		st_buf_puts(b, "- You run WITHOUT a sandbox: every write and command takes effect on the real filesystem immediately. Be careful.\n");
	if (no_net)
		st_buf_puts(b, "- You have NO network: package downloads, git fetch/clone and any network access fail. Work with what is installed and present in the project.\n");
	st_buf_puts(b,
		    "- The shell is a persistent non-interactive bash (stdin is /dev/null, TERM=dumb): cwd, variables and functions persist between bash calls. Never start interactive programs (editors, pagers, REPLs, prompts); pass flags such as --yes, -y, --no-pager, or pipe through cat.\n"
		    "- Every tool output is capped at 64 KiB (head and tail kept). Filter large outputs yourself (grep, head, tail, wc).\n");
	st_buf_printf(b,
		      "- bash commands have a timeout (timeout_s, default %lld s, max 1800 s); a timed-out command is killed and the shell restarted.\n",
		      (long long)bash_timeout);
	st_buf_puts(b,
		    "\n"
		    "# Tools\n"
		    "- bash: run commands to explore, build, test and verify.\n"
		    "- read: read a file with line numbers (offset/limit for large files).\n"
		    "- write: create or overwrite a whole file.\n"
		    "- edit: replace exactly one occurrence of a string; include enough context to be unique.\n"
		    "- done: claim completion with a summary and the evidence. Call it only when finished.\n"
		    "\n"
		    "# Rules\n"
		    "1. Do the whole task. Partial work, stubs, placeholders, TODO/FIXME markers, \"not implemented\" paths, fake or hard-coded results, mocked production code and skipped or weakened tests are failures, and the judge detects them mechanically.\n"
		    "2. Read before you change: look at the relevant code and follow its existing conventions.\n"
		    "3. After your last edit, run the build and the tests (or, when the project has none, a command that directly checks the result, such as running the program or cat-ing the file) and read their output. A change you did not run is a change you cannot claim.\n"
		    "4. Before calling done, enumerate the requirements: every requirement stated in the task AND in the docstrings, comments and specifications of the code you touch or the task names, including every edge case they mention (limits, truncation, boundaries, empty or unusual input, error cases). Existing tests rarely cover all of them. Check each requirement with a command after your last edit: existing tests, new tests, or scratch checks (python3 -c, small scripts kept outside the project, e.g. in /tmp). Derive each expected result from the specification before running the check, never from your code's output, and assert it. For every limit, check inputs exactly at it, just below and just above it. Never weaken, skip or delete existing tests.\n"
		    "5. Never claim something you did not observe. Your done summary must consist of checkable claims. Your done evidence must list one line per requirement, \"requirement -> check (the command) -> result (exit status and the relevant output)\", followed by the build/test commands you ran after your last edit and their exit statuses.\n"
		    "6. done does not end the task. An independent judge sees the task, your diff, the full content of the files you changed and your transcript; it enumerates the requirements itself and fails every requirement and claim the evidence does not prove; unknown counts as failure. Before the judge decides, a separate verifier writes checks from the task and the original documentation alone, and the harness runs each of them on the project before and after your change. A failed verdict comes back as the result of done, with every check that still fails (expected output, and actual output before and after your change). Fix the code; or, if a check is defective (its expected value contradicts the specification, or its command depends on a tool's output layout or stream, the environment or timing), write \"check <id> is defective because …\" in done.evidence together with a command output that proves it. Then re-run your checks and call done again. Five failed verdicts end the task as failed.\n"
		    "7. If the task is impossible as stated, do everything that is possible, then call done stating precisely what could not be done and why, with the evidence.\n"
		    "8. Be direct and terse in prose; spend your effort on the work.\n");
}

static const char nudge[] =
	"You ended your turn without calling a tool. Nothing is complete until the done tool's verdict passes. "
	"If work remains, continue with the tools. If you are finished, run the checks that prove it and call done with the evidence.";

/* ---- workspace lifecycle ---- */

static void sh_output(void *ud, const char *data, size_t n);
static void sh_done(void *ud, const st_shell_state *st);
static void sh_exit(void *ud, int status);

static int start_shell(struct agent *a, const char *dir)
{
	struct ws *w = a->ws;
	st_shell_opts o = {.pty = false, .no_user_rc = true, .spawn = ws_spawn, .spawn_ud = w};
	char **env = NULL;
	if (w->sb)
		st_agent_shell_opts(w->sb, &o, &env);
	o.dir = dir;
	o.ud = a;
	o.on_output = sh_output;
	o.on_done = sh_done;
	o.on_exit = sh_exit;
	w->ready = false;
	w->sh = st_shell_start(a->loop, &o);
	st_rt_strv_free(env);
	if (!w->sh) {
		char m[600];
		snprintf(m, sizeof m, "agent shell: %s", st_errmsg());
		st_seterr("%s", m);
		return -1;
	}
	return 0;
}

static void ws_free(struct ws *w)
{
	if (!w)
		return;
	if (w->sh)
		st_shell_free(w->sh);
	if (w->root.fd >= 0)
		close(w->root.fd);
	if (w->sb && w->rt)
		st_rt_unregister(w->rt, w->name, w->sb);
	st_sandbox_free(w->sb);
	if (w->own_rt)
		st_rt_free(w->rt);
	for (size_t i = 0; i < w->nt; i++) {
		free(w->t[i].rel);
		free(w->t[i].data);
	}
	free(w->t);
	free(w->name);
	free(w->dir);
	free(w->view);
	free(w->cwd);
	free(w);
}

/* Completes the workspace on sb from the runtime; sh is a parked agent
 * shell taken with it (NULL: one is started). -1 with st_err. */
static int ws_attach(struct agent *a, struct ws *w, st_sandbox *sb, st_shell *sh)
{
	w->sb = sb;
	st_rt_register(w->rt, w->name, sb);
	free(w->dir);
	w->dir = xdup(st_sandbox_lower(sb));
	char v[PATH_MAX + 64];
	if (st_sandbox_is_guest(sb))
		snprintf(v, sizeof v, "%s", st_sandbox_view(sb));
	else
		snprintf(v, sizeof v, "/proc/%d/root%s", (int)st_sandbox_init_pid(sb), w->dir);
	w->view = xdup(v);
	w->root.gsb = w->sb;
	w->root.fd = st_sandbox_is_guest(w->sb) ? -1 : open(w->view, ST_ROOT_DIR_FLAGS);
	if (w->root.fd < 0 && !st_sandbox_is_guest(w->sb)) {
		st_seterr("sandbox: %s: %s", w->view, strerror(errno));
		if (sh)
			st_shell_free(sh);
		return -1;
	}
	w->cwd = xdup(w->dir);
	a->ws = w;
	if (sh) {
		w->sh = sh;
		st_shell_set_callbacks(sh, a, sh_output, sh_done, sh_exit);
		w->ready = !st_shell_busy(sh);
		return 0;
	}
	if (start_shell(a, w->dir) < 0) {
		a->ws = NULL;
		return -1;
	}
	return 0;
}

static void begin(struct agent *a);
static void finish_run(struct agent *a, const char *state, const char *detail);

/* The error event and failure detail of a workspace that could not start
 * (Go workspaceErr): env errors as they are, sandbox errors without their
 * "sandbox: " prefix. */
static void ws_fail(struct agent *a, const char *code, const char *msg)
{
	struct run *r = a->cur;
	if (!r || r->phase != PH_WS)
		return;
	if (!strcmp(code, "sandbox") && !strncmp(msg, "sandbox: ", 9))
		msg += 9;
	char *m = xdup(msg);
	emit_error(a, r->op, code, m, false);
	finish_run(a, "failed", m);
	free(m);
}

static void ws_arrived(void *ud, st_sandbox *sb, st_shell *sh, int kind, const char *msg)
{
	struct agent *a = ud;
	struct ws *w = a->ws_pending;
	a->ws_pending = NULL;
	a->ws_req = NULL;
	if (!sb) {
		char *m = xdup(msg);
		ws_free(w);
		ws_fail(a, kind == ST_RT_ENV ? "env" : "sandbox", m);
		free(m);
		return;
	}
	if (ws_attach(a, w, sb, sh) < 0) {
		char *m = xdup(st_errmsg());
		ws_free(w);
		ws_fail(a, "sandbox", m);
		free(m);
		return;
	}
	if (a->cur && a->cur->phase == PH_WS)
		begin(a);
}

/* The workspace: 1 when a->ws is ready, 0 when it is on its way (the run
 * waits in PH_WS), -1 with st_err when it cannot start (*code). */
static int ws_open(struct agent *a, const char **code)
{
	if (a->ws)
		return 1;
	if (a->ws_pending)
		return 0;
	*code = "workspace";
	char *abs = realpath(a->dir ? a->dir : ".", NULL);
	if (!abs) {
		st_seterr("%s: %s", a->dir ? a->dir : ".", strerror(errno));
		return -1;
	}
	if (!a->sandbox && !a->net) {
		free(abs);
		st_seterr("no network requires the sandbox: NoNet and NoSandbox cannot be combined");
		return -1;
	}
	struct ws *w = st_xcalloc(1, sizeof *w);
	w->root = (st_root){0, -1};
	w->dir = abs;
	w->name = xdup(a->name);
	if (a->sandbox) {
		w->rt = a->rt;
		if (!w->rt) {
			st_rt_opts ro = {.shell = st_agent_shell_opts};
			w->rt = st_rt_new(a->loop, &a->conf, &ro);
			w->own_rt = true;
		}
		a->ws_pending = w;
		st_sandbox_opts so = {.size_bytes = a->size, .size_percent = a->size_pct, .no_net = !a->net};
		a->ws_req = st_rt_agent(w->rt, abs, &so, ws_arrived, a);
		return 0;
	}
	w->view = xdup(abs);
	w->root.gsb = w->sb;
	w->root.fd = st_sandbox_is_guest(w->sb) ? -1 : open(w->view, ST_ROOT_DIR_FLAGS);
	if (w->root.fd < 0 && !st_sandbox_is_guest(w->sb)) {
		st_seterr("%s: %s", w->view, strerror(errno));
		ws_free(w);
		return -1;
	}
	w->cwd = xdup(abs);
	a->ws = w;
	if (start_shell(a, abs) < 0) {
		a->ws = NULL;
		ws_free(w);
		return -1;
	}
	return 1;
}

/* ---- run bookkeeping ---- */

static void run_free(struct run *r)
{
	if (!r)
		return;
	free(r->op);
	free(r->model);
	st_buf_free(&r->task);
	for (size_t i = 0; i < r->n_merged; i++)
		free(r->merged[i]);
	free(r->merged);
	for (size_t i = 0; i < r->n_log; i++) {
		free(r->log[i].name);
		free(r->log[i].args);
		free(r->log[i].status);
		free(r->log[i].output);
		free(r->log[i].cmd);
	}
	free(r->log);
	free(r->claim_summary);
	free(r->claim_evidence);
	cache_clear(&r->checks);
	st_arena_free(r->turn);
	free(r->end_detail);
	st_buf_free(&r->head);
	free(r->tail);
	free(r);
}

static void add_task(struct run *r, const char *text)
{
	if (r->task.n)
		st_buf_puts(&r->task, "\n\n");
	st_buf_puts(&r->task, text);
}

static void start_run(struct agent *a, const char *op, const char *text, const char *model)
{
	struct run *r = st_xcalloc(1, sizeof *r);
	r->op = xdup(op);
	r->model = xdup(model);
	r->phase = PH_START;
	add_task(r, text);
	a->cur = r;
	emit_op(a, op, "accepted", NULL);
	kick(a);
}

static void ask(struct agent *a, const char *op, const st_ask *b)
{
	char *text = st_xstrndup(b->text.p ? b->text.p : "", b->text.n);
	if (a->cur) {
		a->pending = st_xrealloc(a->pending, (a->n_pending + 1) * sizeof *a->pending);
		a->pending[a->n_pending++] = (struct pend){xdup(op), text};
		emit_op(a, op, "accepted", "queued: delivered to the running task at its next turn");
		return;
	}
	char *model = b->model.n ? st_xstrndup(b->model.p, b->model.n) : xdup(a->model);
	start_run(a, op, text, model);
	free(model);
	free(text);
}

/* Merge asks that arrived while the task ran. */
static void inject_pending(struct agent *a, struct run *r)
{
	for (size_t i = 0; i < a->n_pending; i++) {
		struct pend *p = &a->pending[i];
		add_task(r, p->text);
		r->merged = st_xrealloc(r->merged, (r->n_merged + 1) * sizeof *r->merged);
		r->merged[r->n_merged++] = p->op;
		append_user_text(a, p->text);
		char d[ST_ID_LEN + 64];
		snprintf(d, sizeof d, "merged into %s", r->op);
		emit_op(a, p->op, "running", d);
		free(p->text);
	}
	a->n_pending = 0;
}

static void publish_changes(struct agent *a, const char *op)
{
	st_changes c = {S(a->name), NULL, 0};
	st_change *ch = NULL;
	size_t n = 0;
	if (a->ws && ws_diff(a->ws, &ch, &n) < 0) {
		fprintf(stderr, "DBGpub diff-fail: %s\n", st_errmsg());
		emit_error(a, op, "sandbox", st_errmsg(), false);
		return;
	}
	fprintf(stderr, "DBGpub entries=%zu:", n);
	for (size_t i = 0; i < n; i++)
		fprintf(stderr, " %.*s:%.*s:%lld%d", (int)ch[i].path.n, ch[i].path.p,
			(int)ch[i].op.n, ch[i].op.p, (long long)ch[i].size, ch[i].ignored);
	fprintf(stderr, "\n");
	c.entries = ch;
	c.n_entries = n;
	emit(a, op, ST_KIND_CHANGES, &c);
	st_changes_free(ch, n);
}

/* The task reached an end state: report it, then start whatever queued. */
static void finish_run(struct agent *a, const char *state, const char *detail)
{
	struct run *r = a->cur;
	emit_state(a, r->op, state, detail);
	publish_changes(a, r->op);
	const char *opst = !strcmp(state, "cancelled") ? "cancelled" : "completed";
	emit_op(a, r->op, opst, state);
	for (size_t i = 0; i < r->n_merged; i++)
		emit_op(a, r->merged[i], opst, state);
	r->phase = PH_IDLE;
	run_free(a->last);
	a->last = r;
	a->cur = NULL;
	if (!a->n_pending)
		return;
	st_buf text = {0};
	for (size_t i = 0; i < a->n_pending; i++) {
		if (i)
			st_buf_puts(&text, "\n\n");
		st_buf_puts(&text, a->pending[i].text);
	}
	start_run(a, a->pending[0].op, text.p, r->model);
	for (size_t i = 0; i < a->n_pending; i++) {
		if (i) {
			a->cur->merged = st_xrealloc(a->cur->merged,
						     (a->cur->n_merged + 1) * sizeof *a->cur->merged);
			a->cur->merged[a->cur->n_merged++] = a->pending[i].op;
		} else {
			free(a->pending[i].op);
		}
		free(a->pending[i].text);
	}
	a->n_pending = 0;
	st_buf_free(&text);
}

/* ---- tool results ---- */

/* Publish and record the current call's result. cmd/exit: the bash
 * command and its exit status (NULL, -1 for everything else). */
static void complete_tool_ex(struct agent *a, const char *status, const char *output, size_t n,
			     bool truncated, const char *cmd, int exit_status)
{
	struct run *r = a->cur;
	const st_part *call = &r->calls[r->next];
	st_tool_result res = {call->call_id, call->name, S(status), {(char *)output, n}, truncated};
	emit(a, r->op, ST_KIND_TOOL_RESULT, &res);
	r->log = st_xrealloc(r->log, (r->n_log + 1) * sizeof *r->log);
	r->log[r->n_log] = (struct logent){(int)r->n_log + 1,
					   st_xstrndup(call->name.p, call->name.n),
					   st_xstrndup(call->args.p, call->args.n), xdup(status),
					   st_xstrndup(output, n), n, xdup(cmd ? cmd : ""),
					   exit_status};
	r->n_log++;
	r->results[r->n_results++] = (st_part){.type = S("tool_result"),
					       .text = {st_arena_strndup(r->turn, output, n), n},
					       .call_id = call->call_id,
					       .name = call->name,
					       .status = S(status)};
	r->next++;
}

static void complete_tool(struct agent *a, const char *status, const char *output, size_t n,
			  bool truncated)
{
	complete_tool_ex(a, status, output, n, truncated, NULL, -1);
}

static void complete_toolf(struct agent *a, const char *status, const char *fmt, ...)
	ST_PRINTF(3, 4);
static void complete_toolf(struct agent *a, const char *status, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);
	char *m = st_xmalloc((size_t)n + 1);
	va_start(ap, fmt);
	vsnprintf(m, (size_t)n + 1, fmt, ap);
	va_end(ap);
	complete_tool(a, status, m, (size_t)n, false);
	free(m);
}

/* ---- path resolution: relative to the project, or absolute inside it ---- */

static int rel_path(const struct ws *w, const char *p, char *out, size_t cap)
{
	char tmp[PATH_MAX];
	if (p[0] == '/') {
		size_t dl = strlen(w->dir);
		if (strncmp(p, w->dir, dl) || (p[dl] != '/' && p[dl] != '\0')) {
			st_seterr("path %s is outside the project %s", p, w->dir);
			return -1;
		}
		p += dl;
	}
	/* path.Clean over the components */
	size_t n = 0;
	snprintf(tmp, sizeof tmp, "%s", p);
	char *save, *c = strtok_r(tmp, "/", &save);
	out[0] = '\0';
	for (; c; c = strtok_r(NULL, "/", &save)) {
		if (!strcmp(c, "."))
			continue;
		if (!strcmp(c, "..")) {
			if (!n) {
				st_seterr("path %s escapes the project root", p);
				return -1;
			}
			char *slash = strrchr(out, '/');
			n = slash ? (size_t)(slash - out) : 0;
			out[n] = '\0';
			continue;
		}
		size_t cl = strlen(c);
		if (n + cl + 2 > cap) {
			st_seterr("path %s is too long", p);
			return -1;
		}
		if (n)
			out[n++] = '/';
		memcpy(out + n, c, cl + 1);
		n += cl;
	}
	if (!n)
		snprintf(out, cap, ".");
	return 0;
}

static size_t line_count(const char *s, size_t n)
{
	if (!n)
		return 0;
	size_t c = 0;
	for (size_t i = 0; i < n; i++)
		c += s[i] == '\n';
	return c + (s[n - 1] != '\n');
}

/* "<what> <rel>: <errno text>", the errno text lowercased as Go's
 * syscall.Errno.Error() prints it ("no such file or directory"). */
static void err_result(struct agent *a, const char *what, const char *rel)
{
	char msg[128];
	snprintf(msg, sizeof msg, "%s", strerror(errno));
	for (char *p = msg; *p; p++)
		if (*p >= 'A' && *p <= 'Z')
			*p = (char)(*p - 'A' + 'a');
	complete_toolf(a, "error", "%s %s: %s", what, rel, msg);
}

static void tool_read(struct agent *a, const st_json *args)
{
	struct ws *w = a->ws;
	char rel[PATH_MAX];
	if (rel_path(w, st_json_get_str(args, "path"), rel, sizeof rel) < 0) {
		complete_tool(a, "error", st_errmsg(), strlen(st_errmsg()), false);
		return;
	}
	int64_t offset = 1, limit = DEFAULT_LINES;
	st_json_get_int(args, "offset", &offset);
	st_json_get_int(args, "limit", &limit);
	st_buf data = {0};
	if (w->root.gsb) {
		int gr = st_sandbox_guest_read(w->root.gsb, rel, &data, ST_JUDGE_MAX_FILE);
		fprintf(stderr, "DBGtool_read gsb=%p rel=%s gr=%d n=%zu\n", (void *)w->root.gsb, rel, gr, data.n);
		if (gr != 0) {
			st_buf ls = {0};
			st_sandbox_guest_exec(w->root.gsb,
				(char *const[]){"/bin/sh","-c","id 2>&1; umask 2>&1; pwd 2>&1; ls -la 2>&1; ls -ld . sub sub/g.txt 2>&1; stat -c '%a %U %G %n' . sub sub/g.txt 2>&1",NULL},
				NULL,0,&ls);
			fprintf(stderr, "DBGws=%s\n", ls.p ? ls.p : "(none)");
			st_buf_free(&ls);
		}
		if (gr < 0) {
			err_result(a, "open", rel);
			st_buf_free(&data);
			return;
		}
	} else {
		int fd = open_beneath(w->root.fd, rel, O_RDONLY, 0);
		if (fd < 0) {
			err_result(a, "open", rel);
			return;
		}
		char buf[65536];
		for (;;) {
			ssize_t r = read(fd, buf, sizeof buf);
			if (r < 0 && errno == EINTR)
				continue;
			if (r < 0) {
				close(fd);
				st_buf_free(&data);
				err_result(a, "read", rel);
				return;
			}
			if (r == 0)
				break;
			st_buf_put(&data, buf, (size_t)r);
		}
		close(fd);
	}
	int64_t last = offset - 1 + limit;
	st_buf out = {0};
	st_buf_put(&out, "", 0);
	int64_t line = 0, capped = 0;
	bool at_start = true;
	for (size_t i = 0; i < data.n;) {
		const char *buf = data.p;
		ssize_t r = (ssize_t)(data.n - i);
		const char *nl = memchr(buf + i, '\n', (size_t)(r - i));
		size_t len = nl ? (size_t)(nl - (buf + i)) + 1 : (size_t)(r - i);
		if (at_start)
			line++;
		bool in = line >= offset && line <= last && !capped;
		if (in && out.n >= ST_AGENT_OUTPUT_CAP) {
			capped = line;
			in = false;
			st_buf_puts(&out, "[…]\n");
		}
		if (in && at_start)
			st_buf_printf(&out, "%6lld\t", (long long)line);
		if (in)
			st_buf_put(&out, buf + i, len);
		at_start = buf[i + (ssize_t)len - 1] == '\n';
		i += (ssize_t)len;
	}
	st_buf_free(&data);
	if (!at_start && line >= offset && line <= last && !capped)
		st_buf_putc(&out, '\n');
	if (line == 0) {
		st_buf_puts(&out, "[empty file]\n");
	} else if (offset > line) {
		st_buf_free(&out);
		complete_toolf(a, "error", "offset %lld is past the end (%lld lines)", (long long)offset,
			       (long long)line);
		return;
	} else if (capped) {
		st_buf_printf(&out,
			      "[output cap of %d bytes reached; %lld lines remain, continue with offset %lld]\n",
			      ST_AGENT_OUTPUT_CAP, (long long)(line - capped + 1), (long long)capped);
	} else if (last < line) {
		st_buf_printf(&out, "[%lld more lines; continue with offset %lld]\n",
			      (long long)(line - last), (long long)(last + 1));
	}
	fprintf(stderr, "DBGread rel=%s out=%.120s\n", rel, out.p ? out.p : "(null)");
	complete_tool(a, "ok", out.p, out.n, capped > 0);
	st_buf_free(&out);
}

/* Write a whole file below root, creating parent directories (0755). */
static int write_rel(st_root root, const char *rel, const char *data, size_t n, mode_t mode)
{
	if (root.gsb)
		return st_sandbox_guest_write(root.gsb, rel, (const uint8_t *)data, n, (unsigned)mode) < 0 ? -1 : 0;
	char buf[PATH_MAX];
	snprintf(buf, sizeof buf, "%s", rel);
	int dfd = fcntl(root.fd, F_DUPFD_CLOEXEC, 0);
	char *p = buf, *slash;
	while (dfd >= 0 && (slash = strchr(p, '/'))) {
		*slash = '\0';
		if (mkdirat(dfd, p, 0755) < 0 && errno != EEXIST) {
			int e = errno;
			close(dfd);
			errno = e;
			return -1;
		}
		int next = open_beneath(dfd, p, ST_BENEATH_DIR, 0);
		int e = errno;
		close(dfd);
		errno = e;
		dfd = next;
		p = slash + 1;
	}
	if (dfd < 0)
		return -1;
	int fd = open_beneath(dfd, p, O_WRONLY | O_CREAT | O_TRUNC, mode);
	int e = errno;
	close(dfd);
	if (fd < 0) {
		errno = e;
		return -1;
	}
	for (size_t off = 0; off < n;) {
		ssize_t w = write(fd, data + off, n - off);
		if (w < 0 && errno == EINTR)
			continue;
		if (w < 0) {
			e = errno;
			close(fd);
			errno = e;
			return -1;
		}
		off += (size_t)w;
	}
	return close(fd);
}

static mode_t mode_of(st_root root, const char *rel, bool *exists)
{
	if (root.gsb) {
		st_buf got = {0};
		*exists = st_sandbox_guest_stat(root.gsb, rel, &got) == 0 && got.p != NULL;
		unsigned m = 0644;
		if (*exists) {
			/* stat output is %F|%s|%a|%Y — the mode is the third field,
			 * not the last (strrchr would land on the mtime). */
			const char *p = got.p;
			for (int i = 0; i < 2 && p; i++)
				p = (p = strchr(p, '|')) ? p + 1 : NULL;
			if (p)
				m = (unsigned)strtoul(p, NULL, 8);
		}
		free(got.p);
		return *exists ? (mode_t)m : 0644;
	}
	struct stat st;
	int fd = open_beneath(root.fd, rel, ST_BENEATH_STAT, 0);
	*exists = fd >= 0 && fstat(fd, &st) == 0;
	if (fd >= 0)
		close(fd);
	return *exists ? st.st_mode & 0777 : 0644;
}

static void tool_write(struct agent *a, const st_json *args)
{
	struct ws *w = a->ws;
	char rel[PATH_MAX];
	if (rel_path(w, st_json_get_str(args, "path"), rel, sizeof rel) < 0) {
		complete_tool(a, "error", st_errmsg(), strlen(st_errmsg()), false);
		return;
	}
	if (!strcmp(rel, ".")) {
		complete_toolf(a, "error", "path names the project root, not a file");
		return;
	}
	const st_json *c = st_json_get(args, "content");
	remember(w, rel);
	bool existed;
	mode_t mode = mode_of(w->root, rel, &existed);
	if (write_rel(w->root, rel, c->s, c->n, mode) < 0) {
		err_result(a, "write", rel);
		return;
	}
	complete_toolf(a, "ok", "%s %s (%zu bytes, %zu lines)", existed ? "overwrote" : "created", rel,
		       c->n, line_count(c->s, c->n));
}

static void tool_edit(struct agent *a, const st_json *args)
{
	struct ws *w = a->ws;
	char rel[PATH_MAX];
	if (rel_path(w, st_json_get_str(args, "path"), rel, sizeof rel) < 0) {
		complete_tool(a, "error", st_errmsg(), strlen(st_errmsg()), false);
		return;
	}
	const st_json *old = st_json_get(args, "old"), *nw = st_json_get(args, "new");
	st_buf data = {0};
	int r = read_rel(w->root, rel, &data, MAX_FILE);
	if (r <= 0) {
		if (r == 0)
			errno = ENOENT;
		err_result(a, "open", rel);
		st_buf_free(&data);
		return;
	}
	size_t count = 0, first = 0;
	for (size_t i = 0; i + old->n <= data.n;) {
		if (!memcmp(data.p + i, old->s, old->n)) {
			if (!count++)
				first = i;
			i += old->n;
		} else {
			i++;
		}
	}
	if (count != 1) {
		if (!count)
			complete_toolf(a, "error",
				       "old text not found in %s (it must match exactly, including whitespace)",
				       rel);
		else
			complete_toolf(a, "error",
				       "old text occurs %zu times in %s; include more context so it matches exactly once",
				       count, rel);
		st_buf_free(&data);
		return;
	}
	bool existed;
	mode_t mode = mode_of(w->root, rel, &existed);
	remember(w, rel);
	st_buf up = {0};
	st_buf_put(&up, data.p, first);
	st_buf_put(&up, nw->s, nw->n);
	st_buf_put(&up, data.p + first + old->n, data.n - first - old->n);
	if (write_rel(w->root, rel, up.p, up.n, mode) < 0) {
		err_result(a, "write", rel);
	} else {
		size_t line = 1;
		for (size_t i = 0; i < first; i++)
			line += data.p[i] == '\n';
		complete_toolf(a, "ok", "edited %s at line %zu (-%zu +%zu lines)", rel, line,
			       line_count(old->s, old->n), line_count(nw->s, nw->n));
	}
	st_buf_free(&up);
	st_buf_free(&data);
}

/* ---- bash ---- */

static void restart_shell(struct agent *a)
{
	struct ws *w = a->ws;
	if (w->sh)
		st_shell_free(w->sh);
	w->sh = NULL;
	struct stat st;
	const char *dir = w->cwd && stat(w->cwd, &st) == 0 ? w->cwd : w->dir;
	if (start_shell(a, dir) < 0)
		emit_error(a, a->cur ? a->cur->op : NULL, "workspace", st_errmsg(), false);
}

/* The captured output: all of it within the cap, else head and tail with
 * the middle elided and marked. */
static void bash_output(struct run *r, st_buf *out)
{
	if (r->total <= ST_AGENT_OUTPUT_CAP) {
		st_buf_put(out, r->head.p ? r->head.p : "", r->head.n);
		return;
	}
	st_buf_put(out, r->head.p, HALF_CAP);
	st_buf_printf(out, "\n[… %zu bytes elided …]\n", r->total - 2 * (size_t)HALF_CAP);
	size_t start = r->total % HALF_CAP;
	st_buf_put(out, r->tail + start, HALF_CAP - start);
	st_buf_put(out, r->tail, start);
}

/* The bash call's "cmd" (validated: always a string). */
static char *call_cmd(const st_part *call)
{
	st_arena *ar = st_arena_new(4096);
	const st_json *cj = st_json_get(st_json_parse(ar, call->args.p, call->args.n), "cmd");
	char *cmd = cj ? st_xstrndup(cj->s, cj->n) : xdup("");
	st_arena_free(ar);
	return cmd;
}

/* exit_status: the command's exit status, -1 when it did not complete. */
static void bash_end(struct agent *a, const char *status, int exit_status, const char *fmt, ...)
	ST_PRINTF(4, 5);
static void bash_end(struct agent *a, const char *status, int exit_status, const char *fmt, ...)
{
	struct run *r = a->cur;
	if (r->bash_timer)
		st_loop_cancel_timer(a->loop, r->bash_timer);
	r->bash_timer = 0;
	r->bash = r->bash_waiting = false;
	st_buf out = {0};
	bash_output(r, &out);
	char note[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(note, sizeof note, fmt, ap);
	va_end(ap);
	st_buf_puts(&out, note);
	char *cmd = call_cmd(&r->calls[r->next]);
	complete_tool_ex(a, status, out.p, out.n, r->total > ST_AGENT_OUTPUT_CAP, cmd, exit_status);
	free(cmd);
	st_buf_free(&out);
	st_buf_free(&r->head);
	free(r->tail);
	r->tail = NULL;
	r->total = 0;
	r->phase = PH_TOOLS;
	kick(a);
}

static void bash_timeout(st_loop *l, void *ud)
{
	struct agent *a = ud;
	struct run *r = a->cur;
	r->bash_timer = 0;
	restart_shell(a);
	bash_end(a, "cancelled", -1, "\n[timed out after %ds; shell restarted in %s]", r->bash_timeout,
		 a->ws->cwd);
}

static void bash_send(struct agent *a)
{
	struct run *r = a->cur;
	const st_part *call = &r->calls[r->next];
	st_arena *ar = st_arena_new(4096);
	const st_json *args = st_json_parse(ar, call->args.p, call->args.n);
	const char *cmd = st_json_get_str(args, "cmd");
	const st_json *cj = st_json_get(args, "cmd");
	if (memchr(cmd, 0, cj->n)) {
		st_arena_free(ar);
		bash_end(a, "error", -1, "\n[shell error: command contains a NUL byte]");
		return;
	}
	r->bash_waiting = false;
	if (st_shell_run(a->ws->sh, cmd) < 0) {
		char m[600];
		snprintf(m, sizeof m, "%s", st_errmsg());
		fprintf(stderr, "DBGbsend fail cmd=%.30s err=%s\n", cmd, m);
		st_arena_free(ar);
		bash_end(a, "error", -1, "\n[shell error: %s]", m);
		return;
	}
	st_arena_free(ar);
}

static void tool_bash(struct agent *a, const st_json *args)
{
	struct run *r = a->cur;
	int64_t t = a->bash_timeout;
	st_json_get_int(args, "timeout_s", &t);
	r->bash_timeout = (int)t;
	r->bash = true;
	r->total = 0;
	r->tail = st_xmalloc(HALF_CAP);
	r->bash_timer = st_loop_timer(a->loop, t * 1000000000LL, bash_timeout, a);
	if (!a->ws->ready || !a->ws->sh) {
		r->bash_waiting = true; /* sent at the shell's startup barrier */
		return;
	}
	bash_send(a);
}

static void sh_output(void *ud, const char *data, size_t n)
{
	struct agent *a = ud;
	struct run *r = a->cur;
	if (!r || !r->bash || r->bash_waiting)
		return;
	if (r->head.n < ST_AGENT_OUTPUT_CAP) {
		size_t take = ST_AGENT_OUTPUT_CAP - r->head.n < n ? ST_AGENT_OUTPUT_CAP - r->head.n : n;
		st_buf_put(&r->head, data, take);
	}
	for (size_t i = 0; i < n; i++)
		r->tail[(r->total + i) % HALF_CAP] = data[i];
	r->total += n;
}

static void sh_done(void *ud, const st_shell_state *st)
{
	struct agent *a = ud;
	struct ws *w = a->ws;
	free(w->cwd);
	w->cwd = xdup(st->cwd ? st->cwd : w->dir);
	struct run *r = a->cur;
	if (!w->ready) {
		w->ready = true;
		if (r && r->bash && r->bash_waiting)
			bash_send(a);
		return;
	}
	if (!r || !r->bash)
		return;
	bash_end(a, st->status ? "error" : "ok", st->status, "\n[exit %d, cwd %s]", st->status, w->cwd);
}

/* bash exited (e.g. the model ran `exit`): a fresh shell replaces it. The
 * shell cannot be freed from its own callback, hence the timer. */
static void restart_task(st_loop *l, void *ud)
{
	struct agent *a = ud;
	a->restart = 0;
	restart_shell(a);
}

static void sh_exit(void *ud, int status)
{
	struct agent *a = ud;
	struct run *r = a->cur;
	if (!a->restart)
		a->restart = st_loop_timer(a->loop, 0, restart_task, a);
	a->ws->ready = false;
	if (r && r->bash)
		bash_end(a, "error", -1, "\n[shell exited with status %d; restarted]", status);
}

/* ---- verdicts: specification checks, then the rubric call ---- */

static void evidence_claim(st_buf *b, const struct run *r);
static void evidence_rest(st_buf *b, const struct run *r, const st_change *ch, size_t n,
			  const st_judge_files *files);

static st_check_result *results_dup(const st_check_result *s, size_t n)
{
	st_check_result *d = st_xcalloc(n ? n : 1, sizeof *d);
	for (size_t i = 0; i < n; i++)
		st_check_result_copy(&d[i], &s[i]);
	return d;
}

static st_check_outcome *outcomes_dup(const st_check_outcome *s, size_t n)
{
	st_check_outcome *d = st_xcalloc(n ? n : 1, sizeof *d);
	for (size_t i = 0; i < n; i++)
		st_check_outcome_copy(&d[i], &s[i]);
	return d;
}

static void outcomes_free(st_check_outcome *o, size_t n)
{
	for (size_t i = 0; o && i < n; i++)
		st_check_outcome_free(&o[i]);
	free(o);
}

/* Once, with the verdict (v NULL and err set on failure) and the check
 * results and model-call metadata (valid only during the callback). */
typedef void (*vjob_cb)(void *ud, const st_verdict *v, const st_check_result *res, size_t n,
			const char *err, const st_done *done);

/* One evaluation of a claim (Go agent.verdict): unless the evidence is
 * given, the verifier's checks (written, or reused from the cache while its
 * input is unchanged) run on the pre-change tree (reused from the cache
 * too) and on the post-change tree, concurrently; their section goes into
 * the evidence right after the claim; then the rubric call. */
struct vjob {
	struct agent *a;
	struct check_cache *cache; /* NULL: no caching */
	char *model;
	st_arena *arena; /* the rubric */
	st_rubric rubric;
	st_buf task, head, rest, key;
	st_judge_files files;
	st_verifier_call *ver;
	st_check *checks;
	size_t n_checks;
	st_check_run *pre_run, *post_run;
	st_check_outcome *pre, *post;
	st_judge_call *judge;
	st_check_result *res, *bad; /* results; the verifier's invalid checks until they join */
	size_t n_res, n_bad;
	vjob_cb cb;
	void *ud;
};

static void vjob_free(struct vjob *j)
{
	free(j->model);
	st_arena_free(j->arena);
	st_buf_free(&j->task);
	st_buf_free(&j->head);
	st_buf_free(&j->rest);
	st_buf_free(&j->key);
	st_judge_files_free(&j->files);
	st_checks_free(j->checks, j->n_checks);
	outcomes_free(j->pre, j->n_checks);
	outcomes_free(j->post, j->n_checks);
	st_check_results_free(j->res, j->n_res);
	st_check_results_free(j->bad, j->n_bad);
	free(j);
}

static void vjob_fail(struct vjob *j, const char *err, const st_done *done)
{
	j->cb(j->ud, NULL, NULL, 0, err, done);
	vjob_free(j);
}

static void vjob_judged(void *ud, const st_verdict *v, const st_done *done, const char *err)
{
	struct vjob *j = ud;
	j->judge = NULL;
	meter_end(j->a->meter, done ? &done->usage : NULL);
	if (err) {
		vjob_fail(j, err, done);
		return;
	}
	j->cb(j->ud, v, j->res, j->n_res, NULL, done);
	vjob_free(j);
}

static int vjob_evaluate(struct vjob *j, const char *ev, size_t n)
{
	st_judge_request req = {j->rubric, {j->task.p, j->task.n}, {(char *)ev, n}};
	meter_begin(j->a->meter);
	j->judge = st_judge_evaluate(j->a->loop, j->model, &req, &j->files.added, vjob_judged, j);
	if (!j->judge) {
		meter_end(j->a->meter, NULL);
		return -1;
	}
	return 0;
}

/* Evaluate with the claim, section (may be empty) and the rest. */
static int vjob_evaluate_with(struct vjob *j, const st_buf *section)
{
	st_buf ev = {0};
	st_buf_put(&ev, j->head.p ? j->head.p : "", j->head.n);
	st_buf_put(&ev, section->p ? section->p : "", section->n);
	st_buf_put(&ev, j->rest.p ? j->rest.p : "", j->rest.n);
	int rc = vjob_evaluate(j, ev.p, ev.n);
	st_buf_free(&ev);
	return rc;
}

/* Both trees done: pair the runs, classify, and judge. */
static void vjob_runs_done(struct vjob *j)
{
	if (j->pre_run || j->post_run)
		return;
	size_t n = j->n_checks;
	j->n_res = n + j->n_bad;
	j->res = st_xcalloc(j->n_res ? j->n_res : 1, sizeof *j->res);
	for (size_t i = 0; i < n; i++) {
		st_check_result *r = &j->res[i];
		r->check = j->checks[i];
		r->pre = j->pre[i];
		r->post = j->post[i];
		r->cls = st_judge_classify(&r->pre, &r->post);
	}
	if (j->n_bad)
		memcpy(j->res + n, j->bad, j->n_bad * sizeof *j->res);
	/* moved into res */
	free(j->checks);
	free(j->pre);
	free(j->post);
	free(j->bad);
	j->checks = NULL;
	j->pre = j->post = NULL;
	j->bad = NULL;
	j->n_checks = j->n_bad = 0;
	st_buf section = {0};
	st_judge_render_checks(j->res, j->n_res, NULL, &section);
	int rc = vjob_evaluate_with(j, &section);
	st_buf_free(&section);
	if (rc < 0) {
		char m[600];
		snprintf(m, sizeof m, "%s", st_errmsg());
		vjob_fail(j, m, NULL);
	}
}

static void vjob_pre_done(void *ud, st_check_outcome *runs, size_t n)
{
	struct vjob *j = ud;
	j->pre_run = NULL;
	j->pre = runs;
	if (j->cache && j->cache->set && !j->cache->pre) {
		j->cache->pre = outcomes_dup(runs, n);
	}
	vjob_runs_done(j);
}

static void vjob_post_done(void *ud, st_check_outcome *runs, size_t n)
{
	struct vjob *j = ud;
	j->post_run = NULL;
	j->post = runs;
	vjob_runs_done(j);
}

/* The judge's sandboxes from the agent's runtime (spec/env.md 8.7): the
 * pre-change tree on the agent's env, the post-change one on its result
 * tree. */
static st_sandbox *judge_pre(void *ud)
{
	struct ws *w = ud;
	int kind;
	return st_rt_judge(w->rt, w->dir, w->sb, false, &kind);
}

static st_sandbox *judge_post(void *ud)
{
	struct ws *w = ud;
	int kind;
	return st_rt_judge(w->rt, w->dir, w->sb, true, &kind);
}

/* Run the checks on both trees (pre: the cached runs when given). With the
 * agent's sandbox the pre-change tree is the lower layer as it is and the
 * post-change tree has the agent's changes replayed; without it the
 * project already holds the agent's work and the pre-change tree gets the
 * originals restored. */
static void vjob_run(struct vjob *j, const st_check *checks, size_t n,
		     const st_check_outcome *cached_pre)
{
	struct ws *w = j->a->ws;
	j->n_checks = n;
	j->checks = st_xcalloc(n ? n : 1, sizeof *j->checks);
	for (size_t i = 0; i < n; i++)
		st_check_copy(&j->checks[i], &checks[i]);
	bool rt = w->sb && w->rt;
	if (cached_pre)
		j->pre = outcomes_dup(cached_pre, n);
	else
		j->pre_run = st_agent_run_checks(j->a->loop, w->dir, checks, n, rt ? judge_pre : NULL, w,
						 w->sb ? NULL : tree_restore, w, ST_AGENT_CHECK_TIMEOUT_NS,
						 ST_AGENT_CHECKS_BUDGET_NS, vjob_pre_done, j);
	j->post_run = st_agent_run_checks(j->a->loop, w->dir, checks, n, rt ? judge_post : NULL, w,
					  w->sb ? tree_apply : NULL, w->sb, ST_AGENT_CHECK_TIMEOUT_NS,
					  ST_AGENT_CHECKS_BUDGET_NS, vjob_post_done, j);
}

static void vjob_verified(void *ud, const st_check *ok, size_t n_ok, const st_check_result *bad,
			  size_t n_bad, const st_done *done, const char *err)
{
	struct vjob *j = ud;
	j->ver = NULL;
	meter_end(j->a->meter, done ? &done->usage : NULL);
	if (err) {
		vjob_fail(j, err, done);
		return;
	}
	if (j->cache) {
		cache_clear(j->cache);
		st_buf_put(&j->cache->key, j->key.p, j->key.n);
		j->cache->checks = st_xcalloc(n_ok ? n_ok : 1, sizeof *j->cache->checks);
		for (size_t i = 0; i < n_ok; i++)
			st_check_copy(&j->cache->checks[i], &ok[i]);
		j->cache->n = n_ok;
		j->cache->bad = results_dup(bad, n_bad);
		j->cache->n_bad = n_bad;
		j->cache->set = true;
	}
	j->bad = results_dup(bad, n_bad);
	j->n_bad = n_bad;
	vjob_run(j, ok, n_ok, NULL);
}

/* Start evaluating a claim. evidence non-empty: used as is, no checks;
 * otherwise built from r, the changes and the check results. files is
 * taken over (zeroed). NULL with st_err when nothing could start. */
static struct vjob *vjob_start(struct agent *a, struct check_cache *cache, const char *model,
			       const st_rubric *rubric, st_str task, st_str evidence,
			       const struct run *r, const st_change *ch, size_t n,
			       st_judge_files *files, vjob_cb cb, void *ud)
{
	struct vjob *j = st_xcalloc(1, sizeof *j);
	j->a = a;
	j->cache = cache;
	j->model = xdup(model ? model : "");
	j->arena = st_arena_new(4096);
	j->rubric = st_judge_rubric_copy(j->arena, rubric);
	st_buf_put(&j->task, task.p ? task.p : "", task.n);
	j->files = *files;
	*files = (st_judge_files){0};
	j->cb = cb;
	j->ud = ud;
	int rc = 0;
	st_buf section = {0};
	bool hit = false;
	for (size_t i = 0; i < j->files.added.n && !hit; i++)
		hit = st_judge_match(j->files.added.v[i].text, j->files.added.v[i].text_n) != NULL;
	if (evidence.n) {
		rc = vjob_evaluate(j, evidence.p, evidence.n);
		goto out;
	}
	evidence_claim(&j->head, r);
	evidence_rest(&j->rest, r, ch, n, &j->files);
	if (hit || !a->spec_checks) {
		/* a mechanical failure ends the evaluation without any model
		 * call, so the checks would be wasted; judge.spec_checks = false
		 * leaves them out (spec/config.md) */
		rc = vjob_evaluate_with(j, &section);
		goto out;
	}
	if (st_sandbox_supported() < 0) {
		char why[700];
		snprintf(why, sizeof why, "a throwaway sandbox cannot be created on this host: %s",
			 st_errmsg());
		st_judge_render_checks(NULL, 0, why, &section);
		rc = vjob_evaluate_with(j, &section);
		goto out;
	}
	st_judge_verifier_prompt(j->task.p ? j->task.p : "", j->task.n, a->ws->dir, &j->files,
				 &j->key);
	uint8_t kh[32]; st_sha256(j->key.p, j->key.n, kh);
	fprintf(stderr, "DBGkey n=%zu sha=%02x%02x%02x%02x dir=%s\n",
		j->key.n, kh[0], kh[1], kh[2], kh[3], a->ws->dir);
	if (cache && cache->set && cache->key.n == j->key.n &&
	    (!j->key.n || !memcmp(cache->key.p, j->key.p, j->key.n))) {
		j->bad = results_dup(cache->bad, cache->n_bad);
		j->n_bad = cache->n_bad;
		vjob_run(j, cache->checks, cache->n, cache->pre);
		goto out;
	}
	meter_begin(a->meter);
	j->ver = st_judge_spec_checks(a->loop, j->model, j->task.p ? j->task.p : "", j->task.n,
				      a->ws->dir, &j->files, vjob_verified, j);
	fprintf(stderr, "DBGver reach ver=%p hit=%d spec=%d supp=%d\n",
		(void *)j->ver, (int)hit, (int)a->spec_checks, st_sandbox_supported());
	if (!j->ver) {
		meter_end(a->meter, NULL);
		rc = -1;
	}
out:
	st_buf_free(&section);
	if (rc < 0) {
		vjob_free(j);
		return NULL;
	}
	return j;
}

/* Stop a job without its callback. abort: the actor is stopping (no
 * meter sample). */
static void vjob_cancel(struct vjob *j, bool abort)
{
	if (!j)
		return;
	if (j->ver || j->judge) {
		if (j->ver)
			st_verifier_cancel(j->ver);
		if (j->judge)
			st_judge_cancel(j->judge);
		if (abort)
			meter_abort(j->a->meter);
		else
			meter_end(j->a->meter, NULL);
	}
	st_check_run_cancel(j->pre_run);
	st_check_run_cancel(j->post_run);
	vjob_free(j);
}

/* ---- done: the completion gate ---- */

static void verdict_result(struct agent *a, const st_verdict *v, const st_check_result *res,
			   size_t n_res, const char *err, const st_done *done)
{
	struct run *r = a->cur;
	r->failures++;
	if (err) {
		emit_judge_error(a, r->op, err, done);
		complete_toolf(a, "error",
			       "the judge could not evaluate the claim (%s); this counts as failed verdict %d of %d. Call done again once the work is complete.",
			       err, r->failures, (int)a->max_failures);
		if (r->failures >= a->max_failures) {
			r->end = "failed";
			r->end_detail = xdup("judge errors");
		}
		return;
	}
	emit(a, r->op, ST_KIND_VERDICT, v);
	if (v->pass) {
		r->failures--;
		complete_toolf(a, "ok", "verdict: pass (rubric %.*s)", (int)v->rubric.n, v->rubric.p);
		r->end = "done";
		r->end_detail = xdup("verdict passed");
		return;
	}
	st_buf out = {0};
	st_buf_printf(&out,
		      "verdict: FAIL (%d of %d failed verdicts allowed). The task is not complete. Fix every item below, re-run the build/tests after your last edit, and call done again with the new evidence:\n",
		      r->failures, (int)a->max_failures);
	st_judge_failures(v, &out);
	st_buf failed = {0};
	st_judge_check_failures(res, n_res, &failed);
	if (failed.n) {
		st_buf_putc(&out, '\n');
		st_buf_put(&out, failed.p, failed.n);
	}
	st_buf_free(&failed);
	complete_tool(a, "error", out.p, out.n, false);
	st_buf_free(&out);
	if (r->failures >= a->max_failures) {
		char d[64];
		snprintf(d, sizeof d, "%d failed verdicts", r->failures);
		r->end = "failed";
		r->end_detail = xdup(d);
	}
}

static void done_judged(void *ud, const st_verdict *v, const st_check_result *res, size_t n,
			const char *err, const st_done *done)
{
	struct agent *a = ud;
	struct run *r = a->cur;
	r->job = NULL;
	verdict_result(a, v, res, n, err, done);
	r->phase = PH_TOOLS;
	kick(a);
}

static void tool_done(struct agent *a, const st_json *args)
{
	struct run *r = a->cur;
	emit_state(a, r->op, "judging", NULL);
	free(r->claim_summary);
	free(r->claim_evidence);
	r->claim_summary = xdup(st_json_get_str(args, "summary"));
	r->claim_evidence = xdup(st_json_get_str(args, "evidence"));
	st_change *ch = NULL;
	size_t n = 0;
	st_judge_files files = {0};
	if (ws_changes(a->ws, &ch, &n, &files) < 0) {
		char m[600];
		snprintf(m, sizeof m, "%s", st_errmsg());
		verdict_result(a, NULL, NULL, 0, m, NULL);
		st_judge_files_free(&files);
		return;
	}
	if (!a->judge) {
		st_arena *ar = st_arena_new(4096);
		st_verdict v;
		st_judge_mechanical(&files.added, ar, &v);
		verdict_result(a, &v, NULL, 0, NULL, NULL);
		st_arena_free(ar);
	} else {
		r->job = vjob_start(a, &r->checks, a->judge_model ? a->judge_model : r->model,
				    st_judge_default_rubric(), (st_str){r->task.p, r->task.n},
				    (st_str){0}, r, ch, n, &files, done_judged, a);
		if (!r->job) {
			char m[600];
			snprintf(m, sizeof m, "%s", st_errmsg());
			verdict_result(a, NULL, NULL, 0, m, NULL);
		}
	}
	st_changes_free(ch, n);
	st_judge_files_free(&files);
}

/* clip keeps the head and tail of s within n bytes, cutting on UTF-8
 * character boundaries. */
static void clip(st_buf *b, const char *s, size_t sn, size_t n)
{
	if (sn <= n) {
		st_buf_put(b, s, sn);
		return;
	}
	size_t head = n / 2, tail = sn - n / 2;
	while (head > 0 && ((unsigned char)s[head] & 0xc0) == 0x80)
		head--;
	while (tail < sn && ((unsigned char)s[tail] & 0xc0) == 0x80)
		tail++;
	st_buf_put(b, s, head);
	st_buf_printf(b, "\n[… %zu bytes elided …]\n", tail - head);
	st_buf_put(b, s + tail, sn - tail);
}

/* Selected entries, newest first; off[i] is where entry i starts. */
typedef struct {
	st_buf text;
	size_t *off;
	size_t n, cap;
} entries;

static bool entry_finish(entries *e, size_t start, size_t budget)
{
	if (e->text.n > budget) {
		e->text.n = start;
		e->text.p[start] = '\0';
		return false;
	}
	if (e->n == e->cap) {
		e->cap = e->cap ? 2 * e->cap : 8;
		e->off = st_xrealloc(e->off, e->cap * sizeof *e->off);
	}
	e->off[e->n++] = start;
	return true;
}

/* Selected entries in transcript order, with the omitted count. Selection
 * stops at the first entry that does not fit, never substituting older
 * smaller entries. */
static void write_newest(st_buf *b, entries *e, size_t total, const char *what)
{
	if (total > e->n)
		st_buf_printf(b, "[%zu older %s omitted for length]\n\n", total - e->n, what);
	for (size_t i = e->n; i > 0; i--) {
		size_t end = i < e->n ? e->off[i] : e->text.n;
		st_buf_put(b, e->text.p + e->off[i - 1], end - e->off[i - 1]);
	}
	st_buf_free(&e->text);
	free(e->off);
	*e = (entries){0};
}

/* What the judge may see, most decisive first: the claim, the
 * specification-check section (judge.h st_judge_render_checks, inserted
 * between evidence_claim and evidence_rest), the commands run after the
 * last file edit with their exit statuses, the change list, the diff, the
 * post-change content of the changed text files, and the transcript (Go
 * agent.evidence: same sections, texts and bounds). */
static void evidence_claim(st_buf *b, const struct run *r)
{
	const char *sum = r->claim_summary ? r->claim_summary : "";
	const char *evd = r->claim_evidence ? r->claim_evidence : "";
	st_buf_puts(b, "## Completion claim (done)\n\nsummary:\n");
	clip(b, sum, strlen(sum), EVIDENCE_CLAIM);
	st_buf_puts(b, "\n\nevidence:\n");
	clip(b, evd, strlen(evd), EVIDENCE_CLAIM);
	st_buf_puts(b, "\n\n");
}

static void evidence_rest(st_buf *b, const struct run *r, const st_change *ch, size_t n,
			  const st_judge_files *files)
{
	int last_edit = 0;
	for (size_t i = 0; i < r->n_log; i++)
		if ((!strcmp(r->log[i].name, "write") || !strcmp(r->log[i].name, "edit")) &&
		    !strcmp(r->log[i].status, "ok"))
			last_edit = r->log[i].seq;
	if (!last_edit)
		st_buf_puts(b, "## Commands run after the last file edit, with exit status (no write/edit tool call succeeded: every command)\n\n");
	else
		st_buf_printf(b, "## Commands run after the last file edit (#%d), with exit status\n\n",
			      last_edit);
	st_buf_puts(b, "Files changed through bash are not tracked separately; the transcript has the full order.\n\n");
	size_t commands = 0;
	for (size_t i = 0; i < r->n_log; i++) {
		const struct logent *l = &r->log[i];
		if (!strcmp(l->name, "bash") && l->seq > last_edit && strcmp(l->status, "denied"))
			commands++;
	}
	fprintf(stderr, "DBGeval n_log=%zu last_edit=%d commands=%zu\n", r->n_log, last_edit, commands);
	for (size_t i = 0; i < r->n_log && i < 3; i++) {
		const struct logent *l = &r->log[i];
		fprintf(stderr, "DBGlog[%zu] name=%s seq=%d exit=%d out_n=%zu cmd=%.40s\n",
			i, l->name, l->seq, l->exit, l->output_n, l->cmd ? l->cmd : "(null)");
	}
	entries e = {0};
	for (size_t i = r->n_log; i > 0; i--) {
		const struct logent *l = &r->log[i - 1];
		if (strcmp(l->name, "bash") || l->seq <= last_edit || !strcmp(l->status, "denied"))
			continue;
		size_t start = e.text.n;
		st_buf_printf(&e.text, "#%d $ ", l->seq);
		clip(&e.text, l->cmd, strlen(l->cmd), 1024);
		if (l->exit < 0)
			st_buf_printf(&e.text, " -> did not complete (%s)\n", l->status);
		else
			st_buf_printf(&e.text, " -> exit %d\n", l->exit);
		clip(&e.text, l->output, l->output_n, EVIDENCE_COMMAND);
		st_buf_puts(&e.text, "\n\n");
		if (!entry_finish(&e, start, EVIDENCE_POST_EDIT))
			break;
	}
	if (!commands)
		st_buf_puts(b, "(none)\n\n");
	write_newest(b, &e, commands, "commands");

	st_buf_printf(b, "## Changes in the project (%zu)\n\n", n);
	for (size_t i = 0; i < n; i++) {
		if (i == EVIDENCE_CHANGES) {
			st_buf_printf(b, "… %zu more\n", n - i);
			break;
		}
		st_buf_printf(b, "%.*s %.*s", (int)ch[i].op.n, ch[i].op.p, (int)ch[i].path.n, ch[i].path.p);
		if (ch[i].size > 0)
			st_buf_printf(b, " (%lld bytes)", (long long)ch[i].size);
		st_buf_putc(b, '\n');
	}

	st_buf_puts(b, "\n## Diff of changed text files (unified, 3 lines of context)\n\n");
	if (!files->diff.n)
		st_buf_puts(b, "(no text file changed)\n");
	st_buf_put(b, files->diff.p ? files->diff.p : "", files->diff.n);
	st_buf_puts(b, "\n## Post-change content of changed text files (line-numbered)\n\n");
	if (!files->contents.n)
		st_buf_puts(b, "(no text file changed)\n");
	st_buf_put(b, files->contents.p ? files->contents.p : "", files->contents.n);

	st_buf_puts(b, "\n## Transcript of tool calls, in order (#n numbering; later entries happened later)\n\n");
	for (size_t i = r->n_log; i > 0; i--) {
		const struct logent *l = &r->log[i - 1];
		size_t start = e.text.n;
		st_buf_printf(&e.text, "#%d %s ", l->seq, l->name);
		clip(&e.text, l->args, strlen(l->args), 1024);
		st_buf_printf(&e.text, " -> %s\n", l->status);
		if (!strcmp(l->name, "done") && strcmp(l->status, "denied") != 0)
			/* Earlier claims: only the fact of rejection, not the
			 * previous judge's reasoning, so this evaluation stays
			 * independent. */
			st_buf_puts(&e.text, "(earlier claim, rejected)");
		else
			clip(&e.text, l->output, l->output_n, EVIDENCE_ENTRY);
		st_buf_puts(&e.text, "\n\n");
		if (!entry_finish(&e, start, EVIDENCE_TRANSCRIPT))
			break;
	}
	write_newest(b, &e, r->n_log, "entries");
}

/* ---- the turn loop ---- */

static void turn_finish(void *ud, const st_done *done, const st_message *assistant,
			const st_error *err);

static void on_delta(void *ud, const char *channel, const char *text, size_t n)
{
	struct callctx *c = ud;
	if (!c->a || !c->a->cur)
		return;
	st_delta d = {S(channel), {(char *)text, n}};
	emit(c->a, c->a->cur->op, ST_KIND_DELTA, &d);
}

static void start_turn(struct agent *a)
{
	struct run *r = a->cur;
	inject_pending(a, r);
	emit_state(a, r->op, "thinking", NULL);
	st_buf sys = {0};
	system_prompt(&sys, a->ws->dir, a->ws->sb != NULL, !a->net, a->bash_timeout);
	size_t nt;
	const st_tool_spec *tools = st_agent_tools(&nt);
	st_model_request req = {
		.model = S(r->model),
		.system = {sys.p, sys.n},
		.messages = a->conv,
		.n_messages = a->n_conv,
		.tools = (st_tool_spec *)tools,
		.n_tools = nt,
		.max_tokens = a->max_tokens,
	};
	struct callctx *c = st_xcalloc(1, sizeof *c);
	c->a = a;
	st_llm_handler h = {.ud = c, .on_delta = on_delta, .on_finish = turn_finish};
	meter_begin(a->meter);
	r->llm = c;
	r->phase = PH_TURN;
	c->call = st_llm_stream(a->loop, &req, &h);
	st_buf_free(&sys);
	if (!c->call) {
		meter_end(a->meter, NULL);
		r->llm = NULL;
		free(c);
		char m[600];
		snprintf(m, sizeof m, "%s", st_errmsg());
		emit_error(a, r->op, "model", m, false);
		char d[700];
		snprintf(d, sizeof d, "model call: %s", m);
		finish_run(a, "failed", d);
	}
}

static void retry_fire(st_loop *l, void *ud)
{
	struct agent *a = ud;
	a->cur->retry_timer = 0;
	a->cur->phase = PH_TURN;
	if (a->cur->cancelled) {
		finish_run(a, "cancelled", NULL);
		return;
	}
	start_turn(a);
}

static void turn_finish(void *ud, const st_done *done, const st_message *assistant,
			const st_error *err)
{
	struct callctx *c = ud;
	struct agent *a = c->a;
	free(c);
	if (!a)
		return; /* the agent stopped meanwhile */
	struct run *r = a->cur;
	r->llm = NULL;
	meter_end(a->meter, done ? &done->usage : NULL);
	if (r->cancelled) {
		finish_run(a, "cancelled", NULL);
		return;
	}
	if (err) {
		char msg[1024];
		snprintf(msg, sizeof msg, "%.*s: %.*s", (int)err->code.n, err->code.p, (int)err->message.n,
			 err->message.p);
		if (err->retryable && r->attempt < MAX_RETRIES) {
			int64_t delay = RETRY_BASE_NS << r->attempt;
			char m[1200];
			snprintf(m, sizeof m, "%s; retry %d/%d in %lldms", msg, r->attempt + 1, MAX_RETRIES,
				 (long long)(delay / 1000000));
			st_error retry = *err;
			retry.code = S("retry");
			retry.message = S(m);
			retry.retryable = true;
			emit(a, r->op, ST_KIND_ERROR, &retry);
			r->attempt++;
			r->phase = PH_RETRY;
			r->retry_timer = st_loop_timer(a->loop, delay, retry_fire, a);
			return;
		}
		emit(a, r->op, ST_KIND_ERROR, err);
		char d[1100];
		snprintf(d, sizeof d, "model call: %s", msg);
		finish_run(a, "failed", d);
		return;
	}
	r->attempt = 0;
	emit(a, r->op, ST_KIND_DONE, done);
	if (assistant && assistant->n_parts)
		append_assistant(a, assistant);
	st_arena_free(r->turn);
	r->turn = st_arena_new(4096);
	size_t n = 0;
	for (size_t i = 0; assistant && i < assistant->n_parts; i++)
		n += str_is(assistant->parts[i].type, "tool_call");
	if (!n) {
		if (++r->nudges > MAX_NUDGES) {
			char d[96];
			snprintf(d, sizeof d, "model ended %d consecutive turns without calling a tool",
				 r->nudges);
			finish_run(a, "failed", d);
			return;
		}
		append_user_text(a, nudge);
		r->phase = PH_TURN;
		kick(a);
		return;
	}
	r->nudges = 0;
	r->calls = st_arena_alloc(r->turn, n * sizeof *r->calls);
	r->results = st_arena_alloc(r->turn, n * sizeof *r->results);
	r->n_calls = r->n_results = r->next = 0;
	for (size_t i = 0; i < assistant->n_parts; i++) {
		const st_part *p = &assistant->parts[i];
		if (!str_is(p->type, "tool_call"))
			continue;
		st_part *q = &r->calls[r->n_calls++];
		*q = (st_part){.type = S("tool_call")};
		q->call_id = (st_str){st_arena_strndup(r->turn, p->call_id.p, p->call_id.n), p->call_id.n};
		q->name = (st_str){st_arena_strndup(r->turn, p->name.p, p->name.n), p->name.n};
		q->args = (st_str){st_arena_strndup(r->turn, p->args.p, p->args.n), p->args.n};
	}
	r->phase = PH_TOOLS;
	kick(a);
}

/* Execute the turn's calls in order; async tools (bash, done) resume via
 * kick. Arguments are validated first; invalid calls have no effect. */
static void run_tools(struct agent *a)
{
	struct run *r = a->cur;
	while (r->next < r->n_calls) {
		const st_part *call = &r->calls[r->next];
		char name[64];
		snprintf(name, sizeof name, "%.*s", (int)call->name.n, call->name.p);
		if (r->cancelled) {
			complete_toolf(a, "cancelled", "not run: the task was cancelled");
			continue;
		}
		if (r->end) {
			complete_toolf(a, "denied", "not run: the task already ended (%s)", r->end);
			continue;
		}
		if (st_agent_validate(name, call->args.p, call->args.n) < 0) {
			complete_toolf(a, "denied", "invalid arguments, nothing was executed: %s", st_errmsg());
			continue;
		}
		st_tool_call tc = {call->call_id, call->name, call->args};
		emit(a, r->op, ST_KIND_TOOL_CALL, &tc);
		emit_state(a, r->op, "tool", name);
		st_arena *ar = st_arena_new(4096);
		const st_json *args = st_json_parse(ar, call->args.p, call->args.n);
		bool async = false;
		if (!strcmp(name, "bash")) {
			tool_bash(a, args);
			async = true;
		} else if (!strcmp(name, "read")) {
			tool_read(a, args);
		} else if (!strcmp(name, "write")) {
			tool_write(a, args);
		} else if (!strcmp(name, "edit")) {
			tool_edit(a, args);
		} else {
			tool_done(a, args);
			async = r->job != NULL;
		}
		st_arena_free(ar);
		if (async)
			return;
	}
	append_user(a, r->results, r->n_results);
	bool oom = false;
	if (a->ws && a->ws->sb && st_sandbox_oom_killed(a->ws->sb, &oom) == 0 && oom) {
		/* The kernel killed every process of the sandbox: its changes
		 * are lost (spec/env.md 8.5). */
		st_buf m = {0};
		st_rt_oom_message(a->ws->sb, &m);
		finish_run(a, "failed", m.p);
		st_buf_free(&m);
		return;
	}
	if (!r->end && r->cancelled)
		r->end = "cancelled";
	if (r->end) {
		char *d = r->end_detail;
		r->end_detail = NULL;
		finish_run(a, r->end, d);
		free(d);
		return;
	}
	r->phase = PH_TURN;
	start_turn(a);
}

static void begin(struct agent *a)
{
	struct run *r = a->cur;
	if (r->phase == PH_START) {
		emit_op(a, r->op, "running", NULL);
		emit_state(a, r->op, "thinking", NULL);
	}
	const char *code = "workspace";
	int rc = ws_open(a, &code);
	if (rc == 0) {
		r->phase = PH_WS; /* ws_arrived continues */
		return;
	}
	if (rc < 0) {
		char m[600];
		snprintf(m, sizeof m, "%s", st_errmsg());
		emit_error(a, r->op, code, m, false);
		finish_run(a, "failed", m);
		return;
	}
	append_user_text(a, r->task.p);
	start_turn(a);
}

static void step(st_loop *l, void *ud)
{
	struct agent *a = ud;
	a->kick = 0;
	struct run *r = a->cur;
	if (!r)
		return;
	if (r->cancelled && r->phase != PH_TOOLS) {
		finish_run(a, "cancelled", NULL);
		return;
	}
	switch (r->phase) {
	case PH_START:
		begin(a);
		break;
	case PH_TURN:
		start_turn(a);
		break;
	case PH_TOOLS:
		if (!r->bash && !r->job)
			run_tools(a);
		break;
	case PH_IDLE:
	case PH_WS:
	case PH_RETRY:
		break;
	}
}

/* ---- cancel ---- */

static void cancel(struct agent *a, const st_control *b)
{
	struct run *r = a->cur;
	if (!r)
		return;
	bool match = !b->target.n || str_is(b->target, a->name) || str_is(b->target, r->op);
	if (!match || r->cancelled)
		return;
	r->cancelled = true;
	for (size_t i = 0; i < a->n_pending; i++) {
		char d[ST_ID_LEN + 64];
		snprintf(d, sizeof d, "cancelled with %s", r->op);
		emit_op(a, a->pending[i].op, "cancelled", d);
		free(a->pending[i].op);
		free(a->pending[i].text);
	}
	a->n_pending = 0;
	if (r->llm) {
		st_llm_cancel(r->llm->call); /* turn_finish arrives deferred */
		return;
	}
	if (r->phase == PH_RETRY) {
		st_loop_cancel_timer(a->loop, r->retry_timer);
		finish_run(a, "cancelled", NULL);
		return;
	}
	if (r->bash) {
		restart_shell(a);
		bash_end(a, "cancelled", -1, "\n[cancelled by the user; shell restarted]");
		return;
	}
	if (r->job) {
		vjob_cancel(r->job, false);
		r->job = NULL;
		complete_toolf(a, "cancelled", "cancelled while judging");
		r->end = "cancelled";
		r->phase = PH_TOOLS;
	}
	kick(a);
}

/* ---- sandbox requests and on-demand judging ---- */

static void apply(struct agent *a, const char *op, const st_apply *b)
{
	if (!a->sandbox) {
		char m[300];
		snprintf(m, sizeof m, "%s runs without a sandbox: its changes are already on disk", a->name);
		emit_error(a, op, "no_sandbox", m, false);
		return;
	}
	if (!a->ws) {
		st_applied ap = {S(a->name), 0, b->dest};
		emit(a, op, ST_KIND_APPLIED, &ap);
		return;
	}
	char **paths = st_xcalloc(b->n_paths ? b->n_paths : 1, sizeof *paths);
	for (size_t i = 0; i < b->n_paths; i++)
		paths[i] = st_xstrndup(b->paths[i].p, b->paths[i].n);
	char *dest = b->dest.n ? st_xstrndup(b->dest.p, b->dest.n) : NULL;
	long n = st_sandbox_apply(a->ws->sb, b->n_paths ? (const char *const *)paths : NULL,
				  b->n_paths, dest);
	if (n < 0) {
		emit_error(a, op, "apply", st_errmsg(), false);
	} else {
		st_applied ap = {S(a->name), n, S(dest ? dest : a->ws->dir)};
		emit(a, op, ST_KIND_APPLIED, &ap);
	}
	for (size_t i = 0; i < b->n_paths; i++)
		free(paths[i]);
	free(paths);
	free(dest);
}

static void ondemand_cb(void *ud, const st_verdict *v, const st_check_result *res, size_t n_res,
			const char *err, const st_done *done)
{
	struct ondemand *o = ud;
	struct agent *a = o->a;
	if (err)
		emit_judge_error(a, o->op, err, done);
	else
		emit(a, o->op, ST_KIND_VERDICT, v);
	for (struct ondemand **p = &a->ods; *p; p = &(*p)->next) {
		if (*p == o) {
			*p = o->next;
			break;
		}
	}
	free(o->op);
	free(o);
}

/* `/judge`: evaluate the last finished task as it stands now. */
static void judge_on_demand(struct agent *a, const char *op, const st_judge_request *req)
{
	char m[300];
	if (a->cur) {
		snprintf(m, sizeof m, "%s is running a task; cancel it or wait before judging", a->name);
		emit_error(a, op, "busy", m, true);
		return;
	}
	if (!a->ws || (!a->last && !req->task.n)) {
		snprintf(m, sizeof m, "%s has not worked on a task yet", a->name);
		emit_error(a, op, "nothing_to_judge", m, false);
		return;
	}
	st_change *ch = NULL;
	size_t n = 0;
	st_judge_files files = {0};
	if (ws_changes(a->ws, &ch, &n, &files) < 0) {
		emit_error(a, op, "sandbox", st_errmsg(), false);
		st_judge_files_free(&files);
		return;
	}
	if (!a->judge) {
		st_arena *ar = st_arena_new(4096);
		st_verdict v;
		st_judge_mechanical(&files.added, ar, &v);
		emit(a, op, ST_KIND_VERDICT, &v);
		st_arena_free(ar);
	} else {
		static struct run empty;
		const struct run *last = a->last ? a->last : &empty;
		st_judge_request q = *req;
		if (!q.rubric.n_criteria)
			q.rubric = *st_judge_default_rubric();
		if (!q.task.n)
			q.task = (st_str){last->task.p, last->task.n};
		struct ondemand *o = st_xcalloc(1, sizeof *o);
		o->a = a;
		o->op = xdup(op);
		o->j = vjob_start(a, NULL, a->judge_model ? a->judge_model : a->model, &q.rubric, q.task,
				  q.evidence, last, ch, n, &files, ondemand_cb, o);
		if (!o->j) {
			emit_error(a, op, "judge", st_errmsg(), false);
			free(o->op);
			free(o);
		} else {
			o->next = a->ods;
			a->ods = o;
		}
	}
	st_changes_free(ch, n);
	st_judge_files_free(&files);
}

/* ---- actor ---- */

static void receive(st_actor *self, const st_envelope *env)
{
	struct agent *a = st_actor_state(self);
	char op[256];
	const st_str *o = env->op.n ? &env->op : &env->id;
	snprintf(op, sizeof op, "%.*s", (int)o->n, o->p);
	switch (env->kind) {
	case ST_KIND_ASK:
		ask(a, op, &env->body.ask);
		break;
	case ST_KIND_CONTROL:
		if (str_is(env->body.control.action, "cancel"))
			cancel(a, &env->body.control);
		else if (str_is(env->body.control.action, "stop"))
			st_actor_stop(self);
		break;
	case ST_KIND_DIFF:
		publish_changes(a, op);
		break;
	case ST_KIND_APPLY:
		apply(a, op, &env->body.apply);
		break;
	case ST_KIND_JUDGE_REQ:
		judge_on_demand(a, op, &env->body.judge_req);
		break;
	default:
		st_actor_unsupported(self, env);
		break;
	}
}

/* Incarnation end: abort everything in flight without callbacks, then
 * destroy the shell and the sandbox. */
static void stop(st_actor *self)
{
	struct agent *a = st_actor_state(self);
	if (a->kick)
		st_loop_cancel_timer(a->loop, a->kick);
	if (a->restart)
		st_loop_cancel_timer(a->loop, a->restart);
	struct run *r = a->cur;
	if (r) {
		if (r->llm) {
			r->llm->a = NULL;
			st_llm_cancel(r->llm->call);
			meter_abort(a->meter);
		}
		if (r->phase == PH_RETRY)
			st_loop_cancel_timer(a->loop, r->retry_timer);
		if (r->job)
			vjob_cancel(r->job, true);
		r->job = NULL;
		if (r->bash_timer)
			st_loop_cancel_timer(a->loop, r->bash_timer);
	}
	while (a->ods) {
		struct ondemand *o = a->ods;
		a->ods = o->next;
		vjob_cancel(o->j, true);
		free(o->op);
		free(o);
	}
	if (a->ws_req)
		st_rt_cancel(a->ws_req);
	ws_free(a->ws_pending);
	ws_free(a->ws);
	run_free(a->cur);
	run_free(a->last);
	for (size_t i = 0; i < a->n_pending; i++) {
		free(a->pending[i].op);
		free(a->pending[i].text);
	}
	free(a->pending);
	free(a->conv);
	st_arena_free(a->conv_arena);
	meter_put(a->meter);
	free(a->name);
	free(a->model);
	free(a->judge_model);
	free(a->dir);
	free(a);
}

st_actor *st_agent_spawn(st_system *sys, const st_agent_config *cfg)
{
	struct agent *a = st_xcalloc(1, sizeof *a);
	a->sys = sys;
	a->loop = st_system_loop(sys);
	a->name = xdup(cfg->name ? cfg->name : "agent");
	const st_config *conf = cfg->conf ? cfg->conf : st_config_current();
	a->conf = *conf;
	if (!cfg->conf)
		a->conf.sandbox.root = "host"; /* Go: config.Default() with the host root */
	a->rt = cfg->rt;
	a->model = xdup(cfg->model ? cfg->model : conf->model);
	a->judge_model = *conf->judge.model ? xdup(conf->judge.model) : NULL;
	a->dir = xdup(cfg->dir);
	a->judge = conf->judge.enabled;
	a->spec_checks = conf->judge.spec_checks;
	a->max_failures = conf->judge.max_failures;
	a->sandbox = conf->sandbox.enabled;
	a->net = conf->sandbox.network;
	a->size = conf->sandbox.size_bytes;
	a->size_pct = conf->sandbox.size_percent;
	a->max_tokens = conf->agent.max_tokens;
	a->bash_timeout = conf->agent.bash_timeout;
	a->conv_arena = st_arena_new(65536);
	a->meter = meter_get(sys);
	a->self = st_actor_spawn(sys, a->name, receive, stop, a, NULL);
	if (!a->self) {
		meter_put(a->meter);
		st_arena_free(a->conv_arena);
		free(a->name);
		free(a->model);
		free(a->judge_model);
		free(a->dir);
		free(a);
		return NULL;
	}
	return a->self;
}

/* ============================================================ sting ask */
#include "sting/trajectory.h"

#define DIM "\x1b[2m"
#define BOLD "\x1b[1m"
#define RESET "\x1b[0m"
/* Ignored changes listed by name at most (the terminal's /diff uses the
 * same bound). */
#define MAX_IGNORED_SHOWN 10

struct ask_cli {
	st_loop *loop;
	st_system *sys;
	st_signals *signals;
	int sigfd;
	uint64_t subscription;
	st_address addr;
	char op[ST_ID_LEN + 1];
	bool apply;
	bool mid_line;
	char channel[16];
	char state[16], *detail;
	bool have_verdict, pass;
	char *rubric, *judge;
	st_change *changes;
	size_t n_changes;
	bool have_changes, applying, applied, apply_failed;
	long applied_count;
	char *applied_dest;
	st_usage usage;
	st_token_rate rate;
	bool overflow;
	st_trajectory *trajectory;
	bool trajectory_failed;
};

static void cli_flush_line(struct ask_cli *c)
{
	if (c->mid_line) {
		fputc('\n', stdout);
		c->mid_line = false;
	}
}

static void cli_line(struct ask_cli *c, const char *fmt, ...) ST_PRINTF(2, 3);
static void cli_line(struct ask_cli *c, const char *fmt, ...)
{
	cli_flush_line(c);
	va_list ap;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	fputc('\n', stdout);
	fflush(stdout);
}

/* Bytes of s[0..n) to print when clipping to max bytes: never splits a
 * UTF-8 character (Go clipBytes). */
static size_t utf8_cut(const char *s, size_t n, size_t max)
{
	if (n <= max)
		return n;
	while (max && ((unsigned char)s[max] & 0xc0) == 0x80)
		max--;
	return max;
}

static void cli_result(struct ask_cli *c, const st_tool_result *r)
{
	size_t lines = line_count(r->output.p, r->output.n);
	cli_line(c, DIM "⎿ %.*s, %zu lines" RESET, (int)r->status.n, r->status.p, lines);
	size_t n = r->output.n;
	while (n && r->output.p[n - 1] == '\n')
		n--;
	const char *p = r->output.p;
	size_t shown = 0, total = n ? line_count(p, n) : 0;
	while (n && shown < 12) {
		const char *nl = memchr(p, '\n', n);
		size_t len = nl ? (size_t)(nl - p) : n;
		printf(DIM "  %.*s%s" RESET "\n", (int)utf8_cut(p, len, 300), p, len > 300 ? "…" : "");
		shown++;
		if (!nl)
			break;
		n -= len + 1;
		p = nl + 1;
	}
	if (total > shown)
		printf(DIM "  … %zu more lines" RESET "\n", total - shown);
	fflush(stdout);
}

static void cli_verdict(struct ask_cli *c, const st_verdict *v)
{
	cli_line(c, BOLD "⚖ verdict %s" RESET " (rubric %.*s)", v->pass ? "PASS" : "FAIL",
		 (int)v->rubric.n, v->rubric.p);
	for (size_t i = 0; i < v->n_criteria; i++) {
		const st_criterion_result *r = &v->criteria[i];
		size_t n = r->evidence.n > 240 ? 240 : r->evidence.n;
		char *ev = st_xstrndup(r->evidence.p, n);
		for (char *q = ev; *q; q++)
			if (*q == '\n')
				*q = ' ';
		printf("  %-17.*s %-7.*s %s%s\n", (int)r->id.n, r->id.p, (int)r->result.n, r->result.p, ev,
		       r->evidence.n > 240 ? "…" : "");
		free(ev);
	}
	fflush(stdout);
	c->have_verdict = true;
	c->pass = v->pass;
	free(c->rubric);
	free(c->judge);
	c->rubric = st_xstrndup(v->rubric.p, v->rubric.n);
	c->judge = st_xstrndup(v->model.p, v->model.n);
}

static void cli_event(void *ud, const st_envelope *env)
{
	struct ask_cli *c = ud;
	bool mine = str_is(env->from.actor, "ask"), meter = str_is(env->from.actor, "tokens");
	if (!mine && !meter)
		return;
	if (st_trajectory_event(c->trajectory, env) < 0) {
		fprintf(stderr, "sting ask: %s\n", st_errmsg());
		c->trajectory_failed = true;
		st_loop_stop(c->loop);
	}
	switch (env->kind) {
	case ST_KIND_DELTA: {
		const st_delta *d = &env->body.delta;
		char ch[16];
		snprintf(ch, sizeof ch, "%.*s", (int)d->channel.n, d->channel.p);
		if (strcmp(ch, c->channel) && c->mid_line)
			cli_flush_line(c);
		snprintf(c->channel, sizeof c->channel, "%s", ch);
		if (!strcmp(ch, "thinking"))
			printf(DIM "%.*s" RESET, (int)d->text.n, d->text.p);
		else
			fwrite(d->text.p, 1, d->text.n, stdout);
		c->mid_line = d->text.n && d->text.p[d->text.n - 1] != '\n';
		fflush(stdout);
		break;
	}
	case ST_KIND_TOOL_CALL: {
		const st_tool_call *t = &env->body.tool_call;
		cli_line(c, DIM "⏺ %.*s %.*s%s" RESET, (int)t->name.n, t->name.p, (int)utf8_cut(t->args.p, t->args.n, 200),
			 t->args.p, t->args.n > 200 ? "…" : "");
		break;
	}
	case ST_KIND_TOOL_RESULT:
		cli_result(c, &env->body.tool_result);
		break;
	case ST_KIND_TOKEN_RATE:
		c->rate = env->body.token_rate;
		break;
	case ST_KIND_DONE:
		c->usage.input_tokens += env->body.done.usage.input_tokens;
		c->usage.output_tokens += env->body.done.usage.output_tokens;
		c->usage.cache_read_tokens += env->body.done.usage.cache_read_tokens;
		c->usage.cache_write_tokens += env->body.done.usage.cache_write_tokens;
		break;
	case ST_KIND_VERDICT:
		cli_verdict(c, &env->body.verdict);
		break;
	case ST_KIND_AGENT_STATE: {
		const st_agent_state *s = &env->body.agent_state;
		snprintf(c->state, sizeof c->state, "%.*s", (int)s->state.n, s->state.p);
		free(c->detail);
		c->detail = st_xstrndup(s->detail.p, s->detail.n);
		if (!strcmp(c->state, "done") || !strcmp(c->state, "failed") ||
		    !strcmp(c->state, "cancelled"))
			cli_line(c, BOLD "● agent %s" RESET " %s", c->state, c->detail);
		break;
	}
	case ST_KIND_ERROR:
		cli_line(c, "! %.*s: %.*s", (int)env->body.error.code.n, env->body.error.code.p,
			 (int)env->body.error.message.n, env->body.error.message.p);
		if (c->applying && !c->applied) {
			c->apply_failed = true;
			st_loop_stop(c->loop);
		}
		break;
	case ST_KIND_CHANGES: {
		if (!str_is(env->op, c->op) || !c->state[0] || c->have_changes)
			break;
		const st_changes *ch = &env->body.changes;
		c->changes = st_xcalloc(ch->n_entries ? ch->n_entries : 1, sizeof *c->changes);
		for (size_t i = 0; i < ch->n_entries; i++)
			c->changes[i] = (st_change){{st_xstrndup(ch->entries[i].path.p, ch->entries[i].path.n),
						     ch->entries[i].path.n},
						    ch->entries[i].op, ch->entries[i].size,
						    ch->entries[i].ignored};
		for (size_t i = 0; i < ch->n_entries; i++) {
			const char *op = str_is(ch->entries[i].op, "add")      ? "add"
					 : str_is(ch->entries[i].op, "modify") ? "modify"
					 : str_is(ch->entries[i].op, "delete") ? "delete"
									       : "opaque";
			c->changes[i].op = S(op);
		}
		c->n_changes = ch->n_entries;
		c->have_changes = true;
		if (c->apply && !strcmp(c->state, "done")) {
			c->applying = true;
			st_apply ap = {S("ask"), NULL, 0, {0}};
			st_send(c->sys, st_envelope_new((st_address){S("cli"), 0}, c->addr, c->op,
							ST_KIND_APPLY, &ap));
		} else {
			st_loop_stop(c->loop);
		}
		break;
	}
	case ST_KIND_APPLIED:
		c->applied = true;
		c->applied_count = (long)env->body.applied.count;
		c->applied_dest = st_xstrndup(env->body.applied.dest.p, env->body.applied.dest.n);
		st_loop_stop(c->loop);
		break;
	default:
		break;
	}
}

static void cli_overflow(void *ud)
{
	struct ask_cli *c = ud;
	c->overflow = true;
	st_loop_stop(c->loop);
}

static void cli_signal(st_loop *l, int fd, uint32_t ev, void *ud)
{
	struct ask_cli *c = ud;
	int sig, result;
	while ((result = st_signals_next(c->signals, &sig)) == 1) {
		fprintf(stderr, "\nsting ask: cancelling…\n");
		st_trajectory_cancel(c->trajectory);
		st_control ctl = {S("cancel"), S(c->op)};
		st_send(c->sys, st_envelope_new((st_address){S("cli"), 0}, c->addr, NULL, ST_KIND_CONTROL,
						&ctl));
	}
	if (result < 0) {
		c->overflow = true;
		st_loop_stop(l);
	}
}

/* After st_system_free the agent shells are being killed; keep the loop
 * running until they are reaped (no child left), at most 3 s. */
static void drain_check(st_loop *l, void *ud)
{
	int64_t *until = ud;
	siginfo_t si;
	if ((waitid(P_ALL, 0, &si, WEXITED | WNOHANG | WNOWAIT) < 0 && errno == ECHILD && !st_child_pending()) ||
	    st_mono_ns() > *until) {
		st_loop_stop(l);
		return;
	}
	st_loop_timer(l, 10000000, drain_check, ud);
}

static void drain_children(st_loop *l)
{
	int64_t until = st_mono_ns() + 3000000000LL;
	st_loop_timer(l, 0, drain_check, &until);
	st_loop_run(l);
}

static void cli_cleanup(struct ask_cli *c)
{
	if (c->sigfd >= 0)
		st_loop_del_fd(c->loop, c->sigfd);
	if (c->sys) {
		st_unsubscribe(c->sys, c->subscription);
		st_system_free(c->sys);
		c->sys = NULL;
		drain_children(c->loop);
	}
	/* Keep signals blocked until child draining can no longer run callbacks. */
	st_signals_close(c->signals, true);
	st_loop_free(c->loop);
	st_trajectory_free(c->trajectory);
	st_changes_free(c->changes, c->n_changes);
	free(c->detail);
	free(c->rubric);
	free(c->judge);
	free(c->applied_dest);
}

static void ask_usage(const char *model)
{
	fprintf(stderr,
		"usage: sting ask [--model provider/model] [--dir D] [--no-judge] [--apply] "
		"[--no-sandbox] [--no-net] [--trajectory DIR] \"task\"\n"
		"  -apply\n"
		"    \tdump the sandbox to disk when the task passes\n"
		"  -dir string\n"
		"    \tproject directory the sandbox overlays (default \".\")\n"
		"  -model string\n"
		"    \tmodel as provider/model (default \"%s\")\n"
		"  -no-judge\n"
		"    \tskip the rubric model call: done is checked mechanically only\n"
		"  -no-net\n"
		"    \tno network for the agent: own network namespace (also cuts off the host's abstract Unix sockets)\n"
		"  -trajectory string\n"
		"    \twrite a private ATIF-v1.7 trajectory.json in DIR\n"
		"  -no-sandbox\n"
		"    \trun directly on --dir (writes hit the disk immediately)\n",
		model);
}

int cmd_ask(int argc, char **argv)
{
	/* the flags are the top configuration layer (spec/config.md) */
	st_config conf = *st_config_current();
	st_agent_config cfg = {.name = "ask", .dir = ".", .conf = &conf};
	bool apply = false, no_sandbox = false, no_net = false;
	const char *trajectory_dir = NULL;
	st_buf task = {0};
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
#define IS(lit) (nl == sizeof(lit) - 1 && !strncmp(name, lit, nl))
		if ((IS("model") || IS("dir") || IS("trajectory")) && !val) {
			if (i + 1 >= argc) {
				fprintf(stderr, "flag needs an argument: -%.*s\n", (int)nl, name);
				ask_usage(conf.model);
				return 2;
			}
			val = argv[++i];
		}
		if (IS("h") || IS("help")) {
			ask_usage(conf.model);
			return 2;
		} else if (IS("model")) {
			conf.model = val;
		} else if (IS("dir")) {
			cfg.dir = val;
		} else if (IS("trajectory")) {
			trajectory_dir = val;
		} else if (IS("no-judge") && !val) {
			conf.judge.enabled = false;
		} else if (IS("apply") && !val) {
			apply = true;
		} else if (IS("no-sandbox") && !val) {
			conf.sandbox.enabled = false;
			no_sandbox = true;
		} else if (IS("no-net") && !val) {
			conf.sandbox.network = false;
			no_net = true;
		} else {
			fprintf(stderr, "flag provided but not defined: -%.*s\n", (int)nl, name);
			ask_usage(conf.model);
			return 2;
		}
#undef IS
	}
	for (; i < argc; i++) {
		if (task.n)
			st_buf_putc(&task, ' ');
		st_buf_puts(&task, argv[i]);
	}
	size_t ts = 0, tn = task.n ? st_trim_space(task.p, task.n, &ts) : 0; /* Go strings.TrimSpace */
	if (!tn) {
		ask_usage(conf.model);
		st_buf_free(&task);
		return 2;
	}
	if (apply && !conf.sandbox.enabled) {
		fprintf(stderr, "sting ask: --apply needs the sandbox (without it changes are already on disk)\n");
		st_buf_free(&task);
		return 2;
	}
	if (no_net && no_sandbox) {
		fprintf(stderr, "sting ask: --no-net needs the sandbox\n");
		st_buf_free(&task);
		return 2;
	}
	int64_t began = st_mono_ns();
	struct ask_cli c = {.apply = apply, .sigfd = -1};
	if (trajectory_dir && *trajectory_dir) {
		c.trajectory = st_trajectory_open(trajectory_dir, conf.model, (st_str){task.p + ts, tn});
		if (!c.trajectory) {
			fprintf(stderr, "sting ask: %s\n", st_errmsg());
			st_buf_free(&task);
			return 1;
		}
	}
	c.loop = st_loop_new();
	/* Acquire before actor workers, which must inherit the blocked set. */
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGINT);
	sigaddset(&set, SIGTERM);
	c.signals = st_signals_new(&set);
	if (!c.signals)
		goto startup_failed;
	c.sigfd = st_signals_fd(c.signals);
	if (st_loop_add_fd(c.loop, c.sigfd, ST_EV_READ, cli_signal, &c) < 0)
		goto startup_failed;
	c.sys = st_system_new(c.loop);
	c.subscription = st_subscribe(c.sys, 1 << 14, cli_event, cli_overflow, &c);
	st_actor *agent = st_agent_spawn(c.sys, &cfg);
	if (!agent) {
		goto startup_failed;
	}
	c.addr = st_actor_address(agent);
	st_new_id(c.op);
	st_ask ask_body = {{task.p + ts, tn}, {0}, S(conf.model)};
	if (st_send(c.sys, st_envelope_new((st_address){S("cli"), 0}, c.addr, c.op, ST_KIND_ASK,
					   &ask_body)) < 0) {
		goto startup_failed;
	}
	st_loop_run(c.loop);
	cli_flush_line(&c);
	if (c.overflow)
		fprintf(stderr, "sting ask: event stream overflowed; transcript incomplete\n");
	printf("\n" BOLD "── result ──" RESET "\n");
	printf("state: %s", c.state);
	if (c.detail && c.detail[0])
		printf(" (%s)", c.detail);
	printf("\n");
	if (c.have_verdict) {
		printf("verdict: %s (rubric %s", c.pass ? "PASS" : "FAIL", c.rubric);
		if (c.judge && c.judge[0])
			printf(", judge %s", c.judge);
		printf(")\n");
	}
	size_t n_ignored = 0;
	for (size_t k = 0; k < c.n_changes; k++)
		n_ignored += c.changes[k].ignored;
	printf("changes (%zu):\n", c.n_changes - n_ignored);
	for (size_t k = 0; k < c.n_changes; k++) {
		if (c.changes[k].ignored)
			continue;
		printf("  %-6s %s", c.changes[k].op.p, c.changes[k].path.p);
		if (c.changes[k].size > 0)
			printf(" (%lld bytes)", (long long)c.changes[k].size);
		printf("\n");
	}
	if (n_ignored) {
		printf(DIM "ignored, not applied (%zu):\n", n_ignored);
		size_t shown = 0;
		for (size_t k = 0; k < c.n_changes; k++) {
			if (!c.changes[k].ignored)
				continue;
			if (shown == MAX_IGNORED_SHOWN) {
				printf("  … %zu more\n", n_ignored - shown);
				break;
			}
			printf("  %-6s %s\n", c.changes[k].op.p, c.changes[k].path.p);
			shown++;
		}
		fputs(RESET, stdout);
	}
	if (c.applied)
		printf("applied %ld changes to %s\n", c.applied_count, c.applied_dest);
	printf("tokens: agent in %lld, out %lld, cache read %lld, cache write %lld; agent+judge total in %lld, out %lld\n",
	       (long long)c.usage.input_tokens, (long long)c.usage.output_tokens,
	       (long long)c.usage.cache_read_tokens, (long long)c.usage.cache_write_tokens,
	       (long long)c.rate.total_in, (long long)c.rate.total_out);
	printf("wall: %lldms\n", (long long)((st_mono_ns() - began) / 1000000));
	fflush(stdout);
	int rc = !strcmp(c.state, "done") && c.have_verdict && c.pass && !c.overflow &&
			 !c.apply_failed
		     ? 0
		     : 1;
	int trajectory_rc = st_trajectory_finish(c.trajectory, c.state, c.detail,
	    c.overflow || c.trajectory_failed || strcmp(c.state, "done") != 0);
	if (c.trajectory_failed || trajectory_rc < 0) {
		fprintf(stderr, "sting ask: trajectory incomplete or unwritable: %s\n", st_errmsg());
		rc = 1;
	}
	cli_cleanup(&c);
	st_buf_free(&task);
	return rc;
startup_failed: {
	char message[600];
	snprintf(message, sizeof message, "%s", st_errmsg());
	fprintf(stderr, "sting ask: %s\n", message);
	if (st_trajectory_finish(c.trajectory, "failed", message, true) < 0)
		fprintf(stderr, "sting ask: %s\n", st_errmsg());
	cli_cleanup(&c);
	st_buf_free(&task);
	return 1;
}
}
