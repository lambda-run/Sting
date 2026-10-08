/* nodes.c - Pos/End, walking and token names for the bash AST.
 * Port of mvdan.cc/sh/v3@v3.14.1/syntax/nodes.go, walk.go and token_string.go.
 */
#include <string.h>

#include "internal.h"

/* token_string.go:157 */
static const char tok_name[] =
	"illegalTokEOFNewlLitLitWordLitRedirrealTokenBoundary'\"`&&&||||&&|&!$$'$\"${$[$($(({[[[(((}]]])));;;;&;;&;|!~++--***==!=<=>=+=-=*=/=%=&=|=^=<<=>>=&&=||=^^=**=>>><<><&>&>|>>|<<<<-<<<&>&>|&>>&>>|<(=(>(+:+-:-?:?=:=%%%###:#:|:*^^^,,,@///.:-e-f-d-c-b-p-S-L-k-g-u-G-O-N-r-w-x-s-t-z-n-o-v-R=~-nt-ot-ef-eq-ne-le-ge-lt-gt?(*(+(@(!(";
static const uint16_t tok_index[] = {0, 10, 13, 17, 20, 27, 35, 52, 53, 54, 55, 56, 58, 60, 61, 63, 65, 67, 68, 70, 72, 74, 76, 78, 81, 82, 83, 85, 86, 88, 89, 90, 92, 93, 95, 96, 98, 100, 103, 105, 106, 107, 109, 111, 112, 114, 116, 118, 120, 122, 124, 126, 128, 130, 132, 134, 136, 138, 141, 144, 147, 150, 153, 156, 157, 159, 160, 162, 164, 166, 168, 171, 173, 176, 179, 181, 184, 187, 191, 193, 195, 197, 198, 200, 201, 203, 204, 206, 207, 209, 210, 212, 213, 215, 217, 219, 221, 222, 224, 225, 227, 228, 229, 231, 232, 233, 235, 237, 239, 241, 243, 245, 247, 249, 251, 253, 255, 257, 259, 261, 263, 265, 267, 269, 271, 273, 275, 277, 279, 281, 283, 286, 289, 292, 295, 298, 301, 304, 307, 310, 312, 314, 316, 318, 320};

const char *st_btok_string(st_btok t)
{
	static char names[ST_ARRAY_LEN(tok_index) - 1][12];
	if (t >= ST_ARRAY_LEN(tok_index) - 1)
		return "token(?)";
	if (!names[t][0] && t != 0) {
		memcpy(names[t], tok_name + tok_index[t], (size_t)(tok_index[t + 1] - tok_index[t]));
	} else if (t == 0 && !names[0][0]) {
		memcpy(names[0], "illegalTok", 10);
	}
	return names[t];
}

static const char *const kind_names[] = {
	[ST_B_FILE] = "File", [ST_B_COMMENT] = "Comment", [ST_B_STMT] = "Stmt",
	[ST_B_ASSIGN] = "Assign", [ST_B_REDIRECT] = "Redirect", [ST_B_CALLEXPR] = "CallExpr",
	[ST_B_IFCLAUSE] = "IfClause", [ST_B_WHILECLAUSE] = "WhileClause",
	[ST_B_FORCLAUSE] = "ForClause", [ST_B_CASECLAUSE] = "CaseClause", [ST_B_BLOCK] = "Block",
	[ST_B_SUBSHELL] = "Subshell", [ST_B_BINARYCMD] = "BinaryCmd", [ST_B_FUNCDECL] = "FuncDecl",
	[ST_B_ARITHMCMD] = "ArithmCmd", [ST_B_TESTCLAUSE] = "TestClause",
	[ST_B_DECLCLAUSE] = "DeclClause", [ST_B_LETCLAUSE] = "LetClause",
	[ST_B_TIMECLAUSE] = "TimeClause", [ST_B_COPROCCLAUSE] = "CoprocClause",
	[ST_B_WORDITER] = "WordIter", [ST_B_CSTYLELOOP] = "CStyleLoop", [ST_B_LIT] = "Lit",
	[ST_B_SGLQUOTED] = "SglQuoted", [ST_B_DBLQUOTED] = "DblQuoted", [ST_B_PARAMEXP] = "ParamExp",
	[ST_B_CMDSUBST] = "CmdSubst", [ST_B_ARITHMEXP] = "ArithmExp", [ST_B_PROCSUBST] = "ProcSubst",
	[ST_B_EXTGLOB] = "ExtGlob", [ST_B_WORD] = "Word", [ST_B_BINARYARITHM] = "BinaryArithm",
	[ST_B_UNARYARITHM] = "UnaryArithm", [ST_B_PARENARITHM] = "ParenArithm",
	[ST_B_BINARYTEST] = "BinaryTest", [ST_B_UNARYTEST] = "UnaryTest",
	[ST_B_PARENTEST] = "ParenTest", [ST_B_CASEITEM] = "CaseItem", [ST_B_ARRAYEXPR] = "ArrayExpr",
	[ST_B_ARRAYELEM] = "ArrayElem",
};

const char *st_bkind_name(st_bkind k) { return kind_names[k]; }

static bool pos_after(st_bpos p, st_bpos p2) { return st_bpos_valid(p) && p.offs > p2.offs; }

static st_bpos pos_max(st_bpos a, st_bpos b) { return pos_after(b, a) ? b : a; }

static st_bpos stmts_pos(const st_blist *stmts, const st_bcomments *last)
{
	if (stmts->n > 0) {
		const st_bstmt *s = (const st_bstmt *)stmts->v[0];
		st_bpos sp = s->position;
		if (s->comments.n > 0 && pos_after(sp, s->comments.v[0].hash))
			return s->comments.v[0].hash;
		return sp;
	}
	if (last->n > 0)
		return last->v[0].hash;
	return (st_bpos){0};
}

static st_bpos stmts_end(const st_blist *stmts, const st_bcomments *last)
{
	if (last->n > 0)
		return st_bnode_end(&last->v[last->n - 1].h);
	if (stmts->n > 0) {
		const st_bstmt *s = (const st_bstmt *)stmts->v[stmts->n - 1];
		st_bpos se = st_bnode_end(&s->h);
		if (s->comments.n > 0) {
			st_bpos ce = st_bnode_end(&s->comments.v[s->comments.n - 1].h);
			if (pos_after(ce, se))
				return ce;
		}
		return se;
	}
	return (st_bpos){0};
}

static st_bpos first_pos(const st_blist *l) { return l->n ? st_bnode_pos(l->v[0]) : (st_bpos){0}; }
static st_bpos last_end(const st_blist *l) { return l->n ? st_bnode_end(l->v[l->n - 1]) : (st_bpos){0}; }

st_bpos st_bnode_pos(const st_bnode *n)
{
	if (!n)
		return (st_bpos){0};
	switch ((st_bkind)n->kind) {
	case ST_B_FILE: {
		const st_bfile *f = (const st_bfile *)n;
		return stmts_pos(&f->stmts, &f->last);
	}
	case ST_B_COMMENT: return ((const st_bcomment *)n)->hash;
	case ST_B_STMT: return ((const st_bstmt *)n)->position;
	case ST_B_ASSIGN: {
		const st_bassign *a = (const st_bassign *)n;
		return a->name ? a->name->value_pos : st_bnode_pos((const st_bnode *)a->value);
	}
	case ST_B_REDIRECT: {
		const st_bredirect *r = (const st_bredirect *)n;
		return r->n ? r->n->value_pos : r->op_pos;
	}
	case ST_B_CALLEXPR: {
		const st_bcallexpr *c = (const st_bcallexpr *)n;
		return c->assigns.n ? st_bnode_pos(c->assigns.v[0]) : first_pos(&c->args);
	}
	case ST_B_IFCLAUSE: return ((const st_bifclause *)n)->position;
	case ST_B_WHILECLAUSE: return ((const st_bwhileclause *)n)->while_pos;
	case ST_B_FORCLAUSE: return ((const st_bforclause *)n)->for_pos;
	case ST_B_CASECLAUSE: return ((const st_bcaseclause *)n)->case_;
	case ST_B_BLOCK: return ((const st_bblock *)n)->lbrace;
	case ST_B_SUBSHELL: return ((const st_bsubshell *)n)->lparen;
	case ST_B_BINARYCMD: return st_bnode_pos((const st_bnode *)((const st_bbinarycmd *)n)->x);
	case ST_B_FUNCDECL: return ((const st_bfuncdecl *)n)->position;
	case ST_B_ARITHMCMD: return ((const st_barithmcmd *)n)->left;
	case ST_B_TESTCLAUSE: return ((const st_btestclause *)n)->left;
	case ST_B_DECLCLAUSE: return st_bnode_pos((const st_bnode *)((const st_bdeclclause *)n)->variant);
	case ST_B_LETCLAUSE: return ((const st_bletclause *)n)->let;
	case ST_B_TIMECLAUSE: return ((const st_btimeclause *)n)->time;
	case ST_B_COPROCCLAUSE: return ((const st_bcoprocclause *)n)->coproc;
	case ST_B_WORDITER: return st_bnode_pos((const st_bnode *)((const st_bworditer *)n)->name);
	case ST_B_CSTYLELOOP: return ((const st_bcstyleloop *)n)->lparen;
	case ST_B_LIT: return ((const st_blit *)n)->value_pos;
	case ST_B_SGLQUOTED: return ((const st_bsglquoted *)n)->left;
	case ST_B_DBLQUOTED: return ((const st_bdblquoted *)n)->left;
	case ST_B_PARAMEXP: {
		const st_bparamexp *p = (const st_bparamexp *)n;
		return st_bpos_valid(p->dollar) ? p->dollar : st_bnode_pos((const st_bnode *)p->param);
	}
	case ST_B_CMDSUBST: return ((const st_bcmdsubst *)n)->left;
	case ST_B_ARITHMEXP: return ((const st_barithmexp *)n)->left;
	case ST_B_PROCSUBST: return ((const st_bprocsubst *)n)->op_pos;
	case ST_B_EXTGLOB: return ((const st_bextglob *)n)->op_pos;
	case ST_B_WORD: return first_pos(&((const st_bword *)n)->parts);
	case ST_B_BINARYARITHM: return st_bnode_pos(((const st_bbinaryarithm *)n)->x);
	case ST_B_UNARYARITHM: {
		const st_bunaryarithm *u = (const st_bunaryarithm *)n;
		return u->post ? st_bnode_pos(u->x) : u->op_pos;
	}
	case ST_B_PARENARITHM: return ((const st_bparenarithm *)n)->lparen;
	case ST_B_BINARYTEST: return st_bnode_pos(((const st_bbinarytest *)n)->x);
	case ST_B_UNARYTEST: return ((const st_bunarytest *)n)->op_pos;
	case ST_B_PARENTEST: return ((const st_bparentest *)n)->lparen;
	case ST_B_CASEITEM: return first_pos(&((const st_bcaseitem *)n)->patterns);
	case ST_B_ARRAYEXPR: return ((const st_barrayexpr *)n)->lparen;
	case ST_B_ARRAYELEM: {
		const st_barrayelem *a = (const st_barrayelem *)n;
		return a->index ? st_bnode_pos(a->index) : st_bnode_pos((const st_bnode *)a->value);
	}
	}
	return (st_bpos){0};
}

st_bpos st_bnode_end(const st_bnode *n)
{
	if (!n)
		return (st_bpos){0};
	switch ((st_bkind)n->kind) {
	case ST_B_FILE: {
		const st_bfile *f = (const st_bfile *)n;
		return stmts_end(&f->stmts, &f->last);
	}
	case ST_B_COMMENT: {
		const st_bcomment *c = (const st_bcomment *)n;
		return pos_add_col(c->hash, 1 + (int)strlen(c->text));
	}
	case ST_B_STMT: {
		const st_bstmt *s = (const st_bstmt *)n;
		if (st_bpos_valid(s->semicolon)) {
			st_bpos end = pos_add_col(s->semicolon, 1);
			if (s->coprocess)
				end = pos_add_col(end, 1);
			return end;
		}
		st_bpos end = s->position;
		if (s->negated)
			end = pos_add_col(end, 1);
		if (s->cmd)
			end = st_bnode_end(s->cmd);
		if (s->redirs.n)
			end = pos_max(end, st_bnode_end(s->redirs.v[s->redirs.n - 1]));
		return end;
	}
	case ST_B_ASSIGN: {
		const st_bassign *a = (const st_bassign *)n;
		if (a->value)
			return st_bnode_end(&a->value->h);
		if (a->array)
			return st_bnode_end(&a->array->h);
		if (a->index)
			return pos_add_col(st_bnode_end(a->index), a->naked ? 1 : 2);
		if (a->naked)
			return st_bnode_end((const st_bnode *)a->name);
		return pos_add_col(st_bnode_end((const st_bnode *)a->name), 1);
	}
	case ST_B_REDIRECT: {
		const st_bredirect *r = (const st_bredirect *)n;
		return r->hdoc ? st_bnode_end(&r->hdoc->h) : st_bnode_end((const st_bnode *)r->word);
	}
	case ST_B_CALLEXPR: {
		const st_bcallexpr *c = (const st_bcallexpr *)n;
		return c->args.n == 0 ? last_end(&c->assigns) : last_end(&c->args);
	}
	case ST_B_IFCLAUSE: return pos_add_col(((const st_bifclause *)n)->fi_pos, 2);
	case ST_B_WHILECLAUSE: return pos_add_col(((const st_bwhileclause *)n)->done_pos, 4);
	case ST_B_FORCLAUSE: {
		const st_bforclause *f = (const st_bforclause *)n;
		return pos_add_col(f->done_pos, f->braces ? 1 : 4);
	}
	case ST_B_CASECLAUSE: return pos_add_col(((const st_bcaseclause *)n)->esac, 4);
	case ST_B_BLOCK: return pos_add_col(((const st_bblock *)n)->rbrace, 1);
	case ST_B_SUBSHELL: return pos_add_col(((const st_bsubshell *)n)->rparen, 1);
	case ST_B_BINARYCMD: return st_bnode_end((const st_bnode *)((const st_bbinarycmd *)n)->y);
	case ST_B_FUNCDECL: return st_bnode_end((const st_bnode *)((const st_bfuncdecl *)n)->body);
	case ST_B_ARITHMCMD: return pos_add_col(((const st_barithmcmd *)n)->right, 2);
	case ST_B_TESTCLAUSE: return pos_add_col(((const st_btestclause *)n)->right, 2);
	case ST_B_DECLCLAUSE: {
		const st_bdeclclause *d = (const st_bdeclclause *)n;
		return d->args.n ? last_end(&d->args) : st_bnode_end((const st_bnode *)d->variant);
	}
	case ST_B_LETCLAUSE: return last_end(&((const st_bletclause *)n)->exprs);
	case ST_B_TIMECLAUSE: {
		const st_btimeclause *t = (const st_btimeclause *)n;
		return t->stmt ? st_bnode_end(&t->stmt->h) : pos_add_col(t->time, 4);
	}
	case ST_B_COPROCCLAUSE: return st_bnode_end((const st_bnode *)((const st_bcoprocclause *)n)->stmt);
	case ST_B_WORDITER: {
		const st_bworditer *w = (const st_bworditer *)n;
		if (w->items.n)
			return last_end(&w->items);
		return pos_max(st_bnode_end((const st_bnode *)w->name), pos_add_col(w->in_pos, 2));
	}
	case ST_B_CSTYLELOOP: return pos_add_col(((const st_bcstyleloop *)n)->rparen, 2);
	case ST_B_LIT: return ((const st_blit *)n)->value_end;
	case ST_B_SGLQUOTED: return pos_add_col(((const st_bsglquoted *)n)->right, 1);
	case ST_B_DBLQUOTED: return pos_add_col(((const st_bdblquoted *)n)->right, 1);
	case ST_B_PARAMEXP: {
		const st_bparamexp *p = (const st_bparamexp *)n;
		if (!p->short_)
			return pos_add_col(p->rbrace, 1);
		if (p->index)
			return pos_add_col(st_bnode_end(p->index), 1);
		return st_bnode_end((const st_bnode *)p->param);
	}
	case ST_B_CMDSUBST: return pos_add_col(((const st_bcmdsubst *)n)->right, 1);
	case ST_B_ARITHMEXP: {
		const st_barithmexp *a = (const st_barithmexp *)n;
		return pos_add_col(a->right, a->bracket ? 1 : 2);
	}
	case ST_B_PROCSUBST: return pos_add_col(((const st_bprocsubst *)n)->rparen, 1);
	case ST_B_EXTGLOB:
		return pos_add_col(st_bnode_end((const st_bnode *)((const st_bextglob *)n)->pattern), 1);
	case ST_B_WORD: return last_end(&((const st_bword *)n)->parts);
	case ST_B_BINARYARITHM: return st_bnode_end(((const st_bbinaryarithm *)n)->y);
	case ST_B_UNARYARITHM: {
		const st_bunaryarithm *u = (const st_bunaryarithm *)n;
		return u->post ? pos_add_col(u->op_pos, 2) : st_bnode_end(u->x);
	}
	case ST_B_PARENARITHM: return pos_add_col(((const st_bparenarithm *)n)->rparen, 1);
	case ST_B_BINARYTEST: return st_bnode_end(((const st_bbinarytest *)n)->y);
	case ST_B_UNARYTEST: return st_bnode_end(((const st_bunarytest *)n)->x);
	case ST_B_PARENTEST: return pos_add_col(((const st_bparentest *)n)->rparen, 1);
	case ST_B_CASEITEM: {
		const st_bcaseitem *c = (const st_bcaseitem *)n;
		if (st_bpos_valid(c->op_pos))
			return pos_add_col(c->op_pos, (int)strlen(st_btok_string(c->op)));
		return stmts_end(&c->stmts, &c->last);
	}
	case ST_B_ARRAYEXPR: return pos_add_col(((const st_barrayexpr *)n)->rparen, 1);
	case ST_B_ARRAYELEM: {
		const st_barrayelem *a = (const st_barrayelem *)n;
		if (a->value)
			return st_bnode_end(&a->value->h);
		return pos_add_col(st_bnode_end(a->index), 2);
	}
	}
	return (st_bpos){0};
}

const char *st_bword_lit(st_arena *a, const st_bword *w)
{
	size_t len = 0;
	for (uint32_t i = 0; i < w->parts.n; i++) {
		if (w->parts.v[i]->kind != ST_B_LIT)
			return NULL;
		len += strlen(((const st_blit *)w->parts.v[i])->value);
	}
	char *s = st_arena_alloc(a, len + 1);
	char *o = s;
	for (uint32_t i = 0; i < w->parts.n; i++) {
		const char *v = ((const st_blit *)w->parts.v[i])->value;
		size_t n = strlen(v);
		memcpy(o, v, n);
		o += n;
	}
	*o = 0;
	return s;
}

/* ---- syntax.Walk order, walk.go ---- */

typedef bool (*walk_fn)(void *ud, const st_bnode *n);

static void walk_list(const st_blist *l, walk_fn fn, void *ud)
{
	for (uint32_t i = 0; i < l->n; i++)
		st_bash_walk(l->v[i], fn, ud);
}

static void walk_coms(const st_bcomments *l, walk_fn fn, void *ud)
{
	for (uint32_t i = 0; i < l->n; i++)
		st_bash_walk(&l->v[i].h, fn, ud);
}

/* comments before the node, the node's children, then deferred comments */
static uint32_t walk_leading(const st_bcomments *l, st_bpos limit, bool stmt, walk_fn fn, void *ud)
{
	uint32_t i = 0;
	for (; i < l->n; i++) {
		bool defer_it = stmt ? !pos_after(limit, l->v[i].hash) : pos_after(l->v[i].hash, limit);
		if (defer_it)
			break;
		st_bash_walk(&l->v[i].h, fn, ud);
	}
	return i;
}

void st_bash_walk(const st_bnode *n, walk_fn fn, void *ud)
{
	if (!n || !fn(ud, n))
		return;
	switch ((st_bkind)n->kind) {
	case ST_B_FILE: {
		const st_bfile *f = (const st_bfile *)n;
		walk_list(&f->stmts, fn, ud);
		walk_coms(&f->last, fn, ud);
		break;
	}
	case ST_B_STMT: {
		const st_bstmt *s = (const st_bstmt *)n;
		uint32_t d = walk_leading(&s->comments, st_bnode_end(n), true, fn, ud);
		st_bash_walk(s->cmd, fn, ud);
		walk_list(&s->redirs, fn, ud);
		if (d < s->comments.n)
			st_bash_walk(&s->comments.v[d].h, fn, ud);
		break;
	}
	case ST_B_ASSIGN: {
		const st_bassign *a = (const st_bassign *)n;
		st_bash_walk((const st_bnode *)a->name, fn, ud);
		st_bash_walk((const st_bnode *)a->value, fn, ud);
		st_bash_walk(a->index, fn, ud);
		st_bash_walk((const st_bnode *)a->array, fn, ud);
		break;
	}
	case ST_B_REDIRECT: {
		const st_bredirect *r = (const st_bredirect *)n;
		st_bash_walk((const st_bnode *)r->n, fn, ud);
		st_bash_walk((const st_bnode *)r->word, fn, ud);
		st_bash_walk((const st_bnode *)r->hdoc, fn, ud);
		break;
	}
	case ST_B_CALLEXPR: {
		const st_bcallexpr *c = (const st_bcallexpr *)n;
		walk_list(&c->assigns, fn, ud);
		walk_list(&c->args, fn, ud);
		break;
	}
	case ST_B_SUBSHELL: {
		const st_bsubshell *s = (const st_bsubshell *)n;
		walk_list(&s->stmts, fn, ud);
		walk_coms(&s->last, fn, ud);
		break;
	}
	case ST_B_BLOCK: {
		const st_bblock *b = (const st_bblock *)n;
		walk_list(&b->stmts, fn, ud);
		walk_coms(&b->last, fn, ud);
		break;
	}
	case ST_B_IFCLAUSE: {
		const st_bifclause *c = (const st_bifclause *)n;
		walk_list(&c->cond, fn, ud);
		walk_coms(&c->cond_last, fn, ud);
		walk_list(&c->then, fn, ud);
		walk_coms(&c->then_last, fn, ud);
		walk_coms(&c->last, fn, ud);
		st_bash_walk((const st_bnode *)c->else_, fn, ud);
		break;
	}
	case ST_B_WHILECLAUSE: {
		const st_bwhileclause *w = (const st_bwhileclause *)n;
		walk_list(&w->cond, fn, ud);
		walk_coms(&w->cond_last, fn, ud);
		walk_list(&w->do_, fn, ud);
		walk_coms(&w->do_last, fn, ud);
		break;
	}
	case ST_B_FORCLAUSE: {
		const st_bforclause *f = (const st_bforclause *)n;
		st_bash_walk(f->loop, fn, ud);
		walk_list(&f->do_, fn, ud);
		walk_coms(&f->do_last, fn, ud);
		break;
	}
	case ST_B_WORDITER: {
		const st_bworditer *w = (const st_bworditer *)n;
		st_bash_walk((const st_bnode *)w->name, fn, ud);
		walk_list(&w->items, fn, ud);
		break;
	}
	case ST_B_CSTYLELOOP: {
		const st_bcstyleloop *c = (const st_bcstyleloop *)n;
		st_bash_walk(c->init, fn, ud);
		st_bash_walk(c->cond, fn, ud);
		st_bash_walk(c->post, fn, ud);
		break;
	}
	case ST_B_BINARYCMD:
		st_bash_walk((const st_bnode *)((const st_bbinarycmd *)n)->x, fn, ud);
		st_bash_walk((const st_bnode *)((const st_bbinarycmd *)n)->y, fn, ud);
		break;
	case ST_B_FUNCDECL:
		st_bash_walk((const st_bnode *)((const st_bfuncdecl *)n)->name, fn, ud);
		st_bash_walk((const st_bnode *)((const st_bfuncdecl *)n)->body, fn, ud);
		break;
	case ST_B_WORD:
		walk_list(&((const st_bword *)n)->parts, fn, ud);
		break;
	case ST_B_DBLQUOTED:
		walk_list(&((const st_bdblquoted *)n)->parts, fn, ud);
		break;
	case ST_B_CMDSUBST:
		walk_list(&((const st_bcmdsubst *)n)->stmts, fn, ud);
		walk_coms(&((const st_bcmdsubst *)n)->last, fn, ud);
		break;
	case ST_B_PARAMEXP: {
		const st_bparamexp *p = (const st_bparamexp *)n;
		st_bash_walk((const st_bnode *)p->param, fn, ud);
		st_bash_walk(p->nested_param, fn, ud);
		st_bash_walk(p->index, fn, ud);
		st_bash_walk(p->slice.offset, fn, ud);
		st_bash_walk(p->slice.length, fn, ud);
		st_bash_walk((const st_bnode *)p->repl.orig, fn, ud);
		st_bash_walk((const st_bnode *)p->repl.with, fn, ud);
		st_bash_walk((const st_bnode *)p->exp.word, fn, ud);
		break;
	}
	case ST_B_ARITHMEXP: st_bash_walk(((const st_barithmexp *)n)->x, fn, ud); break;
	case ST_B_ARITHMCMD: st_bash_walk(((const st_barithmcmd *)n)->x, fn, ud); break;
	case ST_B_BINARYARITHM:
		st_bash_walk(((const st_bbinaryarithm *)n)->x, fn, ud);
		st_bash_walk(((const st_bbinaryarithm *)n)->y, fn, ud);
		break;
	case ST_B_BINARYTEST:
		st_bash_walk(((const st_bbinarytest *)n)->x, fn, ud);
		st_bash_walk(((const st_bbinarytest *)n)->y, fn, ud);
		break;
	case ST_B_UNARYARITHM: st_bash_walk(((const st_bunaryarithm *)n)->x, fn, ud); break;
	case ST_B_UNARYTEST: st_bash_walk(((const st_bunarytest *)n)->x, fn, ud); break;
	case ST_B_PARENARITHM: st_bash_walk(((const st_bparenarithm *)n)->x, fn, ud); break;
	case ST_B_PARENTEST: st_bash_walk(((const st_bparentest *)n)->x, fn, ud); break;
	case ST_B_CASECLAUSE: {
		const st_bcaseclause *c = (const st_bcaseclause *)n;
		st_bash_walk((const st_bnode *)c->word, fn, ud);
		walk_list(&c->items, fn, ud);
		walk_coms(&c->last, fn, ud);
		break;
	}
	case ST_B_CASEITEM: {
		const st_bcaseitem *c = (const st_bcaseitem *)n;
		uint32_t d = walk_leading(&c->comments, st_bnode_pos(n), false, fn, ud);
		walk_list(&c->patterns, fn, ud);
		walk_list(&c->stmts, fn, ud);
		walk_coms(&c->last, fn, ud);
		if (d < c->comments.n)
			st_bash_walk(&c->comments.v[d].h, fn, ud);
		break;
	}
	case ST_B_TESTCLAUSE: st_bash_walk(((const st_btestclause *)n)->x, fn, ud); break;
	case ST_B_DECLCLAUSE: walk_list(&((const st_bdeclclause *)n)->args, fn, ud); break;
	case ST_B_ARRAYEXPR:
		walk_list(&((const st_barrayexpr *)n)->elems, fn, ud);
		walk_coms(&((const st_barrayexpr *)n)->last, fn, ud);
		break;
	case ST_B_ARRAYELEM: {
		const st_barrayelem *a = (const st_barrayelem *)n;
		uint32_t d = walk_leading(&a->comments, st_bnode_pos(n), false, fn, ud);
		st_bash_walk(a->index, fn, ud);
		st_bash_walk((const st_bnode *)a->value, fn, ud);
		if (d < a->comments.n)
			st_bash_walk(&a->comments.v[d].h, fn, ud);
		break;
	}
	case ST_B_EXTGLOB: st_bash_walk((const st_bnode *)((const st_bextglob *)n)->pattern, fn, ud); break;
	case ST_B_PROCSUBST:
		walk_list(&((const st_bprocsubst *)n)->stmts, fn, ud);
		walk_coms(&((const st_bprocsubst *)n)->last, fn, ud);
		break;
	case ST_B_TIMECLAUSE: st_bash_walk((const st_bnode *)((const st_btimeclause *)n)->stmt, fn, ud); break;
	case ST_B_COPROCCLAUSE:
		st_bash_walk((const st_bnode *)((const st_bcoprocclause *)n)->name, fn, ud);
		st_bash_walk((const st_bnode *)((const st_bcoprocclause *)n)->stmt, fn, ud);
		break;
	case ST_B_LETCLAUSE: walk_list(&((const st_bletclause *)n)->exprs, fn, ud); break;
	case ST_B_COMMENT: case ST_B_LIT: case ST_B_SGLQUOTED:
		break;
	}
	fn(ud, NULL);
}
