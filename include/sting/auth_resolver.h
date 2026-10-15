#ifndef STING_AUTH_RESOLVER_H
#define STING_AUTH_RESOLVER_H

/* Private, serialized stdio transport to the bundled credential resolver.
 * Resolves all access-only credentials; caller frees *out (raw result JSON).
 * Empty arrays are success. Frames are bounded to 1 MiB and each exchange to
 * 120 seconds. Transport/engine errors discard and reap the backend; the next
 * call starts a fresh helper, never a stale credential fallback. Environment
 * changes restart it so helper/store/config/broker selection stays current. */
int st_auth_resolver_json(const char *provider, const char *session, char **out);

#endif
