/* codec_zstd.c - Zstandard frames (RFC 8878) without dictionaries.
 *
 * Acceptance follows libzstd (pinned facebook/zstd v1.5.7) as agreed with
 * the Go build; error kinds and output granularity follow the env design
 * "Decoder contract":
 *   - Frame magic is compared byte by byte (28 B5 2F FD, or 5? 2A 4D 18
 *     for skippable frames, which are skipped). The frame header is read
 *     whole, then: reserved bit -> corrupt, Dictionary_ID != 0 ->
 *     unsupported dictionary, Window_Size (FCS when single segment) >
 *     2^27 -> unsupported window size.
 *   - Blocks are atomic: a block is read whole (truncated -> unexpected
 *     end), decoded, and written only if it decoded completely and the
 *     Frame_Content_Size checks (running total > FCS, last block total !=
 *     FCS) pass. Then the 4-byte XXH64 content checksum (if flagged).
 *   - Inside a block every malformation is "corrupt input": libzstd's
 *     literal and sequence section rules, FSE_readNCount and
 *     HUF_readStats ported literally (including the FSE weight decoder's
 *     bitstream-overflow termination, which decides the weight count),
 *     Huffman streams and the sequence bitstream must be consumed exactly,
 *     offsets must lie within both the frame's output and Window_Size, and
 *     a block regenerates at most min(Window_Size, 128 KiB) bytes.
 *
 * Output goes into a sliding window buffer (history + the block being
 * decoded and copy slack) that grows with the data up to twice the window,
 * so memory follows min(output, 2 x window).
 */
#include <pthread.h>
#include <stdlib.h>

#include "codec_internal.h"

enum { BLOCK_MAX = 128 << 10, SLACK = 64, WINDOW_LIMIT = 1 << 27 };
enum { MAX_LL = 35, MAX_ML = 52, MAX_OF = 31, LL_LOG = 9, ML_LOG = 9, OF_LOG = 8 };

static const uint32_t ll_base[MAX_LL + 1] = {0,  1,  2,  3,  4,  5,  6,   7,   8,   9,    10,   11,
					    12, 13, 14, 15, 16, 18, 20,  22,  24,  28,   32,   40,
					    48, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65536};
static const uint8_t ll_bits[MAX_LL + 1] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  0,  0,  0,  0,  0,  1,  1,
					    1, 1, 2, 2, 3, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
static const uint32_t ml_base[MAX_ML + 1] = {
	3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13,  14,  15,  16,  17,   18,   19,   20,   21,   22,    23,    24,
	25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35,  37,  39,  41,  43,   47,   51,   59,   67,   83,    99,    131,
	259, 515, 1027, 2051, 4099, 8195, 16387, 32771, 65539};
static const uint8_t ml_bits[MAX_ML + 1] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
					    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1,
					    2, 2, 3, 3, 4, 4, 5, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
static uint32_t of_base[MAX_OF + 1];
static uint8_t of_bits[MAX_OF + 1];

static const int16_t ll_norm[MAX_LL + 1] = {4, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1, 2, 2,
					    2, 2, 2, 2, 2, 2, 2, 3, 2, 1, 1, 1, 1, 1, -1, -1, -1, -1};
static const int16_t ml_norm[MAX_ML + 1] = {1, 4, 3, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1,  1,
					    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  1,
					    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1, -1, -1};
static const int16_t of_norm[29] = {1, 1, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 1, 1, 1,
				    1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1};

static inline unsigned highbit(uint32_t v)
{
	return 31u - (unsigned)__builtin_clz(v);
}

/* ---- FSE ---- */

typedef struct {
	uint32_t base;  /* sequence baseline, or the symbol for weight tables */
	uint8_t bits;   /* additional bits */
	uint8_t nb;     /* state bits */
	uint16_t next;  /* next state base */
} zseq;

/* FSE_buildDTable / ZSTD_buildFSETable: spread, then states. */
static void fse_build(zseq *dt, const int16_t *norm, unsigned maxsv, unsigned log, const uint32_t *basev,
		      const uint8_t *bitsv)
{
	unsigned size = 1u << log, high = size - 1, mask = size - 1;
	unsigned step = (size >> 1) + (size >> 3) + 3;
	uint16_t next[256];
	uint8_t sym[1 << 12];
	for (unsigned s = 0; s <= maxsv; s++) {
		if (norm[s] == -1) {
			sym[high--] = (uint8_t)s;
			next[s] = 1;
		} else {
			next[s] = (uint16_t)norm[s];
		}
	}
	unsigned pos = 0;
	for (unsigned s = 0; s <= maxsv; s++) {
		for (int i = 0; i < norm[s]; i++) {
			sym[pos] = (uint8_t)s;
			pos = (pos + step) & mask;
			while (pos > high)
				pos = (pos + step) & mask;
		}
	}
	for (unsigned u = 0; u < size; u++) {
		unsigned s = sym[u], ns = next[s]++;
		unsigned nb = log - highbit(ns);
		dt[u].base = basev ? basev[s] : s;
		dt[u].bits = bitsv ? bitsv[s] : 0;
		dt[u].nb = (uint8_t)nb;
		dt[u].next = (uint16_t)((ns << nb) - size);
	}
}

#define NCOUNT_ERR ((size_t)-1)

/* FSE_readNCount_body, ported literally (libzstd entropy_common.c). */
static size_t read_ncount(int16_t *norm, unsigned *maxsvp, unsigned *logp, const uint8_t *src, size_t hb)
{
	if (hb < 8) {
		uint8_t buf[8] = {0};
		memcpy(buf, src, hb);
		size_t r = read_ncount(norm, maxsvp, logp, buf, 8);
		if (r == NCOUNT_ERR || r > hb)
			return NCOUNT_ERR;
		return r;
	}
	const uint8_t *const istart = src, *const iend = src + hb, *ip = src;
	unsigned charnum = 0, maxsv1 = *maxsvp + 1;
	int previous0 = 0;
	memset(norm, 0, maxsv1 * sizeof *norm);
	uint32_t bs = codec_le32(ip);
	int nbits = (int)(bs & 0xF) + 5;
	if (nbits > 15)
		return NCOUNT_ERR;
	bs >>= 4;
	int bitcount = 4;
	*logp = (unsigned)nbits;
	int remaining = (1 << nbits) + 1, threshold = 1 << nbits;
	nbits++;
	for (;;) {
		if (previous0) {
			int repeats = __builtin_ctz(~bs | 0x80000000u) >> 1;
			while (repeats >= 12) {
				charnum += 3 * 12;
				if (ip <= iend - 7) {
					ip += 3;
				} else {
					bitcount -= (int)(8 * (iend - 7 - ip));
					bitcount &= 31;
					ip = iend - 4;
				}
				bs = codec_le32(ip) >> bitcount;
				repeats = __builtin_ctz(~bs | 0x80000000u) >> 1;
			}
			charnum += 3u * (unsigned)repeats;
			bs >>= 2 * repeats;
			bitcount += 2 * repeats;
			charnum += bs & 3;
			bitcount += 2;
			if (charnum >= maxsv1)
				break;
			if (ip <= iend - 7 || ip + (bitcount >> 3) <= iend - 4) {
				ip += bitcount >> 3;
				bitcount &= 7;
			} else {
				bitcount -= (int)(8 * (iend - 4 - ip));
				bitcount &= 31;
				ip = iend - 4;
			}
			bs = codec_le32(ip) >> bitcount;
		}
		int max = (2 * threshold - 1) - remaining, count;
		if ((bs & (uint32_t)(threshold - 1)) < (uint32_t)max) {
			count = (int)(bs & (uint32_t)(threshold - 1));
			bitcount += nbits - 1;
		} else {
			count = (int)(bs & (uint32_t)(2 * threshold - 1));
			if (count >= threshold)
				count -= max;
			bitcount += nbits;
		}
		count--;
		if (count >= 0)
			remaining -= count;
		else
			remaining += count;
		norm[charnum++] = (int16_t)count;
		previous0 = !count;
		if (remaining < threshold) {
			if (remaining <= 1)
				break;
			nbits = (int)highbit((uint32_t)remaining) + 1;
			threshold = 1 << (nbits - 1);
		}
		if (charnum >= maxsv1)
			break;
		if (ip <= iend - 7 || ip + (bitcount >> 3) <= iend - 4) {
			ip += bitcount >> 3;
			bitcount &= 7;
		} else {
			bitcount -= (int)(8 * (iend - 4 - ip));
			bitcount &= 31;
			ip = iend - 4;
		}
		bs = codec_le32(ip) >> bitcount;
	}
	if (remaining != 1 || charnum > maxsv1 || bitcount > 32)
		return NCOUNT_ERR;
	*maxsvp = charnum - 1;
	ip += (bitcount + 7) >> 3;
	return (size_t)(ip - istart);
}

/* ---- libzstd BIT_DStream, literally (only for Huffman weights, where the
 * overflow timing decides the number of weights) ---- */

typedef struct {
	uint64_t c;
	unsigned n;
	size_t ptr; /* offsets from start */
	const uint8_t *start;
} bitd;

enum { BIT_UNFINISHED, BIT_END_OF_BUFFER, BIT_COMPLETED, BIT_OVERFLOW };

static int bitd_init(bitd *b, const uint8_t *src, size_t n)
{
	if (n < 1)
		return -1;
	b->start = src;
	uint8_t last = src[n - 1];
	if (!last)
		return -1;
	if (n >= 8) {
		b->ptr = n - 8;
		b->c = codec_le64(src + b->ptr);
		b->n = 8 - highbit(last);
	} else {
		b->ptr = 0;
		b->c = 0;
		for (size_t i = 0; i < n; i++)
			b->c |= (uint64_t)src[i] << (8 * i);
		b->n = 8 - highbit(last) + (unsigned)(8 - n) * 8;
	}
	return 0;
}

static uint64_t bitd_read(bitd *b, unsigned nb)
{
	/* BIT_getMiddleBits(c, 64 - n - nb, nb) with libzstd's wrap-around. */
	unsigned start = (64u - b->n - nb) & 63;
	uint64_t v = nb ? (b->c >> start) & (~0ull >> (64 - nb)) : 0;
	b->n += nb;
	return v;
}

static int bitd_reload(bitd *b)
{
	if (b->n > 64)
		return BIT_OVERFLOW;
	if (b->ptr >= 8) {
		b->ptr -= b->n >> 3;
		b->n &= 7;
		b->c = codec_le64(b->start + b->ptr);
		return BIT_UNFINISHED;
	}
	if (b->ptr == 0)
		return b->n < 64 ? BIT_END_OF_BUFFER : BIT_COMPLETED;
	size_t k = b->n >> 3;
	int r = BIT_UNFINISHED;
	if (k > b->ptr) {
		k = b->ptr;
		r = BIT_END_OF_BUFFER;
	}
	b->ptr -= k;
	b->n -= (unsigned)k * 8;
	b->c = codec_le64(b->start + b->ptr);
	return r;
}

/* FSE_decompress_wksp_body + FSE_decompress_usingDTable_generic for the
 * Huffman weights (max 255 values, table log <= 6): count or -1. */
static int fse_weights(uint8_t *out, const uint8_t *src, size_t n)
{
	int16_t norm[256];
	unsigned maxsv = 255, log;
	size_t h = read_ncount(norm, &maxsv, &log, src, n);
	if (h == NCOUNT_ERR || log > 6)
		return -1;
	zseq dt[64];
	fse_build(dt, norm, maxsv, log, NULL, NULL);
	bitd b;
	if (bitd_init(&b, src + h, n - h) < 0)
		return -1;
	unsigned s1 = (unsigned)bitd_read(&b, log);
	bitd_reload(&b);
	unsigned s2 = (unsigned)bitd_read(&b, log);
	bitd_reload(&b);
	if (bitd_reload(&b) == BIT_OVERFLOW)
		return -1;
#define SYM(st) (sym = (uint8_t)dt[st].base, st = dt[st].next + (unsigned)bitd_read(&b, dt[st].nb), sym)
	uint8_t sym;
	unsigned op = 0;
	const unsigned omax = 255, olimit = omax - 3;
	for (; (bitd_reload(&b) == BIT_UNFINISHED) & (op < olimit); op += 4) {
		out[op] = SYM(s1);
		out[op + 1] = SYM(s2);
		out[op + 2] = SYM(s1);
		out[op + 3] = SYM(s2);
	}
	for (;;) {
		if (op > omax - 2)
			return -1;
		out[op++] = SYM(s1);
		if (bitd_reload(&b) == BIT_OVERFLOW) {
			out[op++] = SYM(s2);
			break;
		}
		if (op > omax - 2)
			return -1;
		out[op++] = SYM(s2);
		if (bitd_reload(&b) == BIT_OVERFLOW) {
			out[op++] = SYM(s1);
			break;
		}
	}
#undef SYM
	return (int)op;
}

/* ---- Huffman (X1 tables, at most 12 bits) ---- */

enum { HUF_MAX_LOG = 12 };

/* HUF_readStats + HUF_readDTableX1: bytes used by the description, or -1.
 * Entries are symbol | nbBits << 8. */
static int huf_table(uint16_t *dt, unsigned *logp, const uint8_t *src, size_t n)
{
	uint8_t w[256 + 1];
	size_t isize, osize;
	if (!n)
		return -1;
	isize = src[0];
	if (isize >= 128) {
		osize = isize - 127;
		isize = (osize + 1) / 2;
		if (isize + 1 > n)
			return -1;
		for (size_t i = 0; i < osize; i += 2) {
			w[i] = src[1 + i / 2] >> 4;
			w[i + 1] = src[1 + i / 2] & 15;
		}
	} else {
		if (isize + 1 > n)
			return -1;
		int r = fse_weights(w, src + 1, isize);
		if (r < 0)
			return -1;
		osize = (size_t)r;
	}
	uint32_t rank[HUF_MAX_LOG + 2] = {0}, total = 0;
	for (size_t i = 0; i < osize; i++) {
		if (w[i] > HUF_MAX_LOG)
			return -1;
		rank[w[i]]++;
		total += (1u << w[i]) >> 1;
	}
	if (!total)
		return -1;
	unsigned log = highbit(total) + 1;
	if (log > HUF_MAX_LOG)
		return -1;
	uint32_t rest = (1u << log) - total;
	if ((1u << highbit(rest)) != rest)
		return -1;
	unsigned lastw = highbit(rest) + 1;
	w[osize] = (uint8_t)lastw;
	rank[lastw]++;
	if (rank[1] < 2 || (rank[1] & 1))
		return -1;
	size_t nsym = osize + 1;
	uint32_t start[HUF_MAX_LOG + 2];
	uint32_t pos = 0;
	for (unsigned k = 1; k <= log; k++) {
		start[k] = pos;
		pos += rank[k] << (k - 1);
	}
	for (size_t s = 0; s < nsym; s++) {
		unsigned k = w[s];
		if (!k)
			continue;
		uint16_t e = (uint16_t)(s | (log + 1 - k) << 8);
		for (uint32_t j = 0; j < 1u << (k - 1); j++)
			dt[start[k] + j] = e;
		start[k] += 1u << (k - 1);
	}
	*logp = log;
	return (int)(isize + 1);
}

/* Backward bitstream with exact consumption accounting; reads past the
 * start yield garbage but no undefined behaviour, and the final check
 * (every bit consumed exactly) rejects such streams. */
typedef struct {
	uint64_t c;
	unsigned n;
	size_t off;
	const uint8_t *start;
} zbr;

static inline int zbr_init(zbr *b, const uint8_t *src, size_t n)
{
	bitd t;
	if (bitd_init(&t, src, n) < 0)
		return -1;
	b->c = t.c, b->n = t.n, b->off = t.ptr, b->start = src;
	return 0;
}

static inline void zbr_reload(zbr *b)
{
	if (b->n > 64)
		return;
	if (b->off >= 8) {
		b->off -= b->n >> 3;
		b->n &= 7;
	} else if (b->off) {
		size_t k = b->n >> 3;
		if (k > b->off)
			k = b->off;
		b->off -= k;
		b->n -= (unsigned)k * 8;
	} else {
		return;
	}
	b->c = codec_le64(b->start + b->off);
}

static inline uint64_t zbr_peek(const zbr *b, unsigned nb)
{
	return ((b->c << (b->n & 63)) >> 1) >> (63 - nb);
}

static inline uint64_t zbr_read(zbr *b, unsigned nb)
{
	uint64_t v = zbr_peek(b, nb);
	b->n += nb;
	return v;
}

static inline bool zbr_end(const zbr *b)
{
	return b->off == 0 && b->n == 64;
}

#define HUF_SYM(b, dt, log, out)                                                                   \
	do {                                                                                       \
		uint16_t e_ = (dt)[zbr_peek(&(b), log)];                                           \
		*(out)++ = (uint8_t)e_;                                                            \
		(b).n += e_ >> 8;                                                                  \
	} while (0)

/* Decodes count symbols from one stream; 0 when it was consumed exactly. */
static int huf_stream(const uint16_t *dt, unsigned log, const uint8_t *src, size_t n, uint8_t *out, size_t count)
{
	zbr b;
	if (zbr_init(&b, src, n) < 0)
		return -1;
	uint8_t *end = out + count;
	while (end - out >= 4 && b.off >= 8) {
		zbr_reload(&b);
		HUF_SYM(b, dt, log, out);
		HUF_SYM(b, dt, log, out);
		HUF_SYM(b, dt, log, out);
		HUF_SYM(b, dt, log, out);
	}
	while (out < end) {
		zbr_reload(&b);
		HUF_SYM(b, dt, log, out);
	}
	zbr_reload(&b);
	return zbr_end(&b) ? 0 : -1;
}

static int huf_4streams(const uint16_t *dt, unsigned log, const uint8_t *src, size_t n, uint8_t *out, size_t count)
{
	if (n < 10 || count < 6)
		return -1;
	size_t l1 = codec_le16(src), l2 = codec_le16(src + 2), l3 = codec_le16(src + 4);
	if (l1 + l2 + l3 + 6 > n)
		return -1;
	size_t l4 = n - 6 - l1 - l2 - l3, seg = (count + 3) / 4;
	const uint8_t *s1 = src + 6, *s2 = s1 + l1, *s3 = s2 + l2, *s4 = s3 + l3;
	zbr b1, b2, b3, b4;
	if (zbr_init(&b1, s1, l1) < 0 || zbr_init(&b2, s2, l2) < 0 || zbr_init(&b3, s3, l3) < 0 ||
	    zbr_init(&b4, s4, l4) < 0)
		return -1;
	uint8_t *o1 = out, *o2 = out + seg, *o3 = o2 + seg, *o4 = o3 + seg;
	uint8_t *const e1 = o2, *const e2 = o3, *const e3 = o4, *const e4 = out + count;
	/* Interleaved while every stream has a full container and every
	 * segment needs at least 4 more symbols. */
	while (b1.off >= 8 && b2.off >= 8 && b3.off >= 8 && b4.off >= 8 && e3 - o3 >= 4 && e4 - o4 >= 4) {
		zbr_reload(&b1);
		zbr_reload(&b2);
		zbr_reload(&b3);
		zbr_reload(&b4);
		for (int i = 0; i < 4; i++) {
			HUF_SYM(b1, dt, log, o1);
			HUF_SYM(b2, dt, log, o2);
			HUF_SYM(b3, dt, log, o3);
			HUF_SYM(b4, dt, log, o4);
		}
	}
	zbr *bs[4] = {&b1, &b2, &b3, &b4};
	uint8_t *os[4] = {o1, o2, o3, o4}, *es[4] = {e1, e2, e3, e4};
	for (int k = 0; k < 4; k++) {
		zbr *b = bs[k];
		uint8_t *o = os[k];
		while (o < es[k]) {
			zbr_reload(b);
			HUF_SYM(*b, dt, log, o);
		}
		zbr_reload(b);
		if (!zbr_end(b))
			return -1;
	}
	return 0;
}

/* ---- decoder state ---- */

enum { Z_MAGIC, Z_SKIP_SIZE, Z_SKIP, Z_FHD, Z_HDR, Z_BHDR, Z_BLOCK, Z_CHECKSUM };

typedef struct {
	st_codec_state base;
	int state;
	bool first;
	bool skippable;
	size_t k;
	codec_acc acc;
	/* frame */
	uint8_t fhd;
	bool has_fcs, checksum;
	uint64_t fcs, window, fprod;
	size_t block_max;
	st_xxh64_state xxh;
	uint64_t skip;
	/* block */
	bool last;
	unsigned btype;
	size_t bsize;
	/* entropy, persistent within a frame */
	bool have_huf, fse_entropy;
	unsigned huf_log;
	uint16_t huf[1 << HUF_MAX_LOG];
	zseq ll_t[1 << LL_LOG], of_t[1 << OF_LOG], ml_t[1 << ML_LOG];
	const zseq *ll, *of, *ml;
	unsigned ll_log, of_log, ml_log;
	zseq ll_rle, of_rle, ml_rle;
	uint64_t rep[3];
	/* output */
	uint8_t *win;
	size_t cap, wpos;
	uint8_t lit[BLOCK_MAX + SLACK];
} zs;

static zseq ll_def[1 << 6], ml_def[1 << 6], of_def[1 << 5];

static void build_defaults(void)
{
	for (unsigned i = 0; i <= MAX_OF; i++) {
		of_bits[i] = (uint8_t)i;
		of_base[i] = i < 2 ? i : (1u << i) - 3;
	}
	fse_build(ll_def, ll_norm, MAX_LL, 6, ll_base, ll_bits);
	fse_build(ml_def, ml_norm, MAX_ML, 6, ml_base, ml_bits);
	fse_build(of_def, of_norm, 28, 5, of_base, of_bits);
}

static void zs_free(st_codec_state *s)
{
	zs *z = (zs *)s;
	codec_acc_free(&z->acc);
	free(z->win);
	free(z);
}

static int fail(zs *z, st_codec_error e)
{
	z->base.err = e;
	return STEP_MORE;
}

/* Sequence table for one of LL/OF/ML: 0 ok (*used bytes), -1 corrupt. */
static int seq_table(zs *z, unsigned mode, const uint8_t *src, size_t n, size_t *used, zseq *space, zseq *rle,
		     const zseq **tab, unsigned *logp, const zseq *def, unsigned deflog, unsigned max, unsigned maxlog,
		     const uint32_t *basev, const uint8_t *bitsv)
{
	*used = 0;
	switch (mode) {
	case 0:
		*tab = def;
		*logp = deflog;
		return 0;
	case 1:
		if (!n || src[0] > max)
			return -1;
		rle->base = basev[src[0]];
		rle->bits = bitsv[src[0]];
		rle->nb = 0;
		rle->next = 0;
		*tab = rle;
		*logp = 0;
		*used = 1;
		return 0;
	case 2: {
		int16_t norm[MAX_ML + 1];
		unsigned log, maxsv = max;
		size_t h = read_ncount(norm, &maxsv, &log, src, n);
		if (h == NCOUNT_ERR || log > maxlog)
			return -1;
		fse_build(space, norm, maxsv, log, basev, bitsv);
		*tab = space;
		*logp = log;
		*used = h;
		return 0;
	}
	default:
		return z->fse_entropy ? 0 : -1;
	}
}

static inline void copy_match(uint8_t *d, size_t off, size_t len)
{
	const uint8_t *s = d - off;
	uint8_t *end = d + len;
	if (off >= 16) {
		do {
			memcpy(d, s, 16);
			d += 16;
			s += 16;
		} while (d < end);
	} else if (off >= 8) {
		do {
			memcpy(d, s, 8);
			d += 8;
			s += 8;
		} while (d < end);
	} else if (off == 1) {
		memset(d, *s, len);
	} else {
		size_t m = off * ((8 + off - 1) / off), k = m < len ? m : len;
		for (size_t i = 0; i < k; i++)
			d[i] = s[i];
		d += k;
		s = d - m;
		while (d < end) {
			memcpy(d, s, 8);
			d += 8;
			s += 8;
		}
	}
}

/* Decodes a compressed block into win + wpos: produced size, or -1. */
static ptrdiff_t compressed_block(zs *z, const uint8_t *blk, size_t bsize)
{
	size_t bmax = z->block_max;
	if (bsize < 2)
		return -1;
	unsigned ltype = blk[0] & 3, sf = (blk[0] >> 2) & 3;
	size_t lsize, used;
	const uint8_t *lit = z->lit;
	if (ltype < 2) {
		size_t lh;
		if (sf == 1) {
			lh = 2;
			lsize = codec_le16(blk) >> 4;
		} else if (sf == 3) {
			lh = 3;
			if (bsize < (ltype ? 4u : 3u))
				return -1;
			lsize = (blk[0] | (size_t)blk[1] << 8 | (size_t)blk[2] << 16) >> 4;
		} else {
			lh = 1;
			lsize = blk[0] >> 3;
		}
		if (ltype == 1 && sf == 1 && bsize < 3)
			return -1;
		if (lsize > bmax)
			return -1;
		if (ltype == 0) {
			if (lh + lsize > bsize)
				return -1;
			memcpy(z->lit, blk + lh, lsize);
			used = lh + lsize;
		} else {
			memset(z->lit, blk[lh], lsize);
			used = lh + 1;
		}
	} else {
		if (ltype == 3 && !z->have_huf)
			return -1;
		if (bsize < 5)
			return -1;
		uint32_t lhc = codec_le32(blk);
		size_t lh, csize;
		bool single = sf == 0;
		if (sf < 2) {
			lh = 3;
			lsize = (lhc >> 4) & 0x3FF;
			csize = (lhc >> 14) & 0x3FF;
		} else if (sf == 2) {
			lh = 4;
			lsize = (lhc >> 4) & 0x3FFF;
			csize = lhc >> 18;
		} else {
			lh = 5;
			lsize = (lhc >> 4) & 0x3FFFF;
			csize = (lhc >> 22) + ((size_t)blk[4] << 10);
		}
		if (lsize > bmax || (!single && lsize < 6) || csize + lh > bsize)
			return -1;
		const uint8_t *src = blk + lh;
		size_t sn = csize;
		if (ltype == 2) {
			if (!single && !sn)
				return -1;
			int h = huf_table(z->huf, &z->huf_log, src, sn);
			if (h < 0 || (size_t)h >= sn)
				return -1;
			src += h;
			sn -= (size_t)h;
		}
		int r = single ? huf_stream(z->huf, z->huf_log, src, sn, z->lit, lsize)
			       : huf_4streams(z->huf, z->huf_log, src, sn, z->lit, lsize);
		if (r < 0)
			return -1;
		z->have_huf = true;
		used = lh + csize;
	}
	/* Sequences section. */
	const uint8_t *ip = blk + used, *const iend = blk + bsize;
	if (ip >= iend)
		return -1;
	size_t nseq = *ip++;
	if (nseq > 0x7F) {
		if (nseq == 0xFF) {
			if (iend - ip < 2)
				return -1;
			nseq = codec_le16(ip) + 0x7F00u;
			ip += 2;
		} else {
			if (ip >= iend)
				return -1;
			nseq = ((nseq - 0x80) << 8) + *ip++;
		}
	}
	uint8_t *const ostart = z->win + z->wpos, *op = ostart, *const oend = ostart + bmax;
	const uint8_t *lp = lit, *const lend = lit + lsize;
	if (nseq) {
		if (ip >= iend || (*ip & 3))
			return -1;
		unsigned m = *ip++;
		size_t u;
		if (seq_table(z, m >> 6, ip, (size_t)(iend - ip), &u, z->ll_t, &z->ll_rle, &z->ll, &z->ll_log, ll_def,
			      6, MAX_LL, LL_LOG, ll_base, ll_bits) < 0)
			return -1;
		ip += u;
		if (seq_table(z, (m >> 4) & 3, ip, (size_t)(iend - ip), &u, z->of_t, &z->of_rle, &z->of, &z->of_log,
			      of_def, 5, MAX_OF, OF_LOG, of_base, of_bits) < 0)
			return -1;
		ip += u;
		if (seq_table(z, (m >> 2) & 3, ip, (size_t)(iend - ip), &u, z->ml_t, &z->ml_rle, &z->ml, &z->ml_log,
			      ml_def, 6, MAX_ML, ML_LOG, ml_base, ml_bits) < 0)
			return -1;
		ip += u;
		z->fse_entropy = true;
		zbr b;
		if (zbr_init(&b, ip, (size_t)(iend - ip)) < 0)
			return -1;
		const zseq *const llt = z->ll, *const oft = z->of, *const mlt = z->ml;
		size_t sll = zbr_read(&b, z->ll_log);
		zbr_reload(&b);
		size_t sof = zbr_read(&b, z->of_log);
		zbr_reload(&b);
		size_t sml = zbr_read(&b, z->ml_log);
		zbr_reload(&b);
		uint64_t r0 = z->rep[0], r1 = z->rep[1], r2 = z->rep[2];
		const uint64_t hist0 = z->fprod, window = z->window;
		for (size_t i = 0; i < nseq; i++) {
			zseq ld = llt[sll], od = oft[sof], md = mlt[sml];
			uint64_t off;
			if (od.bits > 1) {
				off = od.base + zbr_read(&b, od.bits);
				r2 = r1, r1 = r0, r0 = off;
			} else {
				unsigned ll0 = ld.base == 0;
				if (od.bits == 0) {
					off = ll0 ? r1 : r0;
					r1 = ll0 ? r0 : r1;
					r0 = off;
				} else {
					unsigned idx = od.base + ll0 + (unsigned)zbr_read(&b, 1);
					uint64_t t = idx == 3 ? r0 - 1 : idx == 1 ? r1 : idx == 2 ? r2 : r0;
					t -= !t;
					if (idx != 1)
						r2 = r1;
					r1 = r0;
					r0 = off = t;
				}
			}
			size_t ml = md.base + (size_t)zbr_read(&b, md.bits);
			if (od.bits + md.bits + ld.bits >= 31)
				zbr_reload(&b);
			size_t ll = ld.base + (size_t)zbr_read(&b, ld.bits);
			if (i + 1 < nseq) {
				sll = ld.next + (size_t)zbr_read(&b, ld.nb);
				sml = md.next + (size_t)zbr_read(&b, md.nb);
				sof = od.next + (size_t)zbr_read(&b, od.nb);
			}
			zbr_reload(&b);
			/* execute */
			if (ll > (size_t)(lend - lp) || ll + ml > (size_t)(oend - op))
				return -1;
			const uint8_t *ls = lp;
			uint8_t *d = op, *de = op + ll;
			while (d < de) {
				memcpy(d, ls, 16);
				d += 16;
				ls += 16;
			}
			op += ll;
			lp += ll;
			uint64_t have = hist0 + (uint64_t)(op - ostart);
			if (off > have || off > window)
				return -1;
			copy_match(op, (size_t)off, ml);
			op += ml;
		}
		if (!zbr_end(&b))
			return -1;
		z->rep[0] = r0, z->rep[1] = r1, z->rep[2] = r2;
	} else if (ip != iend) {
		return -1;
	}
	size_t rest = (size_t)(lend - lp);
	if (rest > (size_t)(oend - op))
		return -1;
	memcpy(op, lp, rest);
	op += rest;
	return op - ostart;
}

/* Room for one more block after wpos: grow up to twice the window, then
 * slide keeping the window. */
static void make_room(zs *z)
{
	size_t need = z->wpos + BLOCK_MAX + SLACK;
	if (need <= z->cap)
		return;
	size_t hist = z->window < WINDOW_LIMIT ? (size_t)z->window : WINDOW_LIMIT;
	size_t limit = hist + (hist > (1u << 20) ? hist : (1u << 20)) + BLOCK_MAX + SLACK;
	if (z->cap < limit) {
		size_t ncap = z->cap * 2 > need ? z->cap * 2 : need;
		if (ncap > limit && need <= limit)
			ncap = limit;
		if (ncap >= need) {
			z->win = st_xrealloc(z->win, ncap);
			z->cap = ncap;
			return;
		}
	}
	size_t keep = z->wpos < hist ? z->wpos : hist;
	memmove(z->win, z->win + z->wpos - keep, keep);
	z->wpos = keep;
}

static int zs_step(st_codec *c, st_codec_state *s)
{
	zs *z = (zs *)s;
	const uint8_t *p;
	for (;;) {
		switch (z->state) {
		case Z_MAGIC: {
			static const uint8_t zmagic[4] = {0x28, 0xB5, 0x2F, 0xFD}, smagic[4] = {0x50, 0x2A, 0x4D, 0x18};
			if (z->k == 0) {
				if (!c->avail_in)
					return c->in_end && !z->first ? STEP_DONE : STEP_INPUT;
				uint8_t b = *c->next_in;
				if (b == 0x28)
					z->skippable = false;
				else if ((b & 0xF0) == 0x50)
					z->skippable = true;
				else
					return fail(z, ST_CODEC_ECORRUPT);
				c->next_in++;
				c->avail_in--;
				z->k = 1;
			}
			int r = codec_magic(c, &z->k, z->skippable ? smagic : zmagic, 4);
			if (r < 0)
				return fail(z, ST_CODEC_ECORRUPT);
			if (!r)
				return STEP_INPUT;
			z->k = 0;
			z->state = z->skippable ? Z_SKIP_SIZE : Z_FHD;
			break;
		}
		case Z_SKIP_SIZE:
			if (!(p = codec_gather(c, &z->acc, 4)))
				return STEP_INPUT;
			z->skip = codec_le32(p);
			z->state = Z_SKIP;
			break;
		case Z_SKIP: {
			size_t n = c->avail_in < z->skip ? c->avail_in : (size_t)z->skip;
			c->next_in += n;
			c->avail_in -= n;
			z->skip -= n;
			if (z->skip)
				return STEP_INPUT;
			z->first = false;
			z->state = Z_MAGIC;
			break;
		}
		case Z_FHD:
			if (!(p = codec_gather(c, &z->acc, 1)))
				return STEP_INPUT;
			z->fhd = p[0];
			z->state = Z_HDR;
			break;
		case Z_HDR: {
			static const unsigned dsz[4] = {0, 1, 2, 4}, fsz[4] = {0, 2, 4, 8};
			unsigned fhd = z->fhd, single = (fhd >> 5) & 1;
			unsigned fcsn = fsz[fhd >> 6] ? fsz[fhd >> 6] : single;
			size_t len = !single + dsz[fhd & 3] + fcsn;
			if (!(p = codec_gather(c, &z->acc, len)))
				return STEP_INPUT;
			if (fhd & 0x08)
				return fail(z, ST_CODEC_ECORRUPT);
			uint32_t dict = 0;
			uint64_t fcs = 0;
			const uint8_t *q = p + !single;
			for (unsigned i = 0; i < dsz[fhd & 3]; i++)
				dict |= (uint32_t)q[i] << (8 * i);
			q += dsz[fhd & 3];
			for (unsigned i = 0; i < fcsn; i++)
				fcs |= (uint64_t)q[i] << (8 * i);
			if (fcsn == 2)
				fcs += 256;
			if (dict)
				return fail(z, ST_CODEC_EDICT);
			uint64_t window;
			if (single) {
				window = fcs;
			} else {
				unsigned exp = p[0] >> 3, mant = p[0] & 7;
				window = 1ull << (10 + exp);
				window += (window >> 3) * mant;
			}
			if (window > WINDOW_LIMIT)
				return fail(z, ST_CODEC_EWINDOW);
			z->has_fcs = fcsn != 0;
			z->fcs = fcs;
			z->window = window;
			z->block_max = window < BLOCK_MAX ? (size_t)window : BLOCK_MAX;
			z->checksum = (fhd >> 2) & 1;
			z->fprod = 0;
			z->have_huf = z->fse_entropy = false;
			z->rep[0] = 1, z->rep[1] = 4, z->rep[2] = 8;
			st_xxh64_init(&z->xxh, 0);
			z->state = Z_BHDR;
			break;
		}
		case Z_BHDR: {
			if (!(p = codec_gather(c, &z->acc, 3)))
				return STEP_INPUT;
			uint32_t h = p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16;
			z->last = h & 1;
			z->btype = (h >> 1) & 3;
			z->bsize = h >> 3;
			if (z->btype == 3)
				return fail(z, ST_CODEC_ECORRUPT);
			if (z->btype == 1 ? (1 > z->block_max || z->bsize > z->block_max) : z->bsize > z->block_max)
				return fail(z, ST_CODEC_ECORRUPT);
			z->state = Z_BLOCK;
			break;
		}
		case Z_BLOCK: {
			size_t need = z->btype == 1 ? 1 : z->bsize;
			if (!(p = codec_gather(c, &z->acc, need)))
				return STEP_INPUT;
			make_room(z);
			ptrdiff_t n;
			if (z->btype == 0) {
				memcpy(z->win + z->wpos, p, z->bsize);
				n = (ptrdiff_t)z->bsize;
			} else if (z->btype == 1) {
				memset(z->win + z->wpos, p[0], z->bsize);
				n = (ptrdiff_t)z->bsize;
			} else {
				n = compressed_block(z, p, z->bsize);
				if (n < 0)
					return fail(z, ST_CODEC_ECORRUPT);
			}
			uint64_t total = z->fprod + (uint64_t)n;
			if (z->has_fcs && (total > z->fcs || (z->last && total != z->fcs)))
				return fail(z, ST_CODEC_ECORRUPT);
			if (z->checksum)
				st_xxh64_update(&z->xxh, z->win + z->wpos, (size_t)n);
			z->base.pend = z->win + z->wpos;
			z->base.pend_n = (size_t)n;
			z->wpos += (size_t)n;
			z->fprod = total;
			if (z->last) {
				z->state = z->checksum ? Z_CHECKSUM : Z_MAGIC;
				if (!z->checksum)
					z->first = false;
			} else {
				z->state = Z_BHDR;
			}
			return STEP_MORE;
		}
		case Z_CHECKSUM:
			if (!(p = codec_gather(c, &z->acc, 4)))
				return STEP_INPUT;
			if (codec_le32(p) != (uint32_t)st_xxh64_digest(&z->xxh))
				return fail(z, ST_CODEC_ECHECKSUM);
			z->first = false;
			z->state = Z_MAGIC;
			break;
		}
	}
}

st_codec_state *codec_zstd_new(void)
{
	static pthread_once_t once = PTHREAD_ONCE_INIT;
	pthread_once(&once, build_defaults);
	zs *z = st_xcalloc(1, sizeof *z);
	z->base.step = zs_step;
	z->base.free = zs_free;
	z->first = true;
	return &z->base;
}
