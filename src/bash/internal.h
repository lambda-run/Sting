/* internal.h - shared state of the bash lexer/parser port (src/bash/).
 * Mirrors the Parser struct of mvdan.cc/sh/v3@v3.14.1/syntax/parser.go:479.
 */
#ifndef STING_BASH_INTERNAL_H
#define STING_BASH_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>

#include "sting/bash.h"

/* tokens.go:9 - same numbering as Go so operator fields encode identically. */
enum {
	illegalTok, _EOF, _Newl, _Lit, _LitWord, _LitRedir, _realTokenBoundary,
	sglQuote, dblQuote, bckQuote,
	and_, andAnd, orOr, or_, orAnd, andPipe, andBang,
	dollar, dollSglQuote, dollDblQuote, dollBrace, dollBrack, dollParen, dollDblParen,
	leftBrace, leftBrack, dblLeftBrack, leftParen, dblLeftParen,
	rightBrace, rightBrack, dblRightBrack, rightParen, dblRightParen, semicolon,
	dblSemicolon, semiAnd, dblSemiAnd, semiOr,
	exclMark, tilde, addAdd, subSub, star, power, equal, nequal, lequal, gequal,
	addAssgn, subAssgn, mulAssgn, quoAssgn, remAssgn, andAssgn, orAssgn, xorAssgn,
	shlAssgn, shrAssgn, andBoolAssgn, orBoolAssgn, xorBoolAssgn, powAssgn,
	rdrOut, appOut, rdrIn, rdrInOut, dplIn, dplOut, rdrClob, appClob, hdoc, dashHdoc,
	wordHdoc, rdrAll, rdrAllClob, appAll, appAllClob,
	cmdIn, assgnParen, cmdOut,
	plus, colPlus, minus, colMinus, quest, colQuest, assgn, colAssgn, perc, dblPerc,
	hash, dblHash, colHash, colPipe, colStar, caret, dblCaret, comma, dblComma, at,
	slash, dblSlash, period, colon,
	tsExists, tsRegFile, tsDirect, tsCharSp, tsBlckSp, tsNmPipe, tsSocket, tsSmbLink,
	tsSticky, tsGIDSet, tsUIDSet, tsGrpOwn, tsUsrOwn, tsModif, tsRead, tsWrite, tsExec,
	tsNoEmpty, tsFdTerm, tsEmpStr, tsNempStr, tsOptSet, tsVarSet, tsRefVar,
	tsReMatch, tsNewer, tsOlder, tsDevIno, tsEql, tsNeq, tsLeq, tsGeq, tsLss, tsGtr,
	globQuest, globStar, globPlus, globAt, globExcl,
};

/* quoteState, parser.go:651 */
enum {
	noState = 1u << 0, runeByRune = 1u << 1, unquotedWordCont = 1u << 2,
	subCmd = 1u << 3, subCmdBckquo = 1u << 4, subCmdBraces = 1u << 5,
	dblQuotes = 1u << 6, hdocWord = 1u << 7, hdocBody = 1u << 8, hdocBodyTabs = 1u << 9,
	arithmExpr = 1u << 10, arithmExprLet = 1u << 11, arithmExprCmd = 1u << 12,
	testExpr = 1u << 13, testExprRegexp = 1u << 14, switchCase = 1u << 15,
	paramExpArithm = 1u << 16, paramExpSlice = 1u << 17, paramExpRepl = 1u << 18,
	paramExpExp = 1u << 19, arrayElems = 1u << 20,
	allKeepSpaces = runeByRune | paramExpRepl | dblQuotes | hdocBody | hdocBodyTabs | paramExpExp,
	allRegTokens = noState | unquotedWordCont | subCmd | subCmdBckquo | subCmdBraces |
		       hdocWord | switchCase | arrayElems | testExpr,
	allArithmExpr = arithmExpr | arithmExprLet | arithmExprCmd | paramExpArithm | paramExpSlice,
	allParamExp = paramExpArithm | paramExpSlice | paramExpRepl | paramExpExp,
};

#define RUNE_EOF 0x110000   /* utf8.MaxRune + 1 */
#define ESC_NEWL 0x110001   /* utf8.MaxRune + 2 */
#define RUNE_SELF 0x80      /* utf8.RuneSelf */
#define BUF_SIZE 1024       /* parser.go:561 bufSize */

typedef struct {
	const char *s; /* NULL = Go nil */
	uint32_t n;
} bstop;

typedef struct {
	uint32_t quote;
	int buried_hdocs;
} save_state;

typedef struct bparser {
	st_arena *a;
	/* io.Reader emulation (strings.Reader semantics) */
	const unsigned char *src;
	size_t src_n, src_off;
	unsigned char read_buf[BUF_SIZE];
	size_t bs_len; /* p.bs = read_buf[:bs_len] */
	size_t bsp;
	int32_t r;
	int w;
	st_bfile *f;
	bool spaced;
	st_bash_err *err; /* err->failed == p.err != nil */
	bool read_eof;
	uint32_t tok;
	const char *val;
	int64_t offs, line, col;
	st_bpos pos;
	uint32_t quote;
	int eql_offs;
	bool keep_comments;
	int recovered_errors, recover_max;
	bool forbid_nested;
	int buried_hdocs;
	st_blist heredocs;
	bstop *hdoc_stops;
	uint32_t n_stops, cap_stops;
	int open_nodes, open_bquotes, open_bquote_dbls, last_bquote_esc;
	int rx_open_parens;
	bool rx_first_part;
	st_bcomments acc_coms;
	/* litBs: active == (p.litBs != nil) */
	char *lb;
	size_t lb_n, lb_cap;
	bool lb_active;
} bparser;

/* ---- lexer (lex.c) ---- */
int32_t p_rune(bparser *p);
void p_next(bparser *p);
uint8_t p_peek(bparser *p);
void p_peek_two(bparser *p, uint8_t *b1, uint8_t *b2);
st_bpos p_next_pos(bparser *p);
void p_new_lit(bparser *p, int32_t r);
const char *p_end_lit(bparser *p);
void lb_append(bparser *p, const void *b, size_t n);
uint32_t p_param_token(bparser *p, int32_t r);
bool p_backquote_end(bparser *p);
bool p_stop_token(bparser *p);
st_bword *p_quoted_hdoc_word(bparser *p);
uint32_t test_unary_op(const char *val);
uint32_t test_binary_op(const char *val);
bool number_literal(const char *s, size_t n);
bool param_name_rune(int32_t r);
bool single_rune_param(int32_t r);

/* ---- parser (parse.c) ---- */
st_bpos new_pos(uint64_t offset, uint64_t line, uint64_t col);
st_bpos pos_add_col(st_bpos p, int n);
extern const st_bpos recovered_pos;
void p_pos_err(bparser *p, st_bpos pos, const char *fmt, ...) ST_PRINTF(3, 4);
void p_cur_err(bparser *p, const char *fmt, ...) ST_PRINTF(2, 3);
void p_check_lang_err(bparser *p, st_bpos pos, const char *langs, const char *feature);
const char *q_str(bparser *p, const char *s, size_t n);
const char *q_tok(bparser *p, uint32_t tok);
void p_do_heredocs(bparser *p);
bool p_got(bparser *p, uint32_t tok);
bool p_recover_error(bparser *p);
void p_follow_err(bparser *p, st_bpos pos, const char *left, const char *right);
void p_follow_err_exp(bparser *p, st_bpos pos, const char *left);
st_bpos p_matched(bparser *p, st_bpos lpos, uint32_t left, uint32_t right);
void p_matching_err(bparser *p, st_bpos lpos, uint32_t left, uint32_t right);
st_blit *p_lit(bparser *p, st_bpos pos, const char *val);
st_bword *p_word_one(bparser *p, st_bnode *part);
st_bword *p_get_word(bparser *p);
st_blit *p_get_lit(bparser *p);
st_bnode *p_either_index(bparser *p);
void p_post_nested(bparser *p, save_state s);
save_state p_pre_nested(bparser *p, uint32_t quote);
void *p_new(bparser *p, size_t size, st_bkind kind);
#define NEW(p, T, K) ((T *)p_new((p), sizeof(T), (K)))
void list_push(st_arena *a, st_blist *l, void *x);

/* ---- arithmetic (arith.c) ---- */
st_bnode *p_arithm_expr(bparser *p, bool compact);
st_bnode *p_follow_arithm(bparser *p, uint32_t ftok, st_bpos fpos);
void p_matched_arithm(bparser *p, st_bpos lpos, uint32_t left, uint32_t right);
void p_arithm_matching_err(bparser *p, st_bpos pos, uint32_t left, uint32_t right);
st_bpos p_arithm_end(bparser *p, uint32_t ltok, st_bpos lpos, save_state old);

/* utf8 (lex.c) */
int32_t go_decode_rune(const unsigned char *s, size_t n, int *w);

#endif
