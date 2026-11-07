/* Narrow faults around the real owning receive driver. Real TLS/framing,
 * replay/policy and cleanup remain production; final-expiry injection is
 * fencing evidence, NOT evidence of the real five-second elapsed-time cap. */
#include "sting/loop.h"
#include "sting/base.h"
#include "sting/vmtls.h"
#include "sting/vmadmitreply2.h"
#include <string.h>
#include <unistd.h>
static unsigned calls,fail_at;
static unsigned io_fault,hits;
static size_t read_bytes;
static bool final_expiry;
void st_test_vmreceive2_watch_fault(unsigned n) { calls=0;fail_at=n; }
void st_test_vmreceive2_io_fault(unsigned n) {io_fault=n;hits=0;read_bytes=0;final_expiry=false;}
bool st_test_vmreceive2_io_observed(void) {return hits!=0;}
static int receive2_add_fd(st_loop *loop,int fd,uint32_t events,st_fd_cb cb,void *ud)
{
	if(++calls==fail_at) {st_seterr("injected v2 receive watch failure");return -1;}
	return st_loop_add_fd(loop,fd,events,cb,ud);
}
static int64_t receive2_clock(void)
{
	return st_mono_ns()+(final_expiry?60000000000LL:0);
}
static int receive2_reference(st_vmrequest2_reference *out,const uint8_t *p,size_t n)
{
	int rc=st_vmrequest2_reference_make(out,p,n);
	if(rc==0 && io_fault==3) {final_expiry=true;hits++;}
	if(rc==0 && io_fault==10) {memset(out,0xa5,sizeof *out);hits++;return -1;}
	return rc;
}
static ssize_t receive2_read(st_vmtls *tls,void *p,size_t n)
{
	unsigned mode=io_fault;
	if((mode>=4 && mode<=6) || (read_bytes>=ST_VMWIRE_HEADER && mode>=7 && mode<=9)) {
		hits++;
		if(mode==4 || mode==7)return 0;
		if(mode==5 || mode==8)return -1;
		return (ssize_t)n+1; /* broken read contract must not overrun staging */
	}
	ssize_t got=st_vmtls_read(tls,p,n);
	if(io_fault==11 && got==ST_VMTLS_AGAIN && !hits) {
		/* Private fixture fd, never transport bytes: synchronize on an actual
		 * blocked TLS read before the peer sends its coalesced requests. */
		hits++;if(write(4,"w",1)!=1)_exit(2);close(4);
	}
	if(got>0)read_bytes+=(size_t)got;
	return got;
}
#define st_loop_add_fd receive2_add_fd
#define st_mono_ns receive2_clock
#define st_vmrequest2_reference_make receive2_reference
#define st_vmtls_read receive2_read
#include "../src/vmreceive2.c"
