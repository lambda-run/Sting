#ifndef STING_VMPLAN2_H
#define STING_VMPLAN2_H
#include "sting/vmhello2.h"
#define ST_VMPLAN2_PREFIX 64
#define ST_VMPLAN2_LANE 12
#define ST_VMPLAN2_MAX (ST_VMPLAN2_PREFIX + ST_VMWINDOWS_MAX_CHANNELS*ST_VMPLAN2_LANE)
/* Pure typed proposal, not an operation/admission grant. Directions always
 * refer to the TLS client. IDs strictly increase. No payload storage/dispatch.
 * Value owns all metadata; do not mutate after validation/admission. */
typedef struct {
	st_vmwindows_key key;
	uint16_t count;
	st_vmwindows_channel lanes[ST_VMWINDOWS_MAX_CHANNELS];
} st_vmplan2;
/* Exact output size required. All outputs untouched on failure; aliases safe. */
int st_vmplan2_encode(uint8_t *, size_t, const st_vmplan2 *);
int st_vmplan2_decode(st_vmplan2 *, const uint8_t *, size_t);
/* Exact trusted association/budget; returns complementary server directions.
 * No replay tracking, shared reservation, current lease or peer acceptance proof.
 * out holds 64 entries; only count entries change on success. */
int st_vmplan2_local(st_vmwindows_channel out[ST_VMWINDOWS_MAX_CHANNELS], const st_vmplan2 *,
	const st_vmwindows_key *, const st_vmhello2_windows *, bool server);
#endif
