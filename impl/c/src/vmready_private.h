#ifndef ST_VMREADY_PRIVATE_H
#define ST_VMREADY_PRIVATE_H

#include "sting/vmready.h"

/* Internal, serialized transfer. Rejects live shallow copies and reused claims;
 * no C API can make use of a dangling pointer after transfer/free safe. */
int st_vmready_claim_requests(st_vmready_stream *stream, st_vmhello_binding *binding,
			      st_vmhello_contract *contract);
int st_vmready_claim_control(st_vmready_stream *stream, st_vmhello_binding *binding,
			     st_vmhello_contract *contract);
#endif
