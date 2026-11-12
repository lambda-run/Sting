#ifndef STING_VMDATA2_H
#define STING_VMDATA2_H
#include "sting/vmchannels2.h"
#include "sting/vmwindows.h"

typedef struct st_vmdata2 st_vmdata2;
typedef struct st_vmdata2_pending st_vmdata2_pending;

/* One received or sent frame. Data is borrowed only for the duration of the
 * synchronous delivery callback; it is not a queue or retained buffer. */
typedef struct {
	uint8_t kind;       /* ST_VMWIRE_DATA/END or ST_VMWIRE2_CREDIT/DRAINED */
	uint32_t channel;
	const uint8_t *data;
	size_t size;
	uint64_t credit;
	uint8_t signal;   /* payload byte of a ST_VMWIRE2_SIGNAL event */
} st_vmdata2_event;

enum st_vmdata2_result {
	ST_VMDATA2_RECEIVED = 1, ST_VMDATA2_SENT,
	ST_VMDATA2_REJECTED, ST_VMDATA2_EXPIRED,
	/* Poll deadline hit with zero bytes consumed: a non-fencing idle the
	 * caller may retry; the owner stays live. */
	ST_VMDATA2_IDLE
};

typedef void (*st_vmdata2_done)(st_loop *, enum st_vmdata2_result,
	st_vmdata2 *, const st_vmdata2_event *, void *);

/* Consume one already-admitted plan from a bound session and serialize its
 * byte/credit/EOF/drain phase. The session must be handed off from a completed
 * admission owner. Failure leaves the session open and caller-owned; success
 * relinquishes every session alias and claims exactly one plan. It exposes no
 * dispatch, process, resource-lease, cleanup or capacity/ID release authority.
 * One serialized caller only; no read-ahead queue. */
st_vmdata2 *st_vmdata2_new(st_vmchannels2 *, const st_vmwindows_key *);
/* Idempotent close fences every lane and the raw transport. It acknowledges no
 * remote cancellation, drain, process exit, resource cleanup or lease release. */
void st_vmdata2_close(st_vmdata2 *);
void st_vmdata2_free(st_vmdata2 *);
/* Local byte/drain accounting only, never remote processing or cleanup proof. */
bool st_vmdata2_locally_ended(const st_vmdata2 *);
bool st_vmdata2_channels_settled(const st_vmdata2 *);
bool st_vmdata2_recv_room(const st_vmdata2 *, uint32_t channel, uint32_t *);

/* Receive exactly one frame. Data/End are accepted only on receive lanes; Data
 * requires locally granted receive credit, but byte EOF does not. Credit/Drained
 * are accepted only on send lanes. The five-second local cap is tightened, never
 * extended, by the absolute monotonic deadline (zero means the cap alone;
 * negative is invalid). NULL means no operation started and preserves caller
 * ownership, except that a validation or
 * I/O error fences the owner. A completed operation returns RECEIVED/SENT with
 * the owner still caller-owned; asynchronous rejection/expiry frees the owner
 * and invokes the callback with NULL. RECEIVED transfers no retained data. */
st_vmdata2_pending *st_vmdata2_receive(st_loop *, st_vmdata2 *, int64_t deadline,
	st_vmdata2_done, void *);
/* Receive like st_vmdata2_receive but a deadline hit with no bytes consumed
 * returns non-fencing ST_VMDATA2_IDLE. */
st_vmdata2_pending *st_vmdata2_poll(st_loop *, st_vmdata2 *, int64_t deadline,
	st_vmdata2_done, void *);
/* One bounded Data write on a send lane using current peer credit. Commit and
 * sequence advance only after the whole header+payload write succeeds. */
st_vmdata2_pending *st_vmdata2_send_data(st_loop *, st_vmdata2 *, uint32_t channel,
	const uint8_t *data, size_t size, int64_t deadline, st_vmdata2_done, void *);
/* One bounded Credit frame on a receive lane; commit only after full write. */
st_vmdata2_pending *st_vmdata2_grant_credit(st_loop *, st_vmdata2 *, uint32_t channel,
	uint32_t bytes, int64_t deadline, st_vmdata2_done, void *);
/* Byte EOF on a send lane; not operation completion. Full-write commit only. */
st_vmdata2_pending *st_vmdata2_send_end(st_loop *, st_vmdata2 *, uint32_t channel,
	int64_t deadline, st_vmdata2_done, void *);
/* Local receive-drain acknowledgement only after all bytes were delivered and
 * EOF was received. Not process/resource cleanup. Full-write commit only. */
st_vmdata2_pending *st_vmdata2_send_drained(st_loop *, st_vmdata2 *, uint32_t channel,
	int64_t deadline, st_vmdata2_done, void *);
/* One channel-0 Signal frame carrying a guest signal number — the only reach
 * into an in-flight exec (dispatch serializes the broker's ops). No lane or
 * window accounting; the sequence commit alone orders it against lane traffic. */
st_vmdata2_pending *st_vmdata2_signal(st_loop *, st_vmdata2 *, uint8_t sig,
	int64_t deadline, st_vmdata2_done, void *);
/* Cancel is silent and fences/frees the owner. Free once; a completed pending
 * may be freed from its callback. Callers must cancel before freeing an owner. */
void st_vmdata2_cancel(st_vmdata2_pending *);
void st_vmdata2_pending_free(st_vmdata2_pending *);
#endif
