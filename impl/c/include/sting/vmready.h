#ifndef STING_VMREADY_H
#define STING_VMREADY_H

#include "sting/loop.h"
#include "sting/vmhello.h"
#include "sting/vmtls.h"

typedef struct st_vmready_pending st_vmready_pending;
/* Serialized application stream ownership. Keep decoder sequence state across
 * hello; next_sequence is the first outgoing application sequence (3/2 for
 * client/server). No operation authorization or capability attestation implied.
 * No application bytes are consumed ahead of the completed hello. */
typedef struct {
	st_vmtls *tls;
	st_vmwire_decoder decoder;
	st_vmhello_contract agreement;
	uint64_t next_sequence;
	void *owner_private; /* library-owned; do not modify/copy/free separately */
} st_vmready_stream;

enum st_vmready_result { ST_VMREADY_READY, ST_VMREADY_REJECTED, ST_VMREADY_EXPIRED };
/* Asynchronous, at most once, on the owning loop. Success transfers stream
 * ownership with no watch/timer attached; failure closes TLS and passes NULL.
 * May free pending from callback. Cancel suppresses completion. */
typedef void (*st_vmready_done)(st_loop *loop, enum st_vmready_result result,
			       st_vmready_stream *stream, void *ud);

/* Takes ownership of authenticated TLS, including all setup failures. Its fd
 * must be unregistered. Do not register/read/write it elsewhere while pending.
 * Expected binding and enforced contract/budget must be trusted bootstrap/probe
 * state, not peer claims.
 * Generates a fresh OS-random nonce and enforces a separate five-second hello
 * deadline. Returns NULL (no callback) on setup failure. All calls serialized
 * on loop thread; cancel/free pending before loop teardown. */
st_vmready_pending *st_vmready_start(st_loop *loop, st_vmtls *tls, bool server,
				   const st_vmhello_binding *binding,
				   const st_vmhello_contract *contract, st_vmready_done done, void *ud);
void st_vmready_cancel(st_vmready_pending *pending); /* idempotent, silent */
void st_vmready_pending_free(st_vmready_pending *pending);
void st_vmready_stream_free(st_vmready_stream *stream);

#endif
