#ifndef STING_VMREADY2_H
#define STING_VMREADY2_H

#include "sting/loop.h"
#include "sting/vmhello2.h"
#include "sting/vmtls.h"

typedef struct st_vmready2_pending st_vmready2_pending;
/* Serialized v2 stream ownership, not enforcement/admission/dispatch authority.
 * Preserve the continuous decoder; no application bytes are consumed by hello.
 * Do not copy/modify/free private provenance or reset a transferred decoder. */
typedef struct {
	st_vmtls *tls;
	st_vmwire_decoder decoder;
	st_vmhello2_contract agreement;
	uint64_t next_sequence;
	void *owner_private;
} st_vmready2_stream;

enum st_vmready2_result { ST_VMREADY2_READY, ST_VMREADY2_REJECTED, ST_VMREADY2_EXPIRED };
/* At most once on owning loop. Success transfers stream with watches/timer
 * detached; failure closes TLS and passes NULL. May free pending in callback.
 * Cancel is silent. Every call must be serialized on the loop thread. */
typedef void (*st_vmready2_done)(st_loop *, enum st_vmready2_result, st_vmready2_stream *, void *);
/* Takes authenticated TLS ownership on ALL paths. Requires explicitly v2 TLS,
 * an unregistered fd and trusted local binding/profile. Generates OS-random
 * nonce and enforces an independent five-second hello cap. NULL means setup
 * failure with no callback. No fallback, endpoint or operation owner enabled. */
st_vmready2_pending *st_vmready2_start(st_loop *, st_vmtls *, bool server,
	const st_vmhello_binding *, const st_vmhello2_contract *, st_vmready2_done, void *);
void st_vmready2_cancel(st_vmready2_pending *);
void st_vmready2_pending_free(st_vmready2_pending *);
void st_vmready2_stream_free(st_vmready2_stream *);
#endif
