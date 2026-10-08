/* arith.c - arithmetic expressions of the bash parser port.
 * Port of mvdan.cc/sh/v3@v3.14.1/syntax/parser_arithm.go (Bash variant).
 */
#include <string.h>

#include "internal.h"

static st_bnode *arith_binary(bparser *p, bool compact, int level);
static st_bnode *arith_assign(bparser *p, bool compact);

/* arithmExpr / arithmExprComma, parser_arithm.go:5 */
st_bnode *p_arithm_expr(bparser *p, bool compact) { return arith_binary(p, compact, 0); }

static bool arith_is_name(st_bnode *left)
{
	if (!left || left->kind != ST_B_WORD)
		return false;
	st_bword *w = (st_bword *)left;
	if (w->parts.n != 1)
		return false;
	st_bnode *wp = w->parts.v[0];
	if (wp->kind == ST_B_LIT)
		return st_bash_valid_name(((st_blit *)wp)->value);
	if (wp->kind == ST_B_PARAMEXP) {
		st_bparamexp *pe = (st_bparamexp *)wp;
		return pe->short_ && pe->index && !st_bpos_valid(pe->dollar); /* nakedIndex */
	}
	return false;
}

static st_bnode *new_binary(bparser *p, st_bpos pos, uint32_t op, st_bnode *x, st_bnode *y)
{
	st_bbinaryarithm *b = NEW(p, st_bbinaryarithm, ST_B_BINARYARITHM);
	b->op_pos = pos;
	b->op = op;
	b->x = x;
	b->y = y;
	return &b->h;
}

/* nextArith, parser_arithm.go:246 */
static bool next_arith(bparser *p, bool compact)
{
	p_next(p);
	if (compact && p->spaced)
		return true;
	if (!compact)
		p_got(p, _Newl);
	return false;
}

static void next_arith_op(bparser *p, bool compact)
{
	st_bpos pos = p->pos;
	uint32_t tok = p->tok;
	if (next_arith(p, compact))
		p_follow_err_exp(p, pos, q_tok(p, tok));
}

static st_bnode *arith_unary(bparser *p, bool compact);

/* arithmExprValue, parser_arithm.go:169 */
static st_bnode *arith_value(bparser *p, bool compact)
{
	st_bnode *x = NULL;
	switch (p->tok) {
	case addAdd: case subSub: {
		st_bunaryarithm *ue = NEW(p, st_bunaryarithm, ST_B_UNARYARITHM);
		ue->op_pos = p->pos;
		ue->op = p->tok;
		next_arith(p, compact);
		if (p->tok != _LitWord)
			p_follow_err(p, ue->op_pos, q_tok(p, ue->op), "a literal");
		ue->x = arith_value(p, compact);
		return &ue->h;
	}
	case leftParen: {
		st_bparenarithm *pe = NEW(p, st_bparenarithm, ST_B_PARENARITHM);
		pe->lparen = p->pos;
		next_arith_op(p, compact);
		pe->x = p_follow_arithm(p, leftParen, pe->lparen);
		pe->rparen = p_matched(p, pe->lparen, leftParen, rightParen);
		if (p->quote == paramExpArithm && p->tok == _LitWord)
			p_check_lang_err(p, pe->lparen, "zsh", "subscript flags");
		x = &pe->h;
		break;
	}
	case leftBrack:
		p_cur_err(p, "%s must follow a name like a[i]", q_tok(p, p->tok));
		break;
	case colon:
		p_cur_err(p, "ternary operator missing %s before %s", q_tok(p, quest), q_tok(p, colon));
		break;
	case _LitWord: {
		st_blit *l = p_get_lit(p);
		if (p->tok != leftBrack) {
			x = &p_word_one(p, &l->h)->h;
			break;
		}
		st_bparamexp *pe = NEW(p, st_bparamexp, ST_B_PARAMEXP);
		pe->short_ = true;
		pe->param = l;
		pe->index = p_either_index(p);
		x = &p_word_one(p, &pe->h)->h;
		break;
	}
	case bckQuote:
		if (p->quote == arithmExprLet && p->open_bquotes > 0)
			return NULL;
		/* fallthrough */
	default: {
		st_bword *w = p_get_word(p);
		if (!w)
			return NULL;
		x = &w->h;
	}
	}
	if (compact && p->spaced)
		return x;
	if (!compact)
		p_got(p, _Newl);
	if (p->tok == addAdd || p->tok == subSub) {
		if (!arith_is_name(x))
			p_cur_err(p, "%s must follow a name", q_tok(p, p->tok));
		st_bunaryarithm *u = NEW(p, st_bunaryarithm, ST_B_UNARYARITHM);
		u->post = true;
		u->op_pos = p->pos;
		u->op = p->tok;
		u->x = x;
		next_arith(p, compact);
		return &u->h;
	}
	return x;
}

/* arithmExprUnary, parser_arithm.go:152 */
static st_bnode *arith_unary(bparser *p, bool compact)
{
	if (!compact)
		p_got(p, _Newl);
	switch (p->tok) {
	case exclMark: case tilde: case plus: case minus: {
		st_bunaryarithm *ue = NEW(p, st_bunaryarithm, ST_B_UNARYARITHM);
		ue->op_pos = p->pos;
		ue->op = p->tok;
		next_arith_op(p, compact);
		ue->x = arith_unary(p, compact);
		if (!ue->x)
			p_follow_err_exp(p, ue->op_pos, q_tok(p, ue->op));
		return &ue->h;
	}
	}
	return arith_value(p, compact);
}

/* arithmExprPower, parser_arithm.go:126 */
static st_bnode *arith_power(bparser *p, bool compact)
{
	st_bnode *value = arith_unary(p, compact);
	if (p->tok != power || (compact && p->spaced))
		return value;
	if (!value)
		p_cur_err(p, "%s must follow an expression", q_tok(p, p->tok));
	uint32_t op = p->tok;
	st_bpos pos = p->pos;
	next_arith_op(p, compact);
	st_bnode *y = arith_power(p, compact);
	if (!y)
		p_follow_err_exp(p, pos, q_tok(p, op));
	return new_binary(p, pos, op, value, y);
}

/* Operator levels of arithmExprBinary; level 1 (assign) and 2 (ternary) are special. */
static const uint32_t levels[][5] = {
	{comma},                      /* 0 comma -> assign */
	{0},                          /* 1 assign */
	{0},                          /* 2 ternary */
	{orOr, dblCaret},             /* 3 lor */
	{andAnd},                     /* 4 land */
	{or_},                        /* 5 bor */
	{caret},                      /* 6 bxor */
	{and_},                       /* 7 band */
	{equal, nequal},              /* 8 equality */
	{rdrIn, rdrOut, lequal, gequal}, /* 9 comparison */
	{hdoc, appOut},               /* 10 shift */
	{plus, minus},                /* 11 addition */
	{star, slash, perc},          /* 12 multiplication -> power */
};

static st_bnode *arith_ternary(bparser *p, bool compact);

static st_bnode *arith_level(bparser *p, bool compact, int level)
{
	switch (level) {
	case 1: return arith_assign(p, compact);
	case 2: return arith_ternary(p, compact);
	case 13: return arith_power(p, compact);
	default: return arith_binary(p, compact, level);
	}
}

/* arithmExprBinary, parser_arithm.go:266 */
static st_bnode *arith_binary(bparser *p, bool compact, int level)
{
	st_bnode *value = arith_level(p, compact, level + 1);
	for (;;) {
		uint32_t found = 0;
		for (int i = 0; i < 5 && levels[level][i]; i++)
			if (p->tok == levels[level][i]) {
				found = levels[level][i];
				break;
			}
		if (found == illegalTok || (compact && p->spaced))
			return value;
		if (!value)
			p_cur_err(p, "%s must follow an expression", q_tok(p, p->tok));
		st_bpos pos = p->pos;
		next_arith_op(p, compact);
		st_bnode *y = arith_level(p, compact, level + 1);
		if (!y)
			p_follow_err_exp(p, pos, q_tok(p, found));
		value = new_binary(p, pos, found, value, y);
	}
}

/* arithmExprTernary, parser_arithm.go:46 */
static st_bnode *arith_ternary(bparser *p, bool compact)
{
	st_bnode *value = arith_binary(p, compact, 3);
	if (p->tok != quest || (compact && p->spaced))
		return value;
	if (!value)
		p_cur_err(p, "%s must follow an expression", q_tok(p, p->tok));
	st_bpos quest_pos = p->pos;
	next_arith_op(p, compact);
	if (p->tok == colon)
		p_follow_err_exp(p, quest_pos, q_tok(p, quest));
	st_bnode *t = p_arithm_expr(p, compact);
	if (!t)
		p_follow_err_exp(p, quest_pos, q_tok(p, quest));
	if (p->tok != colon)
		p_pos_err(p, quest_pos, "ternary operator missing %s after %s", q_tok(p, colon), q_tok(p, quest));
	st_bpos colon_pos = p->pos;
	next_arith_op(p, compact);
	st_bnode *f = arith_ternary(p, compact);
	if (!f)
		p_follow_err_exp(p, colon_pos, q_tok(p, colon));
	return new_binary(p, quest_pos, quest, value, new_binary(p, colon_pos, colon, t, f));
}

/* arithmExprAssign, parser_arithm.go:15 */
static st_bnode *arith_assign(bparser *p, bool compact)
{
	st_bnode *value = arith_ternary(p, compact);
	switch (p->tok) {
	case addAssgn: case subAssgn: case mulAssgn: case quoAssgn: case remAssgn: case andAssgn:
	case orAssgn: case xorAssgn: case shlAssgn: case shrAssgn: case assgn: case andBoolAssgn:
	case orBoolAssgn: case xorBoolAssgn: case powAssgn: {
		if (compact && p->spaced)
			return value;
		if (!arith_is_name(value))
			p_pos_err(p, p->pos, "%s must follow a name", q_tok(p, p->tok));
		st_bpos pos = p->pos;
		uint32_t tok = p->tok;
		next_arith_op(p, compact);
		st_bnode *y = arith_assign(p, compact);
		if (!y)
			p_follow_err_exp(p, pos, q_tok(p, tok));
		return new_binary(p, pos, tok, value, y);
	}
	}
	return value;
}

/* followArithm, parser_arithm.go:316 */
st_bnode *p_follow_arithm(bparser *p, uint32_t ftok, st_bpos fpos)
{
	st_bnode *x = p_arithm_expr(p, false);
	if (!x)
		p_follow_err_exp(p, fpos, q_tok(p, ftok));
	return x;
}

/* arithmMatchingErr, parser_arithm.go:328 */
void p_arithm_matching_err(bparser *p, st_bpos pos, uint32_t left, uint32_t right)
{
	switch (p->tok) {
	case _Lit: case _LitWord:
		p_cur_err(p, "not a valid arithmetic operator: %s", q_str(p, p->val, strlen(p->val)));
		break;
	case leftBrack:
		p_cur_err(p, "%s must follow a name like a[i]", q_tok(p, leftBrack));
		break;
	case colon:
		p_cur_err(p, "ternary operator missing %s before %s", q_tok(p, quest), q_tok(p, colon));
		break;
	case rightParen: case _EOF:
		p_matching_err(p, pos, left, right);
		break;
	case period:
		p_check_lang_err(p, p->pos, "zsh", "floating point arithmetic");
		break;
	default:
		if (p->quote & allArithmExpr)
			p_cur_err(p, "not a valid arithmetic operator: %s", q_tok(p, p->tok));
		p_matching_err(p, pos, left, right);
	}
}

void p_matched_arithm(bparser *p, st_bpos lpos, uint32_t left, uint32_t right)
{
	if (!p_got(p, right))
		p_arithm_matching_err(p, lpos, left, right);
}

/* arithmEnd, parser_arithm.go:354 */
st_bpos p_arithm_end(bparser *p, uint32_t ltok, st_bpos lpos, save_state old)
{
	if (!(p->tok == rightParen && p->r == ')')) {
		if (p_recover_error(p))
			return recovered_pos;
		p_arithm_matching_err(p, lpos, ltok, dblRightParen);
	}
	p_rune(p);
	p_post_nested(p, old);
	st_bpos pos = p->pos;
	p_next(p);
	return pos;
}
