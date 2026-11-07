/* vmagreement2.c - the immutable complementary admission agreement of one
 * accepted v2 admission (spec/vm-agreement2.md). */

#include "sting/vmagreement2.h"
#include "sting/base.h"
#include <stdlib.h>
#include <string.h>

struct st_vmagreement2 {
	st_vmwindows_key key;
	uint8_t operation;
	uint16_t count;
	st_vmwindows_channel lanes[ST_VMWINDOWS_MAX_CHANNELS];
};

st_vmagreement2 *st_vmagreement2_make(const st_vmrequest2_reference *ref,const st_vmwindows_channel *lanes,
	uint16_t count)
{
	if(!ref || count>ST_VMWINDOWS_MAX_CHANNELS || (count && !lanes))return NULL;
	st_vmagreement2 *a=st_xcalloc(1,sizeof *a);
	a->key=ref->key;a->operation=ref->operation;a->count=count;
	if(count)memcpy(a->lanes,lanes,count*sizeof *lanes);
	return a;
}
void st_vmagreement2_free(st_vmagreement2 *a) {free(a);}
const st_vmwindows_key *st_vmagreement2_key(const st_vmagreement2 *a) {return a?&a->key:NULL;}
uint8_t st_vmagreement2_operation(const st_vmagreement2 *a) {return a?a->operation:0;}
uint16_t st_vmagreement2_lanes(const st_vmagreement2 *a,st_vmwindows_channel *out,uint16_t max)
{
	if(!a||!out)return 0;
	uint16_t n=a->count<max?a->count:max;
	memcpy(out,a->lanes,n*sizeof *out);
	return a->count;
}
