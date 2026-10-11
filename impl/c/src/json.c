/* json.c - strict RFC 8259 DOM parser and writer (include/sting/json.h). */
#include "sting/json.h"

#include <stdlib.h>
#include <string.h>

/* ---- UTF-8 ---- */

/* Decode one UTF-8 sequence at s[0..n). Returns its length (1-4) and sets
 * *cp, or 0 when the bytes are not valid UTF-8 (overlong forms, surrogates
 * and values above U+10FFFF are invalid; RFC 3629 section 3). */
static size_t utf8_decode(const unsigned char *s, size_t n, uint32_t *cp)
{
	unsigned char c = s[0];
	if (c < 0x80) {
		*cp = c;
		return 1;
	}
	size_t len;
	uint32_t v, min;
	if (c >= 0xc2 && c <= 0xdf) {
		len = 2, v = c & 0x1f, min = 0x80;
	} else if (c >= 0xe0 && c <= 0xef) {
		len = 3, v = c & 0x0f, min = 0x800;
	} else if (c >= 0xf0 && c <= 0xf4) {
		len = 4, v = c & 0x07, min = 0x10000;
	} else {
		return 0;
	}
	if (n < len)
		return 0;
	for (size_t i = 1; i < len; i++) {
		if ((s[i] & 0xc0) != 0x80)
			return 0;
		v = (v << 6) | (s[i] & 0x3f);
	}
	if (v < min || v > 0x10ffff || (v >= 0xd800 && v <= 0xdfff))
		return 0;
	*cp = v;
	return len;
}

static size_t utf8_encode(uint32_t cp, char *out)
{
	if (cp < 0x80) {
		out[0] = (char)cp;
		return 1;
	}
	if (cp < 0x800) {
		out[0] = (char)(0xc0 | (cp >> 6));
		out[1] = (char)(0x80 | (cp & 0x3f));
		return 2;
	}
	if (cp < 0x10000) {
		out[0] = (char)(0xe0 | (cp >> 12));
		out[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
		out[2] = (char)(0x80 | (cp & 0x3f));
		return 3;
	}
	out[0] = (char)(0xf0 | (cp >> 18));
	out[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
	out[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
	out[3] = (char)(0x80 | (cp & 0x3f));
	return 4;
}

/* ---- parser ---- */

typedef struct {
	st_arena *a;
	const char *s;
	size_t n, pos;
	int max_depth;
} parser;

static int fail(parser *p, const char *what)
{
	st_seterr("json: %s at offset %zu", what, p->pos);
	return -1;
}

static void skip_ws(parser *p)
{
	while (p->pos < p->n) {
		char c = p->s[p->pos];
		if (c != ' ' && c != '\t' && c != '\n' && c != '\r')
			return;
		p->pos++;
	}
}

static int hex4(parser *p, uint32_t *out)
{
	if (p->n - p->pos < 4)
		return fail(p, "truncated \\u escape");
	uint32_t v = 0;
	for (int i = 0; i < 4; i++) {
		char c = p->s[p->pos + i];
		v <<= 4;
		if (c >= '0' && c <= '9')
			v |= (uint32_t)(c - '0');
		else if (c >= 'a' && c <= 'f')
			v |= (uint32_t)(c - 'a' + 10);
		else if (c >= 'A' && c <= 'F')
			v |= (uint32_t)(c - 'A' + 10);
		else
			return fail(p, "bad \\u escape");
	}
	p->pos += 4;
	*out = v;
	return 0;
}

/* Parse a string starting at the opening quote; result in the arena. */
static int parse_string(parser *p, const char **out, size_t *out_n)
{
	p->pos++; /* opening quote */
	size_t start = p->pos;
	bool esc = false;
	/* Pass 1: validate and find the end. */
	for (;;) {
		if (p->pos >= p->n)
			return fail(p, "unterminated string");
		unsigned char c = (unsigned char)p->s[p->pos];
		if (c == '"')
			break;
		if (c < 0x20)
			return fail(p, "control character in string");
		if (c == '\\') {
			esc = true;
			p->pos++;
			if (p->pos >= p->n)
				return fail(p, "unterminated string");
			char e = p->s[p->pos];
			if (e == 'u') {
				p->pos++;
				uint32_t v;
				if (hex4(p, &v) < 0)
					return -1;
				continue;
			}
			if (!strchr("\"\\/bfnrt", e) || e == '\0')
				return fail(p, "bad escape");
			p->pos++;
			continue;
		}
		if (c < 0x80) {
			p->pos++;
			continue;
		}
		uint32_t cp;
		size_t l = utf8_decode((const unsigned char *)p->s + p->pos, p->n - p->pos, &cp);
		if (!l)
			return fail(p, "invalid UTF-8");
		p->pos += l;
	}
	size_t end = p->pos;
	p->pos++; /* closing quote */
	if (!esc) {
		*out = st_arena_strndup(p->a, p->s + start, end - start);
		*out_n = end - start;
		return 0;
	}
	/* Pass 2: unescape (output is never longer than the input). */
	char *d = st_arena_alloc(p->a, end - start + 1);
	size_t o = 0;
	for (size_t i = start; i < end;) {
		char c = p->s[i];
		if (c != '\\') {
			d[o++] = c;
			i++;
			continue;
		}
		char e = p->s[i + 1];
		i += 2;
		switch (e) {
		case 'b': d[o++] = '\b'; break;
		case 'f': d[o++] = '\f'; break;
		case 'n': d[o++] = '\n'; break;
		case 'r': d[o++] = '\r'; break;
		case 't': d[o++] = '\t'; break;
		case 'u': {
			parser q = *p;
			q.pos = i;
			uint32_t v, lo;
			hex4(&q, &v);
			i += 4;
			if (v >= 0xd800 && v <= 0xdbff && i + 6 <= end && p->s[i] == '\\' &&
			    p->s[i + 1] == 'u') {
				q.pos = i + 2;
				hex4(&q, &lo);
				if (lo >= 0xdc00 && lo <= 0xdfff) {
					v = 0x10000 + ((v - 0xd800) << 10) + (lo - 0xdc00);
					i += 6;
				}
			}
			if (v >= 0xd800 && v <= 0xdfff)
				v = 0xfffd; /* lone surrogate, as Go's decoder */
			o += utf8_encode(v, d + o);
			break;
		}
		default: d[o++] = e; break; /* " \ / */
		}
	}
	d[o] = '\0';
	*out = d;
	*out_n = o;
	return 0;
}

static int parse_number(parser *p, st_json *v)
{
	size_t start = p->pos;
	bool integral = true;
	if (p->s[p->pos] == '-')
		p->pos++;
	if (p->pos >= p->n)
		return fail(p, "bad number");
	if (p->s[p->pos] == '0') {
		p->pos++;
	} else if (p->s[p->pos] >= '1' && p->s[p->pos] <= '9') {
		while (p->pos < p->n && p->s[p->pos] >= '0' && p->s[p->pos] <= '9')
			p->pos++;
	} else {
		return fail(p, "bad number");
	}
	if (p->pos < p->n && p->s[p->pos] == '.') {
		integral = false;
		p->pos++;
		size_t d = p->pos;
		while (p->pos < p->n && p->s[p->pos] >= '0' && p->s[p->pos] <= '9')
			p->pos++;
		if (p->pos == d)
			return fail(p, "bad number fraction");
	}
	if (p->pos < p->n && (p->s[p->pos] == 'e' || p->s[p->pos] == 'E')) {
		integral = false;
		p->pos++;
		if (p->pos < p->n && (p->s[p->pos] == '+' || p->s[p->pos] == '-'))
			p->pos++;
		size_t d = p->pos;
		while (p->pos < p->n && p->s[p->pos] >= '0' && p->s[p->pos] <= '9')
			p->pos++;
		if (p->pos == d)
			return fail(p, "bad number exponent");
	}
	v->type = ST_JSON_NUMBER;
	v->s = st_arena_strndup(p->a, p->s + start, p->pos - start);
	v->n = p->pos - start;
	if (integral) {
		const char *t = v->s;
		bool neg = *t == '-';
		if (neg)
			t++;
		uint64_t u = 0;
		bool ok = true;
		for (; *t; t++) {
			unsigned d = (unsigned)(*t - '0');
			if (u > (UINT64_MAX - d) / 10) {
				ok = false;
				break;
			}
			u = u * 10 + d;
		}
		if (ok && !neg && u <= (uint64_t)INT64_MAX) {
			v->is_int = true;
			v->i = (int64_t)u;
		} else if (ok && neg && u <= (uint64_t)INT64_MAX + 1) {
			v->is_int = true;
			v->i = u == (uint64_t)INT64_MAX + 1 ? INT64_MIN : -(int64_t)u;
		}
	}
	return 0;
}

static int keycmp(const void *a, const void *b)
{
	const st_json *x = *(st_json *const *)a, *y = *(st_json *const *)b;
	size_t n = x->key_n < y->key_n ? x->key_n : y->key_n;
	int c = memcmp(x->key, y->key, n);
	if (c)
		return c;
	return (x->key_n > y->key_n) - (x->key_n < y->key_n);
}

static int check_dups(parser *p, st_json *obj)
{
	if (obj->n < 2)
		return 0;
	if (obj->n <= 8) {
		for (st_json *a = obj->child; a; a = a->next)
			for (st_json *b = a->next; b; b = b->next)
				if (a->key_n == b->key_n && !memcmp(a->key, b->key, a->key_n)) {
					st_seterr("json: duplicate key \"%s\" in object at offset %zu",
						  a->key, (size_t)(obj->raw - p->s));
					return -1;
				}
		return 0;
	}
	st_json **v = st_xmalloc(obj->n * sizeof *v);
	size_t i = 0;
	for (st_json *c = obj->child; c; c = c->next)
		v[i++] = c;
	qsort(v, obj->n, sizeof *v, keycmp);
	int rc = 0;
	for (i = 1; i < obj->n; i++)
		if (!keycmp(&v[i - 1], &v[i])) {
			st_seterr("json: duplicate key \"%s\" in object at offset %zu", v[i]->key,
				  (size_t)(obj->raw - p->s));
			rc = -1;
			break;
		}
	free(v);
	return rc;
}

static int parse_value(parser *p, st_json *v, int depth);

static int parse_container(parser *p, st_json *v, int depth, bool object)
{
	if (depth >= p->max_depth)
		return fail(p, "nesting too deep");
	v->type = object ? ST_JSON_OBJECT : ST_JSON_ARRAY;
	char close = object ? '}' : ']';
	p->pos++;
	skip_ws(p);
	if (p->pos < p->n && p->s[p->pos] == close) {
		p->pos++;
		return 0;
	}
	st_json **tail = &v->child;
	for (;;) {
		st_json *c = st_arena_alloc(p->a, sizeof *c);
		if (object) {
			skip_ws(p);
			if (p->pos >= p->n || p->s[p->pos] != '"')
				return fail(p, "expected object key");
			if (parse_string(p, &c->key, &c->key_n) < 0)
				return -1;
			skip_ws(p);
			if (p->pos >= p->n || p->s[p->pos] != ':')
				return fail(p, "expected ':'");
			p->pos++;
		}
		if (parse_value(p, c, depth + 1) < 0)
			return -1;
		*tail = c;
		tail = &c->next;
		v->n++;
		skip_ws(p);
		if (p->pos >= p->n)
			return fail(p, object ? "unterminated object" : "unterminated array");
		char t = p->s[p->pos++];
		if (t == close)
			break;
		if (t != ',') {
			p->pos--;
			return fail(p, object ? "expected ',' or '}'" : "expected ',' or ']'");
		}
	}
	return object ? check_dups(p, v) : 0;
}

static int literal(parser *p, const char *word, size_t n)
{
	if (p->n - p->pos < n || memcmp(p->s + p->pos, word, n))
		return fail(p, "invalid literal");
	p->pos += n;
	return 0;
}

static int parse_value(parser *p, st_json *v, int depth)
{
	skip_ws(p);
	if (p->pos >= p->n)
		return fail(p, "unexpected end of input");
	size_t start = p->pos;
	v->raw = p->s + start;
	int rc;
	switch (p->s[p->pos]) {
	case '{': rc = parse_container(p, v, depth, true); break;
	case '[': rc = parse_container(p, v, depth, false); break;
	case '"':
		v->type = ST_JSON_STRING;
		rc = parse_string(p, &v->s, &v->n);
		break;
	case 't': v->type = ST_JSON_TRUE; rc = literal(p, "true", 4); break;
	case 'f': v->type = ST_JSON_FALSE; rc = literal(p, "false", 5); break;
	case 'n': v->type = ST_JSON_NULL; rc = literal(p, "null", 4); break;
	default:
		if (p->s[p->pos] == '-' || (p->s[p->pos] >= '0' && p->s[p->pos] <= '9'))
			rc = parse_number(p, v);
		else
			rc = fail(p, "unexpected character");
	}
	v->raw_n = p->pos - start;
	return rc;
}

st_json *st_json_parse_opts(st_arena *a, const char *text, size_t n, int max_depth, size_t max_bytes)
{
	if (n > max_bytes) {
		st_seterr("json: input is %zu bytes, limit %zu", n, max_bytes);
		return NULL;
	}
	parser p = {.a = a, .s = text, .n = n, .max_depth = max_depth};
	st_json *v = st_arena_alloc(a, sizeof *v);
	if (parse_value(&p, v, 0) < 0)
		return NULL;
	skip_ws(&p);
	if (p.pos != n) {
		fail(&p, "trailing data after value");
		return NULL;
	}
	return v;
}

st_json *st_json_parse(st_arena *a, const char *text, size_t n)
{
	return st_json_parse_opts(a, text, n, ST_JSON_MAX_DEPTH, ST_JSON_MAX_BYTES);
}

/* ---- accessors ---- */

st_json *st_json_get(const st_json *obj, const char *key)
{
	if (!obj || obj->type != ST_JSON_OBJECT)
		return NULL;
	size_t kn = strlen(key);
	for (st_json *c = obj->child; c; c = c->next)
		if (c->key_n == kn && !memcmp(c->key, key, kn))
			return c;
	return NULL;
}

const char *st_json_str(const st_json *v)
{
	return v && v->type == ST_JSON_STRING ? v->s : NULL;
}

const char *st_json_get_str(const st_json *obj, const char *key)
{
	return st_json_str(st_json_get(obj, key));
}

int st_json_get_int(const st_json *obj, const char *key, int64_t *out)
{
	st_json *v = st_json_get(obj, key);
	if (!v || v->type != ST_JSON_NUMBER || !v->is_int)
		return -1;
	*out = v->i;
	return 0;
}

bool st_json_true(const st_json *v)
{
	return v && v->type == ST_JSON_TRUE;
}

/* ---- writer ---- */

void st_json_put_str(st_buf *b, const char *s, size_t n)
{
	static const char hex[] = "0123456789abcdef";
	const unsigned char *u = (const unsigned char *)s;
	st_buf_grow(b, n + 2);
	st_buf_putc(b, '"');
	size_t run = 0; /* start of the pending verbatim run */
	size_t i = 0;
	while (i < n) {
		unsigned char c = u[i];
		const char *esc = NULL;
		char tmp[6];
		size_t adv = 1;
		if (c >= 0x20 && c != '"' && c != '\\' && c < 0x80) {
			i++;
			continue;
		}
		if (c >= 0x80) {
			uint32_t cp;
			size_t l = utf8_decode(u + i, n - i, &cp);
			if (l && cp != 0x2028 && cp != 0x2029) {
				i += l;
				continue;
			}
			if (!l)
				esc = "\\ufffd"; /* Go encoding/json: invalid byte -> \ufffd */
			else {
				esc = cp == 0x2028 ? "\\u2028" : "\\u2029";
				adv = l;
			}
		} else {
			switch (c) {
			case '"': esc = "\\\""; break;
			case '\\': esc = "\\\\"; break;
			case '\b': esc = "\\b"; break;
			case '\f': esc = "\\f"; break;
			case '\n': esc = "\\n"; break;
			case '\r': esc = "\\r"; break;
			case '\t': esc = "\\t"; break;
			default:
				memcpy(tmp, "\\u00", 4);
				tmp[4] = hex[c >> 4];
				tmp[5] = hex[c & 15];
				st_buf_put(b, s + run, i - run);
				st_buf_put(b, tmp, 6);
				i++;
				run = i;
				continue;
			}
		}
		st_buf_put(b, s + run, i - run);
		st_buf_puts(b, esc);
		i += adv;
		run = i;
	}
	if (n > run) /* s may be NULL when n is 0 */
		st_buf_put(b, s + run, n - run);
	st_buf_putc(b, '"');
}

void st_json_put_cstr(st_buf *b, const char *s)
{
	st_json_put_str(b, s, strlen(s));
}

void st_json_put_uint(st_buf *b, uint64_t v)
{
	char tmp[24];
	size_t i = sizeof tmp;
	do {
		tmp[--i] = (char)('0' + v % 10);
		v /= 10;
	} while (v);
	st_buf_put(b, tmp + i, sizeof tmp - i);
}

void st_json_put_int(st_buf *b, int64_t v)
{
	if (v < 0) {
		st_buf_putc(b, '-');
		st_json_put_uint(b, (uint64_t)0 - (uint64_t)v);
		return;
	}
	st_json_put_uint(b, (uint64_t)v);
}

static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

void st_b64_encode(st_buf *b, const uint8_t *p, size_t n)
{
	st_buf_grow(b, (n + 2) / 3 * 4);
	char *o = b->p + b->n;
	size_t i = 0;
	for (; i + 3 <= n; i += 3) {
		uint32_t v = (uint32_t)p[i] << 16 | (uint32_t)p[i + 1] << 8 | p[i + 2];
		*o++ = b64[v >> 18];
		*o++ = b64[(v >> 12) & 63];
		*o++ = b64[(v >> 6) & 63];
		*o++ = b64[v & 63];
	}
	if (n - i == 1) {
		uint32_t v = (uint32_t)p[i] << 16;
		*o++ = b64[v >> 18];
		*o++ = b64[(v >> 12) & 63];
		*o++ = '=';
		*o++ = '=';
	} else if (n - i == 2) {
		uint32_t v = (uint32_t)p[i] << 16 | (uint32_t)p[i + 1] << 8;
		*o++ = b64[v >> 18];
		*o++ = b64[(v >> 12) & 63];
		*o++ = b64[(v >> 6) & 63];
		*o++ = '=';
	}
	b->n = (size_t)(o - b->p);
	b->p[b->n] = '\0';
}

void st_json_put_b64(st_buf *b, const uint8_t *p, size_t n)
{
	st_buf_putc(b, '"');
	st_b64_encode(b, p, n);
	st_buf_putc(b, '"');
}

static int b64val(char c)
{
	if (c >= 'A' && c <= 'Z')
		return c - 'A';
	if (c >= 'a' && c <= 'z')
		return c - 'a' + 26;
	if (c >= '0' && c <= '9')
		return c - '0' + 52;
	if (c == '+')
		return 62;
	if (c == '/')
		return 63;
	return -1;
}

long st_b64_decode(const char *s, size_t n, uint8_t *out)
{
	if (n % 4) {
		st_seterr("base64: length %zu is not a multiple of 4", n);
		return -1;
	}
	size_t o = 0;
	for (size_t i = 0; i < n; i += 4) {
		int v[4];
		int pad = 0;
		for (int k = 0; k < 4; k++) {
			char c = s[i + k];
			if (c == '=' && i + 4 == n && k >= 2) {
				v[k] = 0;
				pad++;
				continue;
			}
			if (pad) {
				st_seterr("base64: data after padding at %zu", i + (size_t)k);
				return -1;
			}
			v[k] = b64val(c);
			if (v[k] < 0) {
				st_seterr("base64: invalid character at %zu", i + (size_t)k);
				return -1;
			}
		}
		uint32_t x = (uint32_t)v[0] << 18 | (uint32_t)v[1] << 12 | (uint32_t)v[2] << 6 | (uint32_t)v[3];
		out[o++] = (uint8_t)(x >> 16);
		if (pad < 2)
			out[o++] = (uint8_t)(x >> 8);
		if (pad < 1)
			out[o++] = (uint8_t)x;
	}
	return (long)o;
}

void st_json_write(st_buf *b, const st_json *v)
{
	switch (v->type) {
	case ST_JSON_NULL: st_buf_put(b, "null", 4); return;
	case ST_JSON_FALSE: st_buf_put(b, "false", 5); return;
	case ST_JSON_TRUE: st_buf_put(b, "true", 4); return;
	case ST_JSON_NUMBER: st_buf_put(b, v->s, v->n); return;
	case ST_JSON_STRING: st_json_put_str(b, v->s, v->n); return;
	case ST_JSON_ARRAY:
	case ST_JSON_OBJECT: {
		bool obj = v->type == ST_JSON_OBJECT;
		st_buf_putc(b, obj ? '{' : '[');
		for (const st_json *c = v->child; c; c = c->next) {
			if (c != v->child)
				st_buf_putc(b, ',');
			if (obj) {
				st_json_put_str(b, c->key, c->key_n);
				st_buf_putc(b, ':');
			}
			st_json_write(b, c);
		}
		st_buf_putc(b, obj ? '}' : ']');
		return;
	}
	}
}

static void newline(st_buf *b, const char *indent, int depth)
{
	st_buf_putc(b, '\n');
	for (int i = 0; i < depth; i++)
		st_buf_puts(b, indent);
}

static void write_pretty(st_buf *b, const st_json *v, const char *indent, int depth)
{
	if ((v->type != ST_JSON_ARRAY && v->type != ST_JSON_OBJECT) || !v->child) {
		st_json_write(b, v);
		return;
	}
	bool obj = v->type == ST_JSON_OBJECT;
	st_buf_putc(b, obj ? '{' : '[');
	for (const st_json *c = v->child; c; c = c->next) {
		if (c != v->child)
			st_buf_putc(b, ',');
		newline(b, indent, depth + 1);
		if (obj) {
			st_json_put_str(b, c->key, c->key_n);
			st_buf_put(b, ": ", 2);
		}
		write_pretty(b, c, indent, depth + 1);
	}
	newline(b, indent, depth);
	st_buf_putc(b, obj ? '}' : ']');
}

void st_json_write_pretty(st_buf *b, const st_json *v, const char *indent)
{
	write_pretty(b, v, indent, 0);
}

void st_json_compact(st_buf *b, const char *s, size_t n)
{
	st_buf_grow(b, n);
	bool in = false;
	size_t run = 0;
	for (size_t i = 0; i < n; i++) {
		char c = s[i];
		if (in) {
			if (c == '\\')
				i++;
			else if (c == '"')
				in = false;
			continue;
		}
		if (c == '"') {
			in = true;
		} else if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
			st_buf_put(b, s + run, i - run);
			run = i + 1;
		}
	}
	st_buf_put(b, s + run, n - run);
}

/* ---- structured writer ---- */

void st_jw_init(st_jw *w, st_buf *b)
{
	w->b = b;
	w->more = 0;
	w->depth = 0;
}

/* Before a value or key at the current depth. */
static void sep(st_jw *w)
{
	uint64_t bit = (uint64_t)1 << (w->depth & 63);
	if (w->more & bit)
		st_buf_putc(w->b, ',');
	w->more |= bit;
}

/* Values directly after a key never take a separator. */
static bool after_key(st_jw *w)
{
	return w->b->n && w->b->p[w->b->n - 1] == ':';
}

static void value_start(st_jw *w)
{
	if (!after_key(w))
		sep(w);
}

static void open(st_jw *w, char c)
{
	value_start(w);
	st_buf_putc(w->b, c);
	if (w->depth >= 63)
		st_die("st_jw: nesting deeper than 63");
	w->depth++;
	w->more &= ~((uint64_t)1 << w->depth);
}

static void close_(st_jw *w, char c)
{
	w->depth--;
	st_buf_putc(w->b, c);
}

void st_jw_obj(st_jw *w) { open(w, '{'); }
void st_jw_end_obj(st_jw *w) { close_(w, '}'); }
void st_jw_arr(st_jw *w) { open(w, '['); }
void st_jw_end_arr(st_jw *w) { close_(w, ']'); }

void st_jw_key(st_jw *w, const char *key)
{
	sep(w);
	st_json_put_cstr(w->b, key);
	st_buf_putc(w->b, ':');
}

void st_jw_str(st_jw *w, const char *s, size_t n)
{
	value_start(w);
	st_json_put_str(w->b, s, n);
}

void st_jw_cstr(st_jw *w, const char *s)
{
	st_jw_str(w, s, strlen(s));
}

void st_jw_int(st_jw *w, int64_t v)
{
	value_start(w);
	st_json_put_int(w->b, v);
}

void st_jw_bool(st_jw *w, bool v)
{
	value_start(w);
	st_buf_puts(w->b, v ? "true" : "false");
}

void st_jw_null(st_jw *w)
{
	value_start(w);
	st_buf_put(w->b, "null", 4);
}

void st_jw_raw(st_jw *w, const char *json, size_t n)
{
	value_start(w);
	st_json_compact(w->b, json, n);
}
