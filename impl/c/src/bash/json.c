/* json.c - typedjson encoding of the bash AST and `sting ast`.
 * Reproduces mvdan.cc/sh/v3@v3.14.1/syntax/typedjson/json.go Encode with
 * EncodeOptions{} byte for byte: per struct "Type" (root and interface-held
 * nodes only), "Pos", "End" (Node types, valid positions only), then every
 * non-zero field in Go declaration order (nodes.go); operators as strings.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "cmd.h"
#include "internal.h"
#include "sting/json.h"

typedef struct {
	st_buf *b;
	bool first;
} obj;

static void key(obj *o, const char *k)
{
	if (!o->first)
		st_buf_putc(o->b, ',');
	o->first = false;
	st_buf_putc(o->b, '"');
	st_buf_puts(o->b, k);
	st_buf_puts(o->b, "\":");
}

static char *put_u(char *o, unsigned v)
{
	char t[10];
	int n = 0;
	do
		t[n++] = (char)('0' + v % 10);
	while ((v /= 10));
	while (n)
		*o++ = t[--n];
	return o;
}

static void put_pos(st_buf *b, st_bpos p)
{
	char tmp[64], *o = tmp;
	memcpy(o, "{\"Offset\":", 10);
	o = put_u(o + 10, st_bpos_offset(p));
	memcpy(o, ",\"Line\":", 8);
	o = put_u(o + 8, st_bpos_line(p));
	memcpy(o, ",\"Col\":", 7);
	o = put_u(o + 7, st_bpos_col(p));
	*o++ = '}';
	st_buf_put(b, tmp, (size_t)(o - tmp));
}

static void f_pos(obj *o, const char *k, st_bpos p)
{
	if (!st_bpos_valid(p))
		return;
	key(o, k);
	put_pos(o->b, p);
}

static void f_bool(obj *o, const char *k, bool v)
{
	if (!v)
		return;
	key(o, k);
	st_buf_puts(o->b, "true");
}

static void f_str(obj *o, const char *k, const char *s)
{
	if (!s || !*s)
		return;
	key(o, k);
	st_json_put_str(o->b, s, strlen(s));
}

static void f_tok(obj *o, const char *k, st_btok t)
{
	if (!t)
		return;
	key(o, k);
	st_json_put_cstr(o->b, st_btok_string(t));
}

static void enc(st_buf *b, const st_bnode *n, bool typed);

static void f_node(obj *o, const char *k, const st_bnode *n, bool typed)
{
	if (!n)
		return;
	key(o, k);
	enc(o->b, n, typed);
}

static void f_list(obj *o, const char *k, const st_blist *l, bool typed)
{
	if (!l->n)
		return;
	key(o, k);
	st_buf_putc(o->b, '[');
	for (uint32_t i = 0; i < l->n; i++) {
		if (i)
			st_buf_putc(o->b, ',');
		if (l->v[i])
			enc(o->b, l->v[i], typed);
		else
			st_buf_puts(o->b, "null");
	}
	st_buf_putc(o->b, ']');
}

static void f_coms(obj *o, const char *k, const st_bcomments *l)
{
	if (!l->n)
		return;
	key(o, k);
	st_buf_putc(o->b, '[');
	for (uint32_t i = 0; i < l->n; i++) {
		if (i)
			st_buf_putc(o->b, ',');
		enc(o->b, &l->v[i].h, false);
	}
	st_buf_putc(o->b, ']');
}

#define N(x) ((const st_bnode *)(x))

static void enc(st_buf *b, const st_bnode *n, bool typed)
{
	obj o = {b, true};
	st_buf_putc(b, '{');
	if (typed) {
		key(&o, "Type");
		st_json_put_cstr(b, st_bkind_name(n->kind));
	}
	f_pos(&o, "Pos", st_bnode_pos(n));
	f_pos(&o, "End", st_bnode_end(n));
	switch ((st_bkind)n->kind) {
	case ST_B_FILE: {
		const st_bfile *f = (const st_bfile *)n;
		f_str(&o, "Name", f->name);
		f_list(&o, "Stmts", &f->stmts, false);
		f_coms(&o, "Last", &f->last);
		break;
	}
	case ST_B_COMMENT: {
		const st_bcomment *c = (const st_bcomment *)n;
		f_pos(&o, "Hash", c->hash);
		f_str(&o, "Text", c->text);
		break;
	}
	case ST_B_STMT: {
		const st_bstmt *s = (const st_bstmt *)n;
		f_coms(&o, "Comments", &s->comments);
		f_node(&o, "Cmd", s->cmd, true);
		f_pos(&o, "Position", s->position);
		f_pos(&o, "Semicolon", s->semicolon);
		f_bool(&o, "Negated", s->negated);
		f_bool(&o, "Background", s->background);
		f_bool(&o, "Coprocess", s->coprocess);
		f_list(&o, "Redirs", &s->redirs, false);
		break;
	}
	case ST_B_ASSIGN: {
		const st_bassign *a = (const st_bassign *)n;
		f_bool(&o, "Append", a->append);
		f_bool(&o, "Naked", a->naked);
		f_node(&o, "Name", N(a->name), false);
		f_node(&o, "Index", a->index, true);
		f_node(&o, "Value", N(a->value), false);
		f_node(&o, "Array", N(a->array), false);
		break;
	}
	case ST_B_REDIRECT: {
		const st_bredirect *r = (const st_bredirect *)n;
		f_pos(&o, "OpPos", r->op_pos);
		f_tok(&o, "Op", r->op);
		f_node(&o, "N", N(r->n), false);
		f_node(&o, "Word", N(r->word), false);
		f_node(&o, "Hdoc", N(r->hdoc), false);
		break;
	}
	case ST_B_CALLEXPR: {
		const st_bcallexpr *c = (const st_bcallexpr *)n;
		f_list(&o, "Assigns", &c->assigns, false);
		f_list(&o, "Args", &c->args, false);
		break;
	}
	case ST_B_SUBSHELL: {
		const st_bsubshell *s = (const st_bsubshell *)n;
		f_pos(&o, "Lparen", s->lparen);
		f_pos(&o, "Rparen", s->rparen);
		f_list(&o, "Stmts", &s->stmts, false);
		f_coms(&o, "Last", &s->last);
		break;
	}
	case ST_B_BLOCK: {
		const st_bblock *s = (const st_bblock *)n;
		f_pos(&o, "Lbrace", s->lbrace);
		f_pos(&o, "Rbrace", s->rbrace);
		f_list(&o, "Stmts", &s->stmts, false);
		f_coms(&o, "Last", &s->last);
		break;
	}
	case ST_B_IFCLAUSE: {
		const st_bifclause *c = (const st_bifclause *)n;
		f_pos(&o, "Position", c->position);
		f_pos(&o, "ThenPos", c->then_pos);
		f_pos(&o, "FiPos", c->fi_pos);
		f_list(&o, "Cond", &c->cond, false);
		f_coms(&o, "CondLast", &c->cond_last);
		f_list(&o, "Then", &c->then, false);
		f_coms(&o, "ThenLast", &c->then_last);
		f_node(&o, "Else", N(c->else_), false);
		f_coms(&o, "Last", &c->last);
		break;
	}
	case ST_B_WHILECLAUSE: {
		const st_bwhileclause *w = (const st_bwhileclause *)n;
		f_pos(&o, "WhilePos", w->while_pos);
		f_pos(&o, "DoPos", w->do_pos);
		f_pos(&o, "DonePos", w->done_pos);
		f_bool(&o, "Until", w->until);
		f_list(&o, "Cond", &w->cond, false);
		f_coms(&o, "CondLast", &w->cond_last);
		f_list(&o, "Do", &w->do_, false);
		f_coms(&o, "DoLast", &w->do_last);
		break;
	}
	case ST_B_FORCLAUSE: {
		const st_bforclause *f = (const st_bforclause *)n;
		f_pos(&o, "ForPos", f->for_pos);
		f_pos(&o, "DoPos", f->do_pos);
		f_pos(&o, "DonePos", f->done_pos);
		f_bool(&o, "Select", f->select);
		f_bool(&o, "Braces", f->braces);
		f_node(&o, "Loop", f->loop, true);
		f_list(&o, "Do", &f->do_, false);
		f_coms(&o, "DoLast", &f->do_last);
		break;
	}
	case ST_B_WORDITER: {
		const st_bworditer *w = (const st_bworditer *)n;
		f_node(&o, "Name", N(w->name), false);
		f_pos(&o, "InPos", w->in_pos);
		f_list(&o, "Items", &w->items, false);
		break;
	}
	case ST_B_CSTYLELOOP: {
		const st_bcstyleloop *c = (const st_bcstyleloop *)n;
		f_pos(&o, "Lparen", c->lparen);
		f_pos(&o, "Rparen", c->rparen);
		f_node(&o, "Init", c->init, true);
		f_node(&o, "Cond", c->cond, true);
		f_node(&o, "Post", c->post, true);
		break;
	}
	case ST_B_BINARYCMD: {
		const st_bbinarycmd *c = (const st_bbinarycmd *)n;
		f_pos(&o, "OpPos", c->op_pos);
		f_tok(&o, "Op", c->op);
		f_node(&o, "X", N(c->x), false);
		f_node(&o, "Y", N(c->y), false);
		break;
	}
	case ST_B_FUNCDECL: {
		const st_bfuncdecl *f = (const st_bfuncdecl *)n;
		f_pos(&o, "Position", f->position);
		f_bool(&o, "RsrvWord", f->rsrv_word);
		f_bool(&o, "Parens", f->parens);
		f_node(&o, "Name", N(f->name), false);
		f_node(&o, "Body", N(f->body), false);
		break;
	}
	case ST_B_WORD:
		f_list(&o, "Parts", &((const st_bword *)n)->parts, true);
		break;
	case ST_B_LIT: {
		const st_blit *l = (const st_blit *)n;
		f_pos(&o, "ValuePos", l->value_pos);
		f_pos(&o, "ValueEnd", l->value_end);
		f_str(&o, "Value", l->value);
		break;
	}
	case ST_B_SGLQUOTED: {
		const st_bsglquoted *q = (const st_bsglquoted *)n;
		f_pos(&o, "Left", q->left);
		f_pos(&o, "Right", q->right);
		f_bool(&o, "Dollar", q->dollar);
		f_str(&o, "Value", q->value);
		break;
	}
	case ST_B_DBLQUOTED: {
		const st_bdblquoted *q = (const st_bdblquoted *)n;
		f_pos(&o, "Left", q->left);
		f_pos(&o, "Right", q->right);
		f_bool(&o, "Dollar", q->dollar);
		f_list(&o, "Parts", &q->parts, true);
		break;
	}
	case ST_B_CMDSUBST: {
		const st_bcmdsubst *c = (const st_bcmdsubst *)n;
		f_pos(&o, "Left", c->left);
		f_pos(&o, "Right", c->right);
		f_list(&o, "Stmts", &c->stmts, false);
		f_coms(&o, "Last", &c->last);
		f_bool(&o, "Backquotes", c->backquotes);
		f_bool(&o, "TempFile", c->temp_file);
		f_bool(&o, "ReplyVar", c->reply_var);
		break;
	}
	case ST_B_PARAMEXP: {
		const st_bparamexp *p = (const st_bparamexp *)n;
		f_pos(&o, "Dollar", p->dollar);
		f_pos(&o, "Rbrace", p->rbrace);
		f_bool(&o, "Short", p->short_);
		f_bool(&o, "Excl", p->excl);
		f_bool(&o, "Length", p->length);
		f_node(&o, "Param", N(p->param), false);
		f_node(&o, "NestedParam", p->nested_param, true);
		f_node(&o, "Index", p->index, true);
		if (p->slice.set) {
			key(&o, "Slice");
			obj s = {b, true};
			st_buf_putc(b, '{');
			f_node(&s, "Offset", p->slice.offset, true);
			f_node(&s, "Length", p->slice.length, true);
			st_buf_putc(b, '}');
		}
		if (p->repl.set) {
			key(&o, "Repl");
			obj s = {b, true};
			st_buf_putc(b, '{');
			f_bool(&s, "All", p->repl.all);
			f_node(&s, "Orig", N(p->repl.orig), false);
			f_node(&s, "With", N(p->repl.with), false);
			st_buf_putc(b, '}');
		}
		f_tok(&o, "Names", p->names);
		if (p->exp.set) {
			key(&o, "Exp");
			obj s = {b, true};
			st_buf_putc(b, '{');
			f_tok(&s, "Op", p->exp.op);
			f_node(&s, "Word", N(p->exp.word), false);
			st_buf_putc(b, '}');
		}
		break;
	}
	case ST_B_ARITHMEXP: {
		const st_barithmexp *a = (const st_barithmexp *)n;
		f_pos(&o, "Left", a->left);
		f_pos(&o, "Right", a->right);
		f_bool(&o, "Bracket", a->bracket);
		f_node(&o, "X", a->x, true);
		break;
	}
	case ST_B_ARITHMCMD: {
		const st_barithmcmd *a = (const st_barithmcmd *)n;
		f_pos(&o, "Left", a->left);
		f_pos(&o, "Right", a->right);
		f_node(&o, "X", a->x, true);
		break;
	}
	case ST_B_BINARYARITHM: {
		const st_bbinaryarithm *a = (const st_bbinaryarithm *)n;
		f_pos(&o, "OpPos", a->op_pos);
		f_tok(&o, "Op", a->op);
		f_node(&o, "X", a->x, true);
		f_node(&o, "Y", a->y, true);
		break;
	}
	case ST_B_UNARYARITHM: {
		const st_bunaryarithm *a = (const st_bunaryarithm *)n;
		f_pos(&o, "OpPos", a->op_pos);
		f_tok(&o, "Op", a->op);
		f_bool(&o, "Post", a->post);
		f_node(&o, "X", a->x, true);
		break;
	}
	case ST_B_PARENARITHM: {
		const st_bparenarithm *a = (const st_bparenarithm *)n;
		f_pos(&o, "Lparen", a->lparen);
		f_pos(&o, "Rparen", a->rparen);
		f_node(&o, "X", a->x, true);
		break;
	}
	case ST_B_CASECLAUSE: {
		const st_bcaseclause *c = (const st_bcaseclause *)n;
		f_pos(&o, "Case", c->case_);
		f_pos(&o, "In", c->in);
		f_pos(&o, "Esac", c->esac);
		f_node(&o, "Word", N(c->word), false);
		f_list(&o, "Items", &c->items, false);
		f_coms(&o, "Last", &c->last);
		break;
	}
	case ST_B_CASEITEM: {
		const st_bcaseitem *c = (const st_bcaseitem *)n;
		f_tok(&o, "Op", c->op);
		f_pos(&o, "OpPos", c->op_pos);
		f_coms(&o, "Comments", &c->comments);
		f_list(&o, "Patterns", &c->patterns, false);
		f_list(&o, "Stmts", &c->stmts, false);
		f_coms(&o, "Last", &c->last);
		break;
	}
	case ST_B_TESTCLAUSE: {
		const st_btestclause *t = (const st_btestclause *)n;
		f_pos(&o, "Left", t->left);
		f_pos(&o, "Right", t->right);
		f_node(&o, "X", t->x, true);
		break;
	}
	case ST_B_BINARYTEST: {
		const st_bbinarytest *t = (const st_bbinarytest *)n;
		f_pos(&o, "OpPos", t->op_pos);
		f_tok(&o, "Op", t->op);
		f_node(&o, "X", t->x, true);
		f_node(&o, "Y", t->y, true);
		break;
	}
	case ST_B_UNARYTEST: {
		const st_bunarytest *t = (const st_bunarytest *)n;
		f_pos(&o, "OpPos", t->op_pos);
		f_tok(&o, "Op", t->op);
		f_node(&o, "X", t->x, true);
		break;
	}
	case ST_B_PARENTEST: {
		const st_bparentest *t = (const st_bparentest *)n;
		f_pos(&o, "Lparen", t->lparen);
		f_pos(&o, "Rparen", t->rparen);
		f_node(&o, "X", t->x, true);
		break;
	}
	case ST_B_DECLCLAUSE: {
		const st_bdeclclause *d = (const st_bdeclclause *)n;
		f_node(&o, "Variant", N(d->variant), false);
		f_list(&o, "Args", &d->args, false);
		break;
	}
	case ST_B_ARRAYEXPR: {
		const st_barrayexpr *a = (const st_barrayexpr *)n;
		f_pos(&o, "Lparen", a->lparen);
		f_pos(&o, "Rparen", a->rparen);
		f_list(&o, "Elems", &a->elems, false);
		f_coms(&o, "Last", &a->last);
		break;
	}
	case ST_B_ARRAYELEM: {
		const st_barrayelem *a = (const st_barrayelem *)n;
		f_node(&o, "Index", a->index, true);
		f_node(&o, "Value", N(a->value), false);
		f_coms(&o, "Comments", &a->comments);
		break;
	}
	case ST_B_EXTGLOB: {
		const st_bextglob *e = (const st_bextglob *)n;
		f_pos(&o, "OpPos", e->op_pos);
		f_tok(&o, "Op", e->op);
		f_node(&o, "Pattern", N(e->pattern), false);
		break;
	}
	case ST_B_PROCSUBST: {
		const st_bprocsubst *s = (const st_bprocsubst *)n;
		f_pos(&o, "OpPos", s->op_pos);
		f_pos(&o, "Rparen", s->rparen);
		f_tok(&o, "Op", s->op);
		f_list(&o, "Stmts", &s->stmts, false);
		f_coms(&o, "Last", &s->last);
		break;
	}
	case ST_B_TIMECLAUSE: {
		const st_btimeclause *t = (const st_btimeclause *)n;
		f_pos(&o, "Time", t->time);
		f_bool(&o, "PosixFormat", t->posix_format);
		f_node(&o, "Stmt", N(t->stmt), false);
		break;
	}
	case ST_B_COPROCCLAUSE: {
		const st_bcoprocclause *c = (const st_bcoprocclause *)n;
		f_pos(&o, "Coproc", c->coproc);
		f_node(&o, "Name", N(c->name), false);
		f_node(&o, "Stmt", N(c->stmt), false);
		break;
	}
	case ST_B_LETCLAUSE: {
		const st_bletclause *l = (const st_bletclause *)n;
		f_pos(&o, "Let", l->let);
		f_list(&o, "Exprs", &l->exprs, true);
		break;
	}
	}
	st_buf_putc(b, '}');
}

void st_bash_json(st_buf *out, const st_bnode *n) { enc(out, n, true); }

/* Error fields of an `sting ast` / corpus record: "incomplete","line","col","msg". */
static void put_err_fields(st_buf *b, const st_bash_err *e)
{
	st_buf_printf(b, "\"incomplete\":%s,\"line\":%u,\"col\":%u,\"msg\":", e->incomplete ? "true" : "false",
		      st_bpos_line(e->pos), st_bpos_col(e->pos));
	st_json_put_cstr(b, e->text);
}

/* The record of spec/vectors/bash/README.md without "src". */
void st_bash_record(st_buf *b, const char *src, size_t n, bool with_recover)
{
	st_arena *a = st_arena_new(1 << 16);
	st_bash_opts opts = {.keep_comments = true};
	st_bash_err e;
	st_bfile *f = st_bash_parse(a, src, n, &opts, &e);
	if (!e.failed) {
		st_buf_puts(b, "\"ok\":true,\"ast\":");
		st_bash_json(b, &f->h);
	} else {
		st_buf_puts(b, "\"ok\":false,");
		put_err_fields(b, &e);
		if (with_recover) {
			st_bash_opts ro = {.keep_comments = true, .recover_max = 16};
			st_bash_err re;
			st_bfile *rf = st_bash_parse(a, src, n, &ro, &re);
			st_buf_puts(b, ",\"recovered\":");
			st_bash_json(b, &rf->h);
			st_buf_puts(b, ",\"recovered_error\":");
			if (re.failed) {
				st_buf_putc(b, '{');
				put_err_fields(b, &re);
				st_buf_putc(b, '}');
			} else {
				st_buf_puts(b, "null");
			}
		}
	}
	st_arena_free(a);
}

/* `sting ast [--recover] [file|-]` */
int cmd_ast(int argc, char **argv)
{
	bool rec = false;
	const char *path = NULL;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--recover") && !rec && !path)
			rec = true;
		else if (!path)
			path = argv[i];
		else {
			fprintf(stderr, "usage: sting ast [--recover] [file|-]\n");
			return 2;
		}
	}
	FILE *in = stdin;
	if (path && strcmp(path, "-")) {
		in = fopen(path, "rb");
		if (!in) {
			fprintf(stderr, "sting ast: %s: %s\n", path, strerror(errno));
			return 2;
		}
	}
	st_buf src = {0};
	char chunk[65536];
	size_t got;
	while ((got = fread(chunk, 1, sizeof chunk, in)) > 0)
		st_buf_put(&src, chunk, got);
	bool rerr = ferror(in);
	if (in != stdin)
		fclose(in);
	if (rerr) {
		fprintf(stderr, "sting ast: read error\n");
		st_buf_free(&src);
		return 2;
	}
	st_buf out = {0};
	st_buf_putc(&out, '{');
	st_bash_record(&out, src.p ? src.p : "", src.n, rec);
	st_buf_puts(&out, "}\n");
	bool ok = !strncmp(out.p, "{\"ok\":true", 10);
	fwrite(out.p, 1, out.n, stdout);
	st_buf_free(&out);
	st_buf_free(&src);
	return ok ? 0 : 1;
}
