/* codec.h - streaming decompressors and checksums (spec: env design,
 * "Decoder contract"). gzip (RFC 1952 over RFC 1951 DEFLATE), zstd
 * (RFC 8878 without dictionaries), xz (xz file format: LZMA2, Delta and
 * every BCJ filter; checks None, CRC32, CRC64, SHA-256) and bzip2
 * (multiple streams, randomised blocks). No libraries; SHA-256 goes
 * through the dlopen'ed libcrypto (src/tls.c).
 *
 * Usage, zlib style:
 *
 *	st_codec c;
 *	st_codec_init(&c, ST_CODEC_ZSTD);
 *	loop: set c.next_in/avail_in (c.in_end once the last input is given)
 *	      and c.next_out/avail_out, call st_codec_decode(&c):
 *	  ST_CODEC_NEED_INPUT   every input byte was consumed; give more
 *	  ST_CODEC_NEED_OUTPUT  avail_out is 0 and decoded bytes are waiting
 *	  ST_CODEC_MEMBER_END   gzip only: a member (header .. trailer) was
 *	                        consumed and verified; member_start/member_end
 *	                        are its compressed span in total_in units, and
 *	                        no byte after the trailer has been consumed
 *	  ST_CODEC_DONE         input ended at a clean boundary, all output given
 *	  ST_CODEC_ERROR        c.error says why; every byte decoded before the
 *	                        error has been delivered
 *	st_codec_end(&c);
 *
 * Errors are reported only after all output produced before them was
 * delivered (call again after ST_CODEC_NEED_OUTPUT). Memory is bounded by
 * the format: gzip 32 KiB history, zstd 2x window (window <= 2^27), xz
 * dictionary (<= 2^30, grown as output appears) + 2 MiB chunk, bzip2
 * 3.6 MiB block; buffers grow only as far as the data needs.
 */
#ifndef STING_CODEC_H
#define STING_CODEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
	ST_CODEC_GZIP,
	ST_CODEC_ZSTD,
	ST_CODEC_XZ,
	ST_CODEC_BZIP2,
} st_codec_format;

/* "gzip", "zstd", "xz", "bzip2" -> 0 and *f; anything else -1. */
int st_codec_format_parse(const char *name, st_codec_format *f);
const char *st_codec_format_name(st_codec_format f);

typedef enum {
	ST_CODEC_NEED_INPUT = 1,
	ST_CODEC_NEED_OUTPUT,
	ST_CODEC_MEMBER_END,
	ST_CODEC_DONE,
	ST_CODEC_ERROR,
} st_codec_status;

/* The contract's error kinds; st_codec_strerror gives the exact message. */
typedef enum {
	ST_CODEC_OK = 0,
	ST_CODEC_ETRUNCATED, /* unexpected end of input */
	ST_CODEC_ECHECKSUM,  /* checksum mismatch */
	ST_CODEC_ECORRUPT,   /* corrupt input */
	ST_CODEC_EDICT,      /* unsupported dictionary (zstd dictionary id) */
	ST_CODEC_EWINDOW,    /* unsupported window size (zstd window > 2^27) */
	ST_CODEC_EDICTSIZE,  /* unsupported dictionary size (xz LZMA2 > 2^30) */
	ST_CODEC_EFILTER,    /* unsupported filter (xz filter id) */
	ST_CODEC_ECHECK,     /* unsupported check (xz check id) */
	ST_CODEC_ESYSTEM,    /* the environment failed (libcrypto for SHA-256): st_errmsg() */
} st_codec_error;

const char *st_codec_strerror(st_codec_error e);

typedef struct st_codec_state st_codec_state;

typedef struct {
	const uint8_t *next_in;
	size_t avail_in;
	uint8_t *next_out;
	size_t avail_out;
	bool in_end;            /* caller: no input follows next_in[0..avail_in) */
	uint64_t total_in;      /* bytes consumed so far */
	uint64_t total_out;     /* bytes produced so far */
	uint64_t member_start;  /* ST_CODEC_MEMBER_END: span [start, end) */
	uint64_t member_end;
	st_codec_error error;   /* with ST_CODEC_ERROR */
	st_codec_state *state;
} st_codec;

void st_codec_init(st_codec *c, st_codec_format f);
st_codec_status st_codec_decode(st_codec *c);
void st_codec_end(st_codec *c);

/* ---- checksums (src/codec_check.c) ----
 * Running values: start from 0 and feed the previous result back in. */
uint32_t st_crc32(uint32_t crc, const void *p, size_t n);   /* IEEE 802.3, reflected (gzip, xz, zip) */
uint64_t st_crc64(uint64_t crc, const void *p, size_t n);   /* ECMA-182, reflected (xz) */
uint32_t st_crc32_bzip2(uint32_t crc, const void *p, size_t n); /* MSB-first CRC-32 (bzip2) */

typedef struct {
	uint64_t v[4];
	uint64_t total;
	uint8_t mem[32];
	uint32_t memsize;
	uint64_t seed;
} st_xxh64_state;

void st_xxh64_init(st_xxh64_state *h, uint64_t seed);
void st_xxh64_update(st_xxh64_state *h, const void *p, size_t n);
uint64_t st_xxh64_digest(const st_xxh64_state *h);
uint64_t st_xxh64(const void *p, size_t n, uint64_t seed);

#endif
