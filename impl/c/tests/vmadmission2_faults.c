/* Narrow admission-owner I/O and final-clock faults. Real TLS/framing/ledger
 * logic remains production. Final clock injection proves fencing, not elapsed cap. */
#include "sting/vmtls.h"
#include "sting/vmadmitreply2.h"
#include "sting/base.h"
#include <stddef.h>
static unsigned mode,hits;
static bool final_expiry,partial_done;
void st_test_vmadmission2_fault(unsigned value) {mode=value;hits=0;final_expiry=false;partial_done=false;}
bool st_test_vmadmission2_fault_observed(void) {return hits!=0;}
static int64_t admission2_clock(void) {return st_mono_ns()+(final_expiry?60000000000LL:0);}
static ssize_t admission2_write(st_vmtls *tls,const void *p,size_t n)
{
	bool server=mode==2 || mode==4 || mode==6 || mode==10 || mode==12;
	bool client=mode==1 || mode==3 || mode==5 || mode==11;
	if((mode==11 || mode==12) && (server || client)) {
		hits++;
		if(!partial_done) {partial_done=true;return st_vmtls_write(tls,p,n?1:0);}
		return -1;
	}
	if((server || client) && !hits) {
		hits++;
		if(mode==1 || mode==2)return -1;
		if(mode==3 || mode==4)return (ssize_t)n+1;
		if(mode==5 || mode==6)return 0;
	}
	ssize_t got=st_vmtls_write(tls,p,n);
	if(mode==10 && got>0 && (size_t)got==n) {final_expiry=true;hits++;}
	return got;
}
static ssize_t admission2_read(st_vmtls *tls,void *p,size_t n)
{
	if(mode==7 || mode==8 || mode==9) {
		hits++;
		if(mode==7)return 0;
		if(mode==8)return (ssize_t)n+1;
	}
	return st_vmtls_read(tls,p,n);
}
static int admission2_reply_frame(st_vmadmitreply2 *out,const st_vmwire_header *h,const uint8_t *p,size_t n,const st_vmrequest2_reference *ref)
{
	int rc=st_vmadmitreply2_frame(out,h,p,n,ref);
	if(mode==9 && rc==0) {final_expiry=true;hits++;}
	return rc;
}
#define st_mono_ns admission2_clock
#define st_vmtls_write admission2_write
#define st_vmtls_read admission2_read
#define st_vmadmitreply2_frame admission2_reply_frame
#include "../src/vmadmission2.c"
