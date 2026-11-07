/* Narrow data-owner faults. TLS, framing, admission and window accounting stay
 * production code. A shifted final clock tests publication fencing, not a cap. */
#include "sting/vmtls.h"
#include "sting/vmwire2.h"
#include "sting/vmwindows.h"
#include "sting/base.h"
#include "sting/loop.h"

static unsigned mode, hits, watches, commits;
static bool partial_done, final_expiry;

void st_test_vmdata2_fault(unsigned value)
{
	mode=value;hits=0;watches=0;commits=0;partial_done=false;final_expiry=false;
}
bool st_test_vmdata2_fault_observed(void) { return hits!=0; }
unsigned st_test_vmdata2_commits(void) { return commits; }

static int64_t data2_clock(void) { return st_mono_ns()+(final_expiry?60000000000LL:0); }

static ssize_t data2_write(st_vmtls *tls,const void *p,size_t n)
{
	if(mode>=1 && mode<=4) {
		hits++;
		if(mode==1)return -1;
		if(mode==2)return 0;
		if(mode==3)return (ssize_t)n+1;
		if(partial_done)return -1;
		ssize_t got=st_vmtls_write(tls,p,n?1:0);
		if(got>0)partial_done=true;
		return got;
	}
	ssize_t got=st_vmtls_write(tls,p,n);
	if(mode==8 && got>0 && (size_t)got==n) { final_expiry=true;hits++; }
	return got;
}

static ssize_t data2_read(st_vmtls *tls,void *p,size_t n)
{
	if(mode==5 || mode==6 || mode==7) {
		hits++;
		if(mode==5 || (mode==7 && partial_done))return 0;
		if(mode==6)return (ssize_t)n+1;
		ssize_t got=st_vmtls_read(tls,p,n?1:0);
		if(got>0)partial_done=true;
		return got;
	}
	return st_vmtls_read(tls,p,n);
}

static int data2_feed(st_vmwire_decoder *d,const uint8_t *p,size_t n,size_t *used)
{
	int rc=st_vmwire2_feed(d,p,n,used);
	if(mode==9 && rc==1) { final_expiry=true;hits++; }
	return rc;
}

static int data2_watch(st_loop *loop,int fd,uint32_t events,st_fd_cb cb,void *ud)
{
	watches++;
	if((mode==10 && watches==1) || (mode==11 && watches==2)) { hits++;return -1; }
	return st_loop_add_fd(loop,fd,events,cb,ud);
}

static int data2_window(st_vmwindows *w,const st_vmwindows_key *key,uint32_t channel,uint8_t action,uint32_t n)
{
	if(mode && (action==ST_VMWINDOWS_COMMIT_WRITE || action==ST_VMWINDOWS_COMMIT_CREDIT || action==ST_VMWINDOWS_COMMIT_DRAINED))commits++;
	return st_vmwindows_step(w,key,channel,action,n);
}

#define st_mono_ns data2_clock
#define st_vmtls_write data2_write
#define st_vmtls_read data2_read
#define st_vmwire2_feed data2_feed
#define st_loop_add_fd data2_watch
#define st_vmwindows_step data2_window
#include "../src/vmdata2.c"
