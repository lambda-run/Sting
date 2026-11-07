#ifndef ST_VMREQUEST_PRIVATE_H
#define ST_VMREQUEST_PRIVATE_H
#include "sting/vmrequest.h"
/* Shared typed body grammar; callers must first validate their explicit version
 * envelope, bounds and exact length. Borrowed views point only into body. */
int st_vmrequest_decode_body(st_vmrequest *, const st_vmhello_binding *, const uint8_t target[16],
	uint8_t operation, const uint8_t *body, size_t);
#endif
