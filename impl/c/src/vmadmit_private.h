#ifndef ST_VMADMIT_PRIVATE_H
#define ST_VMADMIT_PRIVATE_H
#include "sting/vmadmit.h"
#include "sting/vmwindows.h"
/* Internal one-owner handoff for one already-admitted plan. Marks the plan as
 * claimed so a second byte-phase owner cannot alias the same windows. It does
 * not release capacity/channel IDs and grants no operation/resource authority.
 * Output is unchanged on error. */
int st_vmadmit_claim(st_vmadmit *, const st_vmwindows_key *, st_vmwindows **);
#endif
