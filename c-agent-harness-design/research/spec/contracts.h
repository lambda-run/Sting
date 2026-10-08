#ifndef HARNESS_RESEARCH_CONTRACTS_H
#define HARNESS_RESEARCH_CONTRACTS_H
/* Proposed C17 signatures only. No linked implementation or stable ABI exists.
 * Structs below are API values, NEVER a durable on-disk encoding.
 */
#include <stddef.h>
#include <stdint.h>

typedef struct { uint8_t bytes[32]; } h_digest;
typedef struct { uint8_t bytes[16]; } h_id;
typedef struct { uint32_t domain; h_id object; h_digest revision; } h_ref;
typedef struct {
    uint32_t slot;
    uint32_t kind;
    uint64_t generation;
    uint64_t runtime_incarnation;
} h_handle;
typedef struct {
    h_id actor;
    uint64_t incarnation;
    h_ref attempt;
} h_fence;

typedef enum {
    H_OK, H_STALE, H_CANCELLED, H_INCOMPLETE, H_UNAUTHORIZED,
    H_CONFLICT, H_NOMEM, H_UNAVAILABLE, H_INVALID, H_UNKNOWN_OUTCOME
} h_status;
typedef enum {
    H_QUERY_COMPUTING, H_QUERY_COMPLETE, H_QUERY_INCOMPLETE,
    H_QUERY_UNKNOWN, H_QUERY_FAILED, H_QUERY_CANCELLED
} h_query_state;
typedef enum {
    H_EFFECT_NONE, H_EFFECT_POSSIBLE, H_EFFECT_KNOWN_APPLIED,
    H_EFFECT_KNOWN_NOT_APPLIED, H_EFFECT_COMPENSATED, H_EFFECT_UNKNOWN
} h_effect_state;

typedef struct h_runtime h_runtime;
typedef struct h_snapshot h_snapshot;
typedef struct h_borrow_guard h_borrow_guard;
typedef struct h_owned_result h_owned_result;
typedef struct h_query_request h_query_request;
typedef struct h_publication_request h_publication_request;

/* Success returns an owned reference. Lookup + retain synchronizes with free.
 * Caller releases exactly once. A release is not implicitly idempotent. */
h_status h_snapshot_acquire(h_runtime *, h_ref root, h_snapshot **out_owned);
void h_snapshot_release(h_snapshot *owned);

/* Guard is executor-local, ends before yield, and keeps snapshot retained.
 * Borrowed bytes may not be stored in messages, callbacks, or durable frames. */
h_status h_borrow_begin(h_snapshot *, h_borrow_guard **out_guard);
h_status h_borrow_bytes(h_borrow_guard *, h_ref object,
                        const uint8_t **out_borrowed, size_t *out_size);
void h_borrow_end(h_borrow_guard *owned_guard);

typedef void (*h_completion)(void *context_owned_by_call, h_status,
                             h_owned_result *result_owned_by_callback);
typedef void (*h_context_drop)(void *context_owned_by_call);

/* Submit copies request before return.
 * H_OK transfers callback-context ownership to the runtime. While the runtime
 * remains alive (including controlled shutdown), it delivers exactly one terminal
 * callback on the declared executor, then calls drop once. Process crash ends
 * this in-memory delivery contract; recovery uses durable operation lookup and
 * must never restore an old callback address or context pointer.
 * Rejection transfers nothing and schedules no callback or drop.
 * Callback owns a non-NULL result and must release it even if its fence is stale.
 * Cancellation requests a terminal outcome; it never suppresses cleanup.
 * Callback-context destruction after callback prohibits retaining that context.
 */
h_status h_query_submit(h_runtime *, const h_query_request *, h_fence,
                        h_completion, void *context, h_context_drop,
                        h_id *out_operation);
void h_result_release(h_owned_result *owned);

/* Cancellation is idempotent by command ID, and fences eligibility.
 * H_OK means cancellation intent accepted, NOT remote effect settlement. */
h_status h_operation_cancel(h_runtime *, h_id command, h_id operation);

/* Request references immutable candidate/evidence/receipts. All expensive
 * validation runs beforehand. This call queues a short authoritative decision.
 * Duplicate operation + equal request digest returns its retained outcome;
 * duplicate ID + different digest is invalid. Unknown outcome requires lookup.
 */
h_status h_publication_submit(h_runtime *, h_id operation,
                              const h_publication_request *, h_fence,
                              h_completion, void *context, h_context_drop);
h_status h_operation_lookup(h_runtime *, h_id operation,
                            h_ref *out_outcome_record);

#endif
