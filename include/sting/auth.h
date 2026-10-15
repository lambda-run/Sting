/* auth.h - access-only credentials resolved by the bundled sting-auth helper.
 *
 * STING_<PROVIDER>_API_KEY overrides the ordinary Anthropic/OpenAI environment
 * key. Other sources, legacy Claude/Codex/Sting imports, account selection and
 * all OAuth operations belong to sting-auth's durable store. STING_AUTH_STORE,
 * STING_AUTH_CONFIG and broker settings are inherited by the helper.
 * Native code never reads or retains refresh tokens. */
#ifndef STING_AUTH_H
#define STING_AUTH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sting/loop.h"

typedef struct {
	char *provider;     /* owned, canonical provider ID; never truncated */
	char kind[8];       /* validated "api_key" | "oauth" */
	char *token;        /* API key or OAuth access token only */
	char *account_id;   /* account ID or "" */
	char *source;       /* helper source ID, or "env:<NAME>" */
	int64_t expires_ms; /* Unix ms; 0 = unknown */
	char *credential_id; /* stable helper identity for conditional refresh */
} st_cred;

/* Resolve an explicit native environment key immediately, without a helper.
 * Otherwise resolve every usable managed credential, refreshing in the helper
 * when needed. STING_AUTH_SESSION_ID supplies resolver affinity when set.
 * *out=NULL and *n=0 on error; an empty managed list is not an error. */
int st_auth_sources(const char *provider, st_cred **out, size_t *n);
void st_cred_copy(st_cred *dst, const st_cred *src);
void st_cred_clear(st_cred *c);
void st_creds_free(st_cred *v, size_t n);
bool st_cred_oauth(const st_cred *c);
bool st_cred_expired(const st_cred *c, int64_t now_ms);

/* Resolve c after expiry or a 401. The exact rejected access token is passed
 * only through a child-local environment variable; the helper owns conditional
 * refresh and cross-process leases. cb runs once on the loop (unless cancelled)
 * with access-only credentials valid during the call, or an error.
 * The child and capture are bounded; cancellation kills/reaps the helper. */
typedef struct st_auth_op st_auth_op;
typedef void (*st_auth_cb)(void *ud, const st_cred *fresh, const char *err);
st_auth_op *st_auth_refresh(st_loop *l, const st_cred *c, st_auth_cb cb, void *ud);
void st_auth_cancel(st_auth_op *op);

#endif
