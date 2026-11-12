/* alpine_tar.c - gzip members with per-member hashing of the compressed
 * bytes (how apk computes identities and datahashes, spec/env.md sections
 * 3.2, 3.3) and apk-tools v3.0.8's tar dialect (AT/src/tar.c), reading
 * and writing. */
#include "alpine_internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

const char *alp_errstr(int e)
{
	static _Thread_local char buf[256];
	char tmp[256];
#ifdef __APPLE__
	strerror_r(e, tmp, sizeof tmp); /* XSI: fills tmp */
	const char *s = tmp;
#else
	const char *s = strerror_r(e, tmp, sizeof tmp); /* GNU: may return tmp */
#endif
	snprintf(buf, sizeof buf, "%s", s);
	if (buf[0] >= 'A' && buf[0] <= 'Z')
		buf[0] = (char)(buf[0] - 'A' + 'a');
	return buf;
}

#define IN_SIZE (64 << 10)

static ssize_t mem_read(void *ud, void *buf, size_t n)
{
	alp_mem *m = ud;
	size_t k = m->n - m->off;
	if (k > n)
		k = n;
	if (k == 0)
		return 0;
	memcpy(buf, m->p + m->off, k);
	m->off += k;
	return (ssize_t)k;
}

alp_src alp_mem_src(alp_mem *m)
{
	return (alp_src){mem_read, m};
}

/* ---- gzip members ---- */

void alp_gzm_init(alp_gzm *m, alp_src src)
{
	memset(m, 0, sizeof *m);
	m->src = src;
	m->in = st_xmalloc(IN_SIZE);
	st_codec_init(&m->c, ST_CODEC_GZIP);
}

void alp_gzm_free(alp_gzm *m)
{
	st_codec_end(&m->c);
	free(m->in);
	m->in = NULL;
}

void alp_gzm_fail(alp_gzm *m, int kind)
{
	if (!m->err)
		m->err = kind;
}

static int fail_codec(alp_gzm *m, st_codec_error e)
{
	if (!m->err) {
		m->err = ALP_ECODEC;
		m->cerr = e;
	}
	return -1;
}

/* Refills an exhausted input buffer; -1 on a source error. */
static int refill(alp_gzm *m)
{
	if (m->c.avail_in > 0 || m->src_eof)
		return 0;
	ssize_t r = m->src.read(m->src.ud, m->in, IN_SIZE);
	if (r < 0) {
		if (!m->err) {
			m->err = ALP_ESYS;
			snprintf(m->msg, sizeof m->msg, "%s", st_errmsg());
		}
		return -1;
	}
	if (r == 0) {
		m->src_eof = true;
		m->c.in_end = true;
	}
	m->c.next_in = m->in;
	m->c.avail_in = (size_t)r;
	return 0;
}

ssize_t alp_gzm_read(alp_gzm *m, void *buf, size_t n)
{
	if (m->err)
		return -1;
	if (!m->in_body)
		return 0;
	m->c.next_out = buf;
	m->c.avail_out = n;
	for (;;) {
		if (refill(m) < 0)
			return -1;
		const uint8_t *before = m->c.next_in;
		st_codec_status s = st_codec_decode(&m->c);
		size_t used = (size_t)(m->c.next_in - before);
		if (m->h && used)
			st_digest_update(m->h, before, used);
		size_t got = n - m->c.avail_out;
		switch (s) {
		case ST_CODEC_NEED_INPUT:
			if (got)
				return (ssize_t)got;
			continue;
		case ST_CODEC_NEED_OUTPUT:
			return (ssize_t)got;
		case ST_CODEC_MEMBER_END:
		case ST_CODEC_DONE:
			m->in_body = false;
			return (ssize_t)got;
		case ST_CODEC_ERROR:
			fail_codec(m, m->c.error);
			m->in_body = false;
			return got ? (ssize_t)got : -1;
		}
	}
}

int alp_gzm_skip(alp_gzm *m)
{
	uint8_t buf[16384];
	for (;;) {
		ssize_t r = alp_gzm_read(m, buf, sizeof buf);
		if (r < 0)
			return -1;
		if (r == 0)
			return m->err ? -1 : 0;
	}
}

int alp_gzm_next(alp_gzm *m, st_digest_ctx *h)
{
	if (m->err)
		return -1;
	if (m->in_body && alp_gzm_skip(m) < 0)
		return -1;
	m->h = h;
	if (refill(m) < 0)
		return -1;
	if (m->c.avail_in == 0 && m->src_eof) {
		if (m->count > 0)
			return 0;
		return fail_codec(m, ST_CODEC_ETRUNCATED);
	}
	m->count++;
	m->in_body = true;
	return 1;
}

int alp_gzm_drain(alp_gzm *m, int *count)
{
	for (;;) {
		int r = alp_gzm_next(m, NULL);
		*count = m->count;
		if (r < 0)
			return -1;
		if (r == 0)
			return 0;
	}
}

bool alp_gzm_detail(const alp_gzm *m, st_buf *out)
{
	switch (m->err) {
	case ALP_ECODEC:
		st_buf_printf(out, "gzip: %s", st_codec_strerror(m->cerr));
		return true;
	case ALP_ETARFMT:
		st_buf_puts(out, "invalid tar header");
		return true;
	case ALP_ENAMELONG:
		st_buf_puts(out, "name too long");
		return true;
	default:
		st_buf_puts(out, m->msg[0] ? m->msg : "unknown error");
		return false;
	}
}

/* ---- tar reading ---- */

#define PATH_MAX_APK 4096

void alp_tar_init(alp_tar *t, alp_gzm *m)
{
	memset(t, 0, sizeof *t);
	t->m = m;
}

void alp_tar_free(alp_tar *t)
{
	free(t->pax);
	free(t->longname);
	free(t->e.name);
	free(t->e.link);
	memset(t, 0, sizeof *t);
}

static int tar_fail(alp_tar *t, int kind)
{
	alp_gzm_fail(t->m, kind);
	return -1;
}

/* io.ReadFull: 1 full, 0 clean end, -1 error (partial: invalid header). */
static int read_full(alp_tar *t, uint8_t *b, size_t n)
{
	size_t got = 0;
	while (got < n) {
		ssize_t r = alp_gzm_read(t->m, b + got, n - got);
		if (r < 0)
			return -1;
		if (r == 0) {
			if (t->m->err)
				return -1;
			if (got == 0)
				return 0;
			return tar_fail(t, ALP_ETARFMT);
		}
		got += (size_t)r;
	}
	return 1;
}

static int skip(alp_tar *t, int64_t n)
{
	uint8_t buf[16384];
	while (n > 0) {
		size_t k = n > (int64_t)sizeof buf ? sizeof buf : (size_t)n;
		ssize_t r = alp_gzm_read(t->m, buf, k);
		if (r < 0)
			return -1;
		if (r == 0)
			return t->m->err ? -1 : tar_fail(t, ALP_ETARFMT);
		n -= r;
	}
	return 0;
}

/* get_octal: digits, then only NUL or space. */
static int64_t octal(const uint8_t *b, size_t n, bool *bad)
{
	int64_t v = 0;
	size_t i = 0;
	while (i < n && b[i] >= '0' && b[i] <= '7')
		v = v * 8 + (b[i++] - '0');
	for (; i < n; i++)
		if (b[i] != 0 && b[i] != ' ')
			*bad = true;
	return v;
}

static size_t cstrlen(const uint8_t *b, size_t n)
{
	const uint8_t *z = memchr(b, 0, n);
	return z ? (size_t)(z - b) : n;
}

static char *cstr(const uint8_t *b, size_t n)
{
	return st_xstrndup((const char *)b, cstrlen(b, n));
}

static int hexval(uint8_t c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

/* handle_extended_header. */
static void apply_pax(alp_tar_entry *e, const uint8_t *hdr, size_t n)
{
	for (;;) {
		size_t start = n;
		uint64_t length = 0;
		size_t i = 0;
		while (i < n && hdr[i] >= '0' && hdr[i] <= '9')
			length = length * 10 + (hdr[i++] - '0');
		if (i >= n || hdr[i] != ' ')
			return;
		i++;
		const uint8_t *rest = hdr + i;
		size_t rn = n - i;
		const uint8_t *eq = memchr(rest, '=', rn);
		if (!eq)
			return;
		const uint8_t *name = rest;
		size_t namen = (size_t)(eq - rest);
		rest = eq + 1;
		rn -= namen + 1;
		uint64_t consumed = start - rn;
		if (length < consumed + 1)
			return;
		length -= consumed + 1;
		if (rn < length)
			return;
		const uint8_t *value = rest;
		size_t vn = (size_t)length;
		rest += vn;
		rn -= vn;
		if (rn > 0 && rest[0] == '\n') {
			rest++;
			rn--;
		} else {
			return;
		}
		hdr = rest;
		n = rn;
		if (namen == 4 && !memcmp(name, "path", 4)) {
			free(e->name);
			e->name = cstr(value, vn);
		} else if (namen == 8 && !memcmp(name, "linkpath", 8)) {
			free(e->link);
			e->link = cstr(value, vn);
		} else if (namen == 23 && !memcmp(name, "APK-TOOLS.checksum.SHA1", 23)) {
			if (!e->has_sha1 && vn >= 40) {
				bool ok = true;
				for (int k = 0; k < 20 && ok; k++) {
					int a = hexval(value[2 * k]), b = hexval(value[2 * k + 1]);
					ok = a >= 0 && b >= 0;
					e->sha1[k] = (uint8_t)(a << 4 | b);
				}
				e->has_sha1 = ok;
			}
		}
	}
}

/* drain: anything but zero records up to the end of the stream. */
static int tar_drain(alp_tar *t)
{
	for (;;) {
		int r = read_full(t, t->hdr, 512);
		if (r <= 0)
			return r;
		if (t->hdr[0] != 0)
			return tar_fail(t, ALP_ETARFMT);
	}
}

int alp_tar_next(alp_tar *t, alp_tar_entry **out)
{
	if (skip(t, t->left + t->pad) < 0)
		return -1;
	t->left = t->pad = 0;
	uint8_t *b = t->hdr;
	for (;;) {
		int r = read_full(t, b, 512);
		if (r <= 0)
			return r;
		if (b[0] == 0) {
			if (t->ended)
				return tar_drain(t);
			t->ended = true;
			continue;
		}
		if (memcmp(b + 257, "ustar", 5) != 0)
			return tar_fail(t, ALP_ETARFMT);
		bool bad = false;
		alp_tar_entry *e = &t->e;
		free(e->name);
		free(e->link);
		memset(e, 0, sizeof *e);
		e->size = octal(b + 124, 12, &bad);
		e->mode = (uint32_t)octal(b + 100, 8, &bad) & 07777;
		e->mtime = octal(b + 136, 12, &bad);
		memcpy(e->uname, b + 265, cstrlen(b + 265, 32));
		memcpy(e->gname, b + 297, cstrlen(b + 297, 32));
		e->uid = octal(b + 108, 8, &bad);
		e->gid = octal(b + 116, 8, &bad);
		octal(b + 329, 8, &bad);
		octal(b + 337, 8, &bad);
		if (bad)
			return tar_fail(t, ALP_ETARFMT);
		uint8_t typ = b[156];
		if (t->has_long)
			e->name = st_xstrndup(t->longname, strlen(t->longname));
		else
			e->name = cstr(b, 100);
		if (b[345] != 0 && typ != 'x' && typ != 'g') {
			st_buf nb = {0};
			st_buf_put(&nb, b + 345, cstrlen(b + 345, 155));
			st_buf_putc(&nb, '/');
			st_buf_put(&nb, b, cstrlen(b, 100));
			free(e->name);
			e->name = nb.p;
		}
		if (e->size >= (int64_t)1 << 62)
			return tar_fail(t, ALP_ETARFMT);
		if (t->has_pax)
			apply_pax(e, t->pax, t->paxn);
		int64_t toskip = (e->size + 511) & ~(int64_t)511;
		bool mode = false;
		switch (typ) {
		case 'L': {
			uint8_t *buf = st_xmalloc((size_t)e->size + 1);
			int rr = read_full(t, buf, (size_t)e->size);
			if (rr <= 0 && e->size > 0) {
				free(buf);
				if (rr == 0)
					tar_fail(t, ALP_ETARFMT);
				return -1;
			}
			free(t->longname);
			t->longname = cstr(buf, (size_t)e->size);
			free(buf);
			t->has_long = true;
			toskip -= e->size;
			break;
		}
		case '0':
		case '7':
			e->type = '0';
			mode = true;
			break;
		case '1':
		case '2':
			e->type = (char)typ;
			if (!e->link || !*e->link) {
				free(e->link);
				e->link = cstr(b + 157, 100);
			}
			mode = true;
			break;
		case '3':
		case '4':
		case '5':
		case '6':
			e->type = (char)typ;
			mode = true;
			break;
		case 'x': {
			uint8_t *buf = st_xmalloc((size_t)e->size + 1);
			int rr = read_full(t, buf, (size_t)e->size);
			if (rr <= 0 && e->size > 0) {
				free(buf);
				if (rr == 0)
					tar_fail(t, ALP_ETARFMT);
				return -1;
			}
			free(t->pax);
			t->pax = buf;
			t->paxn = (size_t)e->size;
			t->has_pax = true;
			toskip -= e->size;
			break;
		}
		}
		if (!e->link)
			e->link = st_xstrndup("", 0);
		if (strlen(e->name) >= PATH_MAX_APK - 10 || strlen(e->link) >= PATH_MAX_APK - 10)
			return tar_fail(t, ALP_ENAMELONG);
		if (mode) {
			t->left = e->size;
			t->pad = toskip - e->size;
			free(t->pax);
			t->pax = NULL;
			t->paxn = 0;
			t->has_pax = false;
			t->has_long = false;
			*out = e;
			return 1;
		}
		if (skip(t, toskip) < 0)
			return -1;
	}
}

ssize_t alp_tar_read(alp_tar *t, void *buf, size_t n)
{
	if (t->left <= 0)
		return 0;
	if ((int64_t)n > t->left)
		n = (size_t)t->left;
	ssize_t r = alp_gzm_read(t->m, buf, n);
	if (r < 0)
		return -1;
	if (r == 0) {
		if (t->m->err)
			return -1;
		return tar_fail(t, ALP_ETARFMT);
	}
	t->left -= r;
	return r;
}

int alp_tar_read_all(alp_tar *t, st_buf *b)
{
	st_buf_put(b, "", 0);
	for (;;) {
		st_buf_grow(b, 16384);
		ssize_t r = alp_tar_read(t, b->p + b->n, b->cap - b->n - 1);
		if (r < 0)
			return -1;
		if (r == 0)
			return 0;
		b->n += (size_t)r;
		b->p[b->n] = 0;
	}
}

bool alp_malicious_path(const char *p)
{
	if (!*p)
		return true;
	for (const char *c = p;;) {
		const char *end = strchr(c, '/');
		size_t n = end ? (size_t)(end - c) : strlen(c);
		if (n == 0 || (n == 1 && c[0] == '.') || (n == 2 && c[0] == '.' && c[1] == '.'))
			return true;
		for (size_t i = 0; i < n; i++)
			if ((unsigned char)c[i] < 0x20 || c[i] == 0x7f)
				return true;
		if (n == 5 + 48 && !strncmp(c, ".apk.", 5))
			return true;
		if (!end)
			return false;
		c = end + 1;
	}
}

/* ---- tar writing (apk_tar_write_entry) ---- */

/* tar.c put_octal. */
static void put_octal(uint8_t *s, size_t n, uint64_t value, bool has_zero)
{
	ssize_t i = (ssize_t)n - 1;
	if (has_zero) {
		s[i] = 0;
		i--;
	}
	for (; value != 0 && i >= 0; i--) {
		s[i] = (uint8_t)('0' + value % 8);
		value /= 8;
	}
	for (; i >= 0; i--)
		s[i] = '0';
}

static void tar_header(st_buf *b, uint8_t typ, const char *name, size_t size, uint32_t mode, uint64_t mtime)
{
	uint8_t h[512] = {0};
	h[156] = typ;
	size_t nn = strlen(name);
	memcpy(h, name, nn > 99 ? 99 : nn);
	memcpy(h + 265, "root", 4);
	memcpy(h + 297, "root", 4);
	put_octal(h + 124, 12, size, false);
	put_octal(h + 108, 8, 0, true);
	put_octal(h + 116, 8, 0, true);
	put_octal(h + 100, 8, mode & 07777, true);
	put_octal(h + 136, 12, mtime, false);
	memcpy(h + 257, "ustar  \0", 8);
	memset(h + 148, ' ', 8);
	uint64_t sum = 0;
	for (size_t i = 0; i < 512; i++)
		sum += h[i];
	put_octal(h + 148, 7, sum, true);
	st_buf_put(b, h, 512);
}

static void tar_pad(st_buf *b, size_t size)
{
	static const uint8_t zero[512];
	size_t pad = 512 - (size & 511);
	if (pad != 512)
		st_buf_put(b, zero, pad);
}

void alp_tar_write_entry(st_buf *b, const char *name, uint32_t mode, uint64_t mtime, const void *data, size_t n)
{
	size_t nn = strlen(name);
	if (nn > 99) {
		tar_header(b, 'L', "././@LongLink", nn, mode, mtime);
		st_buf_put(b, name, nn + 1);
		tar_pad(b, nn + 1);
	}
	tar_header(b, '0', name, n, mode, mtime);
	st_buf_put(b, data, n);
	tar_pad(b, n);
}

void alp_tar_end(st_buf *b)
{
	static const uint8_t zero[1024];
	st_buf_put(b, zero, sizeof zero);
}

static void put_le32(st_buf *b, uint32_t v)
{
	uint8_t x[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
	st_buf_put(b, x, 4);
}

void alp_stored_gzip(st_buf *out, const void *data, size_t n)
{
	static const uint8_t head[10] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 3};
	st_buf_put(out, head, sizeof head);
	const uint8_t *rest = data;
	size_t left = n;
	for (;;) {
		size_t k = left < 65535 ? left : 65535;
		uint8_t final = k == left;
		uint8_t blk[5] = {final, (uint8_t)k, (uint8_t)(k >> 8), (uint8_t)~k, (uint8_t)(~k >> 8)};
		st_buf_put(out, blk, 5);
		st_buf_put(out, rest, k);
		rest += k;
		left -= k;
		if (final)
			break;
	}
	put_le32(out, st_crc32(0, data, n));
	put_le32(out, (uint32_t)n);
}
