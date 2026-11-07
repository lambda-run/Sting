#ifndef STING_VMREQUEST2_H
#define STING_VMREQUEST2_H
#include "sting/vmrequest.h"
#include "sting/vmplan2.h"
#define ST_VMREQUEST2_PREFIX 80u
#define ST_VMREQUEST2_MAX (ST_VMREQUEST2_PREFIX+ST_VMREQUEST_EXEC_MAX+ST_VMPLAN2_MAX)
typedef struct {
	uint64_t request;
	st_vmrequest operation;
	st_vmplan2 plan; /* exec requires exact lanes; other operations require count 0 */
} st_vmrequest2;
/* Explicit v2 envelope, shared typed operation bodies only; no nested/fallback v1.
 * No admission exchange, replay owner, current lease checks or dispatch.
 * Decode allocates nothing; exec views borrow immutable input, as in v1.
 * Input/out must not alias. Outputs unchanged on errors. */
int st_vmrequest2_decode(st_vmrequest2 *, const uint8_t *, size_t);
int st_vmrequest2_encode(st_buf *, const st_vmrequest2 *);
int st_vmrequest2_check(const st_vmrequest2 *, const st_vmrequest_policy *, uint64_t expected_request, const st_vmhello2_windows *);
/* Only for explicitly v2 decoder; header alone carries no version provenance. */
int st_vmrequest2_header(const st_vmwire_header *);
int st_vmrequest2_frame(st_vmrequest2 *, const st_vmwire_header *, const uint8_t *, size_t);
#endif
