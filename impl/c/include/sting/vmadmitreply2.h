#ifndef STING_VMADMITREPLY2_H
#define STING_VMADMITREPLY2_H
#include "sting/vmrequest2.h"
#define ST_VMADMITREPLY2_SIZE 112
#define ST_VMADMITREPLY2_ACCEPT 1
#define ST_VMADMITREPLY2_REFUSE 2
typedef struct {
	st_vmwindows_key key;
	uint8_t operation, digest[32];
} st_vmrequest2_reference;
typedef struct {
	st_vmrequest2_reference reference;
	uint8_t decision;
} st_vmadmitreply2;
/* Strict canonical request2 bytes -> version-domain/length-separated SHA256.
 * Copies all metadata. No provenance, policy/replay/resource or processing proof.
 * Input/out may not alias. All outputs unchanged on failure, including hashing. */
int st_vmrequest2_reference_make(st_vmrequest2_reference *, const uint8_t *, size_t);
int st_vmadmitreply2_encode(uint8_t out[ST_VMADMITREPLY2_SIZE], const st_vmadmitreply2 *);
int st_vmadmitreply2_decode(st_vmadmitreply2 *, const uint8_t *, size_t);
/* Expectation is locally owned outstanding operation, NEVER adopted from reply.
 * Accept and refuse both require exact operation reference. No phase tracking. */
int st_vmadmitreply2_check(const st_vmadmitreply2 *, const st_vmrequest2_reference *);
/* Only explicitly v2 framing in admission-reply phase; header alone has no role,
 * version or phase provenance. No completion semantics or exec dispatch. */
int st_vmadmitreply2_header(const st_vmwire_header *);
int st_vmadmitreply2_frame(st_vmadmitreply2 *, const st_vmwire_header *, const uint8_t *, size_t, const st_vmrequest2_reference *);
#endif
