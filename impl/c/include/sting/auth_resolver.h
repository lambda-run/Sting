#ifndef STING_AUTH_RESOLVER_H
#define STING_AUTH_RESOLVER_H

/* Private, serialized stdio transport to the bundled credential resolver.
 * Resolves all access-only credentials; caller frees *out (raw result JSON).
 * Empty arrays are success. Frames are bounded to 1 MiB; one 120-second budget
 * covers waiting for the serialized owner and the exchange. Transport/engine
 * errors discard and reap the backend; the next
 * call starts a fresh helper, never a stale credential fallback. Environment
 * changes restart it so helper/store/config/broker selection stays current.
 * Serialize setenv/unsetenv with exchanges. Darwin suppresses SIGPIPE on the
 * owned pipe description, without changing caller masks/dispositions/pending
 * signals; Linux fences its generated SIGPIPE with a restored thread mask.
 * Active-exchange cancellation discards/reaps the helper and releases its
 * serialized owner. Queued cancellation/expiry leaves that owner untouched.
 * Deferred cancellation and the caller's cancellation-enable state are
 * respected; asynchronous cancellation is not supported. */
int st_auth_resolver_json(const char *provider, const char *session, char **out);

#endif
