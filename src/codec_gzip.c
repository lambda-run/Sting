/* codec_gzip.c - gzip (RFC 1952) members over DEFLATE (RFC 1951).
 *
 * Semantics shared with the Go build (which frames gzip itself and inflates
 * with Go's compress/flate), so the decoder reproduces compress/flate
 * exactly, including where an error is detected and which bytes were
 * written before it:
 *   - Huffman codes must be complete, except a single code of length 1;
 *     an empty code is accepted and fails on its first use.
 *   - A symbol is decoded only once max(min code length, its length) bits
 *     are available, where the literal/length code's minimum is raised to
 *     the end-of-block code's length (Go's huffSym/h1.min). So truncation
 *     inside a block yields exactly the bytes Go yields.
 *   - Distances beyond the member's output (or 32 KiB) are corrupt; every
 *     byte decoded before an error, including part of a stored block, is
 *     output.
 *   - Framing: 1f 8b compared byte by byte, the other 8 fixed header bytes
 *     read whole, then CM != 8 or reserved FLG bits are corrupt; FEXTRA,
 *     FNAME, FCOMMENT unbounded; FHCRC, then CRC32 and ISIZE of the
 *     trailer are checksum mismatches; after a member, end of input is the
 *     end, anything else must start a member.
 *
 * Speed: 64-bit bit buffer refilled 8 bytes at a time, 10-bit/8-bit root
 * tables with subtables, word-wise match copies, all while at least 8
 * input bytes remain; the exact (Go-equivalent) bit-by-bit path runs only
 * near the end of the available input and for block headers. Whole bytes
 * the fast loop loaded but did not use go back to the input, so a
 * member's span ends exactly at its trailer.
 */
#include <pthread.h>
#include <stdlib.h>

#include "codec_internal.h"

/* Table entries: [3:0] code length, [7:4] extra bits (or subtable index
 * bits), [10:8] type, [31:16] value (literal byte, base length, base
 * distance, code-length symbol or subtable offset). */
enum { T_LIT, T_LEN, T_EOB, T_SUB, T_BAD, T_DIST, T_VAL };
#define E_L(e) ((e) & 15u)
#define E_X(e) (((e) >> 4) & 15u)
#define E_T(e) (((e) >> 8) & 7u)
#define E_V(e) ((e) >> 16)
#define ENT(t, l, x, v) ((uint32_t)(v) << 16 | (uint32_t)(t) << 8 | (uint32_t)(x) << 4 | (uint32_t)(l))

enum { LIT_ROOT = 10, DIST_ROOT = 8, CL_ROOT = 7 };
/* Root table plus subtables. A complete code has at most 143 (lit/len) or
 * 15 (distance) root prefixes with longer codes, each subtable at most
 * 2^(15-root) entries. */
#define LIT_TAB ((1 << LIT_ROOT) + 143 * (1 << (15 - LIT_ROOT)))
#define DIST_TAB ((1 << DIST_ROOT) + 15 * (1 << (15 - DIST_ROOT)))

static const uint16_t len_base[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
				      31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t len_extra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
				      2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t dist_base[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,    65,    97,    129,
				       193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t dist_extra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
static const uint8_t clen_order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

enum { K_LIT, K_DIST, K_CLEN };

static uint32_t entry(int kind, unsigned sym, unsigned len)
{
	if (kind == K_CLEN)
		return ENT(T_VAL, len, 0, sym);
	if (kind == K_DIST)
		return sym < 30 ? ENT(T_DIST, len, dist_extra[sym], dist_base[sym]) : ENT(T_BAD, len, 0, 0);
	if (sym < 256)
		return ENT(T_LIT, len, 0, sym);
	if (sym == 256)
		return ENT(T_EOB, len, 0, 0);
	if (sym < 286)
		return ENT(T_LEN, len, len_extra[sym - 257], len_base[sym - 257]);
	return ENT(T_BAD, len, 0, 0); /* fixed-code symbols 286, 287 */
}

/* Builds a decoding table with Go's huffmanDecoder.init acceptance:
 * -1 when the code is over-subscribed or incomplete (except a single code
 * of length 1). Unused entries decode as T_BAD with length 0. */
static int build(uint32_t *tab, int root, const uint8_t *lens, unsigned n, int kind, unsigned *minp)
{
	unsigned count[16] = {0}, min = 0, max = 0;
	for (unsigned i = 0; i < n; i++) {
		unsigned l = lens[i];
		if (!l)
			continue;
		if (!min || l < min)
			min = l;
		if (l > max)
			max = l;
		count[l]++;
	}
	unsigned size = 1u << root;
	for (unsigned i = 0; i < size; i++)
		tab[i] = ENT(T_BAD, 0, 0, 0);
	*minp = min;
	if (!max)
		return 0;
	unsigned code = 0, next[16] = {0};
	for (unsigned l = min; l <= max; l++) {
		code <<= 1;
		next[l] = code;
		code += count[l];
	}
	if (code != 1u << max && !(code == 1 && max == 1))
		return -1;
	uint16_t rev[288];
	uint8_t maxl[1 << LIT_ROOT] = {0};
	uint16_t suboff[1 << LIT_ROOT];
	for (unsigned i = 0; i < n; i++) {
		unsigned l = lens[i];
		if (!l)
			continue;
		unsigned c = next[l]++, r = 0;
		for (unsigned b = 0; b < l; b++)
			r |= ((c >> b) & 1) << (l - 1 - b);
		rev[i] = (uint16_t)r;
		if (l > (unsigned)root && l > maxl[r & (size - 1)])
			maxl[r & (size - 1)] = (uint8_t)l;
	}
	unsigned off = size;
	for (unsigned p = 0; p < size; p++) {
		if (!maxl[p])
			continue;
		unsigned sb = maxl[p] - (unsigned)root;
		tab[p] = ENT(T_SUB, 0, sb, off);
		suboff[p] = (uint16_t)off;
		off += 1u << sb;
	}
	for (unsigned i = 0; i < n; i++) {
		unsigned l = lens[i];
		if (!l)
			continue;
		uint32_t e = entry(kind, i, l);
		unsigned r = rev[i];
		if (l <= (unsigned)root) {
			for (unsigned j = r; j < size; j += 1u << l)
				tab[j] = e;
		} else {
			unsigned p = r & (size - 1), sb = maxl[p] - (unsigned)root;
			for (unsigned j = r >> root; j < 1u << sb; j += 1u << (l - (unsigned)root))
				tab[suboff[p] + j] = e;
		}
	}
	return 0;
}

static uint32_t fixed_lt[LIT_TAB], fixed_dt[DIST_TAB];
static unsigned fixed_lmin, fixed_dmin;
static pthread_once_t fixed_once = PTHREAD_ONCE_INIT;

static void build_fixed(void)
{
	uint8_t l[288];
	memset(l, 8, 144);
	memset(l + 144, 9, 112);
	memset(l + 256, 7, 24);
	memset(l + 280, 8, 8);
	build(fixed_lt, LIT_ROOT, l, 288, K_LIT, &fixed_lmin);
	memset(l, 5, 32);
	build(fixed_dt, DIST_ROOT, l, 32, K_DIST, &fixed_dmin);
}

/* ---- state ---- */

enum {
	G_MAGIC, G_FIXED, G_XLEN, G_EXTRA, G_NAME, G_COMMENT, G_HCRC,
	I_HEADER, I_STORED_HDR, I_STORED_COPY, I_TABLE_HDR, I_CLEN, I_LENS, I_LENS_EXTRA,
	I_BLOCK, I_LEN_EXTRA, I_DIST, I_DIST_EXTRA, G_TRAILER,
};

/* Window: 32 KiB history + 1 MiB of fresh output per slide. */
enum { HIST = 32768, WBUF = HIST + (1 << 20), WSLACK = 258 + 8 };

typedef struct {
	st_codec_state base;
	int state;
	bool first;  /* no member completed yet */
	bool final;  /* current block is the last */
	uint64_t bitbuf;
	unsigned bitcnt;
	/* framing */
	uint8_t hdr[10];
	unsigned k;          /* bytes of the current field gathered */
	unsigned xlen;
	uint32_t hcrc;
	uint8_t flg;
	uint64_t member_start;
	/* inflate */
	const uint32_t *lt, *dt;
	unsigned lmin, dmin, clmin;
	unsigned nlit, ndist, nclen, nlens;
	unsigned rep, repval, repbits;
	unsigned stored;     /* stored bytes left */
	unsigned mlen, mx;   /* pending match length / extra bits */
	unsigned mdist;
	uint8_t lens[320];
	uint32_t clt[1 << CL_ROOT];
	uint32_t ltab[LIT_TAB], dtab[DIST_TAB];
	/* output */
	uint8_t *win;
	size_t wpos, wbase, pub, crcpos;
	uint32_t crc;
	uint32_t isize;
} gz;

static void gz_free(st_codec_state *s)
{
	gz *g = (gz *)s;
	free(g->win);
	free(g);
}

/* Pull one input byte into the bit buffer. */
static inline bool pull(gz *g, st_codec *c)
{
	if (!c->avail_in)
		return false;
	g->bitbuf |= (uint64_t)*c->next_in++ << g->bitcnt;
	c->avail_in--;
	g->bitcnt += 8;
	return true;
}

static inline bool need(gz *g, st_codec *c, unsigned n)
{
	while (g->bitcnt < n)
		if (!pull(g, c))
			return false;
	return true;
}

static inline unsigned take(gz *g, unsigned n)
{
	unsigned v = (unsigned)(g->bitbuf & ((1ull << n) - 1));
	g->bitbuf >>= n;
	g->bitcnt -= n;
	return v;
}

/* Next whole byte: whole bytes still in the bit buffer come first. */
static inline bool getbyte(gz *g, st_codec *c, uint8_t *b)
{
	if (g->bitcnt >= 8) {
		*b = (uint8_t)take(g, 8);
		return true;
	}
	if (!c->avail_in)
		return false;
	*b = *c->next_in++;
	c->avail_in--;
	return true;
}

/* Input position of the next unread byte. */
static uint64_t gz_pos(gz *g, st_codec *c)
{
	return codec_inpos(c) - g->bitcnt / 8;
}

/* Go's huffSym: 1 decoded (*out), 0 needs input, -1 corrupt. */
static int slow_sym(gz *g, st_codec *c, const uint32_t *tab, unsigned root, unsigned min, uint32_t *out)
{
	unsigned want = min;
	for (;;) {
		if (!need(g, c, want))
			return 0;
		uint32_t e = tab[g->bitbuf & ((1u << root) - 1)];
		if (E_T(e) == T_SUB)
			e = tab[E_V(e) + ((g->bitbuf >> root) & ((1u << E_X(e)) - 1))];
		unsigned l = E_L(e);
		if (l > g->bitcnt) {
			want = l;
			continue;
		}
		if (E_T(e) == T_BAD)
			return -1;
		take(g, l);
		*out = e;
		return 1;
	}
}

static inline void copy_match(uint8_t *d, size_t dist, unsigned len)
{
	const uint8_t *s = d - dist;
	uint8_t *end = d + len;
	if (dist >= 8) {
		do {
			memcpy(d, s, 8);
			d += 8;
			s += 8;
		} while (d < end);
	} else if (dist == 1) {
		memset(d, *s, len);
	} else {
		/* Repeat the period byte-wise up to a multiple m >= 8 of it, then
		 * copy words at distance m. */
		size_t m = dist * ((8 + dist - 1) / dist);
		size_t n = m < len ? m : len;
		for (size_t i = 0; i < n; i++)
			d[i] = s[i];
		d += n;
		s = d - m;
		while (d < end) {
			memcpy(d, s, 8);
			d += 8;
			s += 8;
		}
	}
}

/* The fast loop: 1 end of block, 0 out of input margin or window space,
 * -1 corrupt. */
static int fast(gz *g, st_codec *c)
{
	if (c->avail_in < 8)
		return 0;
	const uint8_t *in = c->next_in, *const in0 = in, *const in_end = in + c->avail_in - 8;
	uint8_t *const w = g->win;
	size_t wp = g->wpos;
	const size_t wlim = WBUF - WSLACK, wbase = g->wbase;
	uint64_t bb = g->bitbuf;
	unsigned bc = g->bitcnt;
	const uint32_t *const lt = g->lt, *const dt = g->dt;
	const uint64_t lmask = (1u << LIT_ROOT) - 1, dmask = (1u << DIST_ROOT) - 1;
	int r = 0;
#define REFILL()                                                                                   \
	do {                                                                                       \
		bb |= codec_le64(in) << bc;                                                        \
		in += (63 - bc) >> 3;                                                              \
		bc |= 56;                                                                          \
	} while (0)
	while (in <= in_end && wp <= wlim) {
		REFILL();
		uint32_t e = lt[bb & lmask];
		if (E_T(e) == T_LIT) {
			bb >>= E_L(e);
			bc -= E_L(e);
			w[wp++] = (uint8_t)E_V(e);
			e = lt[bb & lmask];
			if (E_T(e) == T_LIT) {
				bb >>= E_L(e);
				bc -= E_L(e);
				w[wp++] = (uint8_t)E_V(e);
				continue;
			}
			if (in > in_end)
				break;
			REFILL();
		}
		if (E_T(e) == T_SUB)
			e = lt[E_V(e) + ((bb >> LIT_ROOT) & ((1u << E_X(e)) - 1))];
		unsigned t = E_T(e);
		bb >>= E_L(e);
		bc -= E_L(e);
		if (t == T_LIT) {
			w[wp++] = (uint8_t)E_V(e);
			continue;
		}
		if (t != T_LEN) {
			r = t == T_EOB ? 1 : -1;
			break;
		}
		unsigned len = E_V(e) + (unsigned)(bb & ((1u << E_X(e)) - 1));
		bb >>= E_X(e);
		bc -= E_X(e);
		e = dt[bb & dmask];
		if (E_T(e) == T_SUB)
			e = dt[E_V(e) + ((bb >> DIST_ROOT) & ((1u << E_X(e)) - 1))];
		if (E_T(e) != T_DIST) {
			r = -1;
			break;
		}
		bb >>= E_L(e);
		bc -= E_L(e);
		size_t dist = E_V(e) + (size_t)(bb & ((1u << E_X(e)) - 1));
		bb >>= E_X(e);
		bc -= E_X(e);
		if (dist > wp - wbase) {
			r = -1;
			break;
		}
		copy_match(w + wp, dist, len);
		wp += len;
	}
#undef REFILL
	/* Give back whole bytes loaded in this call but not used. */
	size_t back = bc >> 3, used = (size_t)(in - in0);
	if (back > used)
		back = used;
	in -= back;
	bc -= (unsigned)back * 8;
	bb &= bc ? (~0ull >> (64 - bc)) : 0;
	c->avail_in -= (size_t)(in - in0);
	c->next_in = in;
	g->bitbuf = bb;
	g->bitcnt = bc;
	g->wpos = wp;
	return r;
}

/* CRC and size over output not yet summed. */
static void sum_output(gz *g)
{
	size_t n = g->wpos - g->crcpos;
	g->crc = st_crc32(g->crc, g->win + g->crcpos, n);
	g->isize += (uint32_t)n;
	g->crcpos = g->wpos;
}

static int publish(gz *g, int ret)
{
	sum_output(g);
	g->base.pend = g->win + g->pub;
	g->base.pend_n = g->wpos - g->pub;
	g->pub = g->wpos;
	return ret;
}

static int corrupt(gz *g, st_codec_error e)
{
	g->base.err = e;
	return publish(g, STEP_MORE);
}

static void start_member(gz *g)
{
	g->state = I_HEADER;
	g->crc = 0;
	g->isize = 0;
	g->wbase = g->wpos;
}

static int gz_step(st_codec *c, st_codec_state *s)
{
	gz *g = (gz *)s;
	/* Slide: every published byte has been delivered. */
	if (WBUF - g->wpos < (1 << 16)) {
		size_t drop = g->wpos - HIST;
		memmove(g->win, g->win + drop, HIST);
		g->wpos = g->pub = g->crcpos = HIST;
		g->wbase = g->wbase > drop ? g->wbase - drop : 0;
	}
	for (;;) {
		uint8_t b;
		uint32_t e;
		int r;
		switch (g->state) {
		case G_MAGIC: {
			static const uint8_t magic[2] = {0x1f, 0x8b};
			if (g->k == 0) {
				if (g->bitcnt < 8 && !c->avail_in)
					return publish(g, c->in_end && !g->first ? STEP_DONE : STEP_INPUT);
				g->member_start = gz_pos(g, c);
			}
			while (g->k < 2) {
				if (g->bitcnt >= 8 ? (g->bitbuf & 0xff) != magic[g->k]
						   : c->avail_in && *c->next_in != magic[g->k])
					return corrupt(g, ST_CODEC_ECORRUPT);
				if (!getbyte(g, c, &g->hdr[g->k]))
					return publish(g, STEP_INPUT);
				g->k++;
			}
			g->state = G_FIXED;
			break;
		}
		case G_FIXED:
			while (g->k < 10) {
				if (!getbyte(g, c, &g->hdr[g->k]))
					return publish(g, STEP_INPUT);
				g->k++;
			}
			if (g->hdr[2] != 8 || (g->hdr[3] & 0xe0))
				return corrupt(g, ST_CODEC_ECORRUPT);
			g->flg = g->hdr[3];
			g->hcrc = st_crc32(0, g->hdr, 10);
			g->k = 0;
			g->state = G_XLEN;
			break;
		case G_XLEN:
			if (!(g->flg & 4)) {
				g->state = G_NAME;
				break;
			}
			while (g->k < 2) {
				if (!getbyte(g, c, &g->hdr[g->k]))
					return publish(g, STEP_INPUT);
				g->k++;
			}
			g->hcrc = st_crc32(g->hcrc, g->hdr, 2);
			g->xlen = codec_le16(g->hdr);
			g->state = G_EXTRA;
			break;
		case G_EXTRA:
			while (g->xlen && g->bitcnt >= 8) {
				b = (uint8_t)take(g, 8);
				g->hcrc = st_crc32(g->hcrc, &b, 1);
				g->xlen--;
			}
			if (g->xlen) {
				size_t n = c->avail_in < g->xlen ? c->avail_in : g->xlen;
				g->hcrc = st_crc32(g->hcrc, c->next_in, n);
				c->next_in += n;
				c->avail_in -= n;
				g->xlen -= (unsigned)n;
				if (g->xlen)
					return publish(g, STEP_INPUT);
			}
			g->state = G_NAME;
			break;
		case G_NAME:
		case G_COMMENT:
			if (g->flg & (g->state == G_NAME ? 8 : 16)) {
				bool nul = false;
				while (!nul && g->bitcnt >= 8) {
					b = (uint8_t)take(g, 8);
					g->hcrc = st_crc32(g->hcrc, &b, 1);
					nul = b == 0;
				}
				if (!nul) {
					const uint8_t *z = memchr(c->next_in, 0, c->avail_in);
					size_t n = z ? (size_t)(z - c->next_in) + 1 : c->avail_in;
					g->hcrc = st_crc32(g->hcrc, c->next_in, n);
					c->next_in += n;
					c->avail_in -= n;
					if (!z)
						return publish(g, STEP_INPUT);
				}
			}
			g->k = 0;
			g->state = g->state == G_NAME ? G_COMMENT : G_HCRC;
			break;
		case G_HCRC:
			if (g->flg & 2) {
				while (g->k < 2) {
					if (!getbyte(g, c, &g->hdr[g->k]))
						return publish(g, STEP_INPUT);
					g->k++;
				}
				if (codec_le16(g->hdr) != (g->hcrc & 0xffff))
					return corrupt(g, ST_CODEC_ECHECKSUM);
			}
			start_member(g);
			break;
		case I_HEADER:
			if (!need(g, c, 3))
				return publish(g, STEP_INPUT);
			g->final = take(g, 1);
			switch (take(g, 2)) {
			case 0: g->state = I_STORED_HDR; g->k = 0; take(g, g->bitcnt & 7); break;
			case 1:
				pthread_once(&fixed_once, build_fixed);
				g->lt = fixed_lt;
				g->dt = fixed_dt;
				g->lmin = fixed_lmin;
				g->dmin = fixed_dmin;
				g->state = I_BLOCK;
				break;
			case 2: g->state = I_TABLE_HDR; break;
			default: return corrupt(g, ST_CODEC_ECORRUPT);
			}
			break;
		case I_STORED_HDR:
			while (g->k < 4) {
				if (!getbyte(g, c, &g->hdr[g->k]))
					return publish(g, STEP_INPUT);
				g->k++;
			}
			if (codec_le16(g->hdr) != (uint16_t)~codec_le16(g->hdr + 2))
				return corrupt(g, ST_CODEC_ECORRUPT);
			g->stored = codec_le16(g->hdr);
			g->state = I_STORED_COPY;
			break;
		case I_STORED_COPY:
			while (g->stored) {
				if (WBUF - g->wpos <= WSLACK)
					return publish(g, STEP_MORE);
				if (g->bitcnt >= 8) {
					g->win[g->wpos++] = (uint8_t)take(g, 8);
					g->stored--;
					continue;
				}
				size_t n = g->stored;
				if (n > c->avail_in)
					n = c->avail_in;
				if (n > WBUF - WSLACK - g->wpos)
					n = WBUF - WSLACK - g->wpos;
				if (!n)
					return publish(g, STEP_INPUT);
				memcpy(g->win + g->wpos, c->next_in, n);
				g->wpos += n;
				c->next_in += n;
				c->avail_in -= n;
				g->stored -= (unsigned)n;
			}
			goto block_end;
		case I_TABLE_HDR:
			if (!need(g, c, 14))
				return publish(g, STEP_INPUT);
			g->nlit = (unsigned)(g->bitbuf & 31) + 257;
			g->ndist = (unsigned)((g->bitbuf >> 5) & 31) + 1;
			g->nclen = (unsigned)((g->bitbuf >> 10) & 15) + 4;
			if (g->nlit > 286 || g->ndist > 30)
				return corrupt(g, ST_CODEC_ECORRUPT);
			take(g, 14);
			memset(g->lens, 0, 19);
			g->k = 0;
			g->state = I_CLEN;
			break;
		case I_CLEN:
			while (g->k < g->nclen) {
				if (!need(g, c, 3))
					return publish(g, STEP_INPUT);
				g->lens[clen_order[g->k++]] = (uint8_t)take(g, 3);
			}
			if (build(g->clt, CL_ROOT, g->lens, 19, K_CLEN, &g->clmin) < 0)
				return corrupt(g, ST_CODEC_ECORRUPT);
			g->nlens = 0;
			g->state = I_LENS;
			break;
		case I_LENS:
			while (g->nlens < g->nlit + g->ndist) {
				r = slow_sym(g, c, g->clt, CL_ROOT, g->clmin, &e);
				if (r <= 0)
					return r ? corrupt(g, ST_CODEC_ECORRUPT) : publish(g, STEP_INPUT);
				unsigned x = E_V(e);
				if (x < 16) {
					g->lens[g->nlens++] = (uint8_t)x;
					continue;
				}
				if (x == 16) {
					if (!g->nlens)
						return corrupt(g, ST_CODEC_ECORRUPT);
					g->rep = 3, g->repbits = 2, g->repval = g->lens[g->nlens - 1];
				} else if (x == 17) {
					g->rep = 3, g->repbits = 3, g->repval = 0;
				} else {
					g->rep = 11, g->repbits = 7, g->repval = 0;
				}
				g->state = I_LENS_EXTRA;
				break;
			}
			if (g->state == I_LENS_EXTRA)
				break;
			if (build(g->ltab, LIT_ROOT, g->lens, g->nlit, K_LIT, &g->lmin) < 0 ||
			    build(g->dtab, DIST_ROOT, g->lens + g->nlit, g->ndist, K_DIST, &g->dmin) < 0)
				return corrupt(g, ST_CODEC_ECORRUPT);
			if (g->lmin < g->lens[256])
				g->lmin = g->lens[256];
			g->lt = g->ltab;
			g->dt = g->dtab;
			g->state = I_BLOCK;
			break;
		case I_LENS_EXTRA:
			if (!need(g, c, g->repbits))
				return publish(g, STEP_INPUT);
			g->rep += take(g, g->repbits);
			if (g->nlens + g->rep > g->nlit + g->ndist)
				return corrupt(g, ST_CODEC_ECORRUPT);
			memset(g->lens + g->nlens, (int)g->repval, g->rep);
			g->nlens += g->rep;
			g->state = I_LENS;
			break;
		case I_BLOCK:
			if (WBUF - g->wpos < WSLACK)
				return publish(g, STEP_MORE);
			r = fast(g, c);
			if (r < 0)
				return corrupt(g, ST_CODEC_ECORRUPT);
			if (r > 0)
				goto block_end;
			if (WBUF - g->wpos < WSLACK)
				return publish(g, STEP_MORE);
			r = slow_sym(g, c, g->lt, LIT_ROOT, g->lmin, &e);
			if (r <= 0)
				return r ? corrupt(g, ST_CODEC_ECORRUPT) : publish(g, STEP_INPUT);
			if (E_T(e) == T_LIT) {
				g->win[g->wpos++] = (uint8_t)E_V(e);
				break;
			}
			if (E_T(e) == T_EOB)
				goto block_end;
			g->mlen = E_V(e);
			g->mx = E_X(e);
			g->state = I_LEN_EXTRA;
			break;
		case I_LEN_EXTRA:
			if (!need(g, c, g->mx))
				return publish(g, STEP_INPUT);
			g->mlen += take(g, g->mx);
			g->state = I_DIST;
			break;
		case I_DIST:
			r = slow_sym(g, c, g->dt, DIST_ROOT, g->dmin, &e);
			if (r <= 0)
				return r ? corrupt(g, ST_CODEC_ECORRUPT) : publish(g, STEP_INPUT);
			g->mdist = E_V(e);
			g->mx = E_X(e);
			g->state = I_DIST_EXTRA;
			break;
		case I_DIST_EXTRA:
			if (!need(g, c, g->mx))
				return publish(g, STEP_INPUT);
			g->mdist += take(g, g->mx);
			if (g->mdist > g->wpos - g->wbase)
				return corrupt(g, ST_CODEC_ECORRUPT);
			copy_match(g->win + g->wpos, g->mdist, g->mlen);
			g->wpos += g->mlen;
			g->state = I_BLOCK;
			break;
		case G_TRAILER:
			while (g->k < 8) {
				if (!getbyte(g, c, &g->hdr[g->k]))
					return publish(g, STEP_INPUT);
				g->k++;
			}
			sum_output(g);
			if (codec_le32(g->hdr) != g->crc || codec_le32(g->hdr + 4) != g->isize)
				return corrupt(g, ST_CODEC_ECHECKSUM);
			c->member_start = g->member_start;
			c->member_end = gz_pos(g, c);
			g->first = false;
			g->k = 0;
			g->state = G_MAGIC;
			return publish(g, STEP_MEMBER);
		}
		continue;
	block_end:
		if (g->final) {
			take(g, g->bitcnt & 7);
			g->k = 0;
			g->state = G_TRAILER;
		} else {
			g->state = I_HEADER;
		}
	}
}

st_codec_state *codec_gzip_new(void)
{
	gz *g = st_xcalloc(1, sizeof *g);
	g->base.step = gz_step;
	g->base.free = gz_free;
	g->first = true;
	g->win = st_xmalloc(WBUF);
	return &g->base;
}
