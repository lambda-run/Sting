#ifndef STING_VMEXCHANGE_H
#define STING_VMEXCHANGE_H

#include "sting/vmreceive.h"
#include "sting/vmreply.h"

typedef struct st_vmexchange st_vmexchange;
typedef struct st_vmexchange_pending st_vmexchange_pending;
typedef struct {
	st_vmreceive_grant request;
	uint64_t max_files, max_bytes;
} st_vmexchange_grant;
enum st_vmexchange_result { ST_VMEXCHANGE_COMPLETED, ST_VMEXCHANGE_REJECTED, ST_VMEXCHANGE_EXPIRED };

/* Consume an unmodified real client ready stream on success only. Relinquish
 * every alias; live shallow copies/reused claims fail, dangling C pointers remain
 * invalid. All calls serialized on loop thread. No endpoint/dispatcher enabled. */
st_vmexchange *st_vmexchange_new(st_vmready_stream *stream);
void st_vmexchange_free(st_vmexchange *exchange);
void st_vmexchange_reply_free(st_vmreply *reply);

/* Detach watches/timers before callback, which may free pending, free returned
 * objects, or start another call immediately. COMPLETED transfers exchange and
 * an independently owned completed CLAIM (inspect its outcome; not necessarily
 * success). Other results close/free and return neither. Cancel is silent. */
typedef void (*st_vmexchange_done)(st_loop *, enum st_vmexchange_result,
				 st_vmexchange *, st_vmreply *, void *);

/* Takes exchange ownership INCLUDING setup failures (NULL, no callback).
 * Copies/validates/encodes request and trusted grant during setup; no borrowed
 * request views survive start. Supports create/destroy/diff only; exec fails
 * before writing until channel/credit/EOF/drain ownership exists.
 * Absolute monotonic optional deadline (0 = none); mandatory grant expiry and
 * five-second whole-call cap bound writes and reads together. One outstanding
 * call, no queues/read-ahead/retry. Preserve hello sequencing and internal IDs.
 * A local cancellation does not acknowledge remote cancellation or guest cleanup.
 * Cancel/free pending before loop teardown; no dynamic/idle lease owner here. */
st_vmexchange_pending *st_vmexchange_start(st_loop *loop, st_vmexchange *exchange,
	const st_vmexchange_grant *grant, const st_vmrequest *request, int64_t deadline,
	st_vmexchange_done done, void *ud);
void st_vmexchange_cancel(st_vmexchange_pending *pending); /* idempotent while live */
void st_vmexchange_pending_free(st_vmexchange_pending *pending);
#endif
