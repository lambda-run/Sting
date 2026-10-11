/* auth.h - model-provider credentials (spec/protocol.md section 7).
 * Implemented in src/auth.c; mirrors auth/ on the go branch.
 *
 * Sources, first match wins per provider ("anthropic" | "openai"):
 *   1. STING_ANTHROPIC_API_KEY / ANTHROPIC_API_KEY,
 *      STING_OPENAI_API_KEY / OPENAI_API_KEY;
 *   2. Sting's store $XDG_CONFIG_HOME/sting/auth.json (default
 *      ~/.config/sting/auth.json, 0600): {"anthropic":[account...],
 *      "openai":[account...]}, account = {kind, access, refresh?, expires?
 *      (Unix ms), account_id?, email?};
 *   3. Claude Code's $CLAUDE_CONFIG_DIR/.credentials.json (default
 *      ~/.claude/.credentials.json) and the Codex CLI's
 *      $CODEX_HOME/auth.json (default ~/.codex/auth.json).
 *
 * OAuth tokens are refreshed only when expired or rejected (401); a refresh
 * is written back atomically (temp file + rename, same mode) to the file it
 * came from, preserving every other field. Concurrent refreshes of the same
 * credential share one token request (refresh tokens are single use).
 */
#ifndef STING_AUTH_H
#define STING_AUTH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sting/loop.h"

typedef struct {
	char provider[12];  /* "anthropic" | "openai" */
	char kind[8];       /* "api_key" | "oauth" */
	char *token;        /* API key or OAuth access token */
	char *account_id;   /* ChatGPT account id (openai oauth) or "" */
	char *source;       /* "env:<NAME>", "sting#<i>", "claude-code", "codex" */
	int64_t expires_ms; /* Unix ms; 0 = unknown */
	char *refresh;      /* OAuth refresh token or "" */
} st_cred;

/* Every credential for provider in priority order, without refreshing.
 * *n may be 0. -1 with st_err when a store exists but cannot be parsed. */
int st_auth_sources(const char *provider, st_cred **out, size_t *n);
void st_cred_copy(st_cred *dst, const st_cred *src);
void st_cred_clear(st_cred *c);
void st_creds_free(st_cred *v, size_t n);
bool st_cred_oauth(const st_cred *c);
bool st_cred_expired(const st_cred *c, int64_t now_ms);

/* Refresh c (OAuth with a refresh token) on the loop and write the result
 * back to its source. cb runs exactly once (unless cancelled) with the
 * fresh credential (valid during the call) or err. Requests for a source
 * already being refreshed join that refresh. */
typedef struct st_auth_op st_auth_op;
typedef void (*st_auth_cb)(void *ud, const st_cred *fresh, const char *err);
st_auth_op *st_auth_refresh(st_loop *l, const st_cred *c, st_auth_cb cb, void *ud);
void st_auth_cancel(st_auth_op *op);

/* Token endpoint override ("anthropic" | "openai"); NULL restores the
 * reference URL. For tests against local servers. */
void st_auth_set_token_url(const char *provider, const char *url);

/* Paths of the three stores (static buffers, valid until the next call). */
const char *st_auth_sting_path(void);
const char *st_auth_claude_path(void);
const char *st_auth_codex_path(void);

/* Decode a JWT payload (no verification) into arena; NULL when malformed. */
struct st_json;
struct st_arena;
struct st_json *st_jwt_claims(struct st_arena *a, const char *jwt);

#endif
