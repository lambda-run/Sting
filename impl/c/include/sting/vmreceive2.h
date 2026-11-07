#ifndef STING_VMRECEIVE2_H
#define STING_VMRECEIVE2_H
#include "sting/vmchannels2.h"
#include "sting/vmreceive.h"
#include "sting/vmadmitreply2.h"
typedef struct st_vmreceive2 st_vmreceive2;
typedef struct st_vmreceive2_pending st_vmreceive2_pending;
typedef struct st_vmreceived2 st_vmreceived2;
/* Consume a FRESH server bound owner on success only. Failure leaves it caller-
 * owned/open. All aliases relinquished on success; serialized owning loop only.
 * No raw stream/ledger/admission/credit/dispatch API escapes. */
st_vmreceive2 *st_vmreceive2_new(st_vmchannels2 *);
/* Relinquish the owned session from an idle request-only receiver. Error leaves
 * the receiver unchanged. Success transfers the session with no retained
 * request/dispatch/lease authority; the caller must first observe an idle
 * receiver and then hand the same session to exactly one later owner. */
st_vmchannels2 *st_vmreceive2_take(st_vmreceive2 *);
void st_vmreceive2_free(st_vmreceive2 *);
void st_vmreceived2_free(st_vmreceived2 *);
/* Immutable borrowed snapshots until receipt free. request is NULL on policy
 * refusal; neither permitted nor request is acceptance/current dispatch authority. */
const st_vmwire_header *st_vmreceived2_header(const st_vmreceived2 *);
const st_vmrequest2_reference *st_vmreceived2_reference(const st_vmreceived2 *);
const st_vmrequest2 *st_vmreceived2_request(const st_vmreceived2 *);
enum st_vmreceive2_result { ST_VMRECEIVE2_PERMITTED, ST_VMRECEIVE2_REFUSED, ST_VMRECEIVE2_REJECTED, ST_VMRECEIVE2_EXPIRED };
/* Successful permitted/refused receipt transfers receiver + owned receipt, with
 * watches/timers detached; callback may free pending or immediately receive again.
 * Rejected/expired closes/frees all accounting/transport and passes NULL objects.
 * Cancel is silent. Every request ID, INCLUDING refusals, is consumed before
 * payload allocation, independently of the ledger's accepted watermark. */
typedef void (*st_vmreceive2_done)(st_loop *,enum st_vmreceive2_result,st_vmreceive2 *,st_vmreceived2 *,void *);
/* Takes receiver ownership on ALL paths; setup failure returns NULL/no callback.
 * Trusted current grant, exact negotiated binding/contract, nonzero target and
 * expiry required. Allowed=0 permits deny-all refusal. Optional absolute monotonic
 * deadline (0 absent), grant expiry and five-second cap bound IO/handoff.
 * Request-only/no read-ahead. No automatic reply, reservation, acceptance or exec.
 * Snapshot expiry is not dynamic revocation or authoritative resource cleanup. */
st_vmreceive2_pending *st_vmreceive2_start(st_loop *,st_vmreceive2 *,const st_vmreceive_grant *,int64_t deadline,st_vmreceive2_done,void *);
void st_vmreceive2_cancel(st_vmreceive2_pending *);
void st_vmreceive2_pending_free(st_vmreceive2_pending *);
#endif
