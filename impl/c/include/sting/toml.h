/* toml.h - TOML 1.1.0 decoder (spec/config: ~/.config/sting/config.toml).
 *
 * st_toml_parse decodes a whole document into an arena-allocated tree.
 * Everything is length-based: keys and strings may contain NUL bytes.
 * Tables keep insertion order; every key/value pair records the position of
 * its key's last segment and the value records its own position (1-based
 * line counting LF, 1-based column counting code points).
 *
 * st_toml_tagged_json writes the toml-test tagged JSON form (keys sorted by
 * byte order, scalars as {"type":T,"value":S}); `sting toml` prints it.
 * Error texts and positions are byte-identical to the Go build's toml
 * package.
 */
#ifndef STING_TOML_H
#define STING_TOML_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sting/base.h"

typedef enum {
	ST_TOML_STRING,
	ST_TOML_INTEGER,
	ST_TOML_FLOAT,
	ST_TOML_BOOL,
	ST_TOML_DATETIME,       /* offset date-time */
	ST_TOML_DATETIME_LOCAL,
	ST_TOML_DATE_LOCAL,
	ST_TOML_TIME_LOCAL,
	ST_TOML_ARRAY,
	ST_TOML_TABLE,
} st_toml_type;

typedef struct {
	int line, col;
} st_toml_pos;

/* Fields not used by a datetime's type are zero. frac holds the fraction
 * digits as written (truncated to 9), frac_len of them. zone is 'Z', '+'
 * or '-' for offset date-times (0 otherwise); offset_min is the absolute
 * offset in minutes when zone is '+' or '-'. */
typedef struct {
	int year, month, day;
	int hour, minute, second;
	char frac[10];
	int frac_len;
	char zone;
	int offset_min;
} st_toml_datetime;

typedef struct st_toml_table st_toml_table;
typedef struct st_toml_array st_toml_array;

typedef struct {
	st_toml_type type;
	st_toml_pos pos;
	union {
		struct {
			const char *p;
			size_t n;
		} str;
		int64_t i;
		double f;
		bool b;
		st_toml_datetime dt;
		st_toml_array *arr;
		st_toml_table *tab;
	} u;
} st_toml_value;

typedef struct {
	const char *key;
	size_t key_len;
	st_toml_pos key_pos; /* last segment of the key as written */
	st_toml_value value;
} st_toml_kv;

struct st_toml_array {
	st_toml_value *items;
	size_t n, cap;
	int kind; /* internal: static value or array of tables */
};

struct st_toml_table {
	st_toml_kv *items; /* insertion order */
	size_t n, cap;
	int kind; /* internal: how the table was defined */
};

typedef struct {
	int line, col;
	char msg[160];
} st_toml_error;

/* 0 on success (*out set), -1 on invalid input (*err set). */
int st_toml_parse(st_arena *a, const char *text, size_t n, st_toml_table **out, st_toml_error *err);

/* Lookup by exact key bytes; NULL when absent. */
const st_toml_kv *st_toml_get(const st_toml_table *t, const char *key, size_t key_len);

/* Canonical tagged JSON of the document, no trailing newline. */
void st_toml_tagged_json(const st_toml_table *t, st_buf *b);

/* Go strconv.FormatFloat(v, 'g', -1, 64), with inf/-inf/nan spelled so. */
void st_toml_format_float(double v, st_buf *b);

#endif
