/* hooks.c - spec/protocol.md section 5 (include/sting/hooks.h). Same
 * parsing rules and messages as worktrees/go/hooks/hooks.go. */
#include "sting/hooks.h"
#include "sting/base.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *const st_hook_events[ST_HOOK_EVENTS] = {"shell.fail", "shell.done", "llm.done", "agent.done",
						    "agent.failed"};
const char *const st_hook_builtins[8] = {"help", "diff", "apply", "judge", "agents", "stop", "spawn", "last-output"};

static const char *const kind_names[] = {"builtin", "shell", "llm"};

#define MAX_LINE (64u << 10) /* Go: bufio.Scanner buffer limit */

struct stack {
	st_action *v;
	size_t n, cap;
};

struct st_hooks {
	struct stack slots[ST_HOOK_SLOTS + 1]; /* 1..10 */
	struct stack events[ST_HOOK_EVENTS];
};

/* Trim ASCII whitespace (Go strings.TrimSpace for the ASCII range). */
static void trim(const char **s, size_t *n)
{
	while (*n && isspace((unsigned char)**s)) {
		(*s)++;
		(*n)--;
	}
	while (*n && isspace((unsigned char)(*s)[*n - 1]))
		(*n)--;
}

static int action_parse_n(const char *s, size_t n, st_action *out)
{
	trim(&s, &n);
	const char *colon = memchr(s, ':', n);
	if (!colon) {
		st_seterr("hooks: action \"%.*s\" needs builtin:, shell: or llm:", (int)n, s);
		return -1;
	}
	size_t kn = (size_t)(colon - s);
	const char *arg = colon + 1;
	size_t an = n - kn - 1;
	trim(&arg, &an);
	for (int k = 0; k < 3; k++) {
		if (strlen(kind_names[k]) != kn || memcmp(kind_names[k], s, kn))
			continue;
		if (k == ST_ACTION_BUILTIN) {
			for (size_t b = 0; b < ST_ARRAY_LEN(st_hook_builtins); b++) {
				if (strlen(st_hook_builtins[b]) == an && !memcmp(st_hook_builtins[b], arg, an)) {
					*out = (st_action){ST_ACTION_BUILTIN, st_xstrndup(arg, an)};
					return 0;
				}
			}
			st_seterr("hooks: unknown builtin \"%.*s\" (have help diff apply judge agents stop spawn "
				  "last-output)",
				  (int)an, arg);
			return -1;
		}
		if (!an) {
			st_seterr("hooks: empty %s action", kind_names[k]);
			return -1;
		}
		*out = (st_action){(st_action_kind)k, st_xstrndup(arg, an)};
		return 0;
	}
	st_seterr("hooks: unknown action kind \"%.*s\"", (int)kn, s);
	return -1;
}

int st_action_parse(const char *s, st_action *out)
{
	return action_parse_n(s, strlen(s), out);
}

char *st_action_string(const st_action *a)
{
	st_buf b = {0};
	st_buf_printf(&b, "%s:%s", kind_names[a->kind], a->arg);
	return b.p;
}

void st_action_free(st_action *a)
{
	free(a->arg);
	a->arg = NULL;
}

static int target_parse_n(const char *s, size_t n, st_hook_target *out)
{
	const char *orig = s;
	size_t orign = n;
	trim(&s, &n);
	char l[32];
	if (n < sizeof l) {
		for (size_t i = 0; i < n; i++)
			l[i] = (char)tolower((unsigned char)s[i]);
		l[n] = '\0';
		for (int e = 0; e < ST_HOOK_EVENTS; e++) {
			if (!strcmp(l, st_hook_events[e])) {
				*out = (st_hook_target){0, e};
				return 0;
			}
		}
		if (!strncmp(l, "alt-", 4)) {
			if (n == 5 && l[4] >= '0' && l[4] <= '9') {
				int v = l[4] - '0';
				*out = (st_hook_target){v ? v : 10, -1};
				return 0;
			}
		} else {
			const char *num = l[0] == 'f' ? l + 1 : l;
			/* Canonical decimal 1..10 only (Go: num == strconv.Itoa(n)). */
			if ((strlen(num) == 1 && num[0] >= '1' && num[0] <= '9') || !strcmp(num, "10")) {
				*out = (st_hook_target){atoi(num), -1};
				return 0;
			}
		}
	}
	st_seterr("hooks: unknown trigger \"%.*s\" (F1..F10, alt-1..alt-0, shell.fail, shell.done, llm.done, "
		  "agent.done, agent.failed)",
		  (int)orign, orig);
	return -1;
}

int st_hook_target_parse(const char *s, st_hook_target *out)
{
	return target_parse_n(s, strlen(s), out);
}

void st_hook_target_name(st_hook_target t, char *buf, size_t n)
{
	if (t.event >= 0 && t.event < ST_HOOK_EVENTS && t.slot == 0)
		snprintf(buf, n, "%s", st_hook_events[t.event]);
	else
		snprintf(buf, n, "F%d", t.slot);
}

char *st_hook_expand(const char *prompt, const char *last, size_t nlast)
{
	if (nlast > ST_HOOK_LAST_CAP) {
		size_t cut = nlast - ST_HOOK_LAST_CAP;
		while (cut < nlast && ((unsigned char)last[cut] & 0xc0) == 0x80)
			cut++;
		last += cut;
		nlast -= cut;
	}
	st_buf b = {0};
	st_buf_grow(&b, strlen(prompt));
	for (const char *p = prompt;;) {
		const char *hit = strstr(p, "{last}");
		if (!hit) {
			st_buf_puts(&b, p);
			break;
		}
		st_buf_put(&b, p, (size_t)(hit - p));
		st_buf_put(&b, last, nlast);
		p = hit + 6;
	}
	return b.p;
}

/* ---- sets ---- */

static struct stack *stack_of(st_hooks *h, st_hook_target t)
{
	if (t.slot == 0 && t.event >= 0 && t.event < ST_HOOK_EVENTS)
		return &h->events[t.event];
	if (t.slot >= 1 && t.slot <= ST_HOOK_SLOTS)
		return &h->slots[t.slot];
	return NULL;
}

st_hooks *st_hooks_new(void)
{
	return st_xcalloc(1, sizeof(st_hooks));
}

void st_hooks_push(st_hooks *h, st_hook_target t, st_action a)
{
	struct stack *s = stack_of(h, t);
	if (!s) {
		st_action_free(&a);
		return;
	}
	if (s->n == s->cap) {
		s->cap = s->cap ? s->cap * 2 : 2;
		s->v = st_xrealloc(s->v, s->cap * sizeof *s->v);
	}
	s->v[s->n++] = a;
}

int st_hooks_pop(st_hooks *h, st_hook_target t, st_action *out)
{
	struct stack *s = stack_of(h, t);
	if (!s || !s->n) {
		char name[32];
		st_hook_target_name(t, name, sizeof name);
		st_seterr("hooks: %s is empty", name);
		return -1;
	}
	*out = s->v[--s->n];
	return 0;
}

const st_action *st_hooks_top(const st_hooks *h, st_hook_target t)
{
	struct stack *s = stack_of((st_hooks *)h, t);
	return s && s->n ? &s->v[s->n - 1] : NULL;
}

const st_action *st_hooks_stack(const st_hooks *h, st_hook_target t, size_t *n)
{
	struct stack *s = stack_of((st_hooks *)h, t);
	*n = s ? s->n : 0;
	return s ? s->v : NULL;
}

void st_hooks_free(st_hooks *h)
{
	if (!h)
		return;
	for (size_t i = 0; i <= ST_HOOK_SLOTS; i++) {
		for (size_t j = 0; j < h->slots[i].n; j++)
			st_action_free(&h->slots[i].v[j]);
		free(h->slots[i].v);
	}
	for (size_t i = 0; i < ST_HOOK_EVENTS; i++) {
		for (size_t j = 0; j < h->events[i].n; j++)
			st_action_free(&h->events[i].v[j]);
		free(h->events[i].v);
	}
	free(h);
}

st_hooks *st_hooks_defaults(void)
{
	static const struct {
		int slot;
		const char *action;
	} d[] = {{1, "builtin:help"},  {2, "builtin:diff"},  {3, "builtin:apply"},
		 {4, "builtin:judge"}, {5, "builtin:agents"}, {6, ST_HOOK_DEFAULT_EXPLAIN},
		 {10, "builtin:stop"}};
	st_hooks *h = st_hooks_new();
	for (size_t i = 0; i < ST_ARRAY_LEN(d); i++) {
		st_action a;
		if (st_action_parse(d[i].action, &a) < 0)
			st_die("hooks default: %s", st_errmsg());
		st_hooks_push(h, (st_hook_target){d[i].slot, -1}, a);
	}
	return h;
}

st_hooks *st_hooks_parse(const char *text, size_t n)
{
	st_hooks *h = st_hooks_new();
	size_t line = 0;
	for (size_t at = 0; at < n;) {
		const char *s = text + at;
		const char *nl = memchr(s, '\n', n - at);
		size_t len = nl ? (size_t)(nl - s) : n - at;
		at += len + (nl ? 1 : 0);
		line++;
		if (len > MAX_LINE) {
			st_seterr("hooks: line %zu: token too long", line);
			st_hooks_free(h);
			return NULL;
		}
		const char *t = s;
		size_t tn = len;
		trim(&t, &tn);
		if (!tn || t[0] == '#')
			continue;
		const char *eq = memchr(t, '=', tn);
		if (!eq) {
			st_seterr("hooks: line %zu: want <trigger> = <action>", line);
			st_hooks_free(h);
			return NULL;
		}
		st_hook_target tg;
		st_action a;
		if (target_parse_n(t, (size_t)(eq - t), &tg) < 0 ||
		    action_parse_n(eq + 1, tn - (size_t)(eq - t) - 1, &a) < 0) {
			char msg[512];
			snprintf(msg, sizeof msg, "%s", st_errmsg());
			st_seterr("line %zu: %s", line, msg);
			st_hooks_free(h);
			return NULL;
		}
		st_hooks_push(h, tg, a);
	}
	return h;
}

char *st_hooks_default_path(void)
{
	const char *home = getenv("HOME");
	st_buf b = {0};
	st_buf_printf(&b, "%s/.config/sting/hooks", home ? home : "");
	return b.p;
}

st_hooks *st_hooks_load(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f) {
		if (errno == ENOENT)
			return st_hooks_defaults();
		st_seterr("hooks: %s: %s", path, strerror(errno));
		return NULL;
	}
	st_buf b = {0};
	char chunk[4096];
	size_t r;
	while ((r = fread(chunk, 1, sizeof chunk, f)) > 0) {
		st_buf_put(&b, chunk, r);
		if (b.n > (1u << 20)) {
			fclose(f);
			st_buf_free(&b);
			st_seterr("hooks: %s: larger than 1 MiB", path);
			return NULL;
		}
	}
	fclose(f);
	st_hooks *h = st_hooks_parse(b.p ? b.p : "", b.n);
	st_buf_free(&b);
	return h;
}
