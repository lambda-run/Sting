#ifndef STING_VMRECEIVE_H
#define STING_VMRECEIVE_H

#include "sting/vmready.h"
#include "sting/vmrequest.h"

typedef struct st_vmreceive st_vmreceive;
typedef struct st_vmreceive_pending st_vmreceive_pending;
typedef struct {
	st_vmrequest_policy policy;
	int64_t expires; /* absolute st_mono_ns(), mandatory current trusted snapshot */
} st_vmreceive_grant;
typedef struct {
	st_vmwire_header header;
	st_vmrequest request; /* immutable views into this allocation's owned payload */
	uint8_t payload[];
} st_vmreceived;
enum st_vmreceive_result { ST_VMRECEIVE_REQUEST, ST_VMRECEIVE_REJECTED, ST_VMRECEIVE_EXPIRED };

/* Consume a real, unmodified server stream on success only. Relinquish every
 * alias; do not copy streams or reuse consumed/freed C pointers. All methods
 * serialized on the owning loop thread. No endpoint/dispatcher/channel enabled. */
st_vmreceive *st_vmreceive_new(st_vmready_stream *stream);
void st_vmreceive_free(st_vmreceive *receiver);
void st_vmreceived_free(st_vmreceived *request);

/* Asynchronous at most once. Watches/timer detach before callback, which may
 * free pending, free returned objects or start the next receive immediately.
 * Success transfers receiver and independently owned request. Failure closes
 * transport and passes NULL for both. Cancel suppresses callback. */
typedef void (*st_vmreceive_done)(st_loop *, enum st_vmreceive_result,
				st_vmreceive *, st_vmreceived *, void *);

/* Takes receiver ownership, INCLUDING setup failures (NULL/no callback).
 * grant must be trusted expected-target ownership, not peer-derived policy.
 * deadline is optional absolute monotonic caller deadline (zero = no caller cap).
 * Earliest of deadline, grant expiry and five seconds bounds this one receive.
 * No read-ahead or sequence reset. Any failure/cancellation is terminal; raw TLS
 * free does not send close_notify. Free/cancel pending before loop teardown.
 * This is not dynamic revocation, idle expiry or resource/lease cleanup. */
st_vmreceive_pending *st_vmreceive_start(st_loop *loop, st_vmreceive *receiver,
	const st_vmreceive_grant *grant, int64_t deadline, st_vmreceive_done done, void *ud);
void st_vmreceive_cancel(st_vmreceive_pending *pending);
void st_vmreceive_pending_free(st_vmreceive_pending *pending);
#endif
