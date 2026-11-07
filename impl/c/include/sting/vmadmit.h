#ifndef STING_VMADMIT_H
#define STING_VMADMIT_H

#include "sting/vmhello2.h"

typedef struct st_vmadmit st_vmadmit;
typedef struct {
	uint64_t capacity_bytes;
	uint16_t channels, requests;
	uint64_t last_request;
	bool failed;
} st_vmadmit_usage;
/* Shared trusted LOCAL connection budget, not transport provenance, a current
 * lease, allocation, wire channel schema or exec authority. Serialized owner.
 * Copies all metadata; owns all plans/counters with no mutable windows exposed.
 * Reservations and IDs last until free, even after EOF/settlement/abort. There
 * is no release/reuse API before an authoritative lifecycle owner exists. */
st_vmadmit *st_vmadmit_new(const st_vmhello_binding *, const st_vmhello2_windows *);
void st_vmadmit_free(st_vmadmit *);
/* Whole-plan atomic refusal: errors leave all ledger state unchanged. Accepted
 * request IDs strictly increase and channel IDs never repeat across plans.
 * Future transport/request owner separately consumes ALL wire request IDs,
 * including refusals; a local refusal does not establish wire replay safety. */
int st_vmadmit_reserve(st_vmadmit *, const st_vmwindows_key *, const st_vmwindows_channel *, size_t);
/* Step errors terminally fence EVERY plan; no capacity/ID reuse or remote cleanup
 * implied. Caller must fence its transport. Null abort/free are harmless. */
int st_vmadmit_step(st_vmadmit *, const st_vmwindows_key *, uint32_t channel, uint8_t action, uint32_t n);
void st_vmadmit_abort(st_vmadmit *);
/* Usage remains available after abort, retaining all reservations. Error leaves
 * output unchanged. End/settlement queries are false for missing/failed keys. */
int st_vmadmit_get_usage(const st_vmadmit *, st_vmadmit_usage *);
bool st_vmadmit_locally_ended(const st_vmadmit *, const st_vmwindows_key *);
bool st_vmadmit_channels_settled(const st_vmadmit *, const st_vmwindows_key *);
#endif
