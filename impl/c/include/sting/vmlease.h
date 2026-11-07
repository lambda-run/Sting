/* vmlease.h - broker-side target/content lease ownership (Go LeaseRegistry2).
 * One immutable trusted policy binds exact session/incarnation, target and
 * content digests to a single live incarnation; grants issue only while the
 * lease lives, so cross-session/target/baseline reuse cannot produce one.
 * Revocation/expiry fences outstanding operations; disconnect makes them
 * explicit reconciliation claims, never success. No dispatch/cleanup
 * authority or resource reclamation is performed. */
#ifndef STING_VMLEASE_H
#define STING_VMLEASE_H
#include "sting/vmreceive.h"
#include "sting/vmhello2.h"

typedef struct st_vmlease2 st_vmlease2;
typedef struct st_vmlease_registry2 st_vmlease_registry2;
/* One immutable outstanding-operation claim (request ID + operation kind). */
typedef struct { uint64_t request; uint8_t operation; } st_vmlease2_op;

st_vmlease_registry2 *st_vmlease_registry2_new(void);
void st_vmlease_registry2_free(st_vmlease_registry2 *);

/* Bind one lease to an incarnation. The policy must already carry the same
 * valid binding, nonzero target and valid contract/allowed bits; at most one
 * live lease per binding. ttl_ns==0 means no lease TTL. */
st_vmlease2 *st_vmlease2_issue(st_vmlease_registry2 *, const st_vmrequest_policy *, int64_t ttl_ns);
/* Current grant for the request owners; -1 when dead/expired/foreign. */
int st_vmlease2_grant(st_vmlease_registry2 *, const st_vmhello_binding *, st_vmreceive_grant *out);
/* Record/settle outstanding ops; dup/bad request refusals keep the lease. */
int st_vmlease2_admitted(st_vmlease2 *, uint64_t request, uint8_t operation);
int st_vmlease2_settled(st_vmlease2 *, uint64_t request);
/* Snapshot outstanding claims (live or terminated); returns total count. */
size_t st_vmlease2_outstanding(const st_vmlease2 *, st_vmlease2_op *out, size_t max);
/* Terminate: no further grants; outstanding kept for reconciliation. */
void st_vmlease2_revoke(st_vmlease2 *);
/* Transport loss: terminate and copy claims out; returns claim count. */
size_t st_vmlease2_disconnect(st_vmlease2 *, st_vmlease2_op *out, size_t max);
/* Explicit restart reconciliation: adopt claims from a terminated lease into
 * a different live lease. All claims must name real outstanding ops or the
 * whole call refuses without adopting any. Returns count, -1 on refusal. */
int st_vmlease2_reconcile(st_vmlease_registry2 *, const st_vmhello_binding *old_binding,
	const st_vmhello_binding *new_binding, const st_vmlease2_op *claims, size_t n);
/* 1 revoked, 2 expired, 3 disconnected; provenance only. */
uint8_t st_vmlease2_reason(const st_vmlease2 *);
#endif
