/* base.h - the few primitives every Sting C file shares.
 *
 * Conventions (all of src/):
 *   - Fallible functions return int: 0 on success, -1 on failure after
 *     calling st_seterr(); callers read st_errmsg(). Never both.
 *   - Allocation failure is fatal (st_xmalloc aborts with a message): the
 *     footprint budget is enforced by design, not by recovering from OOM.
 *   - Buffers that grow are st_buf; trees and decoded messages live in an
 *     st_arena freed in one call.
 */
#ifndef STING_BASE_H
#define STING_BASE_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__GNUC__)
#define ST_PRINTF(a, b) __attribute__((format(printf, a, b)))
#define ST_NORETURN __attribute__((noreturn))
#else
#define ST_PRINTF(a, b)
#define ST_NORETURN
#endif

#define ST_ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

/* ---- errors ---- */
void st_seterr(const char *fmt, ...) ST_PRINTF(1, 2);
const char *st_errmsg(void);
ST_NORETURN void st_die(const char *fmt, ...) ST_PRINTF(1, 2);

/* ---- allocation ---- */
void *st_xmalloc(size_t n);
void *st_xcalloc(size_t count, size_t size);
void *st_xrealloc(void *p, size_t n);
char *st_xstrndup(const char *s, size_t n);
/* Wipe this live byte range using volatile writes (including under LTO).
 * NULL is valid only for n == 0. Does not erase copies elsewhere. */
void st_secure_zero(void *p, size_t n);

/* ---- growable byte buffer; p is always NUL-terminated after any put ---- */
typedef struct {
	char *p;
	size_t n;
	size_t cap;
} st_buf;

void st_buf_grow(st_buf *b, size_t extra);
void st_buf_put(st_buf *b, const void *data, size_t n);
void st_buf_putc(st_buf *b, char c);
void st_buf_puts(st_buf *b, const char *s);
void st_buf_printf(st_buf *b, const char *fmt, ...) ST_PRINTF(2, 3);
void st_buf_reset(st_buf *b);
void st_buf_free(st_buf *b);

/* ---- arena: bump allocator in chained blocks, freed all at once ---- */
typedef struct st_arena st_arena;

st_arena *st_arena_new(size_t block_size);
void *st_arena_alloc(st_arena *a, size_t n);        /* 16-byte aligned, zeroed */
char *st_arena_strndup(st_arena *a, const char *s, size_t n);
size_t st_arena_bytes(const st_arena *a);           /* total bytes reserved */
void st_arena_free(st_arena *a);

/* ---- time ---- */
int64_t st_now_ns(void);      /* CLOCK_REALTIME */
int64_t st_mono_ns(void);     /* CLOCK_MONOTONIC */

#endif
