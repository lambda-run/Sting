/* vmbuffered2.h - owned bounded input/output buffers over one serialized
 * v2 data owner (Go ChannelBuffered2). Per-lane queues cap at the immutable
 * admitted capacity; sends drain fairly across lanes one bounded frame at a
 * time so control operations interleave. No dispatch/lease/release/exec. */
#ifndef STING_VMBUFFERED2_H
#define STING_VMBUFFERED2_H
#include "sting/vmdata2.h"
#include "sting/vmagreement2.h"

typedef struct st_vmbuffered2 st_vmbuffered2;
typedef struct st_vmbuffered2_pending st_vmbuffered2_pending;
enum st_vmbuffered2_result {
	ST_VMBUFFERED2_DONE = 1, ST_VMBUFFERED2_RECEIVED,
	ST_VMBUFFERED2_REJECTED, ST_VMBUFFERED2_EXPIRED
};

/* Consume one live data owner and bind owned bounded queues to every lane of
 * its admitted agreement; the agreement key must match the owner's plan key.
 * Failure leaves the data owner open and caller-owned; success relinquishes
 * all aliases. One serialized loop/caller. */
st_vmbuffered2 *st_vmbuffered2_new(st_vmdata2 *, const st_vmagreement2 *);
void st_vmbuffered2_close(st_vmbuffered2 *);
void st_vmbuffered2_free(st_vmbuffered2 *);

/* Owned bounded queue ops: -1 with st_err on a live owner refuses a missing,
 * wrong-direction, empty or over-capacity write; it never fences the owner. */
int st_vmbuffered2_enqueue(st_vmbuffered2 *, uint32_t channel, const uint8_t *, size_t);
uint64_t st_vmbuffered2_queued(const st_vmbuffered2 *, uint32_t channel);
uint64_t st_vmbuffered2_buffered(const st_vmbuffered2 *, uint32_t channel);
size_t st_vmbuffered2_read(st_vmbuffered2 *, uint32_t channel, uint8_t *out, size_t max);
bool st_vmbuffered2_idle(const st_vmbuffered2 *);

typedef void (*st_vmbuffered2_done)(st_loop *, enum st_vmbuffered2_result,
	st_vmbuffered2 *, const st_vmdata2_event *, void *);

/* One fair send step: the next send lane in round-robin order with queued
 * bytes and committed peer credit writes one <=64KiB frame. DONE reports
 * whether a frame wrote (no frame waits for ungranted credit and cannot
 * fence on that alone). */
st_vmbuffered2_pending *st_vmbuffered2_pump(st_loop *, st_vmbuffered2 *, int64_t deadline,
	st_vmbuffered2_done, void *);
/* Exactly one inbound frame: Data lands in the lane's owned bounded buffer;
 * Credit/End/Drained are forwarded to the callback's borrowed event. */
st_vmbuffered2_pending *st_vmbuffered2_receive(st_loop *, st_vmbuffered2 *, int64_t deadline,
	st_vmbuffered2_done, void *);
/* Control pass-throughs, each independently bounded: grant receive credit,
 * end a send lane, acknowledge drain. */
st_vmbuffered2_pending *st_vmbuffered2_grant(st_loop *, st_vmbuffered2 *, uint32_t channel,
	uint32_t bytes, int64_t deadline, st_vmbuffered2_done, void *);
st_vmbuffered2_pending *st_vmbuffered2_end(st_loop *, st_vmbuffered2 *, uint32_t channel,
	int64_t deadline, st_vmbuffered2_done, void *);
st_vmbuffered2_pending *st_vmbuffered2_drained(st_loop *, st_vmbuffered2 *, uint32_t channel,
	int64_t deadline, st_vmbuffered2_done, void *);
void st_vmbuffered2_cancel(st_vmbuffered2_pending *);
void st_vmbuffered2_pending_free(st_vmbuffered2_pending *);
/* Whether a pump pending actually wrote a data frame (no-frame steps and
 * every other operation report false). */
bool st_vmbuffered2_pending_progress(const st_vmbuffered2_pending *);
#endif
