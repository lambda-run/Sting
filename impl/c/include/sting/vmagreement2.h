/* vmagreement2.h - the immutable complementary admission agreement one
 * accepted admission produces identically at both v2 endpoints: the exact
 * operation reference association plus the local-direction lane plan of the
 * owning TLS role, derived only from privately retained canonical request
 * bytes and the privately negotiated budget, never from reply fields. It is
 * published only after the full-write (server) or verified full-read
 * (client) peer confirmation of the reply. A transport admission record:
 * no resource lease, dispatch authority, byte I/O or cleanup proof. */
#ifndef STING_VMAGREEMENT2_H
#define STING_VMAGREEMENT2_H
#include "sting/vmadmitreply2.h"

typedef struct st_vmagreement2 st_vmagreement2;

/* Owner-internal constructor: valid exact reference required; lanes NULL or
 * the already validated immutable local-direction plan (copied). */
st_vmagreement2 *st_vmagreement2_make(const st_vmrequest2_reference *,const st_vmwindows_channel *,uint16_t count);
void st_vmagreement2_free(st_vmagreement2 *);
const st_vmwindows_key *st_vmagreement2_key(const st_vmagreement2 *);
uint8_t st_vmagreement2_operation(const st_vmagreement2 *);
/* Copies out the immutable local-direction lane plan (0 for non-exec). */
uint16_t st_vmagreement2_lanes(const st_vmagreement2 *,st_vmwindows_channel *out,uint16_t max);

/* One immutable committed admission record: the wire request, its exact
 * retained reference and the committed reply decision; agreement is borrowed
 * (NULL when refused) and stays valid while its exchange owner lives. */
typedef struct {
	uint64_t request;
	st_vmrequest2_reference reference;
	uint8_t decision; /* ST_VMADMITREPLY2_ACCEPT or ST_VMADMITREPLY2_REFUSE */
	const st_vmagreement2 *agreement;
} st_vmadmission2_record;

#endif
