/* codec_check.c - CRC-32 (IEEE, reflected: gzip/xz), CRC-64 (ECMA-182,
 * reflected: xz), the MSB-first CRC-32 of bzip2, and XXH64 (zstd).
 * CRC-32 and CRC-64 use slicing-by-8 over tables built once per process.
 */
#include <pthread.h>

#include "codec_internal.h"

static uint32_t crc32_tab[8][256];
static uint64_t crc64_tab[8][256];
static uint32_t bz_tab[256];
static pthread_once_t tables_once = PTHREAD_ONCE_INIT;

static void build_tables(void)
{
	for (uint32_t i = 0; i < 256; i++) {
		uint32_t c = i;
		uint64_t d = i;
		uint32_t b = i << 24;
		for (int k = 0; k < 8; k++) {
			c = c & 1 ? (c >> 1) ^ 0xEDB88320u : c >> 1;
			d = d & 1 ? (d >> 1) ^ 0xC96C5795D7870F42ull : d >> 1;
			b = b & 0x80000000u ? (b << 1) ^ 0x04C11DB7u : b << 1;
		}
		crc32_tab[0][i] = c;
		crc64_tab[0][i] = d;
		bz_tab[i] = b;
	}
	for (int t = 1; t < 8; t++) {
		for (int i = 0; i < 256; i++) {
			uint32_t c = crc32_tab[t - 1][i];
			crc32_tab[t][i] = (c >> 8) ^ crc32_tab[0][c & 0xff];
			uint64_t d = crc64_tab[t - 1][i];
			crc64_tab[t][i] = (d >> 8) ^ crc64_tab[0][d & 0xff];
		}
	}
}

uint32_t st_crc32(uint32_t crc, const void *buf, size_t n)
{
	pthread_once(&tables_once, build_tables);
	const uint8_t *p = buf;
	uint32_t c = ~crc;
	for (; n >= 8; n -= 8, p += 8) {
		uint32_t lo = codec_le32(p) ^ c, hi = codec_le32(p + 4);
		c = crc32_tab[7][lo & 0xff] ^ crc32_tab[6][(lo >> 8) & 0xff] ^ crc32_tab[5][(lo >> 16) & 0xff] ^
		    crc32_tab[4][lo >> 24] ^ crc32_tab[3][hi & 0xff] ^ crc32_tab[2][(hi >> 8) & 0xff] ^
		    crc32_tab[1][(hi >> 16) & 0xff] ^ crc32_tab[0][hi >> 24];
	}
	while (n--)
		c = (c >> 8) ^ crc32_tab[0][(c ^ *p++) & 0xff];
	return ~c;
}

uint64_t st_crc64(uint64_t crc, const void *buf, size_t n)
{
	pthread_once(&tables_once, build_tables);
	const uint8_t *p = buf;
	uint64_t c = ~crc;
	for (; n >= 8; n -= 8, p += 8) {
		uint64_t v = codec_le64(p) ^ c;
		c = crc64_tab[7][v & 0xff] ^ crc64_tab[6][(v >> 8) & 0xff] ^ crc64_tab[5][(v >> 16) & 0xff] ^
		    crc64_tab[4][(v >> 24) & 0xff] ^ crc64_tab[3][(v >> 32) & 0xff] ^
		    crc64_tab[2][(v >> 40) & 0xff] ^ crc64_tab[1][(v >> 48) & 0xff] ^ crc64_tab[0][v >> 56];
	}
	while (n--)
		c = (c >> 8) ^ crc64_tab[0][(c ^ *p++) & 0xff];
	return ~c;
}

uint32_t st_crc32_bzip2(uint32_t crc, const void *buf, size_t n)
{
	pthread_once(&tables_once, build_tables);
	const uint8_t *p = buf;
	uint32_t c = ~crc;
	while (n--)
		c = (c << 8) ^ bz_tab[(c >> 24) ^ *p++];
	return ~c;
}

/* ---- XXH64 (xxHash specification, 64-bit variant) ---- */

#define P64_1 0x9E3779B185EBCA87ull
#define P64_2 0xC2B2AE3D27D4EB4Full
#define P64_3 0x165667B19E3779F9ull
#define P64_4 0x85EBCA77C2B2AE63ull
#define P64_5 0x27D4EB2F165667C5ull

static inline uint64_t rotl64(uint64_t x, int r)
{
	return (x << r) | (x >> (64 - r));
}

static inline uint64_t xxh_round(uint64_t acc, uint64_t in)
{
	acc += in * P64_2;
	acc = rotl64(acc, 31);
	return acc * P64_1;
}

static inline uint64_t xxh_merge(uint64_t acc, uint64_t v)
{
	acc ^= xxh_round(0, v);
	return acc * P64_1 + P64_4;
}

void st_xxh64_init(st_xxh64_state *h, uint64_t seed)
{
	memset(h, 0, sizeof *h);
	h->seed = seed;
	h->v[0] = seed + P64_1 + P64_2;
	h->v[1] = seed + P64_2;
	h->v[2] = seed;
	h->v[3] = seed - P64_1;
}

void st_xxh64_update(st_xxh64_state *h, const void *buf, size_t n)
{
	const uint8_t *p = buf;
	h->total += n;
	if (h->memsize + n < 32) {
		memcpy(h->mem + h->memsize, p, n);
		h->memsize += (uint32_t)n;
		return;
	}
	if (h->memsize) {
		size_t k = 32 - h->memsize;
		memcpy(h->mem + h->memsize, p, k);
		for (int i = 0; i < 4; i++)
			h->v[i] = xxh_round(h->v[i], codec_le64(h->mem + 8 * i));
		p += k;
		n -= k;
		h->memsize = 0;
	}
	uint64_t v0 = h->v[0], v1 = h->v[1], v2 = h->v[2], v3 = h->v[3];
	for (; n >= 32; n -= 32, p += 32) {
		v0 = xxh_round(v0, codec_le64(p));
		v1 = xxh_round(v1, codec_le64(p + 8));
		v2 = xxh_round(v2, codec_le64(p + 16));
		v3 = xxh_round(v3, codec_le64(p + 24));
	}
	h->v[0] = v0, h->v[1] = v1, h->v[2] = v2, h->v[3] = v3;
	memcpy(h->mem, p, n);
	h->memsize = (uint32_t)n;
}

uint64_t st_xxh64_digest(const st_xxh64_state *h)
{
	uint64_t acc;
	if (h->total >= 32) {
		acc = rotl64(h->v[0], 1) + rotl64(h->v[1], 7) + rotl64(h->v[2], 12) + rotl64(h->v[3], 18);
		for (int i = 0; i < 4; i++)
			acc = xxh_merge(acc, h->v[i]);
	} else {
		acc = h->seed + P64_5;
	}
	acc += h->total;
	const uint8_t *p = h->mem;
	size_t n = h->memsize;
	for (; n >= 8; n -= 8, p += 8) {
		acc ^= xxh_round(0, codec_le64(p));
		acc = rotl64(acc, 27) * P64_1 + P64_4;
	}
	if (n >= 4) {
		acc ^= (uint64_t)codec_le32(p) * P64_1;
		acc = rotl64(acc, 23) * P64_2 + P64_3;
		p += 4;
		n -= 4;
	}
	while (n--) {
		acc ^= *p++ * P64_5;
		acc = rotl64(acc, 11) * P64_1;
	}
	acc ^= acc >> 33;
	acc *= P64_2;
	acc ^= acc >> 29;
	acc *= P64_3;
	acc ^= acc >> 32;
	return acc;
}

uint64_t st_xxh64(const void *p, size_t n, uint64_t seed)
{
	st_xxh64_state h;
	st_xxh64_init(&h, seed);
	st_xxh64_update(&h, p, n);
	return st_xxh64_digest(&h);
}
