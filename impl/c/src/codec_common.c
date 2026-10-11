/* codec_common.c - the decoder driver (frame in src/codec_internal.h) and
 * the hidden `sting __decode FORMAT` command (env design, "Decoder
 * contract"): stdin -> stdout; on error the bytes decoded so far stay on
 * stdout and stderr gets exactly `sting: FORMAT: MESSAGE`, exit 1.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cmd.h"
#include "codec_internal.h"

#if !defined(__BYTE_ORDER__) || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "src/codec_*.c assume a little-endian host"
#endif

static const char *const format_names[] = {"gzip", "zstd", "xz", "bzip2"};

int st_codec_format_parse(const char *name, st_codec_format *f)
{
	for (size_t i = 0; i < ST_ARRAY_LEN(format_names); i++) {
		if (!strcmp(name, format_names[i])) {
			*f = (st_codec_format)i;
			return 0;
		}
	}
	return -1;
}

const char *st_codec_format_name(st_codec_format f)
{
	return format_names[f];
}

const char *st_codec_strerror(st_codec_error e)
{
	switch (e) {
	case ST_CODEC_OK: return "ok";
	case ST_CODEC_ETRUNCATED: return "unexpected end of input";
	case ST_CODEC_ECHECKSUM: return "checksum mismatch";
	case ST_CODEC_ECORRUPT: return "corrupt input";
	case ST_CODEC_EDICT: return "unsupported dictionary";
	case ST_CODEC_EWINDOW: return "unsupported window size";
	case ST_CODEC_EDICTSIZE: return "unsupported dictionary size";
	case ST_CODEC_EFILTER: return "unsupported filter";
	case ST_CODEC_ECHECK: return "unsupported check";
	case ST_CODEC_ESYSTEM: return st_errmsg();
	}
	return "corrupt input";
}

void st_codec_init(st_codec *c, st_codec_format f)
{
	memset(c, 0, sizeof *c);
	switch (f) {
	case ST_CODEC_GZIP: c->state = codec_gzip_new(); break;
	case ST_CODEC_ZSTD: c->state = codec_zstd_new(); break;
	case ST_CODEC_XZ: c->state = codec_xz_new(); break;
	case ST_CODEC_BZIP2: c->state = codec_bzip2_new(); break;
	}
}

void st_codec_end(st_codec *c)
{
	if (c->state)
		c->state->free(c->state);
	c->state = NULL;
}

st_codec_status st_codec_decode(st_codec *c)
{
	st_codec_state *s = c->state;
	size_t in0 = c->avail_in, out0 = c->avail_out;
	st_codec_status r;
	for (;;) {
		if (s->pend_n) {
			size_t k = s->pend_n < c->avail_out ? s->pend_n : c->avail_out;
			memcpy(c->next_out, s->pend, k);
			c->next_out += k;
			c->avail_out -= k;
			s->pend += k;
			s->pend_n -= k;
			if (s->pend_n) {
				r = ST_CODEC_NEED_OUTPUT;
				break;
			}
		}
		if (s->err) {
			c->error = s->err;
			r = ST_CODEC_ERROR;
			break;
		}
		if (s->member) {
			s->member = false;
			r = ST_CODEC_MEMBER_END;
			break;
		}
		if (s->done) {
			r = ST_CODEC_DONE;
			break;
		}
		/* A step that asked for input runs again only once there is
		 * some, or the caller declared the end (DONE vs truncated). */
		if (s->need_input && !c->avail_in && !c->in_end) {
			r = ST_CODEC_NEED_INPUT;
			break;
		}
		s->need_input = false;
		/* Count consumed input before a step so steps can read their
		 * position (codec_inpos: gzip member spans). */
		c->total_in += in0 - c->avail_in;
		in0 = c->avail_in;
		s->in_mark = c->avail_in;
		int st = s->step(c, s);
		if (st == STEP_INPUT) {
			if (c->in_end)
				s->err = ST_CODEC_ETRUNCATED;
			else
				s->need_input = true;
		} else if (st == STEP_MEMBER) {
			s->member = true;
		} else if (st == STEP_DONE) {
			s->done = true;
		}
	}
	c->total_in += in0 - c->avail_in;
	c->total_out += out0 - c->avail_out;
	return r;
}

const uint8_t *codec_gather(st_codec *c, codec_acc *a, size_t need)
{
	if (a->n == 0 && c->avail_in >= need) {
		const uint8_t *p = c->next_in;
		c->next_in += need;
		c->avail_in -= need;
		return p;
	}
	if (a->cap < need) {
		a->cap = need;
		a->p = st_xrealloc(a->p, need);
	}
	size_t k = need - a->n;
	if (k > c->avail_in)
		k = c->avail_in;
	memcpy(a->p + a->n, c->next_in, k);
	a->n += k;
	c->next_in += k;
	c->avail_in -= k;
	if (a->n < need)
		return NULL;
	a->n = 0;
	return a->p;
}

void codec_acc_free(codec_acc *a)
{
	free(a->p);
	a->p = NULL;
	a->n = a->cap = 0;
}

int codec_magic(st_codec *c, size_t *k, const uint8_t *magic, size_t n)
{
	while (*k < n) {
		if (!c->avail_in)
			return 0;
		if (*c->next_in != magic[*k])
			return -1;
		c->next_in++;
		c->avail_in--;
		++*k;
	}
	return 1;
}

/* ---- sting __decode FORMAT ---- */

enum { IO_SIZE = 1 << 20 };

static int write_all(const uint8_t *p, size_t n)
{
	while (n) {
		ssize_t w = write(1, p, n);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		p += w;
		n -= (size_t)w;
	}
	return 0;
}

int cmd_decode(int argc, char **argv)
{
	st_codec_format f;
	if (argc != 2 || st_codec_format_parse(argv[1], &f) < 0) {
		fputs("sting: usage: sting __decode gzip|zstd|xz|bzip2\n", stderr);
		return 2;
	}
	uint8_t *in = st_xmalloc(IO_SIZE), *out = st_xmalloc(IO_SIZE);
	st_codec c;
	st_codec_init(&c, f);
	c.next_out = out;
	c.avail_out = IO_SIZE;
	int code = 0;
	for (;;) {
		st_codec_status r = st_codec_decode(&c);
		if (r == ST_CODEC_NEED_INPUT) {
			ssize_t n;
			do
				n = read(0, in, IO_SIZE);
			while (n < 0 && errno == EINTR);
			if (n < 0) {
				fprintf(stderr, "sting: %s: read: %s\n", argv[1], strerror(errno));
				code = 1;
				break;
			}
			c.next_in = in;
			c.avail_in = (size_t)n;
			c.in_end = n == 0;
			continue;
		}
		if (r == ST_CODEC_MEMBER_END)
			continue;
		size_t have = (size_t)(c.next_out - out);
		if (have && (r != ST_CODEC_NEED_OUTPUT || c.avail_out == 0)) {
			if (write_all(out, have) < 0) {
				fprintf(stderr, "sting: %s: write: %s\n", argv[1], strerror(errno));
				code = 1;
				break;
			}
			c.next_out = out;
			c.avail_out = IO_SIZE;
		}
		if (r == ST_CODEC_DONE)
			break;
		if (r == ST_CODEC_ERROR) {
			fprintf(stderr, "sting: %s: %s\n", argv[1], st_codec_strerror(c.error));
			code = 1;
			break;
		}
	}
	st_codec_end(&c);
	free(in);
	free(out);
	return code;
}
