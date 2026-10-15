/* proxy.c - `sting proxy`: public native adapters plus delegated custom
 * auth-engine transports on the event loop (spec/protocol.md section 7).
 *
 *   POST /v1/messages   Anthropic-compatible, forwarded with injected credentials
 *   POST /v1/responses  OpenAI-compatible (API key -> api.openai.com,
 *                       ChatGPT login -> the Codex backend)
 *   POST /v1/chat/completions, /v1/sting/stream, /v1/pi/stream: gateway passthrough
 *   GET  /v1/usage      running token totals per actual selected provider/account
 *   GET  /v1/requests   per-request log, ?since=<seq> (ring of the last 100k)
 *
 * Public Messages/Responses retain native account rotation, raw wire streaming,
 * Anthropic OAuth identity and Codex shaping/final-item assembly. Credentials
 * are access-only helper resolutions; all login/refresh remains in sting-auth.
 * Nonnative/custom models, chat/normalized streams and explicitly configured
 * remote gateways delegate upstream transport and durable helper scheduling.
 *
 * Bodies stream through unbuffered with backpressure and cancellation.
 * Native accounts use --per-account concurrency and bounded pre-stream retries.
 * Nonempty browser Origin headers are denied, including on loopback. Loopback
 * is the default; another
 * --listen (proxy.listen) address requires `Authorization: Bearer <proxy
 * token>` (--token or STING_PROXY_TOKEN, else a random token printed at
 * startup). Upstreams are the providers.*.base_url of the configuration.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <unistd.h>

#include "cmd.h"
#include "sting/auth.h"
#include "sting/auth_helper.h"
#include "sting/config.h"
#include "sting/http.h"
#include "sting/json.h"
#include "sting/loop.h"
#include "sting/types.h"

#define MAX_HEAD (64u << 10)
#define MAX_BODY (32u << 20)
#define MAX_PENDING_OUT (1u << 20)
#define MAX_USAGE_JSON (4u << 20)
#define MAX_QUEUE 256
#define MAX_ATTEMPTS 3

/* Same values as src/llm.c (sources cited there). */
#define ANTHROPIC_VERSION "2023-06-01"
#define CLAUDE_CODE_IDENTITY "You are Claude Code, Anthropic's official CLI for Claude."
#define CLAUDE_CODE_UA "claude-cli/2.1.280 (external, cli)"
#define OAUTH_BETAS "claude-code-20250219,oauth-2025-04-20"
#define CODEX_ORIGINATOR "codex_cli_rs"

typedef struct account account;
struct account {
	account *next;
	char *provider;
	char *source;
	char *credential_id; /* durable row identity; source alone need not be unique */
	char *token; /* last token seen (to detect rotation) */
	int inflight;
	char *account_id;      /* ChatGPT account id or "" */
	int prio;              /* index in the resolver's priority order */
	int64_t backoff_until; /* mono ns */
	int strikes;           /* consecutive 429s */
	int64_t requests, errors, in, out, cache_read, cache_write;
};

/* One finished client request (GET /v1/requests). Strings are interned. */
typedef struct {
	uint64_t seq;
	int64_t start_ns, end_ns, first_byte_ns;
	const char *provider, *account, *model, *path;
	bool stream;
	int status;
	int64_t in, out, cache_read, cache_write;
	st_upstream_attempts upstream_attempts;
	bool has_upstream_attempts;
} req_log;

#define MAX_LOG 100000
#define MAX_INTERN 4096

typedef struct conn conn;
typedef struct {
	st_loop *loop;
	int lfd;
	char token[128]; /* "" = no proxy auth */
	int concurrency;
	account *accounts;
	unsigned rr[2];
	conn *queue[MAX_QUEUE];
	size_t nqueue;
	size_t n_gateway;
	uint64_t wake_timer;
	/* request log: ring of the last MAX_LOG entries, grown on demand */
	req_log *log;
	size_t log_n, log_cap, log_head; /* log_head: oldest entry once full */
	uint64_t seq;
	char **interned;
	size_t n_interned;
} proxy;

struct conn {
	proxy *p;
	int fd;
	bool watching;
	uint32_t ev;
	st_buf in;           /* request head + body */
	size_t head_len, body_len;
	char method[8], target[2048];
	int provider; /* wire schema only: 0 Messages, 1 Responses/Chat; not gateway identity */
	bool gateway;
	bool gateway_counted;
	st_auth_gateway *gateway_owner;
	char *gateway_provider; /* owned actual identity; never subject to log interning limits */
	bool queued;
	int attempts;
	bool refreshed;
	account *acct;
	account *last; /* last account used (request log) */
	st_cred cred;
	st_http *up;
	st_auth_op *auth;
	int status;
	bool streaming; /* response head sent to the client */
	st_buf out;
	size_t out_off;
	bool upstream_done, paused;
	int64_t retry_after_ns;
	st_buf errbuf; /* body of a retried upstream error */
	/* usage accounting */
	int sse_mode; /* 2 NDJSON, 1 SSE, 0 JSON, -1 sniff */
	bool usage_overflow;
	st_sse sse;
	st_buf json;
	st_usage usage;
	st_upstream_attempts upstream_attempts;
	bool has_upstream_attempts;
	bool counted; /* usage added to the account totals */
	/* request log */
	bool is_api;
	int64_t start_ns, first_byte_ns, end_ns;
	int client_status;
	char *model; /* owned routing identity, independent of bounded request logs */
	const char *path;
	bool stream_req;
	/* Only native nonstreaming Codex requests assemble raw final items. */
	bool assemble, collecting;
	st_buf items, final, failure;
};

static void conn_close(conn *c);
static void account_usage(conn *c);
static void dispatch(proxy *p);
static void forward(conn *c);
static void forward_gateway(conn *c);

/* ---- accounts ---- */

static account *account_for(proxy *p, const char *provider, const char *source, size_t source_n,
			    const char *credential_id)
{
	const char *id = credential_id ? credential_id : "";
	for (account *a = p->accounts; a; a = a->next)
		if (!strcmp(a->provider, provider) && !strcmp(a->credential_id, id) &&
		    (*id || (strlen(a->source) == source_n && !memcmp(a->source, source, source_n))))
			return a;
	account *a = st_xcalloc(1, sizeof *a);
	a->provider = st_xstrndup(provider, strlen(provider));
	a->source = st_xstrndup(source, source_n);
	a->credential_id = st_xstrndup(id, strlen(id));
	a->token = st_xstrndup("", 0);
	a->account_id = st_xstrndup("", 0);
	account **tail = &p->accounts;
	while (*tail)
		tail = &(*tail)->next;
	*tail = a;
	return a;
}

/* Pick the next usable account round-robin. 1 picked, 0 all busy (wait),
 * -1 no credential at all. */
static int pick(conn *c)
{
	proxy *p = c->p;
	const char *prov = c->provider ? "openai" : "anthropic";
	st_cred *v = NULL;
	size_t n = 0;
	if (st_auth_sources(prov, &v, &n) < 0 || !n) {
		st_creds_free(v, n);
		return -1;
	}
	int64_t now = st_mono_ns();
	for (size_t k = 0; k < n; k++) {
		size_t i = (p->rr[c->provider] + k) % n;
		account *a = account_for(p, v[i].provider, v[i].source, strlen(v[i].source), v[i].credential_id);
		a->prio = (int)i;
		free(a->account_id);
		a->account_id = st_xstrndup(v[i].account_id, strlen(v[i].account_id));
		if (a->inflight >= p->concurrency || a->backoff_until > now)
			continue;
		p->rr[c->provider] = (unsigned)(i + 1);
		c->acct = c->last = a;
		a->inflight++;
		st_cred_clear(&c->cred);
		st_cred_copy(&c->cred, &v[i]);
		free(a->token);
		a->token = st_xstrndup(v[i].token, strlen(v[i].token));
		st_creds_free(v, n);
		return 1;
	}
	st_creds_free(v, n);
	return 0;
}

static void release_account(conn *c)
{
	if (c->acct) {
		c->acct->inflight--;
		c->acct = NULL;
		dispatch(c->p);
	}
}

/* ---- client I/O ---- */

static void on_client(st_loop *l, int fd, uint32_t ev, void *ud);

static void client_watch(conn *c, uint32_t ev)
{
	if (c->watching && c->ev == ev)
		return;
	if (!c->watching) {
		st_loop_add_fd(c->p->loop, c->fd, ev, on_client, c);
		c->watching = true;
	} else {
		st_loop_mod_fd(c->p->loop, c->fd, ev);
	}
	c->ev = ev;
}

/* Write what is pending; returns false when the connection was closed. */
static bool flush_out(conn *c)
{
	while (c->out_off < c->out.n) {
		ssize_t w = send(c->fd, c->out.p + c->out_off, c->out.n - c->out_off, MSG_NOSIGNAL);
		if (w < 0 && (errno == EAGAIN || errno == EINTR))
			break;
		if (w < 0) {
			conn_close(c);
			return false;
		}
		c->out_off += (size_t)w;
	}
	if (c->out_off == c->out.n) {
		st_buf_reset(&c->out);
		c->out_off = 0;
		if (c->upstream_done) {
			conn_close(c);
			return false;
		}
		if (c->paused && c->up) {
			c->paused = false;
			st_http_pause(c->up, false);
		}
		client_watch(c, ST_EV_READ);
	} else {
		client_watch(c, ST_EV_READ | ST_EV_WRITE);
	}
	return true;
}

static void send_simple(conn *c, int status, const char *reason, const char *ctype, const char *body)
{
	c->client_status = status;
	c->end_ns = st_now_ns();
	if (*body && !c->first_byte_ns)
		c->first_byte_ns = c->end_ns;
	st_buf_printf(&c->out,
		      "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s", status,
		      reason, ctype, strlen(body), body);
	c->streaming = true;
	c->upstream_done = true;
	flush_out(c);
}

/* {"type":"error","error":{type,message}} (oh-my-pi packages/ai/src/
 * providers/anthropic-messages-server.ts:940-948), on both endpoints as
 * proxy/proxy.go writeErr does. */
static void send_error(conn *c, int status, const char *reason, const char *type, const char *msg)
{
	st_buf b = {0};
	st_jw w;
	st_jw_init(&w, &b);
	st_jw_obj(&w);
	st_jw_key(&w, "type");
	st_jw_cstr(&w, "error");
	st_jw_key(&w, "error");
	st_jw_obj(&w);
	st_jw_key(&w, "type");
	st_jw_cstr(&w, type);
	st_jw_key(&w, "message");
	st_jw_cstr(&w, msg);
	st_jw_end_obj(&w);
	st_jw_end_obj(&w);
	send_simple(c, status, reason, "application/json", b.p);
	st_buf_free(&b);
}

static void unqueue(conn *c)
{
	proxy *p = c->p;
	for (size_t i = 0; i < p->nqueue; i++)
		if (p->queue[i] == c) {
			memmove(&p->queue[i], &p->queue[i + 1], (p->nqueue - i - 1) * sizeof *p->queue);
			p->nqueue--;
			break;
		}
	c->queued = false;
}

/* Interned copy of s[0..n) for the request log (bounded table; very many
 * distinct model names collapse into "(other)"). */
static const char *intern(proxy *p, const char *s, size_t n)
{
	for (size_t i = 0; i < p->n_interned; i++)
		if (strlen(p->interned[i]) == n && !memcmp(p->interned[i], s, n))
			return p->interned[i];
	if (p->n_interned == MAX_INTERN)
		return "(other)";
	if (!(p->n_interned & (p->n_interned - 1)))
		p->interned = st_xrealloc(p->interned, (p->n_interned ? p->n_interned * 2 : 8) * sizeof *p->interned);
	p->interned[p->n_interned] = st_xstrndup(s, n);
	return p->interned[p->n_interned++];
}

/* One entry per client POST to /v1/messages or /v1/responses; seq is
 * assigned when the request ends so ?since=<seq> never skips one. */
static void log_request(conn *c)
{
	proxy *p = c->p;
	req_log *e;
	if (p->log_n < MAX_LOG) {
		if (p->log_n == p->log_cap) {
			p->log_cap = p->log_cap ? p->log_cap * 2 : 256;
			if (p->log_cap > MAX_LOG)
				p->log_cap = MAX_LOG;
			p->log = st_xrealloc(p->log, p->log_cap * sizeof *p->log);
		}
		e = &p->log[p->log_n++];
	} else {
		e = &p->log[p->log_head];
		p->log_head = (p->log_head + 1) % MAX_LOG;
	}
	*e = (req_log){
		.seq = ++p->seq,
		.start_ns = c->start_ns,
		.end_ns = c->end_ns ? c->end_ns : st_now_ns(),
		.first_byte_ns = c->first_byte_ns,
		.provider = c->gateway_provider ? intern(p, c->gateway_provider, strlen(c->gateway_provider)) :
			c->last ? c->last->provider : c->provider ? "openai" : "anthropic",
		.account = c->last ? c->last->source : "",
		.model = c->model ? intern(p, c->model, strlen(c->model)) : "",
		.path = c->path ? c->path : "",
		.stream = c->stream_req,
		.status = c->client_status,
		.in = c->usage.input_tokens,
		.out = c->usage.output_tokens,
		.cache_read = c->usage.cache_read_tokens,
		.cache_write = c->usage.cache_write_tokens,
		.upstream_attempts = c->upstream_attempts,
		.has_upstream_attempts = c->has_upstream_attempts,
	};
}

static void conn_close(conn *c)
{
	/* A client that read the final event and hung up before the upstream
	 * connection closed still consumed tokens: count them. */
	if (c->streaming)
		account_usage(c);
	if (c->is_api)
		log_request(c);
	if (c->queued)
		unqueue(c);
	if (c->up)
		st_http_cancel(c->up);
	c->up = NULL;
	st_auth_gateway_close(c->gateway_owner);
	c->gateway_owner = NULL;
	if (c->auth) st_auth_cancel(c->auth);
	c->auth = NULL;
	if (c->gateway_counted)
		c->p->n_gateway--;
	if (c->watching)
		st_loop_del_fd(c->p->loop, c->fd);
	close(c->fd);
	account *a = c->acct;
	proxy *p = c->p;
	c->acct = NULL;
	st_buf_free(&c->in);
	st_buf_free(&c->out);
	st_buf_free(&c->errbuf);
	st_buf_free(&c->json);
	st_buf_free(&c->items);
	st_buf_free(&c->final);
	st_buf_free(&c->failure);
	free(c->model);
	free(c->gateway_provider);
	st_sse_free(&c->sse);
	explicit_bzero(c->cred.token ? c->cred.token : (char *)"", c->cred.token ? strlen(c->cred.token) : 0);
	st_cred_clear(&c->cred);
	free(c);
	if (a) {
		a->inflight--;
		dispatch(p);
	}
}

/* ---- usage accounting ---- */

static void take_usage(st_usage *u, const st_json *j, bool openai)
{
	int64_t v;
	if (!j || j->type != ST_JSON_OBJECT)
		return;
	if (st_json_get_int(j, "input_tokens", &v) == 0)
		u->input_tokens = v;
	if (st_json_get_int(j, "output_tokens", &v) == 0)
		u->output_tokens = v;
	if (st_json_get_int(j, "cache_read_tokens", &v) == 0)
		u->cache_read_tokens = v;
	if (st_json_get_int(j, "cache_write_tokens", &v) == 0)
		u->cache_write_tokens = v;
	if (st_json_get_int(j, "prompt_tokens", &v) == 0) {
		u->input_tokens = v;
		st_json *details = st_json_get(j, "prompt_tokens_details");
		if (st_json_get_int(details, "cached_tokens", &v) == 0) {
			u->cache_read_tokens = v;
			u->input_tokens -= v;
		}
	}
	if (st_json_get_int(j, "completion_tokens", &v) == 0)
		u->output_tokens = v;
	if (!openai) {
		if (st_json_get_int(j, "cache_read_input_tokens", &v) == 0)
			u->cache_read_tokens = v;
		if (st_json_get_int(j, "cache_creation_input_tokens", &v) == 0)
			u->cache_write_tokens = v;
		return;
	}
	st_json *d = st_json_get(j, "input_tokens_details");
	if (st_json_get_int(d, "cached_tokens", &v) == 0) {
		u->cache_read_tokens = v;
		u->input_tokens -= v; /* cached tokens are part of input_tokens */
	}
	if (st_json_get_int(d, "cache_write_tokens", &v) == 0)
		u->cache_write_tokens = v;
}


/* Preserve raw terminal items; no SDK normalization on public Responses. */
static void collect_event(conn *c, const char *type, const st_json *ev)
{
	if (!strcmp(type, "response.output_item.done")) {
		st_json *item = st_json_get(ev, "item");
		int64_t index = 0;
		st_json_get_int(ev, "output_index", &index);
		if (item && c->items.n < MAX_USAGE_JSON) {
			st_buf_printf(&c->items, "%lld\t", (long long)index);
			st_json_compact(&c->items, item->raw, item->raw_n);
			st_buf_putc(&c->items, '\n');
		}
	} else if (!strcmp(type, "response.failed") && !c->failure.n) {
		take_usage(&c->usage, st_json_get(st_json_get(ev, "response"), "usage"), true);
		st_json *error = st_json_get(st_json_get(ev, "response"), "error");
		if (error && error->type == ST_JSON_OBJECT)
			st_json_compact(&c->failure, error->raw, error->raw_n);
		else
			st_buf_puts(&c->failure, "{\"type\":\"server_error\",\"message\":\"response failed\"}");
	} else if (!strcmp(type, "error") && !c->failure.n) {
		st_jw w;
		st_jw_init(&w, &c->failure);
		st_jw_obj(&w);
		st_jw_key(&w, "type"); st_jw_cstr(&w, "server_error");
		st_jw_key(&w, "code");
		st_json *code = st_json_get(ev, "code");
		if (code) st_jw_raw(&w, code->raw, code->raw_n);
		else st_jw_null(&w);
		st_jw_key(&w, "message");
		const char *message = st_json_get_str(ev, "message");
		st_jw_cstr(&w, message ? message : "");
		st_jw_end_obj(&w);
	}
}

static int usage_event(void *ud, const char *event, const char *data, size_t n)
{
	conn *c = ud;
	/* Ordinary text deltas cannot contribute usage; escaped keys remain eligible. */
	if (!c->collecting && !memchr(data, '\\', n) && !memmem(data, n, "\"usage\"", 7) &&
	    !(c->gateway && c->sse_mode == 2 && memmem(data, n, "\"upstream_attempts\"", 19)))
		return 0;
	st_arena *a = st_arena_new(n + 512);
	st_json *ev = st_json_parse(a, data, n);
	const char *t = st_json_get_str(ev, "type");
	/* Final body facts, not accepted-header snapshots. Error frames need not
	 * contain usage; a logical request may have rotated among account rows. */
	if (c->gateway && c->sse_mode == 2 && t && (!strcmp(t, "done") || !strcmp(t, "error"))) {
		const st_json *terminal = !strcmp(t, "done") ? st_json_get(ev, "done") : ev;
		const st_json *summary = st_json_get(terminal, "upstream_attempts");
		st_upstream_attempts counts;
		if (summary && summary->type == ST_JSON_OBJECT &&
		    st_json_get_int(summary, "generation", &counts.generation) == 0 &&
		    st_json_get_int(summary, "transport", &counts.transport) == 0 &&
		    st_json_get_int(summary, "control", &counts.control) == 0 &&
		    st_json_get_int(summary, "failed", &counts.failed) == 0) {
			c->upstream_attempts = counts;
			c->has_upstream_attempts = true;
		}
	}
	if (t && !strcmp(t, "done")) {
		st_json *done = st_json_get(ev, "done");
		take_usage(&c->usage, st_json_get(done, "usage"), false);
		const char *model = st_json_get_str(done, "model");
		if (model && st_config_valid_model(model)) {
			free(c->model);
			c->model = st_xstrndup(model, strlen(model));
			free(c->gateway_provider);
			c->gateway_provider = st_xstrndup(model, (size_t)(strchr(model, '/') - model));
		}
	} else if (t && c->provider == 0) {
		/* streaming.md: message_start.message.usage, message_delta.usage (cumulative) */
		if (!strcmp(t, "message_start"))
			take_usage(&c->usage, st_json_get(st_json_get(ev, "message"), "usage"), false);
		else if (!strcmp(t, "message_delta"))
			take_usage(&c->usage, st_json_get(ev, "usage"), false);
	} else if (t && (!strcmp(t, "response.completed") || !strcmp(t, "response.incomplete"))) {
		st_json *r = st_json_get(ev, "response");
		take_usage(&c->usage, st_json_get(r, "usage"), true);
		if (c->collecting && r && r->type == ST_JSON_OBJECT) {
			st_buf_reset(&c->final);
			st_buf_put(&c->final, r->raw, r->raw_n);
		}
	} else if (t && c->collecting) {
		collect_event(c, t, ev);
	}
	if (!t)
		take_usage(&c->usage, st_json_get(ev, "usage"), c->provider == 1);
	st_arena_free(a);
	return 0;
}

static void account_usage(conn *c)
{
	account *a = c->acct;
	if (c->counted)
		return;
	c->counted = true;
	if (c->json.n && c->sse_mode == 2) {
		if (!c->usage_overflow) usage_event(c, "", c->json.p, c->json.n);
	} else if (c->json.n) { /* non-streaming JSON response: top-level usage */
		st_arena *ar = st_arena_new(c->json.n + 512);
		st_json *v = st_json_parse(ar, c->json.p, c->json.n);
		take_usage(&c->usage, st_json_get(v, "usage"), c->provider == 1);
		st_arena_free(ar);
	}
	if (!a) return;
	a->in += c->usage.input_tokens;
	a->out += c->usage.output_tokens;
	a->cache_read += c->usage.cache_read_tokens;
	a->cache_write += c->usage.cache_write_tokens;
}

/* ---- upstream ---- */

static bool hop_by_hop(const char *name, size_t n)
{
	static const char *const hop[] = {"connection", "keep-alive", "transfer-encoding", "content-length",
					  "te", "trailer", "upgrade", "proxy-authenticate", "proxy-authorization"};
	for (size_t i = 0; i < ST_ARRAY_LEN(hop); i++)
		if (strlen(hop[i]) == n && !strncasecmp(hop[i], name, n))
			return true;
	return false;
}

static bool valid_provider_id(const char *value, size_t n)
{
	if (!value || !n) return false;
	for (size_t i = 0; i < n; i++) {
		unsigned char b = (unsigned char)value[i];
		if (!((b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') ||
		      (b >= '0' && b <= '9') || b == '-' || b == '_' || b == '.')) return false;
	}
	return true;
}

static bool safe_header_value(const char *value, size_t n)
{
	if (!value) return false;
	for (size_t i = 0; i < n; i++)
		if ((unsigned char)value[i] < 0x20 || (unsigned char)value[i] == 0x7f) return false;
	return true;
}

static void up_head(void *ud, const st_http_response *r)
{
	conn *c = ud;
	c->status = r->status;
	size_t pn = 0, an = 0;
	const char *provider = st_http_header_get(r, "x-sting-provider", &pn);
	const char *source = st_http_header_get(r, "x-sting-account", &an);
	if (valid_provider_id(provider, pn)) {
		free(c->gateway_provider);
		c->gateway_provider = st_xstrndup(provider, pn);
		if (c->gateway && an && safe_header_value(source, an)) {
			c->acct = c->last = account_for(c->p, c->gateway_provider, source, an, NULL);
			c->acct->inflight++;
			c->acct->requests++;
		}
	}
	account *a = c->acct;
	bool retry_status = r->status == 429 || r->status == 529;
	if (!c->gateway && (retry_status || (r->status == 401 && st_cred_oauth(&c->cred) && !c->refreshed))) {
		/* decide in up_done; remember retry-after (seconds) for the account */
		size_t n;
		const char *v = st_http_header_get(r, "retry-after", &n);
		c->retry_after_ns = v ? (int64_t)(atof(v) * 1e9) : 0;
		if (r->status == 429 && a) {
			int64_t wait = c->retry_after_ns;
			if (wait <= 0) {
				int k = a->strikes < 6 ? a->strikes : 6;
				wait = (1000000000LL) << k; /* 1 s, 2 s, ... 64 s */
			}
			a->strikes++;
			a->backoff_until = st_mono_ns() + wait;
		}
		if (c->attempts + 1 < MAX_ATTEMPTS || r->status == 401)
			return; /* body collected into errbuf, then retried */
	}
	if (a && r->status / 100 == 2)
		a->strikes = 0;
	if (a && r->status / 100 != 2)
		a->errors++;
	size_t ctn = 0;
	const char *ct = st_http_header_get(r, "content-type", &ctn);
	/* Sniff legacy upstreams that omit Content-Type. */
	c->sse_mode = !ct ? -1 : ctn >= 17 && !strncasecmp(ct, "text/event-stream", 17);
	if (c->gateway && ((c->path && !strcmp(c->path, "/v1/sting/stream")) ||
			      (ct && ctn >= 20 && !strncasecmp(ct, "application/x-ndjson", 20))))
		c->sse_mode = 2;
	st_sse_init(&c->sse, 4u << 20, usage_event, c);
	/* Response headers worth passing on (proxy/proxy.go try): content type,
	 * retry hints, request ids, rate-limit state; plus the account used. */
	st_buf hdr = {0};
	for (size_t i = 0; i < r->n_headers; i++) {
		const st_http_header *h = &r->headers[i];
		static const char *const keep[] = {"content-type", "retry-after", "retry-after-ms", "request-id",
						   "x-request-id", "openai-processing-ms", "x-sting-account", "x-sting-provider"};
		static const char *const keep_prefix[] = {"anthropic-ratelimit-", "x-ratelimit-", "x-codex-"};
		bool ok = false;
		for (size_t k = 0; k < ST_ARRAY_LEN(keep) && !ok; k++)
			ok = strlen(keep[k]) == h->name_n && !strncasecmp(keep[k], h->name, h->name_n);
		for (size_t k = 0; k < ST_ARRAY_LEN(keep_prefix) && !ok; k++)
			ok = h->name_n > strlen(keep_prefix[k]) &&
			     !strncasecmp(keep_prefix[k], h->name, strlen(keep_prefix[k]));
		if (h->name_n == 16 && !strncasecmp(h->name, "x-sting-provider", 16))
			continue; /* emit exactly one validated actual identity below */
		if (!c->gateway && h->name_n == 15 && !strncasecmp(h->name, "x-sting-account", 15))
			continue;
		if (!ok || (c->assemble && h->name_n == 12 && !strncasecmp(h->name, "content-type", 12)))
			continue;
		st_buf_put(&hdr, h->name, h->name_n);
		st_buf_put(&hdr, ": ", 2);
		st_buf_put(&hdr, h->value, h->value_n);
		st_buf_put(&hdr, "\r\n", 2);
	}
	if (a && !c->gateway && safe_header_value(a->source, strlen(a->source)))
		st_buf_printf(&hdr, "X-Sting-Account: %s\r\n", a->source);
	const char *actual = c->gateway_provider ? c->gateway_provider : c->cred.provider;
	if (actual && valid_provider_id(actual, strlen(actual)))
		st_buf_printf(&hdr, "X-Sting-Provider: %s\r\n", actual);
	if (c->assemble && r->status / 100 == 2) {
		c->collecting = true;
		st_buf_free(&c->errbuf);
		c->errbuf = hdr;
		return;
	}
	c->streaming = true;
	c->client_status = r->status;
	st_buf_printf(&c->out, "HTTP/1.1 %d %s\r\n", r->status, r->status / 100 == 2 ? "OK" : "Upstream");
	st_buf_put(&c->out, hdr.p, hdr.n);
	st_buf_free(&hdr);
	st_buf_puts(&c->out, "Connection: close\r\n\r\n");
	flush_out(c);
}

static void up_body(void *ud, const char *p, size_t n)
{
	conn *c = ud;
	if (c->collecting) {
		if (st_sse_feed(&c->sse, p, n) < 0 && !c->failure.n)
			st_buf_puts(&c->failure, "{\"type\":\"server_error\",\"message\":\"upstream event too large\"}");
		return;
	}
	if (!c->streaming) {
		if (c->errbuf.n + n <= (64u << 10))
			st_buf_put(&c->errbuf, p, n);
		return;
	}
	if (c->sse_mode < 0) {
		size_t i = 0;
		while (i < n && strchr(" \t\r\n", p[i]))
			i++;
		if (i < n)
			c->sse_mode = p[i] != '{' && p[i] != '[';
	}
	if (c->sse_mode == 2) {
		size_t offset = 0;
		while (offset < n) {
			const char *nl = memchr(p + offset, '\n', n - offset);
			size_t take = nl ? (size_t)(nl - p - offset) : n - offset;
			if (take > MAX_USAGE_JSON - c->json.n) c->usage_overflow = true;
			if (!c->usage_overflow) st_buf_put(&c->json, p + offset, take);
			if (!nl) break;
			if (!c->usage_overflow && c->json.n) usage_event(c, "", c->json.p, c->json.n);
			st_buf_reset(&c->json); c->usage_overflow = false;
			offset += take + 1;
		}
	} else if (c->sse_mode > 0)
		st_sse_feed(&c->sse, p, n);
	else if (c->json.n + n <= MAX_USAGE_JSON)
		st_buf_put(&c->json, p, n);
	if (n && !c->first_byte_ns)
		c->first_byte_ns = st_now_ns();
	st_buf_put(&c->out, p, n);
	if (!flush_out(c))
		return;
	if (c->out.n - c->out_off > MAX_PENDING_OUT && c->up && !c->paused) {
		c->paused = true;
		st_http_pause(c->up, true);
	}
}


static void refreshed(void *ud, const st_cred *fresh, const char *error)
{
	conn *c = ud;
	c->auth = NULL;
	if (error) {
		if (c->acct) c->acct->errors++;
		send_error(c, 502, "Bad Gateway", "authentication_error", error);
		return;
	}
	account *selected = account_for(c->p, fresh->provider, fresh->source, strlen(fresh->source), fresh->credential_id);
	if (selected != c->acct) {
		if (c->acct) c->acct->inflight--;
		selected->inflight++;
		c->acct = c->last = selected;
	}
	free(selected->account_id);
	selected->account_id = st_xstrndup(fresh->account_id, strlen(fresh->account_id));
	st_cred_clear(&c->cred);
	st_cred_copy(&c->cred, fresh);
	forward(c);
}

static int item_cmp(const void *left, const void *right)
{
	const char *a = *(const char *const *)left, *b = *(const char *const *)right;
	long long x = atoll(a), y = atoll(b);
	return (x > y) - (x < y);
}

/* Raw Codex final response plus completed items in output_index order. */
static void assembled(conn *c, const char *error)
{
	st_buf headers = c->errbuf;
	c->errbuf = (st_buf){0};
	st_buf body = {0};
	int status = 200;
	if (c->failure.n || !c->final.n) {
		status = 502;
		st_buf_puts(&body, "{\"type\":\"error\",\"error\":");
		if (c->failure.n) st_buf_put(&body, c->failure.p, c->failure.n);
		else st_buf_puts(&body, "{\"type\":\"server_error\",\"message\":\"upstream stream ended before response.completed\"}");
		st_buf_putc(&body, '}');
		if (c->acct) c->acct->errors++;
	} else if (!c->items.n) {
		/* Already validated as an object by usage_event: preserve terminal-only
		 * output byte-for-byte, without synthesizing an empty output array. */
		st_buf_put(&body, c->final.p, c->final.n);
	} else {
		size_t count = 0;
		for (size_t i = 0; i < c->items.n; i++) count += c->items.p[i] == '\n';
		char **lines = st_xcalloc(count, sizeof *lines);
		char *line = c->items.p;
		for (size_t i = 0; i < count; i++) {
			lines[i] = line;
			char *nl = strchr(line, '\n');
			*nl = '\0'; line = nl + 1;
		}
		qsort(lines, count, sizeof *lines, item_cmp);
		st_buf items = {0};
		st_buf_putc(&items, '[');
		for (size_t i = 0; i < count; i++) {
			if (i) st_buf_putc(&items, ',');
			st_buf_puts(&items, strchr(lines[i], '\t') + 1);
		}
		st_buf_putc(&items, ']');
		free(lines);
		st_arena *arena = st_arena_new(c->final.n + items.n + 4096);
		st_json *root = st_json_parse(arena, c->final.p, c->final.n);
		st_json *array = st_json_parse(arena, items.p, items.n);
		if (root && root->type == ST_JSON_OBJECT && array) {
			/* A terminal response can already carry output without item.done. */
			if (count) {
				st_json *output = st_json_get(root, "output");
				if (output) {
					st_json *next = output->next;
					*output = *array;
					output->next = next; output->key = "output"; output->key_n = 6;
				} else {
					array->key = "output"; array->key_n = 6;
					st_json **last = &root->child;
					while (*last) last = &(*last)->next;
					*last = array; root->n++;
				}
			}
			st_json_write(&body, root);
		} else {
			status = 502;
			st_buf_puts(&body, "{\"type\":\"error\",\"error\":{\"type\":\"server_error\",\"message\":\"unparseable upstream response object\"}}");
		}
		st_arena_free(arena); st_buf_free(&items);
	}
	c->collecting = false;
	c->client_status = status;
	c->end_ns = c->first_byte_ns = st_now_ns();
	st_buf_printf(&c->out, "HTTP/1.1 %d %s\r\nContent-Type: application/json\r\n", status,
		status == 200 ? "OK" : "Bad Gateway");
	st_buf_put(&c->out, headers.p, headers.n);
	st_buf_printf(&c->out, "Content-Length: %zu\r\nConnection: close\r\n\r\n", body.n);
	st_buf_put(&c->out, body.p, body.n);
	st_buf_free(&headers); st_buf_free(&body);
	c->streaming = c->upstream_done = true;
	flush_out(c);
	(void)error;
}

static void up_done(void *ud, const char *err, st_http_stage stage)
{
	conn *c = ud;
	c->up = NULL;
	st_auth_gateway_close(c->gateway_owner);
	c->gateway_owner = NULL;
	if (c->collecting) {
		account_usage(c);
		assembled(c, err);
		return;
	}
	if (c->streaming) {
		account_usage(c);
		if (err && c->acct)
			c->acct->errors++;
		c->end_ns = st_now_ns();
		c->upstream_done = true;
		flush_out(c); /* closes once drained */
		return;
	}
	if (err && !c->status) {
		if (c->acct)
			c->acct->errors++;
		char msg[600];
		const char *within = strstr(err, "no response within ");
		if (!strncmp(err, ST_HTTP_TIMEOUT, strlen(ST_HTTP_TIMEOUT)) && within) {
			snprintf(msg, sizeof msg, "upstream sent no response within %s", within + 19);
			send_error(c, 504, "Gateway Timeout", "api_error", msg);
		} else {
			snprintf(msg, sizeof msg, "upstream: %s", err);
			send_error(c, 502, "Bad Gateway", "api_error", msg);
		}
		return;
	}
	/* a retryable status held back from the client */
	st_buf_reset(&c->errbuf);
	if (c->status == 401) {
		if (c->acct) c->acct->errors++;
		c->refreshed = true;
		/* Exact rejected token is handed to the helper, never re-resolved first. */
		c->auth = st_auth_refresh(c->p->loop, &c->cred, refreshed, c);
		return;
	}
	if (c->acct)
		c->acct->errors++;
	c->attempts++;
	c->status = 0;
	release_account(c);
	if (!c->queued) {
		c->queued = true;
		c->p->queue[c->p->nqueue++] = c;
	}
	dispatch(c->p);
}

/* Header lines of the client's request worth forwarding: everything except
 * hop-by-hop, Host, the client's own credentials and the ones we inject. */
static void copy_headers(conn *c, st_buf *hdr, bool oauth_anthropic, const char **betas, size_t *betas_n)
{
	const char *p = c->in.p, *end = c->in.p + c->head_len;
	p = memchr(p, '\n', (size_t)(end - p)) + 1;
	*betas = NULL; *betas_n = 0;
	while (p < end) {
		const char *nl = memchr(p, '\n', (size_t)(end - p));
		size_t ll = (size_t)(nl - p);
		if (ll && p[ll - 1] == '\r')
			ll--;
		const char *colon = memchr(p, ':', ll);
		if (ll && colon) {
			size_t kn = (size_t)(colon - p);
			const char *value = colon + 1;
			while (value < p + ll && (*value == ' ' || *value == '\t')) value++;
			size_t value_n = (size_t)(p + ll - value);
			static const char *const drop[] = {"host", "authorization", "x-api-key", "accept-encoding",
							   "chatgpt-account-id", "user-agent"};
			bool skip = hop_by_hop(p, kn) || (c->provider == 1 && st_cred_oauth(&c->cred) &&
				kn == 6 && !strncasecmp(p, "accept", 6));
			for (size_t i = 0; i < ST_ARRAY_LEN(drop) && !skip; i++)
				skip = strlen(drop[i]) == kn && !strncasecmp(drop[i], p, kn);
			if (oauth_anthropic && kn == 14 && !strncasecmp(p, "anthropic-beta", 14)) {
				*betas = value; *betas_n = value_n;
				skip = true;
			}
			if (!skip) {
				st_buf_put(hdr, p, ll);
				st_buf_put(hdr, "\r\n", 2);
			}
		}
		p = nl + 1;
	}
}

static bool has_header(conn *c, const char *name)
{
	size_t n = strlen(name);
	const char *p = c->in.p, *end = c->in.p + c->head_len;
	while (p < end) {
		const char *nl = memchr(p, '\n', (size_t)(end - p));
		if (!nl)
			break;
		if ((size_t)(nl - p) > n && !strncasecmp(p, name, n) && p[n] == ':')
			return true;
		p = nl + 1;
	}
	return false;
}

/* Strip matching native model prefixes and preserve the public subscription
 * request shaping without taking ownership of OAuth tokens or refresh. */
static int patch_body(conn *c, bool oauth, st_buf *out)
{
	const char *body = c->in.p + c->head_len;
	const char *slash = c->model ? strchr(c->model, '/') : NULL;
	if (!oauth && !slash) {
		st_buf_put(out, body, c->body_len);
		return 0;
	}
	st_arena *a = st_arena_new(c->body_len + 4096);
	st_json *root = st_json_parse(a, body, c->body_len);
	if (!root || root->type != ST_JSON_OBJECT) {
		st_arena_free(a);
		st_seterr("request body is not a JSON object");
		return -1;
	}
	st_json *model = st_json_get(root, "model");
	if (slash && model && model->type == ST_JSON_STRING) {
		model->s = slash + 1; model->n = strlen(slash + 1);
	}
	if (!oauth) {
		st_json_write(out, root); st_arena_free(a); return 0;
	}
	if (c->provider == 0) {
		const char *identity = "{\"type\":\"text\",\"text\":\"" CLAUDE_CODE_IDENTITY "\"}";
		st_json *idblock = st_json_parse(a, identity, strlen(identity));
		st_json *system = st_json_get(root, "system");
		if (!system) {
			system = st_arena_alloc(a, sizeof *system);
			system->key = "system"; system->key_n = 6;
			system->next = root->child; root->child = system; root->n++;
			system->type = ST_JSON_ARRAY;
		}
		if (system->type == ST_JSON_STRING) {
			st_buf text = {0};
			st_buf_puts(&text, "{\"type\":\"text\",\"text\":");
			st_json_put_str(&text, system->s, system->n);
			st_buf_putc(&text, '}');
			char *raw = st_arena_strndup(a, text.p, text.n);
			st_json *block = st_json_parse(a, raw, text.n);
			st_buf_free(&text);
			system->type = ST_JSON_ARRAY;
			system->child = system->n ? block : NULL;
			system->n = system->child ? 1 : 0;
		}
		if (system->type == ST_JSON_NULL) {
			system->type = ST_JSON_ARRAY; system->child = NULL; system->n = 0;
		}
		const char *first = system->child ? st_json_get_str(system->child, "text") : NULL;
		if (system->type == ST_JSON_ARRAY && !(first && !strcmp(first, CLAUDE_CODE_IDENTITY))) {
			idblock->next = system->child; system->child = idblock; system->n++;
		}
	} else {
		static const char *const strip[] = {"max_output_tokens", "max_completion_tokens", "temperature", "top_p"};
		for (st_json **field = &root->child; *field;) {
			bool drop = false;
			for (size_t i = 0; i < ST_ARRAY_LEN(strip); i++) drop |= !strcmp((*field)->key, strip[i]);
			if (drop) { *field = (*field)->next; root->n--; }
			else field = &(*field)->next;
		}
		st_json *store = st_json_get(root, "store");
		if (!store) {
			store = st_arena_alloc(a, sizeof *store);
			store->key = "store"; store->key_n = 5;
			store->next = root->child; root->child = store; root->n++;
		}
		store->type = ST_JSON_FALSE;
		st_json *input = st_json_get(root, "input");
		if (input && input->type == ST_JSON_STRING) {
			st_buf list = {0};
			st_buf_puts(&list, "[{\"role\":\"user\",\"content\":");
			st_json_put_str(&list, input->s, input->n);
			st_buf_puts(&list, "}]");
			char *raw = st_arena_strndup(a, list.p, list.n);
			st_json *array = st_json_parse(a, raw, list.n);
			st_buf_free(&list);
			st_json *next = input->next;
			*input = *array; input->next = next; input->key = "input"; input->key_n = 5;
		}
		if (c->assemble) {
			st_json *stream = st_json_get(root, "stream");
			if (!stream) {
				stream = st_arena_alloc(a, sizeof *stream);
				stream->key = "stream"; stream->key_n = 6;
				stream->next = root->child; root->child = stream; root->n++;
			}
			stream->type = ST_JSON_TRUE;
		}
		const char *instructions = st_json_get_str(root, "instructions");
		if (!instructions || !*instructions) {
			st_json *field = st_json_get(root, "instructions");
			if (!field) {
				field = st_arena_alloc(a, sizeof *field);
				field->key = "instructions"; field->key_n = 12;
				field->next = root->child; root->child = field; root->n++;
			}
			field->type = ST_JSON_STRING;
			field->s = "You are a helpful assistant."; field->n = strlen(field->s);
		}
	}
	st_json_write(out, root);
	st_arena_free(a);
	return 0;
}

/* No native credentials, retries or wire translation here: the helper's
 * upstream transport owns the complete routed request and response. */
static void forward_gateway(conn *c)
{
	if (c->p->n_gateway >= MAX_QUEUE) {
		send_error(c, 503, "Service Unavailable", "overloaded_error", "gateway request limit reached");
		return;
	}
	c->p->n_gateway++;
	c->gateway_counted = true;
	c->gateway = true;
	st_buf body = {0};
	st_arena *a = st_arena_new(0);
	st_json *root = st_json_parse(a, c->in.p + c->head_len, c->body_len);
	st_json *model = st_json_get(root, "model");
	if (model && model->type == ST_JSON_STRING && !strchr(model->s, '/')) {
		st_buf normalized = {0};
		st_buf_printf(&normalized, "%s/%s", c->provider ? "openai" : "anthropic", model->s);
		model->s = st_arena_strndup(a, normalized.p, normalized.n); model->n = normalized.n;
		st_buf_free(&normalized);
	}
	if (model && model->type == ST_JSON_STRING) {
		const char *slash = memchr(model->s, '/', model->n);
		c->gateway_provider = st_xstrndup(model->s, slash ? (size_t)(slash - model->s) : 0);
	}
	st_json_write(&body, root);
	st_arena_free(a);
	c->gateway_owner = st_auth_gateway_open(c->p->concurrency);
	if (!c->gateway_owner) {
		char message[600]; snprintf(message, sizeof message, "%s", st_errmsg());
		st_buf_free(&body); send_error(c, 502, "Bad Gateway", "api_error", message); return;
	}
	st_http_handler handler = {.ud = c, .on_head = up_head, .on_body = up_body, .on_done = up_done};
	c->up = st_auth_gateway_request(c->gateway_owner, c->p->loop, c->target,
					body.p, body.n, &handler, c->stream_req);
	st_buf_free(&body);
	if (!c->up) {
		char message[600]; snprintf(message, sizeof message, "%s", st_errmsg());
		st_auth_gateway_close(c->gateway_owner); c->gateway_owner = NULL;
		send_error(c, 502, "Bad Gateway", "api_error", message);
	}
}

/* providers.*.base_url (spec/config.md), without trailing slashes. */
static void base(const char *url, char *out, size_t n)
{
	snprintf(out, n, "%s", url);
	size_t l = strlen(out);
	while (l && out[l - 1] == '/')
		out[--l] = '\0';
}

static void forward(conn *c)
{
	bool oauth = st_cred_oauth(&c->cred);
	free(c->gateway_provider);
	c->gateway_provider = NULL;
	char b[1024], url[3200];
	const char *query = strchr(c->target, '?');
	const st_config *cf = st_config_current();
	if (c->provider == 0) {
		base(cf->providers.anthropic, b, sizeof b);
		snprintf(url, sizeof url, "%s/v1/messages%s", b, query ? query : "");
	} else if (!oauth) {
		base(cf->providers.openai, b, sizeof b);
		snprintf(url, sizeof url, "%s/v1/responses%s", b, query ? query : "");
	} else {
		base(cf->providers.codex, b, sizeof b);
		snprintf(url, sizeof url, "%s/responses%s", b, query ? query : "");
	}
	c->assemble = c->provider == 1 && oauth && !c->stream_req;
	st_buf hdr = {0}, body = {0};
	const char *betas;
	size_t betas_n;
	copy_headers(c, &hdr, c->provider == 0 && oauth, &betas, &betas_n);
	if (c->provider == 0) {
		if (!has_header(c, "anthropic-version"))
			st_buf_puts(&hdr, "anthropic-version: " ANTHROPIC_VERSION "\r\n");
		if (oauth) {
			st_buf_printf(&hdr, "Authorization: Bearer %s\r\nanthropic-dangerous-direct-browser-access: true\r\n"
				"User-Agent: " CLAUDE_CODE_UA "\r\nx-app: cli\r\nanthropic-beta: " OAUTH_BETAS,
				c->cred.token);
			if (betas_n) { st_buf_putc(&hdr, ','); st_buf_put(&hdr, betas, betas_n); }
			st_buf_puts(&hdr, "\r\n");
		} else st_buf_printf(&hdr, "x-api-key: %s\r\nUser-Agent: sting-proxy\r\n", c->cred.token);
	} else {
		st_buf_printf(&hdr, "Authorization: Bearer %s\r\n", c->cred.token);
		if (oauth) {
			if (*c->cred.account_id)
				st_buf_printf(&hdr, "ChatGPT-Account-ID: %s\r\n", c->cred.account_id);
			st_buf_puts(&hdr, "Accept: text/event-stream\r\nOpenAI-Beta: responses=experimental\r\n"
				"originator: " CODEX_ORIGINATOR "\r\nUser-Agent: " CODEX_ORIGINATOR "/0.0.0 (linux; amd64) sting-proxy\r\n");
		} else st_buf_puts(&hdr, "User-Agent: sting-proxy\r\n");
	}
	if (patch_body(c, oauth, &body) < 0) {
		char msg[256];
		snprintf(msg, sizeof msg, "%s", st_errmsg());
		explicit_bzero(hdr.p, hdr.n);
		st_buf_free(&hdr);
		send_error(c, 400, "Bad Request", "invalid_request_error", msg);
		return;
	}
	if (c->acct)
		c->acct->requests++;
	/* Upstream deadlines (proxy/proxy.go): connect + TLS 15 s; a streamed
	 * upstream request must send its head within 60 s and then runs as long
	 * as the client stays connected; a non-streamed one sends its head only
	 * after the whole completion, so it gets no head deadline and 15 min in
	 * total. A client disconnect cancels the upstream request (conn_close). */
	bool streamed = c->stream_req || c->assemble;
	st_http_request rq = {.method = "POST", .url = url, .headers = hdr.p, .body = body.p, .body_n = body.n,
			      .connect_timeout_ns = 15LL * 1000000000, .idle_timeout_ns = -1,
			      .head_timeout_ns = streamed ? 60LL * 1000000000 : 0,
			      .total_timeout_ns = streamed ? 0 : 15LL * 60 * 1000000000};
	st_http_handler h = {.ud = c, .on_head = up_head, .on_body = up_body, .on_done = up_done};
	c->status = 0;
	c->up = st_http_start(c->p->loop, &rq, &h);
	explicit_bzero(hdr.p, hdr.n);
	st_buf_free(&hdr);
	st_buf_free(&body);
	if (!c->up) {
		char msg[256];
		snprintf(msg, sizeof msg, "%s", st_errmsg());
		send_error(c, 502, "Bad Gateway", "api_error", msg);
	}
}


static void start(conn *c)
{
	if (st_cred_expired(&c->cred, st_now_ns() / 1000000)) {
		c->refreshed = true;
		c->auth = st_auth_refresh(c->p->loop, &c->cred, refreshed, c);
		return;
	}
	forward(c);
}

static void wake(st_loop *l, void *ud)
{
	proxy *p = ud;
	p->wake_timer = 0;
	dispatch(p);
}

/* Start queued requests while accounts have capacity. */
static void dispatch(proxy *p)
{
	size_t i = 0;
	while (i < p->nqueue) {
		conn *c = p->queue[i];
		if (c->attempts >= MAX_ATTEMPTS) {
			unqueue(c);
			send_error(c, 429, "Too Many Requests", "rate_limit_error",
				   "every account is rate limited; retry later");
			continue;
		}
		int r = pick(c);
		if (r < 0) {
			unqueue(c);
			char msg[256];
			snprintf(msg, sizeof msg, "no %s credential: set an API key, run `sting login`, or log in with %s",
				 c->provider ? "openai" : "anthropic", c->provider ? "the Codex CLI" : "Claude Code");
			send_error(c, 503, "Service Unavailable", "authentication_error", msg);
			continue;
		}
		if (r == 0) {
			i++;
			continue;
		}
		unqueue(c);
		start(c);
	}
	/* sleeping accounts: wake when the earliest backoff ends */
	if (p->nqueue && !p->wake_timer) {
		int64_t now = st_mono_ns(), soonest = 0;
		for (account *a = p->accounts; a; a = a->next)
			if (a->backoff_until > now && (!soonest || a->backoff_until < soonest))
				soonest = a->backoff_until;
		if (soonest)
			p->wake_timer = st_loop_timer(p->loop, soonest - now, wake, p);
	}
}

/* ---- request parsing ---- */

static int acct_cmp(const void *x, const void *y)
{
	const account *a = *(account *const *)x, *b = *(account *const *)y;
	int c = strcmp(a->provider, b->provider); /* "anthropic" < "openai" */
	return c ? c : (a->prio > b->prio) - (a->prio < b->prio);
}

/* {"accounts":[{provider, account, account_id, requests, errors,
 * input_tokens, output_tokens, cache_read_tokens, cache_write_tokens}]}
 * (spec/protocol.md 7): anthropic then openai, resolver priority order. */
static void usage_report(conn *c)
{
	size_t n = 0;
	for (account *a = c->p->accounts; a; a = a->next)
		n++;
	account **v = st_xcalloc(n ? n : 1, sizeof *v);
	n = 0;
	for (account *a = c->p->accounts; a; a = a->next)
		v[n++] = a;
	qsort(v, n, sizeof *v, acct_cmp);
	st_buf b = {0};
	st_jw w;
	st_jw_init(&w, &b);
	st_jw_obj(&w);
	st_jw_key(&w, "accounts");
	st_jw_arr(&w);
	for (size_t i = 0; i < n; i++) {
		account *a = v[i];
		st_jw_obj(&w);
		st_jw_key(&w, "provider");
		st_jw_cstr(&w, a->provider);
		st_jw_key(&w, "account");
		st_jw_cstr(&w, a->source);
		st_jw_key(&w, "account_id");
		st_jw_cstr(&w, a->account_id);
		st_jw_key(&w, "requests");
		st_jw_int(&w, a->requests);
		st_jw_key(&w, "errors");
		st_jw_int(&w, a->errors);
		st_jw_key(&w, "input_tokens");
		st_jw_int(&w, a->in);
		st_jw_key(&w, "output_tokens");
		st_jw_int(&w, a->out);
		st_jw_key(&w, "cache_read_tokens");
		st_jw_int(&w, a->cache_read);
		st_jw_key(&w, "cache_write_tokens");
		st_jw_int(&w, a->cache_write);
		st_jw_end_obj(&w);
	}
	st_jw_end_arr(&w);
	st_jw_end_obj(&w);
	free(v);
	send_simple(c, 200, "OK", "application/json", b.p);
	st_buf_free(&b);
}

/* {"requests":[{seq, start_ns, end_ns, first_byte_ns, provider, account,
 * model, path, stream, status, input_tokens, output_tokens,
 * cache_read_tokens, cache_write_tokens, upstream_attempts?}]}, entries with seq > since.
 * Attempt summaries are per-request reported facts, never account aggregates. */
static void requests_report(conn *c, uint64_t since)
{
	proxy *p = c->p;
	st_buf b = {0};
	st_jw w;
	st_jw_init(&w, &b);
	st_jw_obj(&w);
	st_jw_key(&w, "requests");
	st_jw_arr(&w);
	for (size_t k = 0; k < p->log_n; k++) {
		const req_log *e = &p->log[(p->log_head + k) % (p->log_n < MAX_LOG ? p->log_n : MAX_LOG)];
		if (e->seq <= since)
			continue;
		st_jw_obj(&w);
		st_jw_key(&w, "seq");
		st_jw_int(&w, (int64_t)e->seq);
		st_jw_key(&w, "start_ns");
		st_jw_int(&w, e->start_ns);
		st_jw_key(&w, "end_ns");
		st_jw_int(&w, e->end_ns);
		st_jw_key(&w, "first_byte_ns");
		st_jw_int(&w, e->first_byte_ns);
		st_jw_key(&w, "provider");
		st_jw_cstr(&w, e->provider);
		st_jw_key(&w, "account");
		st_jw_cstr(&w, e->account);
		st_jw_key(&w, "model");
		st_jw_cstr(&w, e->model);
		st_jw_key(&w, "path");
		st_jw_cstr(&w, e->path);
		st_jw_key(&w, "stream");
		st_jw_bool(&w, e->stream);
		st_jw_key(&w, "status");
		st_jw_int(&w, e->status);
		st_jw_key(&w, "input_tokens");
		st_jw_int(&w, e->in);
		st_jw_key(&w, "output_tokens");
		st_jw_int(&w, e->out);
		st_jw_key(&w, "cache_read_tokens");
		st_jw_int(&w, e->cache_read);
		st_jw_key(&w, "cache_write_tokens");
		st_jw_int(&w, e->cache_write);
		if (e->has_upstream_attempts) {
			st_jw_key(&w, "upstream_attempts"); st_jw_obj(&w);
			st_jw_key(&w, "generation"); st_jw_int(&w, e->upstream_attempts.generation);
			st_jw_key(&w, "transport"); st_jw_int(&w, e->upstream_attempts.transport);
			st_jw_key(&w, "control"); st_jw_int(&w, e->upstream_attempts.control);
			st_jw_key(&w, "failed"); st_jw_int(&w, e->upstream_attempts.failed);
			st_jw_end_obj(&w);
		}
		st_jw_end_obj(&w);
	}
	st_jw_end_arr(&w);
	st_jw_end_obj(&w);
	send_simple(c, 200, "OK", "application/json", b.p);
	st_buf_free(&b);
}

static const char *header_value(conn *c, const char *name, size_t *vn)
{
	size_t n = strlen(name);
	const char *p = c->in.p, *end = c->in.p + c->head_len;
	p = memchr(p, '\n', (size_t)(end - p)) + 1;
	while (p < end) {
		const char *nl = memchr(p, '\n', (size_t)(end - p));
		size_t ll = (size_t)(nl - p);
		if (ll && p[ll - 1] == '\r')
			ll--;
		if (ll > n && !strncasecmp(p, name, n) && p[n] == ':') {
			const char *v = p + n + 1;
			while (v < p + ll && (*v == ' ' || *v == '\t'))
				v++;
			*vn = (size_t)(p + ll - v);
			return v;
		}
		p = nl + 1;
	}
	return NULL;
}

static bool authorized(conn *c)
{
	if (!c->p->token[0])
		return true;
	/* Authorization: Bearer <token>, or x-api-key: <token> (proxy/proxy.go
	 * authorized), compared in constant time. */
	size_t vn;
	const char *v = header_value(c, "authorization", &vn);
	if (v && vn >= 7 && !strncasecmp(v, "Bearer ", 7))
		v += 7, vn -= 7;
	else
		v = header_value(c, "x-api-key", &vn);
	size_t tn = strlen(c->p->token);
	if (!v || vn != tn)
		return false;
	unsigned char diff = 0;
	for (size_t i = 0; i < tn; i++)
		diff |= (unsigned char)(v[i] ^ c->p->token[i]);
	return diff == 0;
}

static void not_found(conn *c, const char *path)
{
	char msg[2200];
	snprintf(msg, sizeof msg, "unknown endpoint %s %s", c->method, path);
	send_error(c, 404, "Not Found", "not_found_error", msg);
}

static void route(conn *c)
{
	size_t origin_n;
	const char *origin = header_value(c, "origin", &origin_n);
	if (origin && origin_n) {
		send_error(c, 403, "Forbidden", "permission_error", "browser origins are not allowed");
		return;
	}
	if (!authorized(c)) {
		send_error(c, 401, "Unauthorized", "authentication_error", "missing or wrong proxy token");
		return;
	}
	char path[2048];
	snprintf(path, sizeof path, "%.*s", (int)strcspn(c->target, "?"), c->target);
	bool get = !strcmp(c->method, "GET"), post = !strcmp(c->method, "POST");
	if (get && !strcmp(path, "/v1/usage")) {
		usage_report(c);
		return;
	}
	if (get && !strcmp(path, "/v1/requests")) {
		const char *q = strchr(c->target, '?');
		const char *since = q ? strstr(q, "since=") : NULL;
		if (since && since[-1] != '?' && since[-1] != '&')
			since = NULL;
		uint64_t n = 0;
		if (since) {
			const char *d = since + 6;
			size_t len = strcspn(d, "&");
			if (!len || strspn(d, "0123456789") != len || len > 19) {
				send_error(c, 400, "Bad Request", "invalid_request_error", "since must be a sequence number");
				return;
			}
			n = strtoull(d, NULL, 10);
		}
		requests_report(c, n);
		return;
	}
	if (post && !strcmp(path, "/v1/messages"))
		c->provider = 0;
	else if (post && !strcmp(path, "/v1/responses"))
		c->provider = 1;
	else if (post && (!strcmp(path, "/v1/chat/completions") || !strcmp(path, "/v1/sting/stream") ||
			  !strcmp(path, "/v1/pi/stream"))) {
		c->provider = 1;
		c->gateway = true;
	}
	else {
		not_found(c, path);
		return;
	}
	/* logged from here on (proxy/proxy.go: one entry per client POST) */
	c->is_api = true;
	c->path = intern(c->p, path, strlen(path));
	st_arena *a = st_arena_new(c->body_len + 4096);
	st_json *body = st_json_parse(a, c->in.p + c->head_len, c->body_len);
	bool object = body && body->type == ST_JSON_OBJECT;
	bool bad_model = false;
	if (object) {
		st_json *m = st_json_get(body, "model");
		bad_model = m && m->type == ST_JSON_STRING && memchr(m->s, '\0', m->n);
		c->model = m && m->type == ST_JSON_STRING ? st_xstrndup(m->s, m->n) : st_xstrndup("", 0);
		c->stream_req = st_json_true(st_json_get(body, "stream"));
	}
	st_arena_free(a);
	if (!object) {
		send_error(c, 400, "Bad Request", "invalid_request_error", "body is not a JSON object");
		return;
	}
	if (bad_model) {
		send_error(c, 400, "Bad Request", "invalid_request_error", "model contains a NUL byte");
		return;
	}
	if (!strcmp(path, "/v1/sting/stream") || !strcmp(path, "/v1/pi/stream"))
		c->stream_req = true;
	if (c->model && strchr(c->model, '/')) {
		if (!st_config_valid_model(c->model)) {
			send_error(c, 400, "Bad Request", "invalid_request_error", "model must be provider/<id>");
			return;
		}
		bool native = !strncmp(c->model, "anthropic/", 10) || !strncmp(c->model, "openai/", 7);
		if (!native) c->gateway = true;
		else if ((!strncmp(c->model, "anthropic/", 10)) != (c->provider == 0)) c->gateway = true;
	}
	if (c->gateway || getenv("STING_AUTH_GATEWAY_URL")) {
		forward_gateway(c);
		return;
	}
	if (c->p->nqueue >= MAX_QUEUE) {
		send_error(c, 503, "Service Unavailable", "overloaded_error", "proxy queue full");
		return;
	}
	c->queued = true;
	c->p->queue[c->p->nqueue++] = c;
	dispatch(c->p);
}

/* Returns 1 when the full request is in, 0 need more, -1 replied with error. */
static int parse_request(conn *c)
{
	if (!c->head_len) {
		char *e = memmem(c->in.p, c->in.n, "\r\n\r\n", 4);
		if (!e) {
			if (c->in.n > MAX_HEAD) {
				send_simple(c, 431, "Request Header Fields Too Large", "text/plain", "header too large\n");
				return -1;
			}
			return 0;
		}
		c->head_len = (size_t)(e - c->in.p) + 4;
		c->start_ns = st_now_ns();
		if (sscanf(c->in.p, "%7s %2047s HTTP/1.", c->method, c->target) != 2) {
			send_simple(c, 400, "Bad Request", "text/plain", "bad request line\n");
			return -1;
		}
		size_t vn;
		const char *te = header_value(c, "transfer-encoding", &vn);
		if (te) {
			send_simple(c, 411, "Length Required", "text/plain", "chunked request bodies are not supported\n");
			return -1;
		}
		const char *cl = header_value(c, "content-length", &vn);
		unsigned long long len = cl ? strtoull(cl, NULL, 10) : 0;
		if (len > MAX_BODY) {
			char path[2048];
			snprintf(path, sizeof path, "%.*s", (int)strcspn(c->target, "?"), c->target);
			bool msgs = !strcmp(path, "/v1/messages"), resp = !strcmp(path, "/v1/responses");
			if (!strcmp(c->method, "POST") && (msgs || resp) && authorized(c)) {
				c->is_api = true; /* a client POST: logged with its 413 */
				c->provider = resp;
				c->path = intern(c->p, path, strlen(path));
			}
			send_error(c, 413, "Payload Too Large", "invalid_request_error", "request body too large");
			return -1;
		}
		c->body_len = (size_t)len;
	}
	return c->in.n >= c->head_len + c->body_len ? 1 : 0;
}

static void on_client(st_loop *l, int fd, uint32_t ev, void *ud)
{
	conn *c = ud;
	if (ev & ST_EV_WRITE) {
		if (!flush_out(c))
			return;
	}
	if (!(ev & (ST_EV_READ | ST_EV_HUP | ST_EV_ERROR)))
		return;
	char buf[16384];
	ssize_t r = read(fd, buf, sizeof buf);
	if (r < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	if (r <= 0) {
		conn_close(c); /* client went away: cancel upstream too */
		return;
	}
	if (c->streaming || c->queued || c->up || c->auth || c->acct)
		return; /* one request per connection; ignore pipelined bytes */
	st_buf_put(&c->in, buf, (size_t)r);
	int pr = parse_request(c);
	if (pr == 1) {
		client_watch(c, ST_EV_READ);
		route(c);
	}
}

static void on_accept(st_loop *l, int fd, uint32_t ev, void *ud)
{
	proxy *p = ud;
	for (;;) {
		int cfd = accept4(fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
		if (cfd < 0)
			return;
		conn *c = st_xcalloc(1, sizeof *c);
		c->p = p;
		c->fd = cfd;
		client_watch(c, ST_EV_READ);
	}
}

static bool loopback(const struct sockaddr *sa)
{
	if (sa->sa_family == AF_INET)
		return (ntohl(((const struct sockaddr_in *)sa)->sin_addr.s_addr) >> 24) == 127;
	if (sa->sa_family == AF_INET6)
		return IN6_IS_ADDR_LOOPBACK(&((const struct sockaddr_in6 *)sa)->sin6_addr);
	return false;
}

int cmd_proxy(int argc, char **argv)
{
	/* proxy.listen and proxy.per_account, under the flags (spec/config.md) */
	const st_config *cf = st_config_current();
	const char *listen_addr = cf->proxy.listen, *token = getenv("STING_PROXY_TOKEN");
	int64_t concurrency = cf->proxy.per_account;
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i], *per = NULL;
		if (!strcmp(a, "--listen") && i + 1 < argc)
			listen_addr = argv[++i];
		else if (!strncmp(a, "--listen=", 9))
			listen_addr = a + 9;
		else if (!strcmp(a, "--token") && i + 1 < argc)
			token = argv[++i];
		else if (!strncmp(a, "--token=", 8))
			token = a + 8;
		else if (!strcmp(a, "--per-account") && i + 1 < argc)
			per = argv[++i];
		else if (!strncmp(a, "--per-account=", 14))
			per = a + 14;
		else {
			fprintf(stderr, "usage: sting proxy [--listen host:port] [--token T] [--per-account N]\n");
			return 2;
		}
		if (per) {
			char *end;
			errno = 0;
			concurrency = strtoll(per, &end, 10);
			if (errno || end == per || *end || concurrency < 1 || concurrency > 64) {
				fprintf(stderr, "sting proxy: --per-account: must be between 1 and 64, got %s\n", per);
				return 2;
			}
		}
	}
	char host[256], port[16];
	const char *colon = strrchr(listen_addr, ':');
	if (!colon || colon == listen_addr || (size_t)(colon - listen_addr) >= sizeof host) {
		fprintf(stderr, "sting proxy: --listen wants host:port\n");
		return 2;
	}
	snprintf(host, sizeof host, "%.*s", (int)(colon - listen_addr), listen_addr);
	snprintf(port, sizeof port, "%s", colon + 1);
	if (host[0] == '[' && host[strlen(host) - 1] == ']') {
		memmove(host, host + 1, strlen(host));
		host[strlen(host) - 1] = '\0';
	}
	struct addrinfo hints = {.ai_socktype = SOCK_STREAM, .ai_flags = AI_PASSIVE}, *ai;
	int gr = getaddrinfo(host, port, &hints, &ai);
	if (gr) {
		fprintf(stderr, "sting proxy: %s: %s\n", listen_addr, gai_strerror(gr));
		return 1;
	}
	proxy *p = st_xcalloc(1, sizeof *p);
	p->concurrency = (int)concurrency;
	p->lfd = socket(ai->ai_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	int one = 1;
	setsockopt(p->lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
	if (p->lfd < 0 || bind(p->lfd, ai->ai_addr, ai->ai_addrlen) < 0 || listen(p->lfd, 128) < 0) {
		fprintf(stderr, "sting proxy: listen %s: %s\n", listen_addr, strerror(errno));
		freeaddrinfo(ai);
		return 1;
	}
	bool local = loopback(ai->ai_addr);
	freeaddrinfo(ai);
	if (!local || (token && *token)) {
		if (token && *token) {
			snprintf(p->token, sizeof p->token, "%s", token);
		} else {
			uint8_t r[24];
			if (getrandom(r, sizeof r, 0) != (ssize_t)sizeof r) {
				fprintf(stderr, "sting proxy: getrandom failed\n");
				return 1;
			}
			for (size_t i = 0; i < sizeof r; i++)
				snprintf(p->token + 2 * i, 3, "%02x", r[i]);
			printf("proxy token (send as Authorization: Bearer <token>): %s\n", p->token);
		}
	}
	p->loop = st_loop_new();
	st_loop_add_fd(p->loop, p->lfd, ST_EV_READ, on_accept, p);
	printf("sting proxy listening on http://%s (POST /v1/messages, /v1/responses, /v1/chat/completions, /v1/sting/stream; GET /v1/usage, /v1/requests)\n",
	       listen_addr);
	fflush(stdout);
	int rc = st_loop_run(p->loop);
	st_loop_free(p->loop);
	return rc ? 1 : 0;
}
