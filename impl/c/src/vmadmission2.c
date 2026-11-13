#include "sting/vmadmission2.h"
#include "sting/vmagreement2.h"
#include "sting/vmwire2.h"
#include "vmchannels2_private.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <stdio.h>

static int bad(void) { st_seterr("vmwire: invalid v2 admission exchange"); return -1; }
struct records { st_vmadmission2_record *v; size_t n, cap; };
static int record_push(struct records *r,uint64_t request,const st_vmrequest2_reference *reference,
	uint8_t decision,st_vmagreement2 *agreement)
{
	if(r->n==r->cap) {
		size_t cap=r->cap?r->cap*2:4;
		st_vmadmission2_record *v=realloc(r->v,cap*sizeof *v);
		if(!v)return -1;
		r->v=v;r->cap=cap;
	}
	r->v[r->n++]=(st_vmadmission2_record){request,*reference,decision,agreement};
	return 0;
}
static void records_free(struct records *r)
{
	for(size_t i=0;i<r->n;i++)st_vmagreement2_free((st_vmagreement2 *)r->v[i].agreement);
	free(r->v);r->v=NULL;r->n=r->cap=0;
}
static const st_vmagreement2 *last_agreement(const struct records *r)
{
	return r->n?r->v[r->n-1].agreement:NULL;
}
static size_t records_out(const struct records *r,st_vmadmission2_record *out,size_t max)
{
	if(out&&max) {
		size_t n=r->n<max?r->n:max;
		memcpy(out,r->v,n*sizeof *out);
	}
	return r->n;
}
static int64_t bounded(int64_t expires,int64_t deadline)
{
	int64_t cap=st_mono_ns()+5000000000LL;
	if(expires<cap)cap=expires;
	if(deadline && deadline<cap)cap=deadline;
	return cap;
}
static bool empty_usage(const st_vmadmit *a)
{
	st_vmadmit_usage u;
	return st_vmadmit_get_usage(a,&u)==0 && !u.failed && !u.channels && !u.requests && !u.capacity_bytes && !u.last_request;
}

/* ---- server ---- */
struct st_vmadmission_server2 {
	st_vmreceive2 *receiver;
	st_vmchannels2 *session;
	st_vmready2_stream *stream; /* borrowed while receiver owns session */
	st_vmreceived2 *pending;
	int64_t expires;
	struct records records;
};
struct st_vmadmission_server2_pending {
	st_loop *loop;
	st_vmadmission_server2 *server;
	st_vmreceive2_pending *receive;
	st_vmadmission_server2_done done;
	void *ud;
	int fd;
	bool watched,finished;
	uint64_t timer;
	int64_t deadline;
	uint8_t tx[ST_VMWIRE_HEADER+ST_VMADMITREPLY2_SIZE];
	size_t used;
	uint8_t decision;
	int64_t grant_expires;
	st_vmagreement2 *agreement;
};
st_vmadmission_server2 *st_vmadmission_server2_new(st_vmchannels2 *s)
{
	st_vmreceive2 *r=st_vmreceive2_new(s);
	if(!r)return NULL;
	st_vmadmission_server2 *server=st_xcalloc(1,sizeof *server);
	server->receiver=r;server->session=s;server->stream=s->stream;return server;
}
void st_vmadmission_server2_free(st_vmadmission_server2 *s)
{
	if(!s)return;
	records_free(&s->records);st_vmreceived2_free(s->pending);st_vmreceive2_free(s->receiver);free(s);
}
st_vmchannels2 *st_vmadmission_server2_take_session(st_vmadmission_server2 *s)
{
	if(!s || s->pending || !s->receiver) {bad();return NULL;}
	st_vmchannels2 *session=st_vmreceive2_take(s->receiver);
	if(!session)return NULL;
	s->session=NULL;s->stream=NULL;
	st_vmreceive2_free(s->receiver);s->receiver=NULL;
	free(s);session->claimed=false;
	return session;
}
static void server_detach(st_vmadmission_server2_pending *p)
{
	if(p->watched) {st_loop_del_fd(p->loop,p->fd);p->watched=false;}
	if(p->timer) {st_loop_cancel_timer(p->loop,p->timer);p->timer=0;}
}
static void server_finish(st_vmadmission_server2_pending *p,enum st_vmadmission2_result result)
{
	server_detach(p);
	if(st_mono_ns()>=p->deadline)result=ST_VMADMISSION2_EXPIRED;
	st_vmadmission_server2 *s=p->server;st_vmreceived2 *receipt=NULL;
	if(result==ST_VMADMISSION2_SENT) {
		receipt=s->pending;s->stream->next_sequence++;s->pending=NULL;s->expires=0;
		result=p->decision==ST_VMADMITREPLY2_ACCEPT?ST_VMADMISSION2_ACCEPTED:ST_VMADMISSION2_REFUSED;
		/* Publish only after the whole reply wrote: the immutable record
		 * binds the receipt reference and committed decision. */
		uint8_t dec=p->decision==ST_VMADMITREPLY2_ACCEPT?ST_VMADMITREPLY2_ACCEPT:ST_VMADMITREPLY2_REFUSE;
		st_vmagreement2 *agreement=p->decision==ST_VMADMITREPLY2_ACCEPT?p->agreement:NULL;
		p->agreement=NULL;
		const st_vmrequest2_reference *ref=st_vmreceived2_reference(receipt);
		if(record_push(&s->records,ref->key.request,ref,dec,agreement)<0) {
			st_vmagreement2_free(agreement);
			server_finish(p,ST_VMADMISSION2_REJECTED);return;
		}
	}
	if(result==ST_VMADMISSION2_RECEIPT)receipt=s->pending;
	if(result!=ST_VMADMISSION2_RECEIPT && result!=ST_VMADMISSION2_ACCEPTED && result!=ST_VMADMISSION2_REFUSED) {
		st_vmreceived2_free(receipt);receipt=NULL;st_vmadmission_server2_free(s);s=NULL;
	}
	p->server=NULL;p->finished=true;
	p->done(p->loop,result,s,receipt,p->ud); /* callback may free pending */
}
static void server_received(st_loop *loop,enum st_vmreceive2_result result,st_vmreceive2 *receiver,st_vmreceived2 *receipt,void *ud)
{
	(void)loop;st_vmadmission_server2_pending *p=ud;st_vmreceive2_pending_free(p->receive);p->receive=NULL;
	st_vmadmission_server2 *s=p->server;s->receiver=receiver;
	if(result!=ST_VMRECEIVE2_PERMITTED && result!=ST_VMRECEIVE2_REFUSED) {
		server_finish(p,result==ST_VMRECEIVE2_EXPIRED?ST_VMADMISSION2_EXPIRED:ST_VMADMISSION2_REJECTED);return;
	}
	s->pending=receipt;s->expires=p->grant_expires;server_finish(p,ST_VMADMISSION2_RECEIPT);
}
st_vmadmission_server2_pending *st_vmadmission_server2_receive(st_loop *loop,st_vmadmission_server2 *s,
	const st_vmreceive_grant *grant,int64_t deadline,st_vmadmission_server2_done done,void *ud)
{
	if(!loop || !s || !s->receiver || !done || !grant || deadline<0 || s->pending || !s->stream->next_sequence ||
	    s->stream->decoder.sequence.last==UINT64_MAX) {
		st_vmadmission_server2_free(s);bad();return NULL;
	}
	st_vmadmission_server2_pending *p=st_xcalloc(1,sizeof *p);
	p->loop=loop;p->server=s;p->done=done;p->ud=ud;p->deadline=bounded(grant->expires,deadline);p->grant_expires=grant->expires;
	st_vmreceive2 *r=s->receiver;s->receiver=NULL;
	p->receive=st_vmreceive2_start(loop,r,grant,p->deadline,server_received,p);
	if(!p->receive) {st_vmadmission_server2_pending_free(p);return NULL;}
	return p;
}
static void server_ready(st_loop *,int,uint32_t,void *);
static void server_expired(st_loop *,void *);
static void server_watch(st_vmadmission_server2_pending *p)
{
	if(st_loop_add_fd(p->loop,p->fd,st_vmtls_want(p->server->stream->tls),server_ready,p)<0) {server_finish(p,ST_VMADMISSION2_REJECTED);return;}
	p->watched=true;if(!p->timer)p->timer=st_loop_timer(p->loop,p->deadline-st_mono_ns(),server_expired,p);
}
static void server_step(st_vmadmission_server2_pending *p)
{
	if(p->watched) {st_loop_del_fd(p->loop,p->fd);p->watched=false;}
	for(;;) {
		if(st_mono_ns()>=p->deadline) {server_finish(p,ST_VMADMISSION2_EXPIRED);return;}
		ssize_t n=st_vmtls_write(p->server->stream->tls,p->tx+p->used,sizeof p->tx-p->used);
		if(n==ST_VMTLS_AGAIN) {server_watch(p);return;}
		if(n<=0 || (size_t)n>sizeof p->tx-p->used) {server_finish(p,ST_VMADMISSION2_REJECTED);return;}
		p->used+=(size_t)n;if(p->used==sizeof p->tx) {server_finish(p,ST_VMADMISSION2_SENT);return;}
	}
}
static void server_ready(st_loop *loop,int fd,uint32_t events,void *ud) {(void)loop;(void)fd;(void)events;server_step(ud);}
static void server_expired(st_loop *loop,void *ud) {(void)loop;st_vmadmission_server2_pending *p=ud;p->timer=0;server_step(p);}
st_vmadmission_server2_pending *st_vmadmission_server2_respond(st_loop *loop,st_vmadmission_server2 *s,bool accept,
	int64_t deadline,st_vmadmission_server2_done done,void *ud)
{
	int fd=s && s->receiver?st_vmtls_authenticated_fd(s->stream->tls):-1;
	if(!loop || !done || fd<0 || deadline<0 || !s->pending || !s->stream->next_sequence ||
	    (accept && !st_vmreceived2_request(s->pending))) {
		st_vmadmission_server2_free(s);bad();return NULL;
	}
	st_vmadmission_server2_pending *p=st_xcalloc(1,sizeof *p);
	p->loop=loop;p->server=s;p->done=done;p->ud=ud;p->fd=fd;p->deadline=bounded(s->expires,deadline);
	uint8_t decision=ST_VMADMITREPLY2_REFUSE;p->decision=decision;
	if(accept) {
		decision=ST_VMADMITREPLY2_ACCEPT;
		const st_vmrequest2 *request=st_vmreceived2_request(s->pending);
		if(request->operation.operation==ST_VMREQUEST_EXEC) {
			st_vmwindows_channel lanes[ST_VMWINDOWS_MAX_CHANNELS];
			if(st_vmplan2_local(lanes,&request->plan,&request->plan.key,&s->session->contract.windows,true)<0) {st_vmadmission_server2_pending_free(p);return NULL;}
			if(st_vmadmit_reserve(s->session->admission,&request->plan.key,lanes,request->plan.count)<0)decision=ST_VMADMITREPLY2_REFUSE;
		}
	}
	p->decision=decision;
	if(decision==ST_VMADMITREPLY2_ACCEPT) {
		const st_vmrequest2 *request=st_vmreceived2_request(s->pending);
		st_vmwindows_channel lanes[ST_VMWINDOWS_MAX_CHANNELS];uint16_t count=0;
		if(request->operation.operation==ST_VMREQUEST_EXEC) {
			count=request->plan.count;
			if(st_vmplan2_local(lanes,&request->plan,&request->plan.key,&s->session->contract.windows,true)<0) {st_vmadmission_server2_pending_free(p);return NULL;}
		}
		p->agreement=st_vmagreement2_make(st_vmreceived2_reference(s->pending),lanes,count);
		if(!p->agreement) {st_vmadmission_server2_pending_free(p);return NULL;}
	}
	st_vmadmitreply2 reply={.reference=*st_vmreceived2_reference(s->pending),.decision=decision};
	st_vmwire_header h={.kind=ST_VMWIRE_REPLY,.length=ST_VMADMITREPLY2_SIZE,.request=reply.reference.key.request,.sequence=s->stream->next_sequence};
	st_vmadmitreply2 checked;
	if(st_vmadmitreply2_encode(p->tx+ST_VMWIRE_HEADER,&reply)<0 ||
	   st_vmadmitreply2_frame(&checked,&h,p->tx+ST_VMWIRE_HEADER,ST_VMADMITREPLY2_SIZE,&reply.reference)<0 ||
	   st_vmwire2_encode(p->tx,&h)<0 || st_loop_add_fd(loop,fd,ST_EV_WRITE,server_ready,p)<0) {
		st_vmadmission_server2_pending_free(p);return NULL;
	}
	p->watched=true;p->timer=st_loop_timer(loop,0,server_expired,p);return p;
}
void st_vmadmission_server2_cancel(st_vmadmission_server2_pending *p)
{
	if(!p || p->finished)return;
	server_detach(p);p->finished=true;st_vmreceive2_pending_free(p->receive);p->receive=NULL;
	st_vmadmission_server2_free(p->server);p->server=NULL;
}
static void server_pending_drop(st_vmadmission_server2_pending *p) {st_vmagreement2_free(p->agreement);p->agreement=NULL;}
void st_vmadmission_server2_pending_free(st_vmadmission_server2_pending *p) {if(p){st_vmadmission_server2_cancel(p);server_pending_drop(p);free(p);}}

const st_vmagreement2 *st_vmadmission_server2_agreement(const st_vmadmission_server2 *s)
{
	return s?last_agreement(&s->records):NULL;
}
size_t st_vmadmission_server2_records(const st_vmadmission_server2 *s,st_vmadmission2_record *out,size_t max)
{
	return s?records_out(&s->records,out,max):0;
}

/* ---- client ---- */
struct st_vmadmission_client2 { st_vmchannels2 *session; uint64_t last; struct records records; };
struct st_vmadmission_client2_pending {
	st_loop *loop;
	st_vmadmission_client2 *client;
	st_vmadmission_client2_done done;
	void *ud;
	int fd;
	bool watched,finished,reading;
	uint64_t timer;
	int64_t deadline;
	uint8_t *tx;
	size_t tx_size,used,header_used;
	uint8_t raw[ST_VMWIRE_HEADER];
	st_vmrequest2_reference reference;
	st_vmagreement2 *agreement;
};
st_vmadmission_client2 *st_vmadmission_client2_new(st_vmchannels2 *s)
{
	if(!s || s->closed || s->claimed || s->server || !s->stream || s->stream->decoder.failed || s->stream->decoder.version!=2 ||
	   s->stream->decoder.sequence.last!=1 || s->stream->next_sequence!=3 || !empty_usage(s->admission)) {bad();return NULL;}
	st_vmadmission_client2 *c=st_xcalloc(1,sizeof *c);s->claimed=true;c->session=s;return c;
}
void st_vmadmission_client2_free(st_vmadmission_client2 *c) {if(c){records_free(&c->records);st_vmchannels2_free(c->session);free(c);}}
st_vmchannels2 *st_vmadmission_client2_take_session(st_vmadmission_client2 *c)
{
	if(!c || !c->session) {bad();return NULL;}
	st_vmchannels2 *session=c->session;c->session=NULL;
	free(c);session->claimed=false;
	return session;
}
/* Relinquish the session while keeping the client shell and its admission
 * ledger — a reply exchange owns the session transiently, then
 * attach_session hands it back so this ledger serializes the next request
 * (take_session frees the shell for a permanent data-phase transfer). */
st_vmchannels2 *st_vmadmission_client2_detach_session(st_vmadmission_client2 *c)
{
	if(!c || !c->session) {bad();return NULL;}
	st_vmchannels2 *session=c->session;c->session=NULL;
	session->claimed=false;
	return session;
}
int st_vmadmission_client2_attach_session(st_vmadmission_client2 *c,st_vmchannels2 *s)
{
	if(!c || c->session || !s || s->closed || s->claimed) {bad();return -1;}
	s->claimed=true;c->session=s;
	return 0;
}
/* True while the client holds a live, idle serialized session a warm pool
 * may admit on: authenticated transport, unfenced decoder, unsaturated
 * sequence, no stashed reply and no outstanding channel usage. Mirrors Go
 * AdmissionClient2.Live. */
int st_vmadmission_client2_live(const st_vmadmission_client2 *c)
{
	const st_vmchannels2 *s=c?c->session:NULL;
	if(!s || s->closed || !s->claimed || !s->stream || !s->stream->tls ||
	   s->stashed || s->stream->decoder.failed || s->stream->decoder.version!=2 ||
	   !s->stream->next_sequence || s->stream->decoder.sequence.last==UINT64_MAX ||
	   st_vmtls_authenticated_fd(s->stream->tls)<0 || !empty_usage(s->admission))
		return 0;
	return 1;
}
static void client_detach(st_vmadmission_client2_pending *p)
{
	if(p->watched) {st_loop_del_fd(p->loop,p->fd);p->watched=false;}
	if(p->timer) {st_loop_cancel_timer(p->loop,p->timer);p->timer=0;}
}
static void client_finish(st_vmadmission_client2_pending *p,enum st_vmadmission2_result result)
{
	client_detach(p);
	if(st_mono_ns()>=p->deadline)result=ST_VMADMISSION2_EXPIRED;
	st_vmadmission_client2 *c=p->client;
	if(result!=ST_VMADMISSION2_ACCEPTED && result!=ST_VMADMISSION2_REFUSED) {st_vmadmission_client2_free(c);c=NULL;}
	p->client=NULL;p->finished=true;
	p->done(p->loop,result,c,p->ud);
}
static void client_ready(st_loop *,int,uint32_t,void *);
static void client_expired(st_loop *,void *);
static void client_watch(st_vmadmission_client2_pending *p)
{
	if(st_loop_add_fd(p->loop,p->fd,st_vmtls_want(p->client->session->stream->tls),client_ready,p)<0) {client_finish(p,ST_VMADMISSION2_REJECTED);return;}
	p->watched=true;if(!p->timer)p->timer=st_loop_timer(p->loop,p->deadline-st_mono_ns(),client_expired,p);
}
static void client_step(st_vmadmission_client2_pending *p)
{
	if(p->watched) {st_loop_del_fd(p->loop,p->fd);p->watched=false;}
	st_vmadmission_client2 *c=p->client;st_vmwire_decoder *d=&c->session->stream->decoder;
	for(;;) {
		if(st_mono_ns()>=p->deadline) {client_finish(p,ST_VMADMISSION2_EXPIRED);return;}
		if(!p->reading) {
			ssize_t n=st_vmtls_write(c->session->stream->tls,p->tx+p->used,p->tx_size-p->used);
			if(n==ST_VMTLS_AGAIN) {client_watch(p);return;}
			if(n<=0 || (size_t)n>p->tx_size-p->used) {client_finish(p,ST_VMADMISSION2_REJECTED);return;}
			p->used+=(size_t)n;
			if(p->used<p->tx_size)continue;
			c->last=p->reference.key.request;c->session->stream->next_sequence++;p->reading=true;p->used=0;continue;
		}
		bool header=p->header_used<sizeof p->raw;uint8_t chunk[ST_VMADMITREPLY2_SIZE];
		uint8_t *dst=header?p->raw+p->header_used:chunk;
		size_t remaining=header?sizeof p->raw-p->header_used:d->header.length-d->payload_used;
		ssize_t n=st_vmtls_read(c->session->stream->tls,dst,remaining);
		if(n==ST_VMTLS_AGAIN) {client_watch(p);return;}
		if(n<=0 || (size_t)n>remaining) {client_finish(p,ST_VMADMISSION2_REJECTED);return;}
		size_t used;
		if(header) {
			p->header_used+=(size_t)n;if(p->header_used!=sizeof p->raw)continue;
			st_vmwire_header h;
			if(st_vmwire2_decode(&h,p->raw,sizeof p->raw)<0 || st_vmadmitreply2_header(&h)<0 || h.request!=p->reference.key.request ||
			   st_vmwire2_feed(d,p->raw,sizeof p->raw,&used)!=0 || used!=sizeof p->raw) {client_finish(p,ST_VMADMISSION2_REJECTED);return;}
		} else {
			int rc=st_vmwire2_feed(d,chunk,(size_t)n,&used);
			if(rc<0 || used!=(size_t)n) {client_finish(p,ST_VMADMISSION2_REJECTED);return;}
			if(rc!=1)continue;
			st_vmadmitreply2 reply;
			int fr=st_vmadmitreply2_frame(&reply,&d->header,d->payload,d->header.length,&p->reference);
			if(fr<0) {client_finish(p,ST_VMADMISSION2_REJECTED);return;}
			enum st_vmadmission2_result result=reply.decision==ST_VMADMITREPLY2_ACCEPT?ST_VMADMISSION2_ACCEPTED:ST_VMADMISSION2_REFUSED;
			if(reply.decision==ST_VMADMITREPLY2_ACCEPT && p->reference.operation==ST_VMREQUEST_EXEC) {
				/* Reconstruct only from privately encoded immutable bytes, not reply fields. */
				st_vmrequest2 request;
				if(st_vmrequest2_decode(&request,p->tx+ST_VMWIRE_HEADER,p->tx_size-ST_VMWIRE_HEADER)<0) {client_finish(p,ST_VMADMISSION2_REJECTED);return;}
				st_vmwindows_channel lanes[ST_VMWINDOWS_MAX_CHANNELS];
				if(st_vmplan2_local(lanes,&request.plan,&p->reference.key,&c->session->contract.windows,false)<0 ||
				   st_vmadmit_reserve(c->session->admission,&p->reference.key,lanes,request.plan.count)<0 ||
				   !(p->agreement=st_vmagreement2_make(&p->reference,lanes,request.plan.count))) {client_finish(p,ST_VMADMISSION2_REJECTED);return;}
			}
			if(reply.decision==ST_VMADMITREPLY2_ACCEPT && !p->agreement &&
			   !(p->agreement=st_vmagreement2_make(&p->reference,NULL,0))) {client_finish(p,ST_VMADMISSION2_REJECTED);return;}
			/* The reply is fully read/verified before the record publishes:
			 * the outstanding registry binds each committed request to its
			 * exact reference and reply decision, so a replayed reply can
			 * never bind. */
			{	st_vmagreement2 *agreement=reply.decision==ST_VMADMITREPLY2_ACCEPT?p->agreement:NULL;
				p->agreement=NULL;
				uint8_t dec=reply.decision==ST_VMADMITREPLY2_ACCEPT?ST_VMADMITREPLY2_ACCEPT:ST_VMADMITREPLY2_REFUSE;
				if(record_push(&c->records,p->reference.key.request,&p->reference,dec,agreement)<0) {
					st_vmagreement2_free(agreement);client_finish(p,ST_VMADMISSION2_REJECTED);return;
				}
			}
			client_finish(p,result);return;
		}
	}
}
static void client_ready(st_loop *loop,int fd,uint32_t events,void *ud) {(void)loop;(void)fd;(void)events;client_step(ud);}
static void client_expired(st_loop *loop,void *ud) {(void)loop;st_vmadmission_client2_pending *p=ud;p->timer=0;client_step(p);}
st_vmadmission_client2_pending *st_vmadmission_client2_start(st_loop *loop,st_vmadmission_client2 *c,
	const st_vmreceive_grant *grant,const st_vmrequest *operation,const st_vmwindows_channel *channels,size_t count,
	int64_t deadline,st_vmadmission_client2_done done,void *ud)
{
	int fd=c?st_vmtls_authenticated_fd(c->session->stream->tls):-1;
	if(!loop || !c || !done || !grant || !operation || fd<0 || deadline<0 || grant->expires<=0 ||
	   memcmp(&grant->policy.binding,&c->session->binding,sizeof c->session->binding) ||
	   grant->policy.contract.capabilities!=c->session->contract.sandbox.capabilities || grant->policy.contract.memory!=c->session->contract.sandbox.memory ||
	   grant->policy.contract.pids!=c->session->contract.sandbox.pids || (grant->policy.allowed&~ST_VMREQUEST_ALL) ||
	   !memcmp(grant->policy.target,(uint8_t[16]){0},16) || c->last==UINT64_MAX || !c->session->stream->next_sequence ||
	   (operation->operation==ST_VMREQUEST_EXEC?(!count || count>ST_VMWINDOWS_MAX_CHANNELS):count!=0)) {
		st_vmadmission_client2_free(c);bad();return NULL;
	}
	st_vmadmission_client2_pending *p=st_xcalloc(1,sizeof *p);
	p->loop=loop;p->client=c;p->done=done;p->ud=ud;p->fd=fd;p->deadline=bounded(grant->expires,deadline);
	st_vmrequest2 request={.request=c->last+1,.operation=*operation};
	if(operation->operation==ST_VMREQUEST_EXEC) {
		request.plan.key.binding=operation->binding;request.plan.key.request=request.request;memcpy(request.plan.key.target,operation->target,16);
		request.plan.count=(uint16_t)count;memcpy(request.plan.lanes,channels,count*sizeof *channels);
	}
	st_buf payload={0};
	if(st_vmrequest_check(&request.operation,&grant->policy)<0 ||
	   !st_vmhello2_windows_valid(&c->session->contract.windows) ||
	   st_vmrequest2_encode(&payload,&request)<0 ||
	   st_vmrequest2_reference_make(&p->reference,(uint8_t *)payload.p,payload.n)<0) {
		st_buf_free(&payload);st_vmadmission_client2_pending_free(p);return NULL;
	}
	st_vmwire_header h={.kind=ST_VMWIRE_REQUEST,.length=(uint32_t)payload.n,.request=request.request,.sequence=c->session->stream->next_sequence};
	p->tx_size=ST_VMWIRE_HEADER+payload.n;p->tx=st_xmalloc(p->tx_size);
	if(st_vmwire2_encode(p->tx,&h)<0) {st_buf_free(&payload);st_vmadmission_client2_pending_free(p);return NULL;}
	memcpy(p->tx+ST_VMWIRE_HEADER,payload.p,payload.n);st_buf_free(&payload);
	if(st_loop_add_fd(loop,fd,ST_EV_WRITE,client_ready,p)<0) {st_vmadmission_client2_pending_free(p);return NULL;}
	p->watched=true;p->timer=st_loop_timer(loop,0,client_expired,p);return p;
}
void st_vmadmission_client2_cancel(st_vmadmission_client2_pending *p)
{
	if(!p || p->finished)return;
	client_detach(p);p->finished=true;st_vmadmission_client2_free(p->client);p->client=NULL;
}
void st_vmadmission_client2_pending_free(st_vmadmission_client2_pending *p)
{
	if(!p)return;
	st_vmadmission_client2_cancel(p);st_vmagreement2_free(p->agreement);free(p->tx);free(p);
}

const st_vmagreement2 *st_vmadmission_client2_agreement(const st_vmadmission_client2 *c)
{
	return c?last_agreement(&c->records):NULL;
}
size_t st_vmadmission_client2_outstanding(const st_vmadmission_client2 *c,st_vmadmission2_record *out,size_t max)
{
	return c?records_out(&c->records,out,max):0;
}
