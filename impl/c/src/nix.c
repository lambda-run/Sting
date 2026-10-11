/* nix.c - the Nix source of agent environments (include/sting/nix.h,
 * spec/env.md section 4): nix32, store paths, `nix:` entries, narinfo
 * parsing, fingerprints and Ed25519 verification.
 */
#include "sting/nix.h"

#include <stdlib.h>
#include <string.h>

#include "sting/http.h"

/* ---- nix32 ---- */

/* Nix's base-32 alphabet (NX/src/libutil/base-nix-32.cc): digits and
 * lowercase letters without e, o, u and t. */
static const char nix32_alphabet[] = "0123456789abcdfghijklmnpqrsvwxyz";

/* Digit value of a byte, 0xff outside the alphabet. */
static uint8_t nix32_digit(unsigned char c)
{
	if (c >= '0' && c <= '9')
		return (uint8_t)(c - '0');
	const char *p = c >= 'a' && c <= 'z' ? strchr(nix32_alphabet + 10, c) : NULL;
	return p ? (uint8_t)(p - nix32_alphabet) : 0xff;
}

size_t st_nix32_len(size_t n)
{
	return (8 * n + 4) / 5;
}

void st_nix32_encode(const uint8_t *p, size_t n, char *out)
{
	size_t len = st_nix32_len(n);
	for (size_t k = 0; k < len; k++) {
		size_t bit = 5 * (len - 1 - k);
		size_t i = bit / 8;
		unsigned j = bit % 8;
		unsigned c = (unsigned)p[i] >> j;
		if (i + 1 < n)
			c |= (unsigned)p[i + 1] << (8 - j);
		out[k] = nix32_alphabet[c & 31];
	}
	out[len] = 0;
}

const char *st_nix32_decode(const char *s, size_t len, uint8_t *out, size_t *outn)
{
	size_t n = 5 * len / 8;
	if (st_nix32_len(n) != len)
		return "invalid length";
	memset(out, 0, n);
	for (size_t k = 0; k < len; k++) {
		uint8_t d = nix32_digit((unsigned char)s[len - 1 - k]);
		if (d == 0xff)
			return "invalid character";
		size_t bit = 5 * k;
		size_t i = bit / 8;
		unsigned j = bit % 8;
		if (i >= n) {
			if (d)
				return "non-zero carry";
			continue;
		}
		out[i] |= (uint8_t)(d << j);
		unsigned hi = (unsigned)d >> (8 - j);
		if (hi) {
			if (i + 1 >= n)
				return "non-zero carry";
			out[i + 1] |= (uint8_t)hi;
		}
	}
	*outn = n;
	return NULL;
}

/* ---- store paths and world entries ---- */

#define MAX_NAME_LEN 211

static bool valid_name(const char *name, size_t n)
{
	if (n == 0 || n > MAX_NAME_LEN)
		return false;
	if ((n == 1 && name[0] == '.') || (n == 2 && !memcmp(name, "..", 2)) || (n >= 2 && !memcmp(name, ".-", 2)) ||
	    (n >= 3 && !memcmp(name, "..-", 3)))
		return false;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)name[i];
		if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))
			continue;
		if (c == '+' || c == '-' || c == '.' || c == '_' || c == '?' || c == '=')
			continue;
		return false;
	}
	return true;
}

bool st_nix_valid_base(const char *base, size_t n)
{
	if (n < ST_NIX_HASH_LEN + 1 || base[ST_NIX_HASH_LEN] != '-')
		return false;
	for (size_t i = 0; i < ST_NIX_HASH_LEN; i++)
		if (nix32_digit((unsigned char)base[i]) == 0xff)
			return false;
	return valid_name(base + ST_NIX_HASH_LEN + 1, n - ST_NIX_HASH_LEN - 1);
}

bool st_nix_valid_attr(const char *attr, size_t n)
{
	if (n == 0)
		return false;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)attr[i];
		if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_')
			continue;
		if (i > 0 && (c == '.' || c == '+' || c == '-'))
			continue;
		return false;
	}
	return true;
}

bool st_nix_spec_parse(const char *entry, st_nix_spec *out)
{
	st_nix_spec sp = {0};
	if (strncmp(entry, "nix:", 4))
		return false;
	const char *rest = entry + 4;
	size_t n = strlen(rest);
	static const char prefix[] = ST_NIX_STORE_DIR "/";
	if (!strncmp(rest, prefix, sizeof prefix - 1)) {
		const char *base = rest + sizeof prefix - 1;
		size_t bn = n - (sizeof prefix - 1);
		if (!st_nix_valid_base(base, bn))
			return false;
		sp.base = base;
		sp.base_len = bn;
	} else {
		if (!st_nix_valid_attr(rest, n))
			return false;
		sp.attr = rest;
		sp.attr_len = n;
	}
	if (out)
		*out = sp;
	return true;
}

static int b64_value(unsigned char c)
{
	if (c >= 'A' && c <= 'Z')
		return c - 'A';
	if (c >= 'a' && c <= 'z')
		return c - 'a' + 26;
	if (c >= '0' && c <= '9')
		return c - '0' + 52;
	if (c == '+')
		return 62;
	if (c == '/')
		return 63;
	return -1;
}

/* Go's base64.StdEncoding.Strict() on text without CR/LF. */
long st_nix_b64_decode(const char *s, size_t n, uint8_t *out)
{
	if (n % 4)
		return -1;
	size_t o = 0;
	for (size_t i = 0; i < n; i += 4) {
		int v[4];
		int pad = 0;
		for (int k = 0; k < 4; k++) {
			unsigned char c = (unsigned char)s[i + k];
			if (c == '=' && i + 4 == n && k >= 2) {
				v[k] = 0;
				pad++;
				continue;
			}
			if (pad)
				return -1;
			v[k] = b64_value(c);
			if (v[k] < 0)
				return -1;
		}
		uint32_t x = (uint32_t)v[0] << 18 | (uint32_t)v[1] << 12 | (uint32_t)v[2] << 6 | (uint32_t)v[3];
		/* Strict: the bits a padded quantum drops must be zero. */
		if ((pad == 2 && (x & 0xffff)) || (pad == 1 && (x & 0xff)))
			return -1;
		out[o++] = (uint8_t)(x >> 16);
		if (pad < 2)
			out[o++] = (uint8_t)(x >> 8);
		if (pad < 1)
			out[o++] = (uint8_t)x;
	}
	return (long)o;
}

/* Splits "<name>:<base64>" at the first ':' and decodes the key; the
 * decoded length, or -1. */
static long split_b64(const char *v, size_t n, size_t *name_n, uint8_t *out, size_t out_cap)
{
	const char *colon = memchr(v, ':', n);
	if (!colon)
		return -1;
	*name_n = (size_t)(colon - v);
	const char *b = colon + 1;
	size_t bn = n - *name_n - 1;
	if (bn / 4 * 3 > out_cap)
		return -1;
	return st_nix_b64_decode(b, bn, out);
}

bool st_nix_key_valid(const char *v)
{
	uint8_t key[48];
	size_t name_n;
	long k = split_b64(v, strlen(v), &name_n, key, sizeof key);
	return k == 32 && name_n > 0;
}

/* ---- narinfo (NX/src/libstore/nar-info.cc) ---- */

static bool all_digits_u64(const char *s, size_t n, uint64_t *out)
{
	if (n == 0)
		return false;
	uint64_t v = 0;
	for (size_t i = 0; i < n; i++) {
		if (s[i] < '0' || s[i] > '9')
			return false;
		unsigned d = (unsigned)(s[i] - '0');
		if (v > (UINT64_MAX - d) / 10)
			return false;
		v = v * 10 + d;
	}
	*out = v;
	return true;
}

/* `sha256:<52 nix32>`. */
static bool parse_sha256(const char *s, size_t n, uint8_t out[32])
{
	if (n != 7 + 52 || memcmp(s, "sha256:", 7))
		return false;
	uint8_t b[33];
	size_t bn;
	if (st_nix32_decode(s + 7, 52, b, &bn) || bn != 32)
		return false;
	memcpy(out, b, 32);
	return true;
}

static int cmp_str(const void *a, const void *b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static st_narinfo *narinfo_fail(st_narinfo *ni, const char *reason, int line)
{
	if (line)
		st_seterr("%s at line %d", reason, line);
	else
		st_seterr("%s", reason);
	st_narinfo_free(ni);
	return NULL;
}

st_narinfo *st_narinfo_parse(const char *text, size_t n, const char *base)
{
	st_arena *a = st_arena_new(4096);
	st_narinfo *ni = st_arena_alloc(a, sizeof *ni);
	ni->arena = a;
	bool have_sp = false, have_nh = false, have_refs = false;
	size_t sp_len = 0;
	const char **refs = NULL;
	size_t n_refs = 0, cap_refs = 0;
	size_t cap_sigs = 0;
	const char *p = text, *end = text + n;
	int line = 0;
	while (p < end) {
		line++;
		const char *eol = memchr(p, '\n', (size_t)(end - p));
		if (!eol) {
			free(refs);
			return narinfo_fail(ni, "expecting '\\n'", line);
		}
		const char *l = p;
		size_t ln = (size_t)(eol - p);
		p = eol + 1;
		const char *sep = memmem(l, ln, ": ", 2);
		if (!sep) {
			free(refs);
			return narinfo_fail(ni, "expecting ': '", line);
		}
		size_t kn = (size_t)(sep - l);
		const char *v = sep + 2;
		size_t vn = ln - kn - 2;
#define KEY(k) (kn == sizeof(k) - 1 && !memcmp(l, k, kn))
		const char *bad = NULL;
		if (KEY("StorePath")) {
			ni->store_path = st_arena_strndup(a, v, vn);
			sp_len = vn;
			have_sp = true;
		} else if (KEY("URL")) {
			ni->url = st_arena_strndup(a, v, vn);
		} else if (KEY("Compression")) {
			ni->compression = st_arena_strndup(a, v, vn);
		} else if (KEY("FileHash")) {
			if (!parse_sha256(v, vn, ni->file_hash))
				bad = "bad hash";
			else
				ni->has_file_hash = true;
		} else if (KEY("FileSize")) {
			if (!all_digits_u64(v, vn, &ni->file_size))
				bad = "invalid FileSize";
			else
				ni->has_file_size = true;
		} else if (KEY("NarHash")) {
			if (!parse_sha256(v, vn, ni->nar_sha256)) {
				bad = "bad hash";
			} else {
				ni->nar_hash = st_arena_strndup(a, v, vn);
				have_nh = true;
			}
		} else if (KEY("NarSize")) {
			if (!all_digits_u64(v, vn, &ni->nar_size))
				bad = "invalid NarSize";
		} else if (KEY("References")) {
			if (have_refs) {
				bad = "extra References";
			} else {
				const char *q = v, *ve = v + vn;
				while (q <= ve && !bad) {
					const char *sp = memchr(q, ' ', (size_t)(ve - q));
					if (!sp)
						sp = ve;
					size_t rn = (size_t)(sp - q);
					if (rn) {
						if (!st_nix_valid_base(q, rn)) {
							bad = "bad reference";
							break;
						}
						if (n_refs == cap_refs) {
							cap_refs = cap_refs ? 2 * cap_refs : 8;
							refs = st_xrealloc(refs, cap_refs * sizeof *refs);
						}
						refs[n_refs++] = st_arena_strndup(a, q, rn);
						have_refs = true;
					}
					q = sp + 1;
				}
			}
		} else if (KEY("Sig")) {
			const char *colon = memchr(v, ':', vn);
			size_t nn = colon ? (size_t)(colon - v) : 0;
			const char *b64 = colon ? colon + 1 : NULL;
			size_t bn = colon ? vn - nn - 1 : 0;
			uint8_t *data = colon ? st_arena_alloc(a, bn / 4 * 3 + 1) : NULL;
			long dn = colon ? st_nix_b64_decode(b64, bn, data) : -1;
			if (!colon || nn == 0 || dn < 0) {
				bad = "bad signature";
			} else {
				if (ni->n_sigs == cap_sigs) {
					cap_sigs = cap_sigs ? 2 * cap_sigs : 4;
					st_nix_sig *ns = st_arena_alloc(a, cap_sigs * sizeof *ns);
					if (ni->n_sigs)
						memcpy(ns, ni->sigs, ni->n_sigs * sizeof *ns);
					ni->sigs = ns;
				}
				ni->sigs[ni->n_sigs++] =
					(st_nix_sig){.name = st_arena_strndup(a, v, nn), .data = data, .n = (size_t)dn};
			}
		}
#undef KEY
		if (bad) {
			free(refs);
			return narinfo_fail(ni, bad, line);
		}
	}
	const char *missing = NULL;
	if (!have_sp)
		missing = "StorePath missing";
	else if (!have_nh)
		missing = "NarHash missing";
	else if (!ni->url || !ni->url[0])
		missing = "URL missing";
	else if (ni->nar_size == 0)
		missing = "NarSize missing or zero";
	if (missing) {
		free(refs);
		return narinfo_fail(ni, missing, 0);
	}
	size_t dn = strlen(ST_NIX_STORE_DIR "/"), bn = strlen(base);
	if (sp_len != dn + bn || memcmp(ni->store_path, ST_NIX_STORE_DIR "/", dn) || memcmp(ni->store_path + dn, base, bn)) {
		st_seterr("StorePath is %s", ni->store_path);
		free(refs);
		st_narinfo_free(ni);
		return NULL;
	}
	ni->base = ni->store_path + dn;
	if (!ni->compression || !ni->compression[0])
		ni->compression = "bzip2";
	if (n_refs)
		qsort(refs, n_refs, sizeof *refs, cmp_str);
	ni->refs = st_arena_alloc(a, (n_refs ? n_refs : 1) * sizeof *ni->refs);
	for (size_t i = 0; i < n_refs; i++)
		if (ni->n_refs == 0 || strcmp(ni->refs[ni->n_refs - 1], refs[i]))
			ni->refs[ni->n_refs++] = refs[i];
	free(refs);
	return ni;
}

void st_narinfo_free(st_narinfo *ni)
{
	if (ni)
		st_arena_free(ni->arena);
}

void st_narinfo_fingerprint(const st_narinfo *ni, st_buf *out)
{
	st_buf_printf(out, "1;%s;%s;%llu;", ni->store_path, ni->nar_hash, (unsigned long long)ni->nar_size);
	for (size_t i = 0; i < ni->n_refs; i++) {
		if (i)
			st_buf_putc(out, ',');
		st_buf_puts(out, ST_NIX_STORE_DIR "/");
		st_buf_puts(out, ni->refs[i]);
	}
}

bool st_nix_compression_supported(const char *c)
{
	return !strcmp(c, "none") || !strcmp(c, "zstd") || !strcmp(c, "xz") || !strcmp(c, "bzip2");
}

/* ---- trusted keys and Ed25519 ---- */

struct st_nix_keys {
	size_t n;
	struct nix_key {
		char *name;
		uint8_t key[32];
	} *k;
};

st_nix_keys *st_nix_keys_parse(const char *const *entries, size_t n)
{
	st_nix_keys *k = st_xcalloc(1, sizeof *k);
	k->k = st_xcalloc(n ? n : 1, sizeof *k->k);
	for (size_t i = 0; i < n; i++) {
		uint8_t key[48];
		size_t name_n;
		long kn = split_b64(entries[i], strlen(entries[i]), &name_n, key, sizeof key);
		if (kn != 32 || name_n == 0) {
			st_nix_keys_free(k);
			return NULL;
		}
		k->k[k->n].name = st_xstrndup(entries[i], name_n);
		memcpy(k->k[k->n].key, key, 32);
		k->n++;
	}
	return k;
}

void st_nix_keys_free(st_nix_keys *k)
{
	if (!k)
		return;
	for (size_t i = 0; i < k->n; i++)
		free(k->k[i].name);
	free(k->k);
	free(k);
}

int st_narinfo_verify(const st_narinfo *ni, const st_nix_keys *k)
{
	st_buf fp = {0};
	st_narinfo_fingerprint(ni, &fp);
	int r = 0;
	for (size_t i = 0; i < ni->n_sigs && r == 0; i++) {
		const st_nix_sig *s = &ni->sigs[i];
		if (s->n != 64)
			continue;
		for (size_t j = 0; j < k->n && r == 0; j++)
			if (!strcmp(k->k[j].name, s->name))
				r = st_ed25519_verify(k->k[j].key, fp.p, fp.n, s->data);
	}
	st_buf_free(&fp);
	return r;
}
