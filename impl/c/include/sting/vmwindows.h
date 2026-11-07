#ifndef STING_VMWINDOWS_H
#define STING_VMWINDOWS_H

#include "sting/vmhello.h"
#include "sting/vmwindow.h"

#define ST_VMWINDOWS_MAX_CHANNELS 64
#define ST_VMWINDOWS_MAX_BYTES 16777216
enum st_vmwindows_direction { ST_VMWINDOWS_RECEIVE = 1, ST_VMWINDOWS_SEND };
enum st_vmwindows_action {
	ST_VMWINDOWS_PREPARE_CREDIT = 1, ST_VMWINDOWS_COMMIT_CREDIT,
	ST_VMWINDOWS_ACCEPT_DATA, ST_VMWINDOWS_RELEASE_DATA, ST_VMWINDOWS_RECEIVE_END,
	ST_VMWINDOWS_GRANT_CREDIT, ST_VMWINDOWS_PREPARE_DATA,
	ST_VMWINDOWS_PREPARE_END, ST_VMWINDOWS_COMMIT_WRITE,
	ST_VMWINDOWS_PREPARE_DRAINED, ST_VMWINDOWS_COMMIT_DRAINED,
	ST_VMWINDOWS_ACCEPT_DRAINED
};
typedef struct { uint32_t id, capacity; uint8_t direction; } st_vmwindows_channel;
typedef struct {
	st_vmhello_binding binding;
	uint8_t target[16];
	uint64_t request;
} st_vmwindows_key;
typedef struct st_vmwindows st_vmwindows;

/* Copy a trusted local immutable channel plan and exact association. This local
 * accounting owner stores NO bytes and proves no current lease/resource/operation
 * authority. Reserve summed CAPACITY, not buffered usage. Explicit 1..64 lanes,
 * each 1..1 MiB, sum <= explicit aggregate <=16 MiB. No defaults/auto-open/queues.
 * One serialized owner, no borrowed input or mutable window pointers escape.
 * Session-wide admission across multiple request plans is a separate gate. */
st_vmwindows *st_vmwindows_new(const st_vmwindows_key *, uint64_t aggregate,
	const st_vmwindows_channel *, size_t count);
void st_vmwindows_free(st_vmwindows *);
/* All errors fence every lane. Byte actions require nonzero n, commit/EOF zero.
 * Caller owns framing, full-write ordering, buffers and delivery evidence. */
int st_vmwindows_step(st_vmwindows *, const st_vmwindows_key *, uint32_t channel,
	uint8_t action, uint32_t n);
void st_vmwindows_abort(st_vmwindows *);
/* Drained receive EOF + full-write send EOF only, NOT remote drain/cancel ack,
 * process exit, operation completion or cleanup. Never recycle IDs/capacity on
 * this evidence: plan capacity remains reserved until this whole object is freed.
 * Abort/free acknowledges no remote cancellation or guest resource cleanup. */
bool st_vmwindows_locally_ended(const st_vmwindows *);
/* Every receive lane's local drain acknowledgement fully wrote and every send
 * lane received a validated peer drained claim. No peer honesty, process exit,
 * operation/resource cleanup, lease authority or ID/capacity reuse implied. */
bool st_vmwindows_channels_settled(const st_vmwindows *);
/* Committed send-window credit on a send lane (what the local side may still
 * write) and grantable room on a receive lane (limit-credit-buffered: the
 * amount a GrantCredit may top up without exceeding the window). */
bool st_vmwindows_send_credit(const st_vmwindows *, uint32_t channel, uint32_t *out);
bool st_vmwindows_recv_room(const st_vmwindows *, uint32_t channel, uint32_t *out);
#endif
