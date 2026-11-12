#include "sting/vmadmitreply2.h"
#include "sting/http.h"
#include "sting/vmwire2.h"
#include <string.h>

static int bad(void) { st_seterr("vmwire: invalid v2 admission reply"); return -1; }
static bool nz(const uint8_t *p,size_t n)
{
	for (size_t i=0;i<n;i++) if (p[i]) return true;
	return false;
}
static uint64_t get(const uint8_t *p,size_t n)
{
	uint64_t v=0; for (size_t i=0;i<n;i++) v=(v<<8)|p[i]; return v;
}
static void put(uint8_t *p,uint64_t v,size_t n)
{
	for (size_t i=n;i>0;i--) { p[i-1]=(uint8_t)v; v>>=8; }
}
static bool reference_valid(const st_vmrequest2_reference *r)
{
	return r && st_vmhello_binding_valid(&r->key.binding) && nz(r->key.target,16) && r->key.request &&
		r->operation>=ST_VMREQUEST_CREATE && r->operation<=ST_VMREQUEST_MANAGE;
}
static bool valid(const st_vmadmitreply2 *r)
{
	return r && reference_valid(&r->reference) && (r->decision==ST_VMADMITREPLY2_ACCEPT || r->decision==ST_VMADMITREPLY2_REFUSE);
}
int st_vmrequest2_reference_make(st_vmrequest2_reference *out,const uint8_t *p,size_t n)
{
	st_vmrequest2 request;
	if (!out || st_vmrequest2_decode(&request,p,n)<0) return bad();
	st_vmrequest2_reference r={.key={.binding=request.operation.binding,.request=request.request},.operation=request.operation.operation};
	memcpy(r.key.target,request.operation.target,16);
	/* sizeof includes exactly one NUL, part of the pinned domain. */
	static const char domain[]="sting-vmwire/2/operation-reference";
	uint8_t length[4]; put(length,n,4);
	st_buf bytes={0}; st_buf_put(&bytes,domain,sizeof domain); st_buf_put(&bytes,length,sizeof length); st_buf_put(&bytes,p,n);
	int rc=st_sha256(bytes.p,bytes.n,r.digest); st_buf_free(&bytes);
	if (rc<0) return bad();
	*out=r; return 0;
}
int st_vmadmitreply2_encode(uint8_t out[ST_VMADMITREPLY2_SIZE],const st_vmadmitreply2 *r)
{
	if (!out || !valid(r)) return bad();
	uint8_t p[ST_VMADMITREPLY2_SIZE]={0}; p[0]=2; p[1]=r->reference.operation; p[2]=r->decision;
	memcpy(p+8,r->reference.key.binding.session,16); memcpy(p+24,r->reference.key.binding.incarnation,16); memcpy(p+40,r->reference.key.target,16);
	put(p+56,r->reference.key.request,8); memcpy(p+64,r->reference.digest,32);
	memcpy(out,p,sizeof p); return 0;
}
int st_vmadmitreply2_decode(st_vmadmitreply2 *out,const uint8_t *p,size_t n)
{
	if (!out || !p || n!=ST_VMADMITREPLY2_SIZE || p[0]!=2 || nz(p+3,5) || nz(p+96,16)) return bad();
	st_vmadmitreply2 r={.reference={.operation=p[1]},.decision=p[2]};
	memcpy(r.reference.key.binding.session,p+8,16); memcpy(r.reference.key.binding.incarnation,p+24,16); memcpy(r.reference.key.target,p+40,16);
	r.reference.key.request=get(p+56,8); memcpy(r.reference.digest,p+64,32);
	if (!valid(&r)) return bad();
	*out=r; return 0;
}
int st_vmadmitreply2_check(const st_vmadmitreply2 *r,const st_vmrequest2_reference *expected)
{
	if (!valid(r) || !reference_valid(expected) || r->reference.operation!=expected->operation ||
	    memcmp(&r->reference.key.binding,&expected->key.binding,sizeof expected->key.binding) ||
	    memcmp(r->reference.key.target,expected->key.target,16) || r->reference.key.request!=expected->key.request ||
	    memcmp(r->reference.digest,expected->digest,32)) return bad();
	return 0;
}
int st_vmadmitreply2_header(const st_vmwire_header *h)
{
	uint8_t raw[ST_VMWIRE_HEADER];
	if (!h || h->kind!=ST_VMWIRE_REPLY || h->length!=ST_VMADMITREPLY2_SIZE || st_vmwire2_encode(raw,h)<0) return bad();
	return 0;
}
int st_vmadmitreply2_frame(st_vmadmitreply2 *out,const st_vmwire_header *h,const uint8_t *p,size_t n,const st_vmrequest2_reference *expected)
{
	if (!out || !expected || st_vmadmitreply2_header(h)<0 || h->request!=expected->key.request) return bad();
	st_vmadmitreply2 r;
	if (st_vmadmitreply2_decode(&r,p,n)<0 || st_vmadmitreply2_check(&r,expected)<0) return bad();
	*out=r; return 0;
}
