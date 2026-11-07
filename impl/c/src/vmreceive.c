#include "sting/vmreceive.h"
#include "platform.h"
#include "vmready_private.h"

#include <stdlib.h>
#include <string.h>

struct st_vmreceive {
	st_vmready_stream *stream;
	st_vmhello_binding binding;
	st_vmhello_contract contract;
	uint64_t last;
};
struct st_vmreceive_pending {
	st_loop *loop;
	st_vmreceive *receiver;
	st_vmreceive_grant grant;
	st_vmreceive_done done;
	void *ud;
	int fd;
	bool watched, finished;
	uint64_t timer;
	int64_t deadline;
	uint8_t raw[ST_VMWIRE_HEADER];
	size_t header_used;
};

st_vmreceive *st_vmreceive_new(st_vmready_stream *stream)
{
	st_vmhello_binding binding; st_vmhello_contract contract;
	if (st_vmready_claim_requests(stream, &binding, &contract) < 0) return NULL;
	st_vmreceive *r = st_xcalloc(1, sizeof *r);
	r->stream = stream; r->binding = binding; r->contract = contract;
	return r;
}
void st_vmreceive_free(st_vmreceive *r)
{
	if (!r) return;
	st_vmready_stream_free(r->stream); free(r);
}
void st_vmreceived_free(st_vmreceived *request) { free(request); }

static void detach(st_vmreceive_pending *p)
{
	if (p->watched) { st_loop_del_fd(p->loop, p->fd); p->watched = false; }
	if (p->timer) { st_loop_cancel_timer(p->loop, p->timer); p->timer = 0; }
}
static void finish(st_vmreceive_pending *p, enum st_vmreceive_result result)
{
	detach(p);
	st_vmreceive *r = p->receiver;
	st_vmreceived *out = NULL;
	if (result == ST_VMRECEIVE_REQUEST) {
		st_vmwire_decoder *d = &r->stream->decoder;
		out = st_xmalloc(sizeof *out + d->header.length);
		out->header = d->header; memcpy(out->payload, d->payload, d->header.length);
		if (st_vmrequest_frame(&out->request, &out->header, out->payload, out->header.length) < 0 ||
		    st_vmrequest_check(&out->request, &p->grant.policy) < 0) result = ST_VMRECEIVE_REJECTED;
	}
	/* Parsing/copying and final handoff may have crossed the lease/deadline. */
	if (st_mono_ns() >= p->deadline) result = ST_VMRECEIVE_EXPIRED;
	if (result != ST_VMRECEIVE_REQUEST) {
		st_vmreceived_free(out); out = NULL;
		st_vmreceive_free(r); r = NULL;
	} else r->last = out->header.request;
	p->receiver = NULL; p->finished = true;
	/* Completion may free p. Never touch it after this call. */
	p->done(p->loop, result, r, out, p->ud);
}

static void ready(st_loop *, int, uint32_t, void *);
static void expired(st_loop *, void *);
static void watch(st_vmreceive_pending *p)
{
	if (st_loop_add_fd(p->loop, p->fd, st_vmtls_want(p->receiver->stream->tls), ready, p) < 0) {
		finish(p, ST_VMRECEIVE_REJECTED); return;
	}
	p->watched = true;
	if (!p->timer) p->timer = st_loop_timer(p->loop, p->deadline-st_mono_ns(), expired, p);
}
static void step(st_vmreceive_pending *p)
{
	/* TLS errors may close fd; unregister before entering TLS, not afterwards. */
	if (p->watched) { st_loop_del_fd(p->loop, p->fd); p->watched = false; }
	st_vmwire_decoder *d = &p->receiver->stream->decoder;
	for (;;) {
		if (st_mono_ns() >= p->deadline) { finish(p, ST_VMRECEIVE_EXPIRED); return; }
		bool header = p->header_used < sizeof p->raw;
		uint8_t chunk[4096];
		uint8_t *dst = header ? p->raw+p->header_used : chunk;
		size_t remaining = header ? sizeof p->raw-p->header_used : d->header.length-d->payload_used;
		if (!header && remaining > sizeof chunk) remaining = sizeof chunk;
		ssize_t n = st_vmtls_read(p->receiver->stream->tls, dst, remaining);
		if (n == ST_VMTLS_AGAIN) { watch(p); return; }
		if (n <= 0) { finish(p, ST_VMRECEIVE_REJECTED); return; }
		size_t used;
		if (header) {
			p->header_used += (size_t)n;
			if (p->header_used != sizeof p->raw) continue;
			st_vmwire_header h;
			/* Semantic/replay checks precede framing decoder allocation. */
			if (st_vmwire_decode(&h, p->raw, sizeof p->raw) < 0 || st_vmrequest_header(&h) < 0 ||
			    h.request <= p->receiver->last || st_vmwire_feed(d, p->raw, sizeof p->raw, &used) != 0 || used != sizeof p->raw) {
				finish(p, ST_VMRECEIVE_REJECTED); return;
			}
		} else {
			int rc = st_vmwire_feed(d, chunk, (size_t)n, &used);
			if (rc < 0 || used != (size_t)n) { finish(p, ST_VMRECEIVE_REJECTED); return; }
			if (rc == 1) { finish(p, ST_VMRECEIVE_REQUEST); return; }
		}
	}
}
static void ready(st_loop *loop, int fd, uint32_t events, void *ud)
{
	(void)loop; (void)fd; (void)events; step(ud);
}
static void expired(st_loop *loop, void *ud)
{
	(void)loop; st_vmreceive_pending *p = ud; p->timer = 0; step(p);
}
static bool grant_valid(const st_vmreceive *r, const st_vmreceive_grant *g)
{
	if (!g || g->expires <= 0 || memcmp(&g->policy.binding, &r->binding, sizeof r->binding) ||
	    g->policy.contract.capabilities != r->contract.capabilities || g->policy.contract.memory != r->contract.memory ||
	    g->policy.contract.pids != r->contract.pids || !g->policy.allowed || (g->policy.allowed & ~ST_VMREQUEST_ALL)) return false;
	for (size_t i = 0; i < sizeof g->policy.target; i++) if (g->policy.target[i]) return true;
	return false;
}
st_vmreceive_pending *st_vmreceive_start(st_loop *loop, st_vmreceive *r,
	const st_vmreceive_grant *grant, int64_t deadline, st_vmreceive_done done, void *ud)
{
	int fd = r ? st_vmtls_authenticated_fd(r->stream->tls) : -1;
	if (!loop || !done || fd < 0 || deadline < 0 || !grant_valid(r, grant)) {
		st_vmreceive_free(r); st_seterr("vmwire: invalid request receive configuration"); return NULL;
	}
	st_vmreceive_pending *p = st_xcalloc(1, sizeof *p);
	p->loop = loop; p->receiver = r; p->grant = *grant; p->done = done; p->ud = ud; p->fd = fd;
	p->deadline = st_mono_ns() + 5000000000LL;
	if (grant->expires < p->deadline) p->deadline = grant->expires;
	if (deadline && deadline < p->deadline) p->deadline = deadline;
	if (st_loop_add_fd(loop, fd, ST_EV_READ, ready, p) < 0) { st_vmreceive_pending_free(p); return NULL; }
	p->watched = true;
	/* A zero-delay kick drains already-buffered TLS plaintext without waiting
	 * for kernel readability. It runs only after start returns its handle. */
	p->timer = st_loop_timer(loop, 0, expired, p);
	return p;
}
void st_vmreceive_cancel(st_vmreceive_pending *p)
{
	if (!p || p->finished) return;
	detach(p); p->finished = true;
	st_vmreceive_free(p->receiver); p->receiver = NULL;
}
void st_vmreceive_pending_free(st_vmreceive_pending *p)
{
	st_vmreceive_cancel(p); free(p);
}
