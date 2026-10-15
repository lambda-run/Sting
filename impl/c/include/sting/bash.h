/* bash.h - C17 port of the mvdan.cc/sh/v3 v3.14.1 syntax parser, Bash variant.
 *
 * Every node type and field that the Bash variant can produce mirrors
 * syntax/nodes.go; positions (offset/line/col) are bit-identical to Go's
 * syntax.Pos, errors carry the same text, Incomplete flag and position, and
 * RecoverErrors(n) recovers the same mandatory tokens. Zsh/mksh/bats-only
 * fields (ParamExp.Flags, FuncDecl.Names, TestDecl, FlagsArithm, BraceExp...)
 * are absent: the Bash parser never sets them on a successful parse.
 * All nodes live in the st_arena passed to st_bash_parse.
 */
#ifndef STING_BASH_H
#define STING_BASH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sting/base.h"

/* syntax.Pos: offs, then line<<14|col (nodes.go "lineBitSize = 18"). */
typedef struct {
	uint32_t offs, linecol;
} st_bpos;

#define ST_BPOS_OFFSET_MAX (UINT32_MAX - 11)
#define ST_BPOS_RECOVERED_OFFS (UINT32_MAX - 10)

static inline bool st_bpos_valid(st_bpos p) { return p.offs <= ST_BPOS_OFFSET_MAX && p.linecol != 0; }
static inline bool st_bpos_recovered(st_bpos p) { return p.offs == ST_BPOS_RECOVERED_OFFS && p.linecol == 0; }
static inline unsigned st_bpos_offset(st_bpos p) { return p.offs > ST_BPOS_OFFSET_MAX ? 0 : p.offs; }
static inline unsigned st_bpos_line(st_bpos p) { return p.linecol >> 14; }
static inline unsigned st_bpos_col(st_bpos p) { return p.linecol & ((1u << 14) - 1); }

typedef enum {
	ST_B_FILE = 1, ST_B_COMMENT, ST_B_STMT, ST_B_ASSIGN, ST_B_REDIRECT,
	/* Command */
	ST_B_CALLEXPR, ST_B_IFCLAUSE, ST_B_WHILECLAUSE, ST_B_FORCLAUSE, ST_B_CASECLAUSE,
	ST_B_BLOCK, ST_B_SUBSHELL, ST_B_BINARYCMD, ST_B_FUNCDECL, ST_B_ARITHMCMD,
	ST_B_TESTCLAUSE, ST_B_DECLCLAUSE, ST_B_LETCLAUSE, ST_B_TIMECLAUSE, ST_B_COPROCCLAUSE,
	/* Loop */
	ST_B_WORDITER, ST_B_CSTYLELOOP,
	/* WordPart */
	ST_B_LIT, ST_B_SGLQUOTED, ST_B_DBLQUOTED, ST_B_PARAMEXP, ST_B_CMDSUBST,
	ST_B_ARITHMEXP, ST_B_PROCSUBST, ST_B_EXTGLOB,
	/* ArithmExpr / TestExpr (Word is both) */
	ST_B_WORD, ST_B_BINARYARITHM, ST_B_UNARYARITHM, ST_B_PARENARITHM,
	ST_B_BINARYTEST, ST_B_UNARYTEST, ST_B_PARENTEST,
	/* others */
	ST_B_CASEITEM, ST_B_ARRAYEXPR, ST_B_ARRAYELEM
} st_bkind;

typedef struct st_bnode {
	uint8_t kind; /* st_bkind */
} st_bnode;

/* Slices of node pointers and of comments (value semantics: the parser
 * never shares backing arrays between two lists). */
typedef struct {
	st_bnode **v;
	uint32_t n, cap;
} st_blist;

typedef struct {
	st_bnode h;
	st_bpos hash;
	const char *text;
} st_bcomment;

typedef struct {
	st_bcomment *v;
	uint32_t n, cap;
} st_bcomments;

/* Operators keep mvdan's token numbering (tokens.go); st_btok_string()
 * returns the same text as Go's token.String(). 0 = unset. */
typedef uint32_t st_btok;
const char *st_btok_string(st_btok t);

typedef struct { st_bnode h; st_bpos value_pos, value_end; const char *value; } st_blit;
typedef struct { st_bnode h; st_blist parts; } st_bword; /* parts: WordPart */

typedef struct {
	st_bnode h;
	const char *name; /* "" when unnamed */
	st_blist stmts;   /* st_bstmt */
	st_bcomments last;
} st_bfile;

typedef struct st_bstmt {
	st_bnode h;
	st_bcomments comments;
	st_bnode *cmd;
	st_bpos position, semicolon;
	bool negated, background, coprocess;
	st_blist redirs; /* st_bredirect */
} st_bstmt;

typedef struct st_barrayexpr st_barrayexpr;

typedef struct {
	st_bnode h;
	bool append, naked;
	st_blit *name;
	st_bnode *index; /* ArithmExpr */
	st_bword *value;
	st_barrayexpr *array;
} st_bassign;

typedef struct {
	st_bnode h;
	st_bpos op_pos;
	st_btok op;
	st_blit *n;
	st_bword *word, *hdoc;
} st_bredirect;

typedef struct { st_bnode h; st_blist assigns, args; } st_bcallexpr;
typedef struct { st_bnode h; st_bpos lparen, rparen; st_blist stmts; st_bcomments last; } st_bsubshell;
typedef struct { st_bnode h; st_bpos lbrace, rbrace; st_blist stmts; st_bcomments last; } st_bblock;

typedef struct st_bifclause {
	st_bnode h;
	st_bpos position, then_pos, fi_pos;
	st_blist cond; st_bcomments cond_last;
	st_blist then; st_bcomments then_last;
	struct st_bifclause *else_;
	st_bcomments last;
} st_bifclause;

typedef struct {
	st_bnode h;
	st_bpos while_pos, do_pos, done_pos;
	bool until;
	st_blist cond; st_bcomments cond_last;
	st_blist do_; st_bcomments do_last;
} st_bwhileclause;

typedef struct {
	st_bnode h;
	st_bpos for_pos, do_pos, done_pos;
	bool select, braces;
	st_bnode *loop;
	st_blist do_; st_bcomments do_last;
} st_bforclause;

typedef struct { st_bnode h; st_blit *name; st_bpos in_pos; st_blist items; } st_bworditer;
typedef struct { st_bnode h; st_bpos lparen, rparen; st_bnode *init, *cond, *post; } st_bcstyleloop;
typedef struct { st_bnode h; st_bpos op_pos; st_btok op; st_bstmt *x, *y; } st_bbinarycmd;

typedef struct {
	st_bnode h;
	st_bpos position;
	bool rsrv_word, parens;
	st_blit *name;
	st_bstmt *body;
} st_bfuncdecl;

typedef struct { st_bnode h; st_bpos left, right; bool dollar; const char *value; } st_bsglquoted;
typedef struct { st_bnode h; st_bpos left, right; bool dollar; st_blist parts; } st_bdblquoted;

typedef struct {
	st_bnode h;
	st_bpos left, right;
	st_blist stmts; st_bcomments last;
	bool backquotes, temp_file, reply_var;
} st_bcmdsubst;

typedef struct {
	st_bnode h;
	st_bpos dollar, rbrace;
	bool short_, excl, length;
	st_blit *param;
	st_bnode *nested_param; /* WordPart */
	st_bnode *index;        /* ArithmExpr */
	struct { bool set; st_bnode *offset, *length; } slice;
	struct { bool set, all; st_bword *orig, *with; } repl;
	st_btok names;
	struct { bool set; st_btok op; st_bword *word; } exp;
} st_bparamexp;

typedef struct { st_bnode h; st_bpos left, right; bool bracket; st_bnode *x; } st_barithmexp;
typedef struct { st_bnode h; st_bpos left, right; st_bnode *x; } st_barithmcmd;
typedef struct { st_bnode h; st_bpos op_pos; st_btok op; st_bnode *x, *y; } st_bbinaryarithm;
typedef struct { st_bnode h; st_bpos op_pos; st_btok op; bool post; st_bnode *x; } st_bunaryarithm;
typedef struct { st_bnode h; st_bpos lparen, rparen; st_bnode *x; } st_bparenarithm;

typedef struct {
	st_bnode h;
	st_bpos case_, in, esac;
	st_bword *word;
	st_blist items; /* st_bcaseitem */
	st_bcomments last;
} st_bcaseclause;

typedef struct {
	st_bnode h;
	st_btok op;
	st_bpos op_pos;
	st_bcomments comments;
	st_blist patterns;
	st_blist stmts; st_bcomments last;
} st_bcaseitem;

typedef struct { st_bnode h; st_bpos left, right; st_bnode *x; } st_btestclause;
typedef struct { st_bnode h; st_bpos op_pos; st_btok op; st_bnode *x, *y; } st_bbinarytest;
typedef struct { st_bnode h; st_bpos op_pos; st_btok op; st_bnode *x; } st_bunarytest;
typedef struct { st_bnode h; st_bpos lparen, rparen; st_bnode *x; } st_bparentest;
typedef struct { st_bnode h; st_blit *variant; st_blist args; } st_bdeclclause;

struct st_barrayexpr { st_bnode h; st_bpos lparen, rparen; st_blist elems; st_bcomments last; };
typedef struct { st_bnode h; st_bnode *index; st_bword *value; st_bcomments comments; } st_barrayelem;

typedef struct { st_bnode h; st_bpos op_pos; st_btok op; st_blit *pattern; } st_bextglob;
typedef struct { st_bnode h; st_bpos op_pos, rparen; st_btok op; st_blist stmts; st_bcomments last; } st_bprocsubst;
typedef struct { st_bnode h; st_bpos time; bool posix_format; st_bstmt *stmt; } st_btimeclause;
typedef struct { st_bnode h; st_bpos coproc; st_bword *name; st_bstmt *stmt; } st_bcoprocclause;
typedef struct { st_bnode h; st_bpos let; st_blist exprs; } st_bletclause;

/* ---- parsing ---- */
typedef struct {
	int recover_max;    /* RecoverErrors(n); 0 = off */
	bool keep_comments; /* KeepComments(true) */
} st_bash_opts;

typedef struct {
	bool failed;
	bool incomplete;    /* ParseError.Incomplete */
	bool lang_error;    /* a LangError rather than a ParseError */
	st_bpos pos;
	const char *text;   /* message without the "line:col: " prefix (arena) */
} st_bash_err;

/* Parse src as Bash. Always returns the (possibly partial) file, like Go's
 * Parser.Parse; err->failed reports the first error. */
st_bfile *st_bash_parse(st_arena *a, const char *src, size_t n, const st_bash_opts *opts, st_bash_err *err);

/* Node.Pos() / Node.End(); tolerate NULL children (returns a zero Pos). */
st_bpos st_bnode_pos(const st_bnode *n);
st_bpos st_bnode_end(const st_bnode *n);
const char *st_bkind_name(st_bkind k);

/* syntax.Walk: fn(node) in source order (comments included); when it
 * returns true the children are walked and then fn(NULL) is called. */
void st_bash_walk(const st_bnode *n, bool (*fn)(void *ud, const st_bnode *n), void *ud);

/* Word.Lit(): the concatenated value when every part is a Lit, else NULL. */
const char *st_bword_lit(st_arena *a, const st_bword *w);

/* typedjson.Encode (no indent) of a node, without the trailing newline. */
void st_bash_json(st_buf *out, const st_bnode *n);
/* Body (without braces) of an `sting ast` record for src: "ok", then "ast"
 * or the error fields and, with with_recover, "recovered"/"recovered_error". */
void st_bash_record(st_buf *out, const char *src, size_t n, bool with_recover);

bool st_bash_valid_name(const char *s);

/* Glob matching for classify's glob_matches (bash rules, nullglob and
 * dotglob off) over an abstract file system. Paths are relative to the
 * file system's cwd unless absolute; "" is the cwd. */
typedef struct {
	void *ud;
	/* calls each(arg, name) for every entry of dir; stops when it returns false */
	void (*names)(void *ud, const char *dir, bool (*each)(void *arg, const char *name), void *arg);
	void (*stat)(void *ud, const char *path, bool *exists, bool *is_dir);
} st_glob_fs;

bool st_glob_matches(const st_glob_fs *fs, const char *pattern);

#endif
