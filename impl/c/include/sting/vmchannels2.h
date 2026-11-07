#ifndef STING_VMCHANNELS2_H
#define STING_VMCHANNELS2_H
#include "sting/vmready2.h"
#include "sting/vmadmit.h"

typedef struct st_vmchannels2 st_vmchannels2;
/* Consume an original v2 ready stream only on success. Failure leaves it open,
 * unchanged and owned by caller. Uses private negotiated budget, not caller-
 * supplied public profile. Caller relinquishes ALL stream aliases on success.
 * Expected binding/role are trusted local inputs. One serialized caller/loop.
 * No raw I/O, wire request/plan schema, payload storage or exec is exposed. */
st_vmchannels2 *st_vmchannels2_new(st_vmready2_stream *, const st_vmhello_binding *, bool server);
int st_vmchannels2_reserve(st_vmchannels2 *, const st_vmwindows_key *, const st_vmwindows_channel *, size_t);
/* Step failures abort all plans AND close/free the owned TLS stream. */
int st_vmchannels2_step(st_vmchannels2 *, const st_vmwindows_key *, uint32_t, uint8_t, uint32_t);
int st_vmchannels2_get_usage(const st_vmchannels2 *, st_vmadmit_usage *);
bool st_vmchannels2_locally_ended(const st_vmchannels2 *, const st_vmwindows_key *);
bool st_vmchannels2_channels_settled(const st_vmchannels2 *, const st_vmwindows_key *);
/* Idempotent close on a live handle; reservations remain in usage snapshots.
 * No remote cleanup/cancellation acknowledgement or reuse permission implied.
 * Free once, relinquishing all aliases. Null close/free are harmless. */
void st_vmchannels2_close(st_vmchannels2 *);
void st_vmchannels2_free(st_vmchannels2 *);
#endif
