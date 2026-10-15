/* test_codec.c - decoders (env design, "Decoder contract"): checksums,
 * every file of the pinned conformance suites with its expected result
 * written out per file (zstd golden-decompression(-errors), xz tests/files
 * including the .lz/.lzma files, which are not xz, bzip2 sample1-3), each
 * decoded whole and fed one byte at a time with tiny output buffers, prefix
 * truncations, gzip framing and DEFLATE edge cases (Go compress/flate
 * semantics), member spans, hand-built zstd frames and patched xz headers.
 * The suites live in the main checkout's reference/ram-env/repos
 * (STING_RAM_ENV_REPOS overrides); missing files fail the test.
 */
#include "sting/codec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sting/http.h"

static int failures;
#define CHECK(c)                                                                          \
	do {                                                                              \
		if (!(c)) {                                                               \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                                       \
		}                                                                         \
	} while (0)

#define REPOS_DEFAULT "../../reference/ram-env/repos"
#define TESTDATA "tests/testdata/codec/"

static const char *repos(void)
{
	const char *r = getenv("STING_RAM_ENV_REPOS");
	return r && *r ? r : REPOS_DEFAULT;
}

static uint8_t *slurp(const char *path, size_t *n)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	size_t cap = 1 << 16, len = 0;
	uint8_t *p = malloc(cap);
	size_t r;
	while ((r = fread(p + len, 1, cap - len, f)) > 0) {
		len += r;
		if (len == cap)
			p = realloc(p, cap *= 2);
	}
	fclose(f);
	*n = len;
	return p;
}

static uint8_t *slurp_repo(const char *rel, size_t *n)
{
	char path[1024];
	snprintf(path, sizeof path, "%s/%s", repos(), rel);
	uint8_t *p = slurp(path, n);
	if (!p)
		fprintf(stderr, "test_codec: cannot read %s\n", path);
	return p;
}

/* ---- running a decoder ---- */

typedef struct {
	st_codec_error err; /* ST_CODEC_OK when it ended cleanly */
	uint8_t *out;
	size_t n, cap;
	uint64_t spans[16][2];
	int nspans;
} result;

static void result_free(result *r)
{
	free(r->out);
	memset(r, 0, sizeof *r);
}

/* Decodes in[0..n) feeding ichunk input bytes and offering ochunk output
 * bytes per call (0 = all; a negative-free pseudo-random size when rnd). */
static void run(st_codec_format f, const uint8_t *in, size_t n, size_t ichunk, size_t ochunk, unsigned rnd,
		result *r)
{
	memset(r, 0, sizeof *r);
	r->cap = 1 << 16;
	r->out = malloc(r->cap);
	st_codec c;
	st_codec_init(&c, f);
	uint8_t obuf[1 << 16];
	size_t pos = 0;
	unsigned seed = rnd ? rnd : 1;
	for (;;) {
		size_t ok = ochunk ? ochunk : sizeof obuf;
		if (rnd) {
			seed = seed * 1103515245u + 12345u;
			ok = 1 + (seed >> 16) % 300;
		}
		c.next_out = obuf;
		c.avail_out = ok;
		st_codec_status s = st_codec_decode(&c);
		size_t got = (size_t)(c.next_out - obuf);
		if (r->n + got > r->cap) {
			while (r->n + got > r->cap)
				r->cap *= 2;
			r->out = realloc(r->out, r->cap);
		}
		memcpy(r->out + r->n, obuf, got);
		r->n += got;
		if (s == ST_CODEC_NEED_INPUT) {
			size_t k = ichunk ? ichunk : n - pos;
			if (rnd) {
				seed = seed * 1103515245u + 12345u;
				k = 1 + (seed >> 16) % 50;
			}
			if (k > n - pos)
				k = n - pos;
			c.next_in = in + pos;
			c.avail_in = k;
			pos += k;
			c.in_end = pos == n;
		} else if (s == ST_CODEC_MEMBER_END) {
			if (r->nspans < 16) {
				r->spans[r->nspans][0] = c.member_start;
				r->spans[r->nspans][1] = c.member_end;
				r->nspans++;
			}
		} else if (s == ST_CODEC_DONE) {
			CHECK(c.total_out == r->n);
			CHECK(c.total_in == n);
			r->err = ST_CODEC_OK;
			break;
		} else if (s == ST_CODEC_ERROR) {
			CHECK(c.total_out == r->n);
			r->err = c.error;
			break;
		}
	}
	st_codec_end(&c);
}

static void sha_hex(const uint8_t *p, size_t n, char hex[65])
{
	uint8_t d[32];
	if (st_sha256(p, n, d) < 0) {
		fprintf(stderr, "test_codec: %s\n", st_errmsg());
		failures++;
		memset(d, 0, sizeof d);
	}
	for (int i = 0; i < 32; i++)
		snprintf(hex + 2 * i, 3, "%02x", d[i]);
}

static bool same(const result *a, const result *b)
{
	return a->err == b->err && a->n == b->n && !memcmp(a->out, b->out, a->n);
}

/* ---- checksums ---- */

static void test_checksums(void)
{
	const char *s = "123456789";
	CHECK(st_crc32(0, s, 9) == 0xCBF43926u);
	CHECK(st_crc64(0, s, 9) == 0x995DC9BBDF1939FAull);
	CHECK(st_crc32_bzip2(0, s, 9) == 0xFC891918u);
	CHECK(st_xxh64("", 0, 0) == 0xEF46DB3751D8E999ull);
	CHECK(st_xxh64("a", 1, 0) == 0xD24EC4F1A98C6E5Bull);
	CHECK(st_xxh64("abc", 3, 0) == 0x44BC2CF5AD770999ull);
	/* Running values over any split equal the one-shot value. */
	uint8_t buf[1000];
	for (size_t i = 0; i < sizeof buf; i++)
		buf[i] = (uint8_t)(i * 7 + (i >> 3));
	uint32_t c32 = st_crc32(0, buf, sizeof buf), b32 = st_crc32_bzip2(0, buf, sizeof buf);
	uint64_t c64 = st_crc64(0, buf, sizeof buf), x64 = st_xxh64(buf, sizeof buf, 0);
	uint8_t sha[32];
	CHECK(st_sha256(buf, sizeof buf, sha) == 0);
	for (size_t cut = 0; cut <= sizeof buf; cut += 37) {
		CHECK(st_crc32(st_crc32(0, buf, cut), buf + cut, sizeof buf - cut) == c32);
		CHECK(st_crc32_bzip2(st_crc32_bzip2(0, buf, cut), buf + cut, sizeof buf - cut) == b32);
		CHECK(st_crc64(st_crc64(0, buf, cut), buf + cut, sizeof buf - cut) == c64);
		st_xxh64_state h;
		st_xxh64_init(&h, 0);
		for (size_t i = 0; i < cut; i += 13)
			st_xxh64_update(&h, buf + i, cut - i < 13 ? cut - i : 13);
		st_xxh64_update(&h, buf + cut, sizeof buf - cut);
		CHECK(st_xxh64_digest(&h) == x64);
		st_sha256_ctx *sc = st_sha256_new();
		CHECK(sc != NULL);
		if (sc) {
			uint8_t d[32];
			st_sha256_update(sc, buf, cut);
			st_sha256_update(sc, buf + cut, sizeof buf - cut);
			CHECK(st_sha256_final(sc, d) == 0 && !memcmp(d, sha, 32));
			st_sha256_free(sc);
		}
	}
	CHECK(st_xxh64(buf, sizeof buf, 0) != st_xxh64(buf, sizeof buf, 1));
}

/* ---- the conformance suites ---- */

#define EMPTY "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"
#define ZSTD "facebook__zstd/tests/"
#define XZ "tukaani-project__xz/tests/files/"
#define OK ST_CODEC_OK
#define ETRUNCATED ST_CODEC_ETRUNCATED
#define ECHECKSUM ST_CODEC_ECHECKSUM
#define ECORRUPT ST_CODEC_ECORRUPT
#define ECHECK ST_CODEC_ECHECK
#define EFILTER ST_CODEC_EFILTER

/* Expected per file: the error (OK = decodes), the bytes written before the
 * end or the error, and their SHA-256. xz good-* outputs equal xz 5.6.4/5.8.1
 * -dc, zstd golden outputs zstd 1.5.7 -dc, bzip2 samples their .ref files;
 * the .lz/.lzma files are lzip/LZMA-alone files, not xz, so corrupt input. */
static const struct {
	const char *fmt, *path;
	st_codec_error err;
	size_t n;
	const char *sha;
} suite[] = {
	{"zstd", ZSTD "golden-decompression/block-128k.zst", OK, 131068, "672003418993584239ec5c79232de911699178ad820cd3ca9779abbfe7f7ba7d"},
	{"zstd", ZSTD "golden-decompression/empty-block.zst", OK, 0, EMPTY},
	{"zstd", ZSTD "golden-decompression/rle-first-block.zst", OK, 1048576, "30e14955ebf1352266dc2ff8067e68104607e750abb9d3b36582b8af909fcb58"},
	{"zstd", ZSTD "golden-decompression/zeroSeq_2B.zst", OK, 13, "03ba204e50d126e4674c005e04d82e84c21366780af1f43bd54a37816b6ab340"},
	{"zstd", ZSTD "golden-decompression-errors/off0.bin.zst", ECORRUPT, 0, EMPTY},
	{"zstd", ZSTD "golden-decompression-errors/truncated_huff_state.zst", ECORRUPT, 0, EMPTY},
	{"zstd", ZSTD "golden-decompression-errors/zeroSeq_extraneous.zst", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-0-backward_size.xz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-0-empty-truncated.xz", ETRUNCATED, 0, EMPTY},
	{"xz", XZ "bad-0-footer_magic.xz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-0-header_magic.xz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-0-nonempty_index.xz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-0cat-alone.xz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-0cat-header_magic.xz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-0catpad-empty.xz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-0pad-empty.xz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-1-block_header-1.xz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-1-block_header-2.xz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-1-block_header-3.xz", ECHECKSUM, 0, EMPTY},
	{"xz", XZ "bad-1-block_header-4.xz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-1-block_header-5.xz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-1-block_header-6.xz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-1-check-crc32-2.xz", ECHECKSUM, 13, "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046"},
	{"xz", XZ "bad-1-check-crc32.xz", ECHECKSUM, 13, "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046"},
	{"xz", XZ "bad-1-check-crc64.xz", ECHECKSUM, 13, "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046"},
	{"xz", XZ "bad-1-check-sha256.xz", ECHECKSUM, 13, "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046"},
	{"xz", XZ "bad-1-lzma2-1.xz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-1-lzma2-10.xz", ETRUNCATED, 0, EMPTY},
	{"xz", XZ "bad-1-lzma2-11.xz", ECORRUPT, 13, "03ba204e50d126e4674c005e04d82e84c21366780af1f43bd54a37816b6ab340"},
	{"xz", XZ "bad-1-lzma2-2.xz", ECORRUPT, 227, "87c425c7e6cea375425c05079f262f9d678d4428b5c2786d7b9295c58a8f28d6"},
	{"xz", XZ "bad-1-lzma2-3.xz", ECORRUPT, 227, "87c425c7e6cea375425c05079f262f9d678d4428b5c2786d7b9295c58a8f28d6"},
	{"xz", XZ "bad-1-lzma2-4.xz", ECORRUPT, 53, "c99872401800ec21c6c485770526bd864d315144305ef2efb153bf12f6b4f323"},
	{"xz", XZ "bad-1-lzma2-5.xz", ECORRUPT, 53, "c99872401800ec21c6c485770526bd864d315144305ef2efb153bf12f6b4f323"},
	{"xz", XZ "bad-1-lzma2-6.xz", ECORRUPT, 6, "66a045b452102c59d840ec097d59d9467e13a3f34f6494e539ffd32c1bb35f18"},
	{"xz", XZ "bad-1-lzma2-7.xz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-1-lzma2-8.xz", ECORRUPT, 227, "87c425c7e6cea375425c05079f262f9d678d4428b5c2786d7b9295c58a8f28d6"},
	{"xz", XZ "bad-1-lzma2-9.xz", ETRUNCATED, 13, "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046"},
	{"xz", XZ "bad-1-stream_flags-1.xz", ECORRUPT, 13, "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046"},
	{"xz", XZ "bad-1-stream_flags-2.xz", ECHECKSUM, 0, EMPTY},
	{"xz", XZ "bad-1-stream_flags-3.xz", ECHECKSUM, 13, "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046"},
	{"xz", XZ "bad-1-vli-1.xz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-1-vli-2.xz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-2-compressed_data_padding.xz", ECORRUPT, 6, "66a045b452102c59d840ec097d59d9467e13a3f34f6494e539ffd32c1bb35f18"},
	{"xz", XZ "bad-2-index-1.xz", ECORRUPT, 13, "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046"},
	{"xz", XZ "bad-2-index-2.xz", ECORRUPT, 13, "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046"},
	{"xz", XZ "bad-2-index-3.xz", ECORRUPT, 13, "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046"},
	{"xz", XZ "bad-2-index-4.xz", ECHECKSUM, 13, "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046"},
	{"xz", XZ "bad-2-index-5.xz", ECORRUPT, 13, "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046"},
	{"xz", XZ "bad-3-index-uncomp-overflow.xz", ECORRUPT, 13, "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046"},
	{"xz", XZ "good-0-empty.xz", OK, 0, EMPTY},
	{"xz", XZ "good-0cat-empty.xz", OK, 0, EMPTY},
	{"xz", XZ "good-0catpad-empty.xz", OK, 0, EMPTY},
	{"xz", XZ "good-0pad-empty.xz", OK, 0, EMPTY},
	{"xz", XZ "good-1-3delta-lzma2.xz", OK, 457, "a643326fcc1346e96252c48931c32085ac7e3304adebd2e6e25390108c0b649e"},
	{"xz", XZ "good-1-arm64-lzma2-1.xz", OK, 8576, "022bfaefea07d1647ac4ffdebd3a3e511202664207a3cd67f5af5b32e87ef524"},
	{"xz", XZ "good-1-arm64-lzma2-2.xz", OK, 8576, "022bfaefea07d1647ac4ffdebd3a3e511202664207a3cd67f5af5b32e87ef524"},
	{"xz", XZ "good-1-block_header-1.xz", OK, 13, "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046"},
	{"xz", XZ "good-1-block_header-2.xz", OK, 13, "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046"},
	{"xz", XZ "good-1-block_header-3.xz", OK, 13, "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046"},
	{"xz", XZ "good-1-check-crc32.xz", OK, 13, "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046"},
	{"xz", XZ "good-1-check-crc64.xz", OK, 13, "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046"},
	{"xz", XZ "good-1-check-none.xz", OK, 13, "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046"},
	{"xz", XZ "good-1-check-sha256.xz", OK, 13, "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046"},
	{"xz", XZ "good-1-delta-lzma2.tiff.xz", OK, 929138, "ecfff4f7718dc4fcf0c5dba8813c29a2648053f9efbbc17d7946d2c37092885a"},
	{"xz", XZ "good-1-empty-bcj-lzma2.xz", OK, 0, EMPTY},
	{"xz", XZ "good-1-lzma2-1.xz", OK, 457, "a643326fcc1346e96252c48931c32085ac7e3304adebd2e6e25390108c0b649e"},
	{"xz", XZ "good-1-lzma2-2.xz", OK, 457, "a643326fcc1346e96252c48931c32085ac7e3304adebd2e6e25390108c0b649e"},
	{"xz", XZ "good-1-lzma2-3.xz", OK, 457, "a643326fcc1346e96252c48931c32085ac7e3304adebd2e6e25390108c0b649e"},
	{"xz", XZ "good-1-lzma2-4.xz", OK, 457, "a643326fcc1346e96252c48931c32085ac7e3304adebd2e6e25390108c0b649e"},
	{"xz", XZ "good-1-lzma2-5.xz", OK, 0, EMPTY},
	{"xz", XZ "good-2-lzma2.xz", OK, 13, "8e5935e7e13368cd9688fe8f48a0955293676a021562582c7e848dafe13fb046"},
	{"xz", XZ "unsupported-block_header.xz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "unsupported-check.xz", ECHECK, 0, EMPTY},
	{"xz", XZ "unsupported-filter_flags-1.xz", EFILTER, 0, EMPTY},
	{"xz", XZ "unsupported-filter_flags-2.xz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "unsupported-filter_flags-3.xz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-1-v0-uncomp-size.lz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-1-v1-crc32.lz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-1-v1-dict-1.lz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-1-v1-dict-2.lz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-1-v1-magic-1.lz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-1-v1-magic-2.lz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-1-v1-member-size.lz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-1-v1-trailing-magic.lz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-1-v1-uncomp-size.lz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "good-1-v0-trailing-1.lz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "good-1-v0.lz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "good-1-v1-trailing-1.lz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "good-1-v1-trailing-2.lz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "good-1-v1.lz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "good-2-v0-v1.lz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "good-2-v1-v0.lz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "good-2-v1-v1.lz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "unsupported-1-v234.lz", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-too_big_size-with_eopm.lzma", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-too_small_size-without_eopm-1.lzma", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-too_small_size-without_eopm-2.lzma", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-too_small_size-without_eopm-3.lzma", ECORRUPT, 0, EMPTY},
	{"xz", XZ "bad-unknown_size-without_eopm.lzma", ECORRUPT, 0, EMPTY},
	{"xz", XZ "good-known_size-with_eopm.lzma", ECORRUPT, 0, EMPTY},
	{"xz", XZ "good-known_size-without_eopm.lzma", ECORRUPT, 0, EMPTY},
	{"xz", XZ "good-unknown_size-with_eopm.lzma", ECORRUPT, 0, EMPTY},
	{"bzip2", "bzip2/sample1.bz2", OK, 98696, "af423164ec87f495f7d450fee9bdd418c12114cd305de2384fd20b91ba7994c2"},
	{"bzip2", "bzip2/sample2.bz2", OK, 212340, "316ad6713f2c05413e0b9eac132840d092674e7de4138251d3552f98671fcf9a"},
	{"bzip2", "bzip2/sample3.bz2", OK, 120244, "6be9c2bd214924b18db0d57b9a14d6f4eeb0b276cd3a980aed91521cca3199dd"},
};

static void test_suite(void)
{
	for (size_t i = 0; i < ST_ARRAY_LEN(suite); i++) {
		size_t n;
		uint8_t *in = slurp_repo(suite[i].path, &n);
		CHECK(in != NULL);
		if (!in)
			continue;
		st_codec_format f;
		CHECK(st_codec_format_parse(suite[i].fmt, &f) == 0);
		result whole, bytewise, random;
		run(f, in, n, 0, 0, 0, &whole);
		char hex[65];
		sha_hex(whole.out, whole.n, hex);
		if (whole.err != suite[i].err || whole.n != suite[i].n || strcmp(hex, suite[i].sha)) {
			fprintf(stderr, "test_codec: %s: got %s, %zu bytes %s\n", suite[i].path,
				whole.err ? st_codec_strerror(whole.err) : "ok", whole.n, hex);
			failures++;
		}
		/* Streaming must not change anything. Large outputs get one
		 * random-chunk run instead of the byte-at-a-time run. */
		if (n * 1000 >= whole.n || whole.n < (1 << 20)) {
			run(f, in, n, 1, 1, 0, &bytewise);
			CHECK(same(&whole, &bytewise));
			result_free(&bytewise);
		}
		run(f, in, n, 0, 0, (unsigned)i + 7, &random);
		CHECK(same(&whole, &random));
		result_free(&random);
		/* Every proper prefix of a file that decodes is a truncation:
		 * unexpected end of input (or a clean end at a frame/stream
		 * boundary) with a prefix of the output. xz files ending in
		 * stream padding are skipped: a prefix inside the padding is
		 * corrupt by the padding rule. */
		if (whole.err == ST_CODEC_OK && !strstr(suite[i].path, "pad")) {
			size_t step = n > 2000 ? n / 300 : 1;
			for (size_t k = 0; k < n; k += step) {
				result t;
				run(f, in, k, 0, 0, 0, &t);
				CHECK(t.err == ST_CODEC_ETRUNCATED || t.err == ST_CODEC_OK);
				CHECK(t.n <= whole.n && !memcmp(t.out, whole.out, t.n));
				result_free(&t);
			}
		}
		result_free(&whole);
		free(in);
	}
}

/* ---- gzip ---- */

#define TEXT_SHA "af423164ec87f495f7d450fee9bdd418c12114cd305de2384fd20b91ba7994c2"
#define RANDOM_SHA "1b74f4db5b69c9b4bb41776f4409928869399604223aae311a5d72d485d25cc8"

static void expect(st_codec_format f, const uint8_t *in, size_t n, st_codec_error err, const uint8_t *out,
		   size_t outn, int line)
{
	result r;
	run(f, in, n, 0, 0, 0, &r);
	if (r.err != err || r.n != outn || (outn && memcmp(r.out, out, outn))) {
		fprintf(stderr, "%s:%d: got %s with %zu bytes, want %s with %zu bytes\n", __FILE__, line,
			r.err ? st_codec_strerror(r.err) : "ok", r.n, err ? st_codec_strerror(err) : "ok", outn);
		failures++;
	}
	result r1;
	run(f, in, n, 1, 3, 0, &r1);
	CHECK(same(&r, &r1));
	result_free(&r1);
	result_free(&r);
}
#define EXPECT(f, in, n, err, out, outn) expect(f, in, n, err, (const uint8_t *)(out), outn, __LINE__)

/* LSB-first bit writer for hand-built DEFLATE streams. */
typedef struct {
	uint8_t b[512];
	size_t n;
	unsigned bits;
} bw;

static void put(bw *w, unsigned v, unsigned nbits)
{
	for (unsigned i = 0; i < nbits; i++) {
		if (!w->bits)
			w->b[w->n++] = 0;
		w->b[w->n - 1] |= (uint8_t)(((v >> i) & 1) << w->bits);
		w->bits = (w->bits + 1) & 7;
	}
}

/* Huffman codes are sent most significant bit first. */
static void put_code(bw *w, unsigned code, unsigned len)
{
	for (unsigned i = len; i-- > 0;)
		put(w, (code >> i) & 1, 1);
}

/* Fixed literal/length code for symbol s. */
static void put_fixed(bw *w, unsigned s)
{
	if (s < 144)
		put_code(w, 0x30 + s, 8);
	else if (s < 256)
		put_code(w, 0x190 + s - 144, 9);
	else if (s < 280)
		put_code(w, s - 256, 7);
	else
		put_code(w, 0xC0 + s - 280, 8);
}

/* Wraps a DEFLATE stream in a gzip member whose trailer matches `plain`. */
static size_t member(uint8_t *dst, const uint8_t *def, size_t defn, const uint8_t *plain, size_t pn)
{
	static const uint8_t hdr[10] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 3};
	memcpy(dst, hdr, 10);
	memcpy(dst + 10, def, defn);
	uint32_t crc = st_crc32(0, plain, pn), sz = (uint32_t)pn;
	memcpy(dst + 10 + defn, &crc, 4);
	memcpy(dst + 14 + defn, &sz, 4);
	return defn + 18;
}

static void test_deflate_edges(void)
{
	uint8_t g[600];
	size_t n;
	bw w;
	/* Fixed block: 'a', match (3, 1), end: "aaaa". */
	memset(&w, 0, sizeof w);
	put(&w, 1, 1);
	put(&w, 1, 2);
	put_fixed(&w, 'a');
	put_fixed(&w, 257);
	put_code(&w, 0, 5);
	put_fixed(&w, 256);
	n = member(g, w.b, w.n, (const uint8_t *)"aaaa", 4);
	EXPECT(ST_CODEC_GZIP, g, n, ST_CODEC_OK, "aaaa", 4);
	/* The same stream cut inside the match: "a" was decoded. */
	EXPECT(ST_CODEC_GZIP, g, 11, ST_CODEC_ETRUNCATED, "", 0);
	EXPECT(ST_CODEC_GZIP, g, 12, ST_CODEC_ETRUNCATED, "a", 1);
	/* Distance 2 after one byte: too far back. */
	memset(&w, 0, sizeof w);
	put(&w, 1, 1);
	put(&w, 1, 2);
	put_fixed(&w, 'a');
	put_fixed(&w, 257);
	put_code(&w, 1, 5);
	put_fixed(&w, 256);
	n = member(g, w.b, w.n, (const uint8_t *)"a", 1);
	EXPECT(ST_CODEC_GZIP, g, n, ST_CODEC_ECORRUPT, "a", 1);
	/* Fixed literal/length symbol 286 and distance symbol 30. */
	memset(&w, 0, sizeof w);
	put(&w, 1, 1);
	put(&w, 1, 2);
	put_fixed(&w, 'b');
	put_fixed(&w, 286);
	n = member(g, w.b, w.n, (const uint8_t *)"b", 1);
	EXPECT(ST_CODEC_GZIP, g, n, ST_CODEC_ECORRUPT, "b", 1);
	memset(&w, 0, sizeof w);
	put(&w, 1, 1);
	put(&w, 1, 2);
	put_fixed(&w, 'b');
	put_fixed(&w, 257);
	put_code(&w, 30, 5);
	n = member(g, w.b, w.n, (const uint8_t *)"b", 1);
	EXPECT(ST_CODEC_GZIP, g, n, ST_CODEC_ECORRUPT, "b", 1);
	/* Block type 3. */
	memset(&w, 0, sizeof w);
	put(&w, 1, 1);
	put(&w, 3, 2);
	n = member(g, w.b, w.n, (const uint8_t *)"", 0);
	EXPECT(ST_CODEC_GZIP, g, n, ST_CODEC_ECORRUPT, "", 0);
	/* Stored blocks: "hi" then a final empty one; then NLEN wrong; then
	 * the data cut short (the stored bytes read so far are output). */
	static const uint8_t st1[] = {0x00, 2, 0, 0xfd, 0xff, 'h', 'i', 0x01, 0, 0, 0xff, 0xff};
	n = member(g, st1, sizeof st1, (const uint8_t *)"hi", 2);
	EXPECT(ST_CODEC_GZIP, g, n, ST_CODEC_OK, "hi", 2);
	static const uint8_t st2[] = {0x01, 2, 0, 0xfd, 0xfe, 'h', 'i'};
	n = member(g, st2, sizeof st2, (const uint8_t *)"hi", 2);
	EXPECT(ST_CODEC_GZIP, g, n, ST_CODEC_ECORRUPT, "", 0);
	static const uint8_t st3[] = {0x01, 5, 0, 0xfa, 0xff, 'h', 'e', 'l'};
	memcpy(g, "\x1f\x8b\x08\0\0\0\0\0\0\x03", 10);
	memcpy(g + 10, st3, sizeof st3);
	EXPECT(ST_CODEC_GZIP, g, 10 + sizeof st3, ST_CODEC_ETRUNCATED, "hel", 3);
	/* Dynamic block whose code-length code is incomplete (one length-2
	 * code): corrupt; a single length-1 code is accepted by
	 * compress/flate's rule but fails when its unused half is read. */
	memset(&w, 0, sizeof w);
	put(&w, 1, 1);
	put(&w, 2, 2);
	put(&w, 0, 5);  /* HLIT 257 */
	put(&w, 0, 5);  /* HDIST 1 */
	put(&w, 0, 4);  /* HCLEN 4: symbols 16, 17, 18, 0 */
	put(&w, 0, 3);
	put(&w, 0, 3);
	put(&w, 2, 3);
	put(&w, 0, 3);
	n = member(g, w.b, w.n, (const uint8_t *)"", 0);
	EXPECT(ST_CODEC_GZIP, g, n, ST_CODEC_ECORRUPT, "", 0);
	memset(&w, 0, sizeof w);
	put(&w, 1, 1);
	put(&w, 2, 2);
	put(&w, 0, 5);
	put(&w, 0, 5);
	put(&w, 0, 4);
	put(&w, 0, 3);
	put(&w, 0, 3);
	put(&w, 1, 3); /* symbol 18 has the only code, "0" */
	put(&w, 0, 3);
	put(&w, 0, 1); /* 18: zeros */
	put(&w, 127, 7);
	put(&w, 1, 1); /* the unused code "1" */
	n = member(g, w.b, w.n, (const uint8_t *)"", 0);
	EXPECT(ST_CODEC_GZIP, g, n, ST_CODEC_ECORRUPT, "", 0);
}

static void test_gzip(void)
{
	size_t tn, rn;
	uint8_t *text = slurp(TESTDATA "text.gz", &tn), *rnd = slurp(TESTDATA "random.gz", &rn);
	CHECK(text && rnd);
	if (!text || !rnd)
		return;
	char hex[65];
	result r;
	run(ST_CODEC_GZIP, text, tn, 0, 0, 0, &r);
	sha_hex(r.out, r.n, hex);
	CHECK(r.err == ST_CODEC_OK && r.n == 98696 && !strcmp(hex, TEXT_SHA));
	CHECK(r.nspans == 1 && r.spans[0][0] == 0 && r.spans[0][1] == tn);
	result_free(&r);
	run(ST_CODEC_GZIP, rnd, rn, 0, 0, 0, &r); /* stored blocks */
	sha_hex(r.out, r.n, hex);
	CHECK(r.err == ST_CODEC_OK && r.n == 70000 && !strcmp(hex, RANDOM_SHA));
	result_free(&r);

	/* Multi-member: concatenated output, one span per member, under any
	 * chunking. */
	size_t mn = tn + rn;
	uint8_t *multi = malloc(mn + 16);
	memcpy(multi, text, tn);
	memcpy(multi + tn, rnd, rn);
	for (int k = 0; k < 3; k++) {
		run(ST_CODEC_GZIP, multi, mn, k == 1 ? 1 : 0, k == 1 ? 5 : 0, k == 2 ? 99 : 0, &r);
		CHECK(r.err == ST_CODEC_OK && r.n == 98696 + 70000);
		CHECK(r.nspans == 2 && r.spans[0][0] == 0 && r.spans[0][1] == tn && r.spans[1][0] == tn &&
		      r.spans[1][1] == mn);
		result_free(&r);
	}
	run(ST_CODEC_GZIP, text, tn, 0, 0, 0, &r);
	uint8_t *plain = r.out;
	size_t pn = r.n;
	r.out = NULL;
	result_free(&r);

	/* Trailer damage: CRC32, ISIZE -> checksum mismatch after all data. */
	memcpy(multi, text, tn);
	multi[tn - 8] ^= 1;
	EXPECT(ST_CODEC_GZIP, multi, tn, ST_CODEC_ECHECKSUM, plain, pn);
	memcpy(multi, text, tn);
	multi[tn - 1] ^= 0x80;
	EXPECT(ST_CODEC_GZIP, multi, tn, ST_CODEC_ECHECKSUM, plain, pn);
	/* Trailing bytes: a wrong first or second magic byte is corrupt; a
	 * correct magic prefix that ends is a truncation. */
	memcpy(multi, text, tn);
	memcpy(multi + tn, "x", 1);
	EXPECT(ST_CODEC_GZIP, multi, tn + 1, ST_CODEC_ECORRUPT, plain, pn);
	memcpy(multi + tn, "\x1f\x00", 2);
	EXPECT(ST_CODEC_GZIP, multi, tn + 2, ST_CODEC_ECORRUPT, plain, pn);
	memcpy(multi + tn, "\x1f\x8b\x08\x00", 4);
	EXPECT(ST_CODEC_GZIP, multi, tn + 1, ST_CODEC_ETRUNCATED, plain, pn);
	EXPECT(ST_CODEC_GZIP, multi, tn + 4, ST_CODEC_ETRUNCATED, plain, pn);
	/* Prefixes: unexpected end of input with a prefix of the output. */
	for (size_t k = 0; k < tn; k += tn / 300) {
		run(ST_CODEC_GZIP, text, k, 0, 0, 0, &r);
		CHECK(r.err == ST_CODEC_ETRUNCATED && r.n <= pn && !memcmp(r.out, plain, r.n));
		result_free(&r);
	}
	/* Empty input, and every prefix of the header. */
	EXPECT(ST_CODEC_GZIP, text, 0, ST_CODEC_ETRUNCATED, "", 0);
	for (size_t k = 1; k <= 10; k++)
		EXPECT(ST_CODEC_GZIP, text, k, ST_CODEC_ETRUNCATED, "", 0);
	/* CM and reserved FLG bits, checked after the fixed header. */
	memcpy(multi, text, tn);
	multi[2] = 7;
	EXPECT(ST_CODEC_GZIP, multi, tn, ST_CODEC_ECORRUPT, "", 0);
	EXPECT(ST_CODEC_GZIP, multi, 9, ST_CODEC_ETRUNCATED, "", 0);
	memcpy(multi, text, tn);
	multi[3] = 0x20;
	EXPECT(ST_CODEC_GZIP, multi, tn, ST_CODEC_ECORRUPT, "", 0);
	/* FEXTRA, FNAME, FCOMMENT and FHCRC (CRC16 of the header). */
	uint8_t *h = malloc(tn + 64);
	size_t hn = 0;
	memcpy(h, text, 10);
	h[3] = 2 | 4 | 8 | 16;
	hn = 10;
	memcpy(h + hn, "\x03\x00xyz", 5);
	hn += 5;
	memcpy(h + hn, "name\0", 5);
	hn += 5;
	memcpy(h + hn, "comment\0", 8);
	hn += 8;
	uint16_t hcrc = (uint16_t)st_crc32(0, h, hn);
	memcpy(h + hn, &hcrc, 2);
	hn += 2;
	memcpy(h + hn, text + 10, tn - 10);
	EXPECT(ST_CODEC_GZIP, h, hn + tn - 10, ST_CODEC_OK, plain, pn);
	h[hn - 1] ^= 1;
	EXPECT(ST_CODEC_GZIP, h, hn + tn - 10, ST_CODEC_ECHECKSUM, "", 0);
	EXPECT(ST_CODEC_GZIP, h, 17, ST_CODEC_ETRUNCATED, "", 0);
	free(h);
	free(plain);
	free(multi);
	free(text);
	free(rnd);
	test_deflate_edges();
}

/* ---- zstd ---- */

/* A frame: magic, FHD, optional extra header bytes, blocks as given. */
static size_t zframe(uint8_t *dst, uint8_t fhd, const char *hdr, size_t hn, const char *blocks, size_t bn)
{
	memcpy(dst, "\x28\xb5\x2f\xfd", 4);
	dst[4] = fhd;
	memcpy(dst + 5, hdr, hn);
	memcpy(dst + 5 + hn, blocks, bn);
	return 5 + hn + bn;
}

static void test_zstd(void)
{
	size_t zn;
	uint8_t *z = slurp(TESTDATA "text.zst", &zn);
	CHECK(z != NULL);
	if (!z)
		return;
	result r;
	char hex[65];
	run(ST_CODEC_ZSTD, z, zn, 0, 0, 0, &r);
	sha_hex(r.out, r.n, hex);
	CHECK(r.err == ST_CODEC_OK && r.n == 98696 && !strcmp(hex, TEXT_SHA));
	uint8_t *plain = r.out;
	size_t pn = r.n;
	r.out = NULL;
	result_free(&r);
	/* Content checksum (last 4 bytes): mismatch after all data. */
	uint8_t *m = malloc(zn + 64);
	memcpy(m, z, zn);
	m[zn - 1] ^= 1;
	EXPECT(ST_CODEC_ZSTD, m, zn, ST_CODEC_ECHECKSUM, plain, pn);
	/* Skippable frame, then the frame, then trailing garbage. */
	memcpy(m, "\x5a\x2a\x4d\x18\x03\x00\x00\x00" "abc", 11);
	memcpy(m + 11, z, zn);
	EXPECT(ST_CODEC_ZSTD, m, zn + 11, ST_CODEC_OK, plain, pn);
	m[zn + 11] = 0x28;
	EXPECT(ST_CODEC_ZSTD, m, zn + 12, ST_CODEC_ETRUNCATED, plain, pn);
	m[zn + 11] = 0x29;
	EXPECT(ST_CODEC_ZSTD, m, zn + 12, ST_CODEC_ECORRUPT, plain, pn);
	EXPECT(ST_CODEC_ZSTD, m, 9, ST_CODEC_ETRUNCATED, "", 0);
	EXPECT(ST_CODEC_ZSTD, m, 0, ST_CODEC_ETRUNCATED, "", 0);

	uint8_t f[64];
	size_t n;
	/* Single segment, FCS 5, one last raw block "hello". */
	n = zframe(f, 0x20, "\x05", 1, "\x29\x00\x00hello", 8);
	EXPECT(ST_CODEC_ZSTD, f, n, ST_CODEC_OK, "hello", 5);
	/* FCS 6: the block is not written. */
	n = zframe(f, 0x20, "\x06", 1, "\x29\x00\x00hello", 8);
	EXPECT(ST_CODEC_ZSTD, f, n, ST_CODEC_ECORRUPT, "", 0);
	/* Two blocks, the first one complete before the error. */
	n = zframe(f, 0x20, "\x06", 1, "\x28\x00\x00hello\x09\x00\x00!", 12);
	EXPECT(ST_CODEC_ZSTD, f, n, ST_CODEC_OK, "hello!", 6);
	n = zframe(f, 0x20, "\x06", 1, "\x28\x00\x00hello\x11\x00\x00!x", 13);
	EXPECT(ST_CODEC_ZSTD, f, n, ST_CODEC_ECORRUPT, "hello", 5);
	/* A last RLE block; an RLE block, then a block cut short. */
	n = zframe(f, 0x00, "\x00", 1, "\x23\x00\x00z", 4);
	EXPECT(ST_CODEC_ZSTD, f, n, ST_CODEC_OK, "zzzz", 4);
	n = zframe(f, 0x00, "\x00", 1, "\x22\x00\x00z\x29\x00\x00" "ab", 9);
	EXPECT(ST_CODEC_ZSTD, f, n, ST_CODEC_ETRUNCATED, "zzzz", 4);
	/* Reserved block type, reserved FHD bit, dictionary id, window. */
	n = zframe(f, 0x00, "\x00", 1, "\x07\x00\x00", 3);
	EXPECT(ST_CODEC_ZSTD, f, n, ST_CODEC_ECORRUPT, "", 0);
	n = zframe(f, 0x28, "\x05", 1, "\x29\x00\x00hello", 8);
	EXPECT(ST_CODEC_ZSTD, f, n, ST_CODEC_ECORRUPT, "", 0);
	n = zframe(f, 0x21, "\x07\x05", 2, "\x29\x00\x00hello", 8);
	EXPECT(ST_CODEC_ZSTD, f, n, ST_CODEC_EDICT, "", 0);
	n = zframe(f, 0x00, "\x88", 1, "\x29\x00\x00hello", 8); /* windowLog 27: 128 MiB, allowed */
	EXPECT(ST_CODEC_ZSTD, f, n, ST_CODEC_OK, "hello", 5);
	n = zframe(f, 0x00, "\x89", 1, "\x29\x00\x00hello", 8); /* 128 MiB + 1/8 */
	EXPECT(ST_CODEC_ZSTD, f, n, ST_CODEC_EWINDOW, "", 0);
	n = zframe(f, 0x00, "\x90", 1, "\x29\x00\x00hello", 8); /* windowLog 28 */
	EXPECT(ST_CODEC_ZSTD, f, n, ST_CODEC_EWINDOW, "", 0);
	/* Raw block larger than the single-segment window (FCS 3). */
	n = zframe(f, 0x20, "\x03", 1, "\x29\x00\x00hello", 8);
	EXPECT(ST_CODEC_ZSTD, f, n, ST_CODEC_ECORRUPT, "", 0);
	free(m);
	free(plain);
	free(z);
}

/* ---- xz: patched headers ---- */

static void test_xz_patched(void)
{
	size_t n;
	uint8_t *x = slurp_repo(XZ "good-1-check-crc32.xz", &n);
	CHECK(x != NULL);
	if (!x)
		return;
	/* Block header at 12: find the LZMA2 filter flags (21 01 dict) and
	 * set the dictionary byte, keeping the header CRC32 valid. */
	size_t hs = ((size_t)x[12] + 1) * 4;
	size_t at = 0;
	for (size_t i = 14; i + 2 < 12 + hs - 4; i++)
		if (x[i] == 0x21 && x[i + 1] == 1)
			at = i + 2;
	CHECK(at != 0);
	static const struct {
		uint8_t dict;
		st_codec_error err;
	} cases[] = {{36, ST_CODEC_OK}, {37, ST_CODEC_EDICTSIZE}, {40, ST_CODEC_EDICTSIZE}, {41, ST_CODEC_ECORRUPT}};
	for (size_t k = 0; at && k < ST_ARRAY_LEN(cases); k++) {
		x[at] = cases[k].dict;
		uint32_t crc = st_crc32(0, x + 12, hs - 4);
		memcpy(x + 12 + hs - 4, &crc, 4);
		result r;
		run(ST_CODEC_XZ, x, n, 0, 0, 0, &r);
		CHECK(r.err == cases[k].err);
		CHECK(r.err != ST_CODEC_OK || r.n == 13);
		result_free(&r);
	}
	free(x);
	/* Stream padding between streams must be a multiple of four. */
	uint8_t *e = slurp_repo(XZ "good-0-empty.xz", &n);
	CHECK(e != NULL);
	if (!e)
		return;
	uint8_t two[200];
	for (size_t pad = 0; pad <= 8; pad++) {
		memcpy(two, e, n);
		memset(two + n, 0, pad);
		memcpy(two + n + pad, e, n);
		result r;
		run(ST_CODEC_XZ, two, 2 * n + pad, 0, 0, 0, &r);
		CHECK(r.err == (pad % 4 ? ST_CODEC_ECORRUPT : ST_CODEC_OK));
		result_free(&r);
		run(ST_CODEC_XZ, two, n + pad, 0, 0, 0, &r);
		CHECK(r.err == (pad % 4 ? ST_CODEC_ECORRUPT : ST_CODEC_OK));
		result_free(&r);
	}
	free(e);
}

/* ---- bzip2 ---- */

static void test_bzip2(void)
{
	size_t n1, n2, rn;
	uint8_t *s1 = slurp_repo("bzip2/sample1.bz2", &n1), *s2 = slurp_repo("bzip2/sample2.bz2", &n2);
	uint8_t *rz = slurp(TESTDATA "randomised.bz2", &rn);
	CHECK(s1 && s2 && rz);
	if (!s1 || !s2 || !rz)
		return;
	char hex[65];
	result r;
	/* Randomised blocks (written by bzip2 0.9.0; libbz2 still decodes
	 * them): one block from the Go build's testdata, and three blocks
	 * (the middle one run-heavy) checked against `bzip2 -dc`; whole and
	 * byte at a time. */
	run(ST_CODEC_BZIP2, rz, rn, 0, 0, 0, &r);
	sha_hex(r.out, r.n, hex);
	CHECK(r.err == ST_CODEC_OK && r.n == 17838 &&
	      !strcmp(hex, "adc3049fad1fc9fd0aeac8e46f6646a11e604118c75e3628ad7adbec1219af80"));
	result_free(&r);
	size_t r3n;
	uint8_t *r3 = slurp(TESTDATA "randomised3.bz2", &r3n);
	CHECK(r3 != NULL);
	if (r3) {
		run(ST_CODEC_BZIP2, r3, r3n, 1, 1, 0, &r);
		sha_hex(r.out, r.n, hex);
		CHECK(r.err == ST_CODEC_OK && r.n == 9300 &&
		      !strcmp(hex, "9733f45ea091be1e203b6ef927716932ab14ef6a59d7db5bf20951661083c2f4"));
		result_free(&r);
		free(r3);
	}
	/* Two streams concatenated, then trailing bytes. */
	uint8_t *m = malloc(n1 + n2 + 8);
	memcpy(m, s1, n1);
	memcpy(m + n1, s2, n2);
	run(ST_CODEC_BZIP2, m, n1 + n2, 0, 0, 0, &r);
	CHECK(r.err == ST_CODEC_OK && r.n == 98696 + 212340);
	result_free(&r);
	run(ST_CODEC_BZIP2, s1, n1, 0, 0, 0, &r);
	memcpy(m + n1, "BZ", 2);
	EXPECT(ST_CODEC_BZIP2, m, n1 + 2, ST_CODEC_ETRUNCATED, r.out, r.n);
	memcpy(m + n1, "BZh0", 4);
	EXPECT(ST_CODEC_BZIP2, m, n1 + 4, ST_CODEC_ECORRUPT, r.out, r.n);
	memcpy(m + n1, "Bx", 2);
	EXPECT(ST_CODEC_BZIP2, m, n1 + 2, ST_CODEC_ECORRUPT, r.out, r.n);
	/* Stream CRC (last 4 bytes before the padding bits). */
	memcpy(m, s1, n1);
	m[n1 - 2] ^= 0x10;
	result c;
	run(ST_CODEC_BZIP2, m, n1, 0, 0, 0, &c);
	CHECK(c.err == ST_CODEC_ECHECKSUM && c.n == r.n && !memcmp(c.out, r.out, r.n));
	result_free(&c);
	result_free(&r);
	EXPECT(ST_CODEC_BZIP2, s1, 0, ST_CODEC_ETRUNCATED, "", 0);
	free(m);
	free(s1);
	free(s2);
	free(rz);
}

static void test_api(void)
{
	st_codec_format f;
	CHECK(st_codec_format_parse("gzip", &f) == 0 && f == ST_CODEC_GZIP);
	CHECK(st_codec_format_parse("bzip2", &f) == 0 && f == ST_CODEC_BZIP2);
	CHECK(st_codec_format_parse("gz", &f) < 0);
	CHECK(!strcmp(st_codec_format_name(ST_CODEC_XZ), "xz"));
	CHECK(!strcmp(st_codec_strerror(ST_CODEC_ETRUNCATED), "unexpected end of input"));
	CHECK(!strcmp(st_codec_strerror(ST_CODEC_ECHECKSUM), "checksum mismatch"));
	CHECK(!strcmp(st_codec_strerror(ST_CODEC_ECORRUPT), "corrupt input"));
	CHECK(!strcmp(st_codec_strerror(ST_CODEC_EDICT), "unsupported dictionary"));
	CHECK(!strcmp(st_codec_strerror(ST_CODEC_EWINDOW), "unsupported window size"));
	CHECK(!strcmp(st_codec_strerror(ST_CODEC_EDICTSIZE), "unsupported dictionary size"));
	CHECK(!strcmp(st_codec_strerror(ST_CODEC_EFILTER), "unsupported filter"));
	CHECK(!strcmp(st_codec_strerror(ST_CODEC_ECHECK), "unsupported check"));
}

int main(void)
{
	test_api();
	test_checksums();
	test_gzip();
	test_zstd();
	test_xz_patched();
	test_bzip2();
	test_suite();
	if (failures) {
		fprintf(stderr, "test_codec: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_codec: ok");
	return 0;
}
