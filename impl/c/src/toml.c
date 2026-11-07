/* toml.c - TOML 1.1.0 decoder, document model and tagged JSON (toml.h).
 *
 * The structure, error texts and error positions mirror the Go build's
 * toml/parse.go one for one; keep them in step. A byte pre-pass rejects
 * invalid UTF-8, BOMs, bare CR and control characters first, so the grammar
 * below only sees clean text. Errors unwind with longjmp to st_toml_parse;
 * everything allocated so far lives in the caller's arena.
 */
#include "sting/toml.h"

#include <locale.h>
#if defined(__APPLE__)
#include <xlocale.h>
#endif
#include <math.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cmd.h"

/* Deepest nesting of arrays and inline tables; a top-level one is depth 1. */
#define MAX_DEPTH 128

/* Table states. */
enum {
	TAB_IMPLICIT, /* created as a parent by a header path */
	TAB_EXPLICIT, /* defined by a [header], a [[header]] element, or the root */
	TAB_DOTTED,   /* created by a dotted key */
	TAB_INLINE,   /* inline table: closed */
};

/* Array kinds. */
enum {
	ARR_STATIC, /* array value */
	ARR_TABLES, /* [[array of tables]] */
};

typedef struct {
	st_arena *a;
	const char *base, *end;
	size_t pos;
	st_toml_error *err;
	jmp_buf jb;
	st_toml_table *root;
	st_toml_table *cur; /* table receiving the current section's pairs */
	st_buf sbuf;        /* scratch for decoding strings */
} parser;

typedef struct {
	const char *p;
	size_t n;
	size_t off;
	st_toml_pos pos;
} keyseg;

typedef struct {
	keyseg *segs;
	size_t n, cap;
} keypath;

static void put_jstr(st_buf *b, const char *s, size_t n);

/* ---------- positions and errors ---------- */

static st_toml_pos pos_of(const parser *P, size_t off)
{
	st_toml_pos r = {1, 1};
	for (size_t i = 0; i < off && P->base + i < P->end; i++) {
		unsigned char c = (unsigned char)P->base[i];
		if (c == '\n') {
			r.line++;
			r.col = 1;
		} else if ((c & 0xC0) != 0x80) {
			r.col++;
		}
	}
	return r;
}

ST_PRINTF(3, 4) ST_NORETURN static void fail(parser *P, size_t off, const char *fmt, ...)
{
	st_toml_pos pos = pos_of(P, off);
	P->err->line = pos.line;
	P->err->col = pos.col;
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(P->err->msg, sizeof P->err->msg, fmt, ap);
	va_end(ap);
	longjmp(P->jb, 1);
}

static size_t utf8_len(const char *q, const char *end);

/* Names the input at off for "found X" messages (parse.go describe). */
static const char *describe(const parser *P, size_t off, char *buf, size_t bufsz)
{
	if (P->base + off >= P->end)
		return "end of file";
	const char *q = P->base + off;
	switch (*q) {
	case '\n':
	case '\r': return "newline";
	case '\t': return "tab";
	case ' ': return "space";
	}
	size_t n = utf8_len(q, P->end);
	if (!n)
		n = 1;
	snprintf(buf, bufsz, "'%.*s'", (int)n, q);
	return buf;
}

/* A key segment for messages, escaped like a JSON string. */
static const char *quote(parser *P, const keyseg *k)
{
	st_buf b = {0};
	put_jstr(&b, k->p, k->n);
	const char *r = st_arena_strndup(P->a, b.p, b.n);
	st_buf_free(&b);
	return r;
}

/* ---------- UTF-8 ---------- */

/* Length of the valid UTF-8 sequence at q, or 0 if invalid. */
static size_t utf8_len(const char *q, const char *end)
{
	const unsigned char *s = (const unsigned char *)q;
	size_t avail = (size_t)(end - q);
	unsigned c = s[0];
	if (c < 0x80)
		return 1;
	if (c < 0xC2 || c > 0xF4)
		return 0;
	size_t n = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
	if (avail < n)
		return 0;
	for (size_t i = 1; i < n; i++)
		if ((s[i] & 0xC0) != 0x80)
			return 0;
	if (c == 0xE0 && s[1] < 0xA0)
		return 0;
	if (c == 0xED && s[1] >= 0xA0)
		return 0;
	if (c == 0xF0 && s[1] < 0x90)
		return 0;
	if (c == 0xF4 && s[1] >= 0x90)
		return 0;
	return n;
}

static void put_utf8(st_buf *b, uint32_t cp)
{
	char t[4];
	size_t n;
	if (cp < 0x80) {
		t[0] = (char)cp;
		n = 1;
	} else if (cp < 0x800) {
		t[0] = (char)(0xC0 | (cp >> 6));
		t[1] = (char)(0x80 | (cp & 0x3F));
		n = 2;
	} else if (cp < 0x10000) {
		t[0] = (char)(0xE0 | (cp >> 12));
		t[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
		t[2] = (char)(0x80 | (cp & 0x3F));
		n = 3;
	} else {
		t[0] = (char)(0xF0 | (cp >> 18));
		t[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
		t[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
		t[3] = (char)(0x80 | (cp & 0x3F));
		n = 4;
	}
	st_buf_put(b, t, n);
}

/* Rejects invalid UTF-8, a BOM, bare CR and control characters anywhere in
 * the input; none of them can occur in a valid document. */
static void check_bytes(parser *P)
{
	size_t n = (size_t)(P->end - P->base);
	for (size_t i = 0; i < n;) {
		unsigned char c = (unsigned char)P->base[i];
		if (c < 0x80) {
			if (c == '\r') {
				if (i + 1 >= n || P->base[i + 1] != '\n')
					fail(P, i, "carriage return not followed by line feed");
				i += 2;
				continue;
			}
			if ((c < 0x20 && c != '\t' && c != '\n') || c == 0x7f)
				fail(P, i, "control character U+%04X is not allowed", c);
			i++;
			continue;
		}
		size_t len = utf8_len(P->base + i, P->end);
		if (!len)
			fail(P, i, "invalid UTF-8");
		if (len == 3 && memcmp(P->base + i, "\xEF\xBB\xBF", 3) == 0)
			fail(P, i, "byte order mark is only allowed at the start of the document");
		i += len;
	}
}

/* ---------- document model helpers ---------- */

static st_toml_table *new_table(parser *P, int kind)
{
	st_toml_table *t = st_arena_alloc(P->a, sizeof *t);
	t->kind = kind;
	return t;
}

static st_toml_array *new_array(parser *P, int kind)
{
	st_toml_array *r = st_arena_alloc(P->a, sizeof *r);
	r->kind = kind;
	return r;
}

static st_toml_kv *table_find(const st_toml_table *t, const char *k, size_t n)
{
	for (size_t i = 0; i < t->n; i++)
		if (t->items[i].key_len == n && memcmp(t->items[i].key, k, n) == 0)
			return &t->items[i];
	return NULL;
}

const st_toml_kv *st_toml_get(const st_toml_table *t, const char *key, size_t key_len)
{
	return t ? table_find(t, key, key_len) : NULL;
}

static st_toml_kv *table_add(parser *P, st_toml_table *t, const keyseg *k)
{
	if (t->n == t->cap) {
		size_t cap = t->cap ? t->cap * 2 : 4;
		st_toml_kv *items = st_arena_alloc(P->a, cap * sizeof *items);
		if (t->n)
			memcpy(items, t->items, t->n * sizeof *items);
		t->items = items;
		t->cap = cap;
	}
	st_toml_kv *kv = &t->items[t->n++];
	memset(kv, 0, sizeof *kv);
	kv->key = k->p;
	kv->key_len = k->n;
	kv->key_pos = k->pos;
	return kv;
}

/* Adds key k to t holding a new table of the given state. */
static st_toml_table *add_table(parser *P, st_toml_table *t, const keyseg *k, int kind)
{
	st_toml_kv *kv = table_add(P, t, k);
	kv->value.type = ST_TOML_TABLE;
	kv->value.pos = k->pos;
	kv->value.u.tab = new_table(P, kind);
	return kv->value.u.tab;
}

static st_toml_value *array_add(parser *P, st_toml_array *r)
{
	if (r->n == r->cap) {
		size_t cap = r->cap ? r->cap * 2 : 4;
		st_toml_value *items = st_arena_alloc(P->a, cap * sizeof *items);
		if (r->n)
			memcpy(items, r->items, r->n * sizeof *items);
		r->items = items;
		r->cap = cap;
	}
	st_toml_value *v = &r->items[r->n++];
	memset(v, 0, sizeof *v);
	return v;
}

/* ---------- lexical helpers ---------- */

static bool at_eof(const parser *P)
{
	return P->base + P->pos >= P->end;
}

/* Byte at pos+off, or 0 past the end (parse.go peek). */
static unsigned char peek_at(const parser *P, size_t off)
{
	return P->base + P->pos + off < P->end ? (unsigned char)P->base[P->pos + off] : 0;
}

static unsigned char peek(const parser *P)
{
	return peek_at(P, 0);
}

static bool has_prefix(const parser *P, const char *s)
{
	size_t n = strlen(s);
	return (size_t)(P->end - P->base) - P->pos >= n && memcmp(P->base + P->pos, s, n) == 0;
}

static void skip_ws(parser *P)
{
	while (!at_eof(P) && (peek(P) == ' ' || peek(P) == '\t'))
		P->pos++;
}

static void skip_comment(parser *P)
{
	while (!at_eof(P) && peek(P) != '\n' && peek(P) != '\r')
		P->pos++;
}

/* Consumes LF or CRLF (CR is always followed by LF after check_bytes). */
static bool skip_newline(parser *P)
{
	switch (peek(P)) {
	case '\n':
		if (at_eof(P))
			return false;
		P->pos++;
		return true;
	case '\r':
		P->pos += 2;
		return true;
	}
	return false;
}

static void skip_wcn(parser *P)
{
	for (;;) {
		skip_ws(P);
		if (peek(P) == '#')
			skip_comment(P);
		if (!skip_newline(P))
			return;
	}
}

static bool is_bare(unsigned char c)
{
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

static bool is_digit(unsigned char c)
{
	return c >= '0' && c <= '9';
}

static bool is_hex(unsigned char c)
{
	return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static bool is_oct(unsigned char c)
{
	return c >= '0' && c <= '7';
}

static bool is_bin(unsigned char c)
{
	return c == '0' || c == '1';
}

static unsigned hexval(unsigned char c)
{
	return is_digit(c) ? (unsigned)(c - '0') : (unsigned)((c | 0x20) - 'a' + 10);
}

/* ---------- strings ---------- */

static unsigned char simple_escape(unsigned char c)
{
	switch (c) {
	case 'b': return '\b';
	case 't': return '\t';
	case 'n': return '\n';
	case 'f': return '\f';
	case 'r': return '\r';
	case 'e': return 0x1b;
	case '"':
	case '\\': return c;
	}
	return 0;
}

/* Decodes the escape sequence at the backslash at pos into sbuf. */
static void escape(parser *P)
{
	size_t start = P->pos;
	size_t len = (size_t)(P->end - P->base);
	if (start + 1 >= len)
		fail(P, start, "invalid escape sequence: backslash followed by end of file");
	unsigned char c = (unsigned char)P->base[start + 1];
	unsigned char r = simple_escape(c);
	if (r) {
		st_buf_putc(&P->sbuf, (char)r);
		P->pos += 2;
		return;
	}
	size_t n;
	const char *form;
	switch (c) {
	case 'x': n = 2, form = "\\xHH"; break;
	case 'u': n = 4, form = "\\uHHHH"; break;
	case 'U': n = 8, form = "\\UHHHHHHHH"; break;
	default:
		if (c > ' ') {
			size_t rl = utf8_len(P->base + start + 1, P->end);
			fail(P, start, "invalid escape sequence \\%.*s", (int)(rl ? rl : 1), P->base + start + 1);
		} else {
			char d[16];
			fail(P, start, "invalid escape sequence: backslash followed by %s", describe(P, start + 1, d, sizeof d));
		}
	}
	uint32_t u = 0;
	for (size_t i = 0; i < n; i++) {
		size_t j = start + 2 + i;
		if (j >= len || !is_hex((unsigned char)P->base[j]))
			fail(P, start, "%s escape needs %zu hex digits", form, n);
		u = u << 4 | hexval((unsigned char)P->base[j]);
	}
	if (u > 0x10FFFF || (u >= 0xD800 && u <= 0xDFFF))
		fail(P, start, "%.*s is not a Unicode scalar value", (int)(2 + n), P->base + start);
	put_utf8(&P->sbuf, u);
	P->pos = start + 2 + n;
}

/* A backslash, optional spaces or tabs, a newline, and all whitespace and
 * newlines after it; consumed when present. */
static bool line_ending_backslash(parser *P)
{
	size_t len = (size_t)(P->end - P->base);
	size_t i = P->pos + 1;
	while (i < len && (P->base[i] == ' ' || P->base[i] == '\t'))
		i++;
	if (i >= len || (P->base[i] != '\n' && P->base[i] != '\r'))
		return false;
	P->pos = i;
	while (!at_eof(P)) {
		unsigned char c = peek(P);
		if (c != ' ' && c != '\t' && c != '\n' && c != '\r')
			break;
		P->pos++;
	}
	return true;
}

/* Multi-line string delimited by three q; CRLF in the body becomes LF. */
static void multiline(parser *P, char q)
{
	P->pos += 3;
	skip_newline(P);
	for (;;) {
		if (at_eof(P))
			fail(P, P->pos, "unterminated multi-line string");
		char c = (char)peek(P);
		if (c == q) {
			size_t n = 0;
			while (peek_at(P, n) == (unsigned char)q && P->base + P->pos + n < P->end)
				n++;
			if (n < 3) {
				st_buf_put(&P->sbuf, q == '"' ? "\"\"" : "''", n);
				P->pos += n;
				continue;
			}
			if (n > 5)
				fail(P, P->pos, "too many quotes at end of multi-line string");
			st_buf_put(&P->sbuf, q == '"' ? "\"\"" : "''", n - 3);
			P->pos += n;
			return;
		}
		if (c == '\r') {
			st_buf_putc(&P->sbuf, '\n');
			P->pos += 2;
		} else if (c == '\\' && q == '"') {
			if (!line_ending_backslash(P))
				escape(P);
		} else {
			st_buf_putc(&P->sbuf, c);
			P->pos++;
		}
	}
}

/* Basic or literal string, single or multi-line, at its opening quote;
 * the decoded bytes are left in sbuf. */
static void string(parser *P)
{
	char q = (char)peek(P);
	st_buf_reset(&P->sbuf);
	st_buf_put(&P->sbuf, "", 0);
	if (has_prefix(P, q == '"' ? "\"\"\"" : "'''")) {
		multiline(P, q);
		return;
	}
	P->pos++;
	for (;;) {
		if (at_eof(P))
			fail(P, P->pos, "unterminated string");
		char c = (char)peek(P);
		if (c == q) {
			P->pos++;
			return;
		}
		if (c == '\n' || c == '\r')
			fail(P, P->pos, "unterminated string");
		if (c == '\\' && q == '"') {
			escape(P);
			continue;
		}
		st_buf_putc(&P->sbuf, c);
		P->pos++;
	}
}

/* ---------- keys ---------- */

/* A possibly dotted key and the whitespace after it. */
static void key(parser *P, keypath *kp)
{
	kp->n = 0;
	for (;;) {
		size_t start = P->pos;
		const char *name = NULL;
		size_t n = 0;
		unsigned char c = peek(P);
		if (at_eof(P)) {
			fail(P, P->pos, "expected key, found end of file");
		} else if (is_bare(c)) {
			while (!at_eof(P) && is_bare(peek(P)))
				P->pos++;
			name = P->base + start;
			n = P->pos - start;
		} else if (has_prefix(P, "\"\"\"") || has_prefix(P, "'''")) {
			fail(P, P->pos, "multi-line strings cannot be keys");
		} else if (c == '"' || c == '\'') {
			string(P);
			name = st_arena_strndup(P->a, P->sbuf.p, P->sbuf.n);
			n = P->sbuf.n;
		} else {
			char d[16];
			fail(P, P->pos, "expected key, found %s", describe(P, P->pos, d, sizeof d));
		}
		if (kp->n == kp->cap) {
			size_t cap = kp->cap ? kp->cap * 2 : 8;
			keyseg *segs = st_arena_alloc(P->a, cap * sizeof *segs);
			if (kp->n)
				memcpy(segs, kp->segs, kp->n * sizeof *segs);
			kp->segs = segs;
			kp->cap = cap;
		}
		keyseg *s = &kp->segs[kp->n++];
		s->p = name;
		s->n = n;
		s->off = start;
		s->pos = pos_of(P, start);
		skip_ws(P);
		if (peek(P) != '.' || at_eof(P))
			return;
		P->pos++;
		skip_ws(P);
	}
}

/* ---------- headers ---------- */

ST_NORETURN static void header_close(parser *P, bool aot)
{
	char d[16];
	if (aot)
		fail(P, P->pos, "expected ']]' at end of array of tables header, found %s", describe(P, P->pos, d, sizeof d));
	fail(P, P->pos, "expected ']' at end of table header, found %s", describe(P, P->pos, d, sizeof d));
}

static void header(parser *P)
{
	P->pos++; /* [ */
	bool aot = peek(P) == '[' && !at_eof(P);
	if (aot)
		P->pos++;
	skip_ws(P);
	keypath kp = {0};
	key(P, &kp);
	if (peek(P) != ']' || at_eof(P))
		header_close(P, aot);
	P->pos++;
	if (aot) {
		if (peek(P) != ']' || at_eof(P))
			header_close(P, aot);
		P->pos++;
	}

	st_toml_table *t = P->root;
	for (size_t i = 0; i + 1 < kp.n; i++) {
		const keyseg *k = &kp.segs[i];
		st_toml_kv *kv = table_find(t, k->p, k->n);
		if (!kv) {
			t = add_table(P, t, k, TAB_IMPLICIT);
			continue;
		}
		st_toml_value *v = &kv->value;
		if (v->type == ST_TOML_TABLE && v->u.tab->kind == TAB_INLINE)
			fail(P, k->off, "cannot extend inline table %s", quote(P, k));
		else if (v->type == ST_TOML_TABLE)
			t = v->u.tab;
		else if (v->type == ST_TOML_ARRAY && v->u.arr->kind == ARR_TABLES)
			t = v->u.arr->items[v->u.arr->n - 1].u.tab;
		else
			fail(P, k->off, "key %s is not a table", quote(P, k));
	}
	const keyseg *k = &kp.segs[kp.n - 1];
	st_toml_kv *kv = table_find(t, k->p, k->n);
	if (!aot) {
		if (!kv)
			P->cur = add_table(P, t, k, TAB_EXPLICIT);
		else if (kv->value.type == ST_TOML_TABLE && kv->value.u.tab->kind == TAB_IMPLICIT)
			P->cur = kv->value.u.tab, P->cur->kind = TAB_EXPLICIT;
		else if (kv->value.type == ST_TOML_TABLE)
			fail(P, k->off, "table %s is already defined", quote(P, k));
		else if (kv->value.type == ST_TOML_ARRAY && kv->value.u.arr->kind == ARR_TABLES)
			fail(P, k->off, "table %s is already defined as an array of tables", quote(P, k));
		else
			fail(P, k->off, "key %s is already defined", quote(P, k));
		return;
	}
	if (!kv) {
		kv = table_add(P, t, k);
		kv->value.type = ST_TOML_ARRAY;
		kv->value.pos = k->pos;
		kv->value.u.arr = new_array(P, ARR_TABLES);
	} else if (kv->value.type == ST_TOML_ARRAY && kv->value.u.arr->kind == ARR_TABLES) {
		/* append below */
	} else if (kv->value.type == ST_TOML_ARRAY) {
		fail(P, k->off, "cannot append to static array %s", quote(P, k));
	} else if (kv->value.type == ST_TOML_TABLE) {
		fail(P, k->off, "key %s is already defined as a table", quote(P, k));
	} else {
		fail(P, k->off, "key %s is already defined", quote(P, k));
	}
	st_toml_value *e = array_add(P, kv->value.u.arr);
	e->type = ST_TOML_TABLE;
	e->pos = k->pos;
	e->u.tab = new_table(P, TAB_EXPLICIT);
	P->cur = e->u.tab;
}

/* ---------- numbers and datetimes ---------- */

static bool is_token_char(unsigned char c)
{
	return is_bare(c) || c == '+' || c == '.' || c == ':';
}

static bool all_digits(const char *s, size_t n)
{
	for (size_t i = 0; i < n; i++)
		if (!is_digit((unsigned char)s[i]))
			return false;
	return true;
}

static bool is_date_shape(const char *s, size_t n)
{
	return n == 10 && all_digits(s, 4) && s[4] == '-' && all_digits(s + 5, 2) && s[7] == '-' && all_digits(s + 8, 2);
}

/* One or more digits with single underscores only between digits. */
static bool underscored(const char *s, size_t n, bool (*digit)(unsigned char))
{
	if (!n || !digit((unsigned char)s[0]) || !digit((unsigned char)s[n - 1]))
		return false;
	for (size_t i = 0; i < n; i++) {
		if (s[i] == '_') {
			if (!digit((unsigned char)s[i + 1]) || !digit((unsigned char)s[i - 1]))
				return false;
			continue;
		}
		if (!digit((unsigned char)s[i]))
			return false;
	}
	return true;
}

/* Unsigned decimal integer without leading zeros. */
static bool valid_decimal(const char *s, size_t n)
{
	if (n == 1 && s[0] == '0')
		return true;
	return n && s[0] != '0' && underscored(s, n, is_digit);
}

/* Unsigned float with a fraction and/or exponent. */
static bool valid_float(const char *s, size_t n)
{
	size_t mn = n;
	const char *e = NULL;
	for (size_t i = 0; i < n; i++)
		if (s[i] == 'e' || s[i] == 'E') {
			e = s + i;
			mn = i;
			break;
		}
	if (e) {
		const char *x = e + 1;
		size_t xn = n - mn - 1;
		if (xn && (x[0] == '+' || x[0] == '-'))
			x++, xn--;
		if (!underscored(x, xn, is_digit))
			return false;
	}
	const char *dot = memchr(s, '.', mn);
	size_t in = dot ? (size_t)(dot - s) : mn;
	if (!valid_decimal(s, in))
		return false;
	if (dot && !underscored(dot + 1, mn - in - 1, is_digit))
		return false;
	return dot || e;
}

static int num2(const char *s, size_t n, size_t i, bool *ok)
{
	if (i + 2 > n || !is_digit((unsigned char)s[i]) || !is_digit((unsigned char)s[i + 1])) {
		*ok = false;
		return 0;
	}
	*ok = true;
	return (s[i] - '0') * 10 + (s[i + 1] - '0');
}

static int days_in(int year, int month)
{
	switch (month) {
	case 2: return (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0)) ? 29 : 28;
	case 4:
	case 6:
	case 9:
	case 11: return 30;
	}
	return 31;
}

/* The four date/time forms; false on any syntax or range error. */
static bool parse_datetime(const char *s, size_t n, st_toml_value *v)
{
	st_toml_datetime *d = &v->u.dt;
	memset(d, 0, sizeof *d);
	size_t i = 0;
	bool ok;
	bool has_date = n >= 5 && s[4] == '-';
	if (has_date) {
		if (n < 10 || !is_date_shape(s, 10))
			return false;
		d->year = (s[0] - '0') * 1000 + (s[1] - '0') * 100 + (s[2] - '0') * 10 + (s[3] - '0');
		d->month = num2(s, n, 5, &ok);
		d->day = num2(s, n, 8, &ok);
		if (d->month < 1 || d->month > 12 || d->day < 1 || d->day > days_in(d->year, d->month))
			return false;
		if (n == 10) {
			v->type = ST_TOML_DATE_LOCAL;
			return true;
		}
		if (s[10] != 'T' && s[10] != 't' && s[10] != ' ')
			return false;
		i = 11;
	}
	d->hour = num2(s, n, i, &ok);
	if (!ok || i + 2 >= n || s[i + 2] != ':')
		return false;
	d->minute = num2(s, n, i + 3, &ok);
	if (!ok || d->hour > 23 || d->minute > 59)
		return false;
	i += 5;
	if (i < n && s[i] == ':') {
		d->second = num2(s, n, i + 1, &ok);
		if (!ok || d->second > 60)
			return false;
		i += 3;
		if (i < n && s[i] == '.') {
			size_t j = i + 1;
			while (j < n && is_digit((unsigned char)s[j]))
				j++;
			if (j == i + 1)
				return false;
			size_t fl = j - i - 1 > 9 ? 9 : j - i - 1;
			memcpy(d->frac, s + i + 1, fl);
			d->frac_len = (int)fl;
			i = j;
		}
	}
	if (!has_date) {
		v->type = ST_TOML_TIME_LOCAL;
		return i == n;
	}
	if (i == n) {
		v->type = ST_TOML_DATETIME_LOCAL;
		return true;
	}
	v->type = ST_TOML_DATETIME;
	switch (s[i]) {
	case 'Z':
	case 'z':
		d->zone = 'Z';
		return i + 1 == n;
	case '+':
	case '-': {
		d->zone = s[i];
		bool ok1, ok2;
		int h = num2(s, n, i + 1, &ok1), m = num2(s, n, i + 4, &ok2);
		if (!ok1 || !ok2 || s[i + 3] != ':' || i + 6 != n || h > 23 || m > 59)
			return false;
		d->offset_min = h * 60 + m;
		return true;
	}
	}
	return false;
}

static locale_t c_locale(void)
{
	static locale_t loc;
	if (!loc)
		loc = newlocale(LC_ALL_MASK, "C", (locale_t)0);
	return loc;
}

/* tok without underscores, NUL-terminated, in a malloc'd buffer. */
static char *strip_underscores(const char *s, size_t n)
{
	char *b = st_xmalloc(n + 1);
	size_t k = 0;
	for (size_t i = 0; i < n; i++)
		if (s[i] != '_')
			b[k++] = s[i];
	b[k] = 0;
	return b;
}

/* Digits (no prefix, no underscores validated) in base into an int64 with
 * sign; false on overflow. */
static bool to_int64(const char *s, size_t n, unsigned base, bool neg, int64_t *out)
{
	uint64_t limit = neg ? (uint64_t)INT64_MAX + 1 : (uint64_t)INT64_MAX;
	uint64_t acc = 0;
	for (size_t i = 0; i < n; i++) {
		if (s[i] == '_')
			continue;
		uint64_t h = hexval((unsigned char)s[i]);
		if (acc > (limit - h) / base)
			return false;
		acc = acc * base + h;
	}
	*out = neg ? (int64_t)(0 - acc) : (int64_t)acc;
	return true;
}

/* Boolean, number or date/time at pos. */
static void scalar(parser *P, st_toml_value *v)
{
	size_t start = P->pos;
	while (!at_eof(P) && is_token_char(peek(P)))
		P->pos++;
	if (P->pos == start) {
		char d[16];
		fail(P, start, "expected value, found %s", describe(P, start, d, sizeof d));
	}
	const char *tok = P->base + start;
	size_t n = P->pos - start;
	size_t len = (size_t)(P->end - P->base);
	size_t i = P->pos;
	const char *D = P->base;
	if (is_date_shape(tok, n) && i + 3 < len && D[i] == ' ' && is_digit((unsigned char)D[i + 1]) &&
	    is_digit((unsigned char)D[i + 2]) && D[i + 3] == ':') {
		P->pos++;
		while (!at_eof(P) && is_token_char(peek(P)))
			P->pos++;
		n = P->pos - start;
	}
	int tn = n > 100000 ? 100000 : (int)n;
#define IS(lit) (n == sizeof lit - 1 && memcmp(tok, lit, n) == 0)
	if (IS("true") || IS("false")) {
		v->type = ST_TOML_BOOL;
		v->u.b = IS("true");
		return;
	}
	if (IS("inf") || IS("+inf") || IS("-inf")) {
		v->type = ST_TOML_FLOAT;
		v->u.f = tok[0] == '-' ? -INFINITY : INFINITY;
		return;
	}
	if (IS("nan") || IS("+nan") || IS("-nan")) {
		v->type = ST_TOML_FLOAT;
		v->u.f = NAN;
		return;
	}
#undef IS
	if ((n >= 5 && all_digits(tok, 4) && tok[4] == '-') || (n >= 3 && all_digits(tok, 2) && tok[2] == ':')) {
		if (!parse_datetime(tok, n, v))
			fail(P, start, "invalid date-time \"%.*s\"", tn, tok);
		return;
	}
	size_t signs = 0;
	while (signs < n && (tok[signs] == '+' || tok[signs] == '-'))
		signs++;
	const char *body = tok + signs;
	size_t bn = n - signs;
	if (signs > 1 || bn == 0 || !is_digit((unsigned char)body[0]))
		fail(P, start, "invalid value \"%.*s\"", tn, tok);
	if (bn >= 2 && body[0] == '0' && (body[1] == 'x' || body[1] == 'o' || body[1] == 'b')) {
		unsigned base = body[1] == 'x' ? 16 : body[1] == 'o' ? 8 : 2;
		bool (*digit)(unsigned char) = base == 16 ? is_hex : base == 8 ? is_oct : is_bin;
		if (signs || !underscored(body + 2, bn - 2, digit))
			fail(P, start, "invalid integer \"%.*s\"", tn, tok);
		v->type = ST_TOML_INTEGER;
		if (!to_int64(body + 2, bn - 2, base, false, &v->u.i))
			fail(P, start, "integer \"%.*s\" out of range", tn, tok);
		return;
	}
	if (memchr(body, '.', bn) || memchr(body, 'e', bn) || memchr(body, 'E', bn)) {
		if (!valid_float(body, bn))
			fail(P, start, "invalid float \"%.*s\"", tn, tok);
		char *b = strip_underscores(tok, n);
		double f = strtod_l(b, NULL, c_locale());
		free(b);
		if (isinf(f))
			fail(P, start, "float \"%.*s\" out of range", tn, tok);
		v->type = ST_TOML_FLOAT;
		v->u.f = f;
		return;
	}
	if (!valid_decimal(body, bn))
		fail(P, start, "invalid integer \"%.*s\"", tn, tok);
	v->type = ST_TOML_INTEGER;
	if (!to_int64(body, bn, 10, signs && tok[0] == '-', &v->u.i))
		fail(P, start, "integer \"%.*s\" out of range", tn, tok);
}

/* ---------- values ---------- */

static void keyval(parser *P, st_toml_table *t, int depth);

/* A value; depth is the nesting depth of its container. */
static void value(parser *P, st_toml_value *v, int depth)
{
	size_t start = P->pos;
	memset(v, 0, sizeof *v);
	v->pos = pos_of(P, start);
	unsigned char c = at_eof(P) ? 0 : peek(P);
	if (c == '"' || c == '\'') {
		string(P);
		v->type = ST_TOML_STRING;
		v->u.str.p = st_arena_strndup(P->a, P->sbuf.p, P->sbuf.n);
		v->u.str.n = P->sbuf.n;
		return;
	}
	if (c == '[' || c == '{') {
		if (depth + 1 > MAX_DEPTH)
			fail(P, start, "maximum nesting depth of %d exceeded", MAX_DEPTH);
		depth++;
		P->pos++;
		if (c == '[') {
			v->type = ST_TOML_ARRAY;
			v->u.arr = new_array(P, ARR_STATIC);
		} else {
			v->type = ST_TOML_TABLE;
			v->u.tab = new_table(P, TAB_INLINE);
		}
		char close = c == '[' ? ']' : '}';
		for (;;) {
			skip_wcn(P);
			if (peek(P) == (unsigned char)close && !at_eof(P)) {
				P->pos++;
				return;
			}
			if (c == '[')
				value(P, array_add(P, v->u.arr), depth);
			else
				keyval(P, v->u.tab, depth);
			skip_wcn(P);
			if (peek(P) == ',' && !at_eof(P)) {
				P->pos++;
			} else if (peek(P) == (unsigned char)close && !at_eof(P)) {
				P->pos++;
				return;
			} else {
				char d[16];
				fail(P, P->pos, "expected ',' or '%c' in %s, found %s", close, c == '[' ? "array" : "inline table",
				     describe(P, P->pos, d, sizeof d));
			}
		}
	}
	scalar(P, v);
}

/* key = value into t; depth is the nesting depth of t's enclosing inline
 * table (0 outside inline tables). */
static void keyval(parser *P, st_toml_table *t, int depth)
{
	keypath kp = {0};
	key(P, &kp);
	if (peek(P) != '=' || at_eof(P)) {
		char d[16];
		fail(P, P->pos, "expected '=' after key, found %s", describe(P, P->pos, d, sizeof d));
	}
	P->pos++;
	skip_ws(P);
	st_toml_value v;
	value(P, &v, depth);
	for (size_t i = 0; i + 1 < kp.n; i++) {
		const keyseg *k = &kp.segs[i];
		st_toml_kv *kv = table_find(t, k->p, k->n);
		if (!kv) {
			t = add_table(P, t, k, TAB_DOTTED);
			continue;
		}
		if (kv->value.type != ST_TOML_TABLE)
			fail(P, k->off, "key %s is not a table", quote(P, k));
		if (kv->value.u.tab->kind == TAB_INLINE)
			fail(P, k->off, "cannot extend inline table %s", quote(P, k));
		if (kv->value.u.tab->kind != TAB_DOTTED)
			fail(P, k->off, "cannot extend table %s with dotted keys", quote(P, k));
		t = kv->value.u.tab;
	}
	const keyseg *k = &kp.segs[kp.n - 1];
	if (table_find(t, k->p, k->n))
		fail(P, k->off, "duplicate key %s", quote(P, k));
	table_add(P, t, k)->value = v;
}

/* ---------- document ---------- */

static void document(parser *P)
{
	for (;;) {
		skip_ws(P);
		if (at_eof(P))
			return;
		if (skip_newline(P))
			continue;
		switch (peek(P)) {
		case '#': skip_comment(P); break;
		case '[': header(P); break;
		default: keyval(P, P->cur, 0); break;
		}
		skip_ws(P);
		if (peek(P) == '#' && !at_eof(P))
			skip_comment(P);
		if (at_eof(P))
			return;
		if (!skip_newline(P)) {
			char d[16];
			fail(P, P->pos, "expected newline or end of file, found %s", describe(P, P->pos, d, sizeof d));
		}
	}
}

int st_toml_parse(st_arena *a, const char *text, size_t n, st_toml_table **out, st_toml_error *err)
{
	parser P;
	memset(&P, 0, sizeof P);
	if (n >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0) {
		text += 3;
		n -= 3;
	}
	P.a = a;
	P.base = text;
	P.end = text + n;
	P.err = err;
	memset(err, 0, sizeof *err);
	if (setjmp(P.jb)) {
		st_buf_free(&P.sbuf);
		*out = NULL;
		return -1;
	}
	check_bytes(&P);
	P.root = P.cur = new_table(&P, TAB_EXPLICIT);
	document(&P);
	st_buf_free(&P.sbuf);
	*out = P.root;
	return 0;
}

/* ---------- float formatting (Go 'g', -1) ---------- */

/* Shortest decimal digits d (no dot) and exponent dp such that
 * 0.d * 10^dp round-trips to v (v finite, > 0). */
static void shortest(double v, char *digs, int *nd, int *dp)
{
	locale_t old = uselocale(c_locale());
	char buf[40];
	for (int prec = 0; prec < 17; prec++) {
		snprintf(buf, sizeof buf, "%.*e", prec, v);
		if (strtod(buf, NULL) == v)
			break;
		/* the correctly rounded candidate failed; at a power of two the
		 * neighbour one unit above may still be inside the interval */
		char alt[40];
		memcpy(alt, buf, sizeof buf);
		char *e = strchr(alt, 'e');
		char *q = e - 1;
		while (q >= alt) {
			if (*q == '.') {
				q--;
				continue;
			}
			if (*q == '9') {
				*q = '0';
				q--;
				continue;
			}
			(*q)++;
			break;
		}
		if (q >= alt && strtod(alt, NULL) == v) {
			memcpy(buf, alt, sizeof buf);
			break;
		}
	}
	uselocale(old);
	/* buf: d[.ddd]e±XX */
	int n = 0;
	char *q = buf;
	for (; *q != 'e'; q++)
		if (*q != '.')
			digs[n++] = *q;
	int ex = atoi(q + 1);
	while (n > 1 && digs[n - 1] == '0')
		n--;
	digs[n] = 0;
	*nd = n;
	*dp = ex + 1;
}

void st_toml_format_float(double v, st_buf *b)
{
	if (isnan(v)) {
		st_buf_puts(b, "nan");
		return;
	}
	if (isinf(v)) {
		st_buf_puts(b, v < 0 ? "-inf" : "inf");
		return;
	}
	if (signbit(v))
		st_buf_putc(b, '-');
	v = fabs(v);
	if (v == 0) {
		st_buf_putc(b, '0');
		return;
	}
	char digs[32];
	int nd, dp;
	shortest(v, digs, &nd, &dp);
	int exp = dp - 1;
	if (exp < -4 || exp >= 6) { /* Go: shortest 'g' uses %e precision 6 */
		st_buf_putc(b, digs[0]);
		if (nd > 1) {
			st_buf_putc(b, '.');
			st_buf_put(b, digs + 1, (size_t)nd - 1);
		}
		st_buf_printf(b, "e%c%02d", exp < 0 ? '-' : '+', exp < 0 ? -exp : exp);
		return;
	}
	if (dp <= 0) {
		st_buf_puts(b, "0.");
		for (int i = 0; i < -dp; i++)
			st_buf_putc(b, '0');
		st_buf_put(b, digs, (size_t)nd);
	} else if (dp >= nd) {
		st_buf_put(b, digs, (size_t)nd);
		for (int i = nd; i < dp; i++)
			st_buf_putc(b, '0');
	} else {
		st_buf_put(b, digs, (size_t)dp);
		st_buf_putc(b, '.');
		st_buf_put(b, digs + dp, (size_t)(nd - dp));
	}
}

/* ---------- tagged JSON ---------- */

static void put_jstr(st_buf *b, const char *s, size_t n)
{
	st_buf_putc(b, '"');
	size_t run = 0;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)s[i];
		const char *esc = NULL;
		char u[8];
		switch (c) {
		case '"': esc = "\\\""; break;
		case '\\': esc = "\\\\"; break;
		case '\b': esc = "\\b"; break;
		case '\f': esc = "\\f"; break;
		case '\n': esc = "\\n"; break;
		case '\r': esc = "\\r"; break;
		case '\t': esc = "\\t"; break;
		default:
			if (c < 0x20 || c == 0x7f) {
				snprintf(u, sizeof u, "\\u%04x", c);
				esc = u;
			}
		}
		if (!esc)
			continue;
		st_buf_put(b, s + run, i - run);
		st_buf_puts(b, esc);
		run = i + 1;
	}
	st_buf_put(b, s + run, n - run);
	st_buf_putc(b, '"');
}

static void put_dt(st_buf *b, const st_toml_value *v)
{
	const st_toml_datetime *d = &v->u.dt;
	if (v->type != ST_TOML_TIME_LOCAL)
		st_buf_printf(b, "%04d-%02d-%02d", d->year, d->month, d->day);
	if (v->type == ST_TOML_DATE_LOCAL)
		return;
	if (v->type != ST_TOML_TIME_LOCAL)
		st_buf_putc(b, 'T');
	st_buf_printf(b, "%02d:%02d:%02d", d->hour, d->minute, d->second);
	if (d->frac_len) {
		st_buf_putc(b, '.');
		st_buf_put(b, d->frac, (size_t)d->frac_len);
	}
	if (d->zone == 'Z')
		st_buf_putc(b, 'Z');
	else if (d->zone)
		st_buf_printf(b, "%c%02d:%02d", d->zone, d->offset_min / 60, d->offset_min % 60);
}

static int kv_cmp(const void *x, const void *y)
{
	const st_toml_kv *a = *(const st_toml_kv *const *)x, *b = *(const st_toml_kv *const *)y;
	size_t n = a->key_len < b->key_len ? a->key_len : b->key_len;
	int c = memcmp(a->key, b->key, n);
	if (c)
		return c;
	return a->key_len < b->key_len ? -1 : a->key_len > b->key_len;
}

static void put_value(st_buf *b, const st_toml_value *v);

static void put_table(st_buf *b, const st_toml_table *t)
{
	st_buf_putc(b, '{');
	if (t->n) {
		const st_toml_kv **idx = st_xmalloc(t->n * sizeof *idx);
		for (size_t i = 0; i < t->n; i++)
			idx[i] = &t->items[i];
		qsort(idx, t->n, sizeof *idx, kv_cmp);
		for (size_t i = 0; i < t->n; i++) {
			if (i)
				st_buf_putc(b, ',');
			put_jstr(b, idx[i]->key, idx[i]->key_len);
			st_buf_putc(b, ':');
			put_value(b, &idx[i]->value);
		}
		free(idx);
	}
	st_buf_putc(b, '}');
}

static void put_value(st_buf *b, const st_toml_value *v)
{
	static const char *names[] = {"string", "integer", "float", "bool", "datetime", "datetime-local", "date-local", "time-local"};
	if (v->type == ST_TOML_TABLE) {
		put_table(b, v->u.tab);
		return;
	}
	if (v->type == ST_TOML_ARRAY) {
		st_buf_putc(b, '[');
		for (size_t i = 0; i < v->u.arr->n; i++) {
			if (i)
				st_buf_putc(b, ',');
			put_value(b, &v->u.arr->items[i]);
		}
		st_buf_putc(b, ']');
		return;
	}
	st_buf_printf(b, "{\"type\":\"%s\",\"value\":", names[v->type]);
	switch (v->type) {
	case ST_TOML_STRING: put_jstr(b, v->u.str.p, v->u.str.n); break;
	case ST_TOML_INTEGER: st_buf_printf(b, "\"%lld\"", (long long)v->u.i); break;
	case ST_TOML_FLOAT:
		st_buf_putc(b, '"');
		st_toml_format_float(v->u.f, b);
		st_buf_putc(b, '"');
		break;
	case ST_TOML_BOOL: st_buf_puts(b, v->u.b ? "\"true\"" : "\"false\""); break;
	default:
		st_buf_putc(b, '"');
		put_dt(b, v);
		st_buf_putc(b, '"');
		break;
	}
	st_buf_putc(b, '}');
}

void st_toml_tagged_json(const st_toml_table *t, st_buf *b)
{
	put_table(b, t);
}

/* ---------- sting toml ---------- */

int cmd_toml(int argc, char **argv)
{
	if (argc > 1) {
		fputs("usage: sting toml < file.toml\n", stderr);
		return 1;
	}
	st_buf in = {0};
	char chunk[65536];
	size_t got;
	while ((got = fread(chunk, 1, sizeof chunk, stdin)) > 0)
		st_buf_put(&in, chunk, got);
	if (ferror(stdin)) {
		fputs("sting toml: cannot read stdin\n", stderr);
		st_buf_free(&in);
		return 1;
	}
	st_arena *a = st_arena_new(0);
	st_toml_table *doc;
	st_toml_error err;
	int rc = 0;
	if (st_toml_parse(a, in.p ? in.p : "", in.n, &doc, &err) < 0) {
		fprintf(stderr, "%d:%d: %s\n", err.line, err.col, err.msg);
		rc = 1;
	} else {
		st_buf out = {0};
		st_toml_tagged_json(doc, &out);
		st_buf_putc(&out, '\n');
		fwrite(out.p, 1, out.n, stdout);
		st_buf_free(&out);
		if (fflush(stdout) != 0)
			rc = 1;
	}
	st_arena_free(a);
	st_buf_free(&in);
	return rc;
}
