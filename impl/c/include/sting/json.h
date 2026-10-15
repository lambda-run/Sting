/* json.h - strict JSON (RFC 8259) DOM parser and a small writer.
 * Implemented in src/json.c.
 *
 * Parser: the whole text is parsed into a tree allocated in an st_arena (one
 * free for everything). Strict: UTF-8 only, no trailing commas, no comments,
 * no leading zeros, nothing but whitespace after the value, duplicate object
 * keys rejected, nesting depth and input size bounded. Escaped lone
 * surrogates decode to U+FFFD (as Go's encoding/json does). Numbers keep
 * their source text; integral literals that fit also get an int64.
 *
 * Writer: strings are escaped exactly as spec/protocol.md section 1 says
 * (the encoding/json rules with HTML escaping off): `"` `\` `\b \f \n \r \t`,
 * other bytes < 0x20 as \u00xx (lowercase hex), U+2028/U+2029 as \u2028 /
 * \u2029, each invalid UTF-8 byte as \ufffd; nothing else.
 */
#ifndef STING_JSON_H
#define STING_JSON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sting/base.h"

typedef enum {
	ST_JSON_NULL,
	ST_JSON_FALSE,
	ST_JSON_TRUE,
	ST_JSON_NUMBER,
	ST_JSON_STRING,
	ST_JSON_ARRAY,
	ST_JSON_OBJECT,
} st_json_type;

typedef struct st_json st_json;
struct st_json {
	st_json_type type;
	bool is_int;      /* NUMBER: integral literal (no fraction/exponent) that fits int64 */
	int64_t i;        /* NUMBER with is_int */
	const char *s;    /* STRING: decoded, NUL-terminated (may contain NUL); NUMBER: source text */
	size_t n;         /* STRING/NUMBER: byte length of s; ARRAY/OBJECT: number of children */
	st_json *child;   /* ARRAY/OBJECT: first child, in source order */
	st_json *next;    /* next sibling */
	const char *key;  /* member of an OBJECT: decoded key, NUL-terminated */
	size_t key_n;
	const char *raw;  /* this value's span in the parsed text; valid only while that text lives */
	size_t raw_n;
};

#define ST_JSON_MAX_DEPTH 128
#define ST_JSON_MAX_BYTES (16u << 20)

/* Parse text[0..n) with the default bounds. NULL with st_err on error
 * (message includes the byte offset). */
st_json *st_json_parse(st_arena *a, const char *text, size_t n);
st_json *st_json_parse_opts(st_arena *a, const char *text, size_t n, int max_depth, size_t max_bytes);

/* Object member lookup (NULL when obj is not an object or key is absent). */
st_json *st_json_get(const st_json *obj, const char *key);
/* String value of v, or NULL when v is NULL or not a string. */
const char *st_json_str(const st_json *v);
/* String member of obj, or NULL. */
const char *st_json_get_str(const st_json *obj, const char *key);
/* Integer member of obj: 0 with *out set, -1 when absent or not integral. */
int st_json_get_int(const st_json *obj, const char *key, int64_t *out);
/* True when v is the literal true. */
bool st_json_true(const st_json *v);

/* Append v as compact JSON (strings re-escaped by the writer rules, numbers
 * as their source text). */
void st_json_write(st_buf *b, const st_json *v);
/* Append v indented like Go json.Indent(prefix "", indent): one member
 * per line, "key": value, empty objects/arrays stay {} / []. */
void st_json_write_pretty(st_buf *b, const st_json *v, const char *indent);
/* Append already-valid JSON text with whitespace outside strings removed,
 * every other byte kept verbatim (Go json.Compact). */
void st_json_compact(st_buf *b, const char *text, size_t n);

/* ---- writer primitives ---- */
void st_json_put_str(st_buf *b, const char *s, size_t n); /* quoted + escaped */
void st_json_put_cstr(st_buf *b, const char *s);
void st_json_put_int(st_buf *b, int64_t v);
void st_json_put_uint(st_buf *b, uint64_t v);
void st_json_put_b64(st_buf *b, const uint8_t *p, size_t n); /* quoted std base64 */

/* Standard base64 with padding. Decode is strict (canonical padding, no
 * whitespace); returns decoded length or -1 with st_err. out needs
 * st_b64_decoded_max(n) bytes. */
void st_b64_encode(st_buf *b, const uint8_t *p, size_t n);
#define st_b64_decoded_max(n) (((n) / 4) * 3)
long st_b64_decode(const char *s, size_t n, uint8_t *out);

/* ---- structured writer: tracks commas for nested objects/arrays ---- */
typedef struct {
	st_buf *b;
	uint64_t more; /* bit d set: depth d already has an element */
	int depth;
} st_jw;

void st_jw_init(st_jw *w, st_buf *b);
void st_jw_obj(st_jw *w);   /* { */
void st_jw_end_obj(st_jw *w);
void st_jw_arr(st_jw *w);   /* [ */
void st_jw_end_arr(st_jw *w);
void st_jw_key(st_jw *w, const char *key); /* "key": (key is code-supplied) */
void st_jw_str(st_jw *w, const char *s, size_t n);
void st_jw_cstr(st_jw *w, const char *s);
void st_jw_int(st_jw *w, int64_t v);
void st_jw_bool(st_jw *w, bool v);
void st_jw_null(st_jw *w);
void st_jw_raw(st_jw *w, const char *json, size_t n); /* embed valid JSON, compacted */

#endif
