/* codec_bzip2.c - bzip2 decoder (`sting __decode bzip2`; spec: env design,
 * "Decoder contract"): concatenated streams, randomised blocks, block and
 * combined stream CRCs.
 *
 * The bitstream is consumed in the order bzip2 1.0.8 consumes it
 * (decompress.c BZ2_decompress, bzlib.c unRLE_obuf_to_output_FAST), and
 * every check sits at its reference position, so "corrupt input" versus
 * "unexpected end of input" is decided exactly as the reference, which
 * reads bit by bit, decides it:
 *
 *   - Stream header 'B' 'Z' 'h' level, block magic 31 41 59 26 53 59 and
 *     end-of-stream magic 17 72 45 38 50 90 are compared one byte (8 bits)
 *     at a time; the first byte of a block header picks block or end.
 *   - Fields without a check in between (block CRC, randomised bit +
 *     origPtr, map words, combined CRC) need all their bits before the
 *     check that follows them.
 *   - Huffman symbols decode exactly as GET_MTF_VAL over the reference
 *     limit/base/perm tables, for any length set. A code still unmatched
 *     at 20 bits needs a 21st bit before it is rejected (the reference
 *     reads that bit first), so with fewer bits left it is a truncation.
 *     The perm index is checked against alphaSize, not the reference's
 *     258 (past alphaSize its perm[] is stale); for tables built by
 *     BZ2_hbCreateDecodeTables the index is always in [0, alphaSize), so
 *     neither check can fire.
 *   - The group switch check (groupNo >= nSelectors) happens before the
 *     symbol needing the new group is read; the RUNA/RUNB bound (N >= 2^21)
 *     after the run symbol was read; a run overflowing the block is caught
 *     after its terminating symbol was read, before that symbol is used.
 *
 * Output: the Huffman/MTF stage fills tt[] with the whole block before any
 * byte of it is written; then inverse BWT + un-RLE stream through obuf.
 * The un-RLE walk follows the reference exactly, including its reads one
 * and two positions past the block (the T vector wraps around): a block
 * whose last four bytes are equal makes the reference take the wrapped
 * read as the run count, write those 4 + count bytes, and then report
 * BZ_DATA_ERROR (its randomised and SMALL paths count them as output; the
 * non-randomised FAST path leaves avail_out unchanged, so what a caller
 * sees depends on its buffer size); this decoder delivers the same bytes,
 * then corrupt input.
 * The block CRC is compared after the block's last byte is written.
 * After the end-of-stream CRC the reader skips to a byte boundary; end of
 * input there is the clean end, anything else must be another stream.
 *
 * Speed: a 64-bit MSB-first bit buffer refilled 8 bytes at a time, and a
 * LUT_BITS-bit lookup table per coding group built by running the
 * reference decode procedure on every LUT_BITS-bit pattern (codes longer
 * than that fall back to the exact procedure). Near the end of the
 * available input (< 21 bits buffered) symbols take the exact bit-counting
 * path, so truncation is detected exactly where the reference needs a bit
 * it does not have; a symbol that cannot finish is undone and retried when
 * more input arrives. Memory: tt[] (100000 * level uint32, grown to the
 * largest level seen) plus 104 KiB of state (tables, 64 KiB output
 * buffer) and an 8 KiB CRC table shared by all decoders.
 */
#include <pthread.h>
#include <stdlib.h>

#include "codec_internal.h"

enum {
	G_SIZE = 50,                          /* symbols per selector */
	N_GROUPS = 6,
	MAX_ALPHA = 258,
	MAX_SELECTORS = 2 + 900000 / G_SIZE,  /* BZ_MAX_SELECTORS */
	MAX_CODE_LEN = 23,                    /* BZ_MAX_CODE_LEN: table size */
	MAX_RUN_N = 2 * 1024 * 1024,
	SYM_BITS = 21,                        /* bits that decide any symbol */
	LUT_BITS = 10,
	OBUF = 1 << 16,
	MAX_RUN = 255 + 4,                    /* longest un-RLE output step */
};

/* Lookup entry: sym << 4 | len for codes of at most LUT_BITS bits; len 0
 * marks the two special entries. */
#define LUT_LONG 0u
#define LUT_BAD 16u

enum {
	P_MAGIC,      /* 'B' 'Z' 'h' level, byte k */
	P_BLOCK,      /* first block header byte */
	P_BLKMAGIC,   /* block magic byte k */
	P_EOSMAGIC,   /* end-of-stream magic byte k */
	P_BCRC,
	P_ORIG,       /* randomised bit + origPtr */
	P_MAP16,
	P_MAP,        /* 16-bit map word for inUse16 bit i */
	P_NGROUPS,
	P_NSEL,
	P_SEL,        /* selector i, unary count j so far */
	P_CODING_START,
	P_CODING,     /* code length of symbol i of group t */
	P_MTF,
	P_OUT,
	P_CCRC,
};

static const uint8_t blk_magic[6] = {0x31, 0x41, 0x59, 0x26, 0x53, 0x59};
static const uint8_t eos_magic[6] = {0x17, 0x72, 0x45, 0x38, 0x50, 0x90};

/* BZ2_rNums (randtable.c) */
static const uint16_t rnums[512] = {
	619, 720, 127, 481, 931, 816, 813, 233, 566, 247, 985, 724, 205, 454, 863, 491,
	741, 242, 949, 214, 733, 859, 335, 708, 621, 574, 73, 654, 730, 472, 419, 436,
	278, 496, 867, 210, 399, 680, 480, 51, 878, 465, 811, 169, 869, 675, 611, 697,
	867, 561, 862, 687, 507, 283, 482, 129, 807, 591, 733, 623, 150, 238, 59, 379,
	684, 877, 625, 169, 643, 105, 170, 607, 520, 932, 727, 476, 693, 425, 174, 647,
	73, 122, 335, 530, 442, 853, 695, 249, 445, 515, 909, 545, 703, 919, 874, 474,
	882, 500, 594, 612, 641, 801, 220, 162, 819, 984, 589, 513, 495, 799, 161, 604,
	958, 533, 221, 400, 386, 867, 600, 782, 382, 596, 414, 171, 516, 375, 682, 485,
	911, 276, 98, 553, 163, 354, 666, 933, 424, 341, 533, 870, 227, 730, 475, 186,
	263, 647, 537, 686, 600, 224, 469, 68, 770, 919, 190, 373, 294, 822, 808, 206,
	184, 943, 795, 384, 383, 461, 404, 758, 839, 887, 715, 67, 618, 276, 204, 918,
	873, 777, 604, 560, 951, 160, 578, 722, 79, 804, 96, 409, 713, 940, 652, 934,
	970, 447, 318, 353, 859, 672, 112, 785, 645, 863, 803, 350, 139, 93, 354, 99,
	820, 908, 609, 772, 154, 274, 580, 184, 79, 626, 630, 742, 653, 282, 762, 623,
	680, 81, 927, 626, 789, 125, 411, 521, 938, 300, 821, 78, 343, 175, 128, 250,
	170, 774, 972, 275, 999, 639, 495, 78, 352, 126, 857, 956, 358, 619, 580, 124,
	737, 594, 701, 612, 669, 112, 134, 694, 363, 992, 809, 743, 168, 974, 944, 375,
	748, 52, 600, 747, 642, 182, 862, 81, 344, 805, 988, 739, 511, 655, 814, 334,
	249, 515, 897, 955, 664, 981, 649, 113, 974, 459, 893, 228, 433, 837, 553, 268,
	926, 240, 102, 654, 459, 51, 686, 754, 806, 760, 493, 403, 415, 394, 687, 700,
	946, 670, 656, 610, 738, 392, 760, 799, 887, 653, 978, 321, 576, 617, 626, 502,
	894, 679, 243, 440, 680, 879, 194, 572, 640, 724, 926, 56, 204, 700, 707, 151,
	457, 449, 797, 195, 791, 558, 945, 679, 297, 59, 87, 824, 713, 663, 412, 693,
	342, 606, 134, 108, 571, 364, 631, 212, 174, 643, 304, 329, 343, 97, 430, 751,
	497, 314, 983, 374, 822, 928, 140, 206, 73, 263, 980, 736, 876, 478, 430, 305,
	170, 514, 364, 692, 829, 82, 855, 953, 676, 246, 369, 970, 294, 750, 807, 827,
	150, 790, 288, 923, 804, 378, 215, 828, 592, 281, 565, 555, 710, 82, 896, 831,
	547, 261, 524, 462, 293, 465, 502, 56, 661, 821, 976, 991, 658, 869, 905, 758,
	745, 193, 768, 550, 608, 933, 378, 286, 215, 979, 792, 961, 61, 688, 793, 644,
	986, 403, 106, 366, 905, 644, 372, 567, 466, 434, 645, 210, 389, 550, 919, 135,
	780, 773, 635, 389, 707, 100, 626, 958, 165, 504, 920, 176, 193, 713, 857, 265,
	203, 50, 668, 108, 645, 990, 626, 197, 510, 357, 358, 850, 858, 364, 936, 638,
};

/* One coding group: the reference decode tables plus the lookup table. */
typedef struct {
	int32_t limit[MAX_CODE_LEN];
	int32_t base[MAX_CODE_LEN];
	int32_t perm[MAX_ALPHA];
	int min_len;
	int long_start;  /* first length the exact path tries after LUT_LONG */
	uint16_t lut[1 << LUT_BITS];
} bz_table;

typedef struct {
	st_codec_state base;
	int phase;
	uint64_t bb;      /* bit buffer, next bit at bit 63; bits past bn are 0 or the next input bits */
	unsigned bn;      /* valid bits in bb */
	unsigned streams; /* completed streams */
	unsigned k;       /* magic byte index */
	int level;
	uint32_t *tt;
	size_t tt_cap;

	/* block header */
	uint32_t stored_bcrc, stored_ccrc, ccrc;
	bool rand;
	uint32_t orig_ptr;
	uint32_t in_use16;
	int i, j, t, curr;
	int n_in_use, alpha, n_groups, n_sel;
	uint8_t seq[256];
	uint8_t sel_pos[N_GROUPS];
	uint8_t selector[MAX_SELECTORS];
	uint8_t len[N_GROUPS][MAX_ALPHA];
	bz_table tab[N_GROUPS];

	/* Huffman/MTF stage */
	uint8_t mtf[256];
	uint32_t cnt[256];
	uint32_t nblock, nblock_max;
	int group_no, group_pos;
	uint32_t run_n, run; /* pending RUNA/RUNB run: next weight, length (run_n 0: none) */

	/* inverse BWT + un-RLE */
	uint32_t tpos, used, bcrc;
	int32_t rn, rt;
	uint8_t k0;
	uint8_t obuf[OBUF];
} bz;

/* The block CRC (MSB-first CRC-32, = st_crc32_bzip2) sliced by 8: the
 * byte-wise st_crc32_bzip2 costs ~10% of decoding time. */
static uint32_t crc_tab[8][256];
static pthread_once_t crc_once = PTHREAD_ONCE_INIT;

static void crc_init(void)
{
	for (uint32_t i = 0; i < 256; i++) {
		uint32_t b = i << 24;
		for (int k = 0; k < 8; k++)
			b = b & 0x80000000u ? (b << 1) ^ 0x04C11DB7u : b << 1;
		crc_tab[0][i] = b;
	}
	for (int t = 1; t < 8; t++)
		for (int i = 0; i < 256; i++) {
			uint32_t b = crc_tab[t - 1][i];
			crc_tab[t][i] = (b << 8) ^ crc_tab[0][b >> 24];
		}
}

/* Running value as st_crc32_bzip2: start from 0, feed the result back. */
static uint32_t block_crc(uint32_t crc, const uint8_t *p, size_t n)
{
	uint32_t c = ~crc;
	for (; n >= 8; n -= 8, p += 8) {
		c ^= (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
		c = crc_tab[7][c >> 24] ^ crc_tab[6][c >> 16 & 0xff] ^ crc_tab[5][c >> 8 & 0xff] ^
		    crc_tab[4][c & 0xff] ^ crc_tab[3][p[4]] ^ crc_tab[2][p[5]] ^ crc_tab[1][p[6]] ^
		    crc_tab[0][p[7]];
	}
	while (n--)
		c = (c << 8) ^ crc_tab[0][(c >> 24) ^ *p++];
	return ~c;
}

static int fail(st_codec_state *s, st_codec_error e)
{
	s->err = e;
	return STEP_MORE;
}

static void refill(st_codec *c, bz *z)
{
	while (z->bn <= 56 && c->avail_in) {
		z->bb |= (uint64_t)*c->next_in++ << (56 - z->bn);
		z->bn += 8;
		c->avail_in--;
	}
}

/* Makes n (<= 32) bits available; false after buffering all input. */
static inline bool need(st_codec *c, bz *z, unsigned n)
{
	if (z->bn >= n)
		return true;
	refill(c, z);
	return z->bn >= n;
}

static inline uint32_t take(bz *z, unsigned n)
{
	uint32_t v = (uint32_t)(z->bb >> (64 - n));
	z->bb <<= n;
	z->bn -= n;
	return v;
}

/* GET_MTF_VAL from length zn on, with bn bits available in bb: the code
 * length (> 0) and *sym, -1 for corrupt input, 0 when a bit past bn is
 * needed first. */
static int decode_exact(const bz_table *tb, int alpha, uint64_t bb, unsigned bn, int zn, uint32_t *sym)
{
	int32_t zvec;
	for (;;) {
		if ((unsigned)zn > bn)
			return 0;
		if (zn > 20)
			return -1;
		zvec = (int32_t)(bb >> (64 - zn));
		if (zvec <= tb->limit[zn])
			break;
		zn++;
	}
	int32_t idx = zvec - tb->base[zn];
	if (idx < 0 || idx >= alpha)
		return -1;
	*sym = (uint32_t)tb->perm[idx];
	return zn;
}

/* BZ2_hbCreateDecodeTables for group t, then the lookup table. */
static void build_table(bz *z, int t)
{
	bz_table *tb = &z->tab[t];
	const uint8_t *len = z->len[t];
	int alpha = z->alpha, min_len = 32, max_len = 0;
	for (int i = 0; i < alpha; i++) {
		if (len[i] > max_len)
			max_len = len[i];
		if (len[i] < min_len)
			min_len = len[i];
	}
	int pp = 0;
	for (int i = min_len; i <= max_len; i++)
		for (int j = 0; j < alpha; j++)
			if (len[j] == i)
				tb->perm[pp++] = j;
	memset(tb->base, 0, sizeof tb->base);
	for (int i = 0; i < alpha; i++)
		tb->base[len[i] + 1]++;
	for (int i = 1; i < MAX_CODE_LEN; i++)
		tb->base[i] += tb->base[i - 1];
	memset(tb->limit, 0, sizeof tb->limit);
	int32_t vec = 0;
	for (int i = min_len; i <= max_len; i++) {
		vec += tb->base[i + 1] - tb->base[i];
		tb->limit[i] = vec - 1;
		vec <<= 1;
	}
	for (int i = min_len + 1; i <= max_len; i++)
		tb->base[i] = ((tb->limit[i - 1] + 1) << 1) - tb->base[i];
	tb->min_len = min_len;
	tb->long_start = min_len > LUT_BITS ? min_len : LUT_BITS + 1;

	for (uint32_t p = 0; p < 1u << LUT_BITS; p++) {
		uint32_t sym = 0;
		int n = decode_exact(tb, alpha, (uint64_t)p << (64 - LUT_BITS), LUT_BITS, min_len, &sym);
		tb->lut[p] = (uint16_t)(n > 0 ? sym << 4 | (uint32_t)n : n < 0 ? LUT_BAD : LUT_LONG);
	}
}

static void mtf_start(bz *z)
{
	for (int i = 0; i < z->n_in_use; i++)
		z->mtf[i] = z->seq[i];
	memset(z->cnt, 0, sizeof z->cnt);
	z->nblock = 0;
	z->nblock_max = 100000u * (uint32_t)z->level;
	z->group_no = -1;
	z->group_pos = 0;
	z->run_n = 0;
	z->run = 0;
}

/* The Huffman/MTF stage up to EOB: STEP_DONE at EOB, STEP_INPUT, or
 * STEP_MORE with s->err. */
static int mtf_stage(st_codec *c, bz *z)
{
	const uint8_t *in = c->next_in, *end = in + c->avail_in;
	uint64_t bb = z->bb;
	unsigned bn = z->bn;
	uint32_t nblock = z->nblock, nblock_max = z->nblock_max;
	uint32_t run_n = z->run_n, run = z->run;
	int group_no = z->group_no, group_pos = z->group_pos;
	uint32_t *tt = z->tt, *cnt = z->cnt;
	uint8_t *mtf = z->mtf;
	const int alpha = z->alpha;
	const uint32_t eob = (uint32_t)z->n_in_use + 1;
	const bz_table *tb = group_pos ? &z->tab[z->selector[group_no]] : NULL;
	int ret;

	for (;;) {
		if (bn < SYM_BITS) {
			if (end - in >= 8) {
				uint64_t v;
				memcpy(&v, in, 8);
				bb |= __builtin_bswap64(v) >> bn;
				in += (63 - bn) >> 3;
				bn |= 56;
			} else {
				while (bn <= 56 && in < end) {
					bb |= (uint64_t)*in++ << (56 - bn);
					bn += 8;
				}
			}
		}
		if (group_pos == 0) {
			if (++group_no >= z->n_sel) {
				z->base.err = ST_CODEC_ECORRUPT;
				ret = STEP_MORE;
				break;
			}
			group_pos = G_SIZE;
			tb = &z->tab[z->selector[group_no]];
		}
		group_pos--;

		uint32_t sym;
		uint32_t e = tb->lut[bb >> (64 - LUT_BITS)];
		if (__builtin_expect(bn >= SYM_BITS && (e & 15), 1)) {
			bb <<= e & 15;
			bn -= e & 15;
			sym = e >> 4;
		} else {
			int n;
			if (bn < SYM_BITS)
				n = decode_exact(tb, alpha, bb, bn, tb->min_len, &sym);
			else if (e == LUT_BAD)
				n = -1;
			else
				n = decode_exact(tb, alpha, bb, bn, tb->long_start, &sym);
			if (n == 0) {
				/* Undo this symbol's group step; retried with more input. */
				if (++group_pos == G_SIZE) {
					group_pos = 0;
					group_no--;
				}
				ret = STEP_INPUT;
				break;
			}
			if (n < 0) {
				z->base.err = ST_CODEC_ECORRUPT;
				ret = STEP_MORE;
				break;
			}
			bb <<= n;
			bn -= (unsigned)n;
		}

		if (sym <= 1) {
			if (run_n == 0) {
				run_n = 1;
				run = 0;
			}
			if (run_n >= MAX_RUN_N) {
				z->base.err = ST_CODEC_ECORRUPT;
				ret = STEP_MORE;
				break;
			}
			run += (sym + 1) * run_n;
			run_n <<= 1;
			continue;
		}
		if (run_n) {
			if (run > nblock_max - nblock) {
				z->base.err = ST_CODEC_ECORRUPT;
				ret = STEP_MORE;
				break;
			}
			uint8_t uc = mtf[0];
			cnt[uc] += run;
			for (uint32_t *p = tt + nblock, *q = p + run; p < q; p++)
				*p = uc;
			nblock += run;
			run_n = 0;
		}
		if (sym == eob) {
			ret = STEP_DONE;
			break;
		}
		if (nblock >= nblock_max) {
			z->base.err = ST_CODEC_ECORRUPT;
			ret = STEP_MORE;
			break;
		}
		uint32_t nn = sym - 1;
		uint8_t uc = mtf[nn];
		if (nn < 16) {
			do
				mtf[nn] = mtf[nn - 1];
			while (--nn);
		} else {
			memmove(mtf + 1, mtf, nn);
		}
		mtf[0] = uc;
		cnt[uc]++;
		tt[nblock++] = uc;
	}

	c->avail_in = (size_t)(end - in);
	c->next_in = in;
	z->bb = bb;
	z->bn = bn;
	z->nblock = nblock;
	z->run_n = run_n;
	z->run = run;
	z->group_no = group_no;
	z->group_pos = group_pos;
	return ret;
}

/* One read of the un-RLE walk: the next byte of T^-1, XOR-ed with the
 * BZ_RAND mask in randomised blocks. */
#define BZ_READ(k)                                          \
	do {                                                \
		tpos = tt[tpos];                            \
		k = (uint8_t)tpos;                          \
		tpos >>= 8;                                 \
		used++;                                     \
		if (rnd) {                                  \
			if (rn == 0) {                      \
				rn = rnums[rt];             \
				rt = (rt + 1) & 511;        \
			}                                   \
			rn--;                               \
			k ^= rn == 1;                       \
		}                                           \
	} while (0)

/* Inverse BWT setup after EOB (the reference's cftab checks cannot fail
 * once every symbol landed in tt[]). */
static void ibwt_start(bz *z)
{
	uint32_t *tt = z->tt, cf[256], sum = 0;
	for (int i = 0; i < 256; i++) {
		cf[i] = sum;
		sum += z->cnt[i];
	}
	for (uint32_t i = 0; i < z->nblock; i++)
		tt[cf[(uint8_t)tt[i]]++] |= i << 8;
	uint32_t tpos = tt[z->orig_ptr] >> 8, used = 0;
	int32_t rn = 0, rt = 0;
	bool rnd = z->rand;
	BZ_READ(z->k0);
	z->tpos = tpos;
	z->used = used;
	z->rn = rn;
	z->rt = rt;
	z->bcrc = 0;
}

/* unRLE_obuf_to_output_FAST/_FAST's randomised twin into obuf: whole runs
 * while a maximal run fits. The walk stops once used reaches nblock + 1
 * (block end) or passes it (corrupt). */
static inline __attribute__((always_inline)) size_t unrle(bz *z, bool rnd)
{
	uint32_t *tt = z->tt, tpos = z->tpos, used = z->used, pp = z->nblock + 1;
	int32_t rn = z->rn, rt = z->rt;
	uint8_t k0 = z->k0, k1;
	uint8_t *o = z->obuf, *lim = z->obuf + OBUF - MAX_RUN;
	while (used < pp && o <= lim) {
		uint8_t ch = k0;
		BZ_READ(k1);
		if (k1 != ch || used == pp) {
			*o++ = ch;
			k0 = k1;
			continue;
		}
		BZ_READ(k1);
		if (k1 != ch || used == pp) {
			o[0] = ch;
			o[1] = ch;
			o += 2;
			k0 = k1;
			continue;
		}
		BZ_READ(k1);
		if (k1 != ch || used == pp) {
			o[0] = ch;
			o[1] = ch;
			o[2] = ch;
			o += 3;
			k0 = k1;
			continue;
		}
		BZ_READ(k1);
		BZ_READ(k0);
		memset(o, ch, (size_t)k1 + 4);
		o += (size_t)k1 + 4;
	}
	z->tpos = tpos;
	z->used = used;
	z->rn = rn;
	z->rt = rt;
	z->k0 = k0;
	return (size_t)(o - z->obuf);
}

static int bz_step(st_codec *c, st_codec_state *s)
{
	bz *z = (bz *)s;
	uint32_t v;
	for (;;) {
		switch (z->phase) {
		case P_MAGIC:
			if (z->k == 0 && z->streams && z->bn == 0 && !c->avail_in && c->in_end)
				return STEP_DONE;
			if (!need(c, z, 8))
				return STEP_INPUT;
			v = take(z, 8);
			if (z->k < 3) {
				if (v != (uint8_t)"BZh"[z->k])
					return fail(s, ST_CODEC_ECORRUPT);
				z->k++;
				break;
			}
			if (v < '1' || v > '9')
				return fail(s, ST_CODEC_ECORRUPT);
			z->level = (int)(v - '0');
			if (z->tt_cap < 100000u * (size_t)z->level) {
				z->tt_cap = 100000u * (size_t)z->level;
				free(z->tt);
				z->tt = st_xmalloc(z->tt_cap * sizeof *z->tt);
			}
			z->ccrc = 0;
			z->phase = P_BLOCK;
			break;
		case P_BLOCK:
			if (!need(c, z, 8))
				return STEP_INPUT;
			v = take(z, 8);
			if (v == blk_magic[0])
				z->phase = P_BLKMAGIC;
			else if (v == eos_magic[0])
				z->phase = P_EOSMAGIC;
			else
				return fail(s, ST_CODEC_ECORRUPT);
			z->k = 1;
			break;
		case P_BLKMAGIC:
		case P_EOSMAGIC: {
			const uint8_t *m = z->phase == P_BLKMAGIC ? blk_magic : eos_magic;
			while (z->k < 6) {
				if (!need(c, z, 8))
					return STEP_INPUT;
				if (take(z, 8) != m[z->k])
					return fail(s, ST_CODEC_ECORRUPT);
				z->k++;
			}
			z->phase = z->phase == P_BLKMAGIC ? P_BCRC : P_CCRC;
			break;
		}
		case P_BCRC:
			if (!need(c, z, 32))
				return STEP_INPUT;
			z->stored_bcrc = take(z, 32);
			z->phase = P_ORIG;
			break;
		case P_ORIG:
			if (!need(c, z, 25))
				return STEP_INPUT;
			z->rand = take(z, 1);
			z->orig_ptr = take(z, 24);
			if (z->orig_ptr > 10 + 100000u * (uint32_t)z->level)
				return fail(s, ST_CODEC_ECORRUPT);
			z->phase = P_MAP16;
			break;
		case P_MAP16:
			if (!need(c, z, 16))
				return STEP_INPUT;
			z->in_use16 = take(z, 16);
			z->n_in_use = 0;
			z->i = 0;
			z->phase = P_MAP;
			break;
		case P_MAP:
			for (; z->i < 16; z->i++) {
				if (!(z->in_use16 >> (15 - z->i) & 1))
					continue;
				if (!need(c, z, 16))
					return STEP_INPUT;
				v = take(z, 16);
				for (int j = 0; j < 16; j++)
					if (v >> (15 - j) & 1)
						z->seq[z->n_in_use++] = (uint8_t)(z->i * 16 + j);
			}
			if (z->n_in_use == 0)
				return fail(s, ST_CODEC_ECORRUPT);
			z->alpha = z->n_in_use + 2;
			z->phase = P_NGROUPS;
			break;
		case P_NGROUPS:
			if (!need(c, z, 3))
				return STEP_INPUT;
			z->n_groups = (int)take(z, 3);
			if (z->n_groups < 2 || z->n_groups > N_GROUPS)
				return fail(s, ST_CODEC_ECORRUPT);
			z->phase = P_NSEL;
			break;
		case P_NSEL:
			if (!need(c, z, 15))
				return STEP_INPUT;
			z->n_sel = (int)take(z, 15);
			if (z->n_sel < 1)
				return fail(s, ST_CODEC_ECORRUPT);
			for (int g = 0; g < z->n_groups; g++)
				z->sel_pos[g] = (uint8_t)g;
			z->i = 0;
			z->j = 0;
			z->phase = P_SEL;
			break;
		case P_SEL:
			/* Unary MTF indices, undone as they arrive; the ones past
			 * MAX_SELECTORS are read and dropped. */
			while (z->i < z->n_sel) {
				for (;;) {
					if (!need(c, z, 1))
						return STEP_INPUT;
					if (!take(z, 1))
						break;
					if (++z->j >= z->n_groups)
						return fail(s, ST_CODEC_ECORRUPT);
				}
				if (z->i < MAX_SELECTORS) {
					uint8_t *pos = z->sel_pos;
					int q = z->j;
					uint8_t g = pos[q];
					for (; q > 0; q--)
						pos[q] = pos[q - 1];
					pos[0] = g;
					z->selector[z->i] = g;
				}
				z->i++;
				z->j = 0;
			}
			if (z->n_sel > MAX_SELECTORS)
				z->n_sel = MAX_SELECTORS;
			z->t = 0;
			z->phase = P_CODING_START;
			break;
		case P_CODING_START:
			if (z->t == z->n_groups) {
				for (int t = 0; t < z->n_groups; t++)
					build_table(z, t);
				mtf_start(z);
				z->phase = P_MTF;
				break;
			}
			if (!need(c, z, 5))
				return STEP_INPUT;
			z->curr = (int)take(z, 5);
			z->i = 0;
			z->phase = P_CODING;
			break;
		case P_CODING:
			while (z->i < z->alpha) {
				for (;;) {
					if (z->curr < 1 || z->curr > 20)
						return fail(s, ST_CODEC_ECORRUPT);
					if (!need(c, z, 1))
						return STEP_INPUT;
					if (!(z->bb >> 63)) {
						take(z, 1);
						break;
					}
					/* "1" then the direction bit; a missing second bit
					 * leaves the first one unread. */
					if (!need(c, z, 2))
						return STEP_INPUT;
					z->curr += take(z, 2) & 1 ? -1 : 1;
				}
				z->len[z->t][z->i++] = (uint8_t)z->curr;
			}
			z->t++;
			z->phase = P_CODING_START;
			break;
		case P_MTF: {
			int r = mtf_stage(c, z);
			if (r != STEP_DONE)
				return r;
			if (z->orig_ptr >= z->nblock)
				return fail(s, ST_CODEC_ECORRUPT);
			ibwt_start(z);
			z->phase = P_OUT;
			break;
		}
		case P_OUT: {
			size_t n = z->rand ? unrle(z, true) : unrle(z, false);
			z->bcrc = block_crc(z->bcrc, z->obuf, n);
			s->pend = z->obuf;
			s->pend_n = n;
			if (z->used > z->nblock + 1) {
				s->err = ST_CODEC_ECORRUPT;
			} else if (z->used == z->nblock + 1) {
				if (z->bcrc != z->stored_bcrc) {
					s->err = ST_CODEC_ECHECKSUM;
				} else {
					z->ccrc = (z->ccrc << 1 | z->ccrc >> 31) ^ z->bcrc;
					z->phase = P_BLOCK;
				}
			}
			return STEP_MORE;
		}
		case P_CCRC:
			if (!need(c, z, 32))
				return STEP_INPUT;
			z->stored_ccrc = take(z, 32);
			if (z->stored_ccrc != z->ccrc)
				return fail(s, ST_CODEC_ECHECKSUM);
			if (z->bn & 7)
				take(z, z->bn & 7);
			z->streams++;
			z->k = 0;
			z->phase = P_MAGIC;
			break;
		}
	}
}

static void bz_free(st_codec_state *s)
{
	bz *z = (bz *)s;
	free(z->tt);
	free(z);
}

st_codec_state *codec_bzip2_new(void)
{
	pthread_once(&crc_once, crc_init);
	bz *z = st_xcalloc(1, sizeof *z);
	z->base.step = bz_step;
	z->base.free = bz_free;
	z->phase = P_MAGIC;
	return &z->base;
}
