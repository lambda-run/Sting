/* llm.c - streaming model calls (include/sting/llm.h, spec/protocol.md 6).
 *
 * Anthropic Messages API and OpenAI Responses API (API keys and the ChatGPT
 * subscription Codex backend) over src/http.c + src/sse.c. Request and
 * response shapes, error codes and the retry policy mirror llm/ on the go
 * branch (llm.go, anthropic.go, openai.go); doc references are relative to
 * /home/secemp9/Sting/reference/todo:
 *   docs/platform.claude.com/{api-messages,streaming,implement-tool-use}.md
 *   docs/developers.openai.com/{responses-create,responses-streaming-events}.md
 *   repos/openai__codex/codex-rs (CDX), repos/can1357__oh-my-pi/packages
 *   (OMP), repos/badlogic__pi-mono/packages/ai/src (PIM).
 *
 * Retries happen only before the response started streaming: connect
 * failures before any request byte was written, and 429/529/5xx/408/409
 * (max 3, backoff 500 ms * 2^n, retry-after(-ms) honored up to 60 s); one
 * refresh-and-retry on 401 for OAuth credentials. After a 200 head every
 * failure is final (retryable false) and the partial turn is reported.
 */
#include "sting/llm.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#include "cmd.h"
#include "sting/auth.h"
#include "sting/auth_helper.h"
#include "sting/config.h"
#include "sting/http.h"
#include "sting/json.h"
#include "sting/memory.h"
#include "sting/signals.h"
#include "sting/term.h"

#define MAX_TOOL_ARGS (1u << 20)
#define MAX_RETRIES 3
#define BASE_BACKOFF_NS (500LL * 1000000)
#define MAX_RETRY_WAIT_NS (60LL * 1000000000)
#define MAX_ERR_BODY (64u << 10)
#define MAX_EVENT (4u << 20)
#define MAX_BLOCKS 4096

/* api-messages.md:4397-4398 */
#define ANTHROPIC_VERSION "2023-06-01"
/* Subscription (OAuth) requests look like Claude Code: PIM api/
 * anthropic-messages.ts:1015-1027 (headers), :1106 (betas), :1168-1175
 * (identity system block); version 2.1.280 from PIM :96 and OMP
 * ai/src/providers/claude-code-fingerprint.ts:15, UA format :35-36. */
#define CLAUDE_CODE_IDENTITY "You are Claude Code, Anthropic's official CLI for Claude."
#define CLAUDE_CODE_UA "claude-cli/2.1.280 (external, cli)"
#define OAUTH_BETAS "claude-code-20250219,oauth-2025-04-20"
#define INTERLEAVED_BETA "interleaved-thinking-2025-05-14"
/* CDX login/src/auth/default_client.rs:42 */
#define CODEX_ORIGINATOR "codex_cli_rs"

/* Error codes (llm/llm.go). */
#define E_NETWORK "network"
#define E_HTTP "http"
#define E_AUTH "auth"
#define E_RATE "rate_limit"
#define E_OVERLOAD "overloaded"
#define E_STREAM "stream"
#define E_TOOL_ARGS "tool_args"
#define E_CANCELLED "cancelled"
#define E_PROVIDER "provider"
#define E_BAD "bad_request"

/* Anthropic content block being streamed (index = position in content). */
typedef struct {
	char type[24];
	st_buf text, sig, args;
	char *id, *name;
	bool closed, has_part;
	st_part part;
} ablock;

typedef struct {
	char id[96];
	size_t n;
} arg_count;

struct st_llm_call {
	st_loop *loop;
	st_llm_handler h;
	bool openai, codex, json_mode;
	bool gateway;
	st_auth_gateway *gateway_owner;
	st_buf gateway_line;
	char cache_key[37]; /* OpenAI prompt_cache_key, "" when none */
	char *model; /* provider-less id */
	st_arena *arena; /* request copy + finished parts */
	st_model_request req;
	st_cred cred;
	int attempt;
	bool refreshed;
	st_http *http;
	st_auth_op *auth;
	uint64_t timer;
	/* response */
	int status;
	int64_t retry_after_ns;
	st_buf errbody;
	bool streaming;
	st_sse sse;
	/* turn */
	ablock *blocks;
	size_t n_blocks;
	st_part *parts;
	size_t n_parts, cap_parts;
	arg_count args[16];
	char *done_model, *stop, *actual_provider;
	st_usage usage;
	st_upstream_attempts upstream_attempts;
	bool has_upstream_attempts;
	/* lifecycle */
	bool finished, cancelled;
	int depth;
	bool free_pending;
};

static void send_request(st_llm_call *c);

/* ---- small helpers ---- */

static st_str S(const char *s)
{
	return (st_str){(char *)s, s ? strlen(s) : 0};
}

static char *adup(st_arena *a, const char *s, size_t n)
{
	return st_arena_strndup(a, s ? s : "", s ? n : 0);
}

static st_str acopy(st_arena *a, st_str s)
{
	return (st_str){adup(a, s.p, s.n), s.n};
}

static bool has(st_str s)
{
	return s.n > 0;
}

static bool eq(st_str s, const char *lit)
{
	return s.n == strlen(lit) && !memcmp(s.p, lit, s.n);
}

static bool valid_provider_id(const char *provider, size_t n)
{
	if (!provider || !n) return false;
	for (size_t i = 0; i < n; i++) {
		unsigned char b = (unsigned char)provider[i];
		if (!((b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') ||
		      (b >= '0' && b <= '9') || b == '-' || b == '_' || b == '.'))
			return false;
	}
	return true;
}

static void jw_str(st_jw *w, const char *k, st_str v)
{
	st_jw_key(w, k);
	st_jw_str(w, v.p ? v.p : "", v.n);
}

static void jw_cstr(st_jw *w, const char *k, const char *v)
{
	st_jw_key(w, k);
	st_jw_cstr(w, v);
}

static void free_call(st_llm_call *c)
{
	for (size_t i = 0; i < c->n_blocks; i++) {
		st_buf_free(&c->blocks[i].text);
		st_buf_free(&c->blocks[i].sig);
		st_buf_free(&c->blocks[i].args);
		free(c->blocks[i].id);
		free(c->blocks[i].name);
	}
	free(c->blocks);
	free(c->parts);
	st_buf_free(&c->errbody);
	st_buf_free(&c->gateway_line);
	st_sse_free(&c->sse);
	st_cred_clear(&c->cred);
	free(c->model);
	free(c->done_model);
	free(c->actual_provider);
	free(c->stop);
	st_arena_free(c->arena);
	free(c);
}

static void release(st_llm_call *c)
{
	if (c->depth > 0)
		c->free_pending = true;
	else
		free_call(c);
}

static void stop_io(st_llm_call *c)
{
	if (c->http) {
		st_http_cancel(c->http);
		c->http = NULL;
	}
	if (c->timer) {
		st_loop_cancel_timer(c->loop, c->timer);
		c->timer = 0;
	}
	if (c->auth) {
		st_auth_cancel(c->auth);
		c->auth = NULL;
	}
	if (c->gateway_owner) {
		st_auth_gateway_close(c->gateway_owner);
		c->gateway_owner = NULL;
	}
}

static st_part *add_part(st_llm_call *c)
{
	if (c->n_parts == c->cap_parts) {
		c->cap_parts = c->cap_parts ? c->cap_parts * 2 : 8;
		c->parts = st_xrealloc(c->parts, c->cap_parts * sizeof *c->parts);
	}
	st_part *p = &c->parts[c->n_parts++];
	memset(p, 0, sizeof *p);
	return p;
}

/* Turn anthropic blocks into parts ordered by index (streaming.md:294-299). */
static void collect_blocks(st_llm_call *c)
{
	for (size_t i = 0; i < c->n_blocks; i++)
		if (c->blocks[i].has_part)
			*add_part(c) = c->blocks[i].part;
}

static void finish(st_llm_call *c, const char *code, const char *msg, bool retryable)
{
	if (c->finished)
		return;
	c->finished = true;
	stop_io(c);
	if (!c->openai && !c->gateway)
		collect_blocks(c);
	st_buf model = {0};
	if (c->gateway)
		st_buf_puts(&model, c->done_model ? c->done_model : "");
	else
		st_buf_printf(&model, "%s/%s",
			      c->actual_provider ? c->actual_provider :
			      c->cred.provider ? c->cred.provider : c->openai ? "openai" : "anthropic",
			      c->done_model ? c->done_model : c->model);
	st_done d = {.model = S(model.p), .stop = S(c->stop ? c->stop : ""), .usage = c->usage,
		     .upstream_attempts = c->upstream_attempts, .has_upstream_attempts = c->has_upstream_attempts};
	st_message m = {.role = S("assistant"), .parts = c->parts, .n_parts = c->n_parts};
	st_error e = {.code = S(code), .message = S(msg), .retryable = retryable,
		      .upstream_attempts = c->upstream_attempts, .has_upstream_attempts = c->has_upstream_attempts};
	c->depth++;
	if (c->h.on_finish)
		c->h.on_finish(c->h.ud, &d, &m, code ? &e : NULL);
	c->depth--;
	st_buf_free(&model);
	release(c);
}

static void finishf(st_llm_call *c, const char *code, bool retryable, const char *fmt, ...) ST_PRINTF(4, 5);
static void finishf(st_llm_call *c, const char *code, bool retryable, const char *fmt, ...)
{
	char msg[2400];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	finish(c, code, msg, retryable);
}

static void emit_delta(st_llm_call *c, const char *channel, const char *s, size_t n)
{
	if (n && c->h.on_delta)
		c->h.on_delta(c->h.ud, channel, s, n);
}

static void emit_tool(st_llm_call *c, const st_part *p)
{
	st_tool_call t = {.call_id = p->call_id, .name = p->name, .args = p->args};
	if (c->h.on_tool)
		c->h.on_tool(c->h.ud, &t);
}

/* Validate accumulated tool arguments: at most 1 MiB, a JSON object;
 * returns the compact form in the arena (llm/llm.go gateArgs). */
static int gate_args(st_llm_call *c, const char *name, const char *args, size_t n, st_str *out)
{
	if (n > MAX_TOOL_ARGS) {
		finishf(c, E_TOOL_ARGS, false, "tool %s arguments exceed %u bytes", name, MAX_TOOL_ARGS);
		return -1;
	}
	while (n && strchr(" \t\r\n", args[0]))
		args++, n--;
	while (n && strchr(" \t\r\n", args[n - 1]))
		n--;
	if (!n)
		args = "{}", n = 2;
	st_arena *tmp = st_arena_new(n + 1024);
	st_json *v = st_json_parse(tmp, args, n);
	bool ok = v && v->type == ST_JSON_OBJECT;
	st_arena_free(tmp);
	if (!ok) {
		finishf(c, E_TOOL_ARGS, false, "tool %s arguments are not a JSON object", name);
		return -1;
	}
	st_buf b = {0};
	st_json_compact(&b, args, n);
	*out = (st_str){adup(c->arena, b.p, b.n), b.n};
	st_buf_free(&b);
	return 0;
}

/* ---- request copy ---- */

static void copy_request(st_arena *a, st_model_request *d, const st_model_request *s)
{
	*d = *s;
	d->model = acopy(a, s->model);
	d->system = acopy(a, s->system);
	d->force_tool = acopy(a, s->force_tool);
	d->messages = st_arena_alloc(a, s->n_messages * sizeof *d->messages);
	for (size_t i = 0; i < s->n_messages; i++) {
		const st_message *m = &s->messages[i];
		st_message *dm = &d->messages[i];
		dm->role = acopy(a, m->role);
		dm->n_parts = m->n_parts;
		dm->parts = st_arena_alloc(a, m->n_parts * sizeof *dm->parts);
		for (size_t k = 0; k < m->n_parts; k++) {
			const st_part *p = &m->parts[k];
			st_part *dp = &dm->parts[k];
			dp->type = acopy(a, p->type);
			dp->text = acopy(a, p->text);
			dp->call_id = acopy(a, p->call_id);
			dp->name = acopy(a, p->name);
			dp->args = acopy(a, p->args);
			dp->status = acopy(a, p->status);
			dp->signature = acopy(a, p->signature);
		}
	}
	d->tools = st_arena_alloc(a, s->n_tools * sizeof *d->tools);
	for (size_t i = 0; i < s->n_tools; i++) {
		d->tools[i].name = acopy(a, s->tools[i].name);
		d->tools[i].description = acopy(a, s->tools[i].description);
		d->tools[i].schema = acopy(a, s->tools[i].schema);
	}
}

/* ---- base URLs ---- */

/* llm/llm.go: anthropicBase, openaiBase, codexBase (CDX model-provider-info/
 * src/lib.rs:80; "/responses" appended per codex-api/src/endpoint/
 * responses.rs:137-146). From the configuration's providers.*.base_url
 * (spec/config.md; $STING_*_BASE_URL is its environment layer). */
static void base_url(const char *which, char *out, size_t n)
{
	const st_config *c = st_config_current();
	const char *v = !strcmp(which, "anthropic") ? c->providers.anthropic
			: !strcmp(which, "openai")  ? c->providers.openai
						    : c->providers.codex;
	snprintf(out, n, "%s", v);
	size_t l = strlen(out);
	while (l && out[l - 1] == '/')
		out[--l] = '\0';
}

/* ---- Anthropic request (anthropic.go) ---- */

/* Models that reject tool_choice any/tool regardless of thinking
 * (implement-tool-use.md:559-564); they get auto + strict tools. */
static const char *const no_forced_tool[] = {"claude-opus-5-5", "claude-sonnet-5-5", "claude-fable-5-1",
					     "claude-mythos-5-1"};

/* Models from 4.6 (Haiku from 5.5) use thinking {type:"adaptive"} (OMP
 * catalog/src/compat/resolve.ts:1007-1017); older ones budget_tokens. */
static bool adaptive_thinking(const char *model)
{
	if (strncmp(model, "claude-", 7))
		return true;
	char fam[32];
	int major = 0, minor = 0, used = 0;
	const char *rest = model + 7;
	const char *dash = strchr(rest, '-');
	if (!dash || (size_t)(dash - rest) >= sizeof fam)
		return true;
	memcpy(fam, rest, (size_t)(dash - rest));
	fam[dash - rest] = '\0';
	if (sscanf(dash + 1, "%d%n", &major, &used) != 1)
		return true;
	const char *after = dash + 1 + used;
	if (*after && *after != '-')
		return true;
	if (*after == '-') {
		const char *m = after + 1;
		size_t ml = strcspn(m, "-");
		if (ml <= 2 && ml > 0 && strspn(m, "0123456789") >= ml)
			minor = atoi(m);
	}
	int rev = major * 10 + minor;
	return !strcmp(fam, "haiku") ? rev >= 55 : rev >= 46;
}

static bool anthropic_block_ok(const st_part *p)
{
	if (eq(p->type, "text"))
		return has(p->text); /* the API rejects empty text blocks */
	if (eq(p->type, "thinking"))
		return eq(p->name, "redacted_thinking") || (has(p->signature) && !has(p->call_id));
	return eq(p->type, "tool_call") || eq(p->type, "tool_result");
}

static void cache_control(st_jw *w)
{
	st_jw_key(w, "cache_control");
	st_jw_obj(w);
	jw_cstr(w, "type", "ephemeral");
	st_jw_end_obj(w);
}

static void anthropic_block(st_jw *w, const st_part *p, bool cache)
{
	st_jw_obj(w);
	if (eq(p->type, "text")) {
		jw_cstr(w, "type", "text");
		jw_str(w, "text", p->text);
	} else if (eq(p->type, "thinking") && eq(p->name, "redacted_thinking")) {
		/* api-messages.md:21746-21750: passed back unchanged */
		jw_cstr(w, "type", "redacted_thinking");
		jw_str(w, "data", p->signature);
	} else if (eq(p->type, "thinking")) {
		jw_cstr(w, "type", "thinking");
		jw_str(w, "thinking", p->text);
		jw_str(w, "signature", p->signature);
	} else if (eq(p->type, "tool_call")) {
		jw_cstr(w, "type", "tool_use");
		jw_str(w, "id", p->call_id);
		jw_str(w, "name", p->name);
		st_jw_key(w, "input");
		if (has(p->args))
			st_jw_raw(w, p->args.p, p->args.n);
		else
			st_jw_raw(w, "{}", 2);
	} else { /* tool_result */
		jw_cstr(w, "type", "tool_result");
		jw_str(w, "tool_use_id", p->call_id);
		jw_str(w, "content", p->text);
		if (has(p->status) && !eq(p->status, "ok")) {
			st_jw_key(w, "is_error");
			st_jw_bool(w, true);
		}
	}
	if (cache)
		cache_control(w);
	st_jw_end_obj(w);
}

static void anthropic_body(st_llm_call *c, st_buf *body, char *betas, size_t betas_n)
{
	const st_model_request *r = &c->req;
	bool oauth = st_cred_oauth(&c->cred);
	int64_t max_tokens = r->max_tokens > 0 ? r->max_tokens : 4096;
	bool forced = has(r->force_tool);
	bool can_force = true;
	for (size_t i = 0; i < ST_ARRAY_LEN(no_forced_tool); i++)
		if (!strncmp(c->model, no_forced_tool[i], strlen(no_forced_tool[i])))
			can_force = false;
	/* thinking (api-messages.md:1308-1328; implement-tool-use.md:559-564) */
	char thinking[96] = "";
	betas[0] = '\0';
	if (r->thinking) {
		if (adaptive_thinking(c->model)) {
			snprintf(thinking, sizeof thinking, "{\"type\":\"adaptive\"}");
		} else if (!(forced && can_force)) {
			/* budget_tokens >= 1024 and < max_tokens */
			int64_t budget = max_tokens / 2;
			if (budget < 1024)
				budget = 1024;
			if (max_tokens <= budget)
				max_tokens = budget + 1024;
			snprintf(thinking, sizeof thinking, "{\"type\":\"enabled\",\"budget_tokens\":%lld}",
				 (long long)budget);
			snprintf(betas, betas_n, "%s", INTERLEAVED_BETA);
		}
	}
	st_jw w;
	st_jw_init(&w, body);
	st_jw_obj(&w);
	jw_cstr(&w, "model", c->model);
	st_jw_key(&w, "max_tokens");
	st_jw_int(&w, max_tokens);
	/* Merge consecutive same-role messages (the API wants alternation) into
	 * a flat list of emitted blocks, then place the cache breakpoints. */
	typedef struct {
		const st_part *part;
		size_t msg; /* index of the merged message */
		bool mark;
	} blk;
	size_t nb = 0, nmsg = 0;
	for (size_t i = 0; i < r->n_messages; i++)
		nb += r->messages[i].n_parts;
	blk *b = st_xcalloc(nb ? nb : 1, sizeof *b);
	const st_str **roles = st_xcalloc(r->n_messages ? r->n_messages : 1, sizeof *roles);
	nb = 0;
	for (size_t i = 0; i < r->n_messages; i++) {
		const st_message *m = &r->messages[i];
		bool any = false;
		for (size_t k = 0; k < m->n_parts && !any; k++)
			any = anthropic_block_ok(&m->parts[k]);
		if (!any)
			continue;
		const st_str *prev = nmsg ? roles[nmsg - 1] : NULL;
		if (!prev || prev->n != m->role.n || memcmp(prev->p, m->role.p, m->role.n))
			roles[nmsg++] = &m->role;
		for (size_t k = 0; k < m->n_parts; k++)
			if (anthropic_block_ok(&m->parts[k]))
				b[nb++] = (blk){&m->parts[k], nmsg - 1, false};
	}
	/* Breakpoints (llm/anthropic.go placeBreakpoints; docs/platform.claude.com/
	 * prompt-caching.md): at most 4 {"type":"ephemeral"} markers, the last
	 * key of their object: 1. the last tool, 2. the last system block,
	 * 3.+4. the last two user messages, each on its last block that is not
	 * thinking (thinking blocks cannot carry cache_control, :645). Prefixes
	 * below the model's minimum are silently uncached (:617). */
	/* no_cache (one-shot calls such as the judge): no markers at all, a
	 * cache write that is never read costs more than plain input. */
	bool cache = !r->no_cache;
	int used = (r->n_tools ? 1 : 0) + ((oauth || has(r->system)) ? 1 : 0);
	int users = cache ? 0 : 2;
	for (size_t mi = nmsg; mi-- > 0 && users < 2 && used < 4;) {
		if (!eq(*roles[mi], "user"))
			continue;
		users++;
		for (size_t j = nb; j-- > 0;) {
			if (b[j].msg != mi || eq(b[j].part->type, "thinking"))
				continue;
			b[j].mark = true;
			used++;
			break;
		}
	}
	int nsys = (oauth ? 1 : 0) + (has(r->system) ? 1 : 0);
	if (nsys) {
		st_jw_key(&w, "system");
		st_jw_arr(&w);
		if (oauth) {
			st_part p = {.type = S("text"), .text = S(CLAUDE_CODE_IDENTITY)};
			anthropic_block(&w, &p, cache && nsys == 1);
		}
		if (has(r->system)) {
			st_part p = {.type = S("text"), .text = r->system};
			anthropic_block(&w, &p, cache);
		}
		st_jw_end_arr(&w);
	}
	st_jw_key(&w, "messages");
	st_jw_arr(&w);
	for (size_t j = 0; j < nb; j++) {
		if (!j || b[j].msg != b[j - 1].msg) {
			if (j) {
				st_jw_end_arr(&w);
				st_jw_end_obj(&w);
			}
			st_jw_obj(&w);
			jw_str(&w, "role", *roles[b[j].msg]);
			st_jw_key(&w, "content");
			st_jw_arr(&w);
		}
		anthropic_block(&w, b[j].part, b[j].mark);
	}
	if (nb) {
		st_jw_end_arr(&w);
		st_jw_end_obj(&w);
	}
	st_jw_end_arr(&w);
	free(b);
	free(roles);
	if (r->n_tools) {
		st_jw_key(&w, "tools");
		st_jw_arr(&w);
		for (size_t i = 0; i < r->n_tools; i++) {
			const st_tool_spec *t = &r->tools[i];
			st_jw_obj(&w);
			jw_str(&w, "name", t->name);
			if (has(t->description))
				jw_str(&w, "description", t->description);
			st_jw_key(&w, "input_schema");
			if (has(t->schema))
				st_jw_raw(&w, t->schema.p, t->schema.n);
			else
				st_jw_raw(&w, "{\"type\":\"object\"}", 17);
			if (r->strict || (forced && !can_force)) {
				st_jw_key(&w, "strict");
				st_jw_bool(&w, true);
			}
			if (cache && i + 1 == r->n_tools)
				cache_control(&w);
			st_jw_end_obj(&w);
		}
		st_jw_end_arr(&w);
	}
	if (forced) {
		st_jw_key(&w, "tool_choice");
		st_jw_obj(&w);
		if (can_force) { /* api-messages.md:1390-1396 */
			jw_cstr(&w, "type", "tool");
			jw_str(&w, "name", r->force_tool);
		} else {
			jw_cstr(&w, "type", "auto");
		}
		st_jw_end_obj(&w);
	}
	if (thinking[0]) {
		st_jw_key(&w, "thinking");
		st_jw_raw(&w, thinking, strlen(thinking));
	}
	st_jw_key(&w, "stream");
	st_jw_bool(&w, true);
	st_jw_end_obj(&w);
}

/* ---- OpenAI request (openai.go) ---- */

/* Responses API prompt_cache_key (llm/openai.go PromptCacheKey): OpenAI
 * routes requests with the same key to the same prompt cache
 * (docs/developers.openai.com/prompt-caching.md:204, :216); codex-rs sends
 * one key per session (codex-rs/core/src/client.rs:581-593). A request has
 * no conversation id, so the key is derived from what never changes within
 * one: SHA-256 of model, NUL, system, NUL, the first message's first text
 * part, formatted as an RFC 9562 UUIDv8. out = "" when there is no text. */
static int prompt_cache_key(const st_model_request *r, char out[37])
{
	out[0] = '\0';
	const st_part *first = NULL;
	for (size_t k = 0; r->n_messages && k < r->messages[0].n_parts && !first; k++)
		if (eq(r->messages[0].parts[k].type, "text"))
			first = &r->messages[0].parts[k];
	if (!first || !has(first->text))
		return 0;
	st_buf in = {0};
	st_buf_put(&in, r->model.p, r->model.n);
	st_buf_putc(&in, '\0');
	st_buf_put(&in, r->system.p, r->system.n);
	st_buf_putc(&in, '\0');
	st_buf_put(&in, first->text.p, first->text.n);
	uint8_t sum[32];
	int rc = st_sha256(in.p, in.n, sum);
	st_buf_free(&in);
	if (rc < 0)
		return -1;
	sum[6] = (uint8_t)((sum[6] & 0x0f) | 0x80);
	sum[8] = (uint8_t)((sum[8] & 0x3f) | 0x80);
	static const char hex[] = "0123456789abcdef";
	char *o = out;
	for (int i = 0; i < 16; i++) {
		if (i == 4 || i == 6 || i == 8 || i == 10)
			*o++ = '-';
		*o++ = hex[sum[i] >> 4];
		*o++ = hex[sum[i] & 15];
	}
	*o = '\0';
	return 0;
}

static void openai_item(st_jw *w, const st_str role, const st_part *p)
{
	if (eq(p->type, "text")) {
		if (!has(p->text))
			return;
		bool asst = eq(role, "assistant");
		st_jw_obj(w);
		jw_cstr(w, "type", "message");
		jw_cstr(w, "role", asst ? "assistant" : "user");
		st_jw_key(w, "content");
		st_jw_arr(w);
		st_jw_obj(w);
		/* responses-create.md:446-489 (output_text), :141-145 (input_text) */
		jw_cstr(w, "type", asst ? "output_text" : "input_text");
		jw_str(w, "text", p->text);
		st_jw_end_obj(w);
		st_jw_end_arr(w);
		st_jw_end_obj(w);
	} else if (eq(p->type, "thinking")) {
		/* Only OpenAI reasoning items (id in call_id, encrypted_content in
		 * signature) can be replayed (responses-create.md:3376-3431). */
		if (!has(p->call_id) || !has(p->signature) || eq(p->name, "redacted_thinking"))
			return;
		st_jw_obj(w);
		jw_cstr(w, "type", "reasoning");
		jw_str(w, "id", p->call_id);
		st_jw_key(w, "summary");
		st_jw_arr(w);
		if (has(p->text)) {
			st_jw_obj(w);
			jw_cstr(w, "type", "summary_text");
			jw_str(w, "text", p->text);
			st_jw_end_obj(w);
		}
		st_jw_end_arr(w);
		jw_str(w, "encrypted_content", p->signature);
		st_jw_end_obj(w);
	} else if (eq(p->type, "tool_call")) { /* :1014-1035 */
		st_jw_obj(w);
		jw_cstr(w, "type", "function_call");
		jw_str(w, "call_id", p->call_id);
		jw_str(w, "name", p->name);
		jw_str(w, "arguments", has(p->args) ? p->args : S("{}"));
		st_jw_end_obj(w);
	} else if (eq(p->type, "tool_result")) { /* :1080-1210 */
		st_jw_obj(w);
		jw_cstr(w, "type", "function_call_output");
		jw_str(w, "call_id", p->call_id);
		st_jw_key(w, "output");
		if (has(p->status) && !eq(p->status, "ok")) {
			st_buf o = {0};
			st_buf_printf(&o, "[%.*s] ", (int)p->status.n, p->status.p);
			st_buf_put(&o, p->text.p, p->text.n);
			st_jw_str(w, o.p, o.n);
			st_buf_free(&o);
		} else {
			st_jw_str(w, p->text.p ? p->text.p : "", p->text.n);
		}
		st_jw_end_obj(w);
	}
}

static int openai_body(st_llm_call *c, st_buf *body)
{
	const st_model_request *r = &c->req;
	const st_tool_spec *format = NULL;
	c->json_mode = false;
	if (has(r->force_tool) && r->strict) {
		/* spec section 10: text.format json_schema strict
		 * (responses-create.md:4941-5007) */
		for (size_t i = 0; i < r->n_tools; i++)
			if (r->tools[i].name.n == r->force_tool.n &&
			    !memcmp(r->tools[i].name.p, r->force_tool.p, r->force_tool.n))
				format = &r->tools[i];
		if (!format) {
			st_seterr("force_tool %.*s is not among the tools", (int)r->force_tool.n, r->force_tool.p);
			return -1;
		}
		c->json_mode = true;
	}
	st_jw w;
	st_jw_init(&w, body);
	st_jw_obj(&w);
	jw_cstr(&w, "model", c->model);
	/* The Codex backend needs instructions (PIM api/openai-codex-responses.ts:
	 * 553-564) and rejects output caps (OMP request-transformer.ts:546-547). */
	if (has(r->system))
		jw_str(&w, "instructions", r->system);
	else if (c->codex)
		jw_cstr(&w, "instructions", "You are a helpful assistant.");
	st_jw_key(&w, "input");
	st_jw_arr(&w);
	for (size_t i = 0; i < r->n_messages; i++)
		for (size_t k = 0; k < r->messages[i].n_parts; k++)
			openai_item(&w, r->messages[i].role, &r->messages[i].parts[k]);
	st_jw_end_arr(&w);
	if (!c->json_mode && r->n_tools) {
		st_jw_key(&w, "tools");
		st_jw_arr(&w);
		for (size_t i = 0; i < r->n_tools; i++) {
			const st_tool_spec *t = &r->tools[i];
			st_jw_obj(&w);
			jw_cstr(&w, "type", "function");
			jw_str(&w, "name", t->name);
			if (has(t->description))
				jw_str(&w, "description", t->description);
			st_jw_key(&w, "parameters");
			if (has(t->schema))
				st_jw_raw(&w, t->schema.p, t->schema.n);
			else
				st_jw_raw(&w, "{\"type\":\"object\",\"properties\":{}}", 33);
			st_jw_key(&w, "strict");
			st_jw_bool(&w, r->strict);
			st_jw_end_obj(&w);
		}
		st_jw_end_arr(&w);
	}
	if (!c->json_mode && has(r->force_tool)) { /* :5131-5141 */
		st_jw_key(&w, "tool_choice");
		st_jw_obj(&w);
		jw_cstr(&w, "type", "function");
		jw_str(&w, "name", r->force_tool);
		st_jw_end_obj(&w);
	} else if (!c->json_mode && r->n_tools) {
		jw_cstr(&w, "tool_choice", "auto");
	}
	if (c->codex) {
		st_jw_key(&w, "parallel_tool_calls");
		st_jw_bool(&w, true);
	}
	if (format) {
		st_jw_key(&w, "text");
		st_jw_obj(&w);
		st_jw_key(&w, "format");
		st_jw_obj(&w);
		jw_cstr(&w, "type", "json_schema");
		jw_str(&w, "name", format->name);
		st_jw_key(&w, "schema");
		if (has(format->schema))
			st_jw_raw(&w, format->schema.p, format->schema.n);
		else
			st_jw_null(&w);
		st_jw_key(&w, "strict");
		st_jw_bool(&w, true);
		st_jw_end_obj(&w);
		st_jw_end_obj(&w);
	}
	if (!c->codex && r->max_tokens > 0) {
		st_jw_key(&w, "max_output_tokens");
		st_jw_int(&w, r->max_tokens);
	}
	if (r->thinking) { /* responses-create.md:4799-4823 */
		st_jw_key(&w, "reasoning");
		st_jw_obj(&w);
		jw_cstr(&w, "effort", "medium");
		jw_cstr(&w, "summary", "auto");
		st_jw_end_obj(&w);
	}
	/* store:false + encrypted reasoning (responses-create.md:65-92; the Codex
	 * backend rejects store:true, PIM openai-codex-responses.ts:1519) */
	st_jw_key(&w, "include");
	st_jw_arr(&w);
	st_jw_cstr(&w, "reasoning.encrypted_content");
	st_jw_end_arr(&w);
	c->cache_key[0] = '\0';
	if (!r->no_cache && prompt_cache_key(r, c->cache_key) < 0)
		return -1;
	if (c->cache_key[0])
		jw_cstr(&w, "prompt_cache_key", c->cache_key);
	st_jw_key(&w, "store");
	st_jw_bool(&w, false);
	st_jw_key(&w, "stream");
	st_jw_bool(&w, true);
	st_jw_end_obj(&w);
	return 0;
}

/* ---- response: HTTP errors ---- */

/* retry-after-ms, then retry-after (seconds or HTTP date). OMP
 * ai/src/providers/anthropic-client.ts:112-127. */
static int64_t retry_after(const st_http_response *r)
{
	size_t n;
	const char *v = st_http_header_get(r, "retry-after-ms", &n);
	char tmp[64];
	if (v && n < sizeof tmp) {
		memcpy(tmp, v, n);
		tmp[n] = '\0';
		char *e;
		double ms = strtod(tmp, &e);
		if (e != tmp && ms >= 0)
			return (int64_t)(ms * 1e6);
	}
	v = st_http_header_get(r, "retry-after", &n);
	if (!v || n >= sizeof tmp)
		return 0;
	memcpy(tmp, v, n);
	tmp[n] = '\0';
	char *e;
	double secs = strtod(tmp, &e);
	if (e != tmp && !*e && secs >= 0)
		return (int64_t)(secs * 1e9);
	struct tm tm = {0};
	if (strptime(tmp, "%a, %d %b %Y %H:%M:%S GMT", &tm)) {
		int64_t d = ((int64_t)timegm(&tm)) * 1000000000 - st_now_ns();
		return d > 0 ? d : 0;
	}
	return 0;
}

/* {"error":{"type","message"}} / {"detail"} or the trimmed body. */
static void provider_message(const st_buf *body, char *out, size_t n)
{
	st_arena *a = st_arena_new(0);
	st_json *v = body->n ? st_json_parse(a, body->p, body->n) : NULL;
	st_json *e = st_json_get(v, "error");
	const char *type = st_json_get_str(e, "type"), *msg = st_json_get_str(e, "message");
	const char *detail = st_json_get_str(v, "detail");
	if (msg && *msg && type && *type)
		snprintf(out, n, "%s: %s", type, msg);
	else if (msg && *msg)
		snprintf(out, n, "%s", msg);
	else if (type && *type)
		snprintf(out, n, "%s", type);
	else if (detail && *detail)
		snprintf(out, n, "%s", detail);
	else {
		const char *p = body->p ? body->p : "";
		size_t l = body->n;
		while (l && strchr(" \t\r\n", *p))
			p++, l--;
		while (l && strchr(" \t\r\n", p[l - 1]))
			l--;
		snprintf(out, n, "%.*s%s", (int)(l > 2000 ? 2000 : l), p, l > 2000 ? "…" : "");
	}
	st_arena_free(a);
}

static int64_t backoff(int attempt)
{
	return BASE_BACKOFF_NS << attempt;
}

static void retry_timer(st_loop *l, void *ud)
{
	st_llm_call *c = ud;
	c->timer = 0;
	c->attempt++;
	send_request(c);
}

static void schedule_retry(st_llm_call *c, int64_t wait)
{
	c->timer = st_loop_timer(c->loop, wait, retry_timer, c);
}

static void use_cred(st_llm_call *c, const st_cred *cred)
{
	st_cred_clear(&c->cred);
	st_cred_copy(&c->cred, cred);
}

static void refreshed_cb(void *ud, const st_cred *fresh, const char *err)
{
	st_llm_call *c = ud;
	c->auth = NULL;
	if (err) {
		finish(c, E_AUTH, err, false);
		return;
	}
	use_cred(c, fresh);
	send_request(c);
}

/* Pass the actually rejected credential to the helper, which atomically
 * compares, refreshes and rotates accounts under its durable lease. */
static void reauth(st_llm_call *c)
{
	c->refreshed = true;
	c->auth = st_auth_refresh(c->loop, &c->cred, refreshed_cb, c);
}

static void http_failed(st_llm_call *c)
{
	char msg[2100];
	provider_message(&c->errbody, msg, sizeof msg);
	int s = c->status;
	const char *code = E_HTTP;
	bool retryable = false;
	if (s == 401 || s == 403)
		code = E_AUTH;
	else if (s == 429)
		code = E_RATE, retryable = true;
	else if (s == 529)
		code = E_OVERLOAD, retryable = true;
	else if (s >= 500 || s == 408 || s == 409)
		retryable = true;
	/* Codex quota exhaustion: waiting is pointless (CDX codex-api/src/
	 * api_bridge.rs:181-233; model-provider-info/src/lib.rs:455). */
	if (s == 429 && c->errbody.p &&
	    (strstr(c->errbody.p, "usage_limit_reached") || strstr(c->errbody.p, "usage_not_included") ||
	     strstr(c->errbody.p, "insufficient_quota")))
		retryable = false;
	if (s == 401 && !c->refreshed && st_cred_oauth(&c->cred)) {
		reauth(c);
		return;
	}
	if (retryable && c->attempt < MAX_RETRIES && c->retry_after_ns <= MAX_RETRY_WAIT_NS) {
		schedule_retry(c, c->retry_after_ns ? c->retry_after_ns : backoff(c->attempt));
		return;
	}
	finishf(c, code, retryable, "HTTP %d: %s", s, msg);
}

/* ---- response: Anthropic stream (streaming.md) ---- */

static ablock *block_at(st_llm_call *c, int64_t idx, bool create)
{
	if (idx < 0 || idx >= MAX_BLOCKS)
		return NULL;
	if ((size_t)idx >= c->n_blocks) {
		if (!create)
			return NULL;
		size_t n = (size_t)idx + 1;
		c->blocks = st_xrealloc(c->blocks, n * sizeof *c->blocks);
		memset(c->blocks + c->n_blocks, 0, (n - c->n_blocks) * sizeof *c->blocks);
		c->n_blocks = n;
	}
	return &c->blocks[idx];
}

static void apply_usage(st_usage *u, const st_json *j)
{
	int64_t v;
	if (st_json_get_int(j, "input_tokens", &v) == 0)
		u->input_tokens = v;
	if (st_json_get_int(j, "output_tokens", &v) == 0)
		u->output_tokens = v;
	if (st_json_get_int(j, "cache_creation_input_tokens", &v) == 0)
		u->cache_write_tokens = v;
	if (st_json_get_int(j, "cache_read_input_tokens", &v) == 0)
		u->cache_read_tokens = v;
}

static void set_owned(char **dst, const char *s)
{
	free(*dst);
	*dst = s ? st_xstrndup(s, strlen(s)) : NULL;
}

static st_str buf_str(st_llm_call *c, const st_buf *b)
{
	return (st_str){adup(c->arena, b->p, b->n), b->n};
}

/* Returns non-zero to stop parsing (call finished). */
static int anthropic_event(st_llm_call *c, const st_json *ev)
{
	const char *type = st_json_get_str(ev, "type");
	if (!type)
		return 0;
	int64_t idx = -1;
	st_json_get_int(ev, "index", &idx);
	if (!strcmp(type, "message_start")) {
		st_json *m = st_json_get(ev, "message");
		const char *model = st_json_get_str(m, "model");
		if (model && *model)
			set_owned(&c->done_model, model);
		apply_usage(&c->usage, st_json_get(m, "usage"));
	} else if (!strcmp(type, "content_block_start")) {
		st_json *cb = st_json_get(ev, "content_block");
		ablock *b = cb ? block_at(c, idx, true) : NULL;
		if (!b)
			return 0;
		const char *bt = st_json_get_str(cb, "type");
		snprintf(b->type, sizeof b->type, "%s", bt ? bt : "");
		set_owned(&b->id, st_json_get_str(cb, "id"));
		set_owned(&b->name, st_json_get_str(cb, "name"));
		const char *s;
		if ((s = st_json_get_str(cb, "text")))
			st_buf_puts(&b->text, s);
		if ((s = st_json_get_str(cb, "thinking")))
			st_buf_puts(&b->text, s);
		if ((s = st_json_get_str(cb, "signature")))
			st_buf_puts(&b->sig, s);
		if (!strcmp(b->type, "redacted_thinking")) {
			s = st_json_get_str(cb, "data");
			b->has_part = true;
			b->part = (st_part){.type = S("thinking"), .name = S("redacted_thinking"),
					    .signature = {adup(c->arena, s, s ? strlen(s) : 0), s ? strlen(s) : 0}};
		}
	} else if (!strcmp(type, "content_block_delta")) {
		ablock *b = block_at(c, idx, false);
		st_json *d = st_json_get(ev, "delta");
		if (!b || !d || b->closed)
			return 0;
		const char *dt = st_json_get_str(d, "type");
		st_json *v;
		if (!dt)
			return 0;
		if (!strcmp(dt, "text_delta") && (v = st_json_get(d, "text")) && v->type == ST_JSON_STRING) {
			st_buf_put(&b->text, v->s, v->n);
			emit_delta(c, "text", v->s, v->n);
		} else if (!strcmp(dt, "thinking_delta") && (v = st_json_get(d, "thinking")) &&
			   v->type == ST_JSON_STRING) {
			st_buf_put(&b->text, v->s, v->n);
			emit_delta(c, "thinking", v->s, v->n);
		} else if (!strcmp(dt, "signature_delta") && (v = st_json_get(d, "signature")) &&
			   v->type == ST_JSON_STRING) {
			st_buf_put(&b->sig, v->s, v->n);
		} else if (!strcmp(dt, "input_json_delta") && (v = st_json_get(d, "partial_json")) &&
			   v->type == ST_JSON_STRING) {
			/* Fragments stay here until content_block_stop (spec 6). */
			if (b->args.n + v->n > MAX_TOOL_ARGS) {
				finishf(c, E_TOOL_ARGS, false, "tool %s arguments exceed %u bytes",
					b->name ? b->name : "", MAX_TOOL_ARGS);
				return 1;
			}
			st_buf_put(&b->args, v->s, v->n);
		}
		if (c->cancelled || c->finished)
			return 1;
	} else if (!strcmp(type, "content_block_stop")) {
		ablock *b = block_at(c, idx, false);
		if (!b || b->closed)
			return 0;
		b->closed = true;
		if (!strcmp(b->type, "text")) {
			b->has_part = true;
			b->part = (st_part){.type = S("text"), .text = buf_str(c, &b->text)};
		} else if (!strcmp(b->type, "thinking")) {
			b->has_part = true;
			b->part = (st_part){.type = S("thinking"), .text = buf_str(c, &b->text),
					    .signature = buf_str(c, &b->sig)};
		} else if (!strcmp(b->type, "tool_use")) {
			const char *name = b->name ? b->name : "";
			st_str args;
			if (gate_args(c, name, b->args.p ? b->args.p : "", b->args.n, &args) < 0)
				return 1;
			st_buf_free(&b->args);
			b->has_part = true;
			b->part = (st_part){.type = S("tool_call"),
					    .call_id = {adup(c->arena, b->id, b->id ? strlen(b->id) : 0),
							b->id ? strlen(b->id) : 0},
					    .name = {adup(c->arena, name, strlen(name)), strlen(name)},
					    .args = args};
			emit_tool(c, &b->part);
			if (c->cancelled || c->finished)
				return 1;
		}
		st_buf_free(&b->text);
		st_buf_free(&b->sig);
	} else if (!strcmp(type, "message_delta")) {
		const char *stop = st_json_get_str(st_json_get(ev, "delta"), "stop_reason");
		if (stop)
			set_owned(&c->stop, stop);
		apply_usage(&c->usage, st_json_get(ev, "usage")); /* cumulative (streaming.md:301-303) */
	} else if (!strcmp(type, "message_stop")) {
		finish(c, NULL, NULL, false);
		return 1;
	} else if (!strcmp(type, "error")) {
		/* streaming.md:311-315 */
		st_json *e = st_json_get(ev, "error");
		const char *et = st_json_get_str(e, "type"), *em = st_json_get_str(e, "message");
		finishf(c, et && !strcmp(et, "overloaded_error") ? E_OVERLOAD : E_PROVIDER, false, "%s: %s",
			et ? et : "error", em ? em : "stream error");
		return 1;
	}
	/* ping and unknown events are ignored (streaming.md:305-320) */
	return 0;
}

/* ---- response: OpenAI stream (responses-streaming-events.md) ---- */

static int count_args(st_llm_call *c, const char *item, size_t n)
{
	arg_count *slot = NULL;
	for (size_t i = 0; i < ST_ARRAY_LEN(c->args); i++)
		if (c->args[i].n && !strcmp(c->args[i].id, item)) {
			slot = &c->args[i];
			break;
		}
	if (!slot)
		for (size_t i = 0; i < ST_ARRAY_LEN(c->args); i++)
			if (!c->args[i].n) {
				slot = &c->args[i];
				snprintf(slot->id, sizeof slot->id, "%s", item);
				break;
			}
	if (!slot)
		slot = &c->args[0]; /* more than 16 concurrent calls: share a counter (stricter) */
	slot->n += n;
	if (slot->n > MAX_TOOL_ARGS) {
		finishf(c, E_TOOL_ARGS, false, "tool function_call arguments exceed %u bytes", MAX_TOOL_ARGS);
		return -1;
	}
	return 0;
}

static void forget_args(st_llm_call *c, const char *item)
{
	for (size_t i = 0; i < ST_ARRAY_LEN(c->args); i++)
		if (c->args[i].n && !strcmp(c->args[i].id, item))
			c->args[i].n = 0;
}

static st_str jstr(st_llm_call *c, const st_json *o, const char *key)
{
	st_json *v = st_json_get(o, key);
	if (!v || v->type != ST_JSON_STRING)
		return (st_str){adup(c->arena, "", 0), 0};
	return (st_str){adup(c->arena, v->s, v->n), v->n};
}

static int openai_item_done(st_llm_call *c, const st_json *it)
{
	const char *t = st_json_get_str(it, "type");
	if (!t)
		return 0;
	if (!strcmp(t, "message")) {
		st_buf text = {0};
		for (st_json *p = st_json_get(it, "content") ? st_json_get(it, "content")->child : NULL; p;
		     p = p->next) {
			const char *s;
			if ((s = st_json_get_str(p, "text")))
				st_buf_puts(&text, s);
			if ((s = st_json_get_str(p, "refusal")))
				st_buf_puts(&text, s);
		}
		if (c->json_mode) {
			st_str args;
			const char *tool = c->req.force_tool.p;
			int rc = gate_args(c, tool, text.p ? text.p : "", text.n, &args);
			st_buf_free(&text);
			if (rc < 0)
				return 1;
			st_part *p = add_part(c);
			*p = (st_part){.type = S("tool_call"), .call_id = jstr(c, it, "id"), .name = c->req.force_tool,
				       .args = args};
			emit_tool(c, p);
			return c->cancelled || c->finished;
		}
		if (text.n) {
			st_part *p = add_part(c);
			*p = (st_part){.type = S("text"), .text = buf_str(c, &text)};
		}
		st_buf_free(&text);
	} else if (!strcmp(t, "function_call")) { /* :48975-49000 */
		st_str name = jstr(c, it, "name");
		st_json *a = st_json_get(it, "arguments");
		st_str args;
		if (gate_args(c, name.p, a && a->type == ST_JSON_STRING ? a->s : "",
			      a && a->type == ST_JSON_STRING ? a->n : 0, &args) < 0)
			return 1;
		st_part *p = add_part(c);
		*p = (st_part){.type = S("tool_call"), .call_id = jstr(c, it, "call_id"), .name = name, .args = args};
		emit_tool(c, p);
		return c->cancelled || c->finished;
	} else if (!strcmp(t, "reasoning")) {
		/* encrypted_content from output_item.done (:49728-49732) */
		st_buf text = {0};
		int i = 0;
		for (st_json *s = st_json_get(it, "summary") ? st_json_get(it, "summary")->child : NULL; s;
		     s = s->next, i++) {
			if (i)
				st_buf_puts(&text, "\n\n");
			const char *x = st_json_get_str(s, "text");
			if (x)
				st_buf_puts(&text, x);
		}
		st_part *p = add_part(c);
		*p = (st_part){.type = S("thinking"), .text = buf_str(c, &text), .call_id = jstr(c, it, "id"),
			       .signature = jstr(c, it, "encrypted_content")};
		st_buf_free(&text);
	}
	return 0;
}

static int openai_event(st_llm_call *c, const st_json *ev)
{
	const char *type = st_json_get_str(ev, "type");
	if (!type)
		return 0;
	st_json *d = st_json_get(ev, "delta");
	if (!strcmp(type, "response.output_text.delta")) { /* :57454-57525 */
		if (!c->json_mode && d && d->type == ST_JSON_STRING)
			emit_delta(c, "text", d->s, d->n);
	} else if (!strcmp(type, "response.reasoning_summary_text.delta") ||
		   !strcmp(type, "response.reasoning_text.delta")) { /* :58151, :58249 */
		if (d && d->type == ST_JSON_STRING)
			emit_delta(c, "thinking", d->s, d->n);
	} else if (!strcmp(type, "response.function_call_arguments.delta")) { /* :57700-57742 */
		const char *item = st_json_get_str(ev, "item_id");
		if (d && d->type == ST_JSON_STRING && count_args(c, item ? item : "", d->n) < 0)
			return 1;
	} else if (!strcmp(type, "response.output_item.done")) { /* :52865 */
		st_json *it = st_json_get(ev, "item");
		const char *id = st_json_get_str(it, "id");
		if (id)
			forget_args(c, id);
		if (it && openai_item_done(c, it))
			return 1;
	} else if (!strcmp(type, "response.completed") || !strcmp(type, "response.incomplete")) {
		/* :19484, :38970 */
		st_json *r = st_json_get(ev, "response");
		const char *model = st_json_get_str(r, "model");
		if (model && *model)
			set_owned(&c->done_model, model);
		const char *status = st_json_get_str(r, "status");
		if (status)
			set_owned(&c->stop, status);
		const char *reason = st_json_get_str(st_json_get(r, "incomplete_details"), "reason");
		if (reason && *reason)
			set_owned(&c->stop, reason);
		st_json *u = st_json_get(r, "usage");
		if (u && u->type == ST_JSON_OBJECT) {
			/* input_tokens includes cached tokens (CDX protocol/src/
			 * protocol.rs:2488-2490); Usage keeps them apart. */
			int64_t v = 0;
			c->usage = (st_usage){0};
			if (st_json_get_int(u, "input_tokens", &v) == 0)
				c->usage.input_tokens = v;
			if (st_json_get_int(u, "output_tokens", &v) == 0)
				c->usage.output_tokens = v;
			st_json *det = st_json_get(u, "input_tokens_details");
			if (det && det->type == ST_JSON_OBJECT) {
				if (st_json_get_int(det, "cached_tokens", &v) == 0)
					c->usage.cache_read_tokens = v;
				if (st_json_get_int(det, "cache_write_tokens", &v) == 0)
					c->usage.cache_write_tokens = v;
				c->usage.input_tokens -= c->usage.cache_read_tokens;
			}
		}
		finish(c, NULL, NULL, false);
		return 1;
	} else if (!strcmp(type, "response.failed")) { /* :29239, :38935-38939 */
		st_json *e = st_json_get(st_json_get(ev, "response"), "error");
		if (e)
			finishf(c, E_PROVIDER, false, "%s: %s", st_json_get_str(e, "code") ? st_json_get_str(e, "code") : "",
				st_json_get_str(e, "message") ? st_json_get_str(e, "message") : "");
		else
			finish(c, E_PROVIDER, "response failed", false);
		return 1;
	} else if (!strcmp(type, "error")) { /* :69014-69053 */
		const char *code = st_json_get_str(ev, "code"), *msg = st_json_get_str(ev, "message");
		finishf(c, E_PROVIDER, false, "%s: %s", code ? code : "", msg ? msg : "");
		return 1;
	}
	return c->cancelled || c->finished;
}

static int on_sse(void *ud, const char *event, const char *data, size_t n)
{
	st_llm_call *c = ud;
	if (c->finished || c->cancelled)
		return 1;
	st_arena *a = st_arena_new(n + 1024);
	st_json *ev = st_json_parse_opts(a, data, n, ST_JSON_MAX_DEPTH, MAX_EVENT);
	int rc;
	if (!ev) {
		finishf(c, E_STREAM, false, "bad event JSON: %s", st_errmsg());
		rc = 1;
	} else {
		rc = c->openai ? openai_event(c, ev) : anthropic_event(c, ev);
	}
	st_arena_free(a);
	return rc;
}

/* Exact provider-neutral ModelRequest; signatures are opaque on every part. */
static void gateway_body(st_llm_call *c, st_buf *body)
{
	const st_model_request *r = &c->req;
	st_jw w;
	st_jw_init(&w, body);
	st_jw_obj(&w);
	jw_str(&w, "model", r->model); jw_str(&w, "system", r->system);
	st_jw_key(&w, "max_tokens"); st_jw_int(&w, r->max_tokens);
	st_jw_key(&w, "thinking"); st_jw_bool(&w, r->thinking);
	st_jw_key(&w, "strict"); st_jw_bool(&w, r->strict);
	st_jw_key(&w, "no_cache"); st_jw_bool(&w, r->no_cache);
	jw_str(&w, "force_tool", r->force_tool);
	st_jw_key(&w, "messages"); st_jw_arr(&w);
	for (size_t i = 0; i < r->n_messages; i++) {
		const st_message *m = &r->messages[i];
		st_jw_obj(&w); jw_str(&w, "role", m->role);
		st_jw_key(&w, "parts"); st_jw_arr(&w);
		for (size_t k = 0; k < m->n_parts; k++) {
			const st_part *p = &m->parts[k];
			st_jw_obj(&w);
			jw_str(&w, "type", p->type); jw_str(&w, "text", p->text);
			jw_str(&w, "call_id", p->call_id); jw_str(&w, "name", p->name);
			jw_str(&w, "status", p->status); jw_str(&w, "signature", p->signature);
			if (p->args.n) { st_jw_key(&w, "args"); st_jw_raw(&w, p->args.p, p->args.n); }
			st_jw_end_obj(&w);
		}
		st_jw_end_arr(&w); st_jw_end_obj(&w);
	}
	st_jw_end_arr(&w);
	st_jw_key(&w, "tools"); st_jw_arr(&w);
	for (size_t i = 0; i < r->n_tools; i++) {
		st_jw_obj(&w); jw_str(&w, "name", r->tools[i].name);
		jw_str(&w, "description", r->tools[i].description);
		st_jw_key(&w, "schema"); st_jw_raw(&w, r->tools[i].schema.p, r->tools[i].schema.n);
		st_jw_end_obj(&w);
	}
	st_jw_end_arr(&w); st_jw_end_obj(&w);
}

static int gateway_part(st_llm_call *c, st_json *v, st_part *p)
{
	if (!v || v->type != ST_JSON_OBJECT) return -1;
	*p = (st_part){.type = jstr(c, v, "type"), .text = jstr(c, v, "text"),
		.call_id = jstr(c, v, "call_id"), .name = jstr(c, v, "name"),
		.status = jstr(c, v, "status"), .signature = jstr(c, v, "signature")};
	if (!eq(p->type, "text") && !eq(p->type, "thinking") && !eq(p->type, "tool_call") &&
	    !eq(p->type, "tool_result")) return -1;
	st_json *args = st_json_get(v, "args");
	if (eq(p->type, "tool_call") || args) {
		if (!args || args->type != ST_JSON_OBJECT) return -1;
		if (gate_args(c, p->name.p, args->raw, args->raw_n, &p->args) < 0) return -1;
	}
	return 0;
}

/* Copy reported facts only. Native retries never synthesize upstream counts. */
static bool gateway_attempts(st_llm_call *c, const st_json *terminal)
{
	const st_json *v = st_json_get(terminal, "upstream_attempts");
	if (!v || v->type == ST_JSON_NULL) return true;
	st_upstream_attempts attempts;
	if (v->type != ST_JSON_OBJECT ||
	    st_json_get_int(v, "generation", &attempts.generation) < 0 ||
	    st_json_get_int(v, "transport", &attempts.transport) < 0 ||
	    st_json_get_int(v, "control", &attempts.control) < 0 ||
	    st_json_get_int(v, "failed", &attempts.failed) < 0) return false;
	c->upstream_attempts = attempts;
	c->has_upstream_attempts = true;
	return true;
}

static int gateway_event(st_llm_call *c)
{
	st_arena *a = st_arena_new(0);
	st_json *v = st_json_parse_opts(a, c->gateway_line.p, c->gateway_line.n, ST_JSON_MAX_DEPTH, MAX_EVENT);
	const char *type = st_json_get_str(v, "type");
	bool bad = !type;
	if (type && !strcmp(type, "delta")) {
		st_json *text = st_json_get(v, "text");
		const char *channel = st_json_get_str(v, "channel");
		if (!text || text->type != ST_JSON_STRING || !channel ||
		    (strcmp(channel, "text") && strcmp(channel, "thinking"))) bad = true;
		else emit_delta(c, channel, text->s, text->n);
	} else if (type && !strcmp(type, "tool")) {
		st_json *args = st_json_get(v, "args");
		st_part p = {.call_id = jstr(c, v, "call_id"), .name = jstr(c, v, "name")};
		if (!p.call_id.n || !p.name.n || !args || args->type != ST_JSON_OBJECT) bad = true;
		else if (gate_args(c, p.name.p, args->raw, args->raw_n, &p.args) == 0) emit_tool(c, &p);
	} else if (type && !strcmp(type, "done")) {
		st_json *done = st_json_get(v, "done"), *message = st_json_get(v, "message");
		st_json *parts = st_json_get(message, "parts");
		const char *model = st_json_get_str(done, "model"), *role = st_json_get_str(message, "role");
		const char *stop = st_json_get_str(done, "stop");
		if (!gateway_attempts(c, done) || !model || !st_config_valid_model(model) || !stop || !role || strcmp(role, "assistant") ||
		    !parts || parts->type != ST_JSON_ARRAY || parts->n > MAX_BLOCKS) bad = true;
		else {
			for (st_json *p = parts->child; p && !bad; p = p->next)
				if (gateway_part(c, p, add_part(c)) < 0) bad = true;
			if (!bad && !c->finished && !c->cancelled) {
				set_owned(&c->done_model, model); set_owned(&c->stop, stop);
				st_json *u = st_json_get(done, "usage");
				st_json_get_int(u, "input_tokens", &c->usage.input_tokens);
				st_json_get_int(u, "output_tokens", &c->usage.output_tokens);
				st_json_get_int(u, "cache_read_tokens", &c->usage.cache_read_tokens);
				st_json_get_int(u, "cache_write_tokens", &c->usage.cache_write_tokens);
				finish(c, NULL, NULL, false);
			}
		}
	} else if (type && !strcmp(type, "error")) {
		const char *code = st_json_get_str(v, "code"), *message = st_json_get_str(v, "message");
		if (!gateway_attempts(c, v) || !code || !message) bad = true;
		else finish(c, code, message, st_json_true(st_json_get(v, "retryable")));
	} else bad = true;
	if (bad && !c->finished && !c->cancelled)
		finish(c, E_STREAM, "invalid normalized gateway event", false);
	st_arena_free(a);
	return c->finished || c->cancelled;
}

static int gateway_feed(st_llm_call *c, const char *p, size_t n)
{
	while (n) {
		const char *nl = memchr(p, '\n', n);
		size_t take = nl ? (size_t)(nl - p) : n;
		if (take > MAX_EVENT - c->gateway_line.n) {
			st_seterr("gateway event exceeds size limit"); return -1;
		}
		st_buf_put(&c->gateway_line, p, take);
		if (!nl) break;
		if (c->gateway_line.n && gateway_event(c)) return 1;
		st_buf_reset(&c->gateway_line);
		n -= take + 1; p += take + 1;
	}
	return 0;
}

/* ---- HTTP callbacks ---- */

static void on_head(void *ud, const st_http_response *r)
{
	st_llm_call *c = ud;
	c->status = r->status;
	if (r->status == 200) {
		if (!c->gateway) {
			size_t n = 0;
			const char *provider = st_http_header_get(r, "x-sting-provider", &n);
			if (valid_provider_id(provider, n))
				c->actual_provider = st_xstrndup(provider, n);
		}
		c->streaming = true;
		st_sse_init(&c->sse, MAX_EVENT, on_sse, c);
	} else {
		c->retry_after_ns = retry_after(r);
	}
}

static void on_body(void *ud, const char *p, size_t n)
{
	st_llm_call *c = ud;
	if (!c->streaming) {
		if (c->errbody.n < MAX_ERR_BODY)
			st_buf_put(&c->errbody, p, n < MAX_ERR_BODY - c->errbody.n ? n : MAX_ERR_BODY - c->errbody.n);
		return;
	}
	c->depth++;
	int rc = c->gateway ? gateway_feed(c, p, n) : st_sse_feed(&c->sse, p, n);
	if (rc < 0 && !c->finished && !c->cancelled)
		finishf(c, E_STREAM, false, "%s", st_errmsg());
	c->depth--;
	if (c->free_pending && !c->depth)
		free_call(c);
}

static void gateway_done(void *ud, const char *err, st_http_stage stage)
{
	st_llm_call *c = ud;
	c->http = NULL;
	if (!c->streaming) {
		char message[2100];
		provider_message(&c->errbody, message, sizeof message);
		finish(c, E_HTTP, err ? err : message, false);
		return;
	}
	if (!err && c->gateway_line.n) {
		c->depth++;
		gateway_event(c);
		c->depth--;
		if (c->free_pending && !c->depth) { free_call(c); return; }
		if (c->finished || c->cancelled) return;
	}
	finish(c, err ? E_NETWORK : E_STREAM, err ? err : "gateway stream ended before done", false);
	(void)stage;
}

static void on_done(void *ud, const char *err, st_http_stage stage)
{
	st_llm_call *c = ud;
	c->http = NULL;
	if (c->finished || c->cancelled)
		return;
	if (!c->status) {
		/* nothing received: connect failures before a byte was sent retry */
		bool connect = stage == ST_HTTP_STAGE_CONNECT;
		if (connect && c->attempt < MAX_RETRIES) {
			schedule_retry(c, backoff(c->attempt));
			return;
		}
		finish(c, E_NETWORK, err ? err : "connection closed", connect);
		return;
	}
	if (!c->streaming) {
		http_failed(c);
		return;
	}
	if (err)
		finishf(c, E_STREAM, false, "%s", err);
	else
		finish(c, E_STREAM, "stream ended before the turn completed", false);
}

static void start_failed(st_loop *l, void *ud)
{
	st_llm_call *c = ud;
	if (c->finished || c->cancelled)
		return;
	finish(c, E_NETWORK, (const char *)c->errbody.p, false);
}

static void send_request(st_llm_call *c)
{
	c->status = 0;
	c->streaming = false;
	c->retry_after_ns = 0;
	st_buf_reset(&c->errbody);
	st_sse_free(&c->sse);
	memset(&c->sse, 0, sizeof c->sse);
	if (c->gateway) {
		st_buf body = {0};
		gateway_body(c, &body);
		st_http_handler h = {.ud = c, .on_head = on_head, .on_body = on_body, .on_done = gateway_done};
		c->http = st_auth_gateway_request(c->gateway_owner, c->loop, "/v1/sting/stream",
						body.p, body.n, &h, true);
		st_buf_free(&body);
		if (!c->http) {
			st_buf_puts(&c->errbody, st_errmsg());
			st_loop_defer(c->loop, start_failed, c);
		}
		return;
	}
	bool oauth = st_cred_oauth(&c->cred);
	char base[1024], url[1100];
	st_buf body = {0}, hdr = {0};
	if (!c->openai) {
		char betas[64];
		anthropic_body(c, &body, betas, sizeof betas);
		base_url("anthropic", base, sizeof base);
		snprintf(url, sizeof url, "%s/v1/messages", base);
		st_buf_puts(&hdr, "Content-Type: application/json\r\nanthropic-version: " ANTHROPIC_VERSION "\r\n");
		if (oauth) {
			st_buf_printf(&hdr,
				      "Authorization: Bearer %s\r\nAccept: application/json\r\n"
				      "anthropic-dangerous-direct-browser-access: true\r\nUser-Agent: " CLAUDE_CODE_UA
				      "\r\nx-app: cli\r\nanthropic-beta: " OAUTH_BETAS "%s%s\r\n",
				      c->cred.token, betas[0] ? "," : "", betas);
		} else {
			st_buf_printf(&hdr, "x-api-key: %s\r\nAccept: text/event-stream\r\nUser-Agent: sting\r\n",
				      c->cred.token);
			if (betas[0])
				st_buf_printf(&hdr, "anthropic-beta: %s\r\n", betas);
		}
	} else {
		c->codex = oauth;
		if (openai_body(c, &body) < 0) {
			char msg[512];
			snprintf(msg, sizeof msg, "%s", st_errmsg());
			finish(c, E_BAD, msg, false);
			st_buf_free(&body);
			return;
		}
		base_url(c->codex ? "codex" : "openai", base, sizeof base);
		snprintf(url, sizeof url, c->codex ? "%s/responses" : "%s/v1/responses", base);
		st_buf_printf(&hdr,
			      "Content-Type: application/json\r\nAccept: text/event-stream\r\nAuthorization: Bearer %s\r\n",
			      c->cred.token);
		if (!c->codex) {
			st_buf_puts(&hdr, "User-Agent: sting\r\n");
		} else {
			/* CDX model-provider/src/bearer_auth_provider.rs:33-42 (Authorization,
			 * ChatGPT-Account-ID), login/src/auth/default_client.rs:42, :152-171
			 * (originator, User-Agent); OpenAI-Beta for SSE per OMP
			 * ai/src/providers/openai-codex-responses.ts:4825-4895 and PIM
			 * api/openai-codex-responses.ts:1644-1680. */
			struct utsname u;
			const char *os = "linux", *arch = "unknown";
			if (uname(&u) == 0) {
				arch = !strcmp(u.machine, "x86_64")    ? "amd64"
				       : !strcmp(u.machine, "aarch64") ? "arm64"
								       : u.machine;
			}
			if (*c->cred.account_id)
				st_buf_printf(&hdr, "ChatGPT-Account-ID: %s\r\n", c->cred.account_id);
			st_buf_printf(&hdr,
				      "OpenAI-Beta: responses=experimental\r\noriginator: " CODEX_ORIGINATOR
				      "\r\nUser-Agent: " CODEX_ORIGINATOR "/0.0.0 (%s; %s) sting\r\n",
				      os, arch);
			/* "ChatGPT derives cache affinity from the Responses session-id"
			 * (llm/openai.go request): the same key as the header. */
			if (c->cache_key[0])
				st_buf_printf(&hdr, "session-id: %s\r\n", c->cache_key);
		}
	}
	st_http_request rq = {.method = "POST", .url = url, .headers = hdr.p, .body = body.p, .body_n = body.n,
			      .idle_timeout_ns = 600LL * 1000000000};
	st_http_handler h = {.ud = c, .on_head = on_head, .on_body = on_body, .on_done = on_done};
	c->http = st_http_start(c->loop, &rq, &h);
	st_secure_zero(hdr.p, hdr.n);
	st_buf_free(&hdr);
	st_buf_free(&body);
	if (!c->http) {
		st_buf_reset(&c->errbody);
		st_buf_puts(&c->errbody, st_errmsg());
		st_loop_defer(c->loop, start_failed, c);
	}
}

/* ---- public API ---- */

st_llm_call *st_llm_stream(st_loop *loop, const st_model_request *req, const st_llm_handler *h)
{
	const char *slash = req->model.p ? memchr(req->model.p, '/', req->model.n) : NULL;
	size_t pn = slash ? (size_t)(slash - req->model.p) : 0;
	bool openai = pn == 6 && !memcmp(req->model.p, "openai", 6);
	bool anthropic = pn == 9 && !memcmp(req->model.p, "anthropic", 9);
	if (!pn || !slash || slash + 1 == req->model.p + req->model.n) {
		st_seterr("llm: bad_request: model must be provider/<id>");
		return NULL;
	}
	if (memchr(req->model.p, '\0', req->model.n)) {
		st_seterr("llm: bad_request: model contains a NUL byte");
		return NULL;
	}
	bool gateway = (!openai && !anthropic) || getenv("STING_AUTH_GATEWAY_URL");
	const char *provider = openai ? "openai" : "anthropic";
	st_cred *v = NULL;
	size_t n = 0;
	if (!gateway && st_auth_sources(provider, &v, &n) < 0) {
		st_seterr("llm: auth: %s", st_errmsg());
		return NULL;
	}
	if (!gateway && !n) {
		st_seterr("llm: auth: no credential for %s: set %s, run `sting login %s`, or log in with %s", provider,
			  openai ? "OPENAI_API_KEY" : "ANTHROPIC_API_KEY", openai ? "codex" : "claude",
			  openai ? "the Codex CLI" : "Claude Code");
		st_creds_free(v, n);
		return NULL;
	}
	st_llm_call *c = st_xcalloc(1, sizeof *c);
	c->loop = loop;
	c->h = *h;
	c->openai = openai;
	c->gateway = gateway;
	c->model = st_xstrndup(slash + 1, (size_t)(req->model.p + req->model.n - slash - 1));
	c->arena = st_arena_new(8192);
	copy_request(c->arena, &c->req, req);
	if (gateway) {
		c->gateway_owner = st_auth_gateway_open(0);
		if (!c->gateway_owner) { free_call(c); return NULL; }
		send_request(c);
	} else {
		use_cred(c, &v[0]);
		st_creds_free(v, n);
		if (st_cred_expired(&c->cred, st_now_ns() / 1000000))
			c->auth = st_auth_refresh(loop, &c->cred, refreshed_cb, c);
		else
			send_request(c);
	}
	return c;
}

static void cancelled_task(st_loop *l, void *ud)
{
	st_llm_call *c = ud;
	c->depth--;
	c->cancelled = false; /* allow finish() to run */
	finish(c, E_CANCELLED, "cancelled", false);
}

void st_llm_cancel(st_llm_call *c)
{
	if (!c || c->finished || c->cancelled)
		return;
	c->cancelled = true;
	stop_io(c);
	c->depth++; /* keep c alive until the deferred finish */
	st_loop_defer(c->loop, cancelled_task, c);
}

/* ---- sting llm ---- */

typedef struct {
	st_loop *loop;
	st_llm_call *call;
	bool json, in_thinking;
	char op[ST_ID_LEN + 1];
	int rc;
	st_signals *signals;
	st_out *output;
	bool finished, cancelled, output_failed;
} cli;

static void cli_stop_if_ready(void *ud)
{
	cli *k = ud;
	if (k->finished && (k->cancelled || k->output_failed || !st_out_pending(k->output)))
		st_loop_stop(k->loop);
}

static void cli_output_error(void *ud, int error)
{
	cli *k = ud;
	k->output_failed = true;
	k->rc = 1;
	fprintf(stderr, "sting llm: stdout: %s\n", strerror(error));
	if (k->call) st_llm_cancel(k->call);
	cli_stop_if_ready(k);
}

static void cli_write(cli *k, const char *p, size_t n)
{
	st_out_write(k->output, p, n);
}

static void cli_puts(cli *k, const char *s)
{
	cli_write(k, s, strlen(s));
}

static void cli_envelope(cli *k, st_kind kind, const void *body)
{
	st_address from = {S("llm"), 0}, to = {S(""), 0};
	st_envelope *e = st_envelope_new(from, to, k->op, kind, body);
	st_buf b = {0};
	if (st_envelope_encode(e, &b) == 0)
		cli_write(k, b.p, b.n);
	else
		fprintf(stderr, "sting llm: %s\n", st_errmsg());
	st_buf_free(&b);
	st_envelope_destroy(e);
}

static void cli_delta(void *ud, const char *channel, const char *text, size_t n)
{
	cli *k = ud;
	if (k->json) {
		st_delta d = {S(channel), {(char *)text, n}};
		cli_envelope(k, ST_KIND_DELTA, &d);
		return;
	}
	bool thinking = !strcmp(channel, "thinking");
	if (thinking && !k->in_thinking)
		cli_puts(k, "\x1b[2m");
	else if (!thinking && k->in_thinking)
		cli_puts(k, "\x1b[0m\n");
	k->in_thinking = thinking;
	cli_write(k, text, n);
}

static void cli_tool(void *ud, const st_tool_call *t)
{
	cli *k = ud;
	if (k->json) {
		cli_envelope(k, ST_KIND_TOOL_CALL, t);
		return;
	}
	st_buf b = {0};
	st_buf_printf(&b, "\n⏺ %.*s %.*s\n", (int)t->name.n, t->name.p, (int)t->args.n, t->args.p);
	cli_write(k, b.p, b.n);
	st_buf_free(&b);
}

static void cli_finish(void *ud, const st_done *d, const st_message *m, const st_error *err)
{
	cli *k = ud;
	k->call = NULL;
	if (k->in_thinking && !k->json)
		cli_puts(k, "\x1b[0m");
	if (err) {
		if (k->json) {
			cli_envelope(k, ST_KIND_ERROR, err);
		} else {
			cli_puts(k, "\n");
			fprintf(stderr, "sting llm: llm: %.*s: %.*s\n", (int)err->code.n, err->code.p, (int)err->message.n,
				err->message.p);
		}
		k->rc = 1;
	} else if (k->json) {
		cli_envelope(k, ST_KIND_DONE, d);
		k->rc = k->output_failed ? 1 : 0;
	} else {
		cli_puts(k, "\n");
		fprintf(stderr, "[%.*s stop=%.*s in=%lld out=%lld cache_read=%lld cache_write=%lld]\n", (int)d->model.n,
			d->model.p, (int)d->stop.n, d->stop.p, (long long)d->usage.input_tokens,
			(long long)d->usage.output_tokens, (long long)d->usage.cache_read_tokens,
			(long long)d->usage.cache_write_tokens);
		k->rc = k->output_failed ? 1 : 0;
	}
	k->finished = true;
	if (!k->cancelled) st_out_flush(k->output);
	cli_stop_if_ready(k);
}

static void on_cli_signal(st_loop *l, int fd, uint32_t ev, void *ud)
{
	cli *k = ud;
	int sig, result;
	bool cancel = false;
	while ((result = st_signals_next(k->signals, &sig)) == 1)
		cancel = true;
	if (result < 0) {
		fprintf(stderr, "sting llm: cannot read signals: %s\n", strerror(errno));
		cancel = true;
	}
	if (cancel) { k->cancelled = true; k->rc = 1; }
	if (cancel && k->call)
		st_llm_cancel(k->call);
	cli_stop_if_ready(k);
}

static void print_rss(const char *when)
{
#if defined(__APPLE__)
	int64_t rss, peak;
	if (st_memory_sample(&rss, &peak) < 0) {
		fprintf(stderr, "[rss %s: self sample unavailable: %s]\n", when, st_errmsg());
		return;
	}
	fprintf(stderr, "[rss %s: resident_size=%lld KiB ru_maxrss=%lld KiB; self only, excludes helpers/VM; sources: %s; %s]\n",
		when, (long long)rss, (long long)peak, ST_MEMORY_RSS_SOURCE, ST_MEMORY_PEAK_SOURCE);
#else
	FILE *f = fopen("/proc/self/status", "r");
	if (!f)
		return;
	char line[256], rss[64] = "?", hwm[64] = "?", anon[64] = "?", file[64] = "?";
	while (fgets(line, sizeof line, f)) {
		if (!strncmp(line, "VmRSS:", 6))
			sscanf(line + 6, " %63[^\n]", rss);
		else if (!strncmp(line, "VmHWM:", 6))
			sscanf(line + 6, " %63[^\n]", hwm);
		else if (!strncmp(line, "RssAnon:", 8))
			sscanf(line + 8, " %63[^\n]", anon);
		else if (!strncmp(line, "RssFile:", 8))
			sscanf(line + 8, " %63[^\n]", file);
	}
	fclose(f);
	fprintf(stderr, "[rss %s: VmRSS=%s VmHWM=%s RssAnon=%s RssFile=%s]\n", when, rss, hwm, anon, file);
#endif
}

static const char *flag_value(int argc, char **argv, int *i, const char *name)
{
	size_t l = strlen(name);
	if (!strncmp(argv[*i], name, l) && argv[*i][l] == '=')
		return argv[*i] + l + 1;
	if (!strcmp(argv[*i], name) && *i + 1 < argc)
		return argv[++*i];
	return NULL;
}

int cmd_llm(int argc, char **argv)
{
	const char *model = st_config_current()->model, *system = "";
	int64_t max_tokens = 1024;
	bool json = false, thinking = false, rss = false;
	st_buf prompt = {0};
	for (int i = 1; i < argc; i++) {
		const char *v;
		const char *a = argv[i];
		if (!strcmp(a, "--json") || !strcmp(a, "-json"))
			json = true;
		else if (!strcmp(a, "--thinking") || !strcmp(a, "-thinking"))
			thinking = true;
		else if (!strcmp(a, "--rss"))
			rss = true;
		else if ((v = flag_value(argc, argv, &i, "--model")) || (v = flag_value(argc, argv, &i, "-model")))
			model = v;
		else if ((v = flag_value(argc, argv, &i, "--system")) || (v = flag_value(argc, argv, &i, "-system")))
			system = v;
		else if ((v = flag_value(argc, argv, &i, "--max-tokens")) ||
			 (v = flag_value(argc, argv, &i, "-max-tokens")))
			max_tokens = atoll(v);
		else if (a[0] == '-' && a[1] && strcmp(a, "--")) {
			fprintf(stderr, "sting llm: unknown flag %s\n", a);
			st_buf_free(&prompt);
			return 2;
		} else {
			if (!strcmp(a, "--") && ++i >= argc)
				break;
			if (prompt.n)
				st_buf_putc(&prompt, ' ');
			st_buf_puts(&prompt, argv[i]);
		}
	}
	if (!prompt.n) {
		fprintf(stderr, "usage: sting llm [--model provider/id] [--json] [--system s] [--max-tokens n] "
				"[--thinking] [--rss] \"prompt\"\n");
		return 2;
	}
	cli k = {.json = json, .rc = 1};
	st_new_id(k.op);
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGINT);
	sigaddset(&set, SIGTERM);
	sigaddset(&set, SIGHUP);
	k.signals = st_signals_new(&set);
	if (!k.signals) {
		fprintf(stderr, "sting llm: cannot own signals: %s\n", strerror(errno));
		st_buf_free(&prompt);
		return 1;
	}
	k.loop = st_loop_new();
	if (st_loop_add_fd(k.loop, st_signals_fd(k.signals), ST_EV_READ, on_cli_signal, &k) < 0) {
		fprintf(stderr, "sting llm: cannot watch signals: %s\n", st_errmsg());
		goto cleanup;
	}
	k.output = st_out_new(k.loop, STDOUT_FILENO);
	st_out_protect_pipe(k.output);
	st_out_on_error(k.output, cli_output_error, &k);
	st_out_on_drain(k.output, cli_stop_if_ready, &k);
	if (st_out_error(k.output)) goto cleanup;
	st_part part = {.type = S("text"), .text = {prompt.p, prompt.n}};
	st_message msg = {.role = S("user"), .parts = &part, .n_parts = 1};
	st_model_request req = {.model = S(model), .system = S(system), .messages = &msg, .n_messages = 1,
				.max_tokens = max_tokens, .thinking = thinking};
	st_llm_handler h = {.ud = &k, .on_delta = cli_delta, .on_tool = cli_tool, .on_finish = cli_finish};
	if (rss)
		print_rss("idle before request");
	k.call = st_llm_stream(k.loop, &req, &h);
	if (!k.call) {
		fprintf(stderr, "sting llm: %s\n", st_errmsg());
	} else {
		st_loop_run(k.loop);
		if (rss)
			print_rss("after call");
	}
cleanup:
	st_out_free(k.output);
	st_loop_del_fd(k.loop, st_signals_fd(k.signals));
	st_loop_free(k.loop);
	if (st_signals_close(k.signals, true) < 0) {
		fprintf(stderr, "sting llm: cannot release signals: %s\n", strerror(errno));
		k.rc = 1;
	}
	st_buf_free(&prompt);
	return k.rc;
}
