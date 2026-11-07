#ifndef STING_VMTLS_LOOP_H
#define STING_VMTLS_LOOP_H

#include "sting/loop.h"
#include "sting/vmtls.h"

typedef struct st_vmtls_pending st_vmtls_pending;
enum st_vmtls_result { ST_VMTLS_AUTHENTICATED, ST_VMTLS_REJECTED, ST_VMTLS_EXPIRED };

/* Runs on the owning loop, never inline from start. On success, ownership of
 * authenticated transfers to the callback, with no fd watch or timer attached.
 * On failure it is NULL and the descriptor is already closed. Authentication
 * is not hello readiness, capability attestation or operation authorization.
 * The callback may free its pending object; it is called at most once. */
typedef void (*st_vmtls_done)(st_loop *loop, enum st_vmtls_result result,
			     st_vmtls *authenticated, void *ud);

/* Takes fd ownership even on failure. fd must not already be registered.
 * Identity bytes are consumed during this call and need not outlive it.
 * The loop must outlive pending; cancel/free all pending objects before loop
 * teardown. All calls are serialized on that loop's thread. Returns NULL on
 * setup/registration failure, with fd closed and no completion callback. */
st_vmtls_pending *st_vmtls_start(st_loop *loop, int fd, bool server,
			       const st_vmtls_identity *identity, st_vmtls_done done, void *ud);
/* Same owning loop contract, explicitly pinning v2 ALPN only. No v2 hello or
 * channel/dispatch owner enabled. st_vmtls_start remains v1-only. */
st_vmtls_pending *st_vmtls2_start(st_loop *loop, int fd, bool server,
			       const st_vmtls_identity *identity, st_vmtls_done done, void *ud);
/* Idempotent. Silently cancels a pending handshake: unregisters, cancels its
 * deadline and closes TLS/fd, suppressing completion. A completed handshake's
 * transferred transport is never affected. */
void st_vmtls_cancel(st_vmtls_pending *pending);
void st_vmtls_pending_free(st_vmtls_pending *pending);

#endif
