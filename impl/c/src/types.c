/* types.c - wire codec for include/sting/types.h (spec/protocol.md section 1).
 *
 * Every payload struct is described once by a field table (wire name, type,
 * omitempty, offset); encode, decode, deep copy all walk the same tables, so
 * the declaration order in the table is the wire order. The tables mirror the
 * json tags of types/types.go on the go branch.
 */
#include "sting/types.h"

#include <stdatomic.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

#include "sting/json.h"

const char *const st_kind_names[ST_KIND__COUNT] = {
	[ST_KIND_HELLO] = "hello",
	[ST_KIND_WELCOME] = "welcome",
	[ST_KIND_MEMBER] = "member",
	[ST_KIND_SESSION] = "session.state",
	[ST_KIND_INPUT] = "input",
	[ST_KIND_ROUTE] = "route",
	[ST_KIND_SHELL_RUN] = "shell.run",
	[ST_KIND_SHELL_START] = "shell.start",
	[ST_KIND_PTY_INPUT] = "pty.in",
	[ST_KIND_PTY_OUTPUT] = "pty.out",
	[ST_KIND_RESIZE] = "pty.resize",
	[ST_KIND_SHELL_DONE] = "shell.done",
	[ST_KIND_ASK] = "agent.ask",
	[ST_KIND_SPAWN] = "agent.spawn",
	[ST_KIND_AGENT_STATE] = "agent.state",
	[ST_KIND_DELTA] = "llm.delta",
	[ST_KIND_TOOL_CALL] = "llm.tool",
	[ST_KIND_TOOL_RESULT] = "tool.result",
	[ST_KIND_DONE] = "llm.done",
	[ST_KIND_OP_STATE] = "op.state",
	[ST_KIND_TOKEN_RATE] = "tokens",
	[ST_KIND_JUDGE_REQ] = "judge.req",
	[ST_KIND_VERDICT] = "judge.verdict",
	[ST_KIND_DIFF] = "sandbox.diff",
	[ST_KIND_CHANGES] = "sandbox.changes",
	[ST_KIND_APPLY] = "sandbox.apply",
	[ST_KIND_APPLIED] = "sandbox.applied",
	[ST_KIND_HOOK_FIRE] = "hook.fire",
	[ST_KIND_HOOK_STACK] = "hook.stack",
	[ST_KIND_CONTROL] = "control",
	[ST_KIND_ERROR] = "error",
	[ST_KIND_NOTICE] = "notice",
};

int st_kind_parse(const char *s, size_t n, st_kind *out)
{
	for (int k = 0; k < ST_KIND__COUNT; k++)
		if (strlen(st_kind_names[k]) == n && !memcmp(st_kind_names[k], s, n)) {
			*out = (st_kind)k;
			return 0;
		}
	st_seterr("types: unknown kind \"%.*s\"", (int)(n > 64 ? 64 : n), s);
	return -1;
}

/* Go types.NewID: 16 hex digits of a strictly increasing Unix-ns clock,
 * then 8 hex digits of randomness. */
void st_new_id(char out[ST_ID_LEN + 1])
{
	static _Atomic int64_t last;
	int64_t t = st_now_ns();
	int64_t prev = atomic_load(&last);
	int64_t now;
	do {
		now = t <= prev ? prev + 1 : t;
	} while (!atomic_compare_exchange_weak(&last, &prev, now));
	uint8_t rnd[4];
	size_t got = 0;
	while (got < sizeof rnd) {
		ssize_t r = getrandom(rnd + got, sizeof rnd - got, 0);
		if (r < 0)
			st_die("st_new_id: getrandom failed");
		got += (size_t)r;
	}
	static const char digits[] = "0123456789abcdef";
	uint64_t u = (uint64_t)now;
	for (int i = 15; i >= 0; i--) {
		out[i] = digits[u & 15];
		u >>= 4;
	}
	for (int i = 0; i < 4; i++) {
		out[16 + 2 * i] = digits[rnd[i] >> 4];
		out[17 + 2 * i] = digits[rnd[i] & 15];
	}
	out[ST_ID_LEN] = '\0';
}

/* ---- field tables ---- */

enum ftype { F_STR, F_BYTES, F_RAW, F_BOOL, F_INT, F_UINT, F_U16, F_OBJ, F_OPT_OBJ, F_ARR, F_STRS };

typedef struct desc desc;
typedef struct {
	const char *name;
	enum ftype type;
	bool omit;
	size_t off;
	size_t noff; /* F_ARR/F_STRS: count offset; F_OPT_OBJ: bool presence offset */
	const desc *sub;
} field;
struct desc {
	size_t size;
	size_t nf;
	const field *f;
};

#define FS(T, m, nm, om) {nm, F_STR, om, offsetof(T, m), 0, NULL}
#define FB(T, m, nm) {nm, F_BYTES, false, offsetof(T, m), 0, NULL}
#define FR(T, m, nm, om) {nm, F_RAW, om, offsetof(T, m), 0, NULL}
#define FBOOL(T, m, nm, om) {nm, F_BOOL, om, offsetof(T, m), 0, NULL}
#define FI(T, m, nm, om) {nm, F_INT, om, offsetof(T, m), 0, NULL}
#define FU(T, m, nm, om) {nm, F_UINT, om, offsetof(T, m), 0, NULL}
#define F16(T, m, nm) {nm, F_U16, false, offsetof(T, m), 0, NULL}
#define FO(T, m, nm, sub) {nm, F_OBJ, false, offsetof(T, m), 0, &sub}
#define FOPT(T, m, present, nm, sub) {nm, F_OPT_OBJ, true, offsetof(T, m), offsetof(T, present), &sub}
#define FA(T, m, cnt, nm, om, sub) {nm, F_ARR, om, offsetof(T, m), offsetof(T, cnt), &sub}
#define FSS(T, m, cnt, nm, om) {nm, F_STRS, om, offsetof(T, m), offsetof(T, cnt), NULL}
#define DESC(name, T, ...)                                                          \
	static const field name##_f[] = {__VA_ARGS__};                              \
	static const desc name = {sizeof(T), ST_ARRAY_LEN(name##_f), name##_f}

DESC(d_address, st_address, FS(st_address, actor, "actor", false), FU(st_address, inc, "inc", true));
DESC(d_member, st_member, FS(st_member, principal, "principal", false),
     FS(st_member, client, "client", false));
DESC(d_hello, st_hello, FS(st_hello, principal, "principal", false), FS(st_hello, client, "client", false),
     FS(st_hello, version, "version", false), FS(st_hello, token, "token", true));
DESC(d_welcome, st_welcome, FS(st_welcome, session, "session", false), FS(st_welcome, cwd, "cwd", false),
     FA(st_welcome, members, n_members, "members", false, d_member),
     FS(st_welcome, principal, "principal", false));
DESC(d_member_event, st_member_event, FO(st_member_event, member, "member", d_member),
     FBOOL(st_member_event, joined, "joined", false));
DESC(d_session_state, st_session_state, FS(st_session_state, model, "model", false),
     FS(st_session_state, cwd, "cwd", false), FS(st_session_state, path, "path", false),
     FSS(st_session_state, functions, n_functions, "functions", true),
     FSS(st_session_state, aliases, n_aliases, "aliases", true));
DESC(d_input, st_input, FS(st_input, text, "text", false), FS(st_input, force, "force", true));
DESC(d_routed, st_routed, FS(st_routed, text, "text", false), FS(st_routed, route, "route", false),
     FS(st_routed, reason, "reason", false), FS(st_routed, detail, "detail", true),
     FSS(st_routed, commands, n_commands, "commands", true));
DESC(d_shell_run, st_shell_run_body, FS(st_shell_run_body, cmd, "cmd", false));
DESC(d_shell_start, st_shell_start_body, FS(st_shell_start_body, cmd, "cmd", false));
DESC(d_pty_input, st_pty_input, FB(st_pty_input, data, "data"));
DESC(d_pty_output, st_pty_output, FB(st_pty_output, data, "data"));
DESC(d_resize, st_resize, F16(st_resize, rows, "rows"), F16(st_resize, cols, "cols"));
DESC(d_shell_done, st_shell_done, FI(st_shell_done, status, "status", false),
     FS(st_shell_done, cwd, "cwd", false));
DESC(d_ask, st_ask, FS(st_ask, text, "text", false), FS(st_ask, agent, "agent", true),
     FS(st_ask, model, "model", true));
DESC(d_spawn, st_spawn, FI(st_spawn, count, "count", false), FS(st_spawn, task, "task", false),
     FS(st_spawn, model, "model", true));
DESC(d_agent_state, st_agent_state, FS(st_agent_state, agent, "agent", false),
     FS(st_agent_state, state, "state", false), FS(st_agent_state, detail, "detail", true));
DESC(d_delta, st_delta, FS(st_delta, channel, "channel", false), FS(st_delta, text, "text", false));
DESC(d_tool_call, st_tool_call, FS(st_tool_call, call_id, "call_id", false),
     FS(st_tool_call, name, "name", false), FR(st_tool_call, args, "args", false));
DESC(d_tool_result, st_tool_result, FS(st_tool_result, call_id, "call_id", false),
     FS(st_tool_result, name, "name", false), FS(st_tool_result, status, "status", false),
     FS(st_tool_result, output, "output", false), FBOOL(st_tool_result, truncated, "truncated", true));
DESC(d_usage, st_usage, FI(st_usage, input_tokens, "input_tokens", false),
     FI(st_usage, output_tokens, "output_tokens", false),
     FI(st_usage, cache_read_tokens, "cache_read_tokens", true),
     FI(st_usage, cache_write_tokens, "cache_write_tokens", true));
DESC(d_upstream_attempts, st_upstream_attempts,
     FI(st_upstream_attempts, generation, "generation", false),
     FI(st_upstream_attempts, transport, "transport", false),
     FI(st_upstream_attempts, control, "control", false),
     FI(st_upstream_attempts, failed, "failed", false));
DESC(d_done, st_done, FS(st_done, model, "model", false), FS(st_done, stop, "stop", false),
     FO(st_done, usage, "usage", d_usage),
     FOPT(st_done, upstream_attempts, has_upstream_attempts, "upstream_attempts", d_upstream_attempts));
DESC(d_op_update, st_op_update, FS(st_op_update, state, "state", false),
     FS(st_op_update, detail, "detail", true));
DESC(d_token_rate, st_token_rate, FI(st_token_rate, window_ms, "window_ms", false),
     FI(st_token_rate, in_milli_ps, "in_milli_ps", false), FI(st_token_rate, out_milli_ps, "out_milli_ps", false),
     FI(st_token_rate, total_in, "total_in", false), FI(st_token_rate, total_out, "total_out", false),
     FI(st_token_rate, active_calls, "active_calls", false));
DESC(d_criterion, st_criterion, FS(st_criterion, id, "id", false),
     FS(st_criterion, requirement, "requirement", false), FS(st_criterion, evidence, "evidence", false),
     FBOOL(st_criterion, mandatory, "mandatory", false));
DESC(d_rubric, st_rubric, FS(st_rubric, name, "name", false),
     FA(st_rubric, criteria, n_criteria, "criteria", false, d_criterion));
DESC(d_judge_request, st_judge_request, FO(st_judge_request, rubric, "rubric", d_rubric),
     FS(st_judge_request, task, "task", false), FS(st_judge_request, evidence, "evidence", false));
DESC(d_criterion_result, st_criterion_result, FS(st_criterion_result, id, "id", false),
     FS(st_criterion_result, result, "result", false), FS(st_criterion_result, evidence, "evidence", false));
DESC(d_verdict, st_verdict, FS(st_verdict, rubric, "rubric", false), FBOOL(st_verdict, pass, "pass", false),
     FA(st_verdict, criteria, n_criteria, "criteria", false, d_criterion_result),
     FS(st_verdict, model, "model", true));
DESC(d_change, st_change, FS(st_change, path, "path", false), FS(st_change, op, "op", false),
     FI(st_change, size, "size", true), FBOOL(st_change, ignored, "ignored", true));
DESC(d_diff_request, st_diff_request, FS(st_diff_request, agent, "agent", false));
DESC(d_changes, st_changes, FS(st_changes, agent, "agent", false),
     FA(st_changes, entries, n_entries, "entries", false, d_change));
DESC(d_apply, st_apply, FS(st_apply, agent, "agent", false), FSS(st_apply, paths, n_paths, "paths", true),
     FS(st_apply, dest, "dest", true));
DESC(d_applied, st_applied, FS(st_applied, agent, "agent", false), FI(st_applied, count, "count", false),
     FS(st_applied, dest, "dest", false));
DESC(d_hook_fire, st_hook_fire, FI(st_hook_fire, slot, "slot", false), FS(st_hook_fire, trigger, "trigger", false),
     FS(st_hook_fire, action, "action", false));
DESC(d_hook_stack, st_hook_stack, FI(st_hook_stack, slot, "slot", false),
     FSS(st_hook_stack, actions, n_actions, "actions", false));
DESC(d_control, st_control, FS(st_control, action, "action", false), FS(st_control, target, "target", true));
DESC(d_error, st_error, FS(st_error, code, "code", false), FS(st_error, message, "message", false),
     FBOOL(st_error, retryable, "retryable", true),
     FOPT(st_error, upstream_attempts, has_upstream_attempts, "upstream_attempts", d_upstream_attempts));
DESC(d_notice, st_notice, FS(st_notice, text, "text", false));

static const desc *const body_desc[ST_KIND__COUNT] = {
	[ST_KIND_HELLO] = &d_hello,
	[ST_KIND_WELCOME] = &d_welcome,
	[ST_KIND_MEMBER] = &d_member_event,
	[ST_KIND_SESSION] = &d_session_state,
	[ST_KIND_INPUT] = &d_input,
	[ST_KIND_ROUTE] = &d_routed,
	[ST_KIND_SHELL_RUN] = &d_shell_run,
	[ST_KIND_SHELL_START] = &d_shell_start,
	[ST_KIND_PTY_INPUT] = &d_pty_input,
	[ST_KIND_PTY_OUTPUT] = &d_pty_output,
	[ST_KIND_RESIZE] = &d_resize,
	[ST_KIND_SHELL_DONE] = &d_shell_done,
	[ST_KIND_ASK] = &d_ask,
	[ST_KIND_SPAWN] = &d_spawn,
	[ST_KIND_AGENT_STATE] = &d_agent_state,
	[ST_KIND_DELTA] = &d_delta,
	[ST_KIND_TOOL_CALL] = &d_tool_call,
	[ST_KIND_TOOL_RESULT] = &d_tool_result,
	[ST_KIND_DONE] = &d_done,
	[ST_KIND_OP_STATE] = &d_op_update,
	[ST_KIND_TOKEN_RATE] = &d_token_rate,
	[ST_KIND_JUDGE_REQ] = &d_judge_request,
	[ST_KIND_VERDICT] = &d_verdict,
	[ST_KIND_DIFF] = &d_diff_request,
	[ST_KIND_CHANGES] = &d_changes,
	[ST_KIND_APPLY] = &d_apply,
	[ST_KIND_APPLIED] = &d_applied,
	[ST_KIND_HOOK_FIRE] = &d_hook_fire,
	[ST_KIND_HOOK_STACK] = &d_hook_stack,
	[ST_KIND_CONTROL] = &d_control,
	[ST_KIND_ERROR] = &d_error,
	[ST_KIND_NOTICE] = &d_notice,
};

#define AT(base, off, T) ((T *)((char *)(base) + (off)))
#define CAT(base, off, T) ((const T *)((const char *)(base) + (off)))

/* ---- encode ---- */

static void enc_struct(st_buf *b, const desc *d, const void *p);

static bool is_zero(const field *f, const void *p)
{
	switch (f->type) {
	case F_STR:
	case F_RAW: return CAT(p, f->off, st_str)->n == 0;
	case F_BYTES: return CAT(p, f->off, st_bytes)->n == 0;
	case F_BOOL: return !*CAT(p, f->off, bool);
	case F_INT: return *CAT(p, f->off, int64_t) == 0;
	case F_UINT: return *CAT(p, f->off, uint64_t) == 0;
	case F_U16: return *CAT(p, f->off, uint16_t) == 0;
	case F_ARR:
	case F_STRS: return *CAT(p, f->noff, size_t) == 0;
	case F_OBJ: return false;
	case F_OPT_OBJ: return !*CAT(p, f->noff, bool);
	}
	return false;
}

static void enc_field(st_buf *b, const field *f, const void *p)
{
	switch (f->type) {
	case F_STR: {
		const st_str *s = CAT(p, f->off, st_str);
		st_json_put_str(b, s->p, s->n);
		return;
	}
	case F_RAW: {
		const st_str *s = CAT(p, f->off, st_str);
		if (s->n)
			st_json_compact(b, s->p, s->n);
		else
			st_buf_put(b, "null", 4);
		return;
	}
	case F_BYTES: {
		const st_bytes *v = CAT(p, f->off, st_bytes);
		if (v->p)
			st_json_put_b64(b, v->p, v->n);
		else
			st_buf_put(b, "null", 4);
		return;
	}
	case F_BOOL: st_buf_puts(b, *CAT(p, f->off, bool) ? "true" : "false"); return;
	case F_INT: st_json_put_int(b, *CAT(p, f->off, int64_t)); return;
	case F_UINT: st_json_put_uint(b, *CAT(p, f->off, uint64_t)); return;
	case F_U16: st_json_put_uint(b, *CAT(p, f->off, uint16_t)); return;
	case F_OBJ:
	case F_OPT_OBJ: enc_struct(b, f->sub, CAT(p, f->off, char)); return;
	case F_ARR:
	case F_STRS: {
		const void *arr = *CAT(p, f->off, void *const);
		size_t n = *CAT(p, f->noff, size_t);
		if (!arr) {
			st_buf_put(b, "null", 4);
			return;
		}
		st_buf_putc(b, '[');
		for (size_t i = 0; i < n; i++) {
			if (i)
				st_buf_putc(b, ',');
			if (f->type == F_STRS) {
				const st_str *s = (const st_str *)arr + i;
				st_json_put_str(b, s->p, s->n);
			} else {
				enc_struct(b, f->sub, (const char *)arr + i * f->sub->size);
			}
		}
		st_buf_putc(b, ']');
		return;
	}
	}
}

static void enc_struct(st_buf *b, const desc *d, const void *p)
{
	st_buf_putc(b, '{');
	bool first = true;
	for (size_t i = 0; i < d->nf; i++) {
		const field *f = &d->f[i];
		if (f->omit && is_zero(f, p))
			continue;
		if (!first)
			st_buf_putc(b, ',');
		first = false;
		st_buf_putc(b, '"');
		st_buf_puts(b, f->name);
		st_buf_put(b, "\":", 2);
		enc_field(b, f, p);
	}
	st_buf_putc(b, '}');
}

static void enc_key(st_buf *b, const char *k)
{
	st_buf_put(b, ",\"", 2);
	st_buf_puts(b, k);
	st_buf_put(b, "\":", 2);
}

int st_envelope_encode(const st_envelope *env, st_buf *out)
{
	if ((unsigned)env->kind >= ST_KIND__COUNT) {
		st_seterr("types: envelope has invalid kind %d", (int)env->kind);
		return -1;
	}
	size_t start = out->n;
	st_buf_put(out, "{\"id\":", 6);
	st_json_put_str(out, env->id.p, env->id.n);
	if (env->op.n) {
		enc_key(out, "op");
		st_json_put_str(out, env->op.p, env->op.n);
	}
	if (env->cause.n) {
		enc_key(out, "cause");
		st_json_put_str(out, env->cause.p, env->cause.n);
	}
	enc_key(out, "from");
	enc_struct(out, &d_address, &env->from);
	enc_key(out, "to");
	enc_struct(out, &d_address, &env->to);
	if (env->principal.n) {
		enc_key(out, "principal");
		st_json_put_str(out, env->principal.p, env->principal.n);
	}
	enc_key(out, "time");
	st_json_put_int(out, env->time);
	enc_key(out, "kind");
	st_json_put_cstr(out, st_kind_names[env->kind]);
	enc_key(out, "body");
	enc_struct(out, body_desc[env->kind], &env->body);
	st_buf_put(out, "}\n", 2);
	if (out->n - start > ST_MAX_LINE) {
		size_t n = out->n - start;
		out->n = start;
		out->p[start] = '\0';
		st_seterr("types: encoded envelope is %zu bytes, limit %u", n, ST_MAX_LINE);
		return -1;
	}
	return 0;
}

/* ---- decode ---- */

static int dec_struct(st_arena *a, const desc *d, const st_json *v, void *p, const char *ctx);

static int type_err(const char *ctx, const char *name, const char *want)
{
	st_seterr("types: %s.%s: expected %s", ctx, name, want);
	return -1;
}

static void dup_str(st_arena *a, st_str *dst, const char *s, size_t n)
{
	dst->p = st_arena_strndup(a, s, n);
	dst->n = n;
}

static int dec_field(st_arena *a, const field *f, const st_json *v, void *p, const char *ctx)
{
	if (v->type == ST_JSON_NULL)
		return 0; /* encoding/json: null leaves the zero value */
	switch (f->type) {
	case F_STR:
		if (v->type != ST_JSON_STRING)
			return type_err(ctx, f->name, "string");
		dup_str(a, AT(p, f->off, st_str), v->s, v->n);
		return 0;
	case F_RAW: {
		st_buf tmp = {0};
		st_json_compact(&tmp, v->raw, v->raw_n);
		dup_str(a, AT(p, f->off, st_str), tmp.p, tmp.n);
		st_buf_free(&tmp);
		return 0;
	}
	case F_BYTES: {
		if (v->type != ST_JSON_STRING)
			return type_err(ctx, f->name, "base64 string");
		st_bytes *bv = AT(p, f->off, st_bytes);
		bv->p = st_arena_alloc(a, st_b64_decoded_max(v->n) + 1);
		long n = st_b64_decode(v->s, v->n, bv->p);
		if (n < 0) {
			st_seterr("types: %s.%s: invalid base64", ctx, f->name);
			return -1;
		}
		bv->n = (size_t)n;
		return 0;
	}
	case F_BOOL:
		if (v->type != ST_JSON_TRUE && v->type != ST_JSON_FALSE)
			return type_err(ctx, f->name, "bool");
		*AT(p, f->off, bool) = v->type == ST_JSON_TRUE;
		return 0;
	case F_INT:
		if (v->type != ST_JSON_NUMBER || !v->is_int)
			return type_err(ctx, f->name, "int64");
		*AT(p, f->off, int64_t) = v->i;
		return 0;
	case F_U16:
		if (v->type != ST_JSON_NUMBER || !v->is_int || v->i < 0 || v->i > 65535)
			return type_err(ctx, f->name, "uint16");
		*AT(p, f->off, uint16_t) = (uint16_t)v->i;
		return 0;
	case F_UINT: {
		if (v->type != ST_JSON_NUMBER || v->s[0] == '-' || strpbrk(v->s, ".eE"))
			return type_err(ctx, f->name, "uint64");
		uint64_t u = 0;
		for (const char *t = v->s; *t; t++) {
			unsigned dg = (unsigned)(*t - '0');
			if (u > (UINT64_MAX - dg) / 10)
				return type_err(ctx, f->name, "uint64");
			u = u * 10 + dg;
		}
		*AT(p, f->off, uint64_t) = u;
		return 0;
	}
	case F_OBJ: return dec_struct(a, f->sub, v, AT(p, f->off, char), f->name);
	case F_OPT_OBJ:
		if (dec_struct(a, f->sub, v, AT(p, f->off, char), f->name) < 0) return -1;
		*AT(p, f->noff, bool) = true;
		return 0;
	case F_ARR:
	case F_STRS: {
		if (v->type != ST_JSON_ARRAY)
			return type_err(ctx, f->name, "array");
		size_t esz = f->type == F_STRS ? sizeof(st_str) : f->sub->size;
		char *arr = st_arena_alloc(a, v->n * esz);
		size_t i = 0;
		for (const st_json *c = v->child; c; c = c->next, i++) {
			if (f->type == F_ARR) {
				if (dec_struct(a, f->sub, c, arr + i * esz, f->name) < 0)
					return -1;
			} else if (c->type == ST_JSON_STRING) {
				dup_str(a, (st_str *)arr + i, c->s, c->n);
			} else if (c->type != ST_JSON_NULL) {
				return type_err(ctx, f->name, "array of strings");
			}
		}
		*AT(p, f->off, void *) = arr;
		*AT(p, f->noff, size_t) = v->n;
		return 0;
	}
	}
	return 0;
}

static int dec_struct(st_arena *a, const desc *d, const st_json *v, void *p, const char *ctx)
{
	if (v->type == ST_JSON_NULL)
		return 0;
	if (v->type != ST_JSON_OBJECT) {
		st_seterr("types: %s: expected object", ctx);
		return -1;
	}
	for (const st_json *m = v->child; m; m = m->next) {
		const field *f = NULL;
		for (size_t i = 0; i < d->nf; i++)
			if (strlen(d->f[i].name) == m->key_n && !memcmp(d->f[i].name, m->key, m->key_n)) {
				f = &d->f[i];
				break;
			}
		if (!f) {
			st_seterr("types: %s: unknown field \"%.*s\"", ctx, (int)(m->key_n > 64 ? 64 : m->key_n),
				  m->key);
			return -1;
		}
		if (dec_field(a, f, m, p, ctx) < 0)
			return -1;
	}
	return 0;
}

static int dec_id(st_arena *a, const st_json *v, st_str *dst, const char *name)
{
	if (v->type == ST_JSON_NULL)
		return 0;
	if (v->type != ST_JSON_STRING)
		return type_err("envelope", name, "string");
	dup_str(a, dst, v->s, v->n);
	return 0;
}

int st_envelope_decode(const char *line, size_t n, st_envelope *out)
{
	memset(out, 0, sizeof *out);
	if (n > ST_MAX_LINE) {
		st_seterr("types: line is %zu bytes, limit %u", n, ST_MAX_LINE);
		return -1;
	}
	if (n && line[n - 1] == '\n')
		n--;
	st_arena *scratch = st_arena_new(n + 4096);
	st_json *root = st_json_parse_opts(scratch, line, n, ST_JSON_MAX_DEPTH, ST_MAX_LINE);
	if (!root)
		goto fail;
	if (root->type != ST_JSON_OBJECT) {
		st_seterr("types: envelope: expected object");
		goto fail;
	}
	const st_json *kind = st_json_get(root, "kind");
	const st_json *body = st_json_get(root, "body");
	if (!kind || kind->type != ST_JSON_STRING) {
		st_seterr("types: envelope: missing kind");
		goto fail;
	}
	if (st_kind_parse(kind->s, kind->n, &out->kind) < 0)
		goto fail;
	if (!body) {
		st_seterr("types: envelope: missing body");
		goto fail;
	}
	out->arena = st_arena_new(n + 256);
	for (const st_json *m = root->child; m; m = m->next) {
		int rc = 0;
		if (!strcmp(m->key, "id"))
			rc = dec_id(out->arena, m, &out->id, "id");
		else if (!strcmp(m->key, "op"))
			rc = dec_id(out->arena, m, &out->op, "op");
		else if (!strcmp(m->key, "cause"))
			rc = dec_id(out->arena, m, &out->cause, "cause");
		else if (!strcmp(m->key, "principal"))
			rc = dec_id(out->arena, m, &out->principal, "principal");
		else if (!strcmp(m->key, "from"))
			rc = dec_struct(out->arena, &d_address, m, &out->from, "from");
		else if (!strcmp(m->key, "to"))
			rc = dec_struct(out->arena, &d_address, m, &out->to, "to");
		else if (!strcmp(m->key, "time")) {
			if (m->type == ST_JSON_NUMBER && m->is_int)
				out->time = m->i;
			else if (m->type != ST_JSON_NULL)
				rc = type_err("envelope", "time", "int64");
		} else if (!strcmp(m->key, "body"))
			rc = dec_struct(out->arena, body_desc[out->kind], m, &out->body,
					st_kind_names[out->kind]);
		else if (strcmp(m->key, "kind")) {
			st_seterr("types: envelope: unknown field \"%.*s\"",
				  (int)(m->key_n > 64 ? 64 : m->key_n), m->key);
			rc = -1;
		}
		if (rc < 0)
			goto fail;
	}
	st_arena_free(scratch);
	return 0;
fail:
	st_arena_free(scratch);
	st_envelope_free(out);
	return -1;
}

void st_envelope_free(st_envelope *env)
{
	st_arena_free(env->arena);
	memset(env, 0, sizeof *env);
}

/* ---- deep copy ---- */

static void copy_str(st_arena *a, st_str *s)
{
	if (s->p)
		s->p = st_arena_strndup(a, s->p, s->n);
}

static void copy_struct(st_arena *a, const desc *d, void *p)
{
	for (size_t i = 0; i < d->nf; i++) {
		const field *f = &d->f[i];
		switch (f->type) {
		case F_STR:
		case F_RAW: copy_str(a, AT(p, f->off, st_str)); break;
		case F_BYTES: {
			st_bytes *bv = AT(p, f->off, st_bytes);
			if (bv->p) {
				uint8_t *c = st_arena_alloc(a, bv->n);
				memcpy(c, bv->p, bv->n);
				bv->p = c;
			}
			break;
		}
		case F_OBJ: copy_struct(a, f->sub, AT(p, f->off, char)); break;
		case F_OPT_OBJ:
			if (*AT(p, f->noff, bool)) copy_struct(a, f->sub, AT(p, f->off, char));
			break;
		case F_ARR:
		case F_STRS: {
			void **arr = AT(p, f->off, void *);
			size_t n = *AT(p, f->noff, size_t);
			if (!*arr)
				break;
			size_t esz = f->type == F_STRS ? sizeof(st_str) : f->sub->size;
			char *c = st_arena_alloc(a, n * esz);
			memcpy(c, *arr, n * esz);
			for (size_t k = 0; k < n; k++) {
				if (f->type == F_STRS)
					copy_str(a, (st_str *)c + k);
				else
					copy_struct(a, f->sub, c + k * esz);
			}
			*arr = c;
			break;
		}
		default: break;
		}
	}
}

static st_envelope *alloc_env(void)
{
	st_envelope *e = st_xcalloc(1, sizeof *e);
	e->arena = st_arena_new(1024);
	return e;
}

st_envelope *st_envelope_new(st_address from, st_address to, const char *op, st_kind kind, const void *body)
{
	if ((unsigned)kind >= ST_KIND__COUNT)
		st_die("st_envelope_new: invalid kind %d", (int)kind);
	st_envelope *e = alloc_env();
	char id[ST_ID_LEN + 1];
	st_new_id(id);
	dup_str(e->arena, &e->id, id, ST_ID_LEN);
	if (op && *op)
		dup_str(e->arena, &e->op, op, strlen(op));
	e->from = from;
	e->to = to;
	copy_str(e->arena, &e->from.actor);
	copy_str(e->arena, &e->to.actor);
	e->time = st_now_ns();
	e->kind = kind;
	if (body) {
		memcpy(&e->body, body, body_desc[kind]->size);
		copy_struct(e->arena, body_desc[kind], &e->body);
	}
	return e;
}

st_envelope *st_envelope_clone(const st_envelope *env)
{
	if ((unsigned)env->kind >= ST_KIND__COUNT)
		st_die("st_envelope_clone: invalid kind %d", (int)env->kind);
	st_envelope *e = alloc_env();
	st_arena *a = e->arena;
	*e = *env;
	e->arena = a;
	copy_str(a, &e->id);
	copy_str(a, &e->op);
	copy_str(a, &e->cause);
	copy_str(a, &e->principal);
	copy_str(a, &e->from.actor);
	copy_str(a, &e->to.actor);
	copy_struct(a, body_desc[e->kind], &e->body);
	return e;
}

void st_envelope_destroy(st_envelope *env)
{
	if (!env)
		return;
	st_envelope_free(env);
	free(env);
}
