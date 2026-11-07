#ifndef ST_VMREADY2_PRIVATE_H
#define ST_VMREADY2_PRIVATE_H
#include "sting/vmready2.h"
/* Internal serialized transfer for channel/operation owners. Reject shallow copies,
 * changed public metadata, wrong version/role and repeated transfers. Outputs
 * unchanged on error. Does not close on rejection; no dangling pointer is safe. */
int st_vmready2_claim(st_vmready2_stream *, bool server,
	st_vmhello_binding *, st_vmhello2_contract *);
/* Same provenance checks, copied metadata, no consumption or mutation. Allows
 * a serialized owner to finish all allocation/config validation before claim. */
int st_vmready2_inspect(st_vmready2_stream *, bool server,
	st_vmhello_binding *, st_vmhello2_contract *);
#endif
