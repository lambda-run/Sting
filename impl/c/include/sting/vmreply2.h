/* vmreply2.h - bounded v2 completion-reply send for one admitted operation
 * (Go ReplyServer2). Exec consumes the settled channel-data owner; non-exec
 * consumes the bound session after dispatch postconditions. The reply binds
 * the agreement's exact request association. A full write commits the
 * outgoing sequence and is a claim, not remote processing or cleanup proof. */
#ifndef STING_VMREPLY2_H
#define STING_VMREPLY2_H
#include "sting/vmreply.h"
#include "sting/vmdata2.h"
#include "sting/vmagreement2.h"

typedef struct st_vmreply2 st_vmreply2;
typedef struct st_vmreply2_pending st_vmreply2_pending;
enum st_vmreply2_result {
	ST_VMREPLY2_SENT = 1, ST_VMREPLY2_REJECTED, ST_VMREPLY2_EXPIRED, ST_VMREPLY2_RECEIVED
};
typedef void (*st_vmreply2_done)(st_loop *, enum st_vmreply2_result, st_vmreply2 *, void *);

/* Exec path: consumes the data owner; it must already hold whole-plan
 * settlement evidence (st_vmdata2_channels_settled) for this agreement.
 * Non-exec path: consumes the session after dispatch postconditions; the
 * agreement must name a non-exec operation. Both fail leaving caller-owned
 * input open; success relinquishes all aliases. expires is the admission
 * grant's absolute deadline (0 = none). */
st_vmreply2 *st_vmreply2_new(st_vmdata2 *, const st_vmagreement2 *, int64_t expires);
st_vmreply2 *st_vmreply2_new_session(st_vmchannels2 *, const st_vmagreement2 *, int64_t expires);
void st_vmreply2_close(st_vmreply2 *);
void st_vmreply2_free(st_vmreply2 *);
/* One serialized bounded completed-reply send: phase must be Completed and
 * binding/target/operation must match the agreement association exactly.
 * Commits only after the whole header+payload write; any partial/mismatched
 * or failed send fences owner and transport. */
st_vmreply2_pending *st_vmreply2_send(st_loop *, st_vmreply2 *, const st_vmreply *,
	int64_t deadline, st_vmreply2_done, void *);
/* Client receive: read exactly one bounded completion reply against the
 * owner's retained agreement association — kind, request, binding, target,
 * operation and Completed phase all verified before delivery; any other
 * frame, mismatch, truncation or failed read fences owner and transport.
 * The callback receives the validated st_vmreply (borrowed until return). */
st_vmreply2_pending *st_vmreply2_receive(st_loop *, st_vmreply2 *,
	int64_t deadline, void (*done)(st_loop *, enum st_vmreply2_result, st_vmreply2 *,
	const st_vmreply *, void *), void *);
/* Relinquish a fresh session for the next serialized request, only after a
 * committed non-exec send or a completed non-exec receive. A consumed data
 * owner relinquishes nothing. */
st_vmchannels2 *st_vmreply2_take_session(st_vmreply2 *);
void st_vmreply2_cancel(st_vmreply2_pending *);
void st_vmreply2_pending_free(st_vmreply2_pending *);
#endif
