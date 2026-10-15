/* test_nix.c - the Nix source (spec/env.md section 4): nix32 and store
 * path vectors, narinfo parsing with every error text, fingerprints and
 * Ed25519 verification (spec/vectors/env/nix), the NAR parser with Nix's
 * limits, NAR decoding/verification errors, and the real NARs of nar.tsv
 * fetched from cache.nixos.org through src/fetch.c, unpacked and turned
 * into the package manifests of spec/vectors/env/manifests/nix*.
 */
#include "sting/nix.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ftw.h>
#include <sys/stat.h>

#include "sting/fetch.h"
#include "sting/http.h"
#include "sting/store.h"

static int failures;
#define CHECK(c)                                                                          \
	do {                                                                              \
		if (!(c)) {                                                               \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                                       \
		}                                                                         \
	} while (0)
#define CHECK_STR(got, want)                                                                         \
	do {                                                                                         \
		const char *g_ = (got), *w_ = (want);                                                \
		if (!g_ || strcmp(g_, w_)) {                                                         \
			fprintf(stderr, "%s:%d: got \"%s\", want \"%s\"\n", __FILE__, __LINE__,       \
				g_ ? g_ : "(null)", w_);                                             \
			failures++;                                                                  \
		}                                                                                    \
	} while (0)

#define VEC "../../spec/vectors/env/nix/"
#define MANIFESTS "../../spec/vectors/env/manifests/"
#define HELLO "5z2yp3ysx8476c8g5w25b0smlgkjvaq3-hello-2.12.3"
#define HELLO_HASH "sha256:1k684wya73qd387kbf1pdpzb986qalk7c7jbnh6ib5846i6q18yc"
#define NIXOS_KEY "cache.nixos.org-1:6NCHdD59X431o0gWypbMrAURkbJ16ZPMQFGspcDShjY="

static char *slurp(const char *path, size_t *n)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	st_buf b = {0};
	char tmp[65536];
	size_t r;
	while ((r = fread(tmp, 1, sizeof tmp, f)) > 0)
		st_buf_put(&b, tmp, r);
	fclose(f);
	if (!b.p)
		st_buf_put(&b, "", 0);
	*n = b.n;
	return b.p;
}

/* Rows of a TSV vector without its comment lines; fields split in place. */
typedef struct {
	char *data;
	char **f[32];
	size_t nf[32];
	size_t n;
} tsv;

static int tsv_load(tsv *t, const char *path)
{
	memset(t, 0, sizeof *t);
	size_t n;
	t->data = slurp(path, &n);
	if (!t->data)
		return -1;
	char *save = NULL;
	for (char *line = strtok_r(t->data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		if (line[0] == '#' || t->n == 32)
			continue;
		char **f = calloc(16, sizeof *f);
		size_t k = 0;
		f[k++] = line;
		for (char *q = line; *q; q++)
			if (*q == '\t' && k < 16) {
				*q = 0;
				f[k++] = q + 1;
			}
		t->f[t->n] = f;
		t->nf[t->n++] = k;
	}
	return 0;
}

static void tsv_free(tsv *t)
{
	for (size_t i = 0; i < t->n; i++)
		free(t->f[i]);
	free(t->data);
}

static size_t unhex(const char *s, uint8_t *out)
{
	size_t n = strlen(s) / 2;
	for (size_t i = 0; i < n; i++) {
		unsigned v;
		sscanf(s + 2 * i, "%2x", &v);
		out[i] = (uint8_t)v;
	}
	return n;
}

static void test_nix32(void)
{
	tsv t;
	CHECK(tsv_load(&t, VEC "nix32.tsv") == 0);
	CHECK(t.n == 15);
	for (size_t i = 0; i < t.n; i++) {
		const char *hex = t.nf[i] == 2 ? t.f[i][0] : "";
		const char *text = t.nf[i] == 2 ? t.f[i][1] : t.f[i][0];
		uint8_t b[64], d[64];
		size_t n = unhex(hex, b), dn = 99;
		char enc[128];
		st_nix32_encode(b, n, enc);
		CHECK_STR(enc, text);
		CHECK(st_nix32_decode(text, strlen(text), d, &dn) == NULL);
		CHECK(dn == n && !memcmp(b, d, n));
	}
	tsv_free(&t);
	/* The empty row ("\t" alone) is skipped by strtok: check it directly. */
	char e[4];
	st_nix32_encode(NULL, 0, e);
	CHECK_STR(e, "");
	size_t en = 9;
	uint8_t eb[1];
	CHECK(st_nix32_decode("", 0, eb, &en) == NULL && en == 0);
	CHECK(tsv_load(&t, VEC "nix32-invalid.tsv") == 0);
	CHECK(t.n == 9);
	for (size_t i = 0; i < t.n; i++) {
		uint8_t d[64];
		size_t dn;
		const char *why = st_nix32_decode(t.f[i][0], strlen(t.f[i][0]), d, &dn);
		CHECK_STR(why, t.f[i][1]);
	}
	tsv_free(&t);
}

static void test_paths(void)
{
	CHECK(st_nix_valid_base(HELLO, strlen(HELLO)));
	const char *bad[] = {"5z2yp3ysx8476c8g5w25b0smlgkjvaq3", "5z2yp3ysx8476c8g5w25b0smlgkjvaq3-",
			     "5z2yp3ysx8476c8g5w25b0smlgkjvaqe-x", "5z2yp3ysx8476c8g5w25b0smlgkjvaq3-.",
			     "5z2yp3ysx8476c8g5w25b0smlgkjvaq3-..", "5z2yp3ysx8476c8g5w25b0smlgkjvaq3-.-x",
			     "5z2yp3ysx8476c8g5w25b0smlgkjvaq3-..-x", "5z2yp3ysx8476c8g5w25b0smlgkjvaq3-a/b",
			     "5z2yp3ysx8476c8g5w25b0smlgkjvaq3_x"};
	for (size_t i = 0; i < ST_ARRAY_LEN(bad); i++)
		CHECK(!st_nix_valid_base(bad[i], strlen(bad[i])));
	char longname[32 + 1 + 212 + 1];
	memcpy(longname, "5z2yp3ysx8476c8g5w25b0smlgkjvaq3-", 33);
	memset(longname + 33, 'a', 211);
	longname[33 + 211] = 0;
	CHECK(st_nix_valid_base(longname, strlen(longname)));
	longname[33 + 211] = 'a';
	longname[33 + 212] = 0;
	CHECK(!st_nix_valid_base(longname, strlen(longname)));
	CHECK(st_nix_valid_base("5z2yp3ysx8476c8g5w25b0smlgkjvaq3-a+b-c._?=", 42));

	st_nix_spec sp;
	CHECK(st_nix_spec_parse("nix:hello", &sp) && sp.attr_len == 5 && !strncmp(sp.attr, "hello", 5) && !sp.base_len);
	CHECK(st_nix_spec_parse("nix:python3Packages.numpy", &sp));
	CHECK(st_nix_spec_parse("nix:_x+-.", &sp));
	CHECK(st_nix_spec_parse("nix:/nix/store/" HELLO, &sp) && sp.base_len == strlen(HELLO) && !sp.attr_len);
	CHECK(!st_nix_spec_parse("nix:", NULL));
	CHECK(!st_nix_spec_parse("nix:.x", NULL));
	CHECK(!st_nix_spec_parse("nix:-x", NULL));
	CHECK(!st_nix_spec_parse("nix:a b", NULL));
	CHECK(!st_nix_spec_parse("nix:/nix/store/x", NULL));
	CHECK(!st_nix_spec_parse("nix:/usr/bin", NULL));
	CHECK(!st_nix_spec_parse("hello", NULL));

	CHECK(st_nix_key_valid(NIXOS_KEY));
	CHECK(!st_nix_key_valid(""));
	CHECK(!st_nix_key_valid(":6NCHdD59X431o0gWypbMrAURkbJ16ZPMQFGspcDShjY="));
	CHECK(!st_nix_key_valid("a:AAAA"));
	CHECK(!st_nix_key_valid("a:6NCHdD59X431o0gWypbMrAURkbJ16ZPMQFGspcDShjY"));
	CHECK(!st_nix_key_valid("a:6NCHdD59X431o0gWypbMrAURkbJ16ZPMQFGspcDShjZ=")); /* non-zero padding bits */
	CHECK(!st_nix_key_valid("a:6NCHdD59X431o0gWypbMrAURkbJ16ZPMQFGspcDS\nhjY="));
}

static st_narinfo *load_narinfo(const char *path, const char *base)
{
	size_t n;
	char *text = slurp(path, &n);
	if (!text)
		return NULL;
	st_narinfo *ni = st_narinfo_parse(text, n, base);
	free(text);
	return ni;
}

/* The StorePath base of a narinfo file. */
static char *narinfo_base(const char *path)
{
	size_t n;
	char *text = slurp(path, &n);
	char *p = text ? strstr(text, "StorePath: /nix/store/") : NULL;
	char *out = NULL;
	if (p) {
		p += strlen("StorePath: /nix/store/");
		out = strndup(p, strcspn(p, "\n"));
	}
	free(text);
	return out;
}

static void test_narinfo(void)
{
	st_narinfo *ni = load_narinfo(VEC "narinfo/5z2yp3ysx8476c8g5w25b0smlgkjvaq3.narinfo", HELLO);
	CHECK(ni);
	if (ni) {
		CHECK_STR(ni->url, "nar/1k684wya73qd387kbf1pdpzb986qalk7c7jbnh6ib5846i6q18yc.nar.zst");
		CHECK_STR(ni->compression, "zstd");
		CHECK(ni->has_file_size && ni->file_size == 76021 && ni->has_file_hash && ni->nar_size == 279592);
		CHECK(ni->n_refs == 2 && !strcmp(ni->refs[1], "h4wfwic161kxrr74jlzla5lsm28hgary-glibc-2.44-25"));
		CHECK(ni->n_sigs == 1 && ni->sigs[0].n == 64);
		CHECK_STR(ni->base, HELLO);
		st_narinfo_free(ni);
	}
	CHECK(!load_narinfo(VEC "narinfo/5z2yp3ysx8476c8g5w25b0smlgkjvaq3.narinfo",
			    "5z2yp3ysx8476c8g5w25b0smlgkjvaq3-hello-2.12.4"));
	CHECK_STR(st_errmsg(), "StorePath is /nix/store/" HELLO);
	ni = load_narinfo(VEC "narinfo/g60m3aky9f59wgy1gi0y06xwmbw19d6m.narinfo",
			  "g60m3aky9f59wgy1gi0y06xwmbw19d6m-xgcc-16.2.0-libgcc");
	CHECK(ni && ni->n_refs == 0);
	st_narinfo_free(ni);

	const char *ok = "StorePath: /nix/store/" HELLO "\nURL: nar/x\nNarHash: " HELLO_HASH "\nNarSize: 5\n";
	const char *pre = "StorePath: /nix/store/" HELLO "\n";
	struct {
		const char *a, *b, *want;
	} cases[] = {
		{ok, "Foo\n", "expecting ': ' at line 5"},
		{ok, "\n", "expecting ': ' at line 5"},
		{ok, "Foo: x", "expecting '\\n' at line 5"},
		{"FileHash: sha256:abc\n", ok, "bad hash at line 1"},
		{"NarHash: md5:1k684wya73qd387kbf1pdpzb986qalk7c7jbnh6ib5846i6q18yc\n", ok, "bad hash at line 1"},
		{"FileSize: -1\n", ok, "invalid FileSize at line 1"},
		{"FileSize: \n", ok, "invalid FileSize at line 1"},
		{ok, "NarSize: 18446744073709551616\n", "invalid NarSize at line 5"},
		{ok, "NarSize: +5\n", "invalid NarSize at line 5"},
		{ok, "References: " HELLO "\nReferences: " HELLO "\n", "extra References at line 6"},
		{ok, "References: x\n", "bad reference at line 5"},
		{ok, "Sig: nocolon\n", "bad signature at line 5"},
		{ok, "Sig: :AAAA\n", "bad signature at line 5"},
		{ok, "Sig: k:AA\n", "bad signature at line 5"},
		{ok, "Sig: k:AAA\r\n", "bad signature at line 5"},
		{"URL: x\nNarHash: " HELLO_HASH "\nNarSize: 5\n", "", "StorePath missing"},
		{pre, "URL: x\nNarSize: 5\n", "NarHash missing"},
		{pre, "URL: \nNarHash: " HELLO_HASH "\nNarSize: 5\n", "URL missing"},
		{pre, "URL: x\nNarHash: " HELLO_HASH "\n", "NarSize missing or zero"},
		{ok, "NarSize: 0\n", "NarSize missing or zero"},
		{"StorePath: /nix/store/" HELLO "x\nURL: x\nNarHash: " HELLO_HASH "\nNarSize: 5\n", "",
		 "StorePath is /nix/store/" HELLO "x"},
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(cases); i++) {
		st_buf t = {0};
		st_buf_puts(&t, cases[i].a);
		st_buf_puts(&t, cases[i].b);
		st_narinfo *bad = st_narinfo_parse(t.p, t.n, HELLO);
		CHECK(!bad);
		if (!bad)
			CHECK_STR(st_errmsg(), cases[i].want);
		st_narinfo_free(bad);
		st_buf_free(&t);
	}
	st_buf t = {0};
	st_buf_puts(&t, ok);
	st_buf_puts(&t, "References: \nReferences: \nCompression: \nX-Y: a: b\nSig: k:AAAA\n");
	ni = st_narinfo_parse(t.p, t.n, HELLO);
	CHECK(ni && !strcmp(ni->compression, "bzip2") && ni->n_refs == 0 && ni->n_sigs == 1);
	st_narinfo_free(ni);
	st_buf_free(&t);
	/* References sorted and distinct; self included. */
	st_buf_puts(&t, ok);
	st_buf_puts(&t, "References: h4wfwic161kxrr74jlzla5lsm28hgary-glibc-2.44-25 " HELLO " " HELLO "\n");
	ni = st_narinfo_parse(t.p, t.n, HELLO);
	CHECK(ni && ni->n_refs == 2 && !strcmp(ni->refs[0], HELLO));
	st_narinfo_free(ni);
	st_buf_free(&t);
}

static void test_fingerprints(void)
{
	tsv t;
	CHECK(tsv_load(&t, VEC "fingerprints.tsv") == 0);
	CHECK(t.n == 9);
	for (size_t i = 0; i < t.n; i++) {
		char path[512];
		snprintf(path, sizeof path, VEC "%s", t.f[i][0]);
		char *base = narinfo_base(path);
		st_narinfo *ni = base ? load_narinfo(path, base) : NULL;
		CHECK(ni);
		if (!ni) {
			fprintf(stderr, "%s: %s\n", path, st_errmsg());
			free(base);
			continue;
		}
		st_buf fp = {0};
		st_narinfo_fingerprint(ni, &fp);
		CHECK_STR(fp.p, t.f[i][2]);
		const char *keys[8];
		size_t nk = 0;
		char *save = NULL;
		for (char *k = strtok_r(t.f[i][1], " ", &save); k && nk < 8; k = strtok_r(NULL, " ", &save))
			keys[nk++] = k;
		st_nix_keys *k = st_nix_keys_parse(keys, nk);
		CHECK(k);
		int v = k ? st_narinfo_verify(ni, k) : -1;
		CHECK(v == (!strcmp(t.f[i][3], "true") ? 1 : 0));
		st_nix_keys_free(k);
		st_buf_free(&fp);
		st_narinfo_free(ni);
		free(base);
	}
	tsv_free(&t);
	const char *one[] = {NIXOS_KEY};
	st_nix_keys *k = st_nix_keys_parse(one, 1);
	CHECK(k);
	st_nix_keys_free(k);
	const char *bad[] = {"", ":6NCHdD59X431o0gWypbMrAURkbJ16ZPMQFGspcDShjY=", "a:AAAA",
			     "a:6NCHdD59X431o0gWypbMrAURkbJ16ZPMQFGspcDShjY"};
	for (size_t i = 0; i < ST_ARRAY_LEN(bad); i++)
		CHECK(!st_nix_keys_parse(&bad[i], 1));
}

/* ---- NAR building ---- */

static void w_u64(st_buf *b, uint64_t v)
{
	uint8_t x[8];
	for (int i = 0; i < 8; i++)
		x[i] = (uint8_t)(v >> (8 * i));
	st_buf_put(b, x, 8);
}

static void w_strn(st_buf *b, const char *s, size_t n)
{
	w_u64(b, n);
	st_buf_put(b, s, n);
	static const char zero[8];
	if (n % 8)
		st_buf_put(b, zero, 8 - n % 8);
}

/* Strings separated by '|' ("\x01" stands for an empty string). */
static void w(st_buf *b, const char *list)
{
	const char *p = list;
	for (;;) {
		size_t n = strcspn(p, "|");
		if (n == 1 && p[0] == '\x01')
			w_strn(b, "", 0);
		else
			w_strn(b, p, n);
		if (!p[n])
			return;
		p += n + 1;
	}
}

#define E "\x01"
#define FILE_NODE(c) "(|type|regular|contents|" c "|)"

/* Hashing sink. */
typedef struct {
	st_sha256_ctx *h;
	uint64_t size, got;
} hfile;

static void *hs_begin(void *ud, uint64_t size, uint32_t mode)
{
	hfile *f = calloc(1, sizeof *f);
	f->h = st_sha256_new();
	f->size = size;
	return f;
}

static int hs_write(void *ud, void *fv, const void *p, size_t n)
{
	hfile *f = fv;
	st_sha256_update(f->h, p, n);
	f->got += n;
	return 0;
}

/* Checks the parser's SHA-256 against its own. */
static int hs_end(void *ud, void *fv, const uint8_t sum[32])
{
	hfile *f = fv;
	uint8_t own[32];
	int r = st_sha256_final(f->h, own);
	st_sha256_free(f->h);
	if (f->got != f->size || memcmp(own, sum, 32)) {
		st_seterr("hash sink: parser sum or size differs");
		r = -1;
	}
	free(f);
	return r;
}

static void hs_abort(void *ud, void *fv)
{
	hfile *f = fv;
	st_sha256_free(f->h);
	free(f);
}

static const st_nar_sink hash_sink = {NULL, hs_begin, hs_write, hs_end, hs_abort, NULL};

/* Parses b whole and one byte at a time; both must agree. */
static int parse(const st_buf *b, st_nar **out)
{
	int rc = -9;
	for (int bytewise = 0; bytewise < 2; bytewise++) {
		st_nar *p = st_nar_new("nix/store/x", &hash_sink);
		int r = 0;
		if (bytewise) {
			for (size_t i = 0; i < b->n && !r; i++)
				r = st_nar_feed(p, b->p + i, 1);
		} else if (b->n) {
			r = st_nar_feed(p, b->p, b->n);
		}
		if (!r)
			r = st_nar_finish(p);
		if (bytewise) {
			CHECK(r == rc);
			if (out && !r)
				*out = p;
			else
				st_nar_free(p);
		} else {
			rc = r;
			if (r) {
				static char first[128];
				snprintf(first, sizeof first, "%s", st_nar_error(p));
				st_nar_free(p);
				continue;
			}
			st_nar_free(p);
		}
	}
	return rc;
}

static const char *parse_err(const st_buf *b)
{
	static char err[128];
	st_nar *p = st_nar_new("nix/store/x", &hash_sink);
	int r = b->n ? st_nar_feed(p, b->p, b->n) : 0;
	if (!r)
		r = st_nar_finish(p);
	snprintf(err, sizeof err, "%s", r == ST_NAR_ECORRUPT ? st_nar_error(p) : r ? "sink" : "ok");
	/* byte-wise too */
	st_nar *q = st_nar_new("nix/store/x", &hash_sink);
	int s = 0;
	for (size_t i = 0; i < b->n && !s; i++)
		s = st_nar_feed(q, b->p + i, 1);
	if (!s)
		s = st_nar_finish(q);
	CHECK(s == r && (r != ST_NAR_ECORRUPT || !strcmp(st_nar_error(q), err)));
	st_nar_free(q);
	st_nar_free(p);
	return err;
}

static void test_nar(void)
{
	st_buf b = {0};
	w(&b, "nix-archive-1|(|type|directory|entry|(|name|a|node|" FILE_NODE("hello\n") "|)|entry|(|name|b|node|(|type|"
	      "regular|executable|" E "|contents|" E "|)|)|entry|(|name|c|node|(|type|directory|entry|(|name|l|node|(|"
	      "type|symlink|target|../a|)|)|)|)|)");
	st_nar *p = NULL;
	CHECK(parse(&b, &p) == 0);
	if (p) {
		size_t n;
		const st_entry *e = st_nar_entries(p, &n);
		CHECK(n == 5);
		uint8_t hello[32], empty[32];
		st_sha256("hello\n", 6, hello);
		st_sha256("", 0, empty);
		if (n == 5) {
			CHECK(e[0].type == 'd' && e[0].mode == 0555 && !strcmp(e[0].path, "nix/store/x"));
			CHECK(e[1].type == 'f' && e[1].mode == 0444 && e[1].size == 6 && !memcmp(e[1].sum, hello, 32) &&
			      !strcmp(e[1].path, "nix/store/x/a"));
			CHECK(e[2].type == 'f' && e[2].mode == 0555 && e[2].size == 0 && !memcmp(e[2].sum, empty, 32) &&
			      !strcmp(e[2].path, "nix/store/x/b"));
			CHECK(e[3].type == 'd' && e[3].mode == 0555 && !strcmp(e[3].path, "nix/store/x/c"));
			CHECK(e[4].type == 'l' && e[4].mode == 0777 && !strcmp(e[4].path, "nix/store/x/c/l") &&
			      !strcmp(e[4].target, "../a"));
		}
		st_nar_free(p);
	}
	st_buf_reset(&b);
	w(&b, "nix-archive-1|" FILE_NODE("x"));
	p = NULL;
	CHECK(parse(&b, &p) == 0);
	if (p) {
		size_t n;
		const st_entry *e = st_nar_entries(p, &n);
		CHECK(n == 1 && e[0].type == 'f' && !strcmp(e[0].path, "nix/store/x"));
		st_nar_free(p);
	}

	struct {
		const char *nar, *want;
	} cases[] = {
		{"nix-archive-2", "bad magic"},
		{"nix-archive-1x", "bad magic"},
		{"nix-archive-1|(|type", "unexpected end"},
		{"nix-archive-1|[", "expected \"(\""},
		{"nix-archive-1|(|typ", "expected \"type\""},
		{"nix-archive-1|(|type|fifo", "unknown node type \"fifo\""},
		{"nix-archive-1|(|type|a b%", "unknown node type \"a%20b%25\""},
		{"nix-archive-1|(|type|rrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrr", "string too long"},
		{"nix-archive-1|(|type|regular|executable|x", "executable flag not empty"},
		{"nix-archive-1|(|type|regular|content", "expected \"contents\""},
		{"nix-archive-1|(|type|regular|contents|abc|]", "expected \")\""},
		{"nix-archive-1|(|type|symlink|target|" E "|)", "bad symlink target"},
		{"nix-archive-1|(|type|directory|entry|(|name|b|node|" FILE_NODE(E) "|)|entry|(|name|a|node|" FILE_NODE(
			 E) "|)|)",
		 "entries not sorted"},
		{"nix-archive-1|(|type|directory|entry|(|name|a|node|" FILE_NODE(E) "|)|entry|(|name|a|node|" FILE_NODE(
			 E) "|)|)",
		 "entries not sorted"},
		{"nix-archive-1|(|type|directory|entry|(|name|" E "|node|" FILE_NODE(E) "|)|)", "bad entry name"},
		{"nix-archive-1|(|type|directory|entry|(|name|.|node|" FILE_NODE(E) "|)|)", "bad entry name"},
		{"nix-archive-1|(|type|directory|entry|(|name|..|node|" FILE_NODE(E) "|)|)", "bad entry name"},
		{"nix-archive-1|(|type|directory|entry|(|name|a/b|node|" FILE_NODE(E) "|)|)", "bad entry name"},
		{"nix-archive-1|(|type|directory|blah|)", "expected \"entry\" or \")\""},
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(cases); i++) {
		st_buf_reset(&b);
		w(&b, cases[i].nar);
		CHECK_STR(parse_err(&b), cases[i].want);
	}
	st_buf_reset(&b);
	CHECK_STR(parse_err(&b), "unexpected end");
	/* contents of 10 announced, none given */
	st_buf_reset(&b);
	w(&b, "nix-archive-1|(|type|regular|contents");
	w_u64(&b, 10);
	CHECK_STR(parse_err(&b), "unexpected end");
	st_buf_reset(&b);
	w(&b, "nix-archive-1|(|type|regular|contents");
	w_u64(&b, (uint64_t)1 << 63);
	CHECK_STR(parse_err(&b), "unexpected end");
	st_buf_reset(&b);
	w(&b, "nix-archive-1|(|type|regular|contents");
	w_u64(&b, 1);
	st_buf_put(&b, "a\0\0\1\0\0\0\0", 8);
	CHECK_STR(parse_err(&b), "bad padding");
	st_buf_reset(&b);
	w(&b, "nix-archive-1|(|type|symlink|target");
	w_strn(&b, "a\0", 2);
	w(&b, ")");
	CHECK_STR(parse_err(&b), "bad symlink target");
	char big[4097];
	memset(big, 'a', 4096);
	big[4096] = 0;
	st_buf_reset(&b);
	w(&b, "nix-archive-1|(|type|symlink|target");
	w_strn(&b, big, 4096);
	w(&b, ")");
	CHECK_STR(parse_err(&b), "bad symlink target");
	st_buf_reset(&b);
	w(&b, "nix-archive-1|(|type|symlink|target");
	w_strn(&b, big, 4095);
	w(&b, ")");
	CHECK_STR(parse_err(&b), "ok");
	st_buf_reset(&b);
	w(&b, "nix-archive-1|(|type|directory|entry|(|name");
	w_strn(&b, "a\0", 2);
	w(&b, "node|" FILE_NODE(E) "|)|)");
	CHECK_STR(parse_err(&b), "bad entry name");
	memset(big, 'n', 256);
	st_buf_reset(&b);
	w(&b, "nix-archive-1|(|type|directory|entry|(|name");
	w_strn(&b, big, 256);
	CHECK_STR(parse_err(&b), "name too long");
	/* depth: 64 nested directories fail, 63 are fine */
	for (int depth = 63; depth <= 64; depth++) {
		st_buf_reset(&b);
		w(&b, "nix-archive-1");
		for (int i = 0; i < depth; i++)
			w(&b, "(|type|directory|entry|(|name|d|node");
		w(&b, FILE_NODE(E));
		for (int i = 0; i < depth; i++)
			w(&b, ")|)");
		CHECK_STR(parse_err(&b), depth == 64 ? "too deep" : "ok");
	}
	st_buf_reset(&b);
	w(&b, "nix-archive-1|" FILE_NODE("a"));
	st_buf_putc(&b, 0);
	CHECK_STR(parse_err(&b), "trailing data");
	st_buf_free(&b);
}

/* ---- unpack ---- */

static st_narinfo *info_for(const st_buf *nar, const char *compression, const void *file, size_t file_n)
{
	uint8_t sum[32], fsum[32];
	st_sha256(nar->p, nar->n, sum);
	st_sha256(file, file_n, fsum);
	char h[64], fh[64];
	st_nix32_encode(sum, 32, h);
	st_nix32_encode(fsum, 32, fh);
	st_buf t = {0};
	st_buf_printf(&t,
		      "StorePath: /nix/store/00000000000000000000000000000000-t\nURL: nar/x\nCompression: %s\n"
		      "NarHash: sha256:%s\nNarSize: %zu\nFileHash: sha256:%s\nFileSize: %zu\n",
		      compression, h, nar->n, fh, file_n);
	st_narinfo *ni = st_narinfo_parse(t.p, t.n, "00000000000000000000000000000000-t");
	st_buf_free(&t);
	return ni;
}

/* Unpacks body (whole, then in 7-byte pieces); returns the error text or
 * "ok". */
static const char *unpack(st_narinfo *ni, const void *body, size_t n, size_t *entries)
{
	static char err[256];
	for (int pieces = 0; pieces < 2; pieces++) {
		st_nix_unpack *u = st_nix_unpack_new(ni, &hash_sink);
		int r = 0;
		if (!pieces) {
			r = st_nix_unpack_feed(u, body, n);
		} else {
			for (size_t i = 0; i < n && !r; i += 7)
				r = st_nix_unpack_feed(u, (const char *)body + i, n - i < 7 ? n - i : 7);
		}
		if (!r)
			r = st_nix_unpack_finish(u);
		if (!pieces) {
			snprintf(err, sizeof err, "%s", r ? st_errmsg() : "ok");
			if (!r && entries)
				st_nix_unpack_entries(u, entries);
		} else {
			CHECK_STR(r ? st_errmsg() : "ok", err);
		}
		st_nix_unpack_free(u);
	}
	return err;
}

static void test_unpack(void)
{
	st_buf nar = {0};
	w(&nar, "nix-archive-1|" FILE_NODE("abc"));
	st_narinfo *ni = info_for(&nar, "none", nar.p, nar.n);
	size_t ne = 0;
	CHECK_STR(unpack(ni, nar.p, nar.n, &ne), "ok");
	CHECK(ne == 1);
#define P "/nix/store/00000000000000000000000000000000-t: "
	ni->file_size++;
	CHECK_STR(unpack(ni, nar.p, nar.n, NULL), P "file size mismatch");
	ni->file_size--;
	ni->file_hash[0] ^= 1;
	CHECK_STR(unpack(ni, nar.p, nar.n, NULL), P "file hash mismatch");
	ni->file_hash[0] ^= 1;
	ni->has_file_size = ni->has_file_hash = false;
	ni->nar_size++;
	CHECK_STR(unpack(ni, nar.p, nar.n, NULL), P "NarSize mismatch");
	ni->nar_size -= 2;
	CHECK_STR(unpack(ni, nar.p, nar.n, NULL), P "NarSize mismatch");
	ni->nar_size++;
	ni->nar_sha256[0] ^= 1;
	CHECK_STR(unpack(ni, nar.p, nar.n, NULL), P "NarHash mismatch");
	ni->nar_sha256[0] ^= 1;
	CHECK_STR(unpack(ni, nar.p, 20, NULL), P "corrupt NAR (unexpected end)");
	ni->compression = "zstd";
	CHECK_STR(unpack(ni, nar.p, nar.n, NULL), P "corrupt NAR (zstd: corrupt input)");
	ni->compression = "xz";
	CHECK_STR(unpack(ni, "", 0, NULL), P "corrupt NAR (xz: unexpected end of input)");
	st_narinfo_free(ni);
	st_buf trail = {0};
	st_buf_put(&trail, nar.p, nar.n);
	st_buf_putc(&trail, 0);
	ni = info_for(&trail, "none", trail.p, trail.n);
	CHECK_STR(unpack(ni, trail.p, trail.n, NULL), P "corrupt NAR (trailing data)");
	st_narinfo_free(ni);
	/* The stream continues after a complete root at NarSize: read to the
	 * end, then the file checks, then NarSize. */
	ni = info_for(&nar, "none", trail.p, trail.n);
	CHECK_STR(unpack(ni, trail.p, trail.n, NULL), P "NarSize mismatch");
	ni->file_size++;
	CHECK_STR(unpack(ni, trail.p, trail.n, NULL), P "file size mismatch");
	st_narinfo_free(ni);
	st_buf_free(&trail);
	st_buf_free(&nar);
#undef P
}

/* ---- real NARs: entries, manifests and ids of the vectors ---- */

static void test_real_nars(void)
{
	tsv t, ids;
	CHECK(tsv_load(&t, VEC "nar.tsv") == 0);
	CHECK(t.n == 3);
	bool have_ids = tsv_load(&ids, MANIFESTS "nix.tsv") == 0;
	CHECK(have_ids);
	for (size_t i = 0; i < t.n; i++) {
		const char *base = t.f[i][0];
		char url[512];
		snprintf(url, sizeof url, "https://cache.nixos.org/%s", t.f[i][1]);
		st_buf body = {0};
		int status = 0;
		int r = st_fetch_doc(url, NULL, 10, "too many redirects", &body, &status);
		CHECK(r == 0);
		if (r) {
			fprintf(stderr, "%s: %s\n", url, st_errmsg());
			st_buf_free(&body);
			continue;
		}
		CHECK(body.n == strtoull(t.f[i][3], NULL, 10));
		char path[512];
		snprintf(path, sizeof path, VEC "narinfo/%.32s.narinfo", base);
		st_narinfo *ni = load_narinfo(path, base);
		CHECK(ni);
		if (!ni) {
			st_buf_free(&body);
			continue;
		}
		CHECK_STR(ni->compression, t.f[i][2]);
		CHECK_STR(ni->nar_hash, t.f[i][6]);
		st_nix_unpack *u = st_nix_unpack_new(ni, &hash_sink);
		r = st_nix_unpack_feed(u, body.p, body.n);
		if (!r)
			r = st_nix_unpack_finish(u);
		CHECK(r == 0);
		if (r)
			fprintf(stderr, "%s: %s\n", base, st_errmsg());
		size_t ne;
		const st_entry *e = st_nix_unpack_entries(u, &ne);
		st_manifest *m = st_nix_manifest(ni, e, ne);
		st_buf text = {0};
		CHECK(st_manifest_encode(m, &text) == 0);
		char id[65];
		st_text_id(text.p, text.n, id);
		snprintf(path, sizeof path, MANIFESTS "nix/%s", base);
		size_t wn;
		char *want = slurp(path, &wn);
		CHECK(want && wn == text.n && !memcmp(want, text.p, wn));
		bool found = false;
		for (size_t k = 0; have_ids && k < ids.n; k++)
			if (!strcmp(ids.f[k][0], base)) {
				found = true;
				CHECK_STR(id, ids.f[k][1]);
			}
		CHECK(found);
		free(want);
		st_buf_free(&text);
		st_manifest_free(m);
		st_nix_unpack_free(u);
		st_narinfo_free(ni);
		st_buf_free(&body);
	}
	tsv_free(&t);
	if (have_ids)
		tsv_free(&ids);
}

/* ---- a keep-alive loopback server for the source ---- */

#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <unistd.h>

#include "sting/fetch.h"

typedef struct {
	char path[256];
	int status;
	char headers[256];
	const char *body;
	size_t n;
} route;

static struct {
	int lfd, port;
	pthread_mutex_t mu;
	route r[32];
	int nr;
	atomic_int requests;
	atomic_int conns;
	char last_accept[128];
} srv = {.mu = PTHREAD_MUTEX_INITIALIZER};

static void route_set(const char *path, int status, const char *headers, const char *body, size_t n)
{
	pthread_mutex_lock(&srv.mu);
	int i = 0;
	while (i < srv.nr && strcmp(srv.r[i].path, path))
		i++;
	if (i == srv.nr)
		srv.nr++;
	snprintf(srv.r[i].path, sizeof srv.r[i].path, "%s", path);
	srv.r[i].status = status;
	snprintf(srv.r[i].headers, sizeof srv.r[i].headers, "%s", headers ? headers : "");
	srv.r[i].body = body;
	srv.r[i].n = n;
	pthread_mutex_unlock(&srv.mu);
}

static void *srv_conn(void *arg)
{
	int fd = (int)(intptr_t)arg;
	char buf[8192];
	size_t len = 0;
	for (;;) {
		char *end = len ? memmem(buf, len, "\r\n\r\n", 4) : NULL;
		if (!end) {
			ssize_t r = len < sizeof buf ? read(fd, buf + len, sizeof buf - len) : -1;
			if (r <= 0)
				break;
			len += (size_t)r;
			continue;
		}
		size_t hn = (size_t)(end + 4 - buf);
		char path[512] = "";
		sscanf(buf, "GET %511s", path);
		char *acc = memmem(buf, hn, "\r\nAccept: ", 10);
		pthread_mutex_lock(&srv.mu);
		if (!strncmp(path, "/hydra/", 7))
			snprintf(srv.last_accept, sizeof srv.last_accept, "%.*s",
				 acc ? (int)strcspn(acc + 10, "\r") : 0, acc ? acc + 10 : "");
		route rt = {.status = 404, .body = "not found", .n = 9};
		for (int i = 0; i < srv.nr; i++)
			if (!strcmp(srv.r[i].path, path))
				rt = srv.r[i];
		pthread_mutex_unlock(&srv.mu);
		atomic_fetch_add(&srv.requests, 1);
		memmove(buf, buf + hn, len - hn);
		len -= hn;
		char head[512];
		/* a route with Transfer-Encoding sends its body as written */
		bool raw = strstr(rt.headers, "Transfer-Encoding") != NULL;
		int n = raw ? snprintf(head, sizeof head, "HTTP/1.1 %d X\r\n%s\r\n", rt.status, rt.headers)
			    : snprintf(head, sizeof head, "HTTP/1.1 %d X\r\nContent-Length: %zu\r\n%s\r\n", rt.status,
				       rt.n, rt.headers);
		if (write(fd, head, (size_t)n) != n)
			break;
		bool close_after = strstr(rt.headers, "Connection: close") != NULL;
		size_t off = 0;
		while (off < rt.n) {
			ssize_t wr = write(fd, rt.body + off, rt.n - off);
			if (wr <= 0)
				break;
			off += (size_t)wr;
		}
		if (close_after)
			break;
	}
	close(fd);
	return NULL;
}

static void *srv_accept(void *arg)
{
	for (;;) {
		int fd = accept(srv.lfd, NULL, NULL);
		if (fd < 0)
			return NULL;
		pthread_t t;
		atomic_fetch_add(&srv.conns, 1);
		pthread_create(&t, NULL, srv_conn, (void *)(intptr_t)fd);
		pthread_detach(t);
	}
}

static int srv_start(void)
{
	srv.lfd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
	socklen_t al = sizeof a;
	if (bind(srv.lfd, (struct sockaddr *)&a, sizeof a) < 0 || listen(srv.lfd, 64) < 0 ||
	    getsockname(srv.lfd, (struct sockaddr *)&a, &al) < 0)
		return -1;
	srv.port = ntohs(a.sin_port);
	pthread_t t;
	pthread_create(&t, NULL, srv_accept, NULL);
	pthread_detach(t);
	return 0;
}

#define LIBGCC "g60m3aky9f59wgy1gi0y06xwmbw19d6m-xgcc-16.2.0-libgcc"
#define LIBGCC_NAR "/cache/nar/02crsn39w9wxan1z3dz9g1zb76l09jb462qzb3q8r8zic4p2k6rg.nar.zst"

static char warn_buf[4096];

static FILE *warn_file(void)
{
	memset(warn_buf, 0, sizeof warn_buf);
	return fmemopen(warn_buf, sizeof warn_buf, "w");
}

static st_nix_source *new_source(st_store *st, int64_t ttl, FILE *w)
{
	char cache[128], hydra[128];
	snprintf(cache, sizeof cache, "http://127.0.0.1:%d/cache/", srv.port);
	snprintf(hydra, sizeof hydra, "http://127.0.0.1:%d/hydra/", srv.port);
	const char *keys[] = {NIXOS_KEY};
	st_nix_config cfg = {.cache = cache, .keys = keys, .n_keys = 1, .arch = "x86_64", .ttl = ttl};
	st_nix_source *s = st_nix_source_new(st, &cfg, w);
	if (s)
		st_nix_source_set_hydra(s, hydra);
	return s;
}

static const char *resolve_err(st_store *st, const char *const *world, size_t n)
{
	static char err[512];
	st_nix_source *s = new_source(st, 3600, NULL);
	st_nix_closure *c = st_nix_resolve(s, world, n);
	snprintf(err, sizeof err, "%s", c ? "ok" : st_errmsg());
	st_nix_closure_free(c);
	st_nix_source_free(s);
	return err;
}

static int rm_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw)
{
	return remove(path);
}

static int open_dir(const char *path, const struct stat *sb, int flag, struct FTW *ftw)
{
	if (flag == FTW_D)
		chmod(path, 0700);
	return 0;
}

/* rm -rf of the test's own temporary directory; materialized trees keep
 * read-only directory modes, so directories are made writable first. */
static int rm_tree(const char *root)
{
	nftw(root, open_dir, 16, FTW_PHYS);
	return nftw(root, rm_entry, 16, FTW_DEPTH | FTW_PHYS);
}

static void test_source(void)
{
	char root[] = "/tmp/test_nix.XXXXXX";
	CHECK(mkdtemp(root) != NULL);
	char d[3][300];
	const char *names[] = {"run", "cache", "home"};
	const char *vars[] = {"XDG_RUNTIME_DIR", "XDG_CACHE_HOME", "HOME"};
	for (int i = 0; i < 3; i++) {
		snprintf(d[i], sizeof d[i], "%s/%s", root, names[i]);
		mkdir(d[i], 0700);
		setenv(vars[i], d[i], 1);
	}
	char cache_url[128];
	snprintf(cache_url, sizeof cache_url, "http://127.0.0.1:%d/cache/", srv.port);
	const char *store_keys[] = {NIXOS_KEY};
	st_store_opts o = {.store = "disk",
			   .ram_store_max_percent = 50,
			   .keep = 3,
			   .index_ttl = 3600,
			   .nix_cache = cache_url,
			   .nix_keys = store_keys,
			   .n_nix_keys = 1};
	st_store *st = st_store_open(&o, stderr);
	CHECK(st);
	if (!st)
		return;
	size_t nn;
	char *ni_text = slurp(VEC "narinfo/g60m3aky9f59wgy1gi0y06xwmbw19d6m.narinfo", &nn);
	st_buf nar = {0};
	int status;
	CHECK(st_fetch_doc("https://cache.nixos.org/nar/02crsn39w9wxan1z3dz9g1zb76l09jb462qzb3q8r8zic4p2k6rg.nar.zst",
			   NULL, 10, "too many redirects", &nar, &status) == 0);
	static const char info[] = "StoreDir: /nix/store\nWantMassQuery: 1\nPriority: 40\n";
	route_set("/cache/nix-cache-info", 200, NULL, info, sizeof info - 1);
	route_set("/cache/g60m3aky9f59wgy1gi0y06xwmbw19d6m.narinfo", 200, NULL, ni_text, nn);
	route_set(LIBGCC_NAR, 200, NULL, nar.p, nar.n);
	char loc[128];
	route_set("/hydra/libgcc.x86_64-linux/latest-finished", 302, "Location: /build/1\r\n", "", 0);
	static const char json[] = "{\"id\":1,\"buildoutputs\":{\"out\":{\"path\":\"/nix/store/" LIBGCC "\"}}}";
	route_set("/build/1", 200, NULL, json, sizeof json - 1);

	/* resolve + fetch */
	FILE *w = warn_file();
	st_nix_source *s = new_source(st, 3600, w);
	CHECK(s);
	const char *world[] = {"busybox", "nix:libgcc", ("nix:/nix/store/" LIBGCC)};
	st_nix_closure *c = st_nix_resolve(s, world, 3);
	CHECK(c);
	if (!c)
		fprintf(stderr, "resolve: %s\n", st_errmsg());
	if (c) {
		CHECK(st_nix_closure_paths(c) == 1);
		CHECK(st_nix_closure_need(c) == 202272);
		const st_pkgref *refs;
		size_t nr;
		CHECK(!st_nix_closure_known(c, &refs, &nr));
		st_nix_result res;
		CHECK(st_nix_fetch(c, ST_TIER_DISK, &res) == 0);
		CHECK(res.downloaded == 1 && res.bytes == 95571 && res.n_pkgs == 1);
		CHECK_STR(res.pkgs[0].id, "d44b1a00519dfdf406ff8ba6736ef347877a44f6d92e01113e765c781c861b14");
		CHECK_STR(res.pkgs[0].label, "/nix/store/" LIBGCC);
		CHECK(res.n_profile == 2 && !strcmp(res.profile[0].path, "nix/profile") &&
		      !strcmp(res.profile[1].path, "nix/profile/bin") && res.profile[1].mode == 0755);
		CHECK(res.end_ns >= res.start_ns);
		st_buf det = {0};
		st_nix_result_detail(&res, &det);
		CHECK_STR(det.p, "1 paths, 1 downloaded, 93.3 KiB");
		st_buf_free(&det);
		char id[65];
		CHECK(st_store_key(st, "nix-g60m3aky9f59wgy1gi0y06xwmbw19d6m", id) == 1);
		st_manifest *m = st_store_manifest(st, id);
		CHECK(m);
		for (size_t i = 0; m && i < m->n_ent; i++)
			if (m->ent[i].type == 'f')
				CHECK(st_store_has_object(st, m->ent[i].sum, m->ent[i].mode, NULL));
		st_manifest_free(m);
	}
	st_nix_closure_free(c);
	char *fresh = st_nix_fresh_hydra(s, "libgcc");
	CHECK_STR(fresh, "/nix/store/" LIBGCC);
	free(fresh);
	CHECK(!st_nix_fresh_hydra(s, "other"));
	st_nix_source_free(s);
	fclose(w);
	CHECK_STR(warn_buf, "");

	/* known now: no request at all */
	int before = atomic_load(&srv.requests);
	s = new_source(st, 3600, NULL);
	c = st_nix_resolve(s, world, 3);
	CHECK(c && atomic_load(&srv.requests) == before);
	const st_pkgref *refs = NULL;
	size_t nr = 0;
	CHECK(c && st_nix_closure_known(c, &refs, &nr) && nr == 1 &&
	      !strcmp(refs[0].id, "d44b1a00519dfdf406ff8ba6736ef347877a44f6d92e01113e765c781c861b14"));
	if (c) {
		st_nix_result res;
		CHECK(st_nix_fetch(c, ST_TIER_DISK, &res) == 0 && res.downloaded == 0 && res.bytes == 0);
	}
	st_nix_closure_free(c);
	st_nix_source_free(s);

	/* a stale answer: refreshed; a failing refresh warns and uses it */
	s = new_source(st, 0, NULL);
	CHECK(!st_nix_fresh_hydra(s, "libgcc"));
	st_nix_source_free(s);
	route_set("/hydra/libgcc.x86_64-linux/latest-finished", 503, NULL, "", 0);
	w = warn_file();
	s = new_source(st, 0, w);
	const char *w1[] = {"nix:libgcc"};
	c = st_nix_resolve(s, w1, 1);
	CHECK(c);
	st_nix_closure_free(c);
	st_nix_source_free(s);
	fclose(w);
	char want[512];
	snprintf(want, sizeof want,
		 "sting: env: http://127.0.0.1:%d/hydra/libgcc.x86_64-linux/latest-finished: HTTP 503; using the answer "
		 "fetched %ss ago\n",
		 srv.port, warn_buf[0] && strstr(warn_buf, "fetched 1s ago") ? "1" : "0");
	CHECK_STR(warn_buf, want);
	/* 404 and bad answers never fall back */
	route_set("/hydra/libgcc.x86_64-linux/latest-finished", 404, NULL, "", 0);
	s = new_source(st, 0, NULL);
	c = st_nix_resolve(s, w1, 1);
	CHECK(!c);
	CHECK_STR(st_errmsg(), "nix:libgcc: no finished Hydra build of nixpkgs/trunk/libgcc.x86_64-linux");
	st_nix_source_free(s);
	static const char bad_json[] = "{\"buildoutputs\":{\"out\":{\"path\":\"/gnu/store/x\"}}}";
	route_set("/hydra/libgcc.x86_64-linux/latest-finished", 200, NULL, bad_json, sizeof bad_json - 1);
	s = new_source(st, 0, NULL);
	c = st_nix_resolve(s, w1, 1);
	CHECK(!c);
	CHECK_STR(st_errmsg(), "nix:libgcc: no finished Hydra build of nixpkgs/trunk/libgcc.x86_64-linux");
	st_nix_source_free(s);
	/* JSON field names match case-insensitively, the last match wins */
	static const char json2[] = "{\"BuildOutputs\":{\"out\":{\"path\":\"/nix/store/x\"}},\"buildoutputs\":{\"out\":{"
				    "\"Path\":\"/nix/store/" LIBGCC "\"}}}";
	route_set("/hydra/libgcc.x86_64-linux/latest-finished", 200, NULL, json2, sizeof json2 - 1);
	s = new_source(st, 0, NULL);
	c = st_nix_resolve(s, w1, 1);
	CHECK(c);
	CHECK_STR(srv.last_accept, "application/json");
	st_nix_closure_free(c);
	st_nix_source_free(s);
	/* A fresh cached answer wins; a zero-TTL refresh must use its new
	 * validated output, not the old output validated for fallback. */
	static const char changed_json[] = "{\"buildoutputs\":{\"out\":{\"path\":\"/nix/store/" HELLO "\"}}}";
	route_set("/hydra/libgcc.x86_64-linux/latest-finished", 200, NULL, changed_json, sizeof changed_json - 1);
	before = atomic_load(&srv.requests);
	s = new_source(st, 3600, NULL);
	c = st_nix_resolve(s, w1, 1);
	CHECK(c && st_nix_closure_paths(c) == 1 && atomic_load(&srv.requests) == before);
	st_nix_closure_free(c);
	st_nix_source_free(s);
	const char *hashes[] = {"5z2yp3ysx8476c8g5w25b0smlgkjvaq3", "h4wfwic161kxrr74jlzla5lsm28hgary",
				"g60m3aky9f59wgy1gi0y06xwmbw19d6m", "q0lbdx5yv93a3md74kjhm0v2kljjii89",
				"jp8ql2fnd61xhvb4vsfp0bqwrzf16qrp"};
	for (size_t i = 0; i < ST_ARRAY_LEN(hashes); i++) {
		char path[256], rel[64];
		snprintf(path, sizeof path, VEC "narinfo/%s.narinfo", hashes[i]);
		size_t n;
		char *text = slurp(path, &n);
		CHECK(text);
		if (text) {
			snprintf(rel, sizeof rel, "narinfo/%s.narinfo", hashes[i]);
			CHECK(st_store_write_cache(st, rel, text, n) == 0);
			free(text);
		}
	}
	s = new_source(st, 0, NULL);
	c = st_nix_resolve(s, w1, 1);
	CHECK(c && st_nix_closure_paths(c) == 5);
	CHECK(!st_nix_fresh_hydra(s, "libgcc"));
	st_nix_closure_free(c);
	st_nix_source_free(s);
	s = new_source(st, 3600, NULL);
	fresh = st_nix_fresh_hydra(s, "libgcc");
	CHECK_STR(fresh, "/nix/store/" HELLO);
	free(fresh);
	st_nix_source_free(s);
	st_nix_config untrusted = {.cache = cache_url, .arch = "x86_64", .ttl = 3600};
	s = st_nix_source_new(st, &untrusted, NULL);
	CHECK(s);
	snprintf(loc, sizeof loc, "http://127.0.0.1:%d/hydra/", srv.port);
	st_nix_source_set_hydra(s, loc);
	before = atomic_load(&srv.requests);
	c = st_nix_resolve(s, w1, 1);
	CHECK(!c && atomic_load(&srv.requests) == before);
	st_nix_closure_free(c);
	st_nix_source_free(s);
	s = new_source(st, 0, NULL);
	st_nix_cancel(s);
	c = st_nix_resolve(s, w1, 1);
	CHECK(!c);
	st_nix_closure_free(c);
	st_nix_source_free(s);
	route_set("/hydra/libgcc.x86_64-linux/latest-finished", 200, NULL, json2, sizeof json2 - 1);
	s = new_source(st, 0, NULL);
	c = st_nix_resolve(s, w1, 1);
	CHECK(c && st_nix_closure_paths(c) == 1);
	st_nix_closure_free(c);
	st_nix_source_free(s);
	/* redirect loop, HTTP errors, the first failing lookup in world order */
	snprintf(loc, sizeof loc, "Location: /hydra/loop.x86_64-linux/latest-finished\r\n");
	route_set("/hydra/loop.x86_64-linux/latest-finished", 301, loc, "", 0);
	route_set("/hydra/boom.x86_64-linux/latest-finished", 500, NULL, "", 0);
	const char *w2[] = {"nix:loop", "nix:boom"};
	snprintf(want, sizeof want, "http://127.0.0.1:%d/hydra/loop.x86_64-linux/latest-finished: too many redirects",
		 srv.port);
	CHECK_STR(resolve_err(st, w2, 2), want);
	const char *w3[] = {"nix:boom", "nix:loop"};
	snprintf(want, sizeof want, "http://127.0.0.1:%d/hydra/boom.x86_64-linux/latest-finished: HTTP 500", srv.port);
	CHECK_STR(resolve_err(st, w3, 2), want);
	const char *w4[] = {"nix:a b"};
	CHECK_STR(resolve_err(st, w4, 1),
		  "\"nix:a b\" is not a package (name[@tag][op version], nix:<attribute> or "
		  "nix:/nix/store/<hash>-<name>)");
	/* narinfo errors: 404, signature; the path whose base sorts first */
	const char *w5[] = {"nix:/nix/store/zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz-b",
			    "nix:/nix/store/00000000000000000000000000000000-a"};
	snprintf(want, sizeof want,
		 "/nix/store/00000000000000000000000000000000-a: no narinfo in http://127.0.0.1:%d/cache/", srv.port);
	CHECK_STR(resolve_err(st, w5, 2), want);
	st_buf bad = {0};
	st_buf_puts(&bad, "StorePath: /nix/store/zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz-b\nURL: nar/x\nNarHash: " HELLO_HASH
			  "\nNarSize: 5\n");
	route_set("/cache/zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz.narinfo", 200, NULL, bad.p, bad.n);
	CHECK_STR(resolve_err(st, w5 + 0, 1),
		  "/nix/store/zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz-b: no valid signature from a trusted key");
	route_set("/cache/zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz.narinfo", 200, NULL, "Foo\n", 4);
	CHECK_STR(resolve_err(st, w5 + 0, 1),
		  "/nix/store/zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz-b: corrupt narinfo (expecting ': ' at line 1)");
	/* StoreDir */
	static const char gnu[] = "StoreDir: /gnu/store\n";
	route_set("/cache/nix-cache-info", 200, NULL, gnu, sizeof gnu - 1);
	snprintf(want, sizeof want, "http://127.0.0.1:%d/cache/: StoreDir is \"/gnu/store\", not /nix/store", srv.port);
	{
		/* the cached nix-cache-info is fresh for a TTL of 3600: use 0 */
		st_nix_source *s0 = new_source(st, 0, NULL);
		st_nix_closure *c0 = st_nix_resolve(s0, w5 + 0, 1);
		CHECK(!c0);
		CHECK_STR(st_errmsg(), want);
		st_nix_closure_free(c0);
		st_nix_source_free(s0);
	}
	route_set("/cache/nix-cache-info", 200, NULL, info, sizeof info - 1);

	/* The "nix" re-fetcher (registered at program start): an env whose
	 * tree is libgcc alone, one object deleted from the store, loaded. */
	char pkg_id[65];
	CHECK(st_store_key(st, "nix-g60m3aky9f59wgy1gi0y06xwmbw19d6m", pkg_id) == 1);
	st_manifest *pm = st_store_manifest(st, pkg_id);
	CHECK(pm);
	if (pm) {
		st_tree *tr = st_tree_new();
		CHECK(st_tree_apply(tr, pm) == 0);
		st_manifest *tm = st_tree_manifest(tr);
		char tree_id[65], layer_id[65], env_id[65];
		CHECK(st_store_put_manifest(st, tm, tree_id) == 0);
		st_manifest *lm = st_manifest_new(ST_KIND_LAYER);
		const char *kind[] = {"scripts"}, *basef[] = {tree_id};
		st_manifest_add_meta(lm, "kind", kind, 1);
		st_manifest_add_meta(lm, "base", basef, 1);
		CHECK(st_store_put_manifest(st, lm, layer_id) == 0);
		const char *ew[] = {"nix:/nix/store/" LIBGCC};
		st_pkgref pr = {.id = pkg_id, .label = "/nix/store/" LIBGCC};
		st_env e = {.arch = "x86_64",
			    .alpine = "v3.24",
			    .mirror = "https://dl-cdn.alpinelinux.org/alpine",
			    .world = ew,
			    .n_world = 1,
			    .nix_cache = cache_url,
			    .pkgs = &pr,
			    .n_pkgs = 1,
			    .layer = layer_id,
			    .tree = tree_id};
		CHECK(st_store_put_env(st, &e, env_id) == 0);
		const st_entry *victim = NULL;
		for (size_t i = 0; i < pm->n_ent && !victim; i++)
			if (pm->ent[i].type == 'f' && pm->ent[i].size > 0)
				victim = &pm->ent[i];
		CHECK(victim);
		if (victim) {
			char *op = st_store_object_path(st, ST_TIER_DISK, victim->sum, victim->mode);
			CHECK(unlink(op) == 0);
			CHECK(!st_store_has_object(st, victim->sum, victim->mode, NULL));
			int before_load = atomic_load(&srv.requests);
			st_use *use = st_store_load(st, env_id);
			CHECK(use);
			if (!use)
				fprintf(stderr, "load: %s\n", st_errmsg());
			CHECK(st_store_has_object(st, victim->sum, victim->mode, NULL));
			CHECK(atomic_load(&srv.requests) > before_load);
			st_use_release(use);
			free(op);
		}
		st_manifest_free(lm);
		st_manifest_free(tm);
		st_tree_free(tr);
		st_manifest_free(pm);
	}
	st_buf_free(&bad);
	st_store_close(st);
	free(ni_text);
	st_buf_free(&nar);
	st_fetch_reset();
	CHECK(rm_tree(root) == 0);
}

/* src/fetch.c on the loopback server: keep-alive reuse, chunked bodies,
 * redirects, statuses and system errors. */
static void test_fetch(void)
{
	char url[256];
	st_buf body = {0};
	int status = -1;
	static const char hello[] = "hello";
	route_set("/f/plain", 200, NULL, hello, 5);
	static const char chunked[] = "2\r\nhe\r\n3;ext=1\r\nllo\r\n0\r\nX-Trailer: y\r\n\r\n";
	route_set("/f/chunked", 200, "Transfer-Encoding: chunked\r\n", chunked, sizeof chunked - 1);
	static const char badchunk[] = "5\r\nhelloXX";
	route_set("/f/badchunk", 200, "Transfer-Encoding: chunked\r\nConnection: close\r\n", badchunk,
		  sizeof badchunk - 1);
	route_set("/f/redir", 302, "Location: plain\r\n", "moved", 5);
	route_set("/f/missing", 404, NULL, "no", 2);
	st_fetch_reset();
	int conns = atomic_load(&srv.conns);
	for (int i = 0; i < 3; i++) {
		snprintf(url, sizeof url, "http://127.0.0.1:%d/f/%s", srv.port, i == 1 ? "chunked" : "plain");
		st_buf_reset(&body);
		CHECK(st_fetch_doc(url, NULL, 0, "too many redirects", &body, &status) == 0 && status == 200);
		CHECK(body.n == 5 && !memcmp(body.p, "hello", 5));
	}
	CHECK(atomic_load(&srv.conns) == conns + 1); /* one keep-alive connection */
	snprintf(url, sizeof url, "http://127.0.0.1:%d/f/redir", srv.port);
	st_buf_reset(&body);
	CHECK(st_fetch_doc(url, NULL, 1, "too many redirects", &body, &status) == 0 && body.n == 5);
	st_buf_reset(&body);
	CHECK(st_fetch_doc(url, NULL, 0, "too many redirects", &body, &status) < 0);
	CHECK_STR(st_errmsg(), "too many redirects");
	snprintf(url, sizeof url, "http://127.0.0.1:%d/f/missing", srv.port);
	CHECK(st_fetch_doc(url, NULL, 0, "x", &body, &status) < 0 && status == 404);
	CHECK_STR(st_errmsg(), "HTTP 404");
	snprintf(url, sizeof url, "http://127.0.0.1:%d/f/badchunk", srv.port);
	st_buf_reset(&body);
	CHECK(st_fetch_doc(url, NULL, 0, "x", &body, &status) < 0);
	CHECK_STR(st_errmsg(), "malformed chunked encoding");
	/* a port nobody listens on */
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
	socklen_t al = sizeof a;
	bind(fd, (struct sockaddr *)&a, sizeof a);
	getsockname(fd, (struct sockaddr *)&a, &al);
	snprintf(url, sizeof url, "http://127.0.0.1:%d/", ntohs(a.sin_port));
	close(fd);
	CHECK(st_fetch_doc(url, NULL, 0, "x", &body, &status) < 0 && status == 0);
	CHECK_STR(st_errmsg(), "connection refused");
	CHECK(st_fetch_doc("http://sting-test.invalid/", NULL, 0, "x", &body, &status) < 0);
	CHECK_STR(st_errmsg(), "no such host");
	st_buf_free(&body);
	st_fetch_reset();
}

int main(void)
{
	test_nix32();
	test_paths();
	test_narinfo();
	test_fingerprints();
	test_nar();
	test_unpack();
	test_real_nars();
	CHECK(srv_start() == 0);
	test_fetch();
	test_source();
	if (failures) {
		fprintf(stderr, "test_nix: %d failures\n", failures);
		return 1;
	}
	printf("test_nix: ok\n");
	return 0;
}
