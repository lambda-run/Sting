#ifndef ST_VMWINDOWS_PRIVATE_H
#define ST_VMWINDOWS_PRIVATE_H
#include "sting/vmwindows.h"
/* Internal direction/limit snapshot for a trusted already-validated plan. It
 * grants no authority, reads no peer fields and exposes no mutable window. */
bool st_vmwindows_lane(const st_vmwindows *, uint32_t channel,
	uint8_t *direction, uint32_t *limit);
/* Plan-order channel IDs into out (capacity ST_VMWINDOWS_MAX_CHANNELS);
 * returns the count, 0 on a failed plan. */
size_t st_vmwindows_channels(const st_vmwindows *, uint32_t *out);
/* Read-only committed send credit for one send lane; false for missing,
 * receive or failed lanes. Grants no authority. */
bool st_vmwindows_send_credit(const st_vmwindows *, uint32_t channel, uint32_t *out);
#endif
