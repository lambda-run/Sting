/* glob.c - glob_matches of spec/classify.md: does an unquoted pattern match
 * at least one path (bash rules, nullglob and dotglob off). Same algorithm
 * as the Go implementation (classify/glob.go in the go worktree).
 */
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "internal.h"

static int32_t dec(const char *s, size_t n, int *w)
{
	return go_decode_rune((const unsigned char *)s, n, w);
}

/* POSIX character classes; non-ASCII runes count as letters/printables. */
static bool in_class(const char *c, size_t n, int32_t r)
{
#define IS(name) (n == sizeof(name) - 1 && !memcmp(c, name, n))
	bool ascii = r < 0x80;
	if (IS("alnum"))
		return ascii ? isalnum(r) : true;
	if (IS("alpha"))
		return ascii ? isalpha(r) : true;
	if (IS("blank"))
		return r == ' ' || r == '\t';
	if (IS("cntrl"))
		return ascii ? iscntrl(r) : (r >= 0x80 && r < 0xA0);
	if (IS("digit"))
		return r >= '0' && r <= '9';
	if (IS("graph"))
		return ascii ? isgraph(r) : true;
	if (IS("lower"))
		return ascii && islower(r);
	if (IS("print"))
		return ascii ? isprint(r) : true;
	if (IS("punct"))
		return ascii && ispunct(r);
	if (IS("space"))
		return ascii ? isspace(r) : (r == 0x85 || r == 0xA0);
	if (IS("upper"))
		return ascii && isupper(r);
	if (IS("word"))
		return r == '_' || (ascii ? isalnum(r) : true);
	if (IS("xdigit"))
		return ascii && isxdigit(r);
#undef IS
	return false;
}

/* matchBracket: p starts at '['. valid=false when there is no closing ']'. */
static bool match_bracket(const char *p, size_t n, int32_t r, size_t *width, bool *valid)
{
	size_t i = 1;
	bool negate = i < n && (p[i] == '!' || p[i] == '^');
	if (negate)
		i++;
	bool first = true, matched = false;
	while (i < n) {
		if (p[i] == ']' && !first) {
			*width = i + 1;
			*valid = true;
			return matched != negate;
		}
		first = false;
		if (p[i] == '[' && i + 1 < n && p[i + 1] == ':') {
			const char *end = NULL;
			for (size_t k = i + 2; k + 1 < n; k++)
				if (p[k] == ':' && p[k + 1] == ']') {
					end = p + k;
					break;
				}
			if (end) {
				matched = matched || in_class(p + i + 2, (size_t)(end - (p + i + 2)), r);
				i = (size_t)(end - p) + 2;
				continue;
			}
		}
		if (p[i] == '\\' && i + 1 < n)
			i++;
		int w;
		int32_t lo = dec(p + i, n - i, &w);
		i += (size_t)w;
		if (i + 1 < n && p[i] == '-' && p[i + 1] != ']') {
			i++;
			if (p[i] == '\\' && i + 1 < n)
				i++;
			int32_t hi = dec(p + i, n - i, &w);
			i += (size_t)w;
			matched = matched || (lo <= r && r <= hi);
			continue;
		}
		matched = matched || r == lo;
	}
	*valid = false;
	*width = 0;
	return false;
}

static bool match_pattern(const char *p, const char *s)
{
	size_t pn = strlen(p), sn = strlen(s);
	long star_p = -1, star_s = -1;
	size_t i = 0, j = 0;
	while (j < sn) {
		if (i < pn) {
			int w;
			switch (p[i]) {
			case '*':
				while (i < pn && p[i] == '*')
					i++;
				star_p = (long)i;
				star_s = (long)j;
				continue;
			case '?':
				dec(s + j, sn - j, &w);
				i++;
				j += (size_t)w;
				continue;
			case '[': {
				int32_t r = dec(s + j, sn - j, &w);
				size_t width;
				bool valid;
				bool ok = match_bracket(p + i, pn - i, r, &width, &valid);
				if (valid) {
					if (ok) {
						i += width;
						j += (size_t)w;
						continue;
					}
					break;
				}
				if (s[j] == '[') {
					i++;
					j++;
					continue;
				}
				break;
			}
			case '\\':
				if (i + 1 < pn && p[i + 1] == s[j]) {
					i += 2;
					j++;
					continue;
				}
				if (i + 1 == pn && s[j] == '\\') {
					i++;
					j++;
					continue;
				}
				break;
			default:
				if (p[i] == s[j]) {
					i++;
					j++;
					continue;
				}
			}
		}
		if (star_p < 0)
			return false;
		int w;
		dec(s + star_s, sn - (size_t)star_s, &w);
		star_s += w;
		i = (size_t)star_p;
		j = (size_t)star_s;
	}
	while (i < pn && p[i] == '*')
		i++;
	return i == pn;
}

static bool has_glob_meta(const char *c)
{
	for (size_t i = 0; c[i]; i++) {
		if (c[i] == '\\') {
			if (!c[++i])
				break;
		} else if (c[i] == '*' || c[i] == '?' || c[i] == '[') {
			return true;
		}
	}
	return false;
}

static char *join_path(const char *base, const char *name)
{
	size_t bn = strlen(base), nn = strlen(name);
	char *r = st_xmalloc(bn + nn + 2);
	if (!bn) {
		memcpy(r, name, nn + 1);
	} else if (!strcmp(base, "/")) {
		r[0] = '/';
		memcpy(r + 1, name, nn + 1);
	} else {
		memcpy(r, base, bn);
		r[bn] = '/';
		memcpy(r + bn + 1, name, nn + 1);
	}
	return r;
}

typedef struct {
	const st_glob_fs *fs;
	char **comps;
	size_t ncomps;
	bool dir_only;
} gw;

static bool glob_walk(const gw *g, const char *base, size_t ci);

typedef struct {
	const gw *g;
	const char *base;
	size_t ci;
	bool dot_ok, found;
} each_ctx;

static bool each_name(void *arg, const char *name)
{
	each_ctx *e = arg;
	const char *c = e->g->comps[e->ci];
	if (!strcmp(name, ".") || !strcmp(name, "..") || (name[0] == '.' && !e->dot_ok) || !match_pattern(c, name))
		return true;
	char *p = join_path(e->base, name);
	bool exists, is_dir;
	e->g->fs->stat(e->g->fs->ud, p, &exists, &is_dir);
	bool last = e->ci + 1 == e->g->ncomps;
	if (last) {
		if (!e->g->dir_only || is_dir)
			e->found = true;
	} else if (is_dir && glob_walk(e->g, p, e->ci + 1)) {
		e->found = true;
	}
	free(p);
	return !e->found;
}

static bool glob_walk(const gw *g, const char *base, size_t ci)
{
	const char *c = g->comps[ci];
	bool last = ci + 1 == g->ncomps;
	if (!has_glob_meta(c)) {
		size_t n = strlen(c);
		char *u = st_xmalloc(n + 1), *o = u;
		for (size_t i = 0; i < n; i++) {
			if (c[i] == '\\' && i + 1 < n)
				i++;
			*o++ = c[i];
		}
		*o = 0;
		char *p = join_path(base, u);
		free(u);
		bool exists, is_dir, r;
		g->fs->stat(g->fs->ud, p, &exists, &is_dir);
		if (!exists)
			r = false;
		else if (last)
			r = !g->dir_only || is_dir;
		else if (!is_dir)
			r = false;
		else
			r = glob_walk(g, p, ci + 1);
		free(p);
		return r;
	}
	each_ctx e = {g, base, ci, c[0] == '.' || !strncmp(c, "\\.", 2), false};
	g->fs->names(g->fs->ud, base, each_name, &e);
	return e.found;
}

bool st_glob_matches(const st_glob_fs *fs, const char *pattern)
{
	size_t n = strlen(pattern);
	if (!n)
		return false;
	const char *base = pattern[0] == '/' ? "/" : "";
	gw g = {fs, NULL, 0, pattern[n - 1] == '/'};
	char *copy = st_xstrndup(pattern, n);
	g.comps = st_xmalloc((n / 2 + 2) * sizeof *g.comps);
	char *sv;
	for (char *tok = strtok_r(copy, "/", &sv); tok; tok = strtok_r(NULL, "/", &sv))
		g.comps[g.ncomps++] = tok;
	bool r;
	if (!g.ncomps) {
		bool exists, is_dir;
		fs->stat(fs->ud, base, &exists, &is_dir);
		r = exists;
	} else {
		r = glob_walk(&g, base, 0);
	}
	free(g.comps);
	free(copy);
	return r;
}
