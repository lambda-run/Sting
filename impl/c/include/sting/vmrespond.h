#ifndef STING_VMRESPOND_H
#define STING_VMRESPOND_H

#include "sting/vmexchange.h"

typedef struct st_vmrespond st_vmrespond;
typedef struct st_vmrespond_pending st_vmrespond_pending;
typedef st_vmexchange_grant st_vmrespond_grant;
enum st_vmrespond_result { ST_VMRESPOND_REQUEST, ST_VMRESPOND_SENT, ST_VMRESPOND_REJECTED, ST_VMRESPOND_EXPIRED };

/* Consume a real server ready stream on success only. Relinquish all aliases;
 * never reuse transferred/freed C pointers. All methods serialized on loop thread.
 * No endpoint, dispatcher, channel/credit or resource-lifecycle owner enabled. */
st_vmrespond *st_vmrespond_new(st_vmready_stream *stream);
void st_vmrespond_free(st_vmrespond *server);

/* Detach before callback, which may free pending or immediately receive/send.
 * REQUEST transfers server plus independent request (st_vmreceived_free).
 * SENT transfers server, no request: a local full-frame write, NOT remote
 * acknowledgement or independently established operation/cleanup postconditions.
 * Failure closes/frees and transfers neither. Cancel is silent/idempotent while
 * pending remains live; completed handles no longer own transferred server. */
typedef void (*st_vmrespond_done)(st_loop *, enum st_vmrespond_result,
				st_vmrespond *, st_vmreceived *, void *);

/* Both starts take server ownership INCLUDING setup failures (NULL/no callback).
 * Receive copies trusted expected-target grant/budgets/expiry. One outstanding
 * create/destroy/diff request; exec fails before handoff. No next receive until
 * completed reply fully commits. Reply association is private, not caller fields.
 * Send copies/validates/encodes input during setup; no borrowed reply survives.
 * Each operation is bounded by original grant expiry, optional absolute local
 * monotonic caller deadline (0 = none), and five seconds. No queues/read-ahead or
 * retries. Local cancellation proves neither remote cancellation nor VM cleanup.
 * Cancel/free pending before loop teardown; no idle/dynamic lease cleanup here. */
st_vmrespond_pending *st_vmrespond_receive(st_loop *, st_vmrespond *, const st_vmrespond_grant *,
	int64_t deadline, st_vmrespond_done, void *ud);
st_vmrespond_pending *st_vmrespond_send(st_loop *, st_vmrespond *, const st_vmreply *,
	int64_t deadline, st_vmrespond_done, void *ud);
void st_vmrespond_cancel(st_vmrespond_pending *pending);
void st_vmrespond_pending_free(st_vmrespond_pending *pending);
#endif
