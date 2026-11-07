/* Fault-test the production parser's diagnostic formatter, not a copied
 * formatter. Other parser/lexer/AST code is linked normally. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned format_calls, fail_call;
static int change_second;
static int diagnostic_vsnprintf(char *out, size_t n, const char *fmt, va_list ap)
{
	format_calls++;
	if (format_calls == fail_call) return -1;
	int result = vsnprintf(out, n, fmt, ap);
	return change_second && format_calls == 2 ? result-1 : result;
}
#undef vsnprintf
#define vsnprintf diagnostic_vsnprintf
#include "../src/bash/parse.c"
#undef vsnprintf

static unsigned failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static bparser parser(st_arena *arena, st_bash_err *err)
{
	return (bparser){.a = arena, .err = err, .pos = {17, (2u<<14)|3}, .tok = _EOF, .open_nodes = 1, .bs_len = 9};
}
static void check_state(bparser *p, st_bpos pos)
{
	CHECK(p->err->failed && !p->err->lang_error && p->err->incomplete);
	CHECK(p->err->pos.offs == pos.offs && p->err->pos.linecol == pos.linecol);
	CHECK(p->bsp == 10 && p->r == RUNE_EOF && p->w == 1 && p->tok == _EOF);
	st_bash_err before; memcpy(&before, p->err, sizeof before);
	unsigned calls = format_calls;
	p_pos_err(p, (st_bpos){0}, "must not replace %s", "first error");
	p_cur_err(p, "must not replace %u", 2u);
	CHECK(!memcmp(&before, p->err, sizeof before) && format_calls == calls);
}

static void lengths(void)
{
	size_t sizes[] = {0, 1, 1023, 1024, 1025, 4096, 16384};
	for (unsigned current = 0; current < 2; current++) for (size_t i = 0; i < ST_ARRAY_LEN(sizes); i++) {
		st_arena *arena = st_arena_new(4096); st_bash_err err = {0}; bparser p = parser(arena, &err);
		st_bpos pos = current ? p.pos : (st_bpos){23, (4u<<14)|5};
		size_t n = sizes[i]; char *input = malloc(n+1); memset(input, 'x', n); input[n] = 0;
		format_calls = fail_call = 0; change_second = 0;
		if (current) p_cur_err(&p, "%s", input); else p_pos_err(&p, pos, "%s", input);
		CHECK(err.text && strlen(err.text) == n && !memcmp(err.text, input, n));
		CHECK(format_calls == (n >= 1024 ? 2u : 1u));
		memset(input, 'z', n); free(input);
		CHECK(strlen(err.text) == n && (!n || err.text[0] == 'x'));
		check_state(&p, pos); st_arena_free(arena);
	}
}

static void faults(void)
{
	char large[4097]; memset(large, 'q', sizeof large-1); large[sizeof large-1] = 0;
	for (unsigned current = 0; current < 2; current++) for (unsigned fault = 0; fault < 4; fault++) {
		st_arena *arena = st_arena_new(4096); st_bash_err err = {0}; bparser p = parser(arena, &err);
		st_bpos pos = current ? p.pos : (st_bpos){23, (4u<<14)|5};
		format_calls = 0; fail_call = fault < 2 ? fault+1 : 0; change_second = fault == 2;
		if (fault == 3) {
			/* Drop the printf attribute only for intentional invalid-configuration
			 * tests; do not suppress warnings on any production declaration. */
			if (current) { void (*call)(bparser *, const char *, ...) = p_cur_err; call(&p, NULL); }
			else { void (*call)(bparser *, st_bpos, const char *, ...) = p_pos_err; call(&p, pos, NULL); }
		} else if (current) p_cur_err(&p, "%s", large); else p_pos_err(&p, pos, "%s", large);
		CHECK(err.text && !strcmp(err.text, fault == 3 ? "missing parser diagnostic format" : "failed to format parser diagnostic"));
		CHECK(format_calls == (fault == 3 ? 0u : fault == 0 ? 1u : 2u));
		check_state(&p, pos); st_arena_free(arena);
	}
}

static void copied_varargs(void)
{
	char text[4097]; memset(text, 'v', sizeof text-1); text[sizeof text-1] = 0;
	char expected[4200]; snprintf(expected, sizeof expected, "[%s]:%u/%s", text, 1234567u, "tail");
	for (unsigned current = 0; current < 2; current++) {
		st_arena *arena = st_arena_new(4096); st_bash_err err = {0}; bparser p = parser(arena, &err);
		format_calls = fail_call = 0; change_second = 0;
		if (current) p_cur_err(&p, "[%s]:%u/%s", text, 1234567u, "tail");
		else p_pos_err(&p, p.pos, "[%s]:%u/%s", text, 1234567u, "tail");
		CHECK(err.text && !strcmp(err.text, expected) && format_calls == 2);
		check_state(&p, p.pos); st_arena_free(arena);
	}
}

int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "--record")) {
		st_buf src = {0}, out = {0}; char block[4096]; size_t n;
		while ((n = fread(block, 1, sizeof block, stdin))) {
			if (src.n+n > (1u<<20)) { st_buf_free(&src); return 2; }
			st_buf_put(&src, block, n);
		}
		if (ferror(stdin)) { st_buf_free(&src); return 2; }
		st_buf_putc(&out, '{'); st_bash_record(&out, src.p ? src.p : "", src.n, true); st_buf_putc(&out, '}');
		int result = fwrite(out.p, 1, out.n, stdout) != out.n || fflush(stdout);
		st_buf_free(&src); st_buf_free(&out); return result;
	}
	if (argc != 1) return 2;
	lengths(); faults(); copied_varargs();
	if (!failures) puts("bash_diagnostics: ok (boundaries, long/current diagnostics, varargs, format failures, null format and first-error ownership)");
	return failures ? 1 : 0;
}
