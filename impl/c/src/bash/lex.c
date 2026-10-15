/* lex.c - lexer of the bash parser port.
 * Line-by-line port of mvdan.cc/sh/v3@v3.14.1/syntax/lexer.go; function
 * comments cite the Go function they mirror. Input is consumed through a
 * 1024-byte window refilled exactly like Parser.fill (lexer.go:155) reading
 * from a strings.Reader, so offsets match Go even across refills.
 */
#include <string.h>

#include "internal.h"

static bool ascii_letter(int32_t r) { return (r >= 'a' && r <= 'z') || (r >= 'A' && r <= 'Z'); }
static bool ascii_digit(int32_t r) { return r >= '0' && r <= '9'; }

static bool reg_ops(int32_t r)
{
	switch (r) {
	case ';': case '"': case '\'': case '(': case ')': case '$': case '|': case '&':
	case '>': case '<': case '`':
		return true;
	}
	return false;
}

static bool param_ops(int32_t r)
{
	switch (r) {
	case '}': case '#': case '!': case ':': case '-': case '+': case '=': case '?':
	case '%': case '[': case ']': case '/': case '^': case ',': case '@': case '*':
		return true;
	}
	return false;
}

static bool arithm_ops(int32_t r)
{
	switch (r) {
	case '+': case '-': case '!': case '~': case '*': case '/': case '%': case '(':
	case ')': case '^': case '<': case '>': case ':': case '=': case ',': case '?':
	case '|': case '&': case '[': case ']': case '#': case '.':
		return true;
	}
	return false;
}

static bool bquote_escaped(uint8_t b) { return b == '$' || b == '`' || b == '\\'; }

/* unicode/utf8 DecodeRune: (RuneError, 1) on any invalid or short input. */
int32_t go_decode_rune(const unsigned char *s, size_t n, int *w)
{
	*w = 1;
	if (n == 0)
		return 0xFFFD;
	unsigned c = s[0];
	if (c < 0x80)
		return (int32_t)c;
	int need;
	unsigned lo = 0x80, hi = 0xBF;
	int32_t r;
	if (c >= 0xC2 && c <= 0xDF) {
		need = 2;
		r = c & 0x1F;
	} else if (c >= 0xE0 && c <= 0xEF) {
		need = 3;
		r = c & 0x0F;
		if (c == 0xE0)
			lo = 0xA0;
		else if (c == 0xED)
			hi = 0x9F;
	} else if (c >= 0xF0 && c <= 0xF4) {
		need = 4;
		r = c & 0x07;
		if (c == 0xF0)
			lo = 0x90;
		else if (c == 0xF4)
			hi = 0x8F;
	} else {
		return 0xFFFD;
	}
	if (n < (size_t)need)
		return 0xFFFD;
	if (s[1] < lo || s[1] > hi)
		return 0xFFFD;
	r = (r << 6) | (s[1] & 0x3F);
	for (int i = 2; i < need; i++) {
		if (s[i] < 0x80 || s[i] > 0xBF)
			return 0xFFFD;
		r = (r << 6) | (s[i] & 0x3F);
	}
	*w = need;
	return r;
}

/* utf8.FullRune */
static bool full_rune(const unsigned char *s, size_t n)
{
	if (n == 0)
		return false;
	unsigned c = s[0];
	int need;
	unsigned lo = 0x80, hi = 0xBF;
	if (c < 0x80 || c < 0xC2 || c > 0xF4)
		return true; /* ASCII or invalid first byte: width 1 */
	if (c <= 0xDF)
		need = 2;
	else if (c <= 0xEF) {
		need = 3;
		if (c == 0xE0)
			lo = 0xA0;
		else if (c == 0xED)
			hi = 0x9F;
	} else {
		need = 4;
		if (c == 0xF0)
			lo = 0x90;
		else if (c == 0xF4)
			hi = 0x8F;
	}
	if (n >= (size_t)need)
		return true;
	if (n > 1 && (s[1] < lo || s[1] > hi))
		return true;
	if (n > 2 && (s[2] < 0x80 || s[2] > 0xBF))
		return true;
	return false;
}

static int rune_len(int32_t r)
{
	if (r < 0)
		return -1;
	if (r < 0x80)
		return 1;
	if (r < 0x800)
		return 2;
	if (r >= 0xD800 && r <= 0xDFFF)
		return -1;
	if (r < 0x10000)
		return 3;
	if (r <= 0x10FFFF)
		return 4;
	return -1;
}

void lb_append(bparser *p, const void *b, size_t n)
{
	if (p->lb_n + n > p->lb_cap) {
		size_t c = p->lb_cap ? p->lb_cap * 2 : BUF_SIZE;
		while (c < p->lb_n + n)
			c *= 2;
		p->lb = st_xrealloc(p->lb, c);
		p->lb_cap = c;
	}
	memcpy(p->lb + p->lb_n, b, n);
	p->lb_n += n;
}

/* Parser.fill, lexer.go:155 */
static int p_fill(bparser *p)
{
	if (p->read_eof || p->r == RUNE_EOF)
		return 0;
	p->offs += (int64_t)p->bsp;
	size_t left = p->bs_len - p->bsp;
	memmove(p->read_buf, p->read_buf + p->bsp, left);
	size_t n = 0;
	/* strings.Reader.Read: n > 0 with nil error while bytes remain, then (0, EOF). */
	if (p->src_off < p->src_n) {
		n = BUF_SIZE - left;
		if (n > p->src_n - p->src_off)
			n = p->src_n - p->src_off;
		memcpy(p->read_buf + left, p->src + p->src_off, n);
		p->src_off += n;
	} else {
		p->read_eof = true;
	}
	p->bs_len = left + n;
	p->bsp = 0;
	return (int)n;
}

uint8_t p_peek(bparser *p)
{
	if (p->bsp >= p->bs_len)
		p_fill(p);
	if (p->bsp >= p->bs_len)
		return RUNE_SELF;
	return p->read_buf[p->bsp];
}

void p_peek_two(bparser *p, uint8_t *b1, uint8_t *b2)
{
	if (p->bsp + 1 >= p->bs_len)
		p_fill(p);
	if (p->bsp >= p->bs_len) {
		*b1 = *b2 = RUNE_SELF;
		return;
	}
	*b1 = p->read_buf[p->bsp];
	*b2 = p->bsp + 1 >= p->bs_len ? RUNE_SELF : p->read_buf[p->bsp + 1];
}

/* Parser.rune, lexer.go:64 */
int32_t p_rune(bparser *p)
{
	if (p->r == '\n' || p->r == ESC_NEWL) {
		p->line++;
		p->col = 0;
	}
	p->col += p->w;
	int bquotes = 0;
retry:
	if (p->bsp >= p->bs_len && p_fill(p) == 0) {
		if (p->bs_len == 0)
			p->bsp = 1;
		p->r = RUNE_EOF;
		p->w = 1;
		return p->r;
	}
	{
		uint8_t b = p->read_buf[p->bsp];
		if (b < RUNE_SELF) {
			p->bsp++;
			switch (b) {
			case '\0':
				p->col++;
				goto retry;
			case '\r':
				if (p_peek(p) == '\n') {
					p->col++;
					goto retry;
				}
				break;
			case '\\': {
				uint8_t p1, p2;
				if (p->r == '\\') {
				} else if (p_peek(p) == '\n') {
					p->bsp++;
					p->w = 1;
					p->r = ESC_NEWL;
					return ESC_NEWL;
				} else if (p_peek_two(p, &p1, &p2), p1 == '\r' && p2 == '\n') {
					p->col++;
					p->bsp += 2;
					p->w = 2;
					p->r = ESC_NEWL;
					return ESC_NEWL;
				}
				p->read_eof = false;
				if (p->open_bquotes > 0 && p->bsp < p->bs_len &&
				    ((bquotes < p->open_bquotes && bquote_escaped(p->read_buf[p->bsp])) ||
				     (bquotes < p->open_bquote_dbls && p->read_buf[p->bsp] == '"'))) {
					bquotes++;
					p->col++;
					goto retry;
				}
				break;
			}
			}
			if (b == '`')
				p->last_bquote_esc = bquotes;
			if (p->lb_active)
				lb_append(p, &b, 1);
			p->w = 1;
			p->r = b;
			return p->r;
		}
	}
	int w;
decode:
	p->r = go_decode_rune(p->read_buf + p->bsp, p->bs_len - p->bsp, &w);
	if (p->r == 0xFFFD && !full_rune(p->read_buf + p->bsp, p->bs_len - p->bsp)) {
		if (p_fill(p) > 0)
			goto decode;
	}
	if (p->lb_active)
		lb_append(p, p->read_buf + p->bsp, (size_t)w);
	p->bsp += (size_t)w;
	if (p->r == 0xFFFD && w == 1)
		p_pos_err(p, p_next_pos(p), "invalid UTF-8 encoding");
	p->w = w;
	return p->r;
}

/* Parser.nextPos, parser.go:586 */
st_bpos p_next_pos(bparser *p)
{
	int64_t offset = p->offs + (int64_t)p->bsp - p->w;
	if (offset > (int64_t)ST_BPOS_OFFSET_MAX)
		offset = ST_BPOS_OFFSET_MAX;
	uint64_t line = 0, col = 0;
	if (p->line <= (1 << 18) - 1)
		line = (uint64_t)p->line;
	if (p->col <= (1 << 14) - 1)
		col = (uint64_t)p->col;
	return new_pos((uint64_t)offset, line, col);
}

void p_new_lit(bparser *p, int32_t r)
{
	p->lb_active = true;
	p->lb_n = 0;
	if (r < RUNE_SELF) {
		uint8_t b = (uint8_t)r;
		lb_append(p, &b, 1);
	} else if (r == RUNE_EOF || r == ESC_NEWL) {
	} else {
		int w = rune_len(r);
		if (w < 0)
			w = 3; /* utf8.RuneLen(RuneError) */
		lb_append(p, p->read_buf + p->bsp - (size_t)w, (size_t)w);
	}
}

const char *p_end_lit(bparser *p)
{
	size_t n = p->lb_n;
	if (!(p->r == RUNE_EOF || p->r == ESC_NEWL))
		n = n >= (size_t)p->w ? n - (size_t)p->w : 0;
	const char *s = st_arena_strndup(p->a, p->lb ? p->lb : "", n);
	p->lb_active = false;
	p->lb_n = 0;
	return s;
}

bool st_bash_valid_name(const char *s)
{
	if (!*s)
		return false;
	for (size_t i = 0; s[i]; i++) {
		unsigned char c = (unsigned char)s[i];
		if (ascii_letter(c) || c == '_')
			continue;
		if (i > 0 && ascii_digit(c))
			continue;
		return false;
	}
	return true;
}

bool number_literal(const char *s, size_t n)
{
	if (n == 0)
		return false;
	for (size_t i = 0; i < n; i++)
		if (!ascii_digit((unsigned char)s[i]))
			return false;
	return true;
}

/* Parser.isLitRedir, lexer.go:995 */
static bool p_is_lit_redir(bparser *p)
{
	const char *lit = p->lb;
	size_t n = p->lb_n - 1;
	if (n > 0 && lit[0] == '{' && lit[n - 1] == '}') {
		const char *name = lit + 1;
		size_t nn = n - 2;
		if (nn > 0 && name[nn - 1] == ']') {
			const char *b = memchr(name, '[', nn);
			if (b && b > name && (size_t)(b - name) < nn - 2)
				nn = (size_t)(b - name);
		}
		char tmp[nn + 1];
		memcpy(tmp, name, nn);
		tmp[nn] = 0;
		return nn == strlen(tmp) && st_bash_valid_name(tmp);
	}
	return number_literal(lit, n);
}

bool param_name_rune(int32_t r) { return ascii_letter(r) || ascii_digit(r) || r == '_'; }

bool single_rune_param(int32_t r)
{
	switch (r) {
	case '@': case '*': case '#': case '$': case '?': case '!': case '-':
		return true;
	}
	return ascii_digit(r);
}

/* Parser.extendedGlob, lexer.go:422 */
static bool p_extended_glob(bparser *p)
{
	if (p->val && !strcmp(p->val, "function"))
		return false;
	if (p_peek(p) == '(') {
		uint8_t p1, p2;
		p_peek_two(p, &p1, &p2);
		return p2 != ')';
	}
	return false;
}

/* Parser.regToken, lexer.go:472 (Bash variant) */
static uint32_t p_reg_token(bparser *p, int32_t r)
{
	switch (r) {
	case '\'':
		p_rune(p);
		return sglQuote;
	case '"':
		p_rune(p);
		return dblQuote;
	case '`':
		return bckQuote;
	case '&':
		switch (p_rune(p)) {
		case '&':
			p_rune(p);
			return andAnd;
		case '>':
			switch (p_rune(p)) {
			case '|':
				p_rune(p);
				return rdrAllClob;
			case '>':
				if (p_rune(p) == '|') {
					p_rune(p);
					return appAllClob;
				}
				return appAll;
			}
			return rdrAll;
		}
		return and_;
	case '|':
		switch (p_rune(p)) {
		case '|':
			p_rune(p);
			return orOr;
		case '&':
			p_rune(p);
			return orAnd;
		}
		return or_;
	case '$':
		switch (p_rune(p)) {
		case '\'':
			p_rune(p);
			return dollSglQuote;
		case '"':
			p_rune(p);
			return dollDblQuote;
		case '{':
			p_rune(p);
			return dollBrace;
		case '[':
			p_rune(p);
			return dollBrack;
		case '(':
			if (p_rune(p) == '(') {
				p_rune(p);
				return dollDblParen;
			}
			return dollParen;
		}
		return dollar;
	case '(':
		if (p_rune(p) == '(' && p->quote != testExpr) {
			p_rune(p);
			return dblLeftParen;
		}
		return leftParen;
	case ')':
		p_rune(p);
		return rightParen;
	case ';':
		switch (p_rune(p)) {
		case ';':
			if (p_rune(p) == '&') {
				p_rune(p);
				return dblSemiAnd;
			}
			return dblSemicolon;
		case '&':
			p_rune(p);
			return semiAnd;
		}
		return semicolon;
	case '<':
		switch (p_rune(p)) {
		case '<':
			switch (p_rune(p)) {
			case '-':
				p_rune(p);
				return dashHdoc;
			case '<':
				p_rune(p);
				return wordHdoc;
			}
			return hdoc;
		case '>':
			p_rune(p);
			return rdrInOut;
		case '&':
			p_rune(p);
			return dplIn;
		case '(':
			p_rune(p);
			return cmdIn;
		}
		return rdrIn;
	default: /* '>' */
		switch (p_rune(p)) {
		case '>':
			if (p_rune(p) == '|') {
				p_rune(p);
				return appClob;
			}
			return appOut;
		case '&':
			p_rune(p);
			return dplOut;
		case '|':
			p_rune(p);
			return rdrClob;
		case '(':
			p_rune(p);
			return cmdOut;
		}
		return rdrOut;
	}
}

/* Parser.dqToken, lexer.go:687 */
static uint32_t p_dq_token(bparser *p, int32_t r)
{
	switch (r) {
	case '"':
		p_rune(p);
		return dblQuote;
	case '`':
		return bckQuote;
	default: /* '$' */
		switch (p_rune(p)) {
		case '{':
			p_rune(p);
			return dollBrace;
		case '[':
			p_rune(p);
			return dollBrack;
		case '(':
			if (p_rune(p) == '(') {
				p_rune(p);
				return dollDblParen;
			}
			return dollParen;
		}
		return dollar;
	}
}

/* Parser.paramToken, lexer.go:719 */
uint32_t p_param_token(bparser *p, int32_t r)
{
	switch (r) {
	case '}':
		p_rune(p);
		return rightBrace;
	case ':':
		switch (p_rune(p)) {
		case '+': p_rune(p); return colPlus;
		case '-': p_rune(p); return colMinus;
		case '?': p_rune(p); return colQuest;
		case '=': p_rune(p); return colAssgn;
		case '#': p_rune(p); return colHash;
		case '|': p_rune(p); return colPipe;
		case '*': p_rune(p); return colStar;
		}
		return colon;
	case '+': p_rune(p); return plus;
	case '-': p_rune(p); return minus;
	case '?': p_rune(p); return quest;
	case '=': p_rune(p); return assgn;
	case '%':
		if (p_rune(p) == '%') {
			p_rune(p);
			return dblPerc;
		}
		return perc;
	case '#':
		if (p_rune(p) == '#') {
			p_rune(p);
			return dblHash;
		}
		return hash;
	case '!': p_rune(p); return exclMark;
	case ']': p_rune(p); return rightBrack;
	case '/':
		if (p_rune(p) == '/') {
			p_rune(p);
			return dblSlash;
		}
		return slash;
	case '^':
		if (p_rune(p) == '^') {
			p_rune(p);
			return dblCaret;
		}
		return caret;
	case ',':
		if (p_rune(p) == ',') {
			p_rune(p);
			return dblComma;
		}
		return comma;
	case '@': p_rune(p); return at;
	case '*': p_rune(p); return star;
	case RUNE_EOF: return _EOF;
	default: return illegalTok;
	}
}

/* Parser.arithmToken, lexer.go:813 (Bash variant) */
static uint32_t p_arithm_token(bparser *p, int32_t r)
{
	switch (r) {
	case '!':
		if (p_rune(p) == '=') { p_rune(p); return nequal; }
		return exclMark;
	case '=':
		if (p_rune(p) == '=') { p_rune(p); return equal; }
		return assgn;
	case '~': p_rune(p); return tilde;
	case '(': p_rune(p); return leftParen;
	case ')': p_rune(p); return rightParen;
	case '&':
		switch (p_rune(p)) {
		case '&': p_rune(p); return andAnd;
		case '=': p_rune(p); return andAssgn;
		}
		return and_;
	case '|':
		switch (p_rune(p)) {
		case '|': p_rune(p); return orOr;
		case '=': p_rune(p); return orAssgn;
		}
		return or_;
	case '<':
		switch (p_rune(p)) {
		case '<':
			if (p_rune(p) == '=') { p_rune(p); return shlAssgn; }
			return hdoc;
		case '=': p_rune(p); return lequal;
		}
		return rdrIn;
	case '>':
		switch (p_rune(p)) {
		case '>':
			if (p_rune(p) == '=') { p_rune(p); return shrAssgn; }
			return appOut;
		case '=': p_rune(p); return gequal;
		}
		return rdrOut;
	case '+':
		switch (p_rune(p)) {
		case '+': p_rune(p); return addAdd;
		case '=': p_rune(p); return addAssgn;
		}
		return plus;
	case '-':
		switch (p_rune(p)) {
		case '-': p_rune(p); return subSub;
		case '=': p_rune(p); return subAssgn;
		}
		return minus;
	case '%':
		if (p_rune(p) == '=') { p_rune(p); return remAssgn; }
		return perc;
	case '*':
		switch (p_rune(p)) {
		case '*': p_rune(p); return power;
		case '=': p_rune(p); return mulAssgn;
		}
		return star;
	case '/':
		if (p_rune(p) == '=') { p_rune(p); return quoAssgn; }
		return slash;
	case '^':
		switch (p_rune(p)) {
		case '^': p_rune(p); return dblCaret;
		case '=': p_rune(p); return xorAssgn;
		}
		return caret;
	case '[': p_rune(p); return leftBrack;
	case ']': p_rune(p); return rightBrack;
	case ',': p_rune(p); return comma;
	case '?': p_rune(p); return quest;
	case ':': p_rune(p); return colon;
	case '#': p_rune(p); return hash;
	default: /* '.' */ p_rune(p); return period;
	}
}

/* Parser.advanceLitOther, lexer.go:1036 */
static void p_advance_lit_other(bparser *p, int32_t r)
{
	uint32_t tok = _LitWord;
	for (p_new_lit(p, r); r != RUNE_EOF; r = p_rune(p)) {
		switch (r) {
		case '\\':
			p_rune(p);
			break;
		case '\'': case '"': case '`': case '$':
			tok = _Lit;
			goto done;
		case '}':
			if (p->quote & allParamExp)
				goto done;
			break;
		case '/':
			if (p->quote != paramExpExp)
				goto done;
			break;
		case ':': case '=': case '%': case '^': case ',': case '?': case '!': case '~': case '*':
		case '.':
			if (p->quote & allArithmExpr)
				goto done;
			break;
		case '[': case ']':
			if (p->quote & allArithmExpr)
				goto done;
			/* fallthrough */
		case '+': case '-': case ' ': case '\t': case ';': case '&': case '>': case '<':
		case '|': case '(': case ')': case '\n': case '\r':
			if (!(p->quote & allKeepSpaces))
				goto done;
			break;
		}
	}
done:
	p->tok = tok;
	p->val = p_end_lit(p);
}

/* Parser.advanceLitNone, lexer.go:1099 (Bash variant) */
static void p_advance_lit_none(bparser *p, int32_t r)
{
	p->eql_offs = -1;
	uint32_t tok = _LitWord;
	for (p_new_lit(p, r); r != RUNE_EOF; r = p_rune(p)) {
		switch (r) {
		case ' ': case '\t': case '\n': case '\r': case '&': case '|': case ';': case ')':
		case '(':
			goto done;
		case '\\':
			p_rune(p);
			break;
		case '>': case '<':
			if (p_peek(p) == '(')
				tok = _Lit;
			else if (p_is_lit_redir(p))
				tok = _LitRedir;
			goto done;
		case '`':
			if (p->quote != subCmdBckquo)
				tok = _Lit;
			goto done;
		case '"': case '\'': case '$':
			tok = _Lit;
			goto done;
		case '?': case '*': case '+': case '@': case '!':
			if (p_extended_glob(p)) {
				tok = _Lit;
				goto done;
			}
			break;
		case '=':
			if (p->eql_offs < 0)
				p->eql_offs = (int)p->lb_n - 1;
			break;
		case '}':
			if (p->quote == subCmdBraces && p->lb_n == 1) {
				p_rune(p);
				goto done;
			}
			break;
		case '[':
			if (p->lb[0] == '{')
				break;
			if (p->lb_n > 1 && p->lb[0] != '[') {
				tok = _Lit;
				goto done;
			}
			break;
		}
	}
done:
	p->tok = tok;
	p->val = p_end_lit(p);
}

/* Parser.advanceLitDquote, lexer.go:1167 */
static void p_advance_lit_dquote(bparser *p, int32_t r)
{
	uint32_t tok = _LitWord;
	for (p_new_lit(p, r); r != RUNE_EOF; r = p_rune(p)) {
		if (r == '"')
			break;
		if (r == '\\') {
			p_rune(p);
		} else if (r == ESC_NEWL || r == '`' || r == '$') {
			tok = _Lit;
			break;
		}
	}
	p->tok = tok;
	p->val = p_end_lit(p);
}

static bstop *top_stop(bparser *p) { return &p->hdoc_stops[p->n_stops - 1]; }

static bool line_eq(const char *line, size_t n, const bstop *stop)
{
	/* bytes.Equal treats nil and empty alike */
	size_t sn = stop->s ? stop->n : 0;
	return n == sn && (n == 0 || !memcmp(line, stop->s, n));
}

/* Parser.advanceLitHdoc, lexer.go:1184 (parsingDoc is always false here) */
static void p_advance_lit_hdoc(bparser *p, int32_t r)
{
	uint32_t last_tok = p->tok;
	while (r == ESC_NEWL) {
		r = p_rune(p);
		last_tok = _Lit;
	}
	p->pos = p_next_pos(p);
	p->tok = _Lit;
	p_new_lit(p, r);
	while (p->quote == hdocBodyTabs && r == '\t')
		r = p_rune(p);
	long l_start = (long)p->lb_n - 1;
	bstop stop = *top_stop(p);
	for (;; r = p_rune(p)) {
		switch (r) {
		case ESC_NEWL: case '$':
			p->val = p_end_lit(p);
			return;
		case '\\':
			p_rune(p);
			continue;
		case '`':
			if (!p_backquote_end(p)) {
				p->val = p_end_lit(p);
				return;
			}
			/* fallthrough */
		case '\n': case RUNE_EOF:
			if (l_start == 0 && last_tok == _Lit) {
			} else if (l_start >= 0) {
				const char *line = p->lb + l_start;
				size_t n = p->lb_n - (size_t)l_start;
				if (r != RUNE_EOF && n > 0)
					n--;
				if (line_eq(line, n, &stop)) {
					p->tok = _LitWord;
					const char *v = p_end_lit(p);
					p->val = st_arena_strndup(p->a, v, (size_t)l_start);
					if (!*p->val)
						p->tok = _Newl;
					top_stop(p)->s = NULL;
					return;
				}
			}
			if (r != '\n')
				return;
			while (p->quote == hdocBodyTabs && p_peek(p) == '\t')
				p_rune(p);
			l_start = (long)p->lb_n;
			continue;
		}
	}
}

/* Parser.quotedHdocWord, lexer.go:1252 */
st_bword *p_quoted_hdoc_word(bparser *p)
{
	int32_t r = p->r;
	p_new_lit(p, r);
	st_bpos pos = p_next_pos(p);
	bstop stop = *top_stop(p);
	for (;; r = p_rune(p)) {
		if (r == RUNE_EOF)
			return NULL;
		while (p->quote == hdocBodyTabs && r == '\t')
			r = p_rune(p);
		long l_start = (long)p->lb_n - 1;
		for (;;) {
			if (r == RUNE_EOF || r == '\n')
				break;
			if (r == '`' && p_backquote_end(p))
				break;
			if (r == ESC_NEWL) {
				lb_append(p, "\\\n", 2);
				break;
			}
			r = p_rune(p);
		}
		if (l_start < 0)
			continue;
		const char *line = p->lb + l_start;
		size_t n = p->lb_n - (size_t)l_start;
		if (r != RUNE_EOF && n > 0)
			n--;
		if (line_eq(line, n, &stop)) {
			top_stop(p)->s = NULL;
			const char *v = p_end_lit(p);
			if (l_start == 0)
				return NULL;
			return p_word_one(p, &p_lit(p, pos, st_arena_strndup(p->a, v, (size_t)l_start))->h);
		}
	}
}

/* Parser.advanceLitRe, lexer.go:1299 */
static void p_advance_lit_re(bparser *p, int32_t r)
{
	for (p_new_lit(p, r);; r = p_rune(p)) {
		switch (r) {
		case '\\':
			p_rune(p);
			break;
		case '(':
			p->rx_open_parens++;
			break;
		case ')':
			if (--p->rx_open_parens < 0) {
				p->tok = _LitWord;
				p->val = p_end_lit(p);
				p->quote = testExpr;
				return;
			}
			break;
		case ' ': case '\t': case '\r': case '\n': case ';': case '&': case '>': case '<':
			if (p->rx_open_parens <= 0) {
				p->tok = _LitWord;
				p->val = p_end_lit(p);
				p->quote = testExpr;
				return;
			}
			break;
		case '"': case '\'': case '$': case '`':
			p->tok = _Lit;
			p->val = p_end_lit(p);
			return;
		case RUNE_EOF:
			p->tok = _LitWord;
			p->val = p_end_lit(p);
			p->quote = noState;
			return;
		}
	}
}

/* Parser.nextKeepSpaces, lexer.go:193 */
static void p_next_keep_spaces(bparser *p)
{
	int32_t r = p->r;
	if (p->quote != hdocBody && p->quote != hdocBodyTabs) {
		while (r == ESC_NEWL)
			r = p_rune(p);
	}
	p->pos = p_next_pos(p);
	switch (p->quote) {
	case runeByRune:
		p->tok = illegalTok;
		break;
	case dblQuotes:
		if (r == '`' || r == '"' || r == '$')
			p->tok = p_dq_token(p, r);
		else
			p_advance_lit_dquote(p, r);
		break;
	case hdocBody: case hdocBodyTabs:
		if (r == '`' || r == '$')
			p->tok = p_dq_token(p, r);
		else
			p_advance_lit_hdoc(p, r);
		break;
	case paramExpRepl:
		if (r == '/') {
			p_rune(p);
			p->tok = slash;
			break;
		}
		/* fallthrough */
	case paramExpExp:
		switch (r) {
		case '}':
			p->tok = p_param_token(p, r);
			break;
		case '`': case '"': case '$': case '\'':
			p->tok = p_reg_token(p, r);
			break;
		default:
			p_advance_lit_other(p, r);
		}
		break;
	}
	if (p->err->failed)
		p->tok = _EOF;
}

/* Parser.next, lexer.go:241 */
void p_next(bparser *p)
{
	if (p->r == RUNE_EOF) {
		p->tok = _EOF;
		return;
	}
	p->spaced = false;
	if (p->quote & allKeepSpaces) {
		p_next_keep_spaces(p);
		return;
	}
	int32_t r = p->r;
	while (r == ESC_NEWL)
		r = p_rune(p);
skip_space:
	for (;;) {
		switch (r) {
		case RUNE_EOF:
			p->tok = _EOF;
			return;
		case ESC_NEWL:
			r = p_rune(p);
			continue;
		case ' ': case '\t': case '\r':
			p->spaced = true;
			r = p_rune(p);
			continue;
		case '\n':
			if (p->tok == _Newl) {
				r = p_rune(p);
				continue;
			}
			p->spaced = true;
			p->tok = _Newl;
			if (p->quote != hdocWord && (int)p->heredocs.n > p->buried_hdocs)
				p_do_heredocs(p);
			return;
		}
		break;
	}
	p->pos = p_next_pos(p);
	if (p->quote & allRegTokens) {
		switch (r) {
		case ';': case '"': case '\'': case '(': case ')': case '$': case '|': case '&':
		case '>': case '<': case '`':
			p->tok = p_reg_token(p, r);
			break;
		case '#':
			if (!p->spaced && (p->quote == unquotedWordCont || p->quote == testExpr)) {
				p_advance_lit_none(p, r);
				return;
			}
			r = p_rune(p);
			p_new_lit(p, r);
			for (;;) {
				if (r == '\n' || r == RUNE_EOF)
					break;
				if (r == ESC_NEWL) {
					lb_append(p, "\\\n", 2);
					break;
				}
				if (r == '`' && p_backquote_end(p))
					break;
				r = p_rune(p);
			}
			if (p->keep_comments) {
				st_bcomment c = {.h = {ST_B_COMMENT}, .hash = p->pos, .text = p_end_lit(p)};
				st_bcomments *l = &p->acc_coms;
				if (l->n == l->cap) {
					uint32_t nc = l->cap ? l->cap * 2 : 1;
					st_bcomment *v = st_arena_alloc(p->a, nc * sizeof *v);
					if (l->n)
						memcpy(v, l->v, l->n * sizeof *v);
					l->v = v;
					l->cap = nc;
				}
				l->v[l->n++] = c;
			} else {
				p->lb_active = false;
				p->lb_n = 0;
			}
			p_next(p);
			break;
		case '[':
			if (p->quote == arrayElems && (p->spaced || p->tok == leftParen || p->tok == _Newl)) {
				p_rune(p);
				p->tok = leftBrack;
			} else {
				p_advance_lit_none(p, r);
			}
			break;
		case '=':
			if (p_peek(p) == '(') {
				p_rune(p);
				p_rune(p);
				p->tok = assgnParen;
			} else if (p->quote == arrayElems) {
				p_rune(p);
				p->tok = assgn;
			} else {
				p_advance_lit_none(p, r);
			}
			break;
		case '?': case '*': case '+': case '@': case '!':
			if (p_extended_glob(p)) {
				switch (r) {
				case '?': p->tok = globQuest; break;
				case '*': p->tok = globStar; break;
				case '+': p->tok = globPlus; break;
				case '@': p->tok = globAt; break;
				case '!': p->tok = globExcl; break;
				}
				p_rune(p);
				p_rune(p);
			} else {
				p_advance_lit_none(p, r);
			}
			break;
		default:
			p_advance_lit_none(p, r);
		}
	} else if (p->quote == paramExpArithm && r == '#') {
		p_advance_lit_other(p, r);
	} else if ((p->quote & allArithmExpr) && arithm_ops(r)) {
		p->tok = p_arithm_token(p, r);
	} else if ((p->quote & allParamExp) && param_ops(r)) {
		p->tok = p_param_token(p, r);
	} else if (p->quote == testExprRegexp) {
		if (!p->rx_first_part && p->spaced) {
			p->quote = testExpr;
			goto skip_space;
		}
		p->rx_first_part = false;
		switch (r) {
		case ';': case '"': case '\'': case '$': case '&': case '>': case '<': case '`':
			p->tok = p_reg_token(p, r);
			break;
		case ')':
			if (p->rx_open_parens > 0) {
				p_advance_lit_re(p, r);
			} else {
				p->tok = rightParen;
				p->quote = testExpr;
				p_rune(p);
			}
			break;
		default:
			p_advance_lit_re(p, r);
		}
	} else if (reg_ops(r)) {
		p->tok = p_reg_token(p, r);
	} else {
		p_advance_lit_other(p, r);
	}
	if (p->err->failed)
		p->tok = _EOF;
}

bool p_backquote_end(bparser *p) { return p->last_bquote_esc < p->open_bquotes; }

/* Parser.stopToken, parser.go:1869 */
bool p_stop_token(bparser *p)
{
	switch (p->tok) {
	case _EOF: case _Newl: case semicolon: case and_: case or_: case andAnd: case orOr:
	case orAnd: case andPipe: case andBang: case dblSemicolon: case semiAnd: case dblSemiAnd:
	case semiOr: case rightParen:
		return true;
	case bckQuote:
		return p_backquote_end(p);
	}
	return false;
}

/* testUnaryOp, lexer.go:1329 */
uint32_t test_unary_op(const char *v)
{
	static const struct { const char *s; uint32_t t; } ops[] = {
		{"!", exclMark}, {"-e", tsExists}, {"-a", tsExists}, {"-f", tsRegFile},
		{"-d", tsDirect}, {"-c", tsCharSp}, {"-b", tsBlckSp}, {"-p", tsNmPipe},
		{"-S", tsSocket}, {"-L", tsSmbLink}, {"-h", tsSmbLink}, {"-k", tsSticky},
		{"-g", tsGIDSet}, {"-u", tsUIDSet}, {"-G", tsGrpOwn}, {"-O", tsUsrOwn},
		{"-N", tsModif}, {"-r", tsRead}, {"-w", tsWrite}, {"-x", tsExec},
		{"-s", tsNoEmpty}, {"-t", tsFdTerm}, {"-z", tsEmpStr}, {"-n", tsNempStr},
		{"-o", tsOptSet}, {"-v", tsVarSet}, {"-R", tsRefVar},
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(ops); i++)
		if (!strcmp(v, ops[i].s))
			return ops[i].t;
	return 0;
}

/* testBinaryOp, lexer.go:1386 */
uint32_t test_binary_op(const char *v)
{
	static const struct { const char *s; uint32_t t; } ops[] = {
		{"=", assgn}, {"==", equal}, {"!=", nequal}, {"=~", tsReMatch},
		{"-nt", tsNewer}, {"-ot", tsOlder}, {"-ef", tsDevIno}, {"-eq", tsEql},
		{"-ne", tsNeq}, {"-le", tsLeq}, {"-ge", tsGeq}, {"-lt", tsLss}, {"-gt", tsGtr},
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(ops); i++)
		if (!strcmp(v, ops[i].s))
			return ops[i].t;
	return 0;
}
