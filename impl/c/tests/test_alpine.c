/* test_alpine.c - the Alpine source (spec/env.md sections 3 and 7):
 * repositories, world, fnmatch, the scripts.tar.gz writer, package and
 * index verification on hand-built archives, and the manifest vectors of
 * spec/vectors/env/manifests/apk (package manifests and the
 * env-scripts-false fixture), reproduced from the pinned .apk files
 * fetched by URL (skipped without network). Every test uses temporary
 * XDG_RUNTIME_DIR, XDG_CACHE_HOME and HOME. */
#include "alpine_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "sting/fetch.h"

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
		if (!g_ || strcmp(g_, w_) != 0) {                                                    \
			fprintf(stderr, "%s:%d: got\n  %s\nwant\n  %s\n", __FILE__, __LINE__,         \
				g_ ? g_ : "(null)", w_);                                             \
			failures++;                                                          \
		}                                                                                    \
	} while (0)

static char tmproot[] = "/tmp/sting-test-alpine-XXXXXX";

static void setup_env(void)
{
	if (!mkdtemp(tmproot)) {
		perror("mkdtemp");
		exit(1);
	}
	const char *sub[3] = {"run", "cache", "home"};
	const char *var[3] = {"XDG_RUNTIME_DIR", "XDG_CACHE_HOME", "HOME"};
	for (int i = 0; i < 3; i++) {
		char p[256];
		snprintf(p, sizeof p, "%s/%s", tmproot, sub[i]);
		mkdir(p, 0700);
		setenv(var[i], p, 1);
	}
}

static void cleanup(void)
{
	char cmd[300];
	snprintf(cmd, sizeof cmd, "chmod -R u+w %s 2>/dev/null; rm -rf %s", tmproot, tmproot);
	if (system(cmd) != 0)
		fprintf(stderr, "cleanup failed\n");
}

static st_store *open_store(void)
{
	st_store_opts o = {.store = "disk", .keep = 3, .index_ttl = 3600, .ram_store_max_percent = 25};
	st_store *st = st_store_open(&o, stderr);
	if (!st) {
		fprintf(stderr, "store: %s\n", st_errmsg());
		exit(1);
	}
	return st;
}

static uint8_t *slurp(const char *path, size_t *n)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	st_buf b = {0};
	char tmp[65536];
	size_t r;
	st_buf_put(&b, "", 0);
	while ((r = fread(tmp, 1, sizeof tmp, f)) > 0)
		st_buf_put(&b, tmp, r);
	fclose(f);
	*n = b.n;
	return (uint8_t *)b.p;
}

/* ---- repositories ---- */

static void test_repos(void)
{
	const char *m = "https://dl-cdn.alpinelinux.org/alpine";
	const char *elems[] = {"main",
			       "set -default rel=edge",
			       "set rel=v3.24",
			       "@t https://x.org/${rel}/ testing community",
			       "ndx @n file:///srv/repo/APKINDEX.tar.gz",
			       "v2 /local/repo/"};
	st_alpine_repo *r;
	size_t n, ne;
	st_alpine_repo_error *e;
	char *kerr;
	st_alpine_expand_repos(elems, 6, m, "3.24", "x86_64", &r, &n, &e, &ne, &kerr);
	CHECK(ne == 0 && !kerr && n == 5);
	if (n == 5) {
		CHECK(!r[0].tag && !r[0].ndx);
		CHECK_STR(r[0].url, "https://dl-cdn.alpinelinux.org/alpine/v3.24/main");
		CHECK_STR(r[1].tag, "@t");
		CHECK_STR(r[1].url, "https://x.org/v3.24/testing");
		CHECK_STR(r[2].url, "https://x.org/v3.24/community");
		CHECK(r[3].ndx);
		CHECK_STR(r[3].tag, "@n");
		CHECK_STR(r[3].url, "file:///srv/repo/APKINDEX.tar.gz");
		CHECK_STR(r[4].url, "/local/repo");
		st_buf b = {0};
		st_alpine_repo_package_url(&b, &r[3], "x86_64", "a", "1-r0");
		CHECK_STR(b.p, "file:///srv/repo/a-1-r0.apk");
		CHECK(st_alpine_repo_local(&r[3]));
		st_buf_reset(&b);
		st_alpine_repo_index_url(&b, &r[0], "x86_64");
		CHECK_STR(b.p, "https://dl-cdn.alpinelinux.org/alpine/v3.24/main/x86_64/APKINDEX.tar.gz");
		st_buf_free(&b);
	}
	st_alpine_repos_free(r, n);
	const char *bad[] = {"main",      "main",           "v3 https://a/b",           "foo bar", "${x}",
			     "ndx https://a/b.tar.gz c", "https://a/${nope}", "ndx https://a/P.adb"};
	st_alpine_expand_repos(bad, 8, m, "edge", "x86_64", &r, &n, &e, &ne, &kerr);
	const char *want[] = {
		"\"main\" is listed twice",
		"\"v3 https://a/b\": v3 (Packages.adb) repositories are not supported",
		"\"foo bar\" is not a repository (a name, or [v2|ndx] [@tag] url [component\u2026], or set [-default] "
		"key=value)",
		"\"${x}\": undefined variable \"x\"",
		"\"ndx https://a/b.tar.gz c\" is not a repository (a name, or [v2|ndx] [@tag] url [component\u2026], or "
		"set [-default] key=value)",
		"\"https://a/${nope}\": undefined variable \"nope\"",
		"\"ndx https://a/P.adb\": v3 (Packages.adb) repositories are not supported",
	};
	CHECK(ne == 7);
	for (size_t i = 0; i < ne && i < 7; i++)
		CHECK_STR(e[i].msg, want[i]);
	st_alpine_repo_errors_free(e, ne);
	st_alpine_expand_repos(NULL, 0, m, "edge", "x86_64", &r, &n, &e, &ne, &kerr);
	CHECK_STR(kerr, "must have between 1 and 32 repositories, got 0");
	free(kerr);
	st_buf f = {0};
	const char *rf[] = {"main", "@t https://x"};
	st_alpine_repositories_file(&f, rf, 2, m, "edge");
	CHECK_STR(f.p, "https://dl-cdn.alpinelinux.org/alpine/edge/main\n@t https://x\n");
	st_buf_free(&f);
	const char *arch;
	CHECK(st_alpine_arch("riscv64", &arch) < 0);
	CHECK_STR(st_errmsg(), "unsupported architecture \"riscv64\" (x86_64 and aarch64 are supported)");
}

static void test_world(void)
{
	const char *pk[] = {"a", "b>1", "a"}, *args[] = {"nix:hello", "b>1"};
	char **w;
	size_t n;
	CHECK(alp_world(pk, 3, args, 2, &w, &n) == 0);
	st_buf j = {0};
	for (size_t i = 0; i < n; i++) {
		st_buf_printf(&j, "%s%s", i ? " " : "", w[i]);
		free(w[i]);
	}
	free(w);
	CHECK_STR(j.p, "a b>1 nix:hello bash");
	st_buf_free(&j);
	const char *pb[] = {"bash@edge"};
	CHECK(alp_world(pb, 1, NULL, 0, &w, &n) == 0 && n == 1);
	free(w[0]);
	free(w);
	const char *bad[] = {"a b"};
	CHECK(alp_world(bad, 1, NULL, 0, &w, &n) < 0);
	CHECK_STR(st_errmsg(),
		  "\"a b\" is not a package (name[@tag][op version], nix:<attribute> or nix:/nix/store/<hash>-<name>)");
}

static void test_fnmatch(void)
{
	CHECK(alp_fnmatch("/usr/lib/python3*", "/usr/lib/python3.14"));
	CHECK(!alp_fnmatch("/usr/share/*", "/usr/share/a/b"));
	CHECK(alp_fnmatch("/lib/modules/*", "/lib/modules/6.1"));
	CHECK(alp_fnmatch("/etc/[a-c]*", "/etc/bash"));
	CHECK(!alp_fnmatch("/etc/[!a-c]*", "/etc/bash"));
	CHECK(!alp_fnmatch("/a?c", "/a/c"));
	CHECK(alp_fnmatch("/usr/bin", "/usr/bin"));
}

/* Decodes one gzip stream fully with st_codec. */
static int gunzip(const void *p, size_t n, st_buf *out)
{
	st_codec c;
	st_codec_init(&c, ST_CODEC_GZIP);
	c.next_in = p;
	c.avail_in = n;
	c.in_end = true;
	uint8_t buf[65536];
	int r = -1;
	for (;;) {
		c.next_out = buf;
		c.avail_out = sizeof buf;
		st_codec_status s = st_codec_decode(&c);
		st_buf_put(out, buf, sizeof buf - c.avail_out);
		if (s == ST_CODEC_DONE) {
			r = 0;
			break;
		}
		if (s == ST_CODEC_ERROR)
			break;
	}
	st_codec_end(&c);
	return r;
}

static void test_stored_gzip(void)
{
	size_t sizes[] = {0, 1, 65535, 65536, 200000};
	for (size_t i = 0; i < 5; i++) {
		char *data = malloc(sizes[i] + 1);
		memset(data, 'a', sizes[i]);
		st_buf g = {0}, out = {0};
		alp_stored_gzip(&g, data, sizes[i]);
		CHECK(g.n >= 10 && !memcmp(g.p, "\x1f\x8b\x08\0\0\0\0\0\0\x03", 10));
		CHECK(gunzip(g.p, g.n, &out) == 0 && out.n == sizes[i] && (!sizes[i] || !memcmp(out.p, data, out.n)));
		st_buf_free(&g);
		st_buf_free(&out);
		free(data);
	}
	st_buf g = {0};
	alp_stored_gzip(&g, "", 0);
	char hex[64];
	st_hex((const uint8_t *)g.p, g.n, hex);
	CHECK_STR(hex, "1f8b0800000000000003010000ffff0000000000000000");
	st_buf_free(&g);
}

/* ---- hand-built archives ---- */

typedef struct {
	const char *name, *link;
	char typ;
	const char *data;
	unsigned mode;
	const char *pax_key, *pax_val;
} tent;

static void put_oct(uint8_t *f, size_t n, unsigned long long v)
{
	char tmp[32];
	snprintf(tmp, sizeof tmp, "%0*llo", (int)n - 1, v);
	memcpy(f, tmp, n - 1);
	f[n - 1] = 0;
}

static void hdr(st_buf *b, const char *name, const char *link, char typ, size_t size, unsigned mode)
{
	uint8_t h[512] = {0};
	memcpy(h, name, strlen(name));
	put_oct(h + 100, 8, mode);
	put_oct(h + 108, 8, 0);
	put_oct(h + 116, 8, 0);
	put_oct(h + 124, 12, size);
	put_oct(h + 136, 12, 0);
	h[156] = (uint8_t)typ;
	if (link)
		memcpy(h + 157, link, strlen(link));
	memcpy(h + 257, "ustar\0" "00", 8);
	memcpy(h + 265, "root", 4);
	memcpy(h + 297, "root", 4);
	memset(h + 148, ' ', 8);
	unsigned sum = 0;
	for (int i = 0; i < 512; i++)
		sum += h[i];
	put_oct(h + 148, 7, sum);
	st_buf_put(b, h, 512);
}

static void pad(st_buf *b, size_t n)
{
	static const uint8_t z[512];
	if (n % 512)
		st_buf_put(b, z, 512 - n % 512);
}

static void tar_of(st_buf *b, const tent *e, size_t n, bool end)
{
	for (size_t i = 0; i < n; i++) {
		if (e[i].pax_key) {
			char rec[256];
			size_t body = strlen(e[i].pax_key) + strlen(e[i].pax_val) + 3;
			size_t len = body + 1;
			char num[32];
			snprintf(num, sizeof num, "%zu", len + 1);
			len = body + strlen(num);
			snprintf(num, sizeof num, "%zu", len);
			snprintf(rec, sizeof rec, "%s %s=%s\n", num, e[i].pax_key, e[i].pax_val);
			hdr(b, "PaxHeaders/x", NULL, 'x', strlen(rec), 0644);
			st_buf_put(b, rec, strlen(rec));
			pad(b, strlen(rec));
		}
		size_t size = e[i].typ == '0' ? strlen(e[i].data ? e[i].data : "") : 0;
		hdr(b, e[i].name, e[i].link, e[i].typ, size, e[i].mode);
		if (size) {
			st_buf_put(b, e[i].data, size);
			pad(b, size);
		}
	}
	if (end) {
		static const uint8_t z[1024];
		st_buf_put(b, z, 1024);
	}
}

static void gz_tar(st_buf *out, const tent *e, size_t n, bool end)
{
	st_buf t = {0};
	tar_of(&t, e, n, end);
	alp_stored_gzip(out, t.p ? t.p : "", t.n);
	st_buf_free(&t);
}

/* A 3-member package; *id the Q1 identity. */
static void apk_of(st_buf *out, tent *control, size_t nc, const tent *data, size_t nd, const char *datahash,
		   char id[64])
{
	st_buf dm = {0}, cm = {0}, sm = {0};
	gz_tar(&dm, data, nd, true);
	uint8_t dh[32];
	st_sha256(dm.p, dm.n, dh);
	char dhex[65];
	st_hex(dh, 32, dhex);
	if (!datahash)
		datahash = dhex;
	char *pk = NULL;
	for (size_t i = 0; i < nc; i++)
		if (!strcmp(control[i].name, ".PKGINFO") && strstr(control[i].data, "DATAHASH")) {
			st_buf p = {0};
			const char *d = control[i].data, *h = strstr(d, "DATAHASH");
			st_buf_put(&p, d, (size_t)(h - d));
			st_buf_puts(&p, datahash);
			st_buf_puts(&p, h + 8);
			pk = p.p;
			control[i].data = pk;
		}
	gz_tar(&cm, control, nc, false);
	tent sig = {".SIGN.RSA.x.rsa.pub", NULL, '0', "sig", 0644, NULL, NULL};
	gz_tar(&sm, &sig, 1, false);
	uint8_t s1[20];
	st_digest(ST_SHA1, cm.p, cm.n, s1);
	static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	char *o = id;
	*o++ = 'Q';
	*o++ = '1';
	for (int i = 0; i < 20; i += 3) {
		unsigned v = (unsigned)s1[i] << 16 | (i + 1 < 20 ? (unsigned)s1[i + 1] << 8 : 0) | (i + 2 < 20 ? s1[i + 2] : 0);
		*o++ = b64[v >> 18 & 63];
		*o++ = b64[v >> 12 & 63];
		*o++ = i + 1 < 20 ? b64[v >> 6 & 63] : '=';
		*o++ = i + 2 < 20 ? b64[v & 63] : '=';
	}
	*o = 0;
	st_buf_put(out, sm.p, sm.n);
	st_buf_put(out, cm.p, cm.n);
	st_buf_put(out, dm.p, dm.n);
	st_buf_free(&dm);
	st_buf_free(&cm);
	st_buf_free(&sm);
	(void)pk; /* freed by the caller through control[i].data */
}

static int extract_mem(st_store *st, const uint8_t *p, size_t n, const alp_pkginfo *info, st_manifest **man,
		       alp_extract_stats *stats)
{
	alp_mem m = {p, n, 0};
	bool pe;
	return alp_extract(st, ST_TIER_DISK, alp_mem_src(&m), info, man, stats, &pe);
}

static void test_extract(st_store *st)
{
	const char *pkginfo_text = "pkgname = a\nreplaces = b\ndatahash = DATAHASH\ntriggers = /usr/lib\n";
	tent control[2] = {{".PKGINFO", NULL, '0', pkginfo_text, 0644, NULL, NULL},
			   {".post-install", NULL, '0', "#!/bin/sh\n", 0755, NULL, NULL}};
	char sha40[41];
	for (int i = 0; i < 20; i++)
		memcpy(sha40 + 2 * i, "ab", 2);
	sha40[40] = 0;
	tent data[] = {
		{".hidden", NULL, '0', "x", 0644, NULL, NULL},
		{"usr/", NULL, '5', NULL, 0755, NULL, NULL},
		{"usr/bin/", NULL, '5', NULL, 0755, NULL, NULL},
		{"usr/bin/x", NULL, '0', "hello", 04755, "APK-TOOLS.checksum.SHA1", sha40},
		{"usr/bin/y", "usr/bin/x", '1', NULL, 0644, NULL, NULL},
		{"usr/bin/z", "x", '2', NULL, 0777, NULL, NULL},
	};
	st_buf b = {0};
	char id[64];
	apk_of(&b, control, 2, data, 6, NULL, id);
	free((char *)control[0].data);
	char cline[80];
	snprintf(cline, sizeof cline, "C:%s", id);
	const char *index[2] = {cline, "P:a"};
	alp_pkginfo info = {"a", "1-r0", "x86_64", id, index, 2};
	st_manifest *man = NULL;
	alp_extract_stats stats;
	int r = extract_mem(st, (uint8_t *)b.p, b.n, &info, &man, &stats);
	if (r < 0)
		fprintf(stderr, "extract: %s\n", st_errmsg());
	CHECK(r == 0);
	if (r == 0) {
		CHECK(stats.files == 2 && stats.new_objects == 2);
		st_buf text = {0};
		CHECK(st_manifest_encode(man, &text) == 0);
		uint8_t hello[32];
		st_sha256("hello", 5, hello);
		char hh[65];
		st_hex(hello, 32, hh);
		char w2[300], w3[200];
		snprintf(w2, sizeof w2, "tar f root root 0 0 %s usr/bin/x\ntar h root root 0 0 %s usr/bin/y\n", sha40,
			 sha40);
		snprintf(w3, sizeof w3, "f 4755 5 %s usr/bin/y\n", hh);
		CHECK(strstr(text.p, "pkginfo replaces%20=%20b\npkginfo triggers%20=%20/usr/lib\nscript post-install "));
		CHECK(strstr(text.p, w2));
		CHECK(strstr(text.p, w3));
		CHECK(strstr(text.p, "l 0777 - - usr/bin/z x\n"));
		CHECK(!strstr(text.p, ".hidden"));
		st_buf_free(&text);
		st_manifest_free(man);
	}
	struct {
		const char *pkginfo;
		bool install;
		int data; /* 0 = data above, 1 = a/../b, 2 = hardlink to nothing */
		const char *dh;
		int mutate; /* 1 append a member, 2 truncate */
		const char *want;
	} cases[] = {
		{pkginfo_text, false, 0, "0000000000000000000000000000000000000000000000000000000000000000", 0,
		 "datahash mismatch"},
		{"pkgname = a\n", false, 0, NULL, 0, "corrupt package (no datahash)"},
		{pkginfo_text, true, 0, NULL, 0, "corrupt package (.INSTALL is not supported)"},
		{pkginfo_text, false, 1, NULL, 0, "corrupt package (a/../b: invalid path)"},
		{pkginfo_text, false, 2, NULL, 0, "corrupt package (a: hardlink to a missing entry)"},
		{pkginfo_text, false, 0, NULL, 1, "corrupt package (expected 3 gzip members, found 4)"},
		{pkginfo_text, false, 0, NULL, 2, "corrupt package (gzip: unexpected end of input)"},
	};
	tent bad1 = {"a/../b", NULL, '0', "x", 0644, NULL, NULL};
	tent bad2 = {"a", "nope", '1', NULL, 0644, NULL, NULL};
	for (size_t i = 0; i < ST_ARRAY_LEN(cases); i++) {
		tent c[2] = {{".PKGINFO", NULL, '0', cases[i].pkginfo, 0644, NULL, NULL},
			     {".INSTALL", NULL, '0', "x", 0644, NULL, NULL}};
		st_buf pb = {0};
		char cid[64];
		const tent *d = cases[i].data == 1 ? &bad1 : cases[i].data == 2 ? &bad2 : data;
		size_t nd = cases[i].data ? 1 : 6;
		apk_of(&pb, c, cases[i].install ? 2 : 1, d, nd, cases[i].dh, cid);
		if (c[0].data != cases[i].pkginfo)
			free((char *)c[0].data);
		if (cases[i].mutate == 1)
			alp_stored_gzip(&pb, "x", 1);
		if (cases[i].mutate == 2)
			pb.n -= 3;
		alp_pkginfo ci = {"a", "1", "x86_64", cid, NULL, 0};
		st_manifest *m2 = NULL;
		CHECK(extract_mem(st, (uint8_t *)pb.p, pb.n, &ci, &m2, &stats) < 0);
		CHECK_STR(st_errmsg(), cases[i].want);
		st_manifest_free(m2);
		st_buf_free(&pb);
	}
	info.identity = "Q1AAAAAAAAAAAAAAAAAAAAAAAAAAA=";
	CHECK(extract_mem(st, (uint8_t *)b.p, b.n, &info, &man, &stats) < 0);
	CHECK_STR(st_errmsg(), "identity mismatch");
	st_buf_free(&b);
}

static void test_verify_index_errors(void)
{
	size_t nk;
	alp_keys("x86_64", &nk);
	CHECK(nk == 3);
	alp_keys("aarch64", &nk);
	CHECK(nk == 2);
	st_buf sig = {0}, untrusted = {0}, idx = {0}, noidx = {0}, dot = {0};
	tent s = {".SIGN.RSA.alpine-devel@lists.alpinelinux.org-6165ee59.rsa.pub", NULL, '0', "bad", 0644, NULL, NULL};
	tent u = {".SIGN.RSA.other.rsa.pub", NULL, '0', "bad", 0644, NULL, NULL};
	tent ix[2] = {{"DESCRIPTION", NULL, '0', "d", 0644, NULL, NULL}, {"APKINDEX", NULL, '0', "P:a\n", 0644, NULL, NULL}};
	tent d = {".x", NULL, '0', "d", 0644, NULL, NULL};
	gz_tar(&sig, &s, 1, false);
	gz_tar(&untrusted, &u, 1, false);
	gz_tar(&idx, ix, 2, true);
	gz_tar(&noidx, ix, 1, true);
	gz_tar(&dot, &d, 1, true);
	struct {
		const st_buf *parts[3];
		const char *want;
	} cases[] = {
		{{&sig}, "corrupt index (expected 2 gzip members, found 1)"},
		{{&sig, &idx, &idx}, "corrupt index (expected 2 gzip members, found 3)"},
		{{&sig, &noidx}, "corrupt index (no APKINDEX)"},
		{{&sig, &dot}, "corrupt index (dot entry in index)"},
		{{&untrusted, &idx}, "no signature by a trusted key"},
		{{&sig, &idx}, "signature does not verify"},
		{{NULL}, "corrupt index (gzip: unexpected end of input)"},
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(cases); i++) {
		st_buf in = {0}, text = {0};
		st_buf_put(&in, "", 0);
		for (int k = 0; k < 3 && cases[i].parts[k]; k++)
			st_buf_put(&in, cases[i].parts[k]->p, cases[i].parts[k]->n);
		alp_mem m = {(uint8_t *)in.p, in.n, 0};
		bool ve;
		CHECK(alp_verify_index(alp_mem_src(&m), "x86_64", &text, &ve) < 0);
		CHECK_STR(st_errmsg(), cases[i].want);
		st_buf_free(&in);
		st_buf_free(&text);
	}
	alp_mem m = {(const uint8_t *)"junk", 4, 0};
	st_buf text = {0};
	bool ve;
	CHECK(alp_verify_index(alp_mem_src(&m), "x86_64", &text, &ve) < 0);
	CHECK_STR(st_errmsg(), "corrupt index (gzip: corrupt input)");
	st_buf_free(&sig);
	st_buf_free(&untrusted);
	st_buf_free(&idx);
	st_buf_free(&noidx);
	st_buf_free(&dot);
}

/* ---- the manifest vectors (network) ---- */

#define VEC "../../spec/vectors/env/manifests/apk/"

static bool same_file(const char *rel, const void *data, size_t n)
{
	char p[512];
	snprintf(p, sizeof p, VEC "%s", rel);
	size_t wn;
	uint8_t *want = slurp(p, &wn);
	bool ok = want && wn == n && !memcmp(want, data, n);
	if (!ok) {
		fprintf(stderr, "%s differs from the vector\n", rel);
		failures++;
	}
	free(want);
	return ok;
}

typedef struct {
	char arch[16], url[256], sum[65], identity[64], label[128];
	char **lines;
	size_t nlines;
	char id[65];
} vec_pkg;

static bool test_vectors(st_store *st)
{
	size_t n;
	char *tsv = (char *)slurp("../../spec/vectors/env/apk/packages.tsv", &n);
	CHECK(tsv);
	if (!tsv)
		return false;
	vec_pkg pk[16];
	size_t np = 0;
	for (char *l = strtok(tsv, "\n"); l && np < 16; l = strtok(NULL, "\n")) {
		if (*l == '#')
			continue;
		char *f[10];
		size_t nf = 0;
		for (char *c = l; nf < 10;) {
			f[nf++] = c;
			char *t = strchr(c, '\t');
			if (!t)
				break;
			*t = 0;
			c = t + 1;
		}
		vec_pkg *p = &pk[np++];
		memset(p, 0, sizeof *p);
		snprintf(p->arch, sizeof p->arch, "%s", f[0]);
		snprintf(p->url, sizeof p->url, "%s", f[1]);
		snprintf(p->sum, sizeof p->sum, "%s", f[3]);
		snprintf(p->identity, sizeof p->identity, "%s", f[5]);
		const char *file = strrchr(p->url, '/') + 1;
		snprintf(p->label, sizeof p->label, "%.*s", (int)(strlen(file) - 4), file);
	}
	free(tsv);
	st_buf ptsv = {0};
	st_buf_puts(&ptsv, "# arch\tlabel\tmanifest id\n");
	for (size_t i = 0; i < np; i++) {
		vec_pkg *p = &pk[i];
		st_buf body = {0};
		int status;
		if (st_fetch_doc(p->url, NULL, 9, "stopped after 10 redirects", &body, &status) < 0) {
			fprintf(stderr, "skipping the manifest vectors: %s: %s\n", p->url, st_errmsg());
			st_buf_free(&body);
			st_buf_free(&ptsv);
			for (size_t k = 0; k < i; k++) {
				for (size_t j = 0; j < pk[k].nlines; j++)
					free(pk[k].lines[j]);
				free(pk[k].lines);
			}
			return false;
		}
		uint8_t s[32];
		char hex[65];
		st_sha256(body.p, body.n, s);
		st_hex(s, 32, hex);
		CHECK_STR(hex, p->sum);
		char rel[256];
		snprintf(rel, sizeof rel, VEC "%s/%s.index", p->arch, p->label);
		size_t rn;
		char *rec = (char *)slurp(rel, &rn);
		CHECK(rec);
		if (!rec)
			continue;
		while (rn > 0 && rec[rn - 1] == '\n')
			rec[--rn] = 0;
		for (char *c = rec;;) {
			char *nl = strchr(c, '\n');
			p->lines = realloc(p->lines, (p->nlines + 1) * sizeof *p->lines);
			p->lines[p->nlines++] = st_xstrndup(c, nl ? (size_t)(nl - c) : strlen(c));
			if (!nl)
				break;
			c = nl + 1;
		}
		free(rec);
		st_apk_pkg *ap = st_apk_parse_record((const char *const *)p->lines, p->nlines);
		CHECK(ap);
		if (!ap)
			continue;
		alp_pkginfo info = {st_apk_pkg_name_str(ap), st_apk_pkg_version(ap), st_apk_pkg_arch(ap), p->identity,
				    (const char *const *)p->lines, p->nlines};
		st_manifest *man = NULL;
		alp_extract_stats stats;
		if (extract_mem(st, (uint8_t *)body.p, body.n, &info, &man, &stats) < 0) {
			fprintf(stderr, "%s: %s\n", p->label, st_errmsg());
			failures++;
		} else {
			st_buf text = {0};
			CHECK(st_manifest_encode(man, &text) == 0);
			snprintf(rel, sizeof rel, "%s/%s", p->arch, p->label);
			same_file(rel, text.p, text.n);
			CHECK(st_store_put_manifest(st, man, p->id) == 0);
			st_buf_printf(&ptsv, "%s\t%s\t%s\n", p->arch, p->label, p->id);
			st_buf_free(&text);
			st_manifest_free(man);
		}
		st_apk_record_free(ap);
		st_buf_free(&body);
	}
	same_file("packages.tsv", ptsv.p, ptsv.n);
	st_buf_free(&ptsv);

	/* the env-scripts-false fixture */
	const char *world[] = {"alpine-baselayout-data", "alpine-keys", "ca-certificates-bundle", "musl"};
	const char *repos_e[] = {"main"};
	st_alpine_repo *repos;
	size_t nr, ne;
	st_alpine_repo_error *errs;
	char *kerr;
	const char *mirror = "https://dl-cdn.alpinelinux.org/alpine";
	st_alpine_expand_repos(repos_e, 1, mirror, "3.24", "x86_64", &repos, &nr, &errs, &ne, &kerr);
	st_buf index = {0};
	for (size_t i = 0; i < np; i++) {
		if (strcmp(pk[i].arch, "x86_64"))
			continue;
		for (size_t j = 0; j < pk[i].nlines; j++)
			st_buf_printf(&index, "%s\n", pk[i].lines[j]);
		st_buf_putc(&index, '\n');
	}
	st_apk_db *db = st_apk_db_new("x86_64");
	st_apk_db_add_repo(db, repos[0].url, "", true);
	char *err = NULL;
	CHECK(st_apk_db_load_index(db, 0, index.p, index.n, &err) == 0);
	free(err);
	st_apk_lines w = st_apk_db_finish_open(db);
	st_apk_lines_free(&w);
	st_apk_install_result res;
	st_apk_install_world(db, world, 4, &res);
	CHECK(res.ok);
	char **ids = calloc(res.nchanges + 1, sizeof *ids);
	for (size_t i = 0; i < res.nchanges; i++) {
		char label[128];
		snprintf(label, sizeof label, "%s-%s", st_apk_pkg_name_str(res.changes[i].new_pkg),
			 st_apk_pkg_version(res.changes[i].new_pkg));
		for (size_t k = 0; k < np; k++)
			if (!strcmp(pk[k].arch, "x86_64") && !strcmp(pk[k].label, label))
				ids[i] = pk[k].id;
	}
	st_env_repo er = {"-", "v2", repos[0].url};
	st_env env = {.arch = "x86_64",
		      .alpine = "3.24",
		      .mirror = mirror,
		      .repos = &er,
		      .n_repos = 1,
		      .world = world,
		      .n_world = 4,
		      .scripts = false};
	alp_install_opts io = {"x86_64", "3.24", mirror, repos_e, 1, false};
	alp_assembled a;
	FILE *devnull = fopen("/dev/null", "w");
	int r = alp_assemble(st, ST_TIER_DISK, db, &io, &res, ids, NULL, 0, NULL, 0, &env, devnull, &a);
	fclose(devnull);
	if (r < 0)
		fprintf(stderr, "assemble: %s\n", st_errmsg());
	CHECK(r == 0);
	if (r == 0) {
		st_env *e = st_store_env(st, a.env_id);
		st_buf t = {0};
		CHECK(e && st_env_encode(e, &t) == 0);
		same_file("env-scripts-false/env", t.p, t.n);
		st_buf_reset(&t);
		st_manifest *lm = st_store_manifest(st, e->layer);
		CHECK(lm && st_manifest_encode(lm, &t) == 0);
		same_file("env-scripts-false/layer", t.p, t.n);
		st_buf_reset(&t);
		st_manifest *tm = st_store_tree_manifest(st, e->tree);
		CHECK(tm && st_manifest_encode(tm, &t) == 0);
		same_file("env-scripts-false/tree", t.p, t.n);
		st_buf_reset(&t);
		st_buf_printf(&t, "env %s\nbuild-key %s\nlayer %s\ntree %s\n", a.env_id, a.build_key, e->layer, e->tree);
		same_file("env-scripts-false/ids", t.p, t.n);
		st_buf_free(&t);
		st_tree *tr = tm ? st_tree_from_manifest(tm) : NULL;
		const char *files[4][2] = {{"lib/apk/db/installed", "installed"},
					   {"lib/apk/db/scripts.tar.gz", "scripts.tar.gz"},
					   {"lib/apk/db/triggers", "triggers"},
					   {"etc/apk/world", "world"}};
		for (int i = 0; i < 4 && tr; i++) {
			const st_entry *fe = st_tree_get(tr, files[i][0]);
			CHECK(fe);
			if (!fe)
				continue;
			char *op = st_store_object_path(st, ST_TIER_DISK, fe->sum, fe->mode);
			size_t on;
			uint8_t *ob = slurp(op, &on);
			char rel[128];
			snprintf(rel, sizeof rel, "env-scripts-false/%s", files[i][1]);
			same_file(rel, ob, on);
			free(ob);
			free(op);
		}
		st_tree_free(tr);
		/* an object missing from every tier is re-fetched from the env's
		 * repositories when the env is loaded (section 2.8) */
		const st_entry *musl = NULL;
		for (size_t i = 0; tm && i < tm->n_ent && !musl; i++)
			if (tm->ent[i].type == ST_ENT_FILE && strstr(tm->ent[i].path, "ld-musl"))
				musl = &tm->ent[i];
		CHECK(musl);
		if (musl) {
			st_alpine_register();
			char *op = st_store_object_path(st, ST_TIER_DISK, musl->sum, musl->mode);
			CHECK(unlink(op) == 0);
			st_use *u = st_store_load(st, a.env_id);
			if (!u && strstr(st_errmsg(), "no repository has it")) {
				fprintf(stderr, "skipping the re-fetch check: %s\n", st_errmsg());
			} else {
				if (!u)
					fprintf(stderr, "load: %s\n", st_errmsg());
				CHECK(u);
				CHECK(access(op, F_OK) == 0);
				if (u)
					st_use_release(u);
			}
			free(op);
		}
		st_manifest_free(tm);
		st_manifest_free(lm);
		st_env_free(e);
	}
	free(ids);
	st_apk_install_result_free(&res);
	st_apk_db_free(db);
	st_alpine_repos_free(repos, nr);
	st_buf_free(&index);
	for (size_t k = 0; k < np; k++) {
		for (size_t j = 0; j < pk[k].nlines; j++)
			free(pk[k].lines[j]);
		free(pk[k].lines);
	}
	return true;
}

/* The live index of the pinned release verifies (network). */
static void test_live_index(void)
{
	st_buf body = {0};
	int status;
	const char *u = "https://dl-cdn.alpinelinux.org/alpine/v3.24/main/x86_64/APKINDEX.tar.gz";
	if (st_fetch_doc(u, NULL, 9, "stopped after 10 redirects", &body, &status) < 0) {
		fprintf(stderr, "skipping the live index: %s\n", st_errmsg());
		st_buf_free(&body);
		return;
	}
	alp_mem m = {(uint8_t *)body.p, body.n, 0};
	st_buf text = {0};
	bool ve;
	int r = alp_verify_index(alp_mem_src(&m), "x86_64", &text, &ve);
	if (r < 0)
		fprintf(stderr, "live index: %s\n", st_errmsg());
	CHECK(r == 0 && text.n > 1000 && !strncmp(text.p, "C:", 2));
	/* one flipped bit in member 2 no longer verifies */
	body.p[body.n - 100] ^= 1;
	m = (alp_mem){(uint8_t *)body.p, body.n, 0};
	st_buf_reset(&text);
	CHECK(alp_verify_index(alp_mem_src(&m), "x86_64", &text, &ve) < 0);
	st_buf_free(&text);
	st_buf_free(&body);
}

int main(void)
{
	setup_env();
	st_store *st = open_store();
	test_repos();
	test_world();
	test_fnmatch();
	test_stored_gzip();
	test_extract(st);
	test_verify_index_errors();
	test_vectors(st);
	test_live_index();
	st_store_close(st);
	st_fetch_reset();
	cleanup();
	if (failures) {
		fprintf(stderr, "test_alpine: %d failures\n", failures);
		return 1;
	}
	printf("test_alpine: ok\n");
	return 0;
}
