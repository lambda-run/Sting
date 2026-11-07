/* parse.c - parser of the bash parser port.
 * Port of mvdan.cc/sh/v3@v3.14.1/syntax/parser.go for the Bash variant
 * (zsh/mksh-only branches reduce to the LangError they report in Bash).
 * Function comments name the Go function they mirror.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "internal.h"

const st_bpos recovered_pos = {ST_BPOS_RECOVERED_OFFS, 0};

/* ---- positions, nodes.go:94 ---- */

st_bpos new_pos(uint64_t offset, uint64_t line, uint64_t col)
{
	if (offset > ST_BPOS_OFFSET_MAX)
		offset = ST_BPOS_OFFSET_MAX;
	if (line > (1u << 18) - 1)
		line = 0;
	if (col > (1u << 14) - 1)
		col = 0;
	return (st_bpos){(uint32_t)offset, (uint32_t)(line << 14) | (uint32_t)col};
}

/* posAddCol, nodes.go:175 */
st_bpos pos_add_col(st_bpos p, int n)
{
	if (!st_bpos_valid(p))
		return p;
	int64_t offs = (int64_t)p.offs + n;
	if (offs < 0)
		offs = 0;
	if (offs > ST_BPOS_OFFSET_MAX)
		offs = ST_BPOS_OFFSET_MAX;
	int64_t col = st_bpos_col(p);
	if (col > 0) {
		col += n;
		if (col < 1 || col > (1 << 14) - 1)
			col = 0;
	}
	p.offs = (uint32_t)offs;
	p.linecol = (p.linecol & ~((1u << 14) - 1)) | (uint32_t)col;
	return p;
}

/* ---- allocation ---- */

void *p_new(bparser *p, size_t size, st_bkind kind)
{
	st_bnode *n = st_arena_alloc(p->a, size);
	n->kind = (uint8_t)kind;
	return n;
}

void list_push(st_arena *a, st_blist *l, void *x)
{
	if (l->n == l->cap) {
		uint32_t nc = l->cap ? l->cap * 2 : 1;
		st_bnode **v = st_arena_alloc(a, nc * sizeof *v);
		if (l->n)
			memcpy(v, l->v, l->n * sizeof *v);
		l->v = v;
		l->cap = nc;
	}
	l->v[l->n++] = x;
}

static void coms_push(st_arena *a, st_bcomments *l, st_bcomment c)
{
	if (l->n == l->cap) {
		uint32_t nc = l->cap ? l->cap * 2 : 1;
		st_bcomment *v = st_arena_alloc(a, nc * sizeof *v);
		if (l->n)
			memcpy(v, l->v, l->n * sizeof *v);
		l->v = v;
		l->cap = nc;
	}
	l->v[l->n++] = c;
}

static void coms_append(st_arena *a, st_bcomments *dst, const st_bcomments *src)
{
	for (uint32_t i = 0; i < src->n; i++)
		coms_push(a, dst, src->v[i]);
}

/* s[k:] for the accumulated comments */
static void coms_drop(st_bcomments *l, uint32_t k)
{
	if (k)
		l->v += k;
	l->n -= k;
	l->cap -= k;
}

/* take: x, p.accComs = p.accComs, nil */
static st_bcomments take_coms(bparser *p)
{
	st_bcomments c = p->acc_coms;
	p->acc_coms = (st_bcomments){0};
	return c;
}

/* ---- error formatting (fmt %#q semantics) ---- */

static bool go_is_print(int32_t r)
{
	if (r < 0x20 || r == 0x7f)
		return false;
	if (r < 0x7f)
		return true;
	if (r < 0xA1 || r == 0xAD)
		return false;
	if ((r >= 0x2000 && r <= 0x200F) || (r >= 0x2028 && r <= 0x202F) ||
	    (r >= 0x205F && r <= 0x206F) || r == 0x3000 || r == 0xFEFF ||
	    (r >= 0xFFF9 && r <= 0xFFFB) || (r >= 0xE000 && r <= 0xF8FF) ||
	    (r >= 0xD800 && r <= 0xDFFF) || r > 0x10FFFF)
		return false;
	return true;
}

/* strconv.CanBackquote */
static bool can_backquote(const char *s, size_t n)
{
	size_t i = 0;
	while (i < n) {
		int w;
		int32_t r = go_decode_rune((const unsigned char *)s + i, n - i, &w);
		i += (size_t)w;
		if (w > 1) {
			if (r == 0xFEFF)
				return false;
			continue;
		}
		if (r == 0xFFFD)
			return false;
		if ((r < ' ' && r != '\t') || r == '`' || r == 0x7F)
			return false;
	}
	return true;
}

/* fmt %#q of a string: backquoted when possible, else strconv.Quote. */
const char *q_str(bparser *p, const char *s, size_t n)
{
	st_buf b = {0};
	if (can_backquote(s, n)) {
		st_buf_putc(&b, '`');
		st_buf_put(&b, s, n);
		st_buf_putc(&b, '`');
	} else {
		static const char hex[] = "0123456789abcdef";
		st_buf_putc(&b, '"');
		size_t i = 0;
		while (i < n) {
			int w;
			int32_t r = go_decode_rune((const unsigned char *)s + i, n - i, &w);
			if (w == 1 && r == 0xFFFD) {
				st_buf_printf(&b, "\\x%c%c", hex[(unsigned char)s[i] >> 4], hex[s[i] & 15]);
				i++;
				continue;
			}
			if (r == '"' || r == '\\') {
				st_buf_putc(&b, '\\');
				st_buf_putc(&b, (char)r);
			} else if (go_is_print(r)) {
				st_buf_put(&b, s + i, (size_t)w);
			} else {
				switch (r) {
				case '\a': st_buf_puts(&b, "\\a"); break;
				case '\b': st_buf_puts(&b, "\\b"); break;
				case '\f': st_buf_puts(&b, "\\f"); break;
				case '\n': st_buf_puts(&b, "\\n"); break;
				case '\r': st_buf_puts(&b, "\\r"); break;
				case '\t': st_buf_puts(&b, "\\t"); break;
				case '\v': st_buf_puts(&b, "\\v"); break;
				default:
					if (r < ' ' || r == 0x7f)
						st_buf_printf(&b, "\\x%c%c", hex[r >> 4], hex[r & 15]);
					else if (r < 0x10000)
						st_buf_printf(&b, "\\u%04x", (unsigned)r);
					else
						st_buf_printf(&b, "\\U%08x", (unsigned)r);
				}
			}
			i += (size_t)w;
		}
		st_buf_putc(&b, '"');
	}
	const char *r = st_arena_strndup(p->a, b.p, b.n);
	st_buf_free(&b);
	return r;
}

static const char *q_cstr(bparser *p, const char *s) { return q_str(p, s, strlen(s)); }

/* token.Format with %#q, parser.go:814 */
const char *q_tok(bparser *p, uint32_t tok)
{
	const char *s = st_btok_string(tok);
	if (tok < _realTokenBoundary)
		return s;
	return q_cstr(p, s);
}

/* Parser.errPass, parser.go:919 */
static void p_err_pass(bparser *p, st_bpos pos, const char *text, bool incomplete, bool lang)
{
	if (p->err->failed)
		return;
	p->err->failed = true;
	p->err->pos = pos;
	p->err->text = text;
	p->err->incomplete = incomplete;
	p->err->lang_error = lang;
	p->bsp = p->bs_len + 1;
	p->r = RUNE_EOF;
	p->w = 1;
	p->tok = _EOF;
}

static bool p_incomplete(bparser *p) { return p->open_nodes > 0 || p->lb_n > 0; }

/* Format once into stack storage or retry into arena storage without truncating
 * diagnostics. A failed formatter must never expose uninitialized bytes. */
static const char *p_format_err(bparser *p, const char *fmt, va_list args)
{
	if (!fmt) return "missing parser diagnostic format";
	char buf[1024];
	va_list ap;
	va_copy(ap, args);
	int n = vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	if (n < 0) return "failed to format parser diagnostic";
	if (n >= (int)sizeof buf) {
		char *big = st_arena_alloc(p->a, (size_t)n + 1);
		va_copy(ap, args);
		int written = vsnprintf(big, (size_t)n + 1, fmt, ap);
		va_end(ap);
		if (written != n) return "failed to format parser diagnostic";
		return big;
	}
	return st_arena_strndup(p->a, buf, (size_t)n);
}

/* Parser.posErr, parser.go:1033 */
void p_pos_err(bparser *p, st_bpos pos, const char *fmt, ...)
{
	if (p->err->failed)
		return;
	va_list ap;
	va_start(ap, fmt);
	const char *text = p_format_err(p, fmt, ap);
	va_end(ap);
	p_err_pass(p, pos, text, p->tok == _EOF && p_incomplete(p), false);
}

void p_cur_err(bparser *p, const char *fmt, ...)
{
	if (p->err->failed)
		return;
	va_list ap;
	va_start(ap, fmt);
	const char *text = p_format_err(p, fmt, ap);
	va_end(ap);
	p_err_pass(p, p->pos, text, p->tok == _EOF && p_incomplete(p), false);
}

/* Parser.checkLang failure in Bash, parser.go:1051 / LangError.Error:1008 */
void p_check_lang_err(bparser *p, st_bpos pos, const char *langs, const char *feature)
{
	if (p->err->failed)
		return;
	size_t fl = strlen(feature);
	bool plural = fl > 0 && feature[fl - 1] == 's';
	char buf[512];
	snprintf(buf, sizeof buf, "%s %s %s feature; tried parsing as bash", feature,
		 plural ? "are a" : "is a", langs);
	p_err_pass(p, pos, st_arena_strndup(p->a, buf, strlen(buf)), false, true);
}

/* ---- basic helpers ---- */

static bool p_is_lit(uint32_t t) { return t == _Lit || t == _LitWord || t == _LitRedir; }

save_state p_pre_nested(bparser *p, uint32_t quote)
{
	save_state s = {p->quote, p->buried_hdocs};
	p->buried_hdocs = (int)p->heredocs.n;
	p->quote = quote;
	return s;
}

void p_post_nested(bparser *p, save_state s)
{
	p->quote = s.quote;
	p->buried_hdocs = s.buried_hdocs;
}

/* Parser.lit, parser.go:600 */
st_blit *p_lit(bparser *p, st_bpos pos, const char *val)
{
	st_blit *l = NEW(p, st_blit, ST_B_LIT);
	l->value_pos = pos;
	l->value_end = p_next_pos(p);
	l->value = val;
	return l;
}

st_bword *p_word_one(bparser *p, st_bnode *part)
{
	st_bword *w = NEW(p, st_bword, ST_B_WORD);
	list_push(p->a, &w->parts, part);
	return w;
}

bool p_got(bparser *p, uint32_t tok)
{
	if (p->tok == tok) {
		p_next(p);
		return true;
	}
	return false;
}

static bool p_got_rsrv(bparser *p, const char *val, st_bpos *pos)
{
	*pos = p->pos;
	if (p->tok == _LitWord && !strcmp(p->val, val)) {
		p_next(p);
		return true;
	}
	return false;
}

bool p_recover_error(bparser *p)
{
	if (p->recovered_errors < p->recover_max) {
		p->recovered_errors++;
		return true;
	}
	return false;
}

/* Parser.followErr: left and right are already %#q-formatted */
void p_follow_err(bparser *p, st_bpos pos, const char *left, const char *right)
{
	p_pos_err(p, pos, "%s must be followed by %s", left, right);
}

void p_follow_err_exp(bparser *p, st_bpos pos, const char *left)
{
	p_follow_err(p, pos, left, "an expression");
}

static void p_follow(bparser *p, st_bpos lpos, const char *left, uint32_t tok)
{
	if (!p_got(p, tok))
		p_follow_err(p, lpos, q_cstr(p, left), q_tok(p, tok));
}

static st_bpos p_follow_rsrv(bparser *p, st_bpos lpos, const char *left, const char *val)
{
	st_bpos pos;
	if (!p_got_rsrv(p, val, &pos)) {
		if (p_recover_error(p))
			return recovered_pos;
		p_follow_err(p, lpos, q_cstr(p, left), q_cstr(p, val));
	}
	return pos;
}

static st_bpos p_stmt_end(bparser *p, const st_bnode *n, const char *start, const char *end)
{
	st_bpos pos;
	if (!p_got_rsrv(p, end, &pos)) {
		if (p_recover_error(p))
			return recovered_pos;
		p_pos_err(p, st_bnode_pos(n), "%s statement must end with %s", q_cstr(p, start), q_cstr(p, end));
	}
	return pos;
}

static void p_quote_err(bparser *p, st_bpos lpos, uint32_t quote)
{
	p_pos_err(p, lpos, "reached %s without closing quote %s", q_tok(p, p->tok), q_tok(p, quote));
}

void p_matching_err(bparser *p, st_bpos lpos, uint32_t left, uint32_t right)
{
	p_pos_err(p, lpos, "reached %s without matching %s with %s", q_tok(p, p->tok), q_tok(p, left),
		  q_tok(p, right));
}

st_bpos p_matched(bparser *p, st_bpos lpos, uint32_t left, uint32_t right)
{
	st_bpos pos = p->pos;
	if (!p_got(p, right)) {
		if (p_recover_error(p))
			return recovered_pos;
		p_matching_err(p, lpos, left, right);
	}
	return pos;
}

/* ---- heredocs ---- */

/* Parser.unquotedWordPart, parser.go:722 */
static bool unquoted_word_part(st_buf *buf, const st_bnode *wp, bool quotes)
{
	bool quoted = false;
	switch (wp->kind) {
	case ST_B_LIT: {
		const char *v = ((const st_blit *)wp)->value;
		size_t n = strlen(v);
		for (size_t i = 0; i < n; i++) {
			if (v[i] == '\\' && !quotes) {
				if (++i < n)
					st_buf_putc(buf, v[i]);
				quoted = true;
			} else {
				st_buf_putc(buf, v[i]);
			}
		}
		break;
	}
	case ST_B_SGLQUOTED:
		st_buf_puts(buf, ((const st_bsglquoted *)wp)->value);
		quoted = true;
		break;
	case ST_B_DBLQUOTED: {
		const st_bdblquoted *q = (const st_bdblquoted *)wp;
		for (uint32_t i = 0; i < q->parts.n; i++)
			unquoted_word_part(buf, q->parts.v[i], true);
		quoted = true;
		break;
	}
	default:
		break;
	}
	return quoted;
}

static void stops_push(bparser *p, bstop s)
{
	if (p->n_stops == p->cap_stops) {
		p->cap_stops = p->cap_stops ? p->cap_stops * 2 : 4;
		p->hdoc_stops = st_xrealloc(p->hdoc_stops, p->cap_stops * sizeof *p->hdoc_stops);
	}
	p->hdoc_stops[p->n_stops++] = s;
}

/* Parser.doHeredocs, parser.go:747 */
void p_do_heredocs(bparser *p)
{
	if ((int)p->heredocs.n <= p->buried_hdocs)
		return;
	/* hdocs aliases the tail of p.heredocs exactly like the Go slice does */
	st_bnode **hdocs = p->heredocs.v + p->buried_hdocs;
	uint32_t nh = p->heredocs.n - (uint32_t)p->buried_hdocs;
	p_rune(p);
	uint32_t old = p->quote;
	p->heredocs.n = (uint32_t)p->buried_hdocs;
	for (uint32_t i = 0; i < nh; i++) {
		if (p->err->failed)
			break;
		st_bredirect *r = (st_bredirect *)hdocs[i];
		p->quote = hdocBody;
		if (r->op == dashHdoc)
			p->quote = hdocBodyTabs;
		st_buf sb = {0};
		bool quoted = false;
		if (r->word)
			for (uint32_t k = 0; k < r->word->parts.n; k++)
				quoted = unquoted_word_part(&sb, r->word->parts.v[k], false);
		/* make([]byte, 0, 4) is never nil */
		bstop stop = {st_arena_strndup(p->a, sb.p ? sb.p : "", sb.n), (uint32_t)sb.n};
		st_buf_free(&sb);
		stops_push(p, stop);
		if (i > 0 && p->r == '\n')
			p_rune(p);
		if (quoted) {
			r->hdoc = p_quoted_hdoc_word(p);
		} else {
			p_next(p);
			r->hdoc = p_get_word(p);
		}
		bstop *top = &p->hdoc_stops[p->n_stops - 1];
		if (top->s)
			p_pos_err(p, st_bnode_pos(&r->h), "unclosed here-document %s", q_str(p, top->s, top->n));
		p->n_stops--;
	}
	p->quote = old;
}

/* ---- statements ---- */

static st_bstmt *p_get_stmt(bparser *p, bool read_end, bool bin_cmd, bool fn_body);
static st_bstmt *p_got_stmt_pipe(bparser *p, st_bstmt *s, bool bin_cmd);
static st_blist p_word_parts(bparser *p, st_blist wps);

static bool in_stops(const char *val, const char *const *stops)
{
	for (; stops && *stops; stops++)
		if (!strcmp(val, *stops))
			return true;
	return false;
}

/* Parser.invalidStmtStart, parser.go:1152 */
static void p_invalid_stmt_start(bparser *p)
{
	switch (p->tok) {
	case semicolon: case and_: case or_: case andAnd: case orOr: case andPipe: case andBang:
		p_cur_err(p, "%s can only immediately follow a statement", q_tok(p, p->tok));
		break;
	case rightParen:
		p_cur_err(p, "%s can only be used to close a subshell", q_tok(p, p->tok));
		break;
	default:
		p_cur_err(p, "%s is not a valid start for a statement", q_tok(p, p->tok));
	}
}

/* Parser.stmts, parser.go:1069 */
static void p_stmts(bparser *p, st_blist *out, const char *const *stops)
{
	bool got_end = true;
	while (p->tok != _EOF) {
		bool new_line = p_got(p, _Newl);
		switch (p->tok) {
		case _LitWord:
			if (in_stops(p->val, stops))
				return;
			if (!strcmp(p->val, "}"))
				p_cur_err(p, "%s can only be used to close a block", q_tok(p, rightBrace));
			break;
		case rightParen:
			if (p->quote == subCmd)
				return;
			break;
		case bckQuote:
			if (p_backquote_end(p))
				return;
			break;
		case dblSemicolon: case semiAnd: case dblSemiAnd: case semiOr:
			if (p->quote == switchCase)
				return;
			p_cur_err(p, "%s can only be used in a case clause", q_tok(p, p->tok));
			break;
		}
		if (!new_line && !got_end)
			p_cur_err(p, "statements must be separated by &, ; or a newline");
		if (p->tok == _EOF)
			break;
		p->open_nodes++;
		st_bstmt *s = p_get_stmt(p, true, false, false);
		p->open_nodes--;
		if (!s) {
			p_invalid_stmt_start(p);
			break;
		}
		got_end = st_bpos_valid(s->semicolon);
		list_push(p->a, out, s);
	}
}

/* Parser.stmtList, parser.go:1118 */
static void p_stmt_list(bparser *p, st_blist *stmts, st_bcomments *last, const char *const *stops)
{
	*stmts = (st_blist){0};
	*last = (st_bcomments){0};
	p_stmts(p, stmts, stops);
	uint32_t split = p->acc_coms.n;
	if (p->tok == _LitWord &&
	    (!strcmp(p->val, "elif") || !strcmp(p->val, "else") || !strcmp(p->val, "fi"))) {
		for (uint32_t i = p->acc_coms.n; i-- > 0;) {
			if (st_bpos_col(p->acc_coms.v[i].hash) != st_bpos_col(p->pos))
				break;
			split = i;
		}
	}
	if (split > 0) {
		last->v = p->acc_coms.v;
		last->n = split;
		last->cap = split;
	}
	coms_drop(&p->acc_coms, split);
}

#define STOPS(...) ((const char *const[]){__VA_ARGS__, NULL})

/* Parser.followStmts, parser.go:849 */
static void p_follow_stmts(bparser *p, const char *left, st_bpos lpos, st_blist *stmts,
			   st_bcomments *last, const char *const *stops)
{
	*stmts = (st_blist){0};
	*last = (st_bcomments){0};
	if (p_got(p, semicolon)) {
		p_follow_err(p, lpos, q_cstr(p, left), "a statement list");
		return;
	}
	p_stmt_list(p, stmts, last, stops);
	if (stmts->n < 1) {
		if (p_recover_error(p)) {
			st_bstmt *s = NEW(p, st_bstmt, ST_B_STMT);
			s->position = recovered_pos;
			*stmts = (st_blist){0};
			list_push(p->a, stmts, s);
			*last = (st_bcomments){0};
			return;
		}
		p_follow_err(p, lpos, q_cstr(p, left), "a statement list");
	}
}

st_bword *p_get_word(bparser *p)
{
	st_bword *w = NEW(p, st_bword, ST_B_WORD);
	w->parts = p_word_parts(p, (st_blist){0});
	if (w->parts.n > 0 && !p->err->failed)
		return w;
	return NULL;
}

/* Parser.wordAnyNumber: the word is returned even when empty */
static st_bword *p_word_any_number(bparser *p)
{
	st_bword *w = NEW(p, st_bword, ST_B_WORD);
	w->parts = p_word_parts(p, (st_blist){0});
	return w;
}

/* Parser.followWordTok, parser.go:878 */
static st_bword *p_follow_word_tok(bparser *p, uint32_t tok, st_bpos pos)
{
	st_bword *w = p_get_word(p);
	if (!w) {
		if (p_recover_error(p)) {
			st_blit *l = NEW(p, st_blit, ST_B_LIT);
			l->value_pos = recovered_pos;
			l->value = "";
			return p_word_one(p, &l->h);
		}
		p_follow_err(p, pos, q_tok(p, tok), "a word");
	}
	return w;
}

st_blit *p_get_lit(bparser *p)
{
	if (p_is_lit(p->tok)) {
		st_blit *l = p_lit(p, p->pos, p->val);
		p_next(p);
		return l;
	}
	return NULL;
}

static st_bnode *p_word_part(bparser *p);

/* Parser.wordParts, parser.go:1179 */
static st_blist p_word_parts(bparser *p, st_blist wps)
{
	bool restore = false;
	if (p->quote == noState) {
		p->quote = unquotedWordCont;
		restore = true;
	}
	for (;;) {
		p->open_nodes++;
		st_bnode *n = p_word_part(p);
		p->open_nodes--;
		if (!n) {
			if (wps.n == 0)
				wps = (st_blist){0};
			break;
		}
		list_push(p->a, &wps, n);
		if (p->spaced)
			break;
	}
	if (restore)
		p->quote = noState;
	return wps;
}

static void p_ensure_no_nested(bparser *p, st_bpos pos)
{
	if (p->forbid_nested)
		p_pos_err(p, pos, "expansions not allowed in heredoc words");
}

static st_bparamexp *p_param_exp(bparser *p);

/* Parser.cmdSubst, parser.go:1414 */
static st_bcmdsubst *p_cmd_subst(bparser *p)
{
	st_bcmdsubst *cs = NEW(p, st_bcmdsubst, ST_B_CMDSUBST);
	cs->left = p->pos;
	save_state old = p_pre_nested(p, subCmd);
	p_next(p);
	p_stmt_list(p, &cs->stmts, &cs->last, NULL);
	p_post_nested(p, old);
	cs->right = p_matched(p, cs->left, dollParen, rightParen);
	return cs;
}

/* Parser.dblQuoted, parser.go:1424 */
static st_bdblquoted *p_dbl_quoted(bparser *p)
{
	st_bdblquoted *q = NEW(p, st_bdblquoted, ST_B_DBLQUOTED);
	q->left = p->pos;
	q->dollar = p->tok == dollDblQuote;
	uint32_t old = p->quote;
	p->quote = dblQuotes;
	p_next(p);
	q->parts = p_word_parts(p, (st_blist){0});
	p->quote = old;
	q->right = p->pos;
	if (!p_got(p, dblQuote)) {
		if (p_recover_error(p))
			q->right = recovered_pos;
		else
			p_quote_err(p, q->left, dblQuote);
	}
	return q;
}

/* Parser.wordPart, parser.go:1207 */
static st_bnode *p_word_part(bparser *p)
{
	switch (p->tok) {
	case _Lit: case _LitWord: case _LitRedir: {
		st_blit *l = p_lit(p, p->pos, p->val);
		p_next(p);
		return &l->h;
	}
	case dollBrace:
		p_ensure_no_nested(p, p->pos);
		switch (p->r) {
		case '|': case ' ': case '\t': case '\n': {
			st_bcmdsubst *cs = NEW(p, st_bcmdsubst, ST_B_CMDSUBST);
			cs->left = p->pos;
			cs->temp_file = p->r != '|';
			cs->reply_var = p->r == '|';
			save_state old = p_pre_nested(p, subCmdBraces);
			p_rune(p);
			p_next(p);
			p_stmt_list(p, &cs->stmts, &cs->last, STOPS("}"));
			p_post_nested(p, old);
			st_bpos pos;
			if (!p_got_rsrv(p, "}", &pos))
				p_matching_err(p, cs->left, dollBrace, rightBrace);
			cs->right = pos;
			return &cs->h;
		}
		default:
			return (st_bnode *)p_param_exp(p);
		}
	case dollDblParen: case dollBrack: {
		p_ensure_no_nested(p, p->pos);
		uint32_t left = p->tok;
		st_barithmexp *ar = NEW(p, st_barithmexp, ST_B_ARITHMEXP);
		ar->left = p->pos;
		ar->bracket = left == dollBrack;
		save_state old = p_pre_nested(p, arithmExpr);
		p_next(p);
		if (p_got(p, hash))
			p_check_lang_err(p, ar->left, "mksh", "unsigned expressions");
		ar->x = p_follow_arithm(p, left, ar->left);
		if (ar->bracket) {
			if (p->tok != rightBrack) {
				if (p_recover_error(p)) {
					ar->right = recovered_pos;
					return &ar->h;
				}
				p_arithm_matching_err(p, ar->left, dollBrack, rightBrack);
			}
			p_post_nested(p, old);
			ar->right = p->pos;
			p_next(p);
		} else {
			ar->right = p_arithm_end(p, dollDblParen, ar->left, old);
		}
		return &ar->h;
	}
	case dollParen:
		p_ensure_no_nested(p, p->pos);
		return &p_cmd_subst(p)->h;
	case dollar: {
		st_bparamexp *pe = p_param_exp(p);
		if (!pe) {
			st_blit *l = p_lit(p, p->pos, "$");
			p_next(p);
			return &l->h;
		}
		p_ensure_no_nested(p, pe->dollar);
		return &pe->h;
	}
	case assgnParen:
		p_check_lang_err(p, p->pos, "zsh", st_arena_strndup(p->a, "`=(` process substitutions", 26));
		/* fallthrough */
	case cmdIn: case cmdOut: {
		p_ensure_no_nested(p, p->pos);
		st_bprocsubst *ps = NEW(p, st_bprocsubst, ST_B_PROCSUBST);
		ps->op = p->tok;
		ps->op_pos = p->pos;
		save_state old = p_pre_nested(p, subCmd);
		p_next(p);
		p_stmt_list(p, &ps->stmts, &ps->last, NULL);
		p_post_nested(p, old);
		ps->rparen = p_matched(p, ps->op_pos, ps->op, rightParen);
		return &ps->h;
	}
	case sglQuote: case dollSglQuote: {
		st_bsglquoted *sq = NEW(p, st_bsglquoted, ST_B_SGLQUOTED);
		sq->left = p->pos;
		sq->dollar = p->tok == dollSglQuote;
		int32_t r = p->r;
		for (p_new_lit(p, r);; r = p_rune(p)) {
			switch (r) {
			case '\\':
				if (sq->dollar)
					p_rune(p);
				break;
			case '\'':
				sq->right = p_next_pos(p);
				sq->value = p_end_lit(p);
				p_rune(p);
				p_next(p);
				return &sq->h;
			case ESC_NEWL:
				lb_append(p, "\\\n", 2);
				break;
			case RUNE_EOF:
				p->tok = _EOF;
				if (p_recover_error(p)) {
					sq->right = recovered_pos;
					sq->value = "";
					return &sq->h;
				}
				p_quote_err(p, sq->left, sglQuote);
				return NULL;
			}
		}
	}
	case dblQuote: case dollDblQuote:
		if (p->quote == dblQuotes)
			return NULL;
		return &p_dbl_quoted(p)->h;
	case bckQuote: {
		if (p_backquote_end(p))
			return NULL;
		p_ensure_no_nested(p, p->pos);
		st_bcmdsubst *cs = NEW(p, st_bcmdsubst, ST_B_CMDSUBST);
		cs->left = p->pos;
		cs->backquotes = true;
		save_state old = p_pre_nested(p, subCmdBckquo);
		p->open_bquotes++;
		if (old.quote == dblQuotes)
			p->open_bquote_dbls++;
		p_rune(p);
		p_next(p);
		p_stmt_list(p, &cs->stmts, &cs->last, NULL);
		if (p->tok == bckQuote && p->last_bquote_esc < p->open_bquotes - 1) {
			p->tok = _EOF;
			p_quote_err(p, cs->left, bckQuote);
		}
		p_post_nested(p, old);
		p->open_bquotes--;
		if (old.quote == dblQuotes)
			p->open_bquote_dbls--;
		cs->right = p->pos;
		p_rune(p);
		if (!p_got(p, bckQuote)) {
			if (p_recover_error(p))
				cs->right = recovered_pos;
			else
				p_quote_err(p, cs->left, bckQuote);
		}
		return &cs->h;
	}
	case globQuest: case globStar: case globPlus: case globAt: case globExcl: {
		st_bextglob *eg = NEW(p, st_bextglob, ST_B_EXTGLOB);
		eg->op = p->tok;
		eg->op_pos = p->pos;
		int lparens = 1;
		int32_t r = p->r;
		for (p_new_lit(p, r);; r = p_rune(p)) {
			if (r == RUNE_EOF)
				break;
			if (r == '(')
				lparens++;
			else if (r == ')' && --lparens == 0)
				break;
		}
		eg->pattern = p_lit(p, pos_add_col(eg->op_pos, 2), p_end_lit(p));
		p_rune(p);
		p_next(p);
		if (lparens != 0)
			p_matching_err(p, eg->op_pos, eg->op, rightParen);
		return &eg->h;
	}
	default:
		return NULL;
	}
}

/* Parser.paramNameStart, parser.go:1681 */
static bool p_param_name_start(bparser *p, st_bparamexp *pe)
{
	uint8_t r = p_peek(p);
	if (single_rune_param(r) || param_name_rune(r) || (!pe->short_ && (r == '"' || r == RUNE_SELF))) {
		p_rune(p);
		return true;
	}
	return false;
}

static st_bpos pe_pos(const st_bparamexp *pe) { return st_bnode_pos(&pe->h); }

/* Parser.paramExpParameter, parser.go:1722 (Bash: nested parameters are zsh-only) */
static st_bparamexp *p_param_exp_parameter(bparser *p, st_bparamexp *pe)
{
	if (!pe->short_) {
		st_bpos quote_pos = {0};
		bool nested = false;
		uint32_t left = illegalTok;
		if (p->r == '"') {
			quote_pos = p_next_pos(p);
			p_rune(p);
		}
		if (p->r != '$') {
			if (st_bpos_valid(quote_pos)) {
				left = dollar;
				nested = true;
			}
		} else {
			uint8_t p1 = p_peek(p);
			if (p1 == '{' || p1 == '(') {
				p->pos = p_next_pos(p);
				p_check_lang_err(p, p->pos, "zsh", "nested parameter expansions");
				return pe; /* parsing stops at the LangError */
			}
			left = illegalTok;
		}
		if (nested && left == dollar) {
			p_pos_err(p, pe_pos(pe), "invalid nested parameter expansion");
			return pe;
		}
	}
	switch (p->r) {
	case '?': case '-':
		if (pe->length && p_peek(p) != '}') {
			pe->length = false;
			st_bpos pos = p_next_pos(p);
			pe->param = p_lit(p, pos_add_col(pos, -1), "#");
			pe->param->value_end = pos;
			break;
		}
		/* fallthrough */
	case '@': case '*': case '#': case '!': case '$': {
		char rs[2] = {(char)p->r, 0};
		st_bpos pos = p_next_pos(p);
		p_rune(p);
		pe->param = p_lit(p, pos, st_arena_strndup(p->a, rs, 1));
		break;
	}
	default: {
		st_bpos pos = p_next_pos(p);
		if (pe->short_ && single_rune_param(p->r)) {
			char rs[2] = {(char)p->r, 0};
			p->val = st_arena_strndup(p->a, rs, 1);
			p_rune(p);
		} else {
			for (p_new_lit(p, p->r); p->r != RUNE_EOF; p_rune(p)) {
				if (!param_name_rune(p->r) && p->r != ESC_NEWL)
					break;
			}
			p->val = p_end_lit(p);
			if (!number_literal(p->val, strlen(p->val)) && !st_bash_valid_name(p->val)) {
				if (pe->short_)
					return NULL;
				p_pos_err(p, pos, "invalid parameter name");
			}
		}
		pe->param = p_lit(p, pos, p->val);
	}
	}
	return pe;
}

/* Parser.paramExpExp, parser.go:1801 */
static void p_param_exp_exp(bparser *p, st_bparamexp *pe)
{
	uint32_t op = p->tok;
	switch (op) {
	case colHash: case colPipe: case colStar: {
		char f[32];
		snprintf(f, sizeof f, "${name%sarg}", st_btok_string(op));
		p_check_lang_err(p, p->pos, "zsh", st_arena_strndup(p->a, f, strlen(f)));
		break;
	}
	}
	p->quote = paramExpExp;
	p_next(p);
	if (op == at) {
		if (!p_is_lit(p->tok))
			p_cur_err(p, "@ expansion operator requires a literal");
		const char *v = p->val ? p->val : "";
		if (!strcmp(v, "#")) {
			p_check_lang_err(p, p->pos, "mksh", "this expansion operator");
		} else if (strlen(v) == 1 && strchr("akuAEKLPUQ", v[0])) {
		} else {
			p_cur_err(p, "invalid @ expansion operator %s", q_cstr(p, v));
		}
	}
	pe->exp.set = true;
	pe->exp.op = op;
	pe->exp.word = p_get_word(p);
}

/* Parser.eitherIndex, parser.go:1826 */
st_bnode *p_either_index(bparser *p)
{
	uint32_t old = p->quote;
	st_bpos lpos = p->pos;
	p->quote = paramExpArithm;
	p_next(p);
	if (p->tok == star || p->tok == at) {
		p->val = st_btok_string(p->tok);
		p->tok = _LitWord;
	}
	st_bnode *expr = p_follow_arithm(p, leftBrack, lpos);
	p->quote = old;
	p_matched_arithm(p, lpos, leftBrack, rightBrack);
	return expr;
}

/* Parser.paramExp, parser.go:1452 */
static st_bparamexp *p_param_exp(bparser *p)
{
	uint32_t old = p->quote;
	p->quote = runeByRune;
	st_bparamexp *pe = NEW(p, st_bparamexp, ST_B_PARAMEXP);
	pe->dollar = p->pos;
	pe->short_ = p->tok == dollar;
	if (!pe->short_ && p->r == '(') {
		p_check_lang_err(p, pe_pos(pe), "zsh", "parameter expansion flags");
		p->quote = old;
		return pe;
	}
	if (!pe->short_) {
		switch (p->r) {
		case '#':
			if (p_param_name_start(p, pe))
				pe->length = true;
			break;
		case '%':
			if (p_param_name_start(p, pe)) {
				p_check_lang_err(p, pe_pos(pe), "mksh", "`${%foo}`");
				p->quote = old;
				return pe;
			}
			break;
		case '!':
			if (p_param_name_start(p, pe))
				pe->excl = true;
			break;
		case '+':
			if (p_param_name_start(p, pe)) {
				p_check_lang_err(p, pe_pos(pe), "zsh", "`${+foo}`");
				p->quote = old;
				return pe;
			}
			break;
		}
	}
	if (!p_param_exp_parameter(p, pe)) {
		p->quote = old;
		return NULL;
	}
	if (pe->short_) {
		p->quote = old;
		p_next(p);
		return pe;
	}
	if (p->r == '[') {
		if (pe->param && !st_bash_valid_name(pe->param->value))
			p_pos_err(p, p_next_pos(p), "cannot index a special parameter name");
		p->pos = p_next_pos(p);
		p_rune(p);
		pe->index = p_either_index(p);
	}
	int32_t tok_rune = p->r;
	p->pos = p_next_pos(p);
	p->tok = p_param_token(p, p->r);
	if (p->tok == rightBrace) {
		pe->rbrace = p->pos;
		p->quote = old;
		p_next(p);
		return pe;
	}
	if (p->tok != _EOF && pe->length)
		p_cur_err(p, "cannot combine multiple parameter expansion operators");
	switch (p->tok) {
	case slash: case dblSlash:
		pe->repl.set = true;
		pe->repl.all = p->tok == dblSlash;
		p->quote = paramExpRepl;
		p_next(p);
		pe->repl.orig = p_get_word(p);
		p->quote = paramExpExp;
		if (p_got(p, slash))
			pe->repl.with = p_get_word(p);
		break;
	case colon: {
		pe->slice.set = true;
		st_bpos colon_pos = p->pos;
		p->quote = paramExpSlice;
		p_next(p);
		if (p->tok != colon)
			pe->slice.offset = p_follow_arithm(p, colon, colon_pos);
		colon_pos = p->pos;
		if (p_got(p, colon))
			pe->slice.length = p_follow_arithm(p, colon, colon_pos);
		p->quote = old;
		pe->rbrace = p->pos;
		p_matched_arithm(p, pe->dollar, dollBrace, rightBrace);
		return pe;
	}
	case caret: case dblCaret: case comma: case dblComma:
		p_param_exp_exp(p, pe);
		break;
	case at: case star:
		if (p->tok == star && !pe->excl) {
			p_cur_err(p, "not a valid parameter expansion operator: %s", q_tok(p, p->tok));
		} else if (pe->excl && p->r == '}') {
			pe->names = p->tok;
			p_next(p);
		} else {
			p_param_exp_exp(p, pe);
		}
		break;
	case plus: case colPlus: case minus: case colMinus: case quest: case colQuest: case assgn:
	case colAssgn: case perc: case dblPerc: case hash: case dblHash: case colHash: case colPipe:
	case colStar:
		p_param_exp_exp(p, pe);
		break;
	case _EOF:
		break;
	default:
		if (param_name_rune(tok_rune)) {
			if (pe->param)
				p_cur_err(p, "%s cannot be followed by a word", q_cstr(p, pe->param->value));
			else
				p_cur_err(p, "nested parameter expansion cannot be followed by a word");
		} else {
			/* string(rune): invalid code points become U+FFFD */
			char rb[4];
			int32_t r = tok_rune;
			if (r < 0 || r > 0x10FFFF || (r >= 0xD800 && r <= 0xDFFF))
				r = 0xFFFD;
			size_t n;
			if (r < 0x80) {
				rb[0] = (char)r;
				n = 1;
			} else if (r < 0x800) {
				rb[0] = (char)(0xC0 | (r >> 6));
				rb[1] = (char)(0x80 | (r & 0x3F));
				n = 2;
			} else if (r < 0x10000) {
				rb[0] = (char)(0xE0 | (r >> 12));
				rb[1] = (char)(0x80 | ((r >> 6) & 0x3F));
				rb[2] = (char)(0x80 | (r & 0x3F));
				n = 3;
			} else {
				rb[0] = (char)(0xF0 | (r >> 18));
				rb[1] = (char)(0x80 | ((r >> 12) & 0x3F));
				rb[2] = (char)(0x80 | ((r >> 6) & 0x3F));
				rb[3] = (char)(0x80 | (r & 0x3F));
				n = 4;
			}
			p_cur_err(p, "not a valid parameter expansion operator: %s", q_str(p, rb, n));
		}
	}
	if (p->tok != _EOF && p->tok != rightBrace)
		p->tok = p_param_token(p, p->r);
	p->quote = old;
	pe->rbrace = p_matched(p, pe->dollar, dollBrace, rightBrace);
	return pe;
}

/* Parser.hasValidIdent, parser.go:1912 */
static bool p_has_valid_ident(bparser *p)
{
	if (!p_is_lit(p->tok))
		return false;
	int end = p->eql_offs;
	if (end > 0) {
		if (p->val[end - 1] == '+')
			end--;
		char tmp[end + 1];
		memcpy(tmp, p->val, (size_t)end);
		tmp[end] = 0;
		if (st_bash_valid_name(tmp))
			return true;
	} else if (!st_bash_valid_name(p->val)) {
		return false;
	}
	return p->r == '[';
}

/* Parser.getAssign, parser.go:1929 */
static st_bassign *p_get_assign(bparser *p, bool need_equal)
{
	st_bassign *as = NEW(p, st_bassign, ST_B_ASSIGN);
	if (p->eql_offs > 0) {
		int name_end = p->eql_offs;
		if (p->val[p->eql_offs - 1] == '+') {
			as->append = true;
			name_end--;
		}
		as->name = p_lit(p, p->pos, st_arena_strndup(p->a, p->val, (size_t)name_end));
		as->name->value_end = pos_add_col(as->name->value_pos, name_end);
		st_blit *left = p_lit(p, pos_add_col(p->pos, 1), p->val + p->eql_offs + 1);
		if (*left->value) {
			left->value_pos = pos_add_col(left->value_pos, p->eql_offs);
			as->value = p_word_one(p, &left->h);
		}
		p_next(p);
	} else {
		as->name = p_lit(p, p->pos, p->val);
		p_rune(p);
		p->pos = pos_add_col(p->pos, 1);
		as->index = p_either_index(p);
		if (p->spaced || p_stop_token(p)) {
			if (need_equal) {
				p_follow_err(p, st_bnode_pos(&as->h), q_cstr(p, "a[b]"), q_tok(p, assgn));
			} else {
				as->naked = true;
				return as;
			}
		}
		if (p->tok == assgnParen) {
			p_cur_err(p, "arrays cannot be nested");
			return NULL;
		}
		const char *v = p->val ? p->val : ""; /* Go reads p.val whatever the token */
		if (v[0] == '+') {
			as->append = true;
			p->val = ++v;
			p->pos = pos_add_col(p->pos, 1);
		}
		if (v[0] != '=') {
			if (as->append)
				p_follow_err(p, st_bnode_pos(&as->h), q_cstr(p, "a[b]+"), q_tok(p, assgn));
			else
				p_follow_err(p, st_bnode_pos(&as->h), q_cstr(p, "a[b]"), q_tok(p, assgn));
			return NULL;
		}
		p->pos = pos_add_col(p->pos, 1);
		p->val = ++v;
		if (!*v)
			p_next(p);
	}
	if (p->spaced || p_stop_token(p))
		return as;
	if (!as->value && p->tok == leftParen) {
		st_barrayexpr *ar = NEW(p, st_barrayexpr, ST_B_ARRAYEXPR);
		as->array = ar;
		ar->lparen = p->pos;
		save_state old = p_pre_nested(p, arrayElems);
		p_next(p);
		p_got(p, _Newl);
		while (p->tok != _EOF && p->tok != rightParen) {
			st_barrayelem *ae = NEW(p, st_barrayelem, ST_B_ARRAYELEM);
			ae->comments = take_coms(p);
			if (p->tok == leftBrack) {
				st_bpos left = p->pos;
				ae->index = p_either_index(p);
				if (p->tok == assgnParen) {
					p_cur_err(p, "arrays cannot be nested");
					return NULL;
				}
				p_follow(p, left, "[x]", assgn);
			}
			ae->value = p_get_word(p);
			if (!ae->value) {
				switch (p->tok) {
				case _Newl: case rightParen: case leftBrack:
					break;
				default:
					p_cur_err(p, "array element values must be words");
					return NULL;
				}
			}
			if (p->acc_coms.n > 0) {
				st_bcomment c = p->acc_coms.v[0];
				if (st_bpos_line(c.hash) == st_bpos_line(st_bnode_end(&ae->h))) {
					coms_push(p->a, &ae->comments, c);
					coms_drop(&p->acc_coms, 1);
				}
			}
			list_push(p->a, &ar->elems, ae);
			p_got(p, _Newl);
		}
		ar->last = take_coms(p);
		p_post_nested(p, old);
		ar->rparen = p_matched(p, ar->lparen, leftParen, rightParen);
	} else {
		st_bword *w = p_get_word(p);
		if (w) {
			if (!as->value) {
				as->value = w;
			} else {
				for (uint32_t i = 0; i < w->parts.n; i++)
					list_push(p->a, &as->value->parts, w->parts.v[i]);
			}
		}
	}
	return as;
}

static bool p_peek_redir(bparser *p)
{
	switch (p->tok) {
	case _LitRedir: case rdrOut: case appOut: case rdrIn: case rdrInOut: case dplIn: case dplOut:
	case rdrClob: case appClob: case hdoc: case dashHdoc: case wordHdoc: case rdrAll:
	case rdrAllClob: case appAll: case appAllClob:
		return true;
	}
	return false;
}

/* Parser.doRedirect, parser.go:2059 */
static void p_do_redirect(bparser *p, st_bstmt *s)
{
	st_bredirect *r = NEW(p, st_bredirect, ST_B_REDIRECT);
	list_push(p->a, &s->redirs, r);
	r->n = p_get_lit(p);
	r->op = p->tok;
	r->op_pos = p->pos;
	switch (r->op) {
	case appClob: case rdrAllClob: case appAllClob: {
		char f[32];
		snprintf(f, sizeof f, "%s redirects", q_tok(p, r->op));
		p_check_lang_err(p, p->pos, "zsh", st_arena_strndup(p->a, f, strlen(f)));
		break;
	}
	}
	p_next(p);
	switch (r->op) {
	case hdoc: case dashHdoc: {
		uint32_t old = p->quote;
		p->quote = hdocWord;
		p->forbid_nested = true;
		list_push(p->a, &p->heredocs, r);
		r->word = p_follow_word_tok(p, r->op, r->op_pos);
		p->quote = old;
		p->forbid_nested = false;
		if (p->tok == _Newl) {
			if (p->acc_coms.n > 0) {
				st_bcomment c = p->acc_coms.v[0];
				if (st_bpos_line(c.hash) == st_bpos_line(st_bnode_end(&s->h))) {
					coms_push(p->a, &s->comments, c);
					coms_drop(&p->acc_coms, 1);
				}
			}
			p_do_heredocs(p);
		}
		break;
	}
	default:
		r->word = p_follow_word_tok(p, r->op, r->op_pos);
	}
}

static st_bstmt *new_stmt(bparser *p, st_bpos pos)
{
	st_bstmt *s = NEW(p, st_bstmt, ST_B_STMT);
	s->position = pos;
	return s;
}

/* Parser.getStmt, parser.go:2110 */
static st_bstmt *p_get_stmt(bparser *p, bool read_end, bool bin_cmd, bool fn_body)
{
	st_bpos pos;
	bool ok = p_got_rsrv(p, "!", &pos);
	st_bstmt *s = new_stmt(p, pos);
	if (ok) {
		s->negated = true;
		if (p_stop_token(p))
			p_pos_err(p, s->position, "%s cannot form a statement alone", q_tok(p, exclMark));
		st_bpos pos2;
		if (p_got_rsrv(p, "!", &pos2))
			p_pos_err(p, s->position, "cannot negate a command multiple times");
	}
	s = p_got_stmt_pipe(p, s, false);
	if (!s || p->err->failed)
		return NULL;
	while (p->tok == andAnd || p->tok == orOr) {
		if (bin_cmd)
			return s;
		st_bbinarycmd *b = NEW(p, st_bbinarycmd, ST_B_BINARYCMD);
		b->op_pos = p->pos;
		b->op = p->tok;
		b->x = s;
		p_next(p);
		p_got(p, _Newl);
		b->y = p_get_stmt(p, false, true, false);
		if (!b->y || p->err->failed) {
			if (p_recover_error(p)) {
				b->y = new_stmt(p, recovered_pos);
			} else {
				p_follow_err(p, b->op_pos, q_tok(p, b->op), "a statement");
				return NULL;
			}
		}
		s = new_stmt(p, s->position);
		s->cmd = &b->h;
		s->comments = b->x->comments;
		b->x->comments = (st_bcomments){0};
	}
	if (read_end) {
		switch (p->tok) {
		case semicolon:
			s->semicolon = p->pos;
			p_next(p);
			break;
		case and_:
			s->semicolon = p->pos;
			p_next(p);
			s->background = true;
			break;
		case orAnd:
			s->semicolon = p->pos;
			p_next(p);
			s->coprocess = true;
			break;
		}
	}
	if (p->acc_coms.n > 0 && !bin_cmd && !fn_body) {
		st_bcomment c = p->acc_coms.v[0];
		if (st_bpos_line(c.hash) == st_bpos_line(st_bnode_end(&s->h))) {
			coms_push(p->a, &s->comments, c);
			coms_drop(&p->acc_coms, 1);
		}
	}
	return s;
}

static void p_call_expr(bparser *p, st_bstmt *s, st_bword *w, bool assign);
static void p_func_decl(bparser *p, st_bstmt *s, st_bpos pos, bool lng, bool with_parens, st_blit *name);

/* Parser.subshell, parser.go:2367 */
static void p_subshell(bparser *p, st_bstmt *s)
{
	st_bsubshell *sub = NEW(p, st_bsubshell, ST_B_SUBSHELL);
	sub->lparen = p->pos;
	save_state old = p_pre_nested(p, subCmd);
	p_next(p);
	p_follow_stmts(p, "(", sub->lparen, &sub->stmts, &sub->last, NULL);
	p_post_nested(p, old);
	sub->rparen = p_matched(p, sub->lparen, leftParen, rightParen);
	s->cmd = &sub->h;
}

/* Parser.arithmExpCmd, parser.go:2377 */
static void p_arithm_exp_cmd(bparser *p, st_bstmt *s)
{
	st_barithmcmd *ar = NEW(p, st_barithmcmd, ST_B_ARITHMCMD);
	ar->left = p->pos;
	save_state old = p_pre_nested(p, arithmExprCmd);
	p_next(p);
	if (p_got(p, hash))
		p_check_lang_err(p, ar->left, "mksh", "unsigned expressions");
	ar->x = p_follow_arithm(p, dblLeftParen, ar->left);
	ar->right = p_arithm_end(p, dblLeftParen, ar->left, old);
	s->cmd = &ar->h;
}

/* Parser.block, parser.go:2390 */
static void p_block(bparser *p, st_bstmt *s)
{
	st_bblock *b = NEW(p, st_bblock, ST_B_BLOCK);
	b->lbrace = p->pos;
	p_next(p);
	p_follow_stmts(p, "{", b->lbrace, &b->stmts, &b->last, STOPS("}"));
	st_bpos pos;
	if (p_got_rsrv(p, "}", &pos))
		b->rbrace = pos;
	else if (p_recover_error(p))
		b->rbrace = recovered_pos;
	else
		p_matching_err(p, b->lbrace, leftBrace, rightBrace);
	s->cmd = &b->h;
}

/* Parser.ifClause, parser.go:2404 */
static void p_if_clause(bparser *p, st_bstmt *s)
{
	st_bifclause *root = NEW(p, st_bifclause, ST_B_IFCLAUSE);
	root->position = p->pos;
	p_next(p);
	p_follow_stmts(p, "if", root->position, &root->cond, &root->cond_last, STOPS("then"));
	root->then_pos = p_follow_rsrv(p, root->position, "if <cond>", "then");
	p_follow_stmts(p, "then", root->then_pos, &root->then, &root->then_last, STOPS("fi", "elif", "else"));
	st_bifclause *cur = root;
	while (p->tok == _LitWord && !strcmp(p->val, "elif")) {
		st_bifclause *elf = NEW(p, st_bifclause, ST_B_IFCLAUSE);
		elf->position = p->pos;
		cur->last = take_coms(p);
		p_next(p);
		p_follow_stmts(p, "elif", elf->position, &elf->cond, &elf->cond_last, STOPS("then"));
		elf->then_pos = p_follow_rsrv(p, elf->position, "elif <cond>", "then");
		p_follow_stmts(p, "then", elf->then_pos, &elf->then, &elf->then_last, STOPS("fi", "elif", "else"));
		cur->else_ = elf;
		cur = elf;
	}
	st_bpos else_pos;
	if (p_got_rsrv(p, "else", &else_pos)) {
		cur->last = take_coms(p);
		st_bifclause *els = NEW(p, st_bifclause, ST_B_IFCLAUSE);
		els->position = else_pos;
		p_follow_stmts(p, "else", els->position, &els->then, &els->then_last, STOPS("fi"));
		cur->else_ = els;
		cur = els;
	}
	cur->last = take_coms(p);
	root->fi_pos = p_stmt_end(p, &root->h, "if", "fi");
	for (st_bifclause *e = root->else_; e; e = e->else_)
		e->fi_pos = root->fi_pos;
	s->cmd = &root->h;
}

/* Parser.whileClause, parser.go:2440 */
static void p_while_clause(bparser *p, st_bstmt *s, bool until)
{
	st_bwhileclause *wc = NEW(p, st_bwhileclause, ST_B_WHILECLAUSE);
	wc->while_pos = p->pos;
	wc->until = until;
	const char *rsrv = until ? "until" : "while";
	const char *rsrv_cond = until ? "until <cond>" : "while <cond>";
	p_next(p);
	p_follow_stmts(p, rsrv, wc->while_pos, &wc->cond, &wc->cond_last, STOPS("do"));
	wc->do_pos = p_follow_rsrv(p, wc->while_pos, rsrv_cond, "do");
	p_follow_stmts(p, "do", wc->do_pos, &wc->do_, &wc->do_last, STOPS("done"));
	wc->done_pos = p_stmt_end(p, &wc->h, rsrv, "done");
	s->cmd = &wc->h;
}

/* Parser.wordIter, parser.go:2502 */
static st_bworditer *p_word_iter(bparser *p, const char *ftok, st_bpos fpos)
{
	st_bworditer *wi = NEW(p, st_bworditer, ST_B_WORDITER);
	wi->name = p_get_lit(p);
	if (!wi->name)
		p_follow_err(p, fpos, q_cstr(p, ftok), "a literal");
	if (p_got(p, semicolon)) {
		p_got(p, _Newl);
		return wi;
	}
	p_got(p, _Newl);
	st_bpos pos;
	if (p_got_rsrv(p, "in", &pos)) {
		wi->in_pos = pos;
		while (!p_stop_token(p)) {
			st_bword *w = p_get_word(p);
			if (!w)
				p_cur_err(p, "word list can only contain words");
			else
				list_push(p->a, &wi->items, w);
		}
		p_got(p, semicolon);
		p_got(p, _Newl);
	} else if (p->tok == _LitWord && !strcmp(p->val, "do")) {
	} else {
		char left[32];
		snprintf(left, sizeof left, "%s foo", ftok);
		p_follow_err(p, fpos, q_cstr(p, left), "`in`, `do`, `;`, or a newline");
	}
	return wi;
}

/* Parser.loop, parser.go:2478 */
static st_bnode *p_loop(bparser *p, st_bpos fpos)
{
	if (p->tok == dblLeftParen) {
		st_bcstyleloop *cl = NEW(p, st_bcstyleloop, ST_B_CSTYLELOOP);
		cl->lparen = p->pos;
		save_state old = p_pre_nested(p, arithmExprCmd);
		p_next(p);
		cl->init = p_arithm_expr(p, false);
		if (!p_got(p, dblSemicolon)) {
			p_follow(p, p->pos, "expr", semicolon);
			cl->cond = p_arithm_expr(p, false);
			p_follow(p, p->pos, "expr", semicolon);
		}
		cl->post = p_arithm_expr(p, false);
		cl->rparen = p_arithm_end(p, dblLeftParen, cl->lparen, old);
		p_got(p, semicolon);
		p_got(p, _Newl);
		return &cl->h;
	}
	return &p_word_iter(p, "for", fpos)->h;
}

/* Parser.forClause, parser.go:2456 */
static void p_for_clause(bparser *p, st_bstmt *s)
{
	st_bforclause *fc = NEW(p, st_bforclause, ST_B_FORCLAUSE);
	fc->for_pos = p->pos;
	p_next(p);
	fc->loop = p_loop(p, fc->for_pos);
	const char *start = "do", *end = "done";
	st_bpos pos;
	if (p_got_rsrv(p, "{", &pos)) {
		fc->do_pos = pos;
		fc->braces = true;
		start = "{";
		end = "}";
	} else {
		fc->do_pos = p_follow_rsrv(p, fc->for_pos, "for foo [in words]", start);
	}
	coms_append(p->a, &s->comments, &p->acc_coms);
	p->acc_coms = (st_bcomments){0};
	const char *stops[] = {end, NULL};
	p_follow_stmts(p, start, fc->do_pos, &fc->do_, &fc->do_last, stops);
	fc->done_pos = p_stmt_end(p, &fc->h, "for", end);
	s->cmd = &fc->h;
}

/* Parser.selectClause, parser.go:2530 */
static void p_select_clause(bparser *p, st_bstmt *s)
{
	st_bforclause *fc = NEW(p, st_bforclause, ST_B_FORCLAUSE);
	fc->for_pos = p->pos;
	fc->select = true;
	p_next(p);
	fc->loop = &p_word_iter(p, "select", fc->for_pos)->h;
	fc->do_pos = p_follow_rsrv(p, fc->for_pos, "select foo [in words]", "do");
	p_follow_stmts(p, "do", fc->do_pos, &fc->do_, &fc->do_last, STOPS("done"));
	fc->done_pos = p_stmt_end(p, &fc->h, "select", "done");
	s->cmd = &fc->h;
}

/* Parser.caseItems, parser.go:2563 */
static st_blist p_case_items(bparser *p, const char *stop)
{
	st_blist items = {0};
	p_got(p, _Newl);
	while (p->tok != _EOF && (p->tok != _LitWord || strcmp(p->val, stop))) {
		st_bcaseitem *ci = NEW(p, st_bcaseitem, ST_B_CASEITEM);
		ci->comments = take_coms(p);
		p_got(p, leftParen);
		while (p->tok != _EOF) {
			st_bword *w = p_get_word(p);
			if (!w)
				p_cur_err(p, "case patterns must consist of words");
			else
				list_push(p->a, &ci->patterns, w);
			if (p->tok == rightParen)
				break;
			if (!p_got(p, or_))
				p_cur_err(p, "case patterns must be separated with %s", q_tok(p, or_));
		}
		save_state old = p_pre_nested(p, switchCase);
		p_next(p);
		const char *stops[] = {stop, NULL};
		p_stmt_list(p, &ci->stmts, &ci->last, stops);
		p_post_nested(p, old);
		switch (p->tok) {
		case dblSemicolon: case semiAnd: case dblSemiAnd: case semiOr:
			break;
		default:
			ci->op = dblSemicolon;
			list_push(p->a, &items, ci);
			return items;
		}
		coms_append(p->a, &ci->last, &p->acc_coms);
		p->acc_coms = (st_bcomments){0};
		ci->op_pos = p->pos;
		ci->op = p->tok;
		p_next(p);
		p_got(p, _Newl);
		uint32_t split = p->acc_coms.n;
		for (uint32_t i = p->acc_coms.n; i-- > 0;) {
			if (st_bpos_col(p->acc_coms.v[i].hash) != st_bpos_col(p->pos))
				break;
			split = i;
		}
		st_bcomments head = {p->acc_coms.v, split, split};
		coms_append(p->a, &ci->comments, &head);
		coms_drop(&p->acc_coms, split);
		list_push(p->a, &items, ci);
	}
	return items;
}

/* Parser.caseClause, parser.go:2540 */
static void p_case_clause(bparser *p, st_bstmt *s)
{
	st_bcaseclause *cc = NEW(p, st_bcaseclause, ST_B_CASECLAUSE);
	cc->case_ = p->pos;
	p_next(p);
	cc->word = p_get_word(p);
	if (!cc->word)
		p_follow_err(p, cc->case_, q_cstr(p, "case"), "a word");
	const char *end = "esac";
	p_got(p, _Newl);
	st_bpos pos;
	if (p_got_rsrv(p, "{", &pos)) {
		cc->in = pos;
		p_check_lang_err(p, cc->case_, "mksh", "`case i {`");
		end = "}";
	} else {
		cc->in = p_follow_rsrv(p, cc->case_, "case x", "in");
	}
	cc->items = p_case_items(p, end);
	cc->last = take_coms(p);
	cc->esac = p_stmt_end(p, &cc->h, "case", end);
	s->cmd = &cc->h;
}

static st_bnode *p_test_expr_binary(bparser *p, bool past_and_or);

/* Parser.testClause, parser.go:2625 */
static void p_test_clause(bparser *p, st_bstmt *s)
{
	st_btestclause *tc = NEW(p, st_btestclause, ST_B_TESTCLAUSE);
	tc->left = p->pos;
	save_state old = p_pre_nested(p, testExpr);
	p_next(p);
	tc->x = p_test_expr_binary(p, false);
	if (!tc->x)
		p_follow_err_exp(p, tc->left, q_tok(p, dblLeftBrack));
	tc->right = p->pos;
	st_bpos pos;
	if (!p_got_rsrv(p, "]]", &pos))
		p_matching_err(p, tc->left, dblLeftBrack, dblRightBrack);
	p_post_nested(p, old);
	s->cmd = &tc->h;
}

static st_bnode *p_test_expr_unary(bparser *p);

/* Parser.testExprBinary, parser.go:2640 */
static st_bnode *p_test_expr_binary(bparser *p, bool past_and_or)
{
	p_got(p, _Newl);
	st_bnode *left = past_and_or ? p_test_expr_unary(p) : p_test_expr_binary(p, true);
	if (!left)
		return left;
	p_got(p, _Newl);
	switch (p->tok) {
	case andAnd: case orOr:
		break;
	case _LitWord:
		if (!strcmp(p->val, "]]"))
			return left;
		p->tok = test_binary_op(p->val);
		if (p->tok == illegalTok)
			p_cur_err(p, "not a valid test operator: %s", q_cstr(p, p->val));
		break;
	case rdrIn: case rdrOut:
		break;
	case _EOF: case rightParen:
		return left;
	case _Lit:
		p_cur_err(p, "test operator words must consist of a single literal");
		break;
	default:
		p_cur_err(p, "not a valid test operator: %s", q_tok(p, p->tok));
	}
	st_bbinarytest *b = NEW(p, st_bbinarytest, ST_B_BINARYTEST);
	b->op_pos = p->pos;
	b->op = p->tok;
	b->x = left;
	switch (b->op) {
	case andAnd: case orOr:
		p_next(p);
		b->y = p_test_expr_binary(p, false);
		if (!b->y)
			p_follow_err_exp(p, b->op_pos, q_tok(p, b->op));
		break;
	case tsReMatch:
		p->rx_open_parens = 0;
		p->rx_first_part = true;
		p->quote = testExprRegexp;
		/* fallthrough */
	default:
		if (b->x->kind != ST_B_WORD)
			p_pos_err(p, b->op_pos, "expected %s, %s or %s after complex expr", q_tok(p, andAnd),
				  q_tok(p, orOr), q_tok(p, dblRightBrack));
		p_next(p);
		/* Go stores a typed nil *Word here on error; NULL is the C equivalent */
		b->y = (st_bnode *)p_follow_word_tok(p, b->op, b->op_pos);
	}
	return &b->h;
}

/* Parser.testExprUnary, parser.go:2700 */
static st_bnode *p_test_expr_unary(bparser *p)
{
	switch (p->tok) {
	case _EOF: case rightParen:
		return NULL;
	case _LitWord: {
		uint32_t op = test_unary_op(p->val);
		if (op != illegalTok)
			p->tok = op;
		break;
	}
	}
	switch (p->tok) {
	case exclMark: {
		st_bunarytest *u = NEW(p, st_bunarytest, ST_B_UNARYTEST);
		u->op_pos = p->pos;
		u->op = exclMark;
		p_next(p);
		u->x = p_test_expr_binary(p, false);
		if (!u->x)
			p_follow_err_exp(p, u->op_pos, q_tok(p, u->op));
		return &u->h;
	}
	case tsExists: case tsRegFile: case tsDirect: case tsCharSp: case tsBlckSp: case tsNmPipe:
	case tsSocket: case tsSmbLink: case tsSticky: case tsGIDSet: case tsUIDSet: case tsGrpOwn:
	case tsUsrOwn: case tsModif: case tsRead: case tsWrite: case tsExec: case tsNoEmpty:
	case tsFdTerm: case tsEmpStr: case tsNempStr: case tsOptSet: case tsVarSet: case tsRefVar: {
		st_bunarytest *u = NEW(p, st_bunarytest, ST_B_UNARYTEST);
		u->op_pos = p->pos;
		u->op = p->tok;
		p_next(p);
		u->x = (st_bnode *)p_follow_word_tok(p, u->op, u->op_pos);
		return &u->h;
	}
	case leftParen: {
		st_bparentest *pe = NEW(p, st_bparentest, ST_B_PARENTEST);
		pe->lparen = p->pos;
		p_next(p);
		pe->x = p_test_expr_binary(p, false);
		if (!pe->x)
			p_follow_err_exp(p, pe->lparen, q_tok(p, leftParen));
		pe->rparen = p_matched(p, pe->lparen, leftParen, rightParen);
		return &pe->h;
	}
	case _LitWord:
		if (!strcmp(p->val, "]]"))
			return NULL;
		/* fallthrough */
	default:
		return (st_bnode *)p_get_word(p);
	}
}

/* Parser.declClause, parser.go:2754 */
static void p_decl_clause(bparser *p, st_bstmt *s)
{
	st_bdeclclause *ds = NEW(p, st_bdeclclause, ST_B_DECLCLAUSE);
	ds->variant = p_lit(p, p->pos, p->val);
	p_next(p);
	while (!p_stop_token(p) && !p_peek_redir(p)) {
		if (p_has_valid_ident(p)) {
			list_push(p->a, &ds->args, p_get_assign(p, false));
		} else if (p_is_lit(p->tok) && p->eql_offs > 0 && !memchr(p->val, '{', (size_t)p->eql_offs)) {
			p_cur_err(p, "invalid var name");
		} else if (p->tok == _LitWord && st_bash_valid_name(p->val)) {
			st_bassign *as = NEW(p, st_bassign, ST_B_ASSIGN);
			as->naked = true;
			as->name = p_get_lit(p);
			list_push(p->a, &ds->args, as);
		} else {
			st_bword *w = p_get_word(p);
			if (w) {
				st_bassign *as = NEW(p, st_bassign, ST_B_ASSIGN);
				as->naked = true;
				as->value = w;
				list_push(p->a, &ds->args, as);
			} else {
				p_follow_err(p, p->pos, q_cstr(p, ds->variant->value), "names or assignments");
			}
		}
	}
	s->cmd = &ds->h;
}

static bool is_bash_compound_command(uint32_t tok, const char *val)
{
	switch (tok) {
	case leftParen: case dblLeftParen:
		return true;
	case _LitWord: {
		static const char *const kw[] = {"{", "if", "while", "until", "for", "case", "[[", "coproc",
						 "let", "function", "declare", "local", "export", "readonly",
						 "typeset", "nameref"};
		for (size_t i = 0; i < ST_ARRAY_LEN(kw); i++)
			if (!strcmp(val, kw[i]))
				return true;
	}
	}
	return false;
}

/* Parser.timeClause, parser.go:2794 */
static void p_time_clause(bparser *p, st_bstmt *s)
{
	st_btimeclause *tc = NEW(p, st_btimeclause, ST_B_TIMECLAUSE);
	tc->time = p->pos;
	p_next(p);
	st_bpos pos;
	if (p_got_rsrv(p, "-p", &pos))
		tc->posix_format = true;
	tc->stmt = p_got_stmt_pipe(p, new_stmt(p, p->pos), false);
	s->cmd = &tc->h;
}

/* Parser.coprocClause, parser.go:2804 */
static void p_coproc_clause(bparser *p, st_bstmt *s)
{
	st_bcoprocclause *cc = NEW(p, st_bcoprocclause, ST_B_COPROCCLAUSE);
	cc->coproc = p->pos;
	p_next(p);
	if (is_bash_compound_command(p->tok, p->val)) {
		cc->stmt = p_got_stmt_pipe(p, new_stmt(p, p->pos), false);
		s->cmd = &cc->h;
		return;
	}
	cc->name = p_get_word(p);
	cc->stmt = p_got_stmt_pipe(p, new_stmt(p, p->pos), false);
	if (!cc->stmt) {
		if (!cc->name) {
			p_pos_err(p, cc->coproc, "coproc clause requires a command");
			return;
		}
		cc->stmt = new_stmt(p, st_bnode_pos(&cc->name->h));
		st_bcallexpr *ce = NEW(p, st_bcallexpr, ST_B_CALLEXPR);
		list_push(p->a, &ce->args, cc->name);
		cc->stmt->cmd = &ce->h;
		cc->name = NULL;
	} else if (cc->name && cc->stmt->cmd && cc->stmt->cmd->kind == ST_B_CALLEXPR) {
		st_bcallexpr *call = (st_bcallexpr *)cc->stmt->cmd;
		st_blist args = {0};
		list_push(p->a, &args, cc->name);
		for (uint32_t i = 0; i < call->args.n; i++)
			list_push(p->a, &args, call->args.v[i]);
		call->args = args;
		cc->name = NULL;
	}
	s->cmd = &cc->h;
}

/* Parser.letClause, parser.go:2833 */
static void p_let_clause(bparser *p, st_bstmt *s)
{
	st_bletclause *lc = NEW(p, st_bletclause, ST_B_LETCLAUSE);
	lc->let = p->pos;
	save_state old = p_pre_nested(p, arithmExprLet);
	p_next(p);
	while (!p_stop_token(p) && !p_peek_redir(p)) {
		st_bnode *x = p_arithm_expr(p, true);
		if (!x)
			break;
		list_push(p->a, &lc->exprs, x);
	}
	if (lc->exprs.n == 0)
		p_follow_err_exp(p, lc->let, q_cstr(p, "let"));
	p_post_nested(p, old);
	s->cmd = &lc->h;
}

/* Parser.bashFuncDecl, parser.go:2851 */
static void p_bash_func_decl(bparser *p, st_bstmt *s)
{
	st_bpos fpos = p->pos;
	p_next(p);
	st_blist names = {0};
	while (p->tok == _LitWord && strcmp(p->val, "{")) {
		list_push(p->a, &names, p_lit(p, p->pos, p->val));
		p_next(p);
	}
	bool has_parens = p_got(p, leftParen);
	if (names.n == 0) {
		if (has_parens || (p->tok == _LitWord && !strcmp(p->val, "{")))
			p_check_lang_err(p, fpos, "zsh", "anonymous functions");
		else
			p_follow_err(p, fpos, q_cstr(p, "function"), "a name");
	} else if (names.n > 1) {
		p_check_lang_err(p, fpos, "zsh", "multi-name functions");
	}
	if (has_parens)
		p_follow(p, fpos, "function foo(", rightParen);
	p_func_decl(p, s, fpos, true, has_parens, names.n == 1 ? (st_blit *)names.v[0] : NULL);
}

/* Parser.unexpectedInCallExpr, parser.go:2891 */
static void p_unexpected_in_call_expr(bparser *p, st_bcallexpr *ce)
{
	p_cur_err(p, "a command can only contain words and redirects; encountered %s", q_tok(p, p->tok));
	(void)ce; /* the Bash branch of the builtin check always passes */
}

/* Parser.callExpr, parser.go:2901 */
static void p_call_expr(bparser *p, st_bstmt *s, st_bword *w, bool assign)
{
	st_bcallexpr *ce = NEW(p, st_bcallexpr, ST_B_CALLEXPR);
	if (w)
		list_push(p->a, &ce->args, w);
	if (assign)
		list_push(p->a, &ce->assigns, p_get_assign(p, true));
	for (;;) {
		switch (p->tok) {
		case _EOF: case _Newl: case semicolon: case and_: case or_: case andAnd: case orOr:
		case orAnd: case andPipe: case andBang: case dblSemicolon: case semiAnd: case dblSemiAnd:
		case semiOr:
			goto done;
		case _LitWord:
			if (ce->args.n == 0 && p_has_valid_ident(p)) {
				list_push(p->a, &ce->assigns, p_get_assign(p, true));
				break;
			}
			{
				st_bword *aw = p_word_one(p, &p_lit(p, p->pos, p->val)->h);
				p_next(p);
				list_push(p->a, &ce->args, aw);
			}
			break;
		case _Lit:
			if (ce->args.n == 0 && p_has_valid_ident(p)) {
				list_push(p->a, &ce->assigns, p_get_assign(p, true));
				break;
			}
			list_push(p->a, &ce->args, p_word_any_number(p));
			break;
		case bckQuote:
			if (p_backquote_end(p))
				goto done;
			/* fallthrough */
		case dollBrace: case dollDblParen: case dollParen: case dollar: case cmdIn: case assgnParen:
		case cmdOut: case sglQuote: case dollSglQuote: case dblQuote: case dollDblQuote:
		case dollBrack: case globQuest: case globStar: case globPlus: case globAt: case globExcl:
			list_push(p->a, &ce->args, p_word_any_number(p));
			break;
		case dblLeftParen:
			p_cur_err(p, "%s can only be used to open an arithmetic cmd", q_tok(p, p->tok));
			break;
		case leftParen:
			p_unexpected_in_call_expr(p, ce);
			break;
		case rightParen:
			if (p->quote == subCmd)
				goto done;
			p_unexpected_in_call_expr(p, ce);
			break;
		default:
			if (p_peek_redir(p)) {
				p_do_redirect(p, s);
				continue;
			}
			p_unexpected_in_call_expr(p, ce);
		}
	}
done:
	if (ce->args.n == 0) {
		ce->args = (st_blist){0};
	} else {
		for (uint32_t i = 0; i < ce->assigns.n; i++) {
			st_bassign *as = (st_bassign *)ce->assigns.v[i];
			if (as && (as->index || as->array))
				p_pos_err(p, st_bnode_pos(&as->h), "inline variables cannot be arrays");
		}
	}
	s->cmd = &ce->h;
}

/* Parser.funcDecl, parser.go:2982 */
static void p_func_decl(bparser *p, st_bstmt *s, st_bpos pos, bool lng, bool with_parens, st_blit *name)
{
	st_bfuncdecl *fd = NEW(p, st_bfuncdecl, ST_B_FUNCDECL);
	fd->position = pos;
	fd->rsrv_word = lng;
	fd->parens = with_parens;
	fd->name = name;
	p_got(p, _Newl);
	fd->body = p_get_stmt(p, false, false, true);
	if (!fd->body)
		p_follow_err(p, fd->position, q_cstr(p, "foo()"), "a statement");
	s->cmd = &fd->h;
}

/* Parser.gotStmtPipe, parser.go:2181 */
static st_bstmt *p_got_stmt_pipe(bparser *p, st_bstmt *s, bool bin_cmd)
{
	s->comments = take_coms(p);
	while (p_peek_redir(p))
		p_do_redirect(p, s);
	uint32_t redirs_start = s->redirs.n;
	switch (p->tok) {
	case _LitWord: {
		const char *v = p->val;
		if (!strcmp(v, "{"))
			p_block(p, s);
		else if (!strcmp(v, "if"))
			p_if_clause(p, s);
		else if (!strcmp(v, "while") || !strcmp(v, "until"))
			p_while_clause(p, s, !strcmp(v, "until"));
		else if (!strcmp(v, "for"))
			p_for_clause(p, s);
		else if (!strcmp(v, "case"))
			p_case_clause(p, s);
		else if (!strcmp(v, "}"))
			p_cur_err(p, "%s can only be used to close a block", q_tok(p, rightBrace));
		else if (!strcmp(v, "then") || !strcmp(v, "elif"))
			p_cur_err(p, "%s can only be used in an `if`", q_cstr(p, v));
		else if (!strcmp(v, "fi"))
			p_cur_err(p, "%s can only be used to end an `if`", q_cstr(p, v));
		else if (!strcmp(v, "do"))
			p_cur_err(p, "%s can only be used in a loop", q_cstr(p, v));
		else if (!strcmp(v, "done"))
			p_cur_err(p, "%s can only be used to end a loop", q_cstr(p, v));
		else if (!strcmp(v, "esac"))
			p_cur_err(p, "%s can only be used to end a `case`", q_cstr(p, v));
		else if (!strcmp(v, "!")) {
			if (!s->negated)
				p_cur_err(p, "%s can only be used in full statements", q_tok(p, exclMark));
		} else if (!strcmp(v, "[["))
			p_test_clause(p, s);
		else if (!strcmp(v, "]]"))
			p_cur_err(p, "%s can only be used to close a test", q_tok(p, dblRightBrack));
		else if (!strcmp(v, "let"))
			p_let_clause(p, s);
		else if (!strcmp(v, "function"))
			p_bash_func_decl(p, s);
		else if (!strcmp(v, "declare") || !strcmp(v, "local") || !strcmp(v, "export") ||
			 !strcmp(v, "readonly") || !strcmp(v, "typeset") || !strcmp(v, "nameref"))
			p_decl_clause(p, s);
		else if (!strcmp(v, "time"))
			p_time_clause(p, s);
		else if (!strcmp(v, "coproc"))
			p_coproc_clause(p, s);
		else if (!strcmp(v, "select"))
			p_select_clause(p, s);
		if (s->cmd)
			break;
		if (p_has_valid_ident(p)) {
			p_call_expr(p, s, NULL, true);
			break;
		}
		st_blit *name = p_lit(p, p->pos, p->val);
		p_next(p);
		if (p->tok == leftParen) {
			p_next(p);
			p_follow(p, name->value_pos, "foo(", rightParen);
			p_func_decl(p, s, name->value_pos, false, true, name);
		} else {
			p_call_expr(p, s, p_word_one(p, &name->h), false);
		}
		break;
	}
	case bckQuote:
		if (p_backquote_end(p))
			break;
		/* fallthrough */
	case _Lit: case dollBrace: case dollDblParen: case dollParen: case dollar: case cmdIn:
	case assgnParen: case cmdOut: case sglQuote: case dollSglQuote: case dblQuote:
	case dollDblQuote: case dollBrack: case globQuest: case globStar: case globPlus: case globAt:
	case globExcl: {
		if (p_has_valid_ident(p)) {
			p_call_expr(p, s, NULL, true);
			break;
		}
		st_bword *w = p_word_any_number(p);
		if (p_got(p, leftParen))
			p_pos_err(p, st_bnode_pos(&w->h), "invalid func name");
		p_call_expr(p, s, w, false);
		break;
	}
	case leftParen:
		if (p->r == ')') {
			p_rune(p);
			st_bpos fpos = p->pos;
			p_next(p);
			if (p->tok == _LitWord && !strcmp(p->val, "{"))
				p_check_lang_err(p, fpos, "zsh", "anonymous functions");
			p_func_decl(p, s, fpos, false, true, NULL);
			break;
		}
		p_subshell(p, s);
		break;
	case dblLeftParen:
		p_arithm_exp_cmd(p, s);
		break;
	}
	if (!s->cmd && s->redirs.n == 0)
		return NULL;
	if (redirs_start > 0 && s->cmd && s->cmd->kind != ST_B_CALLEXPR)
		p_check_lang_err(p, st_bnode_pos(&s->h), "zsh", "redirects before compound commands");
	while (p_peek_redir(p))
		p_do_redirect(p, s);
	while (p->tok == or_ || p->tok == orAnd) {
		if (bin_cmd)
			return s;
		st_bbinarycmd *b = NEW(p, st_bbinarycmd, ST_B_BINARYCMD);
		b->op_pos = p->pos;
		b->op = p->tok;
		b->x = s;
		p_next(p);
		p_got(p, _Newl);
		b->y = p_got_stmt_pipe(p, new_stmt(p, p->pos), true);
		if (!b->y || p->err->failed) {
			if (p_recover_error(p)) {
				b->y = new_stmt(p, recovered_pos);
			} else {
				p_follow_err(p, b->op_pos, q_tok(p, b->op), "a statement");
				break;
			}
		}
		s = new_stmt(p, s->position);
		s->cmd = &b->h;
		s->comments = b->x->comments;
		b->x->comments = (st_bcomments){0};
		s->negated = b->x->negated;
		b->x->negated = false;
	}
	return s;
}

/* Parser.Parse, parser.go:243 */
st_bfile *st_bash_parse(st_arena *a, const char *src, size_t n, const st_bash_opts *opts, st_bash_err *err)
{
	bparser *p = st_xcalloc(1, sizeof *p);
	*err = (st_bash_err){0};
	p->a = a;
	p->err = err;
	p->src = (const unsigned char *)src;
	p->src_n = n;
	p->keep_comments = opts && opts->keep_comments;
	p->recover_max = opts ? opts->recover_max : 0;
	p->tok = illegalTok;
	p->val = "";
	p->line = 1;
	p->col = 1;
	p->quote = noState;
	p->f = NEW(p, st_bfile, ST_B_FILE);
	p->f->name = "";
	p_rune(p);
	p_next(p);
	p_stmt_list(p, &p->f->stmts, &p->f->last, NULL);
	if (!err->failed)
		p_do_heredocs(p);
	st_bfile *f = p->f;
	free(p->lb);
	free(p->hdoc_stops);
	free(p);
	return f;
}
