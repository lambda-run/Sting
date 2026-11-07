/* host.c - the session host (spec/protocol.md sections 3-6), independent
 * of any terminal: the persistent shell and its job queue, the agents,
 * hooks and meta-commands, requests from the session's members and
 * session.state. ui.c drives it as the owner's terminal through
 * host_terminal; `sting serve` runs it without one. Same behavior as
 * worktrees/go/host (host.go, route.go, meta.go).
 */
#include "host.h"
#include "platform.h"

#include "sting/agent.h"
#include "sting/hooks.h"
#include "sting/json.h"
#include "sting/rt.h"
#include "sting/session.h"
#include "sting/signals.h"

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "cmd.h"

/* Calls the owner's terminal, if there is one. */
#define TERM(h, fn, ...)                                              \
	do {                                                          \
		if ((h)->term)                                        \
			(h)->term->fn((h)->term->ud, ##__VA_ARGS__); \
	} while (0)

/* ---- helpers shared with ui.c ---- */

const char *host_user_name(char *buf, size_t n)
{
	const char *u = getenv("USER");
	if (u && *u)
		snprintf(buf, n, "%s", u);
	else
		snprintf(buf, n, "uid%u", (unsigned)getuid());
	return buf;
}

bool host_live(const char *path)
{
	struct sockaddr_un sa = {.sun_family = AF_UNIX};
	if (strlen(path) >= sizeof sa.sun_path)
		return false;
	strcpy(sa.sun_path, path);
	int fd = st_socket_cloexec(AF_UNIX, SOCK_STREAM, 0, false);
	if (fd < 0)
		return false;
	bool ok = connect(fd, (struct sockaddr *)&sa, sizeof sa) == 0;
	close(fd);
	return ok;
}

/* ---- footprint: release code pages while idle ----
 *
 * Executable file mappings (this binary, libc, ld.so) are never written,
 * so dropping their page-table entries with MADV_DONTNEED is lossless: the
 * pages stay in the page cache and fault back in on use. Startup touches a
 * lot of code once (dynamic loading, bashrc banner, first classification)
 * and the kernel's fault-around maps 64 KiB per fault; 2 s after the last
 * frame the idle process gives those pages back. Only r-xp mappings are
 * touched: relocated (RELRO) and data pages are private copies and stay.
 * Linux-only optimization: Darwin does not parse /proc or discard executable
 * mappings by guessing Mach VM semantics. Its native VM manages those pages. */
static st_loop *trim_loop;
static uint64_t trim_timer;

static void release_text(void)
{
#if defined(__linux__)
	int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	char buf[8192];
	size_t have = 0;
	for (;;) {
		ssize_t r = read(fd, buf + have, sizeof buf - 1 - have);
		if (r <= 0)
			break;
		have += (size_t)r;
		buf[have] = '\0';
		char *line = buf, *nl;
		while ((nl = strchr(line, '\n'))) {
			*nl = '\0';
			unsigned long lo, hi;
			char perms[8];
			int path_at = 0;
			if (sscanf(line, "%lx-%lx %7s %*s %*s %*s %n", &lo, &hi, perms, &path_at) == 3 &&
			    !strcmp(perms, "r-xp") && path_at > 0 && line[path_at] == '/')
				madvise((void *)lo, hi - lo, MADV_DONTNEED);
			line = nl + 1;
		}
		have = (size_t)(buf + have - line);
		memmove(buf, line, have);
	}
	close(fd);
#endif
}

static void on_trim(st_loop *l, void *ud)
{
	trim_timer = 0;
	release_text();
}

void host_trim_kick(void)
{
	if (!trim_loop)
		return;
	if (trim_timer)
		st_loop_cancel_timer(trim_loop, trim_timer);
	trim_timer = st_loop_timer(trim_loop, 2LL * 1000000000, on_trim, NULL);
}

void host_trim_start(st_loop *l)
{
#if defined(__linux__)
	trim_loop = l;
	host_trim_kick();
#else
	(void)l;
#endif
}

void host_trim_stop(void)
{
	trim_loop = NULL;
	trim_timer = 0;
}

/* Counts the changes /apply writes: the ones not ignored. */
int64_t host_applicable(const st_changes *c)
{
	int64_t n = 0;
	for (size_t i = 0; i < c->n_entries; i++)
		n += !c->entries[i].ignored;
	return n;
}

/* ---- meta-commands ---- */

static const char *const meta_names[] = {"help", "quit", "agents", "spawn", "stop", "diff", "apply",
					 "judge", "model", "login", "providers", "accounts", "logout", "usage", "check", "hook", "env", "commit"};

/* A line whose exact first word is a meta-command (no newlines). */
bool parse_meta(const char *text, size_t n, meta_cmd *out)
{
	while (n && (*text == ' ' || *text == '\t'))
		text++, n--;
	while (n && (text[n - 1] == ' ' || text[n - 1] == '\t'))
		n--;
	if (!n || text[0] != '/' || memchr(text, '\n', n))
		return false;
	char *store = st_xstrndup(text + 1, n - 1);
	char **f = NULL;
	size_t k = 0;
	for (char *p = store;;) {
		while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\v' || *p == '\f')
			p++;
		if (!*p)
			break;
		char *start = p;
		while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\v' && *p != '\f')
			p++;
		bool end = !*p;
		*p = '\0';
		f = st_xrealloc(f, (k + 1) * sizeof *f);
		f[k++] = start;
		if (end)
			break;
		p++;
	}
	bool ok = false;
	for (size_t i = 0; k && i < ST_ARRAY_LEN(meta_names); i++)
		ok |= !strcmp(f[0], meta_names[i]);
	if (!ok) {
		free(f);
		free(store);
		return false;
	}
	if (out) {
		*out = (meta_cmd){f[0], f + 1, k - 1, store};
		out->args = f; /* f[0] is the name; args start at f + 1 */
	} else {
		free(f);
		free(store);
	}
	return true;
}

void meta_free(meta_cmd *m)
{
	free(m->args);
	free(m->store);
}

static char *join_args(char **args, size_t n)
{
	st_buf b = {0};
	for (size_t i = 0; i < n; i++)
		st_buf_printf(&b, "%s%s", i ? " " : "", args[i]);
	if (!b.p)
		st_buf_put(&b, "", 0);
	return b.p;
}

static bool shell_safe(const char *s)
{
	if (!*s)
		return false;
	for (; *s; s++) {
		char c = *s;
		if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
		      strchr("_./:@%+=-", c)))
			return false;
	}
	return true;
}

static void shell_quote(st_buf *b, const char *s)
{
	if (shell_safe(s)) {
		st_buf_puts(b, s);
		return;
	}
	st_buf_putc(b, '\'');
	for (; *s; s++) {
		if (*s == '\'')
			st_buf_puts(b, "'\\''");
		else
			st_buf_putc(b, *s);
	}
	st_buf_putc(b, '\'');
}

/* Strip escape sequences (Go ansi regexp) and CRLF -> LF. */
static void strip_ansi(st_buf *out, const char *p, size_t n)
{
	for (size_t i = 0; i < n;) {
		unsigned char c = (unsigned char)p[i];
		if (c == 0x1b && i + 1 < n) {
			unsigned char d = (unsigned char)p[i + 1];
			if (d == '[') {
				size_t j = i + 2;
				while (j < n && p[j] >= 0x30 && p[j] <= 0x3f)
					j++;
				while (j < n && p[j] >= 0x20 && p[j] <= 0x2f)
					j++;
				if (j < n && p[j] >= 0x40 && p[j] <= 0x7e) {
					i = j + 1;
					continue;
				}
			} else if (d == ']') {
				size_t j = i + 2;
				while (j < n && p[j] != 0x07 && p[j] != 0x1b)
					j++;
				if (j < n && p[j] == 0x07) {
					i = j + 1;
					continue;
				}
				if (j + 1 < n && p[j] == 0x1b && p[j + 1] == '\\') {
					i = j + 2;
					continue;
				}
			} else if ((d >= '@' && d <= 'Z') || d == '\\' || d == ']' || d == '^' || d == '_') {
				i += 2;
				continue;
			}
		}
		if (c == '\r' && i + 1 < n && p[i + 1] == '\n') {
			i++;
			continue;
		}
		st_buf_putc(out, (char)c);
		i++;
	}
}

/* ---- the session host (Go host/host.go) ---- */

struct job {
	char *cmd, *principal;
	bool hook;
	struct job *next;
};

struct host {
	st_loop *loop;
	st_system *sys;
	st_shell *sh;
	st_host_env *env;
	st_hooks *hooks;
	char *model, *session, *principal, *dir;
	const host_terminal *term; /* the owner's terminal; NULL when headless */
	st_config conf;            /* the configuration with the session's flags applied */
	st_address self;
	st_actor *ui;
	uint64_t sub;
	st_session *sess;
	bool started;
	bool ready;                /* host_ready: the terminal and the shell are up */
	st_envelope **early;       /* member envelopes that arrived while the shell started */
	size_t n_early;
	st_envelope **early_bus;   /* bus events published meanwhile, handled once ready */
	size_t n_early_bus;
	st_buf startup;
	int sigfd;
	st_signals *signals;
	bool signal_stop;          /* deliberate headless shutdown, not startup failure */

	struct job *queue, *queue_tail, *running;
	char *last_cmd;
	st_buf last_out;

	char **fg; /* default-agent operations still running */
	size_t nfg;
	int agent_seq;
	char **agents;
	char **agent_states;    /* last agent.state, NULL = idle */
	int64_t *agent_changes; /* changes /apply would write */
	size_t nagents;

	st_buf state_key; /* the last session.state published, as compared bytes */
	bool state_sent;

	int exit;
	bool done;
	bool sh_exited; /* bash has exited (on_sh_exit) */
	bool closing;   /* host_free waits for bash to finish ~/.bash_logout */

	st_rt *rt;      /* sandboxes of the session (NULL with sandbox.enabled = false) */
	struct commit_ctx *commits; /* /commit runs in the background */
};

static void host_pub(host *h, const char *principal, const char *op, st_kind kind, const void *body)
{
	st_envelope *e = st_envelope_new(h->self, A(NULL), op, kind, body);
	if (principal && *principal)
		e->principal = (st_str){st_arena_strndup(e->arena, principal, strlen(principal)), strlen(principal)};
	/* Input is control traffic, but PTY output is drawn directly. Draw the
	 * owner's routed line before dispatch so output cannot overtake it.
	 * Inputs received during startup are deferred until host_ready. */
	if (kind == ST_KIND_ROUTE && h->ready)
		TERM(h, render, e);
	st_publish(h->sys, e);
}

void host_error(host *h, const char *code, const char *msg)
{
	st_error e = {.code = S(code), .message = S(msg)};
	host_pub(h, NULL, NULL, ST_KIND_ERROR, &e);
}

void host_quit(host *h, int code)
{
	h->exit = code;
	h->done = true;
	st_loop_stop(h->loop);
}

/* Publishes a notice: every member's terminal shows it (Go say). */
static void host_say(host *h, const char *text)
{
	st_notice b = {S(text)};
	host_pub(h, NULL, NULL, ST_KIND_NOTICE, &b);
}

static void state_key_put(st_buf *k, const char *s)
{
	s = s ? s : "";
	st_buf_put(k, s, strlen(s) + 1);
}

/* Publishes session.state when it differs from the last one published, or
 * always when force (a member joined and needs it) (Go publishState). */
static void publish_state(host *h, bool force)
{
	const st_shell_state *st = st_shell_last_state(h->sh);
	if (!st || !h->sys)
		return;
	st_buf key = {0};
	state_key_put(&key, h->model);
	state_key_put(&key, st->cwd);
	state_key_put(&key, st->path);
	for (size_t i = 0; i < st->n_functions; i++)
		state_key_put(&key, st->functions[i]);
	st_buf_putc(&key, '\x01');
	for (size_t i = 0; i < st->n_aliases; i++)
		state_key_put(&key, st->aliases[i]);
	if (!force && h->state_sent && key.n == h->state_key.n && !memcmp(key.p, h->state_key.p, key.n)) {
		st_buf_free(&key);
		return;
	}
	st_buf_free(&h->state_key);
	h->state_key = key;
	h->state_sent = true;
	st_str *fn = st_xcalloc(st->n_functions + 1, sizeof *fn);
	for (size_t i = 0; i < st->n_functions; i++)
		fn[i] = S(st->functions[i]);
	st_str *al = st_xcalloc(st->n_aliases + 1, sizeof *al);
	for (size_t i = 0; i < st->n_aliases; i++)
		al[i] = S(st->aliases[i]);
	st_session_state b = {S(h->model), S(st->cwd ? st->cwd : ""), S(st->path ? st->path : ""),
			      fn, st->n_functions, al, st->n_aliases};
	host_pub(h, NULL, NULL, ST_KIND_SESSION, &b);
	free(fn);
	free(al);
}

static ssize_t agent_index(host *h, st_str name)
{
	for (size_t i = 0; i < h->nagents; i++)
		if (str_is(name, h->agents[i]))
			return (ssize_t)i;
	return -1;
}

static bool has_agent(host *h, const char *name)
{
	for (size_t i = 0; i < h->nagents; i++)
		if (!strcmp(h->agents[i], name))
			return true;
	return false;
}

static void host_send(host *h, const char *to, const char *op, const char *principal, st_kind kind, const void *body)
{
	st_envelope *e = st_envelope_new(h->self, A(to), op, kind, body);
	if (principal && *principal)
		e->principal = (st_str){st_arena_strndup(e->arena, principal, strlen(principal)), strlen(principal)};
	if (st_send(h->sys, e) < 0) {
		char msg[512];
		snprintf(msg, sizeof msg, "%s: %s", to, st_errmsg());
		host_error(h, "send", msg);
	}
}

static void fg_add(host *h, const char *op)
{
	h->fg = st_xrealloc(h->fg, (h->nfg + 1) * sizeof *h->fg);
	h->fg[h->nfg++] = st_xstrndup(op, strlen(op));
}

static bool fg_take(host *h, st_str op)
{
	for (size_t i = 0; i < h->nfg; i++) {
		if (str_is(op, h->fg[i])) {
			free(h->fg[i]);
			h->fg[i] = h->fg[--h->nfg];
			return true;
		}
	}
	return false;
}

static int spawn_agent(host *h, const char *name)
{
	st_agent_config cfg = {.name = name, .model = h->model, .dir = h->dir, .conf = &h->conf, .rt = h->rt};
	if (!st_agent_spawn(h->sys, &cfg))
		return -1;
	h->agents = st_xrealloc(h->agents, (h->nagents + 1) * sizeof *h->agents);
	h->agent_states = st_xrealloc(h->agent_states, (h->nagents + 1) * sizeof *h->agent_states);
	h->agent_changes = st_xrealloc(h->agent_changes, (h->nagents + 1) * sizeof *h->agent_changes);
	h->agent_states[h->nagents] = NULL;
	h->agent_changes[h->nagents] = 0;
	h->agents[h->nagents++] = st_xstrndup(name, strlen(name));
	return 0;
}

static void host_ask(host *h, const char *to, const char *text, const char *principal, const char *model)
{
	char op[ST_ID_LEN + 1];
	st_new_id(op);
	if (!strcmp(to, DEFAULT_AGENT))
		fg_add(h, op);
	st_ask b = {S(text), S(to), S(model && *model ? model : h->model)};
	host_send(h, to, op, principal, ST_KIND_ASK, &b);
}

void host_cancel_agent(host *h, const char *name)
{
	st_control c = {S("cancel"), S(name)};
	host_send(h, name, NULL, h->principal, ST_KIND_CONTROL, &c);
}

static void spawn_task(host *h, int n, const char *task, const char *model, const char *principal)
{
	for (int i = 0; i < n; i++) {
		char name[32];
		do
			snprintf(name, sizeof name, "a%d", ++h->agent_seq);
		while (has_agent(h, name));
		if (spawn_agent(h, name) < 0) {
			host_error(h, "spawn", st_errmsg());
			return;
		}
		host_ask(h, name, task, principal, model);
	}
}

static void next_job(host *h);
static void meta(host *h, const char *name, char **args, size_t n, const char *principal, const char *op);

void host_dispatch(host *h, const st_route *r, const char *text, const char *principal, bool hook)
{
	if (!strcmp(r->route, "shell")) {
		/* spec/classify.md rule 1: Routed.text keeps a leading "$ ";
		 * whoever runs a shell/forced result removes it. */
		if (!strcmp(r->reason, "forced") && text[0] == '$' && text[1] == ' ')
			text += 2;
		struct job *j = st_xcalloc(1, sizeof *j);
		j->cmd = st_xstrndup(text, strlen(text));
		j->principal = st_xstrndup(principal, strlen(principal));
		j->hook = hook;
		if (h->queue_tail)
			h->queue_tail->next = j;
		else
			h->queue = j;
		h->queue_tail = j;
		next_job(h);
	} else if (!strcmp(r->route, "llm")) {
		host_ask(h, DEFAULT_AGENT, text, principal, "");
	}
}

void host_pub_routed(host *h, const char *principal, const char *op, const char *text, const st_route *r)
{
	st_str *cmds = st_xcalloc(r->n_commands + 1, sizeof *cmds);
	for (size_t i = 0; i < r->n_commands; i++)
		cmds[i] = S(r->commands[i]);
	st_routed b = {S(text), S(r->route), S(r->reason), S(r->detail), cmds, r->n_commands};
	host_pub(h, principal, op, ST_KIND_ROUTE, &b);
	free(cmds);
}

/* Publishes a meta-command line, so every member sees who typed it, and
 * runs it as operation op (Go metaLine). */
void host_meta_line(host *h, const char *text, const meta_cmd *m, const char *principal, const char *op)
{
	st_routed b = {S(text), S("none"), S("meta"), S(""), NULL, 0};
	host_pub(h, principal, op, ST_KIND_ROUTE, &b);
	meta(h, m->name, m->args + 1, m->n, principal, op);
}

static int classify(host *h, st_arena *ar, const char *text, const char *force, st_route *r)
{
	return st_classify(ar, text, strlen(text), force, st_host_env_iface(h->env), r);
}

/* Run a command as if typed with the "$ " prefix. */
static void run_shell(host *h, const char *cmd, const char *principal, bool hook)
{
	st_route r = {.route = "shell", .reason = "forced", .detail = "", .commands = NULL, .n_commands = 0};
	host_pub_routed(h, principal, NULL, cmd, &r);
	host_dispatch(h, &r, cmd, principal, hook);
}

/* A complete line as if entered by principal. */
void host_submit_text(host *h, const char *text, const char *principal)
{
	meta_cmd m;
	if (parse_meta(text, strlen(text), &m)) {
		char op[ST_ID_LEN + 1];
		st_new_id(op);
		host_meta_line(h, text, &m, principal, op);
		meta_free(&m);
		return;
	}
	st_arena *ar = st_arena_new(4096);
	st_route r;
	if (classify(h, ar, text, "", &r) == 0) {
		host_pub_routed(h, principal, NULL, text, &r);
		host_dispatch(h, &r, text, principal, false);
	} else {
		host_error(h, "classify", st_errmsg());
	}
	st_arena_free(ar);
}

/* The last command and its output, escapes removed (hooks {last}). */
static char *last_text(host *h)
{
	st_buf b = {0};
	st_buf_printf(&b, "$ %s\n", h->last_cmd ? h->last_cmd : "");
	strip_ansi(&b, h->last_out.p ? h->last_out.p : "", h->last_out.n);
	return b.p;
}

/* ---- hooks ---- */

static void hook_stack_pub(host *h, st_hook_target t, const char *principal)
{
	size_t n;
	const st_action *st = st_hooks_stack(h->hooks, t, &n);
	st_str *acts = st_xcalloc(n + 1, sizeof *acts);
	char **strs = st_xcalloc(n + 1, sizeof *strs);
	for (size_t i = 0; i < n; i++) {
		strs[i] = st_action_string(&st[i]);
		acts[i] = S(strs[i]);
	}
	st_hook_stack b = {t.slot, acts, n};
	host_pub(h, principal, NULL, ST_KIND_HOOK_STACK, &b);
	for (size_t i = 0; i < n; i++)
		free(strs[i]);
	free(strs);
	free(acts);
}

static void hook_cmd(host *h, char **args, size_t n, const char *principal)
{
	const char *usage = "/hook push SLOT action | /hook pop SLOT | /hook list";
	const char *first = n ? args[0] : "";
	if (!strcmp(first, "list")) {
		st_buf b = {0};
		for (int slot = 1; slot <= ST_HOOK_SLOTS; slot++) {
			st_hook_target t = {slot, -1};
			size_t k;
			const st_action *st = st_hooks_stack(h->hooks, t, &k);
			if (!k)
				continue;
			st_buf_printf(&b, "F%d: ", slot);
			for (size_t i = 0; i < k; i++) {
				char *s = st_action_string(&st[i]);
				st_buf_printf(&b, "%s%s", i ? " | " : "", s);
				free(s);
			}
			st_buf_putc(&b, '\n');
		}
		for (int e = 0; e < ST_HOOK_EVENTS; e++) {
			st_hook_target t = {0, e};
			size_t k;
			const st_action *st = st_hooks_stack(h->hooks, t, &k);
			if (!k)
				continue;
			st_buf_printf(&b, "%s: ", st_hook_events[e]);
			for (size_t i = 0; i < k; i++) {
				char *s = st_action_string(&st[i]);
				st_buf_printf(&b, "%s%s", i ? " | " : "", s);
				free(s);
			}
			st_buf_putc(&b, '\n');
		}
		host_say(h, b.n ? b.p : "no hooks");
		st_buf_free(&b);
		return;
	}
	if (!strcmp(first, "push")) {
		if (n < 3) {
			host_error(h, "usage", usage);
			return;
		}
		st_hook_target t;
		if (st_hook_target_parse(args[1], &t) < 0) {
			host_error(h, "hook", st_errmsg());
			return;
		}
		char *joined = join_args(args + 2, n - 2);
		st_action act;
		int rc = st_action_parse(joined, &act);
		free(joined);
		if (rc < 0) {
			host_error(h, "hook", st_errmsg());
			return;
		}
		st_hooks_push(h->hooks, t, act);
		hook_stack_pub(h, t, principal);
		return;
	}
	if (!strcmp(first, "pop")) {
		if (n != 2) {
			host_error(h, "usage", usage);
			return;
		}
		st_hook_target t;
		if (st_hook_target_parse(args[1], &t) < 0) {
			host_error(h, "hook", st_errmsg());
			return;
		}
		st_action got;
		if (st_hooks_pop(h->hooks, t, &got) < 0) {
			host_error(h, "hook", st_errmsg());
			return;
		}
		st_action_free(&got);
		hook_stack_pub(h, t, principal);
		return;
	}
	host_error(h, "usage", usage);
}

static void builtin(host *h, const char *name, const char *principal)
{
	if (!strcmp(name, "spawn")) {
		char *task = h->term ? h->term->take_editor_text(h->term->ud) : NULL;
		if (!task) {
			host_error(h, "usage", "builtin:spawn starts one agent on the text in the line editor; it is empty");
			return;
		}
		spawn_task(h, 1, task, "", principal);
		free(task);
		return;
	}
	if (!strcmp(name, "last-output")) {
		char *l = last_text(h);
		host_say(h, l);
		free(l);
		return;
	}
	char op[ST_ID_LEN + 1];
	st_new_id(op);
	meta(h, name, NULL, 0, principal, op);
}

static void fire(host *h, int slot, const char *trigger, const st_action *act)
{
	char *as = st_action_string(act);
	st_hook_fire b = {slot, S(trigger), S(as)};
	host_pub(h, NULL, NULL, ST_KIND_HOOK_FIRE, &b);
	free(as);
	char *arg = st_xstrndup(act->arg, strlen(act->arg)); /* the stack may change below */
	switch (act->kind) {
	case ST_ACTION_SHELL:
		run_shell(h, arg, h->principal, true);
		break;
	case ST_ACTION_LLM: {
		char *last = last_text(h);
		char *prompt = st_hook_expand(arg, last, strlen(last));
		host_ask(h, DEFAULT_AGENT, prompt, h->principal, "");
		free(prompt);
		free(last);
		break;
	}
	case ST_ACTION_BUILTIN:
		builtin(h, arg, h->principal);
		break;
	}
	free(arg);
	TERM(h, redraw);
}

void host_fire_slot(host *h, int slot, const char *trigger)
{
	const st_action *act = st_hooks_top(h->hooks, (st_hook_target){slot, -1});
	if (act)
		fire(h, slot, trigger, act);
}

static void fire_event(host *h, int event)
{
	const st_action *act = st_hooks_top(h->hooks, (st_hook_target){0, event});
	if (act)
		fire(h, 0, st_hook_events[event], act);
}

/* ---- meta-commands (Go meta.go) ---- */

static const char *agent_arg(host *h, char **args, size_t n, size_t *used)
{
	if (n > 0 && has_agent(h, args[0])) {
		*used = 1;
		return args[0];
	}
	*used = 0;
	return DEFAULT_AGENT;
}

/* ---- /commit ---- */

struct commit_ctx {
	host *h;
	char *principal, *op;
	struct commit_ctx *next;
};

static void commit_ctx_free(struct commit_ctx *c)
{
	free(c->principal);
	free(c->op);
	free(c);
}

static void host_pub_error(host *h, const char *principal, const char *op, const char *code, const char *msg)
{
	st_error e = {.code = S(code), .message = S(msg)};
	host_pub(h, principal, op, ST_KIND_ERROR, &e);
}

static void commit_done(void *ud, const char *notice, const char *err)
{
	struct commit_ctx *c = ud;
	host *h = c->h;
	for (struct commit_ctx **pp = &h->commits; *pp; pp = &(*pp)->next) {
		if (*pp == c) {
			*pp = c->next;
			break;
		}
	}
	if (err) {
		host_pub_error(h, c->principal, c->op, "commit", err);
	} else {
		st_buf b = {0};
		st_buf_printf(&b, "%s\n", notice);
		st_notice nb = {S(b.p)};
		host_pub(h, c->principal, c->op, ST_KIND_NOTICE, &nb);
		st_buf_free(&b);
	}
	commit_ctx_free(c);
}

/* /commit AGENT [NAME] (spec/env.md section 9); the walk and the publish
 * run in the background. */
static void commit_cmd(host *h, char **args, size_t n, const char *principal, const char *op)
{
	if (n < 1 || n > 2) {
		host_pub_error(h, principal, op, "usage", "/commit AGENT [NAME]");
		return;
	}
	const char *ag = args[0], *name = n == 2 ? args[1] : NULL;
	st_buf m = {0};
	if (!has_agent(h, ag)) {
		st_buf_puts(&m, "/commit: no agent ");
		st_config_quote(&m, ag, strlen(ag));
	} else if (!h->rt) {
		st_buf_puts(&m, "/commit: sandboxes are disabled (sandbox.enabled = false)");
	} else if (!st_rt_is_env(h->rt)) {
		st_buf_printf(&m, "/commit: %s does not run in an environment (sandbox.root = \"host\")", ag);
	} else if (!st_rt_lookup(h->rt, ag)) {
		st_buf_printf(&m, "/commit: %s has no sandbox yet", ag);
	}
	if (m.n) {
		host_pub_error(h, principal, op, "commit", m.p);
		st_buf_free(&m);
		return;
	}
	struct commit_ctx *c = st_xcalloc(1, sizeof *c);
	c->h = h;
	c->principal = st_xstrndup(principal ? principal : "", principal ? strlen(principal) : 0);
	c->op = st_xstrndup(op ? op : "", op ? strlen(op) : 0);
	c->next = h->commits;
	h->commits = c;
	st_rt_commit(h->rt, st_rt_lookup(h->rt, ag), ag, name, commit_done, c);
}

/* The runtime's warnings (store notices, the cgroup warning) go to every
 * member as notices. */
static void rt_warn(void *ud, const char *line)
{
	host *h = ud;
	st_buf b = {0};
	st_buf_printf(&b, "%s\n", line);
	host_say(h, b.p);
	st_buf_free(&b);
}

/* A runtime that could not start: published once (spec/env.md 8.4). */
static void rt_ready(void *ud, int kind, const char *msg)
{
	host *h = ud;
	if (kind == ST_RT_ENV)
		host_error(h, "env", msg);
	else if (kind)
		host_error(h, "sandbox", !strncmp(msg, "sandbox: ", 9) ? msg + 9 : msg);
}

/* Runs a meta-command entered by principal as operation op. */
static void meta(host *h, const char *name, char **args, size_t n, const char *principal, const char *op)
{
	size_t used;
	if (!strcmp(name, "help")) {
		TERM(h, help);
	} else if (!strcmp(name, "quit")) {
		st_control c = {S("quit"), S("")};
		host_pub(h, principal, NULL, ST_KIND_CONTROL, &c);
		host_quit(h, 0);
	} else if (!strcmp(name, "agents")) {
		st_buf b = {0};
		for (size_t i = 0; i < h->nagents; i++) {
			const char *st = h->agent_states[i] ? h->agent_states[i] : "idle";
			int64_t ch = h->agent_changes[i];
			st_buf_printf(&b, "%s  %s  %lld change(s)\n", h->agents[i], st, (long long)ch);
		}
		host_say(h, b.p ? b.p : "");
		st_buf_free(&b);
	} else if (!strcmp(name, "spawn")) {
		char *end = NULL;
		long cnt = n ? strtol(args[0], &end, 10) : 0;
		if (!n || !end || *end || cnt < 1 || cnt > MAX_SPAWN || n < 2) {
			char msg[64];
			snprintf(msg, sizeof msg, "/spawn N task\xe2\x80\xa6 (N = 1..%d)", MAX_SPAWN);
			host_error(h, "usage", msg);
			return;
		}
		char *task = join_args(args + 1, n - 1);
		spawn_task(h, (int)cnt, task, "", principal);
		free(task);
	} else if (!strcmp(name, "stop")) {
		host_cancel_agent(h, agent_arg(h, args, n, &used));
	} else if (!strcmp(name, "diff")) {
		const char *ag = agent_arg(h, args, n, &used);
		TERM(h, diff_requested, op);
		st_diff_request b = {S(ag)};
		host_send(h, ag, op, principal, ST_KIND_DIFF, &b);
	} else if (!strcmp(name, "apply")) {
		const char *ag = agent_arg(h, args, n, &used);
		st_str *paths = st_xcalloc(n + 1, sizeof *paths);
		for (size_t i = used; i < n; i++)
			paths[i - used] = S(args[i]);
		st_apply b = {S(ag), paths, n - used, S("")};
		host_send(h, ag, op, principal, ST_KIND_APPLY, &b);
		free(paths);
	} else if (!strcmp(name, "judge")) {
		const char *ag = agent_arg(h, args, n, &used);
		st_judge_request b;
		memset(&b, 0, sizeof b);
		host_send(h, ag, op, principal, ST_KIND_JUDGE_REQ, &b);
	} else if (!strcmp(name, "model")) {
		char msg[300];
		if (n != 1) {
			snprintf(msg, sizeof msg, "model: %s", h->model);
			host_say(h, msg);
			return;
		}
		if (!st_config_valid_model(args[0])) {
			snprintf(msg, sizeof msg, "model \"%s\" is not provider/<id>", args[0]);
			host_error(h, "model", msg);
			return;
		}
		free(h->model);
		h->model = st_xstrndup(args[0], strlen(args[0]));
		publish_state(h, false);
		snprintf(msg, sizeof msg, "model: %s", h->model);
		host_say(h, msg);
	} else if (!strcmp(name, "login") || !strcmp(name, "providers") || !strcmp(name, "accounts") ||
		   !strcmp(name, "logout") || !strcmp(name, "usage") || !strcmp(name, "check")) {
		char exe[PATH_MAX];
		if (st_executable_path(exe, sizeof exe) < 0) {
			host_error(h, name, strerror(errno));
			return;
		}
		st_buf cmd = {0};
		shell_quote(&cmd, exe);
		st_buf_putc(&cmd, ' ');
		shell_quote(&cmd, name);
		for (size_t i = 0; i < n; i++) {
			st_buf_putc(&cmd, ' ');
			shell_quote(&cmd, args[i]);
		}
		run_shell(h, cmd.p, principal, true);
		st_buf_free(&cmd);
	} else if (!strcmp(name, "hook")) {
		hook_cmd(h, args, n, principal);
	} else if (!strcmp(name, "env")) {
		st_buf b = {0};
		st_rt_status(h->rt, &b);
		st_notice nb = {S(b.p)};
		host_pub(h, principal, op, ST_KIND_NOTICE, &nb);
		st_buf_free(&b);
	} else if (!strcmp(name, "commit")) {
		commit_cmd(h, args, n, principal, op);
	}
}

/* ---- shell ---- */

static void job_free(struct job *j)
{
	if (!j)
		return;
	free(j->cmd);
	free(j->principal);
	free(j);
}

static void next_job(host *h)
{
	if (h->running || !h->queue || !h->started)
		return;
	struct job *j = h->queue;
	h->queue = j->next;
	if (!h->queue)
		h->queue_tail = NULL;
	j->next = NULL;
	if (st_shell_run(h->sh, j->cmd) < 0) {
		host_error(h, "shell", st_errmsg());
		job_free(j);
		return;
	}
	h->running = j;
	free(h->last_cmd);
	h->last_cmd = st_xstrndup(j->cmd, strlen(j->cmd));
	st_buf_reset(&h->last_out);
	st_shell_start_body ss = {S(j->cmd)};
	host_pub(h, j->principal, NULL, ST_KIND_SHELL_START, &ss);
	TERM(h, passthrough, true);
}

static void on_sh_output(void *ud, const char *p, size_t n)
{
	host *h = ud;
	if (h->closing)
		return; /* ~/.bash_logout after the screen is gone */
	if (!h->started) {
		st_buf_put(&h->startup, p, n); /* bashrc banner, shown once the screen is up */
		return;
	}
	TERM(h, pty, p, n);
	if (h->running) {
		st_buf_put(&h->last_out, p, n);
		if (h->last_out.n > 2 * ST_HOOK_LAST_CAP) {
			memmove(h->last_out.p, h->last_out.p + h->last_out.n - ST_HOOK_LAST_CAP, ST_HOOK_LAST_CAP);
			h->last_out.n = ST_HOOK_LAST_CAP;
		}
	}
	st_pty_output b = {{(uint8_t *)p, n}};
	host_pub(h, NULL, NULL, ST_KIND_PTY_OUTPUT, &b);
}

static void on_sh_done(void *ud, const st_shell_state *st)
{
	host *h = ud;
	st_host_env_update(h->env, st->cwd, st->path, st->functions, st->n_functions, st->aliases, st->n_aliases);
	if (!h->started) {
		h->started = true;
		st_loop_stop(h->loop); /* setup waits for this */
		return;
	}
	publish_state(h, false);
	struct job *j = h->running;
	h->running = NULL;
	st_shell_done b = {st->status, S(st->cwd)};
	host_pub(h, NULL, NULL, ST_KIND_SHELL_DONE, &b);
	TERM(h, passthrough, false);
	if (j && !j->hook) {
		fire_event(h, 1); /* shell.done */
		if (st->status != 0)
			fire_event(h, 0); /* shell.fail */
	}
	job_free(j);
	next_job(h);
	TERM(h, shell_done, !h->running);
}

static void on_sh_exit(void *ud, int status)
{
	host *h = ud;
	h->sh_exited = true;
	if (!h->signal_stop)
		host_quit(h, status);
}

static void on_signal(st_loop *l, int fd, uint32_t ev, void *ud)
{
	host *h = ud;
	int sig, result;
	while ((result = st_signals_next(h->signals, &sig)) == 1) {
		if (sig == SIGWINCH)
			TERM(h, resize);
		else if ((sig == SIGINT || sig == SIGTERM || sig == SIGHUP) && !h->done) {
			h->signal_stop = true;
			host_quit(h, 0);
		}
	}
	if (result < 0)
		host_quit(h, 1);
}

/* ---- bus events and remote members ---- */

static void on_bus(void *ud, const st_envelope *env)
{
	host *h = ud;
	host_trim_kick();
	if (!h->ready) {
		/* The shell is still starting and nothing is drawn yet: keep the
		 * event for after setup, as Go's buffered subscription does. */
		h->early_bus = st_xrealloc(h->early_bus, (h->n_early_bus + 1) * sizeof *h->early_bus);
		h->early_bus[h->n_early_bus++] = st_envelope_clone(env);
		return;
	}
	if (str_is(env->from.actor, "ui") &&
	    (env->kind == ST_KIND_ROUTE || env->kind == ST_KIND_PTY_OUTPUT ||
	     env->kind == ST_KIND_SHELL_START || env->kind == ST_KIND_SHELL_DONE))
		return; /* drawn locally already */
	TERM(h, render, env);
	switch (env->kind) {
	case ST_KIND_OP_STATE: {
		st_str s = env->body.op_state.state;
		if ((str_is(s, "completed") || str_is(s, "cancelled") || str_is(s, "rejected") || str_is(s, "unknown")) &&
		    fg_take(h, env->op) && !host_streaming(h))
			TERM(h, stream_ended);
		break;
	}
	case ST_KIND_DONE:
		if (str_is(env->from.actor, DEFAULT_AGENT))
			fire_event(h, 2); /* llm.done */
		break;
	case ST_KIND_AGENT_STATE: {
		ssize_t i = agent_index(h, env->body.agent_state.agent);
		if (i >= 0) {
			free(h->agent_states[i]);
			h->agent_states[i] = dupstr(env->body.agent_state.state);
		}
		if (str_is(env->body.agent_state.state, "done"))
			fire_event(h, 3);
		else if (str_is(env->body.agent_state.state, "failed"))
			fire_event(h, 4);
		break;
	}
	case ST_KIND_CHANGES: {
		ssize_t i = agent_index(h, env->body.changes.agent);
		if (i >= 0)
			h->agent_changes[i] = host_applicable(&env->body.changes);
		break;
	}
	case ST_KIND_APPLIED: {
		ssize_t i = agent_index(h, env->body.applied.agent);
		if (i >= 0)
			h->agent_changes[i] = 0;
		break;
	}
	case ST_KIND_CONTROL:
		if (str_is(env->body.control.action, "quit"))
			host_quit(h, 0);
		break;
	case ST_KIND_MEMBER:
		if (env->body.member.joined)
			publish_state(h, true);
		break;
	default:
		break;
	}
	TERM(h, after_event);
}

static void on_bus_overflow(void *ud)
{
	host *h = ud;
	TERM(h, overflow);
}

static void forward(host *h, const char *to, const st_envelope *env)
{
	if (!has_agent(h, to)) {
		char msg[128];
		snprintf(msg, sizeof msg, "no agent %s", to);
		host_error(h, "no_agent", msg);
		return;
	}
	st_envelope *f = st_envelope_clone(env);
	f->from = h->self;
	f->to = (st_address){{st_arena_strndup(f->arena, to, strlen(to)), strlen(to)}, 0};
	f->cause = (st_str){st_arena_strndup(f->arena, env->id.p, env->id.n), env->id.n};
	char id[ST_ID_LEN + 1];
	st_new_id(id);
	f->id = (st_str){st_arena_strndup(f->arena, id, ST_ID_LEN), ST_ID_LEN};
	f->time = st_now_ns();
	if (st_send(h->sys, f) < 0) {
		char msg[512];
		snprintf(msg, sizeof msg, "%s: %s", to, st_errmsg());
		host_error(h, "send", msg);
	}
}

static void control(host *h, const st_envelope *env)
{
	const st_control *b = &env->body.control;
	char target[128];
	snprintf(target, sizeof target, "%.*s", (int)b->target.n, b->target.p);
	if (str_is(b->action, "quit")) {
		host_quit(h, 0);
	} else if (str_is(b->action, "cancel")) {
		if (!strcmp(target, "shell") || (!*target && h->running))
			st_shell_interrupt(h->sh);
		else if (!*target)
			host_cancel_agent(h, DEFAULT_AGENT);
		else if (has_agent(h, target))
			host_cancel_agent(h, target);
		else
			forward(h, DEFAULT_AGENT, env);
	} else if (str_is(b->action, "stop")) {
		const char *t = *target ? target : DEFAULT_AGENT;
		if (has_agent(h, t))
			host_cancel_agent(h, t);
	}
}

/* Envelopes addressed to "ui": remote members and agents (Go remote). */
static void ui_handle(host *h, const st_envelope *env0)
{
	char p[256];
	snprintf(p, sizeof p, "%.*s", (int)env0->principal.n, env0->principal.p);
	char op[256];
	if (env0->op.n)
		snprintf(op, sizeof op, "%.*s", (int)env0->op.n, env0->op.p);
	else
		snprintf(op, sizeof op, "%.*s", (int)env0->id.n, env0->id.p); /* the request is the operation */
	st_envelope *env = st_envelope_clone(env0);
	env->op = (st_str){st_arena_strndup(env->arena, op, strlen(op)), strlen(op)};
	switch (env->kind) {
	case ST_KIND_INPUT: {
		char *text = dupstr(env->body.input.text);
		char *force = dupstr(env->body.input.force);
		meta_cmd m;
		if (parse_meta(text, strlen(text), &m)) {
			host_meta_line(h, text, &m, p, op);
			meta_free(&m);
		} else {
			st_arena *ar = st_arena_new(4096);
			st_route r;
			if (classify(h, ar, text, force, &r) == 0) {
				host_pub_routed(h, p, op, text, &r);
				host_dispatch(h, &r, text, p, false);
			}
			st_arena_free(ar);
		}
		free(text);
		free(force);
		TERM(h, redraw);
		break;
	}
	case ST_KIND_ASK: {
		char *to = env->body.ask.agent.n ? dupstr(env->body.ask.agent) : st_xstrndup(DEFAULT_AGENT, 4);
		if (!strcmp(to, DEFAULT_AGENT))
			fg_add(h, op);
		forward(h, to, env);
		free(to);
		break;
	}
	case ST_KIND_SPAWN: {
		const st_spawn *b = &env->body.spawn;
		bool blank = true;
		for (size_t i = 0; i < b->task.n; i++)
			blank &= b->task.p[i] == ' ' || b->task.p[i] == '\t' || b->task.p[i] == '\n';
		if (b->count < 1 || b->count > MAX_SPAWN || blank) {
			char msg[64];
			snprintf(msg, sizeof msg, "spawn needs 1..%d agents and a task", MAX_SPAWN);
			host_error(h, "spawn", msg);
			break;
		}
		char *task = dupstr(b->task), *model = dupstr(b->model);
		spawn_task(h, (int)b->count, task, model, p);
		free(task);
		free(model);
		break;
	}
	case ST_KIND_DIFF: {
		char *to = env->body.diff.agent.n ? dupstr(env->body.diff.agent) : st_xstrndup(DEFAULT_AGENT, 4);
		forward(h, to, env);
		free(to);
		break;
	}
	case ST_KIND_APPLY: {
		char *to = env->body.apply.agent.n ? dupstr(env->body.apply.agent) : st_xstrndup(DEFAULT_AGENT, 4);
		forward(h, to, env);
		free(to);
		break;
	}
	case ST_KIND_JUDGE_REQ:
		forward(h, DEFAULT_AGENT, env);
		break;
	case ST_KIND_CONTROL:
		control(h, env);
		break;
	case ST_KIND_RESIZE:
		if (!h->term)
			st_shell_resize(h->sh, env->body.resize.rows, env->body.resize.cols);
		break;
	case ST_KIND_PTY_INPUT: {
		char msg[384];
		snprintf(msg, sizeof msg, "PTY input is reserved for the session owner's terminal (%s)", p);
		host_error(h, "denied", msg);
		break;
	}
	default:
		break;
	}
	st_envelope_destroy(env);
}

static void ui_receive(st_actor *self, const st_envelope *env0)
{
	host *h = st_actor_state(self);
	if (!h->ready) {
		/* A member attached while the shell starts: run it once set up. */
		h->early = st_xrealloc(h->early, (h->n_early + 1) * sizeof *h->early);
		h->early[h->n_early++] = st_envelope_clone(env0);
		return;
	}
	ui_handle(h, env0);
}

static void startup_timeout(st_loop *l, void *ud)
{
	*(bool *)ud = true;
	st_loop_stop(l);
}

/* Starts the session up to a running shell: the actor system, the default
 * agent, the session server and bash. -1 with st_err on failure; the
 * caller still calls host_free. */
int host_start(host *h, const st_config *loaded, const host_opts *o)
{
	h->conf = *loaded;
	if (o->model && *o->model)
		h->conf.model = o->model;
	if (o->no_sandbox)
		h->conf.sandbox.enabled = false;
	if (o->no_net)
		h->conf.sandbox.network = false;
	h->term = o->term;
	char cwd[PATH_MAX];
	if (!getcwd(cwd, sizeof cwd)) {
		st_seterr("getcwd: %s", strerror(errno));
		return -1;
	}
	h->dir = st_xstrndup(cwd, strlen(cwd));
	char user[128];
	char pr[160];
	snprintf(pr, sizeof pr, "human:%s", host_user_name(user, sizeof user));
	h->principal = st_xstrndup(pr, strlen(pr));
	/* h->conf is the loaded configuration with the session flags applied
	 * (host_start); its model is valid (the loader rejects anything else). */
	h->model = st_xstrndup(h->conf.model, strlen(h->conf.model));
	h->hooks = st_hooks_from_config(&h->conf);
	if (o->session && *o->session) {
		h->session = st_xstrndup(o->session, strlen(o->session));
	} else {
		char *p = st_session_socket_path("default");
		bool busy = host_live(p);
		free(p);
		char name[32];
		snprintf(name, sizeof name, busy ? "%d" : "default", (int)getpid());
		h->session = st_xstrndup(name, strlen(name));
	}
	h->self = A("ui");
	uint16_t rows = o->rows ? o->rows : 24, cols = o->cols ? o->cols : 80;
	/* Signals arrive on the loop; children get a clean mask (shell.c). */
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGWINCH);
	if (!h->term) {
		sigaddset(&set, SIGINT);
		sigaddset(&set, SIGTERM);
		sigaddset(&set, SIGHUP);
	}
	h->signals = st_signals_new(&set);
	if (!h->signals)
		return -1;
	h->sigfd = st_signals_fd(h->signals);
	if (st_loop_add_fd(h->loop, h->sigfd, ST_EV_READ, on_signal, h) < 0)
		return -1;

	h->env = st_host_env_new();
	/* The session is reachable before the shell starts (a heavy ~/.bashrc
	 * can take seconds): members who attach meanwhile get their welcome,
	 * and what they send runs once setup is done. */
	h->sys = st_system_new(h->loop);
	h->sub = st_subscribe(h->sys, 4096, on_bus, on_bus_overflow, h);
	h->ui = st_actor_spawn(h->sys, "ui", ui_receive, NULL, h, NULL);
	if (!h->ui)
		return -1;
	if (h->conf.sandbox.enabled) {
		st_rt_opts ro = {.project = h->dir, .warn = rt_warn, .warn_ud = h, .shell = st_agent_shell_opts};
		h->rt = st_rt_new(h->loop, &h->conf, &ro);
	}
	if (spawn_agent(h, DEFAULT_AGENT) < 0)
		return -1;
	char *sock = st_session_socket_path(h->session);
	h->sess = st_session_serve(h->sys, sock, h->session, h->dir, h->term ? h->principal : NULL, 0);
	if (!h->sess)
		host_error(h, "session", st_errmsg());
	free(sock);
	st_shell_opts so = {.pty = true, .dir = h->dir, .rows = rows, .cols = cols, .startup = o->startup,
			    .rcfile = o->rcfile, .ud = h, .on_output = on_sh_output, .on_done = on_sh_done,
			    .on_exit = on_sh_exit};
	h->sh = st_shell_start(h->loop, &so);
	if (!h->sh)
		return -1;
	bool timed_out = false;
	uint64_t t = st_loop_timer(h->loop, 30LL * 1000000000, startup_timeout, &timed_out);
	st_loop_run(h->loop);
	st_loop_cancel_timer(h->loop, t);
	if (h->done) {
		/* Startup runs the loop too. A deliberate shutdown is successful,
		 * but must not publish readiness or trigger a shell-failure fallback. */
		if (h->signal_stop && h->exit == 0)
			return 0;
		st_seterr("shell exited during startup (status %d)", h->exit);
		return -1;
	}
	if (!h->started) {
		st_seterr("shell did not start within 30 s");
		return -1;
	}
	publish_state(h, true);
	if (h->rt) {
		/* The store, the env, the template and the pool start after the
		 * first prompt (spec/env.md 8.4); agents that need them wait. */
		st_rt_begin(h->rt);
		st_rt_when_ready(h->rt, rt_ready, h);
	}
	return 0;
}

/* The terminal (if any) is drawn: handle what arrived while the shell
 * started. */
void host_ready(host *h)
{
	if (h->done)
		return;
	st_buf_free(&h->startup);
	host_trim_start(h->loop);
	h->ready = true;
	for (size_t i = 0; i < h->n_early_bus; i++) {
		on_bus(h, h->early_bus[i]);
		st_envelope_destroy(h->early_bus[i]);
	}
	free(h->early_bus);
	h->early_bus = NULL;
	h->n_early_bus = 0;
	for (size_t i = 0; i < h->n_early; i++) {
		ui_handle(h, h->early[i]);
		st_envelope_destroy(h->early[i]);
	}
	free(h->early);
	h->early = NULL;
	h->n_early = 0;
}

/* Ends the session: the session server, the agents, then bash (which gets
 * to run ~/.bash_logout), and frees the host. unmask restores the signal
 * mask from before host_start (a failed start, spec/shell.md rule 6). */
void host_free(host *h, bool unmask)
{
	/* Cleanup runs the loop to reap children: no callbacks into freed actors. */
	if (h->sigfd >= 0)
		st_loop_del_fd(h->loop, h->sigfd);
	if (h->sess)
		st_session_close(h->sess);
	if (h->sys)
		st_system_free(h->sys);
	st_rt_free(h->rt); /* after the agents, whose sandboxes came from it */
	h->rt = NULL;
	while (h->commits) {
		struct commit_ctx *c = h->commits;
		h->commits = c->next;
		commit_ctx_free(c);
	}
	if (h->sh) {
		static bool tick;
		/* An idle bash gets end of input, so it exits as it would at the
		 * end of a terminal session and a login shell runs
		 * ~/.bash_logout (spec/shell.md); its output is discarded, the
		 * screen is gone. 2 s, then (or with a command running) hang up. */
		if (h->started && !h->sh_exited && !st_shell_busy(h->sh)) {
			h->closing = true;
			st_shell_close_input(h->sh);
			int64_t until = st_mono_ns() + 2000000000LL;
			while (!h->sh_exited && st_mono_ns() < until) {
				uint64_t t = st_loop_timer(h->loop, 20 * 1000000, startup_timeout, &tick);
				st_loop_run(h->loop);
				st_loop_cancel_timer(h->loop, t);
			}
		}
		/* Hang bash up and let the loop reap it (SIGKILL after 2 s), so
		 * nothing outlives the session and nothing is left unreaped. */
		pid_t pid = st_shell_pid(h->sh);
		st_shell_free(h->sh);
		h->sh = NULL;
		int64_t until = st_mono_ns() + 3000000000LL;
		while (pid > 0 && st_mono_ns() < until && !(kill(pid, 0) < 0 && errno == ESRCH)) {
			st_loop_timer(h->loop, 20 * 1000000, startup_timeout, &tick);
			st_loop_run(h->loop);
		}
	}
	st_hooks_free(h->hooks);
	st_host_env_free(h->env);
	st_buf_free(&h->state_key);
	while (h->queue) {
		struct job *j = h->queue;
		h->queue = j->next;
		job_free(j);
	}
	job_free(h->running);
	for (size_t i = 0; i < h->nfg; i++)
		free(h->fg[i]);
	free(h->fg);
	for (size_t i = 0; i < h->nagents; i++) {
		free(h->agents[i]);
		free(h->agent_states[i]);
	}
	free(h->agents);
	free(h->agent_states);
	free(h->agent_changes);
	for (size_t i = 0; i < h->n_early; i++)
		st_envelope_destroy(h->early[i]);
	free(h->early);
	for (size_t i = 0; i < h->n_early_bus; i++)
		st_envelope_destroy(h->early_bus[i]);
	free(h->early_bus);
	free(h->last_cmd);
	st_buf_free(&h->last_out);
	st_buf_free(&h->startup);
	free(h->model);
	free(h->session);
	free(h->principal);
	free(h->dir);
	st_signals_close(h->signals, unmask);
	free(h);
}

host *host_new(st_loop *loop)
{
	host *h = st_xcalloc(1, sizeof *h);
	h->loop = loop;
	h->sigfd = -1;
	return h;
}

st_shell *host_shell(host *h) { return h->sh; }
const st_classify_env *host_classify_env(host *h) { return st_host_env_iface(h->env); }
const char *host_principal(const host *h) { return h->principal; }
const char *host_session(const host *h) { return h->session; }
const char *host_model(const host *h) { return h->model; }
const char *host_dir(const host *h) { return h->dir; }
const st_config *host_config(const host *h) { return &h->conf; }
bool host_running(const host *h) { return h->running; }
bool host_streaming(const host *h) { return h->nfg > 0; }
bool host_done(const host *h) { return h->done; }
int host_exit(const host *h) { return h->exit; }

/* bash's startup output (~/.bashrc banners), until host_ready. */
const char *host_startup(const host *h, size_t *n)
{
	*n = h->startup.n;
	return h->startup.p;
}

/* Runs a headless session (`sting serve`) with the loaded configuration
 * (freed here); its exit status, or -1 with st_err. */
int host_run(const host_opts *o, st_config *loaded)
{
	st_config_set_current(loaded);
	st_loop *loop = st_loop_new();
	host *h = host_new(loop);
	int code;
	if (host_start(h, loaded, o) < 0) {
		char msg[600];
		snprintf(msg, sizeof msg, "%s", st_errmsg());
		host_free(h, true);
		st_seterr("%s", msg);
		code = -1;
	} else {
		host_ready(h);
		while (!h->done)
			st_loop_run(loop);
		code = h->exit;
		host_free(h, false);
		host_trim_stop();
	}
	st_loop_free(loop);
	st_config_set_current(NULL);
	st_config_free(loaded);
	return code;
}

/* Loads the configuration (spec/config.md); NULL after printing a --set
 * problem (the command exits 2). A headless session reports diagnostics on
 * stderr, the terminal above its first prompt (ui.c). */
st_config *host_load_config(const st_config_opts *g, bool print_diags)
{
	st_config *c;
	if (st_config_load(g, &c) < 0) {
		fprintf(stderr, "sting: %s\n", st_errmsg());
		return NULL;
	}
	if (print_diags)
		st_config_print_diags(c, stderr, false);
	return c;
}

/* sting serve: --session NAME | --session=NAME | -session NAME, --model ...,
 * --no-sandbox, --no-net */
static int parse_session_flags(int argc, char **argv, host_opts *o, const char *usage)
{
	for (int i = 1; i < argc; i++) {
		const char *f = argv[i];
		if (f[0] != '-') {
			fprintf(stderr, "sting: unknown command \"%s\" (sting help lists them)\n", f);
			return 2;
		}
		const char *name = f + (f[1] == '-' ? 2 : 1);
		const char *eq = strchr(name, '=');
		size_t nl = eq ? (size_t)(eq - name) : strlen(name);
		const char **dst = NULL;
		if (nl == 7 && !strncmp(name, "session", 7))
			dst = &o->session;
		else if (nl == 5 && !strncmp(name, "model", 5))
			dst = &o->model;
		else if (nl == 10 && !strncmp(name, "no-sandbox", 10) && !eq) {
			o->no_sandbox = true;
			continue;
		} else if (nl == 6 && !strncmp(name, "no-net", 6) && !eq) {
			o->no_net = true;
			continue;
		} else if ((nl == 1 && name[0] == 'h') || (nl == 4 && !strncmp(name, "help", 4))) {
			puts(usage);
			return 0;
		}
		if (!dst) {
			fprintf(stderr, "sting: unknown flag %s\n%s\n", f, usage);
			return 2;
		}
		if (eq) {
			*dst = eq + 1;
		} else if (i + 1 < argc) {
			*dst = argv[++i];
		} else {
			fprintf(stderr, "sting: flag needs an argument: %s\n", f);
			return 2;
		}
	}
	if (o->no_net && o->no_sandbox) {
		fputs("sting serve: --no-net needs the sandbox\n", stderr);
		return 2;
	}
	if (o->model && *o->model && !st_config_valid_model(o->model)) {
		fprintf(stderr, "sting serve: --model: model \"%s\" is not provider/<id>\n", o->model);
		return 2;
	}
	return -1;
}

int cmd_serve(int argc, char **argv)
{
	host_opts o = {0};
	int rc = parse_session_flags(argc, argv, &o,
				     "usage: sting serve [--session NAME] [--model provider/model] [--no-sandbox] [--no-net]\n"
				     "Runs the session without a terminal until SIGINT/SIGTERM, /quit or the shell exits.");
	if (rc >= 0)
		return rc;
	st_config *c = host_load_config(st_config_options(), true);
	if (!c)
		return 2;
	if (!o.session || !*o.session)
		o.session = "default";
	char *p = st_session_socket_path(o.session);
	fprintf(stderr, "sting: serving session %s on %s\n", o.session, p);
	free(p);
	rc = host_run(&o, c);
	if (rc < 0) {
		fprintf(stderr, "sting serve: %s\n", st_errmsg());
		return 1;
	}
	return rc;
}
