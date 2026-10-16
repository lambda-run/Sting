#ifndef STING_AUTH_HELPER_H
#define STING_AUTH_HELPER_H

#include <stddef.h>
#include <sys/types.h>
#include "sting/http.h"

/* Sibling sting-auth (or explicit STING_AUTH_HELPER). Caller frees *out.
 * Returns the helper exit code (including 3 for no credentials), or -1 on
 * transport/invalid JSON failure. Valid JSON output is retained on nonzero exit.
 * Capture is limited to 8 MiB and 120 seconds; stderr remains diagnostic.
 * All helper children import legacy credentials in the helper, never native. */
int st_auth_helper_json(size_t count, const char *const args[], char **out);
int st_auth_helper_exec(size_t count, const char *const args[]);

/* Public lifecycle frontend: explicit STING_AUTH_BRIDGE_URL/TOKEN selects the
 * native ws(s) terminal client and returns its exit code; otherwise execs the
 * bundled helper exactly as above. Bridge transport errors print a diagnostic
 * and return 1; local exec errors retain -1 with st_err.
 * CLI-only: owns signal handlers and raw terminal until return. No private
 * resolver operation or guest credential store is reachable through it. */
int st_auth_cli(size_t count, const char *const args[]);
/* Low-level native bridge: transport errors instead return -1 with st_err. */
int st_auth_bridge_cli(size_t count, const char *const args[]);

/* Multithread-safe child creation. All argv, environment and file actions are
 * prepared before posix_spawn; child is its own process-group leader.
 * Optional private_name/value replace one child-only environment entry.
 * Caller owns returned capture/read and stdin/write fds and must reap pid. */
pid_t st_auth_helper_spawn(size_t count, const char *const args[],
	int *output, int *input, const char *private_name, const char *private_value);

typedef struct st_auth_gateway st_auth_gateway;
/* Owns an ephemeral loopback helper; no browser origins are allowed. Native
 * provider base URLs are passed as repeatable --base overrides.
 * STING_AUTH_GATEWAY_URL + STING_AUTH_GATEWAY_TOKEN instead select an explicit
 * remote HTTPS/private-HTTP capability endpoint (including its path prefix);
 * this mode never starts a local helper and routes all providers.
 * STING_AUTH_SESSION_ID, when set, is forwarded as x-session-id without
 * inventing a native session identity.
 * Close after cancelling its HTTP request. Closing terminates and reaps child. */
/* per_account > 0 requests durable selected-credential concurrency leases in
 * local helper processes; 0 leaves helper policy unchanged. Remote gateways
 * retain their independently configured host-side concurrency policy. */
st_auth_gateway *st_auth_gateway_open(int per_account);
void st_auth_gateway_close(st_auth_gateway *gateway);
/* Copies capability into HTTP client's private request; never into argv/log. */
st_http *st_auth_gateway_request(st_auth_gateway *gateway, st_loop *loop,
	const char *path, const char *body, size_t body_n,
	const st_http_handler *handler, bool streamed);

#endif
