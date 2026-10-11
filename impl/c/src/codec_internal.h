/* codec_internal.h - the frame shared by the decoders in src/codec_*.c.
 *
 * Each decoder embeds st_codec_state as its first member and provides a
 * step function. st_codec_decode (src/codec_common.c) drives it:
 *
 *   - Output: a step publishes decoded bytes by pointing s->pend/pend_n at
 *     its own buffer; the driver copies them to the caller and calls the
 *     step again only once pend_n is 0, so the region stays untouched
 *     until delivered.
 *   - Errors: a step sets s->err and returns STEP_MORE; the driver reports
 *     ST_CODEC_ERROR after the pending output was delivered.
 *   - Input: a step returns STEP_INPUT only after consuming every
 *     available byte (partial units go into a codec_acc). With c->in_end
 *     set the driver turns STEP_INPUT into "unexpected end of input"; a
 *     step at a clean boundary with no input left and in_end returns
 *     STEP_DONE instead.
 *   - STEP_MEMBER: gzip member end; the step has set c->member_start/end.
 */
#ifndef STING_CODEC_INTERNAL_H
#define STING_CODEC_INTERNAL_H

#include <string.h>

#include "sting/base.h"
#include "sting/codec.h"

enum { STEP_MORE, STEP_INPUT, STEP_MEMBER, STEP_DONE };

struct st_codec_state {
	int (*step)(st_codec *c, st_codec_state *s);
	void (*free)(st_codec_state *s);
	const uint8_t *pend;
	size_t pend_n;
	size_t in_mark; /* c->avail_in when the current step started */
	st_codec_error err;
	bool done;
	bool member;
	bool need_input;
};

/* Input bytes consumed so far, counting the current step's progress. */
static inline uint64_t codec_inpos(const st_codec *c)
{
	return c->total_in + (c->state->in_mark - c->avail_in);
}

/* Accumulator for fixed-size units that straddle input chunks. */
typedef struct {
	uint8_t *p;
	size_t n, cap;
} codec_acc;

/* Makes the next `need` input bytes contiguous and consumes them. Returns a
 * pointer valid until the next codec_gather on `a` or the return to the
 * caller of st_codec_decode, or NULL after buffering every available byte
 * (the step then returns STEP_INPUT). */
const uint8_t *codec_gather(st_codec *c, codec_acc *a, size_t need);
void codec_acc_free(codec_acc *a);

/* Byte-wise magic check: compares input bytes against magic[*k..n) as they
 * arrive, consuming them. 1 = all matched, 0 = input exhausted while
 * matching (STEP_INPUT), -1 = mismatch (the byte is not consumed). */
int codec_magic(st_codec *c, size_t *k, const uint8_t *magic, size_t n);

/* Constructors, one per format; each returns its state with step/free set. */
st_codec_state *codec_gzip_new(void);
st_codec_state *codec_zstd_new(void);
st_codec_state *codec_xz_new(void);
st_codec_state *codec_bzip2_new(void);

/* SHA-256 (xz check): st_sha256_new & co. in sting/http.h (src/tls.c). */

/* Unaligned little-endian loads (the build targets little-endian hosts). */
static inline uint16_t codec_le16(const uint8_t *p)
{
	uint16_t v;
	memcpy(&v, p, 2);
	return v;
}
static inline uint32_t codec_le32(const uint8_t *p)
{
	uint32_t v;
	memcpy(&v, p, 4);
	return v;
}
static inline uint64_t codec_le64(const uint8_t *p)
{
	uint64_t v;
	memcpy(&v, p, 8);
	return v;
}

#endif
