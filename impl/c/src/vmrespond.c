#include "sting/vmrespond.h"
#include "platform.h"

#include <stdlib.h>
#include <string.h>

struct st_vmrespond {
	st_vmreceive *receiver;
	st_vmready_stream *stream; /* borrowed only while receiver is owned */
	uint64_t sequence, last;
	st_vmreply_expectation expected;
	int64_t expires;
	bool awaiting, accepted;
};
struct st_vmrespond_pending {
	st_loop *loop;
	st_vmrespond *server;
	st_vmreceive_pending *receive;
	st_vmrespond_grant grant;
	st_vmrespond_done done;
	void *ud;
	int fd;
	bool watched, finished, completed;
	uint64_t timer;
	int64_t deadline;
	uint8_t tx[ST_VMWIRE_HEADER+ST_VMREPLY_SIZE];
	size_t used;
};

st_vmrespond *st_vmrespond_new(st_vmready_stream *stream)
{
	st_vmreceive *r = st_vmreceive_new(stream);
	if (!r) return NULL;
	st_vmrespond *s = st_xcalloc(1, sizeof *s);
	s->receiver = r; s->stream = stream; s->sequence = 2;
	return s;
}
void st_vmrespond_free(st_vmrespond *s)
{
	if (!s) return;
	st_vmreceive_free(s->receiver); free(s);
}
static void detach(st_vmrespond_pending *p)
{
	if (p->watched) { st_loop_del_fd(p->loop, p->fd); p->watched = false; }
	if (p->timer) { st_loop_cancel_timer(p->loop, p->timer); p->timer = 0; }
}
static void finish(st_vmrespond_pending *p, enum st_vmrespond_result result, st_vmreceived *request)
{
	detach(p);
	if (st_mono_ns() >= p->deadline) result = ST_VMRESPOND_EXPIRED;
	st_vmrespond *s = p->server;
	if (result == ST_VMRESPOND_SENT) {
		s->sequence++;
		if (p->completed) { s->awaiting = false; s->expires = 0; }
		else s->accepted = true;
	}
	if (result != ST_VMRESPOND_REQUEST && result != ST_VMRESPOND_SENT) {
		st_vmreceived_free(request); request = NULL;
		st_vmrespond_free(s); s = NULL;
	}
	p->server = NULL; p->finished = true;
	/* Callback may free p and immediately transfer s into another operation. */
	p->done(p->loop, result, s, request, p->ud);
}
static void received(st_loop *loop, enum st_vmreceive_result result, st_vmreceive *receiver, st_vmreceived *request, void *ud)
{
	(void)loop;
	st_vmrespond_pending *p = ud;
	st_vmreceive_pending_free(p->receive); p->receive = NULL;
	st_vmrespond *s = p->server;
	s->receiver = receiver;
	if (result != ST_VMRECEIVE_REQUEST) {
		finish(p, result == ST_VMRECEIVE_EXPIRED ? ST_VMRESPOND_EXPIRED : ST_VMRESPOND_REJECTED, request); return;
	}
	if (request->request.operation == ST_VMREQUEST_EXEC) { finish(p, ST_VMRESPOND_REJECTED, request); return; }
	s->last = request->header.request;
	s->expected = (st_vmreply_expectation){.binding = p->grant.request.policy.binding, .operation = request->request.operation,
		.request = request->header.request, .max_files = p->grant.max_files, .max_bytes = p->grant.max_bytes};
	memcpy(s->expected.target, p->grant.request.policy.target, 16);
	s->expires = p->grant.request.expires; s->awaiting = true; s->accepted = false;
	finish(p, ST_VMRESPOND_REQUEST, request);
}
static int64_t bounded_deadline(int64_t expires, int64_t deadline)
{
	int64_t cap = st_mono_ns()+5000000000LL;
	if (expires < cap) cap = expires;
	if (deadline && deadline < cap) cap = deadline;
	return cap;
}
st_vmrespond_pending *st_vmrespond_receive(st_loop *loop, st_vmrespond *s, const st_vmrespond_grant *grant,
	int64_t deadline, st_vmrespond_done done, void *ud)
{
	if (!loop || !s || !s->receiver || !done || !grant || deadline < 0 || s->awaiting || !s->sequence ||
	    s->last == UINT64_MAX || s->stream->decoder.sequence.last == UINT64_MAX ||
	    grant->max_files > ST_VMREPLY_MAX_FILES || grant->max_bytes > INT64_MAX) {
		st_vmrespond_free(s); st_seterr("vmwire: invalid control receive configuration"); return NULL;
	}
	st_vmrespond_pending *p = st_xcalloc(1, sizeof *p);
	p->loop = loop; p->server = s; p->grant = *grant; p->done = done; p->ud = ud;
	p->deadline = bounded_deadline(grant->request.expires, deadline);
	st_vmreceive *r = s->receiver; s->receiver = NULL;
	p->receive = st_vmreceive_start(loop, r, &grant->request, p->deadline, received, p);
	if (!p->receive) { st_vmrespond_pending_free(p); return NULL; }
	return p;
}
static void ready(st_loop *, int, uint32_t, void *);
static void expired(st_loop *, void *);
static void watch(st_vmrespond_pending *p)
{
	if (st_loop_add_fd(p->loop, p->fd, st_vmtls_want(p->server->stream->tls), ready, p) < 0) {
		finish(p, ST_VMRESPOND_REJECTED, NULL); return;
	}
	p->watched = true;
	if (!p->timer) p->timer = st_loop_timer(p->loop, p->deadline-st_mono_ns(), expired, p);
}
static void step(st_vmrespond_pending *p)
{
	if (p->watched) { st_loop_del_fd(p->loop, p->fd); p->watched = false; }
	for (;;) {
		if (st_mono_ns() >= p->deadline) { finish(p, ST_VMRESPOND_EXPIRED, NULL); return; }
		ssize_t n = st_vmtls_write(p->server->stream->tls, p->tx+p->used, sizeof p->tx-p->used);
		if (n == ST_VMTLS_AGAIN) { watch(p); return; }
		if (n <= 0 || (size_t)n > sizeof p->tx-p->used) { finish(p, ST_VMRESPOND_REJECTED, NULL); return; }
		p->used += (size_t)n;
		if (p->used == sizeof p->tx) { finish(p, ST_VMRESPOND_SENT, NULL); return; }
	}
}
static void ready(st_loop *loop, int fd, uint32_t events, void *ud)
{
	(void)loop; (void)fd; (void)events; step(ud);
}
static void expired(st_loop *loop, void *ud)
{
	(void)loop; st_vmrespond_pending *p = ud; p->timer = 0; step(p);
}
st_vmrespond_pending *st_vmrespond_send(st_loop *loop, st_vmrespond *s, const st_vmreply *reply,
	int64_t deadline, st_vmrespond_done done, void *ud)
{
	int fd = s && s->receiver ? st_vmtls_authenticated_fd(s->stream->tls) : -1;
	if (!loop || !done || !reply || fd < 0 || deadline < 0 || !s->awaiting || !s->sequence ||
	    (reply->phase == ST_VMREPLY_ACCEPTED && (s->accepted || s->sequence == UINT64_MAX))) {
		st_vmrespond_free(s); st_seterr("vmwire: invalid control reply configuration"); return NULL;
	}
	st_vmrespond_pending *p = st_xcalloc(1, sizeof *p);
	p->loop = loop; p->server = s; p->done = done; p->ud = ud; p->fd = fd;
	p->deadline = bounded_deadline(s->expires, deadline);
	p->completed = reply->phase == ST_VMREPLY_COMPLETED;
	st_vmwire_header h = {ST_VMWIRE_REPLY, ST_VMREPLY_SIZE, 0, s->expected.request, s->sequence};
	st_vmreply checked;
	if (st_vmreply_encode(p->tx+ST_VMWIRE_HEADER, reply) < 0 ||
	    st_vmreply_frame(&checked, &h, p->tx+ST_VMWIRE_HEADER, ST_VMREPLY_SIZE, &s->expected) < 0 ||
	    st_vmwire_encode(p->tx, &h) < 0 || st_loop_add_fd(loop, fd, ST_EV_WRITE, ready, p) < 0) {
		st_vmrespond_pending_free(p); return NULL;
	}
	p->watched = true; p->timer = st_loop_timer(loop, 0, expired, p);
	return p;
}
void st_vmrespond_cancel(st_vmrespond_pending *p)
{
	if (!p || p->finished) return;
	detach(p); p->finished = true;
	st_vmreceive_pending_free(p->receive); p->receive = NULL;
	st_vmrespond_free(p->server); p->server = NULL;
}
void st_vmrespond_pending_free(st_vmrespond_pending *p)
{
	st_vmrespond_cancel(p); free(p);
}
