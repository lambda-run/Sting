#include "sting/vmadmitreply2.h"
#include "sting/http.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef STING_ADMITREPLY2_HASH_FAULT
int st_sha256(const void *p,size_t n,uint8_t out[32])
{
	(void)p;(void)n;memset(out,0x33,32);return -1;
}
int main(void)
{
	uint8_t p[80]={2,3};memset(p+8,0x11,16);memset(p+24,0x22,16);memset(p+40,0x33,16);memset(p+56,0xff,8);
	st_vmrequest2_reference out,poison;memset(&out,0xa5,sizeof out);memcpy(&poison,&out,sizeof out);
	assert(st_vmrequest2_reference_make(&out,p,sizeof p)<0 && !memcmp(&out,&poison,sizeof out));
	puts("admission reference hash-failure output ownership: ok");return 0;
}
#else
static void check_reply(const st_vmadmitreply2 *r,const uint8_t *b)
{
	uint8_t encoded[ST_VMADMITREPLY2_SIZE];assert(st_vmadmitreply2_encode(encoded,r)==0 && !memcmp(encoded,b,sizeof encoded));
	assert(st_vmadmitreply2_check(r,&r->reference)==0);
	for (unsigned field=0;field<6;field++) {
		st_vmrequest2_reference wrong=r->reference;
		if(field==0)wrong.key.binding.session[0]^=1;
		if(field==1)wrong.key.binding.incarnation[0]^=1;
		if(field==2)wrong.key.target[0]^=1;
		if(field==3)wrong.key.request^=1;
		if(field==4)wrong.operation=wrong.operation==1?2:1;
		if(field==5)wrong.digest[0]^=1;
		assert(st_vmadmitreply2_check(r,&wrong)<0);
	}
	st_vmwire_header h={.kind=ST_VMWIRE_REPLY,.length=ST_VMADMITREPLY2_SIZE,.request=r->reference.key.request,.sequence=4};
	st_vmadmitreply2 out,poison;assert(st_vmadmitreply2_frame(&out,&h,b,ST_VMADMITREPLY2_SIZE,&r->reference)==0);
	memset(&out,0xa5,sizeof out);memcpy(&poison,&out,sizeof out);h.request^=1;
	assert(st_vmadmitreply2_frame(&out,&h,b,ST_VMADMITREPLY2_SIZE,&r->reference)<0 && !memcmp(&out,&poison,sizeof out));
	st_vmadmitreply2 invalid=*r;invalid.decision=0;memset(encoded,0xa5,sizeof encoded);
	assert(st_vmadmitreply2_encode(encoded,&invalid)<0);
	for(size_t i=0;i<sizeof encoded;i++)assert(encoded[i]==0xa5);
	union { st_vmadmitreply2 r; uint8_t bytes[sizeof(st_vmadmitreply2)+ST_VMADMITREPLY2_SIZE]; } alias;
	memcpy(alias.bytes,b,ST_VMADMITREPLY2_SIZE);assert(st_vmadmitreply2_decode(&alias.r,alias.bytes,ST_VMADMITREPLY2_SIZE)==0);
	assert(st_vmadmitreply2_encode(alias.bytes,&alias.r)==0 && !memcmp(alias.bytes,b,ST_VMADMITREPLY2_SIZE));
}
int main(void)
{
	const st_vmwire_header invalid[]={
		{0},{.kind=ST_VMWIRE_REPLY,.length=111,.request=1,.sequence=1},
		{.kind=ST_VMWIRE_REPLY,.length=113,.request=1,.sequence=1},
		{.kind=ST_VMWIRE_REQUEST,.length=112,.request=1,.sequence=1},
		{.kind=ST_VMWIRE_REPLY,.length=112,.sequence=1},{.kind=ST_VMWIRE_REPLY,.length=112,.request=1}
	};
	for(size_t i=0;i<sizeof invalid/sizeof *invalid;i++)assert(st_vmadmitreply2_header(&invalid[i])<0);
	uint8_t size[4],*b=malloc(ST_VMREQUEST2_MAX+1);assert(b);
	int kind;
	while((kind=getchar())!=EOF) {
		assert((kind==1 || kind==2) && fread(size,1,4,stdin)==4);
		size_t n=((size_t)size[0]<<24)|((size_t)size[1]<<16)|((size_t)size[2]<<8)|size[3];
		assert(n<=ST_VMREQUEST2_MAX+1 && fread(b,1,n,stdin)==n);
		st_vmadmitreply2 r;uint8_t encoded[ST_VMADMITREPLY2_SIZE];
		if(kind==1) {
			st_vmrequest2_reference ref,poison;memset(&ref,0xa5,sizeof ref);memcpy(&poison,&ref,sizeof ref);
			if(st_vmrequest2_reference_make(&ref,b,n)<0) {assert(!memcmp(&ref,&poison,sizeof ref));assert(putchar(0)!=EOF);continue;}
			r=(st_vmadmitreply2){.reference=ref,.decision=ST_VMADMITREPLY2_ACCEPT};
			assert(st_vmadmitreply2_encode(encoded,&r)==0);check_reply(&r,encoded);
		} else {
			st_vmadmitreply2 poison;memset(&r,0xa5,sizeof r);memcpy(&poison,&r,sizeof r);
			if(st_vmadmitreply2_decode(&r,b,n)<0) {assert(!memcmp(&r,&poison,sizeof r));assert(putchar(0)!=EOF);continue;}
			check_reply(&r,b);assert(st_vmadmitreply2_encode(encoded,&r)==0);
		}
		assert(putchar(1)!=EOF && fwrite(encoded,1,sizeof encoded,stdout)==sizeof encoded);
	}
	assert(!ferror(stdin));free(b);return 0;
}
#endif
