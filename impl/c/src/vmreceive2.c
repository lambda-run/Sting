#include "sting/vmreceive2.h"
#include "sting/vmwire2.h"
#include "vmchannels2_private.h"
#include <stdlib.h>
#include <string.h>

struct st_vmreceive2 { st_vmchannels2 *session; uint64_t last; };
struct st_vmreceived2 {
	st_vmwire_header header;
	st_vmrequest2_reference reference;
	st_vmrequest2 request;
	bool permitted;
	uint8_t payload[];
};
struct st_vmreceive2_pending {
	st_loop *loop;
	st_vmreceive2 *receiver;
	st_vmreceive_grant grant;
	st_vmreceive2_done done;
	void *ud;
	int fd;
	bool watched,finished;
	uint64_t timer;
	int64_t deadline;
	uint8_t raw[ST_VMWIRE_HEADER];
	size_t header_used;
};
st_vmreceive2 *st_vmreceive2_new(st_vmchannels2 *s)
{
	st_vmadmit_usage u;
	if (!s || s->closed || s->claimed || !s->server || !s->stream || s->stream->decoder.failed || s->stream->decoder.version!=2 ||
	    s->stream->decoder.sequence.last!=2 || st_vmadmit_get_usage(s->admission,&u)<0 || u.failed || u.channels || u.requests || u.capacity_bytes || u.last_request) {
		st_seterr("vmwire: invalid v2 receive ownership");return NULL;
	}
	st_vmreceive2 *r=st_xcalloc(1,sizeof *r);s->claimed=true;r->session=s;return r;
}
void st_vmreceive2_free(st_vmreceive2 *r) { if(r) {st_vmchannels2_free(r->session);free(r);} }
st_vmchannels2 *st_vmreceive2_take(st_vmreceive2 *r)
{
	if (!r || !r->session) { st_seterr("vmwire: invalid v2 receive handoff"); return NULL; }
	st_vmchannels2 *session = r->session;
	r->session = NULL;
	return session;
}
void st_vmreceived2_free(st_vmreceived2 *r) { free(r); }
const st_vmwire_header *st_vmreceived2_header(const st_vmreceived2 *r) { return r?&r->header:NULL; }
const st_vmrequest2_reference *st_vmreceived2_reference(const st_vmreceived2 *r) { return r?&r->reference:NULL; }
const st_vmrequest2 *st_vmreceived2_request(const st_vmreceived2 *r) { return r && r->permitted?&r->request:NULL; }
static void detach(st_vmreceive2_pending *p)
{
	if(p->watched) {st_loop_del_fd(p->loop,p->fd);p->watched=false;}
	if(p->timer) {st_loop_cancel_timer(p->loop,p->timer);p->timer=0;}
}
static void finish(st_vmreceive2_pending *p,enum st_vmreceive2_result result)
{
	detach(p);st_vmreceive2 *r=p->receiver;st_vmreceived2 *out=NULL;
	if(result==ST_VMRECEIVE2_PERMITTED) {
		st_vmchannels2 *s=r->session;st_vmwire_decoder *d=&s->stream->decoder;
		out=st_xcalloc(1,sizeof *out+d->header.length);out->header=d->header;memcpy(out->payload,d->payload,d->header.length);
		if(st_vmrequest2_frame(&out->request,&out->header,out->payload,out->header.length)<0 ||
		   memcmp(&out->request.operation.binding,&s->binding,sizeof s->binding) ||
		   st_vmrequest2_reference_make(&out->reference,out->payload,out->header.length)<0) result=ST_VMRECEIVE2_REJECTED;
		else {
			out->permitted=st_vmrequest2_check(&out->request,&p->grant.policy,out->header.request,&s->contract.windows)==0;
			if(!out->permitted) {memset(&out->request,0,sizeof out->request);result=ST_VMRECEIVE2_REFUSED;}
		}
	}
	if(st_mono_ns()>=p->deadline) result=ST_VMRECEIVE2_EXPIRED;
	if(result!=ST_VMRECEIVE2_PERMITTED && result!=ST_VMRECEIVE2_REFUSED) {st_vmreceived2_free(out);out=NULL;st_vmreceive2_free(r);r=NULL;}
	p->receiver=NULL;p->finished=true;
	p->done(p->loop,result,r,out,p->ud); /* callback may free p */
}
static void ready(st_loop *,int,uint32_t,void *);
static void expired(st_loop *,void *);
static void watch(st_vmreceive2_pending *p)
{
	if(st_loop_add_fd(p->loop,p->fd,st_vmtls_want(p->receiver->session->stream->tls),ready,p)<0) {finish(p,ST_VMRECEIVE2_REJECTED);return;}
	p->watched=true;
	if(!p->timer) p->timer=st_loop_timer(p->loop,p->deadline-st_mono_ns(),expired,p);
}
static void step(st_vmreceive2_pending *p)
{
	/* TLS error may close/reuse fd; detach BEFORE entering TLS. */
	if(p->watched) {st_loop_del_fd(p->loop,p->fd);p->watched=false;}
	st_vmwire_decoder *d=&p->receiver->session->stream->decoder;
	for(;;) {
		if(st_mono_ns()>=p->deadline) {finish(p,ST_VMRECEIVE2_EXPIRED);return;}
		bool header=p->header_used<sizeof p->raw;uint8_t chunk[4096];
		uint8_t *dst=header?p->raw+p->header_used:chunk;
		size_t remaining=header?sizeof p->raw-p->header_used:d->header.length-d->payload_used;
		if(!header && remaining>sizeof chunk) remaining=sizeof chunk;
		ssize_t n=st_vmtls_read(p->receiver->session->stream->tls,dst,remaining);
		if(n==ST_VMTLS_AGAIN) {watch(p);return;}
		if(n<=0 || (size_t)n>remaining) {finish(p,ST_VMRECEIVE2_REJECTED);return;}
		size_t used;
		if(header) {
			p->header_used+=(size_t)n;if(p->header_used!=sizeof p->raw) continue;
			st_vmwire_header h;
			if(st_vmwire2_decode(&h,p->raw,sizeof p->raw)<0 || st_vmrequest2_header(&h)<0 || h.request<=p->receiver->last) {finish(p,ST_VMRECEIVE2_REJECTED);return;}
			p->receiver->last=h.request;
			if(st_vmwire2_feed(d,p->raw,sizeof p->raw,&used)!=0 || used!=sizeof p->raw) {finish(p,ST_VMRECEIVE2_REJECTED);return;}
		} else {
			int rc=st_vmwire2_feed(d,chunk,(size_t)n,&used);
			if(rc<0 || used!=(size_t)n) {finish(p,ST_VMRECEIVE2_REJECTED);return;}
			if(rc==1) {finish(p,ST_VMRECEIVE2_PERMITTED);return;}
		}
	}
}
static void ready(st_loop *loop,int fd,uint32_t events,void *ud) {(void)loop;(void)fd;(void)events;step(ud);}
static void expired(st_loop *loop,void *ud) {(void)loop;st_vmreceive2_pending *p=ud;p->timer=0;step(p);}
static bool grant_valid(const st_vmreceive2 *r,const st_vmreceive_grant *g)
{
	if(!r || !g || g->expires<=0) return false;
	const st_vmchannels2 *s=r->session;
	return !memcmp(&g->policy.binding,&s->binding,sizeof s->binding) &&
		g->policy.contract.capabilities==s->contract.sandbox.capabilities && g->policy.contract.memory==s->contract.sandbox.memory &&
		g->policy.contract.pids==s->contract.sandbox.pids && !(g->policy.allowed&~ST_VMREQUEST_ALL) &&
		st_vmhello_binding_valid(&g->policy.binding) && memcmp(g->policy.target,(uint8_t[16]){0},16);
}
st_vmreceive2_pending *st_vmreceive2_start(st_loop *loop,st_vmreceive2 *r,const st_vmreceive_grant *grant,int64_t deadline,st_vmreceive2_done done,void *ud)
{
	int fd=r?st_vmtls_authenticated_fd(r->session->stream->tls):-1;
	if(!loop || !done || fd<0 || deadline<0 || !grant_valid(r,grant)) {st_vmreceive2_free(r);st_seterr("vmwire: invalid v2 receive configuration");return NULL;}
	st_vmreceive2_pending *p=st_xcalloc(1,sizeof *p);
	p->loop=loop;p->receiver=r;p->grant=*grant;p->done=done;p->ud=ud;p->fd=fd;
	p->deadline=st_mono_ns()+5000000000LL;
	if(grant->expires<p->deadline)p->deadline=grant->expires;
	if(deadline && deadline<p->deadline)p->deadline=deadline;
	if(st_loop_add_fd(loop,fd,ST_EV_READ,ready,p)<0) {st_vmreceive2_pending_free(p);return NULL;}
	p->watched=true;p->timer=st_loop_timer(loop,0,expired,p);return p;
}
void st_vmreceive2_cancel(st_vmreceive2_pending *p)
{
	if(!p || p->finished)return;
	detach(p);p->finished=true;st_vmreceive2_free(p->receiver);p->receiver=NULL;
}
void st_vmreceive2_pending_free(st_vmreceive2_pending *p) {if(p){st_vmreceive2_cancel(p);free(p);}}
