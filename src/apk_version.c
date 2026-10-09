/* apk_version.c - apk-tools v3.0.8 src/version.c (apk_version_compare,
 * apk_version_match, apk_version_validate, operator helpers) and
 * version_test_one of test/unit/version_test.c; port of
 * go/env/alpine/version.go. */
#include <stdio.h>
#include <stdlib.h>

#include "apk_internal.h"

enum {
	TOKEN_INITIAL_DIGIT,
	TOKEN_DIGIT,
	TOKEN_LETTER,
	TOKEN_SUFFIX,
	TOKEN_SUFFIX_NO,
	TOKEN_COMMIT_HASH,
	TOKEN_REVISION_NO,
	TOKEN_END,
	TOKEN_INVALID,
};

enum {
	SUFFIX_INVALID,
	SUFFIX_ALPHA,
	SUFFIX_BETA,
	SUFFIX_PRE,
	SUFFIX_RC,
	SUFFIX_NONE,
	SUFFIX_CVS,
	SUFFIX_SVN,
	SUFFIX_GIT,
	SUFFIX_HG,
	SUFFIX_P,
};

static const char *const suffix_names[] = {"", "alpha", "beta", "pre", "rc", "", "cvs", "svn", "git", "hg", "p"};

struct token {
	int token;
	int suffix;
	uint64_t number;
	apk_blob value;
};

static int suffix_value(apk_blob suf)
{
	if (suf.n == 0)
		return SUFFIX_INVALID;
	int val;
	switch (suf.p[0]) {
	case 'a': val = SUFFIX_ALPHA; break;
	case 'b': val = SUFFIX_BETA; break;
	case 'c': val = SUFFIX_CVS; break;
	case 'g': val = SUFFIX_GIT; break;
	case 'h': val = SUFFIX_HG; break;
	case 'p': val = suf.n > 1 ? SUFFIX_PRE : SUFFIX_P; break;
	case 'r': val = SUFFIX_RC; break;
	case 's': val = SUFFIX_SVN; break;
	default: return SUFFIX_INVALID;
	}
	if (!apk_blob_eq(suf, apk_blob_str(suffix_names[val])))
		return SUFFIX_INVALID;
	return val;
}

static int blob_sort(apk_blob a, apk_blob b)
{
	size_t n = a.n < b.n ? a.n : b.n;
	int r = n ? memcmp(a.p, b.p, n) : 0;
	if (r)
		return r;
	return a.n < b.n ? -1 : a.n > b.n;
}

static int token_string_cmp(const struct token *ta, const struct token *tb)
{
	int r = blob_sort(ta->value, tb->value);
	return r < 0 ? ST_APK_VERSION_LESS : r > 0 ? ST_APK_VERSION_GREATER : ST_APK_VERSION_EQUAL;
}

static int token_cmp(const struct token *ta, const struct token *tb)
{
	uint64_t a, b;
	switch (ta->token) {
	case TOKEN_DIGIT:
		if (ta->value.p[0] == '0' || tb->value.p[0] == '0')
			return token_string_cmp(ta, tb);
		a = ta->number, b = tb->number;
		break;
	case TOKEN_INITIAL_DIGIT:
	case TOKEN_SUFFIX_NO:
	case TOKEN_REVISION_NO:
		a = ta->number, b = tb->number;
		break;
	case TOKEN_LETTER:
		a = (unsigned char)ta->value.p[0], b = (unsigned char)tb->value.p[0];
		break;
	case TOKEN_SUFFIX:
		a = (uint64_t)ta->suffix, b = (uint64_t)tb->suffix;
		break;
	default:
		return token_string_cmp(ta, tb);
	}
	if (a < b)
		return ST_APK_VERSION_LESS;
	if (a > b)
		return ST_APK_VERSION_GREATER;
	return ST_APK_VERSION_EQUAL;
}

static void token_parse_digits(struct token *t, apk_blob *b)
{
	const char *start = b->p;
	t->number = apk_blob_pull_uint(b, 10);
	t->value = (apk_blob){start, (size_t)(b->p - start)};
	if (t->value.n == 0)
		t->token = TOKEN_INVALID;
}

static void token_first(struct token *t, apk_blob *b)
{
	t->token = TOKEN_INITIAL_DIGIT;
	token_parse_digits(t, b);
}

static void token_next(struct token *t, apk_blob *b)
{
	if (b->n == 0) {
		t->token = TOKEN_END;
		return;
	}
	char c = b->p[0];
	if (c >= 'a' && c <= 'z') {
		if (t->token > TOKEN_DIGIT) {
			t->token = TOKEN_INVALID;
			return;
		}
		t->value = (apk_blob){b->p, 1};
		t->token = TOKEN_LETTER;
		b->p++, b->n--;
	} else if (c == '.' || (c >= '0' && c <= '9')) {
		if (c == '.') {
			if (t->token > TOKEN_DIGIT) {
				t->token = TOKEN_INVALID;
				return;
			}
			b->p++, b->n--;
		}
		switch (t->token) {
		case TOKEN_INITIAL_DIGIT:
		case TOKEN_DIGIT: t->token = TOKEN_DIGIT; break;
		case TOKEN_SUFFIX: t->token = TOKEN_SUFFIX_NO; break;
		default: t->token = TOKEN_INVALID; return;
		}
		token_parse_digits(t, b);
	} else if (c == '_') {
		if (t->token > TOKEN_SUFFIX_NO) {
			t->token = TOKEN_INVALID;
			return;
		}
		b->p++, b->n--;
		t->value = apk_blob_spn(b, CTYPE_VERSION_SUFFIX);
		t->suffix = suffix_value(t->value);
		if (t->suffix == SUFFIX_INVALID) {
			t->token = TOKEN_INVALID;
			return;
		}
		t->token = TOKEN_SUFFIX;
	} else if (c == '~') {
		if (t->token >= TOKEN_COMMIT_HASH) {
			t->token = TOKEN_INVALID;
			return;
		}
		b->p++, b->n--;
		t->value = apk_blob_spn(b, CTYPE_HEXDIGIT);
		if (t->value.n == 0) {
			t->token = TOKEN_INVALID;
			return;
		}
		t->token = TOKEN_COMMIT_HASH;
	} else if (c == '-') {
		if (t->token >= TOKEN_REVISION_NO || b->n < 2 || b->p[1] != 'r') {
			t->token = TOKEN_INVALID;
			return;
		}
		b->p += 2, b->n -= 2;
		t->token = TOKEN_REVISION_NO;
		token_parse_digits(t, b);
	} else {
		t->token = TOKEN_INVALID;
	}
}

const char *st_apk_version_op_string(int op)
{
	switch (op & ~ST_APK_VERSION_CONFLICT) {
	case ST_APK_VERSION_LESS: return "<";
	case ST_APK_VERSION_LESS | ST_APK_VERSION_EQUAL: return "<=";
	case ST_APK_VERSION_LESS | ST_APK_VERSION_EQUAL | ST_APK_VERSION_FUZZY: return "<~";
	case ST_APK_VERSION_EQUAL | ST_APK_VERSION_FUZZY:
	case ST_APK_VERSION_FUZZY: return "~";
	case ST_APK_VERSION_EQUAL: return "=";
	case ST_APK_VERSION_GREATER | ST_APK_VERSION_EQUAL: return ">=";
	case ST_APK_VERSION_GREATER | ST_APK_VERSION_EQUAL | ST_APK_VERSION_FUZZY: return ">~";
	case ST_APK_VERSION_GREATER: return ">";
	case ST_APK_DEPMASK_CHECKSUM: return "><";
	case ST_APK_DEPMASK_ANY: return "";
	}
	return "?";
}

int apk_version_result_mask(apk_blob op)
{
	int r = 0;
	for (size_t i = 0; i < op.n; i++) {
		switch (op.p[i]) {
		case '<': r |= ST_APK_VERSION_LESS; break;
		case '>': r |= ST_APK_VERSION_GREATER; break;
		case '=': r |= ST_APK_VERSION_EQUAL; break;
		case '~': r |= ST_APK_VERSION_FUZZY | ST_APK_VERSION_EQUAL; break;
		default: return 0;
		}
	}
	return r;
}

bool apk_version_validate_blob(apk_blob ver)
{
	struct token t = {0};
	token_first(&t, &ver);
	while (t.token < TOKEN_END)
		token_next(&t, &ver);
	return t.token == TOKEN_END;
}

bool st_apk_version_validate(const char *ver) { return apk_version_validate_blob(apk_blob_str(ver)); }

int apk_version_compare_blob(apk_blob a, apk_blob b, bool fuzzy)
{
	struct token ta = {0}, tb = {0};
	token_first(&ta, &a);
	token_first(&tb, &b);
	while (ta.token == tb.token && ta.token < TOKEN_END) {
		int r = token_cmp(&ta, &tb);
		if (r != ST_APK_VERSION_EQUAL)
			return r;
		token_next(&ta, &a);
		token_next(&tb, &b);
	}
	if (ta.token == tb.token)
		return ST_APK_VERSION_EQUAL;
	if (tb.token == TOKEN_END && fuzzy)
		return ST_APK_VERSION_EQUAL;
	if (ta.token == TOKEN_SUFFIX && ta.suffix < SUFFIX_NONE)
		return ST_APK_VERSION_LESS;
	if (tb.token == TOKEN_SUFFIX && tb.suffix < SUFFIX_NONE)
		return ST_APK_VERSION_GREATER;
	if (ta.token > tb.token)
		return ST_APK_VERSION_LESS;
	if (tb.token > ta.token)
		return ST_APK_VERSION_GREATER;
	return ST_APK_VERSION_EQUAL;
}

int st_apk_version_compare(const char *a, const char *b)
{
	return apk_version_compare_blob(apk_blob_str(a), apk_blob_str(b), false);
}

bool apk_version_match_blob(apk_blob a, int op, apk_blob b)
{
	bool ok = (op & ST_APK_DEPMASK_ANY) == ST_APK_DEPMASK_ANY ||
		  (apk_version_compare_blob(a, b, op & ST_APK_VERSION_FUZZY) & op);
	if (op & ST_APK_VERSION_CONFLICT)
		ok = !ok;
	return ok;
}

bool st_apk_version_match(const char *a, int op, const char *b)
{
	return apk_version_match_blob(apk_blob_str(a), op, apk_blob_str(b));
}

static bool is_space(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

bool st_apk_version_test_line(const char *line, size_t len, size_t *trimmed_len)
{
	const char *hash = memchr(line, '#', len);
	if (hash)
		len = (size_t)(hash - line);
	while (len > 0 && is_space(line[len - 1]))
		len--;
	*trimmed_len = len;
	if (len == 0)
		return true;
	bool ok, invert = false;
	const char *sp1 = memchr(line, ' ', len);
	const char *sp2 = sp1 ? memchr(sp1 + 1, ' ', len - (size_t)(sp1 + 1 - line)) : NULL;
	if (sp1 && sp2) {
		apk_blob v1 = {line, (size_t)(sp1 - line)};
		apk_blob op = {sp1 + 1, (size_t)(sp2 - sp1 - 1)};
		apk_blob v2 = {sp2 + 1, len - (size_t)(sp2 + 1 - line)};
		if (op.n > 0 && op.p[0] == '!') {
			invert = true;
			op.p++, op.n--;
		}
		ok = apk_version_match_blob(v1, apk_version_result_mask(op), v2);
	} else {
		apk_blob v1 = {line, len};
		if (v1.p[0] == '!') {
			invert = true;
			v1.p++, v1.n--;
		}
		ok = apk_version_validate_blob(v1);
	}
	return invert ? !ok : ok;
}

int st_apk_version_main(void)
{
	st_buf in = {0};
	char chunk[65536];
	size_t r;
	while ((r = fread(chunk, 1, sizeof chunk, stdin)) > 0)
		st_buf_put(&in, chunk, r);
	if (ferror(stdin)) {
		fprintf(stderr, "sting: __apk-version: read error\n");
		st_buf_free(&in);
		return 2;
	}
	bool all = true;
	st_buf out = {0};
	const char *p = in.p ? in.p : "";
	const char *end = p + in.n;
	for (;;) {
		const char *nl = memchr(p, '\n', (size_t)(end - p));
		size_t len = nl ? (size_t)(nl - p) : (size_t)(end - p);
		size_t tl;
		if (!st_apk_version_test_line(p, len, &tl)) {
			all = false;
			st_buf_puts(&out, "FAIL: ");
			st_buf_put(&out, p, tl);
			st_buf_putc(&out, '\n');
		}
		if (!nl)
			break;
		p = nl + 1;
	}
	int code = all ? 0 : 1;
	if (out.n && fwrite(out.p, 1, out.n, stdout) != out.n)
		code = 2;
	if (fflush(stdout) != 0)
		code = 2;
	st_buf_free(&out);
	st_buf_free(&in);
	return code;
}
