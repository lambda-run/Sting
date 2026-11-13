#ifndef STING_VMADMISSION2_H
#define STING_VMADMISSION2_H
#include "sting/vmreceive2.h"
#include "sting/vmagreement2.h"

typedef struct st_vmadmission_server2 st_vmadmission_server2;
typedef struct st_vmadmission_server2_pending st_vmadmission_server2_pending;
typedef struct st_vmadmission_client2 st_vmadmission_client2;
typedef struct st_vmadmission_client2_pending st_vmadmission_client2_pending;
enum st_vmadmission2_result {
	ST_VMADMISSION2_RECEIPT, ST_VMADMISSION2_ACCEPTED, ST_VMADMISSION2_REFUSED,
	ST_VMADMISSION2_SENT, ST_VMADMISSION2_REJECTED, ST_VMADMISSION2_EXPIRED
};
/* Fresh server/client bound-owner constructors. Failure leaves caller ownership;
 * success relinquishes all aliases. One serialized loop, no raw/ledger/data API.
 * RECEIPT transfers server plus a receipt BORROWED by server until response;
 * caller must not free/mutate it before response. ACCEPTED/REFUSED returns server
 * and transfers the receipt back for freeing. Accept reserves exec BEFORE its full reply write;
 * ordinary capacity/ID refusal sends REFUSED without disturbing existing plans.
 * A full response is not remote processing, dispatch, completion or cleanup. */
st_vmadmission_server2 *st_vmadmission_server2_new(st_vmchannels2 *);
void st_vmadmission_server2_free(st_vmadmission_server2 *);
/* Relinquish the bound session for a later owning data phase. Valid only with no
 * borrowed receipt and no request in flight. Error leaves the server unchanged;
 * success frees the admission shell and transfers the session with no retained
 * dispatch/data authority. */
st_vmchannels2 *st_vmadmission_server2_take_session(st_vmadmission_server2 *);
typedef void (*st_vmadmission_server2_done)(st_loop *,enum st_vmadmission2_result,
	st_vmadmission_server2 *,st_vmreceived2 *,void *);
st_vmadmission_server2_pending *st_vmadmission_server2_receive(st_loop *,st_vmadmission_server2 *,
	const st_vmreceive_grant *,int64_t deadline,st_vmadmission_server2_done,void *);
st_vmadmission_server2_pending *st_vmadmission_server2_respond(st_loop *,st_vmadmission_server2 *,bool accept,
	int64_t deadline,st_vmadmission_server2_done,void *);
void st_vmadmission_server2_cancel(st_vmadmission_server2_pending *);
void st_vmadmission_server2_pending_free(st_vmadmission_server2_pending *);

/* Client submits one operation with client-relative channels (nonexec count=0).
 * Whole async request+reply bounded by grant/caller/five seconds. Input bytes/
 * policy/channels are encoded/copied at setup, never retained. ACCEPTED reserves
 * locally only after exact reference validation; REFUSED consumes the wire ID but
 * reserves nothing. Any partial/mismatched/lost exchange terminally closes/frees
 * and returns neither client nor decision. No implicit retry or dispatch. */
st_vmadmission_client2 *st_vmadmission_client2_new(st_vmchannels2 *);
void st_vmadmission_client2_free(st_vmadmission_client2 *);
/* Relinquish the bound session for a later owning data phase. Valid only when no
 * client pending exchange is live (serialized caller). Error leaves the client
 * unchanged; success frees the client shell and transfers the session with no
 * retained dispatch/data authority. */
st_vmchannels2 *st_vmadmission_client2_take_session(st_vmadmission_client2 *);
/* Relinquish the session while keeping the client shell and its admission
 * ledger — a reply exchange owns it transiently, then attach_session hands
 * a live, unclaimed session back so this ledger serializes the next
 * request. The pair replaces take_session where the client (not a data
 * phase) stays the session's owner. */
st_vmchannels2 *st_vmadmission_client2_detach_session(st_vmadmission_client2 *);
int st_vmadmission_client2_attach_session(st_vmadmission_client2 *,st_vmchannels2 *);
/* True while the client holds a live, idle serialized session a warm pool
 * may admit on: authenticated transport, unfenced decoder, unsaturated
 * sequence, no stashed reply and no outstanding channel usage. */
int st_vmadmission_client2_live(const st_vmadmission_client2 *);
typedef void (*st_vmadmission_client2_done)(st_loop *,enum st_vmadmission2_result,st_vmadmission_client2 *,void *);
st_vmadmission_client2_pending *st_vmadmission_client2_start(st_loop *,st_vmadmission_client2 *,
	const st_vmreceive_grant *,const st_vmrequest *operation,const st_vmwindows_channel *,size_t,
	int64_t deadline,st_vmadmission_client2_done,void *);
void st_vmadmission_client2_cancel(st_vmadmission_client2_pending *);
void st_vmadmission_client2_pending_free(st_vmadmission_client2_pending *);

/* Immutable admission agreement/record views (vmagreement2.h): the last
 * accepted agreement (NULL when none), and snapshots of every committed
 * record in wire request order. Return the total count; out receives min(
 * count,max) entries. Record agreements are borrowed while the owner lives. */
const st_vmagreement2 *st_vmadmission_server2_agreement(const st_vmadmission_server2 *);
size_t st_vmadmission_server2_records(const st_vmadmission_server2 *,st_vmadmission2_record *out,size_t max);
const st_vmagreement2 *st_vmadmission_client2_agreement(const st_vmadmission_client2 *);
size_t st_vmadmission_client2_outstanding(const st_vmadmission_client2 *,st_vmadmission2_record *out,size_t max);
#endif
