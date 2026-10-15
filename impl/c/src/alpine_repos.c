/* alpine_repos.c - env.repositories (spec/env.md section 3.1): repository
 * names and lines of apk's repositories file, parsed as apk-tools v3.0.8
 * apk_repoparser_parse does with keywords allowed (AT/src/repoparser.c). */
#include "sting/alpine.h"

#include <stdlib.h>
#include <string.h>

#include "sting/apk.h"
#include "sting/config.h"

bool st_alpine_world_dep_ok(const char *spec)
{
	return st_apk_parse_world_dep(spec) == ST_APK_OK;
}

bool st_alpine_is_repo_name(const char *elem)
{
	if (!*elem || !strcmp(elem, "set") || !strcmp(elem, "v2") || !strcmp(elem, "v3") || !strcmp(elem, "ndx"))
		return false;
	for (size_t i = 0; elem[i]; i++) {
		unsigned char c = (unsigned char)elem[i];
		bool alnum = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
		if (!alnum && (i == 0 || (c != '.' && c != '_' && c != '-')))
			return false;
	}
	return true;
}

void st_alpine_release_dir(st_buf *b, const char *release)
{
	if (!strcmp(release, "edge"))
		st_buf_puts(b, "edge");
	else
		st_buf_printf(b, "v%s", release);
}

bool st_alpine_repo_local(const st_alpine_repo *r)
{
	return r->url[0] == '/' || !strncmp(r->url, "file://", 7);
}

void st_alpine_repo_index_url(st_buf *b, const st_alpine_repo *r, const char *arch)
{
	if (r->ndx)
		st_buf_puts(b, r->url);
	else
		st_buf_printf(b, "%s/%s/APKINDEX.tar.gz", r->url, arch);
}

void st_alpine_repo_package_url(st_buf *b, const st_alpine_repo *r, const char *arch, const char *name,
				const char *version)
{
	if (r->ndx) {
		const char *slash = strrchr(r->url, '/');
		size_t n = slash ? (size_t)(slash - r->url) : 0;
		st_buf_put(b, r->url, n);
		st_buf_printf(b, "/%s-%s.apk", name, version);
	} else {
		st_buf_printf(b, "%s/%s/%s-%s.apk", r->url, arch, name, version);
	}
}

/* mirror without trailing '/', then /<dir>/<name>. */
static void name_url(st_buf *b, const char *mirror, const char *release, const char *name)
{
	size_t n = strlen(mirror);
	while (n > 0 && mirror[n - 1] == '/')
		n--;
	st_buf_put(b, mirror, n);
	st_buf_putc(b, '/');
	st_alpine_release_dir(b, release);
	st_buf_printf(b, "/%s", name);
}

void st_alpine_repositories_file(st_buf *b, const char *const *elems, size_t n, const char *mirror,
				 const char *release)
{
	for (size_t i = 0; i < n; i++) {
		if (st_alpine_is_repo_name(elems[i]))
			name_url(b, mirror, release, elems[i]);
		else
			st_buf_puts(b, elems[i]);
		st_buf_putc(b, '\n');
	}
}

int st_alpine_arch(const char *machine, const char **arch)
{
	if (!strcmp(machine, "x86_64") || !strcmp(machine, "aarch64")) {
		*arch = !strcmp(machine, "x86_64") ? "x86_64" : "aarch64";
		return 0;
	}
	st_buf q = {0};
	st_config_quote(&q, machine, strlen(machine));
	st_seterr("unsupported architecture %s (x86_64 and aarch64 are supported)", q.p);
	st_buf_free(&q);
	return -1;
}

/* ---- apk_repoparser ---- */

typedef struct {
	char *key, *value;
	bool readonly;
} repo_var;

typedef struct {
	repo_var *vars;
	size_t nvars, capvars;
	const char *elem;
	st_alpine_repo *repos;
	size_t nrepos, caprepos;
	char *err; /* message of the element being parsed */
} parser;

typedef struct {
	const char *p;
	size_t n;
} span;

static bool sep(char c)
{
	return c == ' ' || c == '\t';
}

/* repoparser.c get_word: the word up to a separator, then the separators
 * skipped. */
static span get_word(span *line)
{
	size_t i = 0;
	while (i < line->n && !sep(line->p[i]))
		i++;
	span w = {line->p, i};
	while (i < line->n && sep(line->p[i]))
		i++;
	line->p += i;
	line->n -= i;
	return w;
}

static bool has_prefix(span s, const char *pre)
{
	size_t n = strlen(pre);
	return s.n >= n && !memcmp(s.p, pre, n);
}

static bool has_suffix(span s, const char *suf)
{
	size_t n = strlen(suf);
	return s.n >= n && !memcmp(s.p + s.n - n, suf, n);
}

static bool span_eq(span s, const char *w)
{
	return s.n == strlen(w) && !memcmp(s.p, w, s.n);
}

static bool span_has(span s, const char *needle)
{
	size_t n = strlen(needle);
	for (size_t i = 0; i + n <= s.n; i++)
		if (!memcmp(s.p + i, needle, n))
			return true;
	return false;
}

static bool is_url(span w)
{
	return (w.n > 0 && w.p[0] == '/') || span_has(w, "://");
}

static bool var_char(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

static void set_err(parser *p, const char *fmt_after_quote, const char *arg, size_t argn)
{
	st_buf b = {0};
	st_config_quote(&b, p->elem, strlen(p->elem));
	if (arg) {
		st_buf_puts(&b, fmt_after_quote);
		st_config_quote(&b, arg, argn);
	} else {
		st_buf_puts(&b, fmt_after_quote);
	}
	free(p->err);
	p->err = b.p;
}

static int syntax(parser *p)
{
	set_err(p, " is not a repository (a name, or [v2|ndx] [@tag] url [component\u2026], or set [-default] key=value)",
		NULL, 0);
	return -1;
}

static int v3(parser *p)
{
	set_err(p, ": v3 (Packages.adb) repositories are not supported", NULL, 0);
	return -1;
}

static repo_var *var_find(parser *p, const char *k, size_t n)
{
	for (size_t i = 0; i < p->nvars; i++)
		if (strlen(p->vars[i].key) == n && !memcmp(p->vars[i].key, k, n))
			return &p->vars[i];
	return NULL;
}

/* apk_blob_pull_uint followed by the "nothing left" check. */
static int pull_uint(span s, size_t *out)
{
	size_t n = 0, i = 0;
	while (i < s.n && s.p[i] >= '0' && s.p[i] <= '9')
		n = n * 10 + (size_t)(s.p[i++] - '0');
	if (i < s.n)
		return -1;
	*out = n;
	return 0;
}

/* apk_blob_subst: ${name} and ${name:len} expanded into *out (malloc'd). */
static int subst(parser *p, span s, char **out)
{
	st_buf b = {0};
	st_buf_put(&b, "", 0);
	for (;;) {
		size_t i = 0;
		while (i + 1 < s.n && !(s.p[i] == '$' && s.p[i + 1] == '{'))
			i++;
		if (i + 1 >= s.n)
			break;
		st_buf_put(&b, s.p, i);
		span key = {s.p + i + 2, s.n - i - 2};
		const char *close = memchr(key.p, '}', key.n);
		if (!close) {
			st_buf_free(&b);
			return syntax(p);
		}
		s.p = close + 1;
		s.n = key.n - (size_t)(close - key.p) - 1;
		key.n = (size_t)(close - key.p);
		size_t limit = SIZE_MAX;
		const char *colon = memchr(key.p, ':', key.n);
		if (colon) {
			span num = {colon + 1, key.n - (size_t)(colon - key.p) - 1};
			if (pull_uint(num, &limit) < 0) {
				st_buf_free(&b);
				return syntax(p);
			}
			key.n = (size_t)(colon - key.p);
		}
		repo_var *v = var_find(p, key.p, key.n);
		if (!v) {
			set_err(p, ": undefined variable ", key.p, key.n);
			st_buf_free(&b);
			return -1;
		}
		size_t vn = strlen(v->value);
		if (limit < vn)
			vn = limit;
		st_buf_put(&b, v->value, vn);
	}
	st_buf_put(&b, s.p, s.n);
	*out = b.p;
	return 0;
}

static void var_set(parser *p, const char *k, size_t kn, char *value, bool readonly)
{
	if (p->nvars == p->capvars) {
		p->capvars = p->capvars ? p->capvars * 2 : 8;
		p->vars = st_xrealloc(p->vars, p->capvars * sizeof *p->vars);
	}
	p->vars[p->nvars++] = (repo_var){st_xstrndup(k, kn), value, readonly};
}

static int parse_set(parser *p, span line)
{
	bool overwrite = true;
	while (line.n > 0 && line.p[0] == '-') {
		span key = get_word(&line);
		if (!span_eq(key, "-default"))
			return syntax(p);
		overwrite = false;
	}
	const char *eq = memchr(line.p, '=', line.n);
	if (!eq)
		return syntax(p);
	span key = {line.p, (size_t)(eq - line.p)};
	span value = {eq + 1, line.n - key.n - 1};
	if (has_prefix(key, "APK_") || key.n == 0 ||
	    !((key.p[0] >= 'a' && key.p[0] <= 'z') || (key.p[0] >= 'A' && key.p[0] <= 'Z')))
		return syntax(p);
	for (size_t i = 0; i < key.n; i++)
		if (!var_char(key.p[i]))
			return syntax(p);
	char *v;
	if (subst(p, value, &v) < 0)
		return -1;
	repo_var *old = var_find(p, key.p, key.n);
	if (old) {
		if (!overwrite || old->readonly) {
			free(v);
			return 0;
		}
		free(old->value);
		old->value = v;
		return 0;
	}
	var_set(p, key.p, key.n, v, false);
	return 0;
}

static void add_repo(parser *p, const char *tag, size_t tagn, bool ndx, char *url)
{
	if (p->nrepos == p->caprepos) {
		p->caprepos = p->caprepos ? p->caprepos * 2 : 8;
		p->repos = st_xrealloc(p->repos, p->caprepos * sizeof *p->repos);
	}
	p->repos[p->nrepos++] = (st_alpine_repo){tag ? st_xstrndup(tag, tagn) : NULL, ndx, url};
}

static void add_name(parser *p, const char *mirror, const char *release, const char *name)
{
	st_buf b = {0};
	name_url(&b, mirror, release, name);
	add_repo(p, NULL, 0, false, b.p);
}

/* apk_repoparser_parse(line, allow_keywords = true). */
static int parse(parser *p, span line)
{
	if (line.n == 0 || line.p[0] == '#')
		return syntax(p);
	span word = get_word(&line);
	if (word.n == 0)
		return syntax(p);
	int typ = 0; /* 0 unset, 1 v2, 2 ndx */
	if (word.p[0] != '@' && word.p[0] != '$' && !is_url(word)) {
		if (span_eq(word, "set"))
			return parse_set(p, line);
		else if (span_eq(word, "ndx"))
			typ = 2;
		else if (span_eq(word, "v2"))
			typ = 1;
		else if (span_eq(word, "v3"))
			return v3(p);
		else
			return syntax(p);
		word = get_word(&line);
		if (word.n == 0)
			return syntax(p);
	}
	span tag = {NULL, 0};
	if (word.p[0] == '@') {
		tag = word;
		word = get_word(&line);
		if (word.n == 0)
			return syntax(p);
	}
	if (!typ)
		typ = has_suffix(word, ".adb") || has_suffix(word, ".tar.gz") ? 2 : 1;
	char *u;
	if (subst(p, word, &u) < 0)
		return -1;
	size_t un = strlen(u);
	while (un > 0 && u[un - 1] == '/')
		u[--un] = 0;
	span us = {u, un};
	if (!is_url(us) || !(has_prefix(us, "http://") || has_prefix(us, "https://") || has_prefix(us, "file://") ||
			     has_prefix(us, "/"))) {
		free(u);
		return syntax(p);
	}
	if (typ == 2 && has_suffix(us, ".adb")) {
		free(u);
		return v3(p);
	}
	if (line.n == 0) {
		add_repo(p, tag.p, tag.n, typ == 2, u);
		return 0;
	}
	if (typ == 2) {
		free(u);
		return syntax(p);
	}
	char *comps;
	if (subst(p, line, &comps) < 0) {
		free(u);
		return -1;
	}
	for (char *c = comps, *next; c; c = next) {
		char *sp = strchr(c, ' ');
		next = sp ? sp + 1 : NULL;
		if (sp)
			*sp = 0;
		if (!*c)
			continue;
		st_buf b = {0};
		st_buf_printf(&b, "%s/%s", u, c);
		add_repo(p, tag.p, tag.n, false, b.p);
	}
	free(comps);
	free(u);
	return 0;
}

void st_alpine_repos_free(st_alpine_repo *r, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		free(r[i].tag);
		free(r[i].url);
	}
	free(r);
}

void st_alpine_repo_errors_free(st_alpine_repo_error *e, size_t n)
{
	for (size_t i = 0; i < n; i++)
		free(e[i].msg);
	free(e);
}

void st_alpine_expand_repos(const char *const *elems, size_t n, const char *mirror, const char *release,
			    const char *arch, st_alpine_repo **repos, size_t *nrepos, st_alpine_repo_error **errs,
			    size_t *nerrs, char **key_err)
{
	parser p = {0};
	var_set(&p, "APK_ARCH", 8, st_xstrndup(arch, strlen(arch)), true);
	st_alpine_repo_error *ev = NULL;
	size_t ne = 0;
	*repos = NULL;
	*nrepos = 0;
	*errs = NULL;
	*nerrs = 0;
	*key_err = NULL;
	for (size_t i = 0; i < n; i++) {
		const char *e = elems[i];
		bool dup = false;
		for (size_t j = 0; j < i && !dup; j++)
			dup = !strcmp(elems[j], e);
		char *msg = NULL;
		if (dup) {
			st_buf b = {0};
			st_config_quote(&b, e, strlen(e));
			st_buf_puts(&b, " is listed twice");
			msg = b.p;
		} else if (st_alpine_is_repo_name(e)) {
			add_name(&p, mirror, release, e);
		} else {
			p.elem = e;
			if (parse(&p, (span){e, strlen(e)}) < 0) {
				msg = p.err;
				p.err = NULL;
			}
		}
		if (msg) {
			ev = st_xrealloc(ev, (ne + 1) * sizeof *ev);
			ev[ne++] = (st_alpine_repo_error){i, msg};
		}
	}
	for (size_t i = 0; i < p.nvars; i++) {
		free(p.vars[i].key);
		free(p.vars[i].value);
	}
	free(p.vars);
	if (ne > 0) {
		st_alpine_repos_free(p.repos, p.nrepos);
		*errs = ev;
		*nerrs = ne;
		return;
	}
	st_buf b = {0};
	if (p.nrepos < 1 || p.nrepos > ST_ALPINE_MAX_REPOS) {
		st_buf_printf(&b, "must have between 1 and %d repositories, got %zu", ST_ALPINE_MAX_REPOS, p.nrepos);
		st_alpine_repos_free(p.repos, p.nrepos);
		*key_err = b.p;
		return;
	}
	size_t ntags = 0;
	for (size_t i = 0; i < p.nrepos; i++) {
		if (!p.repos[i].tag)
			continue;
		bool seen = false;
		for (size_t j = 0; j < i && !seen; j++)
			seen = p.repos[j].tag && !strcmp(p.repos[j].tag, p.repos[i].tag);
		ntags += !seen;
	}
	if (ntags > ST_ALPINE_MAX_TAGS) {
		st_buf_printf(&b, "must use at most %d tags, got %zu", ST_ALPINE_MAX_TAGS, ntags);
		st_alpine_repos_free(p.repos, p.nrepos);
		*key_err = b.p;
		return;
	}
	*repos = p.repos;
	*nrepos = p.nrepos;
}
