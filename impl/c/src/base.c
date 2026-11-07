#include "sting/base.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static _Thread_local char errbuf[512];

void st_secure_zero(void *p, size_t n)
{
	volatile unsigned char *bytes = p;
	while (n--)
		*bytes++ = 0;
}

void st_seterr(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(errbuf, sizeof errbuf, fmt, ap);
	va_end(ap);
}

const char *st_errmsg(void)
{
	return errbuf[0] ? errbuf : "unknown error";
}

void st_die(const char *fmt, ...)
{
	va_list ap;
	fputs("sting: ", stderr);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	abort();
}

void *st_xmalloc(size_t n)
{
	void *p = malloc(n ? n : 1);
	if (!p)
		st_die("out of memory allocating %zu bytes", n);
	return p;
}

void *st_xcalloc(size_t count, size_t size)
{
	void *p = calloc(count ? count : 1, size ? size : 1);
	if (!p)
		st_die("out of memory allocating %zu x %zu bytes", count, size);
	return p;
}

void *st_xrealloc(void *p, size_t n)
{
	void *q = realloc(p, n ? n : 1);
	if (!q)
		st_die("out of memory reallocating to %zu bytes", n);
	return q;
}

char *st_xstrndup(const char *s, size_t n)
{
	char *p = st_xmalloc(n + 1);
	memcpy(p, s, n);
	p[n] = '\0';
	return p;
}

void st_buf_grow(st_buf *b, size_t extra)
{
	size_t need = b->n + extra + 1;
	if (need <= b->cap)
		return;
	size_t cap = b->cap ? b->cap : 64;
	while (cap < need)
		cap *= 2;
	b->p = st_xrealloc(b->p, cap);
	b->cap = cap;
}

void st_buf_put(st_buf *b, const void *data, size_t n)
{
	st_buf_grow(b, n);
	if (n)
		memcpy(b->p + b->n, data, n);
	b->n += n;
	b->p[b->n] = '\0';
}

void st_buf_putc(st_buf *b, char c)
{
	st_buf_grow(b, 1);
	b->p[b->n++] = c;
	b->p[b->n] = '\0';
}

void st_buf_puts(st_buf *b, const char *s)
{
	st_buf_put(b, s, strlen(s));
}

void st_buf_printf(st_buf *b, const char *fmt, ...)
{
	/* Format straight into the spare room (one vsnprintf in the common
	 * case); only an output that does not fit is formatted a second time. */
	st_buf_grow(b, 64);
	size_t room = b->cap - b->n;
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(b->p + b->n, room, fmt, ap);
	va_end(ap);
	if (n < 0)
		st_die("st_buf_printf: bad format");
	if ((size_t)n >= room) {
		st_buf_grow(b, (size_t)n);
		va_start(ap, fmt);
		vsnprintf(b->p + b->n, (size_t)n + 1, fmt, ap);
		va_end(ap);
	}
	b->n += (size_t)n;
}

void st_buf_reset(st_buf *b)
{
	b->n = 0;
	if (b->p)
		b->p[0] = '\0';
}

void st_buf_free(st_buf *b)
{
	free(b->p);
	b->p = NULL;
	b->n = b->cap = 0;
}

struct block {
	struct block *next;
	size_t used;
	size_t cap;
	_Alignas(16) unsigned char data[];
};

struct st_arena {
	struct block *head;
	size_t block_size;
	size_t reserved;
};

st_arena *st_arena_new(size_t block_size)
{
	st_arena *a = st_xcalloc(1, sizeof *a);
	a->block_size = block_size ? block_size : 4096;
	return a;
}

void *st_arena_alloc(st_arena *a, size_t n)
{
	size_t need = (n + 15) & ~(size_t)15;
	struct block *b = a->head;
	if (!b || b->cap - b->used < need) {
		size_t cap = a->block_size;
		if (cap < need)
			cap = need;
		b = st_xmalloc(sizeof *b + cap);
		b->next = a->head;
		b->used = 0;
		b->cap = cap;
		a->head = b;
		a->reserved += sizeof *b + cap;
	}
	void *p = b->data + b->used;
	b->used += need;
	memset(p, 0, n);
	return p;
}

char *st_arena_strndup(st_arena *a, const char *s, size_t n)
{
	char *p = st_arena_alloc(a, n + 1);
	memcpy(p, s, n);
	p[n] = '\0';
	return p;
}

size_t st_arena_bytes(const st_arena *a)
{
	return a->reserved;
}

void st_arena_free(st_arena *a)
{
	if (!a)
		return;
	struct block *b = a->head;
	while (b) {
		struct block *next = b->next;
		free(b);
		b = next;
	}
	free(a);
}

int64_t st_now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

int64_t st_mono_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}
