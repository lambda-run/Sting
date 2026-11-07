/* classify.c - spec/classify.md on the bash parser port (src/bash/), the host
 * environment, and `sting classify`. Mirrors classify/classify.go and
 * classify/env.go of the Go implementation rule for rule.
 */
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cmd.h"
#include "sting/bash.h"
#include "sting/classify.h"
#include "sting/json.h"

static const char *const keywords[] = {"!", "[[", "]]", "{", "}", "case", "coproc", "do", "done", "elif",
					"else", "esac", "fi", "for", "function", "if", "in", "select", "then",
					"time", "until", "while"};
static const char *const builtins[] = {
	".", ":", "[", "alias", "bg", "bind", "break", "builtin", "caller", "cd", "command", "compgen",
	"complete", "compopt", "continue", "declare", "dirs", "disown", "echo", "enable", "eval", "exec",
	"exit", "export", "false", "fc", "fg", "getopts", "hash", "help", "history", "jobs", "kill", "let",
	"local", "logout", "mapfile", "popd", "printf", "pushd", "pwd", "read", "readarray", "readonly",
	"return", "set", "shift", "shopt", "source", "suspend", "test", "times", "trap", "true", "type",
	"typeset", "ulimit", "umask", "unalias", "unset", "wait"};
static const char *const stopwords[] = {
	"a", "an", "the", "this", "that", "these", "those", "it", "its", "me", "my", "you", "your", "we",
	"our", "us", "they", "them", "their", "he", "she", "him", "her", "i", "is", "are", "was", "were",
	"be", "been", "being", "am", "does", "did", "can", "could", "should", "would", "will", "shall",
	"might", "must", "please", "why", "how", "what", "when", "where", "who", "whom", "whose", "which",
	"to", "of", "for", "from", "with", "about", "into", "onto", "and", "but", "or", "not", "no",
	"also", "just", "because"};

static bool in_list(const char *const *l, size_t n, const char *s)
{
	for (size_t i = 0; i < n; i++)
		if (!strcmp(l[i], s))
			return true;
	return false;
}

/* ---- command word collection (classify.go collect) ---- */

typedef struct {
	size_t off;
	const char *value;
	bool literal;
	const st_bstmt *stmt;
	const st_bcallexpr *call;
	const st_bdeclclause *decl;
} cmd_word;

typedef struct {
	st_arena *a;
	const char *src;
	size_t src_n;
	cmd_word *cmds;
	size_t n_cmds, cap_cmds;
	struct { const char *name; size_t off; } *funcs;
	size_t n_funcs, cap_funcs;
	size_t words;
	const st_bword *last;
	unsigned last_end;
	const st_bnode **stack;
	size_t n_stack, cap_stack;
	int in_func;
} collection;

static const char *literal_of(const st_bword *w)
{
	if (w->parts.n != 1 || w->parts.v[0]->kind != ST_B_LIT)
		return NULL;
	return ((const st_blit *)w->parts.v[0])->value;
}

static void push_cmd(collection *c, cmd_word w)
{
	if (c->n_cmds == c->cap_cmds) {
		c->cap_cmds = c->cap_cmds ? c->cap_cmds * 2 : 8;
		c->cmds = st_xrealloc(c->cmds, c->cap_cmds * sizeof *c->cmds);
	}
	c->cmds[c->n_cmds++] = w;
}

static const st_bstmt *parent_stmt(const collection *c)
{
	for (size_t i = c->n_stack; i-- > 0;)
		if (c->stack[i]->kind == ST_B_STMT)
			return (const st_bstmt *)c->stack[i];
	return NULL;
}

static cmd_word word_of(collection *c, const st_bword *w)
{
	cmd_word r = {0};
	r.off = st_bpos_offset(st_bnode_pos(&w->h));
	const char *lit = literal_of(w);
	if (lit) {
		r.value = lit;
		r.literal = true;
		return r;
	}
	size_t end = c->src_n;
	st_bpos e = st_bnode_end(&w->h);
	if (st_bpos_valid(e) && st_bpos_offset(e) >= r.off && st_bpos_offset(e) <= c->src_n)
		end = st_bpos_offset(e);
	size_t off = r.off <= end ? r.off : end;
	r.value = st_arena_strndup(c->a, c->src + off, end - off);
	return r;
}

static bool skip_node(const st_bnode *n)
{
	if (n->kind == ST_B_CALLEXPR) {
		const st_bcallexpr *ce = (const st_bcallexpr *)n;
		if (!ce->assigns.n && !ce->args.n)
			return true;
	} else if (n->kind == ST_B_WORD) {
		if (!((const st_bword *)n)->parts.n)
			return true;
	}
	return st_bpos_recovered(st_bnode_pos(n));
}

static void define_func(collection *c, const char *name, size_t off)
{
	for (size_t i = 0; i < c->n_funcs; i++)
		if (!strcmp(c->funcs[i].name, name))
			return;
	if (c->n_funcs == c->cap_funcs) {
		c->cap_funcs = c->cap_funcs ? c->cap_funcs * 2 : 4;
		c->funcs = st_xrealloc(c->funcs, c->cap_funcs * sizeof *c->funcs);
	}
	c->funcs[c->n_funcs].name = name;
	c->funcs[c->n_funcs].off = off;
	c->n_funcs++;
}

static bool visit(void *ud, const st_bnode *n)
{
	collection *c = ud;
	if (!n) {
		if (c->stack[c->n_stack - 1]->kind == ST_B_FUNCDECL)
			c->in_func--;
		c->n_stack--;
		return true;
	}
	if (skip_node(n))
		return false;
	switch (n->kind) {
	case ST_B_FUNCDECL: {
		const st_bfuncdecl *f = (const st_bfuncdecl *)n;
		if (f->name && !st_bpos_recovered(f->name->value_pos))
			define_func(c, f->name->value, st_bpos_offset(f->position));
		c->in_func++;
		break;
	}
	case ST_B_CALLEXPR: {
		const st_bcallexpr *ce = (const st_bcallexpr *)n;
		if (c->in_func == 0 && ce->args.n > 0) {
			cmd_word w = word_of(c, (const st_bword *)ce->args.v[0]);
			w.stmt = parent_stmt(c);
			w.call = ce;
			push_cmd(c, w);
		}
		break;
	}
	case ST_B_DECLCLAUSE: {
		const st_bdeclclause *d = (const st_bdeclclause *)n;
		if (c->in_func == 0)
			push_cmd(c, (cmd_word){st_bpos_offset(d->variant->value_pos), d->variant->value, true,
					       parent_stmt(c), NULL, d});
		break;
	}
	case ST_B_LETCLAUSE:
		if (c->in_func == 0)
			push_cmd(c, (cmd_word){st_bpos_offset(((const st_bletclause *)n)->let), "let", true,
					       parent_stmt(c), NULL, NULL});
		break;
	case ST_B_WORD: {
		c->words++;
		st_bpos end = st_bnode_end(n);
		if (st_bpos_valid(end) && (!c->last || st_bpos_offset(end) > c->last_end)) {
			c->last = (const st_bword *)n;
			c->last_end = st_bpos_offset(end);
		}
		break;
	}
	}
	if (c->n_stack == c->cap_stack) {
		c->cap_stack = c->cap_stack ? c->cap_stack * 2 : 32;
		c->stack = st_xrealloc(c->stack, c->cap_stack * sizeof *c->stack);
	}
	c->stack[c->n_stack++] = n;
	return true;
}

static void collect(collection *c, st_arena *a, const st_bfile *f, const char *src, size_t n)
{
	*c = (collection){.a = a, .src = src, .src_n = n};
	st_bash_walk(&f->h, visit, c);
	/* stable insertion sort by offset: Walk visits redirections after the command */
	for (size_t i = 1; i < c->n_cmds; i++) {
		cmd_word w = c->cmds[i];
		size_t j = i;
		while (j > 0 && c->cmds[j - 1].off > w.off) {
			c->cmds[j] = c->cmds[j - 1];
			j--;
		}
		c->cmds[j] = w;
	}
}

static void collection_free(collection *c)
{
	free(c->cmds);
	free(c->funcs);
	free(c->stack);
}

static bool resolves(const collection *c, const cmd_word *w, const st_classify_env *env)
{
	if (!w->literal)
		return true;
	for (size_t i = 0; i < c->n_funcs; i++)
		if (!strcmp(c->funcs[i].name, w->value) && c->funcs[i].off < w->off)
			return true;
	if (strchr(w->value, '/'))
		return env->executable(env->ud, w->value);
	return env->command(env->ud, w->value) != ST_CMD_NONE;
}

static const cmd_word *first_unresolved(const collection *c, const st_classify_env *env)
{
	for (size_t i = 0; i < c->n_cmds; i++)
		if (!resolves(c, &c->cmds[i], env))
			return &c->cmds[i];
	return NULL;
}

static bool ascii_letter(int b) { return (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z'); }

static size_t strip_punct(const char *s, size_t n)
{
	return n > 0 && (s[n - 1] == ',' || s[n - 1] == '.' || s[n - 1] == '!') ? n - 1 : n;
}

static bool prose_word(const char *s)
{
	size_t n = strip_punct(s, strlen(s));
	if (!n)
		return false;
	for (size_t i = 0; i < n; i++)
		if (!ascii_letter((unsigned char)s[i]) && !(s[i] >= '0' && s[i] <= '9'))
			return false;
	return true;
}

static bool is_stopword(const char *s)
{
	size_t n = strip_punct(s, strlen(s));
	char low[16];
	if (n >= sizeof low)
		return false;
	for (size_t i = 0; i < n; i++)
		low[i] = (char)tolower((unsigned char)s[i]);
	low[n] = 0;
	return in_list(stopwords, ST_ARRAY_LEN(stopwords), low);
}

/* prose: rule 8 */
static const char *prose(const collection *c, const st_classify_env *env)
{
	for (size_t i = 0; i < c->n_cmds; i++) {
		const cmd_word *w = &c->cmds[i];
		if ((!w->call && !w->decl) || !w->literal || !strcmp(w->value, "echo") || !strcmp(w->value, "printf"))
			continue;
		if (!w->stmt || w->stmt->redirs.n > 0 || !resolves(c, w, env))
			continue;
		const char *args[64];
		size_t na = 0;
		bool ok = true;
		if (w->call) {
			for (uint32_t k = 1; k < w->call->args.n && ok; k++) {
				const char *v = literal_of((const st_bword *)w->call->args.v[k]);
				if (!v || !prose_word(v) || na == ST_ARRAY_LEN(args))
					ok = false;
				else
					args[na++] = v;
			}
		} else {
			for (uint32_t k = 0; k < w->decl->args.n && ok; k++) {
				const st_bassign *as = (const st_bassign *)w->decl->args.v[k];
				if (!as->naked || !as->name || as->value || as->index || as->array ||
				    !prose_word(as->name->value) || na == ST_ARRAY_LEN(args))
					ok = false;
				else
					args[na++] = as->name->value;
			}
		}
		if (!ok)
			continue;
		for (size_t k = 0; k < na; k++)
			if (is_stopword(args[k]) && !env->exists(env->ud, args[k]))
				return args[k];
	}
	return NULL;
}

/* question: rule 7 */
static const char *question(const collection *c, const st_classify_env *env)
{
	if (c->words < 2 || !c->last)
		return NULL;
	const char *v = literal_of(c->last);
	size_t n = v ? strlen(v) : 0;
	if (!v || !n || v[n - 1] != '?' || env->glob_matches(env->ud, v))
		return NULL;
	return v;
}

static void set_commands(st_arena *a, const collection *c, st_route *out)
{
	out->n_commands = c->n_cmds;
	out->commands = c->n_cmds ? st_arena_alloc(a, c->n_cmds * sizeof *out->commands) : NULL;
	for (size_t i = 0; i < c->n_cmds; i++)
		out->commands[i] = (char *)c->cmds[i].value;
}

static bool is_incomplete(const st_bash_err *e)
{
	return e->failed && !e->lang_error &&
	       (e->incomplete || !strncmp(e->text, "unclosed here-document", 22));
}

/* ParseError.Error() / LangError.Error() with an empty filename */
static char *err_string(st_arena *a, const st_bash_err *e)
{
	char lc[32];
	unsigned line = st_bpos_line(e->pos), col = st_bpos_col(e->pos);
	if (line)
		snprintf(lc, sizeof lc, "%u:", line);
	else
		snprintf(lc, sizeof lc, "?:");
	size_t k = strlen(lc);
	if (col)
		snprintf(lc + k, sizeof lc - k, "%u", col);
	else
		snprintf(lc + k, sizeof lc - k, "?");
	size_t ln = strlen(lc), tn = strlen(e->text);
	char *s = st_arena_alloc(a, ln + tn + 3);
	memcpy(s, lc, ln);
	memcpy(s + ln, ": ", 2);
	memcpy(s + ln + 2, e->text, tn + 1);
	return s;
}

/* contraction: rule 4.1 */
static char *contraction(st_arena *a, const char *text, size_t n, const st_bash_err *e)
{
	if (e->lang_error || strncmp(e->text, "reached EOF without closing quote", 33))
		return NULL;
	size_t off = st_bpos_offset(e->pos);
	if (off == 0 || off + 1 >= n || (text[off] != '\'' && text[off] != '"'))
		return NULL;
	if (!ascii_letter((unsigned char)text[off - 1]) || !ascii_letter((unsigned char)text[off + 1]))
		return NULL;
	size_t start = off;
	while (start > 0 && !strchr(" \t\n", text[start - 1]))
		start--;
	size_t end = off;
	while (end < n && !(text[end] == ' ' || text[end] == '\t' || text[end] == '\n'))
		end++;
	return st_arena_strndup(a, text + start, end - start);
}

static const st_bash_opts plain_opts = {.keep_comments = true};
static const st_bash_opts recover_opts = {.keep_comments = true, .recover_max = 16};

int st_classify(st_arena *arena, const char *text, size_t n, const char *force, const st_classify_env *env,
		st_route *out)
{
	*out = (st_route){.detail = ""};
	if (force && *force) {
		if (strcmp(force, "shell") && strcmp(force, "llm")) {
			st_seterr("classify: force must be shell or llm, not %s", force);
			return -1;
		}
		out->route = !strcmp(force, "shell") ? "shell" : "llm";
		out->reason = "forced";
		return 0;
	}
	st_bash_err e;
	if (n >= 2 && text[0] == '$' && text[1] == ' ') {
		st_bash_parse(arena, text + 2, n - 2, &plain_opts, &e);
		out->route = "shell";
		out->reason = "forced";
		if (is_incomplete(&e)) {
			out->route = "more";
			out->reason = "incomplete";
		}
		return 0;
	}
	bool blank = true;
	for (size_t i = 0; i < n && blank; i++)
		blank = text[i] == ' ' || text[i] == '\t' || text[i] == '\n';
	if (blank) {
		out->route = "none";
		out->reason = "empty";
		return 0;
	}
	st_bfile *f = st_bash_parse(arena, text, n, &plain_opts, &e);
	if (!e.failed && f->stmts.n == 0 && f->last.n > 0) {
		out->route = "llm";
		out->reason = "comment";
		return 0;
	}
	collection c;
	if (is_incomplete(&e)) {
		char *tok = contraction(arena, text, n, &e);
		if (tok) {
			out->route = "llm";
			out->reason = "contraction";
			out->detail = tok;
			return 0;
		}
		size_t sn = n;
		if (!strncmp(e.text, "unclosed here-document", 22)) {
			size_t off = st_bpos_offset(e.pos);
			if (off > n)
				off = n;
			const char *nl = memchr(text + off, '\n', n - off);
			if (nl)
				sn = (size_t)(nl - text);
		}
		st_bash_err re;
		st_bfile *rf = st_bash_parse(arena, text, sn, &recover_opts, &re);
		collect(&c, arena, rf, text, sn);
		set_commands(arena, &c, out);
		const cmd_word *bad = first_unresolved(&c, env);
		if (bad) {
			out->route = "llm";
			out->reason = "unresolved";
			out->detail = (char *)bad->value;
		} else if (rf->stmts.n > 0) {
			out->route = "more";
			out->reason = "incomplete";
		} else {
			out->route = "llm";
			out->reason = "syntax_error";
			out->detail = err_string(arena, &e);
		}
		collection_free(&c);
		return 0;
	}
	if (e.failed) {
		out->route = "llm";
		out->reason = "syntax_error";
		out->detail = err_string(arena, &e);
		return 0;
	}
	collect(&c, arena, f, text, n);
	set_commands(arena, &c, out);
	const cmd_word *bad = first_unresolved(&c, env);
	const char *d;
	if (bad) {
		out->route = "llm";
		out->reason = "unresolved";
		out->detail = (char *)bad->value;
	} else if ((d = question(&c, env))) {
		out->route = "llm";
		out->reason = "question";
		out->detail = (char *)d;
	} else if ((d = prose(&c, env))) {
		out->route = "llm";
		out->reason = "prose";
		out->detail = (char *)d;
	} else {
		out->route = "shell";
		out->reason = "resolved";
	}
	collection_free(&c);
	return 0;
}

/* ---- host environment (classify/env.go HostEnv) ---- */

#define MAX_CACHED_NAMES 4096
#define CACHE_SLOTS (2 * MAX_CACHED_NAMES) /* open-addressing index, load <= 1/2 */
/* PATH directories are re-stat'ed at most once per second between updates;
 * st_host_env_update forces a check (Go: classify/env.go statInterval). */
#define STAT_INTERVAL_NS 1000000000LL

typedef struct {
	char *name;
	bool found;
} cache_ent;

struct st_host_env {
	st_classify_env iface;
	char *cwd, *path;
	char **functions, **aliases;
	size_t n_functions, n_aliases;
	/* PATH cache, keyed by PATH + cwd and each directory's mtime */
	char *key_path, *key_cwd; /* what dirs were resolved for; NULL = never */
	char **dirs;
	struct { int64_t mtime; bool ok; } *stamps;
	size_t n_dirs;
	cache_ent *lookup;    /* MAX_CACHED_NAMES entries, filled in order */
	uint16_t *slots;      /* CACHE_SLOTS: 0 = empty, else lookup index + 1 */
	size_t n_lookup;
	int64_t checked_ns;   /* last stamp check (monotonic); 0 forces one */
};

static char **dup_names(const char *const *names, size_t n)
{
	char **r = st_xcalloc(n ? n : 1, sizeof *r);
	for (size_t i = 0; i < n; i++)
		r[i] = st_xstrndup(names[i], strlen(names[i]));
	return r;
}

static void free_names(char **names, size_t n)
{
	for (size_t i = 0; i < n; i++)
		free(names[i]);
	free(names);
}

static bool has_name(char *const *names, size_t n, const char *s)
{
	for (size_t i = 0; i < n; i++)
		if (!strcmp(names[i], s))
			return true;
	return false;
}

/* fixedKind: alias, keyword, function, builtin */
static st_cmd_kind fixed_kind(const char *name, char *const *aliases, size_t na, char *const *functions,
			      size_t nf)
{
	if (has_name(aliases, na, name))
		return ST_CMD_ALIAS;
	if (in_list(keywords, ST_ARRAY_LEN(keywords), name))
		return ST_CMD_KEYWORD;
	if (has_name(functions, nf, name))
		return ST_CMD_FUNCTION;
	if (in_list(builtins, ST_ARRAY_LEN(builtins), name))
		return ST_CMD_BUILTIN;
	return ST_CMD_NONE;
}

/* filepath.Join(cwd, p) for relative p, with filepath.Clean */
static char *clean_join(const char *cwd, const char *p)
{
	st_buf b = {0};
	if (p[0] != '/') {
		st_buf_puts(&b, cwd);
		st_buf_putc(&b, '/');
	}
	st_buf_puts(&b, p);
	/* Clean: collapse //, drop ".", resolve ".." lexically */
	char *s = b.p;
	bool abs = s[0] == '/';
	char **parts = st_xmalloc((b.n + 1) * sizeof *parts);
	size_t np = 0;
	char *sv;
	for (char *t = strtok_r(s, "/", &sv); t; t = strtok_r(NULL, "/", &sv)) {
		if (!strcmp(t, "."))
			continue;
		if (!strcmp(t, "..")) {
			if (np > 0 && strcmp(parts[np - 1], ".."))
				np--;
			else if (!abs)
				parts[np++] = t;
			continue;
		}
		parts[np++] = t;
	}
	st_buf o = {0};
	if (abs)
		st_buf_putc(&o, '/');
	for (size_t i = 0; i < np; i++) {
		if (i)
			st_buf_putc(&o, '/');
		st_buf_puts(&o, parts[i]);
	}
	if (!o.n)
		st_buf_putc(&o, '.');
	free(parts);
	st_buf_free(&b);
	return o.p;
}

static char *host_abs(const st_host_env *h, const char *p)
{
	if (p[0] == '/')
		return clean_join("", p);
	return clean_join(h->cwd, *p ? p : ".");
}

static bool is_executable(const char *p)
{
	struct stat st;
	return !stat(p, &st) && S_ISREG(st.st_mode) && !access(p, X_OK);
}

static void stamp_of(const char *dir, int64_t *mtime, bool *ok)
{
	struct stat st;
	*ok = !stat(dir, &st);
#if defined(__APPLE__)
	*mtime = *ok ? (int64_t)st.st_mtimespec.tv_sec * 1000000000 + st.st_mtimespec.tv_nsec : 0;
#else
	*mtime = *ok ? (int64_t)st.st_mtim.tv_sec * 1000000000 + st.st_mtim.tv_nsec : 0;
#endif
}

static void clear_lookup(st_host_env *h)
{
	for (size_t i = 0; i < h->n_lookup; i++)
		free(h->lookup[i].name);
	h->n_lookup = 0;
	if (h->slots)
		memset(h->slots, 0, CACHE_SLOTS * sizeof *h->slots);
}

/* FNV-1a */
static size_t name_hash(const char *s)
{
	uint32_t x = 2166136261u;
	for (; *s; s++)
		x = (x ^ (unsigned char)*s) * 16777619u;
	return x;
}

/* the slot holding name, or the empty slot where it belongs */
static uint16_t *find_slot(st_host_env *h, const char *name)
{
	size_t i = name_hash(name) & (CACHE_SLOTS - 1);
	for (;; i = (i + 1) & (CACHE_SLOTS - 1)) {
		uint16_t v = h->slots[i];
		if (!v || !strcmp(h->lookup[v - 1].name, name))
			return &h->slots[i];
	}
}

static void host_validate(st_host_env *h)
{
	int64_t now = st_mono_ns();
	if (!h->key_path || strcmp(h->key_path, h->path) || strcmp(h->key_cwd, h->cwd)) {
		free(h->key_path);
		free(h->key_cwd);
		h->key_path = st_xstrndup(h->path, strlen(h->path));
		h->key_cwd = st_xstrndup(h->cwd, strlen(h->cwd));
		free_names(h->dirs, h->n_dirs);
		free(h->stamps);
		h->n_dirs = 0;
		size_t cap = 1;
		for (const char *s = h->path; *s; s++)
			cap += *s == ':';
		h->dirs = st_xcalloc(cap, sizeof *h->dirs);
		h->stamps = st_xcalloc(cap, sizeof *h->stamps);
		const char *s = h->path;
		if (*s) {
			for (;;) {
				const char *e = strchr(s, ':');
				size_t len = e ? (size_t)(e - s) : strlen(s);
				char *d = st_xstrndup(s, len);
				h->dirs[h->n_dirs] = host_abs(h, d);
				free(d);
				stamp_of(h->dirs[h->n_dirs], &h->stamps[h->n_dirs].mtime, &h->stamps[h->n_dirs].ok);
				h->n_dirs++;
				if (!e)
					break;
				s = e + 1;
			}
		}
		clear_lookup(h);
		h->checked_ns = now;
		return;
	}
	if (h->checked_ns && now - h->checked_ns < STAT_INTERVAL_NS)
		return;
	h->checked_ns = now;
	bool changed = false;
	for (size_t i = 0; i < h->n_dirs; i++) {
		int64_t m;
		bool ok;
		stamp_of(h->dirs[i], &m, &ok);
		if (m != h->stamps[i].mtime || ok != h->stamps[i].ok) {
			h->stamps[i].mtime = m;
			h->stamps[i].ok = ok;
			changed = true;
		}
	}
	if (changed)
		clear_lookup(h);
}

static st_cmd_kind host_command(void *ud, const char *name)
{
	st_host_env *h = ud;
	if (!*name)
		return ST_CMD_NONE;
	st_cmd_kind k = fixed_kind(name, h->aliases, h->n_aliases, h->functions, h->n_functions);
	if (k != ST_CMD_NONE)
		return k;
	if (strchr(name, '/'))
		return ST_CMD_NONE;
	if (!h->lookup) {
		h->lookup = st_xcalloc(MAX_CACHED_NAMES, sizeof *h->lookup);
		h->slots = st_xcalloc(CACHE_SLOTS, sizeof *h->slots);
	}
	host_validate(h);
	uint16_t *slot = find_slot(h, name);
	if (*slot)
		return h->lookup[*slot - 1].found ? ST_CMD_FILE : ST_CMD_NONE;
	bool found = false;
	for (size_t i = 0; i < h->n_dirs && !found; i++) {
		if (!h->stamps[i].ok)
			continue;
		char *p = clean_join(h->dirs[i], name);
		found = is_executable(p);
		free(p);
	}
	if (h->n_lookup >= MAX_CACHED_NAMES) {
		clear_lookup(h);
		slot = find_slot(h, name);
	}
	*slot = (uint16_t)(h->n_lookup + 1);
	h->lookup[h->n_lookup].name = st_xstrndup(name, strlen(name));
	h->lookup[h->n_lookup].found = found;
	h->n_lookup++;
	return found ? ST_CMD_FILE : ST_CMD_NONE;
}

static bool host_executable(void *ud, const char *path)
{
	char *p = host_abs(ud, path);
	bool r = is_executable(p);
	free(p);
	return r;
}

static bool host_exists(void *ud, const char *path)
{
	char *p = host_abs(ud, path);
	struct stat st;
	bool r = !lstat(p, &st);
	free(p);
	return r;
}

static char *fs_path(const st_host_env *h, const char *p)
{
	if (p[0] == '/')
		return st_xstrndup(p, strlen(p));
	return clean_join(h->cwd, *p ? p : ".");
}

static void host_names(void *ud, const char *dir, bool (*each)(void *arg, const char *name), void *arg)
{
	char *p = fs_path(ud, dir);
	DIR *d = opendir(p);
	free(p);
	if (!d)
		return;
	struct dirent *de;
	while ((de = readdir(d)))
		if (!each(arg, de->d_name))
			break;
	closedir(d);
}

static void host_stat(void *ud, const char *path, bool *exists, bool *is_dir)
{
	char *p = fs_path(ud, path);
	struct stat st;
	if (!stat(p, &st)) {
		*exists = true;
		*is_dir = S_ISDIR(st.st_mode);
	} else {
		*exists = !lstat(p, &st);
		*is_dir = false;
	}
	free(p);
}

static bool host_glob(void *ud, const char *pattern)
{
	st_glob_fs fs = {ud, host_names, host_stat};
	return st_glob_matches(&fs, pattern);
}

st_host_env *st_host_env_new(void)
{
	st_host_env *h = st_xcalloc(1, sizeof *h);
	h->iface = (st_classify_env){h, host_command, host_executable, host_exists, host_glob};
	h->cwd = st_xstrndup(".", 1);
	h->path = st_xstrndup("", 0);
	h->functions = st_xcalloc(1, sizeof *h->functions);
	h->aliases = st_xcalloc(1, sizeof *h->aliases);
	return h;
}

void st_host_env_update(st_host_env *h, const char *cwd, const char *path, const char *const *functions,
			size_t n_functions, const char *const *aliases, size_t n_aliases)
{
	free(h->cwd);
	free(h->path);
	h->cwd = st_xstrndup(cwd ? cwd : "", cwd ? strlen(cwd) : 0);
	h->path = st_xstrndup(path ? path : "", path ? strlen(path) : 0);
	free_names(h->functions, h->n_functions);
	free_names(h->aliases, h->n_aliases);
	h->functions = dup_names(functions, n_functions);
	h->n_functions = n_functions;
	h->aliases = dup_names(aliases, n_aliases);
	h->n_aliases = n_aliases;
	h->checked_ns = 0;
}

const st_classify_env *st_host_env_iface(st_host_env *h) { return &h->iface; }

void st_host_env_free(st_host_env *h)
{
	if (!h)
		return;
	free(h->cwd);
	free(h->path);
	free_names(h->functions, h->n_functions);
	free_names(h->aliases, h->n_aliases);
	free(h->key_path);
	free(h->key_cwd);
	free_names(h->dirs, h->n_dirs);
	free(h->stamps);
	clear_lookup(h);
	free(h->slots);
	free(h->lookup);
	free(h);
}

/* ---- sting classify [--json] [--force shell|llm] [text ...] ---- */

static void emit(st_buf *o, bool as_json, const char *text, size_t n, const st_route *r)
{
	if (!as_json) {
		st_buf_printf(o, "%s\t%s\t%s\n", r->route, r->reason, r->detail);
		return;
	}
	st_buf_puts(o, "{\"text\":");
	st_json_put_str(o, text, n);
	st_buf_puts(o, ",\"route\":");
	st_json_put_cstr(o, r->route);
	st_buf_puts(o, ",\"reason\":");
	st_json_put_cstr(o, r->reason);
	if (r->detail && *r->detail) {
		st_buf_puts(o, ",\"detail\":");
		st_json_put_cstr(o, r->detail);
	}
	if (r->n_commands) {
		st_buf_puts(o, ",\"commands\":[");
		for (size_t i = 0; i < r->n_commands; i++) {
			if (i)
				st_buf_putc(o, ',');
			st_json_put_cstr(o, r->commands[i]);
		}
		st_buf_putc(o, ']');
	}
	st_buf_puts(o, "}\n");
}

static int flush_out(st_buf *o)
{
	size_t n = fwrite(o->p ? o->p : "", 1, o->n, stdout);
	bool ok = n == o->n;
	st_buf_reset(o);
	if (!ok) {
		fprintf(stderr, "sting classify: write error\n");
		return -1;
	}
	return 0;
}

int cmd_classify(int argc, char **argv)
{
	bool as_json = false;
	const char *force = "";
	int i = 1;
	for (; i < argc; i++) {
		const char *a = argv[i];
		if (a[0] != '-' || !a[1])
			break;
		if (!strcmp(a, "--")) {
			i++;
			break;
		}
		const char *f = a + 1 + (a[1] == '-');
		const char *eq = strchr(f, '=');
		size_t fl = eq ? (size_t)(eq - f) : strlen(f);
		if (fl == 4 && !strncmp(f, "json", 4)) {
			as_json = !eq || !strcmp(eq + 1, "true") || !strcmp(eq + 1, "1");
		} else if (fl == 5 && !strncmp(f, "force", 5)) {
			if (eq) {
				force = eq + 1;
			} else if (i + 1 < argc) {
				force = argv[++i];
			} else {
				fprintf(stderr, "flag needs an argument: -force\n");
				return 2;
			}
		} else if (fl == 1 && (f[0] == 'h')) {
			fprintf(stderr, "usage: sting classify [--json] [--force shell|llm] [text ...]\n");
			return 2;
		} else {
			fprintf(stderr, "flag provided but not defined: -%.*s\n"
					"usage: sting classify [--json] [--force shell|llm] [text ...]\n",
				(int)fl, f);
			return 2;
		}
	}
	if (*force && strcmp(force, "shell") && strcmp(force, "llm")) {
		fprintf(stderr, "sting classify: --force must be shell or llm, not \"%s\"\n", force);
		return 2;
	}
	char cwd[4096];
	if (!getcwd(cwd, sizeof cwd)) {
		perror("sting classify");
		return 2;
	}
	st_host_env *h = st_host_env_new();
	const char *path = getenv("PATH");
	st_host_env_update(h, cwd, path ? path : "", NULL, 0, NULL, 0);
	const st_classify_env *env = st_host_env_iface(h);
	st_buf out = {0};
	int rc = 0;
	if (i < argc) {
		for (; i < argc && rc == 0; i++) {
			st_arena *a = st_arena_new(1 << 14);
			st_route r;
			st_classify(a, argv[i], strlen(argv[i]), force, env, &r);
			emit(&out, as_json, argv[i], strlen(argv[i]), &r);
			st_arena_free(a);
			if (flush_out(&out))
				rc = 1;
		}
	} else {
		st_buf buf = {0};
		bool more = false;
		char *line = NULL;
		size_t cap = 0;
		ssize_t got;
		while (rc == 0 && (got = getline(&line, &cap, stdin)) >= 0) {
			size_t n = (size_t)got;
			if (n && line[n - 1] == '\n')
				n--;
			if (n && line[n - 1] == '\r')
				n--;
			if (n > (1u << 20)) {
				fprintf(stderr, "sting classify: bufio.Scanner: token too long\n");
				rc = 1;
				break;
			}
			if (!more)
				st_buf_reset(&buf);
			else
				st_buf_putc(&buf, '\n');
			st_buf_put(&buf, line, n);
			st_arena *a = st_arena_new(1 << 14);
			st_route r;
			st_classify(a, buf.p ? buf.p : "", buf.n, force, env, &r);
			more = !strcmp(r.route, "more");
			emit(&out, as_json, buf.p ? buf.p : "", buf.n, &r);
			st_arena_free(a);
			if (flush_out(&out))
				rc = 1;
		}
		free(line);
		st_buf_free(&buf);
	}
	st_buf_free(&out);
	st_host_env_free(h);
	return rc;
}
