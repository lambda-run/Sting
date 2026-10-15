/* codec_xz.c - the xz decoder (xz file format 1.2: streams, blocks, index,
 * stream padding and concatenation) with LZMA2, Delta and every BCJ filter
 * (x86, PowerPC, IA-64, ARM, ARM-Thumb, SPARC, ARM64, RISC-V) and the
 * checks None, CRC32, CRC64 and SHA-256. The LZMA/LZMA2 logic and the
 * filters follow liblzma (lzma/lzma_decoder.c, lzma/lzma2_decoder.c,
 * simple/\*.c, delta/delta_decoder.c); error ordering and output
 * granularity follow the env design's xz rules, which the Go build shares.
 *
 * Data flow per block: every LZMA2 chunk is read whole (header, then its
 * compressed bytes into `cin`, or straight into the dictionary for an
 * uncompressed chunk) and decoded in one non-resumable pass into the
 * dictionary. Only a chunk that decoded cleanly and keeps the block within
 * its declared sizes is released: copied through the filter chain (each
 * BCJ stage holds back the < 16 bytes its function could not convert yet)
 * into the check and out via s->pend.
 *
 * Dictionary: one buffer holding a 16-byte prefix and segments of history.
 * A chunk is always decoded into contiguous space: when the next chunk
 * would pass `lim` (dictionary size + 2 MiB + margin) the write position
 * wraps to the buffer start (keeping position congruent mod 16, which the
 * LZMA position bits need) and the previous segment, which is longer than
 * the dictionary size, keeps serving as history through `old_end`. The
 * buffer grows with the data and never exceeds dictionary + 2 MiB + 256.
 */
#include <stdlib.h>

#include "codec_internal.h"
#include "sting/http.h"

enum {
	CHUNK_MAX = 1 << 21,      /* LZMA2 chunk: uncompressed bytes */
	PACKED_MAX = 1 << 16,     /* LZMA2 chunk: compressed bytes */
	IN_PAD = 64,              /* > bytes one LZMA symbol can read */
	DICT_PREFIX = 16,         /* buf[seg - 1] holds the previous byte */
	DICT_MARGIN = 128,        /* old segment exceeds the dictionary by this */
	DICT_SLACK = 64,          /* match copies may overrun by 7 bytes */
	WORK_HEAD = 64,           /* room for 3 BCJ tails in front of a chunk */
	MAX_FILTERS = 4,
};

enum {
	X_MAGIC,
	X_SFLAGS,
	X_BHSIZE,
	X_BHDR,
	X_CTRL,
	X_CHDR,
	X_CDATA,
	X_BFLUSH,
	X_BSIZES,
	X_BPAD,
	X_CHECK,
	X_INDEX,
	X_INDEX_CRC,
	X_FOOTER,
	X_SPAD,
};

enum { I_COUNT, I_UNPADDED, I_UNCOMP, I_PAD };

enum {
	F_DELTA = 0x03,
	F_X86 = 0x04,
	F_POWERPC = 0x05,
	F_IA64 = 0x06,
	F_ARM = 0x07,
	F_ARMTHUMB = 0x08,
	F_SPARC = 0x09,
	F_ARM64 = 0x0A,
	F_RISCV = 0x0B,
	F_LZMA2 = 0x21,
};

static const uint8_t xz_magic[6] = {0xFD, '7', 'z', 'X', 'Z', 0x00};

/* ---- LZMA probabilities and state ---- */

typedef uint16_t prob;

#define PROB_INIT 1024

typedef struct {
	prob choice, choice2;
	prob low[16][8];
	prob mid[16][8];
	prob high[256];
} lz_len;

typedef struct {
	prob is_match[12][16];
	prob is_rep[12], is_rep0[12], is_rep1[12], is_rep2[12];
	prob is_rep0_long[12][16];
	prob dist_slot[4][64];
	prob dist_special[128 - 14];
	prob dist_align[16];
	lz_len match_len, rep_len;
	prob literal[16][0x300];
} lz_probs;

typedef struct {
	lz_probs p;
	uint32_t state, rep0, rep1, rep2, rep3;
	unsigned lc, lp, pb;
} lzma_dec;

/* One non-LZMA2 filter of the chain. */
typedef struct {
	uint8_t id;
	uint32_t pos;                 /* BCJ now_pos */
	uint32_t prev_mask, prev_pos; /* x86 */
	uint8_t tail[16];             /* bytes the BCJ function held back */
	size_t ntail;
	unsigned dist;                /* Delta */
	uint8_t dpos;
	uint8_t hist[256];
} xz_filter;

typedef struct {
	uint64_t unpadded, uncomp;
} xz_rec;

typedef struct {
	st_codec_state base;
	int st;
	codec_acc acc;
	size_t mk;

	/* stream */
	uint8_t sflags[2];
	unsigned check;
	size_t check_size;
	xz_rec *recs;
	size_t nrecs, recs_cap;

	/* block */
	uint8_t hdr[1024];
	size_t hsize;
	bool has_comp, has_uncomp;
	uint64_t hcomp, huncomp, comp, uncomp;
	size_t nf;                    /* non-LZMA2 filters */
	xz_filter f[MAX_FILTERS - 1];
	uint32_t crc32;
	uint64_t crc64;
	st_sha256_ctx *sha;
	size_t pad;

	/* LZMA2 */
	bool need_dict_reset, need_props, dict_reset;
	uint8_t ctrl;
	size_t cu, cp, cfill;
	uint8_t *cin;
	lzma_dec lz;

	/* dictionary */
	uint8_t *dict;
	size_t alloc, lim, dpos, seg, old_end;
	uint64_t total;
	size_t dsize;

	uint8_t *work;

	/* index */
	int ifield;
	uint64_t vli, ivalue;
	unsigned vlin;
	uint64_t irec, isize;
	uint32_t icrc;

	uint64_t spad;
} xz_state;

static int fail(xz_state *x, st_codec_error e)
{
	x->base.err = e;
	return STEP_MORE;
}

/* ---- LZMA decoding (one whole LZMA2 chunk per call) ---- */

#define RC_NORM() \
	do { \
		if (range < (1u << 24)) { \
			range <<= 8; \
			code = (code << 8) | *in++; \
		} \
	} while (0)

#define IF_BIT0(pp) \
	ttt = *(pp); \
	RC_NORM(); \
	bound = (range >> 11) * ttt; \
	if (code < bound)

#define UPDATE0(pp) \
	do { \
		range = bound; \
		*(pp) = (prob)(ttt + ((2048 - ttt) >> 5)); \
	} while (0)

#define UPDATE1(pp) \
	do { \
		range -= bound; \
		code -= bound; \
		*(pp) = (prob)(ttt - (ttt >> 5)); \
	} while (0)

/* Plain bit tree of `n` bits: probs[1 .. 2^n); result in `out`. */
#define TREE(probs, n, out) \
	do { \
		uint32_t s_ = 1; \
		do { \
			prob *q_ = (probs) + s_; \
			IF_BIT0(q_) { \
				UPDATE0(q_); \
				s_ <<= 1; \
			} else { \
				UPDATE1(q_); \
				s_ = (s_ << 1) | 1; \
			} \
		} while (s_ < (1u << (n))); \
		(out) = s_ - (1u << (n)); \
	} while (0)

#define LEN(L, ps, out) \
	do { \
		prob *c_ = &(L)->choice; \
		IF_BIT0(c_) { \
			UPDATE0(c_); \
			TREE((L)->low[ps], 3, out); \
			(out) += 2; \
		} else { \
			UPDATE1(c_); \
			c_ = &(L)->choice2; \
			IF_BIT0(c_) { \
				UPDATE0(c_); \
				TREE((L)->mid[ps], 3, out); \
				(out) += 2 + 8; \
			} else { \
				UPDATE1(c_); \
				TREE((L)->high, 8, out); \
				(out) += 2 + 16; \
			} \
		} \
	} while (0)

static void lzma_reset_state(lzma_dec *z)
{
	z->state = 0;
	z->rep0 = z->rep1 = z->rep2 = z->rep3 = 0;
	prob *p = (prob *)&z->p;
	size_t n = offsetof(lz_probs, literal) / sizeof(prob) + (0x300u << (z->lc + z->lp));
	for (size_t i = 0; i < n; i++)
		p[i] = PROB_INIT;
}

/* Decodes one LZMA chunk of `u` bytes from in[0 .. packed) (followed by
 * IN_PAD readable bytes) into x->dict at x->dpos. True iff exactly
 * `packed` bytes were used, the range decoder ended with code 0, and every
 * distance and length was valid. */
static bool lzma_chunk(xz_state *x, const uint8_t *in, size_t packed, size_t u)
{
	lzma_dec *z = &x->lz;
	lz_probs *P = &z->p;
	uint8_t *const buf = x->dict;
	const uint8_t *const in_end = in + packed;
	size_t dpos = x->dpos;
	const size_t dend = dpos + u, seg = x->seg, old_end = x->old_end;
	const size_t dmax = x->dsize;
	/* dpos - hbase = bytes of history available (before the cap). */
	const size_t hbase = dpos - (size_t)(x->total < dmax ? x->total : dmax);
	const uint32_t pbm = (1u << z->pb) - 1, lpm = (1u << z->lp) - 1;
	const unsigned lcs = 8 - z->lc;
	uint32_t state = z->state, rep0 = z->rep0, rep1 = z->rep1, rep2 = z->rep2, rep3 = z->rep3;
	uint32_t range, code, bound, ttt;

	if (in[0] != 0)
		return false;
	code = (uint32_t)in[1] << 24 | (uint32_t)in[2] << 16 | (uint32_t)in[3] << 8 | in[4];
	range = 0xFFFFFFFFu;
	in += 5;

	while (dpos < dend) {
		if (in > in_end)
			return false;
		const uint32_t ps = (uint32_t)dpos & pbm;
		prob *pr = &P->is_match[state][ps];
		IF_BIT0(pr) {
			UPDATE0(pr);
			prob *lit = P->literal[((((uint32_t)dpos & lpm) << 8) + buf[dpos - 1]) >> lcs];
			uint32_t sym = 1;
			if (state < 7) {
				state = state < 4 ? 0 : state - 3;
				do {
					pr = lit + sym;
					IF_BIT0(pr) {
						UPDATE0(pr);
						sym <<= 1;
					} else {
						UPDATE1(pr);
						sym = (sym << 1) | 1;
					}
				} while (sym < 0x100);
			} else {
				state = state < 10 ? state - 3 : state - 6;
				size_t o = dpos - seg;
				uint32_t mb = rep0 < o ? buf[dpos - rep0 - 1] : buf[old_end - (rep0 + 1 - o)];
				uint32_t offs = 0x100;
				do {
					mb <<= 1;
					uint32_t bit = mb & offs;
					pr = lit + offs + bit + sym;
					IF_BIT0(pr) {
						UPDATE0(pr);
						sym <<= 1;
						offs &= ~bit;
					} else {
						UPDATE1(pr);
						sym = (sym << 1) | 1;
						offs &= bit;
					}
				} while (sym < 0x100);
			}
			buf[dpos++] = (uint8_t)sym;
			continue;
		}
		UPDATE1(pr);

		uint32_t len;
		pr = &P->is_rep[state];
		IF_BIT0(pr) {
			/* simple match */
			UPDATE0(pr);
			state = state < 7 ? 7 : 10;
			rep3 = rep2;
			rep2 = rep1;
			rep1 = rep0;
			LEN(&P->match_len, ps, len);
			uint32_t slot;
			TREE(P->dist_slot[len < 6 ? len - 2 : 3], 6, slot);
			if (slot < 4) {
				rep0 = slot;
			} else {
				uint32_t nb = (slot >> 1) - 1;
				rep0 = (2 | (slot & 1)) << nb;
				if (slot < 14) {
					const uint32_t base = rep0 - slot - 1;
					uint32_t m = 1;
					for (uint32_t i = 0; i < nb; i++) {
						pr = P->dist_special + (uint32_t)(base + m);
						IF_BIT0(pr) {
							UPDATE0(pr);
							m <<= 1;
						} else {
							UPDATE1(pr);
							m = (m << 1) | 1;
							rep0 += 1u << i;
						}
					}
				} else {
					uint32_t d = 0;
					nb -= 4;
					do {
						RC_NORM();
						range >>= 1;
						code -= range;
						uint32_t t = 0u - (code >> 31);
						code += range & t;
						d = (d << 1) + (t + 1);
					} while (--nb);
					rep0 += d << 4;
					uint32_t m = 1;
					for (uint32_t i = 0; i < 4; i++) {
						pr = P->dist_align + m;
						IF_BIT0(pr) {
							UPDATE0(pr);
							m <<= 1;
						} else {
							UPDATE1(pr);
							m = (m << 1) | 1;
							rep0 += 1u << i;
						}
					}
				}
			}
			if (rep0 >= dmax || rep0 >= dpos - hbase)
				return false;
		} else {
			UPDATE1(pr);
			if (dpos == hbase)
				return false;
			pr = &P->is_rep0[state];
			IF_BIT0(pr) {
				UPDATE0(pr);
				pr = &P->is_rep0_long[state][ps];
				IF_BIT0(pr) {
					UPDATE0(pr);
					state = state < 7 ? 9 : 11;
					size_t o = dpos - seg;
					buf[dpos] = rep0 < o ? buf[dpos - rep0 - 1] : buf[old_end - (rep0 + 1 - o)];
					dpos++;
					continue;
				}
				UPDATE1(pr);
			} else {
				UPDATE1(pr);
				uint32_t d;
				pr = &P->is_rep1[state];
				IF_BIT0(pr) {
					UPDATE0(pr);
					d = rep1;
				} else {
					UPDATE1(pr);
					pr = &P->is_rep2[state];
					IF_BIT0(pr) {
						UPDATE0(pr);
						d = rep2;
					} else {
						UPDATE1(pr);
						d = rep3;
						rep3 = rep2;
					}
					rep2 = rep1;
				}
				rep1 = rep0;
				rep0 = d;
			}
			state = state < 7 ? 8 : 11;
			LEN(&P->rep_len, ps, len);
		}

		/* copy len bytes from distance rep0 + 1 */
		if (len > dend - dpos)
			return false;
		uint8_t *d = buf + dpos;
		const size_t o = dpos - seg;
		dpos += len;
		if (rep0 < o) {
			const uint8_t *s = d - rep0 - 1;
			if (rep0 >= 7) {
				for (size_t k = 0; k < len; k += 8)
					memcpy(d + k, s + k, 8);
			} else if (rep0 == 0) {
				memset(d, *s, len);
			} else {
				do
					*d++ = *s++;
				while (--len);
			}
		} else {
			const uint8_t *s = buf + old_end - (rep0 + 1 - o);
			const uint8_t *se = buf + old_end;
			do {
				*d++ = *s++;
				if (s == se)
					s = buf + seg;
			} while (--len);
		}
	}
	RC_NORM();
	if (code != 0 || in != in_end)
		return false;
	z->state = state;
	z->rep0 = rep0;
	z->rep1 = rep1;
	z->rep2 = rep2;
	z->rep3 = rep3;
	return true;
}

/* ---- dictionary ---- */

/* Makes room for a chunk of u bytes at x->dpos (contiguous). */
static void dict_prepare(xz_state *x, size_t u)
{
	if (x->dict_reset) {
		x->dpos = x->seg = DICT_PREFIX;
		x->old_end = 0;
		x->total = 0;
	} else if (x->dpos + u > x->lim) {
		size_t seg = DICT_PREFIX + (x->dpos & 15);
		x->dict[seg - 1] = x->dict[x->dpos - 1];
		x->old_end = x->dpos;
		x->dpos = x->seg = seg;
	}
	size_t need = x->dpos + u + DICT_SLACK;
	if (need > x->alloc) {
		size_t n = x->alloc ? x->alloc * 2 : 1 << 16;
		if (n > x->lim + DICT_SLACK)
			n = x->lim + DICT_SLACK;
		if (n < need)
			n = need;
		x->dict = st_xrealloc(x->dict, n);
		x->alloc = n;
	}
	if (x->dict_reset) {
		x->dict[DICT_PREFIX - 1] = 0;
		x->dict_reset = false;
	}
}

/* ---- BCJ filters (liblzma simple/\*.c, decoder direction) ---- */

static inline uint32_t rd32le(const uint8_t *p)
{
	return codec_le32(p);
}

static inline void wr32le(uint8_t *p, uint32_t v)
{
	memcpy(p, &v, 4);
}

static inline uint32_t rd32be(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static size_t bcj_x86(xz_filter *f, uint32_t now_pos, uint8_t *buffer, size_t size)
{
	static const uint32_t MASK_TO_BIT_NUMBER[5] = {0, 1, 2, 2, 3};
#define TEST86(b) ((b) == 0 || (b) == 0xFF)
	uint32_t prev_mask = f->prev_mask;
	uint32_t prev_pos = f->prev_pos;
	if (size < 5)
		return 0;
	if (now_pos - prev_pos > 5)
		prev_pos = now_pos - 5;
	const size_t limit = size - 5;
	size_t i = 0;
	while (i <= limit) {
		uint8_t b = buffer[i];
		if (b != 0xE8 && b != 0xE9) {
			++i;
			continue;
		}
		const uint32_t offset = now_pos + (uint32_t)i - prev_pos;
		prev_pos = now_pos + (uint32_t)i;
		if (offset > 5) {
			prev_mask = 0;
		} else {
			for (uint32_t k = 0; k < offset; ++k) {
				prev_mask &= 0x77;
				prev_mask <<= 1;
			}
		}
		b = buffer[i + 4];
		if (TEST86(b) && (prev_mask >> 1) <= 4 && (prev_mask >> 1) != 3) {
			uint32_t src = (uint32_t)b << 24 | (uint32_t)buffer[i + 3] << 16
				| (uint32_t)buffer[i + 2] << 8 | buffer[i + 1];
			uint32_t dest;
			for (;;) {
				dest = src - (now_pos + (uint32_t)i + 5);
				if (prev_mask == 0)
					break;
				const uint32_t k = MASK_TO_BIT_NUMBER[prev_mask >> 1];
				b = (uint8_t)(dest >> (24 - k * 8));
				if (!TEST86(b))
					break;
				src = dest ^ ((1u << (32 - k * 8)) - 1);
			}
			buffer[i + 4] = (uint8_t)(~(((dest >> 24) & 1) - 1));
			buffer[i + 3] = (uint8_t)(dest >> 16);
			buffer[i + 2] = (uint8_t)(dest >> 8);
			buffer[i + 1] = (uint8_t)dest;
			i += 5;
			prev_mask = 0;
		} else {
			++i;
			prev_mask |= 1;
			if (TEST86(b))
				prev_mask |= 0x10;
		}
	}
#undef TEST86
	f->prev_mask = prev_mask;
	f->prev_pos = prev_pos;
	return i;
}

static size_t bcj_powerpc(uint32_t now_pos, uint8_t *buffer, size_t size)
{
	size &= ~(size_t)3;
	size_t i;
	for (i = 0; i < size; i += 4) {
		if ((buffer[i] >> 2) == 0x12 && (buffer[i + 3] & 3) == 1) {
			const uint32_t src = ((uint32_t)buffer[i] & 3) << 24
				| (uint32_t)buffer[i + 1] << 16
				| (uint32_t)buffer[i + 2] << 8
				| ((uint32_t)buffer[i + 3] & ~3u);
			uint32_t dest = src - (now_pos + (uint32_t)i);
			buffer[i] = (uint8_t)(0x48 | ((dest >> 24) & 0x03));
			buffer[i + 1] = (uint8_t)(dest >> 16);
			buffer[i + 2] = (uint8_t)(dest >> 8);
			buffer[i + 3] &= 0x03;
			buffer[i + 3] |= (uint8_t)dest;
		}
	}
	return i;
}

static size_t bcj_ia64(uint32_t now_pos, uint8_t *buffer, size_t size)
{
	static const uint32_t BRANCH_TABLE[32] = {
		0, 0, 0, 0, 0, 0, 0, 0,
		0, 0, 0, 0, 0, 0, 0, 0,
		4, 4, 6, 6, 0, 0, 7, 7,
		4, 4, 0, 0, 4, 4, 0, 0,
	};
	size &= ~(size_t)15;
	size_t i;
	for (i = 0; i < size; i += 16) {
		const uint32_t mask = BRANCH_TABLE[buffer[i] & 0x1F];
		uint32_t bit_pos = 5;
		for (size_t slot = 0; slot < 3; ++slot, bit_pos += 41) {
			if (((mask >> slot) & 1) == 0)
				continue;
			const size_t byte_pos = bit_pos >> 3;
			const uint32_t bit_res = bit_pos & 7;
			uint64_t instruction = 0;
			for (size_t j = 0; j < 6; ++j)
				instruction += (uint64_t)buffer[i + j + byte_pos] << (8 * j);
			uint64_t inst_norm = instruction >> bit_res;
			if (((inst_norm >> 37) & 0xF) == 0x5 && ((inst_norm >> 9) & 0x7) == 0) {
				uint32_t src = (uint32_t)((inst_norm >> 13) & 0xFFFFF);
				src |= ((inst_norm >> 36) & 1) << 20;
				src <<= 4;
				uint32_t dest = src - (now_pos + (uint32_t)i);
				dest >>= 4;
				inst_norm &= ~((uint64_t)0x8FFFFF << 13);
				inst_norm |= (uint64_t)(dest & 0xFFFFF) << 13;
				inst_norm |= (uint64_t)(dest & 0x100000) << (36 - 20);
				instruction &= (1u << bit_res) - 1;
				instruction |= inst_norm << bit_res;
				for (size_t j = 0; j < 6; j++)
					buffer[i + j + byte_pos] = (uint8_t)(instruction >> (8 * j));
			}
		}
	}
	return i;
}

static size_t bcj_arm(uint32_t now_pos, uint8_t *buffer, size_t size)
{
	size &= ~(size_t)3;
	size_t i;
	for (i = 0; i < size; i += 4) {
		if (buffer[i + 3] == 0xEB) {
			uint32_t src = (uint32_t)buffer[i + 2] << 16 | (uint32_t)buffer[i + 1] << 8
				| buffer[i];
			src <<= 2;
			uint32_t dest = src - (now_pos + (uint32_t)i + 8);
			dest >>= 2;
			buffer[i + 2] = (uint8_t)(dest >> 16);
			buffer[i + 1] = (uint8_t)(dest >> 8);
			buffer[i] = (uint8_t)dest;
		}
	}
	return i;
}

static size_t bcj_armthumb(uint32_t now_pos, uint8_t *buffer, size_t size)
{
	if (size < 4)
		return 0;
	size -= 4;
	size_t i;
	for (i = 0; i <= size; i += 2) {
		if ((buffer[i + 1] & 0xF8) == 0xF0 && (buffer[i + 3] & 0xF8) == 0xF8) {
			uint32_t src = ((uint32_t)buffer[i + 1] & 7) << 19
				| (uint32_t)buffer[i] << 11
				| ((uint32_t)buffer[i + 3] & 7) << 8
				| buffer[i + 2];
			src <<= 1;
			uint32_t dest = src - (now_pos + (uint32_t)i + 4);
			dest >>= 1;
			buffer[i + 1] = (uint8_t)(0xF0 | ((dest >> 19) & 0x7));
			buffer[i] = (uint8_t)(dest >> 11);
			buffer[i + 3] = (uint8_t)(0xF8 | ((dest >> 8) & 0x7));
			buffer[i + 2] = (uint8_t)dest;
			i += 2;
		}
	}
	return i;
}

static size_t bcj_sparc(uint32_t now_pos, uint8_t *buffer, size_t size)
{
	size &= ~(size_t)3;
	size_t i;
	for (i = 0; i < size; i += 4) {
		if ((buffer[i] == 0x40 && (buffer[i + 1] & 0xC0) == 0x00)
				|| (buffer[i] == 0x7F && (buffer[i + 1] & 0xC0) == 0xC0)) {
			uint32_t src = rd32be(buffer + i);
			src <<= 2;
			uint32_t dest = src - (now_pos + (uint32_t)i);
			dest >>= 2;
			dest = (((0 - ((dest >> 22) & 1)) << 22) & 0x3FFFFFFF)
				| (dest & 0x3FFFFF) | 0x40000000;
			buffer[i] = (uint8_t)(dest >> 24);
			buffer[i + 1] = (uint8_t)(dest >> 16);
			buffer[i + 2] = (uint8_t)(dest >> 8);
			buffer[i + 3] = (uint8_t)dest;
		}
	}
	return i;
}

static size_t bcj_arm64(uint32_t now_pos, uint8_t *buffer, size_t size)
{
	size &= ~(size_t)3;
	size_t i;
	for (i = 0; i < size; i += 4) {
		uint32_t pc = (uint32_t)(now_pos + i);
		uint32_t instr = rd32le(buffer + i);
		if ((instr >> 26) == 0x25) {
			const uint32_t src = instr;
			instr = 0x94000000;
			pc >>= 2;
			pc = 0u - pc;
			instr |= (src + pc) & 0x03FFFFFF;
			wr32le(buffer + i, instr);
		} else if ((instr & 0x9F000000) == 0x90000000) {
			const uint32_t src = ((instr >> 29) & 3) | ((instr >> 3) & 0x001FFFFC);
			if ((src + 0x00020000) & 0x001C0000)
				continue;
			instr &= 0x9000001F;
			pc >>= 12;
			pc = 0u - pc;
			const uint32_t dest = src + pc;
			instr |= (dest & 3) << 29;
			instr |= (dest & 0x0003FFFC) << 3;
			instr |= (0u - (dest & 0x00020000)) & 0x00E00000;
			wr32le(buffer + i, instr);
		}
	}
	return i;
}

static size_t bcj_riscv(uint32_t now_pos, uint8_t *buffer, size_t size)
{
	if (size < 8)
		return 0;
	size -= 8;
	size_t i;
	for (i = 0; i <= size; i += 2) {
		uint32_t inst = buffer[i];
		if (inst == 0xEF) {
			const uint32_t b1 = buffer[i + 1];
			if ((b1 & 0x0D) != 0)
				continue;
			const uint32_t b2 = buffer[i + 2];
			const uint32_t b3 = buffer[i + 3];
			const uint32_t pc = now_pos + (uint32_t)i;
			uint32_t addr = ((b1 & 0xF0) << 13) | (b2 << 9) | (b3 << 1);
			addr -= pc;
			buffer[i + 1] = (uint8_t)((b1 & 0x0F) | ((addr >> 8) & 0xF0));
			buffer[i + 2] = (uint8_t)(((addr >> 16) & 0x0F) | ((addr >> 7) & 0x10)
				| ((addr << 4) & 0xE0));
			buffer[i + 3] = (uint8_t)(((addr >> 4) & 0x7F) | ((addr >> 13) & 0x80));
			i += 4 - 2;
		} else if ((inst & 0x7F) == 0x17) {
			uint32_t inst2;
			inst |= (uint32_t)buffer[i + 1] << 8;
			inst |= (uint32_t)buffer[i + 2] << 16;
			inst |= (uint32_t)buffer[i + 3] << 24;
			if (inst & 0xE80) {
				inst2 = rd32le(buffer + i + 4);
				if (((inst << 8) ^ (inst2 - 3)) & 0xF8003) {
					i += 6 - 2;
					continue;
				}
				uint32_t addr = inst & 0xFFFFF000;
				addr += inst2 >> 20;
				inst = 0x17 | (2 << 7) | (inst2 << 12);
				inst2 = addr;
			} else {
				const uint32_t inst2_rs1 = inst >> 27;
				if ((uint32_t)((inst - 0x3117) << 18) >= (inst2_rs1 & 0x1D)) {
					i += 4 - 2;
					continue;
				}
				uint32_t addr = rd32be(buffer + i + 4);
				addr -= now_pos + (uint32_t)i;
				inst2 = (inst >> 12) | (addr << 20);
				inst = 0x17 | (inst2_rs1 << 7) | ((addr + 0x800) & 0xFFFFF000);
			}
			wr32le(buffer + i, inst);
			wr32le(buffer + i + 4, inst2);
			i += 8 - 2;
		}
	}
	return i;
}

static size_t bcj_run(xz_filter *f, uint8_t *p, size_t n)
{
	switch (f->id) {
	case F_X86: return bcj_x86(f, f->pos, p, n);
	case F_POWERPC: return bcj_powerpc(f->pos, p, n);
	case F_IA64: return bcj_ia64(f->pos, p, n);
	case F_ARM: return bcj_arm(f->pos, p, n);
	case F_ARMTHUMB: return bcj_armthumb(f->pos, p, n);
	case F_SPARC: return bcj_sparc(f->pos, p, n);
	case F_ARM64: return bcj_arm64(f->pos, p, n);
	default: return bcj_riscv(f->pos, p, n);
	}
}

static void delta_run(xz_filter *f, uint8_t *p, size_t n)
{
	const unsigned dist = f->dist;
	uint8_t pos = f->dpos;
	for (size_t i = 0; i < n; i++) {
		p[i] = (uint8_t)(p[i] + f->hist[(uint8_t)(dist + pos)]);
		f->hist[pos--] = p[i];
	}
	f->dpos = pos;
}

/* ---- output: filter chain, check, publish ---- */

static void check_update(xz_state *x, const uint8_t *p, size_t n)
{
	switch (x->check) {
	case 0x01: x->crc32 = st_crc32(x->crc32, p, n); break;
	case 0x04: x->crc64 = st_crc64(x->crc64, p, n); break;
	case 0x0A: st_sha256_update(x->sha, p, n); break;
	}
}

/* Runs n bytes (already at work + WORK_HEAD) through the chain from
 * filter nf-1 down to 0 and publishes the result. At the end of the LZMA2
 * data (`end`) every stage also emits the bytes it held back. */
static void chain_out(xz_state *x, size_t n, bool end)
{
	uint8_t *p = x->work + WORK_HEAD;
	for (size_t k = x->nf; k-- > 0;) {
		xz_filter *f = &x->f[k];
		if (f->id == F_DELTA) {
			delta_run(f, p, n);
			continue;
		}
		p -= f->ntail;
		memcpy(p, f->tail, f->ntail);
		n += f->ntail;
		size_t done = n ? bcj_run(f, p, n) : 0;
		f->pos += (uint32_t)done;
		if (end) {
			f->ntail = 0;
		} else {
			f->ntail = n - done;
			memcpy(f->tail, p + done, f->ntail);
			n = done;
		}
	}
	check_update(x, p, n);
	x->base.pend = p;
	x->base.pend_n = n;
}

static void release(xz_state *x, const uint8_t *p, size_t n)
{
	if (!x->nf) {
		check_update(x, p, n);
		x->base.pend = p;
		x->base.pend_n = n;
		return;
	}
	memcpy(x->work + WORK_HEAD, p, n);
	chain_out(x, n, false);
}

/* ---- headers ---- */

static int hdr_vli(const uint8_t *h, size_t *off, size_t end, uint64_t *out)
{
	uint64_t v = 0;
	for (unsigned i = 0; i < 9; i++) {
		if (*off >= end)
			return -1;
		uint8_t b = h[(*off)++];
		v |= (uint64_t)(b & 0x7F) << (7 * i);
		if (!(b & 0x80)) {
			if (b == 0 && i > 0)
				return -1;
			*out = v;
			return 0;
		}
	}
	return -1;
}

/* 1 = value complete in x->vli, 0 = more bytes, -1 = invalid. */
static int vli_push(xz_state *x, uint8_t b)
{
	x->vli |= (uint64_t)(b & 0x7F) << (7 * x->vlin);
	x->vlin++;
	if (b & 0x80)
		return x->vlin == 9 ? -1 : 0;
	if (b == 0 && x->vlin > 1)
		return -1;
	return 1;
}

static size_t check_size_of(unsigned id)
{
	switch (id) {
	case 0x01: return 4;
	case 0x04: return 8;
	case 0x0A: return 32;
	default: return 0;
	}
}

/* Parses x->hdr[0 .. hsize) (CRC already verified) and sets up the block. */
static st_codec_error block_header(xz_state *x)
{
	const uint8_t *h = x->hdr;
	const uint8_t flags = h[1];
	const size_t end = x->hsize - 4;
	size_t off = 2;
	if (flags & 0x3C)
		return ST_CODEC_ECORRUPT;
	x->has_comp = flags & 0x40;
	x->has_uncomp = flags & 0x80;
	if (x->has_comp) {
		if (hdr_vli(h, &off, end, &x->hcomp) < 0 || x->hcomp == 0)
			return ST_CODEC_ECORRUPT;
		if (x->hsize + x->hcomp + x->check_size > (UINT64_C(1) << 63) - 4)
			return ST_CODEC_ECORRUPT;
	}
	if (x->has_uncomp && hdr_vli(h, &off, end, &x->huncomp) < 0)
		return ST_CODEC_ECORRUPT;
	const size_t nfilters = (size_t)(flags & 3) + 1;
	uint8_t ids[MAX_FILTERS];
	size_t dict_byte = 0;
	for (size_t i = 0; i < nfilters; i++) {
		uint64_t id, psize;
		if (hdr_vli(h, &off, end, &id) < 0)
			return ST_CODEC_ECORRUPT;
		if (id != F_LZMA2 && (id < F_DELTA || id > F_RISCV))
			return ST_CODEC_EFILTER;
		if (hdr_vli(h, &off, end, &psize) < 0 || psize > end - off)
			return ST_CODEC_ECORRUPT;
		const uint8_t *pp = h + off;
		off += (size_t)psize;
		ids[i] = (uint8_t)id;
		if (id == F_LZMA2) {
			if (psize != 1 || pp[0] > 40)
				return ST_CODEC_ECORRUPT;
			if (pp[0] > 36)
				return ST_CODEC_EDICTSIZE;
			dict_byte = pp[0];
			continue;
		}
		if (i >= MAX_FILTERS - 1)
			continue; /* LZMA2 not last: rejected below */
		xz_filter *f = &x->f[i];
		memset(f, 0, offsetof(xz_filter, hist));
		f->id = (uint8_t)id;
		if (id == F_DELTA) {
			if (psize != 1)
				return ST_CODEC_ECORRUPT;
			f->dist = pp[0] + 1u;
			memset(f->hist, 0, sizeof f->hist);
			continue;
		}
		if (psize != 0 && psize != 4)
			return ST_CODEC_ECORRUPT;
		uint32_t start = psize ? codec_le32(pp) : 0;
		uint32_t align;
		switch (id) {
		case F_X86: align = 1; break;
		case F_IA64: align = 16; break;
		case F_ARMTHUMB:
		case F_RISCV: align = 2; break;
		default: align = 4; break;
		}
		if (start & (align - 1))
			return ST_CODEC_ECORRUPT;
		f->pos = start;
		f->prev_pos = (uint32_t)-5;
	}
	for (size_t i = 0; i < nfilters; i++)
		if ((ids[i] == F_LZMA2) != (i == nfilters - 1))
			return ST_CODEC_ECORRUPT;
	for (; off < end; off++)
		if (h[off])
			return ST_CODEC_ECORRUPT;

	x->nf = nfilters - 1;
	x->dsize = (size_t)(2 | (dict_byte & 1)) << (dict_byte / 2 + 11);
	x->lim = DICT_PREFIX + 16 + x->dsize + DICT_MARGIN + CHUNK_MAX;
	if (x->alloc > x->lim + DICT_SLACK) {
		x->dict = st_xrealloc(x->dict, x->lim + DICT_SLACK);
		x->alloc = x->lim + DICT_SLACK;
	}
	if (x->nf && !x->work)
		x->work = st_xmalloc(WORK_HEAD + CHUNK_MAX + 64);
	x->comp = x->uncomp = 0;
	x->need_dict_reset = x->need_props = true;
	x->dict_reset = false;
	x->crc32 = 0;
	x->crc64 = 0;
	if (x->check == 0x0A) {
		st_sha256_free(x->sha);
		x->sha = st_sha256_new();
		if (!x->sha)
			return ST_CODEC_ESYSTEM;
	}
	return ST_CODEC_OK;
}

/* ---- the step ---- */

static int xz_step(st_codec *c, st_codec_state *s)
{
	xz_state *x = (xz_state *)s;
	const uint8_t *p;
	for (;;) {
		switch (x->st) {
		case X_MAGIC: {
			int r = codec_magic(c, &x->mk, xz_magic, sizeof xz_magic);
			if (r == 0)
				return STEP_INPUT;
			if (r < 0)
				return fail(x, ST_CODEC_ECORRUPT);
			x->st = X_SFLAGS;
			break;
		}
		case X_SFLAGS:
			if (!(p = codec_gather(c, &x->acc, 6)))
				return STEP_INPUT;
			if (st_crc32(0, p, 2) != codec_le32(p + 2))
				return fail(x, ST_CODEC_ECHECKSUM);
			if (p[0] || (p[1] & 0xF0))
				return fail(x, ST_CODEC_ECORRUPT);
			x->check = p[1] & 0x0F;
			if (x->check != 0 && x->check != 1 && x->check != 4 && x->check != 10)
				return fail(x, ST_CODEC_ECHECK);
			x->check_size = check_size_of(x->check);
			x->sflags[0] = p[0];
			x->sflags[1] = p[1];
			x->nrecs = 0;
			x->st = X_BHSIZE;
			break;
		case X_BHSIZE: {
			if (!c->avail_in)
				return STEP_INPUT;
			uint8_t b = *c->next_in++;
			c->avail_in--;
			if (b == 0) {
				x->icrc = st_crc32(0, &b, 1);
				x->isize = 1;
				x->ifield = I_COUNT;
				x->vli = 0;
				x->vlin = 0;
				x->irec = 0;
				x->st = X_INDEX;
				break;
			}
			x->hdr[0] = b;
			x->hsize = ((size_t)b + 1) * 4;
			x->st = X_BHDR;
			break;
		}
		case X_BHDR: {
			if (!(p = codec_gather(c, &x->acc, x->hsize - 1)))
				return STEP_INPUT;
			memcpy(x->hdr + 1, p, x->hsize - 1);
			if (st_crc32(0, x->hdr, x->hsize - 4) != codec_le32(x->hdr + x->hsize - 4))
				return fail(x, ST_CODEC_ECHECKSUM);
			st_codec_error e = block_header(x);
			if (e)
				return fail(x, e);
			x->st = X_CTRL;
			break;
		}
		case X_CTRL: {
			if (!c->avail_in)
				return STEP_INPUT;
			uint8_t b = *c->next_in++;
			c->avail_in--;
			x->comp++;
			x->ctrl = b;
			if (b == 0) {
				x->st = X_BFLUSH;
				break;
			}
			if (b >= 0xE0 || b == 1) {
				x->need_props = true;
				x->need_dict_reset = false;
				x->dict_reset = true;
			} else if (x->need_dict_reset) {
				return fail(x, ST_CODEC_ECORRUPT);
			}
			if (b >= 0x80) {
				if (b >= 0xC0)
					x->need_props = false;
				else if (x->need_props)
					return fail(x, ST_CODEC_ECORRUPT);
			} else if (b > 2) {
				return fail(x, ST_CODEC_ECORRUPT);
			}
			x->st = X_CHDR;
			break;
		}
		case X_CHDR: {
			const uint8_t b = x->ctrl;
			const size_t n = b < 0x80 ? 2 : b < 0xC0 ? 4 : 5;
			if (!(p = codec_gather(c, &x->acc, n)))
				return STEP_INPUT;
			x->comp += n;
			if (b < 0x80) {
				x->cu = x->cp = ((size_t)p[0] << 8 | p[1]) + 1;
			} else {
				x->cu = ((size_t)(b & 0x1F) << 16 | (size_t)p[0] << 8 | p[1]) + 1;
				x->cp = ((size_t)p[2] << 8 | p[3]) + 1;
				if (b >= 0xC0) {
					unsigned pr = p[4];
					if (pr >= 225)
						return fail(x, ST_CODEC_ECORRUPT);
					unsigned lc = pr % 9;
					pr /= 9;
					unsigned lp = pr % 5, pb = pr / 5;
					if (lc + lp > 4)
						return fail(x, ST_CODEC_ECORRUPT);
					x->lz.lc = lc;
					x->lz.lp = lp;
					x->lz.pb = pb;
				}
				if (b >= 0xA0)
					lzma_reset_state(&x->lz);
				if (!x->cin)
					x->cin = st_xcalloc(1, PACKED_MAX + IN_PAD);
			}
			dict_prepare(x, x->cu);
			x->cfill = 0;
			x->st = X_CDATA;
			break;
		}
		case X_CDATA: {
			uint8_t *dst = x->ctrl < 0x80 ? x->dict + x->dpos : x->cin;
			size_t k = x->cp - x->cfill;
			if (k > c->avail_in)
				k = c->avail_in;
			memcpy(dst + x->cfill, c->next_in, k);
			c->next_in += k;
			c->avail_in -= k;
			x->cfill += k;
			if (x->cfill < x->cp)
				return STEP_INPUT;
			if (x->ctrl >= 0x80 && !lzma_chunk(x, x->cin, x->cp, x->cu))
				return fail(x, ST_CODEC_ECORRUPT);
			x->comp += x->cp;
			x->uncomp += x->cu;
			if ((x->has_comp && x->comp > x->hcomp)
					|| (x->has_uncomp && x->uncomp > x->huncomp))
				return fail(x, ST_CODEC_ECORRUPT);
			const uint8_t *out = x->dict + x->dpos;
			x->dpos += x->cu;
			x->total += x->cu;
			x->st = X_CTRL;
			release(x, out, x->cu);
			return STEP_MORE;
		}
		case X_BFLUSH:
			x->st = X_BSIZES;
			if (x->nf) {
				chain_out(x, 0, true);
				if (x->base.pend_n)
					return STEP_MORE;
			}
			break;
		case X_BSIZES:
			if ((x->has_comp && x->comp != x->hcomp)
					|| (x->has_uncomp && x->uncomp != x->huncomp))
				return fail(x, ST_CODEC_ECORRUPT);
			x->pad = (size_t)(0 - (x->hsize + x->comp)) & 3;
			x->st = X_BPAD;
			break;
		case X_BPAD:
			if (x->pad) {
				if (!(p = codec_gather(c, &x->acc, x->pad)))
					return STEP_INPUT;
				for (size_t i = 0; i < x->pad; i++)
					if (p[i])
						return fail(x, ST_CODEC_ECORRUPT);
			}
			x->st = X_CHECK;
			break;
		case X_CHECK: {
			if (x->check_size) {
				if (!(p = codec_gather(c, &x->acc, x->check_size)))
					return STEP_INPUT;
				bool ok;
				if (x->check == 0x01) {
					ok = codec_le32(p) == x->crc32;
				} else if (x->check == 0x04) {
					ok = codec_le64(p) == x->crc64;
				} else {
					uint8_t md[32];
					int r = st_sha256_final(x->sha, md);
					st_sha256_free(x->sha);
					x->sha = NULL;
					if (r < 0)
						return fail(x, ST_CODEC_ESYSTEM);
					ok = memcmp(md, p, 32) == 0;
				}
				if (!ok)
					return fail(x, ST_CODEC_ECHECKSUM);
			}
			if (x->nrecs == x->recs_cap) {
				x->recs_cap = x->recs_cap ? x->recs_cap * 2 : 16;
				x->recs = st_xrealloc(x->recs, x->recs_cap * sizeof *x->recs);
			}
			x->recs[x->nrecs].unpadded = x->hsize + x->comp + x->check_size;
			x->recs[x->nrecs].uncomp = x->uncomp;
			x->nrecs++;
			x->st = X_BHSIZE;
			break;
		}
		case X_INDEX: {
			const uint8_t *start = c->next_in;
			bool fin = false;
			int err = 0;
			while (c->avail_in && !fin && !err) {
				uint8_t b = *c->next_in++;
				c->avail_in--;
				x->isize++;
				if (x->ifield == I_PAD) {
					if (b)
						err = 1;
					else if (--x->pad == 0)
						fin = true;
					continue;
				}
				int r = vli_push(x, b);
				if (r < 0) {
					err = 1;
					continue;
				}
				if (r == 0)
					continue;
				uint64_t v = x->vli;
				x->vli = 0;
				x->vlin = 0;
				switch (x->ifield) {
				case I_COUNT:
					if (v != x->nrecs)
						err = 1;
					x->ifield = I_UNPADDED;
					break;
				case I_UNPADDED:
					if (v != x->recs[x->irec].unpadded)
						err = 1;
					x->ifield = I_UNCOMP;
					break;
				case I_UNCOMP:
					if (v != x->recs[x->irec].uncomp)
						err = 1;
					x->irec++;
					x->ifield = I_UNPADDED;
					break;
				}
				if (!err && x->ifield == I_UNPADDED && x->irec == x->nrecs) {
					x->ifield = I_PAD;
					x->pad = (size_t)(0 - x->isize) & 3;
					if (!x->pad)
						fin = true;
				}
			}
			if (err)
				return fail(x, ST_CODEC_ECORRUPT);
			x->icrc = st_crc32(x->icrc, start, (size_t)(c->next_in - start));
			if (!fin)
				return STEP_INPUT;
			x->st = X_INDEX_CRC;
			break;
		}
		case X_INDEX_CRC:
			if (!(p = codec_gather(c, &x->acc, 4)))
				return STEP_INPUT;
			if (codec_le32(p) != x->icrc)
				return fail(x, ST_CODEC_ECHECKSUM);
			x->isize += 4;
			x->st = X_FOOTER;
			break;
		case X_FOOTER:
			if (!(p = codec_gather(c, &x->acc, 12)))
				return STEP_INPUT;
			if (p[10] != 'Y' || p[11] != 'Z')
				return fail(x, ST_CODEC_ECORRUPT);
			if (st_crc32(0, p + 4, 6) != codec_le32(p))
				return fail(x, ST_CODEC_ECHECKSUM);
			if (p[8] != x->sflags[0] || p[9] != x->sflags[1])
				return fail(x, ST_CODEC_ECORRUPT);
			if (((uint64_t)codec_le32(p + 4) + 1) * 4 != x->isize)
				return fail(x, ST_CODEC_ECORRUPT);
			x->spad = 0;
			x->st = X_SPAD;
			break;
		case X_SPAD:
			while (c->avail_in && *c->next_in == 0) {
				c->next_in++;
				c->avail_in--;
				x->spad++;
			}
			if (!c->avail_in) {
				if (!c->in_end)
					return STEP_INPUT;
				if (x->spad & 3)
					return fail(x, ST_CODEC_ECORRUPT);
				return STEP_DONE;
			}
			if (x->spad & 3)
				return fail(x, ST_CODEC_ECORRUPT);
			x->mk = 0;
			x->st = X_MAGIC;
			break;
		}
	}
}

static void xz_free(st_codec_state *s)
{
	xz_state *x = (xz_state *)s;
	codec_acc_free(&x->acc);
	st_sha256_free(x->sha);
	free(x->recs);
	free(x->cin);
	free(x->dict);
	free(x->work);
	free(x);
}

st_codec_state *codec_xz_new(void)
{
	xz_state *x = st_xcalloc(1, sizeof *x);
	x->base.step = xz_step;
	x->base.free = xz_free;
	x->st = X_MAGIC;
	return &x->base;
}
