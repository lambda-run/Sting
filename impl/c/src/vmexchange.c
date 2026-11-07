#include "sting/vmexchange.h"
#include "platform.h"
#include "vmready_private.h"

#include <stdlib.h>
#include <string.h>

struct st_vmexchange {
	st_vmready_stream *stream;
	st_vmhello_binding binding;
	st_vmhello_contract contract;
	uint64_t last, sequence;
};
struct st_vmexchange_pending {
	st_loop *loop;
	st_vmexchange *exchange;
	st_vmreply_expectation expected;
	st_vmexchange_done done;
	void *ud;
	int fd;
	bool watched, finished, accepted;
	uint64_t timer;
	int64_t deadline;
	uint8_t tx[ST_VMWIRE_HEADER+ST_VMREQUEST_PREFIX+96];
	size_t tx_size, tx_used;
	uint8_t header[ST_VMWIRE_HEADER], payload[ST_VMREPLY_SIZE];
	size_t header_used, payload_used;
};

st_vmexchange *st_vmexchange_new(st_vmready_stream *stream)
{
	st_vmhello_binding binding; st_vmhello_contract contract;
	if (st_vmready_claim_control(stream, &binding, &contract) < 0) return NULL;
	st_vmexchange *c = st_xcalloc(1, sizeof *c);
	c->stream = stream; c->binding = binding; c->contract = contract; c->sequence = 3;
	return c;
}
void st_vmexchange_free(st_vmexchange *c)
{
	if (!c) return;
	st_vmready_stream_free(c->stream); free(c);
}
void st_vmexchange_reply_free(st_vmreply *reply) { free(reply); }

static void detach(st_vmexchange_pending *p)
{
	if (p->watched) { st_loop_del_fd(p->loop, p->fd); p->watched = false; }
	if (p->timer) { st_loop_cancel_timer(p->loop, p->timer); p->timer = 0; }
}
static void finish(st_vmexchange_pending *p, enum st_vmexchange_result result, const st_vmreply *reply)
{
	detach(p);
	if (st_mono_ns() >= p->deadline) result = ST_VMEXCHANGE_EXPIRED;
	st_vmexchange *c = p->exchange;
	st_vmreply *out = NULL;
	if (result == ST_VMEXCHANGE_COMPLETED) {
		out = st_xmalloc(sizeof *out); *out = *reply;
		if (st_mono_ns() >= p->deadline) { free(out); out = NULL; result = ST_VMEXCHANGE_EXPIRED; }
	}
	if (result != ST_VMEXCHANGE_COMPLETED) { st_vmexchange_free(c); c = NULL; }
	p->exchange = NULL; p->finished = true;
	/* Completion may free p and immediately reuse the stream/descriptor. */
	p->done(p->loop, result, c, out, p->ud);
}
static void ready(st_loop *, int, uint32_t, void *);
static void expired(st_loop *, void *);
static void watch(st_vmexchange_pending *p)
{
	if (st_loop_add_fd(p->loop, p->fd, st_vmtls_want(p->exchange->stream->tls), ready, p) < 0) {
		finish(p, ST_VMEXCHANGE_REJECTED, NULL); return;
	}
	p->watched = true;
	if (!p->timer) p->timer = st_loop_timer(p->loop, p->deadline-st_mono_ns(), expired, p);
}
static void step(st_vmexchange_pending *p)
{
	if (p->watched) { st_loop_del_fd(p->loop, p->fd); p->watched = false; }
	st_vmexchange *c = p->exchange;
	st_vmwire_decoder *d = &c->stream->decoder;
	for (;;) {
		if (st_mono_ns() >= p->deadline) { finish(p, ST_VMEXCHANGE_EXPIRED, NULL); return; }
		if (p->tx_used < p->tx_size) {
			ssize_t n = st_vmtls_write(c->stream->tls, p->tx+p->tx_used, p->tx_size-p->tx_used);
			if (n == ST_VMTLS_AGAIN) { watch(p); return; }
			if (n <= 0 || (size_t)n > p->tx_size-p->tx_used) { finish(p, ST_VMEXCHANGE_REJECTED, NULL); return; }
			p->tx_used += (size_t)n;
			if (p->tx_used != p->tx_size) continue;
			c->last = p->expected.request; c->sequence++; /* full-write commit only */
		}
		bool header = p->header_used < sizeof p->header;
		uint8_t *dst = header ? p->header+p->header_used : p->payload+p->payload_used;
		size_t remaining = header ? sizeof p->header-p->header_used : sizeof p->payload-p->payload_used;
		ssize_t n = st_vmtls_read(c->stream->tls, dst, remaining);
		if (n == ST_VMTLS_AGAIN) { watch(p); return; }
		if (n <= 0 || (size_t)n > remaining) { finish(p, ST_VMEXCHANGE_REJECTED, NULL); return; }
		size_t used;
		if (header) {
			p->header_used += (size_t)n;
			if (p->header_used != sizeof p->header) continue;
			st_vmwire_header h;
			if (st_vmwire_decode(&h, p->header, sizeof p->header) < 0 || st_vmreply_header(&h) < 0 ||
			    h.request != p->expected.request || st_vmwire_feed(d, p->header, sizeof p->header, &used) != 0 || used != sizeof p->header) {
				finish(p, ST_VMEXCHANGE_REJECTED, NULL); return;
			}
		} else {
			p->payload_used += (size_t)n;
			if (p->payload_used != sizeof p->payload) continue;
			st_vmreply reply;
			if (st_vmwire_feed(d, p->payload, sizeof p->payload, &used) != 1 || used != sizeof p->payload ||
			    st_vmreply_frame(&reply, &d->header, d->payload, d->header.length, &p->expected) < 0) {
				finish(p, ST_VMEXCHANGE_REJECTED, NULL); return;
			}
			if (reply.phase == ST_VMREPLY_ACCEPTED) {
				if (p->accepted) { finish(p, ST_VMEXCHANGE_REJECTED, NULL); return; }
				p->accepted = true; p->header_used = p->payload_used = 0;
				continue;
			}
			finish(p, ST_VMEXCHANGE_COMPLETED, &reply); return;
		}
	}
}
static void ready(st_loop *loop, int fd, uint32_t events, void *ud)
{
	(void)loop; (void)fd; (void)events; step(ud);
}
static void expired(st_loop *loop, void *ud)
{
	(void)loop; st_vmexchange_pending *p = ud; p->timer = 0; step(p);
}
static bool valid(st_vmexchange *c, const st_vmexchange_grant *g, const st_vmrequest *r)
{
	return c && g && r && g->request.expires > 0 && !memcmp(&g->request.policy.binding, &c->binding, sizeof c->binding) &&
		g->request.policy.contract.capabilities == c->contract.capabilities && g->request.policy.contract.memory == c->contract.memory &&
		g->request.policy.contract.pids == c->contract.pids && g->max_files <= ST_VMREPLY_MAX_FILES && g->max_bytes <= INT64_MAX &&
		r->operation != ST_VMREQUEST_EXEC && st_vmrequest_check(r, &g->request.policy) == 0 &&
		c->last != UINT64_MAX && c->sequence && c->stream->decoder.sequence.last != UINT64_MAX;
}
st_vmexchange_pending *st_vmexchange_start(st_loop *loop, st_vmexchange *c,
	const st_vmexchange_grant *grant, const st_vmrequest *request, int64_t deadline, st_vmexchange_done done, void *ud)
{
	int fd = c ? st_vmtls_authenticated_fd(c->stream->tls) : -1;
	if (!loop || !done || fd < 0 || deadline < 0 || !valid(c, grant, request)) {
		st_vmexchange_free(c); st_seterr("vmwire: invalid control exchange configuration"); return NULL;
	}
	st_vmexchange_pending *p = st_xcalloc(1, sizeof *p);
	p->loop = loop; p->exchange = c; p->done = done; p->ud = ud; p->fd = fd;
	p->deadline = st_mono_ns()+5000000000LL;
	if (grant->request.expires < p->deadline) p->deadline = grant->request.expires;
	if (deadline && deadline < p->deadline) p->deadline = deadline;
	p->expected = (st_vmreply_expectation){.binding = c->binding, .operation = request->operation,
		.request = c->last+1, .max_files = grant->max_files, .max_bytes = grant->max_bytes};
	memcpy(p->expected.target, grant->request.policy.target, 16);
	st_buf encoded = {0};
	if (st_vmrequest_encode(&encoded, request) < 0 || encoded.n > sizeof p->tx-ST_VMWIRE_HEADER) {
		st_buf_free(&encoded); st_vmexchange_pending_free(p); return NULL;
	}
	st_vmwire_header h = {ST_VMWIRE_REQUEST, (uint32_t)encoded.n, 0, p->expected.request, c->sequence};
	int rc = st_vmwire_encode(p->tx, &h);
	memcpy(p->tx+ST_VMWIRE_HEADER, encoded.p, encoded.n); p->tx_size = ST_VMWIRE_HEADER+encoded.n;
	st_buf_free(&encoded);
	if (rc < 0 || st_loop_add_fd(loop, fd, ST_EV_WRITE, ready, p) < 0) { st_vmexchange_pending_free(p); return NULL; }
	p->watched = true;
	p->timer = st_loop_timer(loop, 0, expired, p); /* async kick, including buffered TLS */
	return p;
}
void st_vmexchange_cancel(st_vmexchange_pending *p)
{
	if (!p || p->finished) return;
	detach(p); p->finished = true;
	st_vmexchange_free(p->exchange); p->exchange = NULL;
}
void st_vmexchange_pending_free(st_vmexchange_pending *p)
{
	st_vmexchange_cancel(p); free(p);
}
