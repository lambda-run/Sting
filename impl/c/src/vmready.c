#include "sting/vmready.h"
#include "sting/base.h"
#include "platform.h"
#include "vmready_private.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
	st_vmready_stream *stream;
	st_vmtls *tls;
	st_vmhello_binding binding;
	st_vmhello_contract agreement;
	bool server, ready, claimed;
} stream_owner;

static int claim(st_vmready_stream *s, bool server, st_vmhello_binding *binding, st_vmhello_contract *contract)
{
	stream_owner *o = s ? s->owner_private : NULL;
	if (!o || o->stream != s || o->server != server || !o->ready || o->claimed || o->tls != s->tls ||
	    o->agreement.capabilities != s->agreement.capabilities || o->agreement.memory != s->agreement.memory ||
	    o->agreement.pids != s->agreement.pids || s->next_sequence != (server ? 2u : 3u) || s->decoder.failed ||
	    !s->decoder.ready || s->decoder.version != 1 || s->decoder.sequence.last != (server ? 2u : 1u) ||
	    st_vmtls_role(s->tls) != (int)server) {
		st_seterr("vmwire: invalid ready stream transfer"); return -1;
	}
	o->claimed = true; *binding = o->binding; *contract = o->agreement;
	return 0;
}

int st_vmready_claim_requests(st_vmready_stream *s, st_vmhello_binding *b, st_vmhello_contract *c)
{
	return claim(s, true, b, c);
}
int st_vmready_claim_control(st_vmready_stream *s, st_vmhello_binding *b, st_vmhello_contract *c)
{
	return claim(s, false, b, c);
}

struct st_vmready_pending {
	st_loop *loop;
	st_vmready_stream *stream;
	st_vmhello hello;
	st_vmready_done done;
	void *ud;
	int fd;
	bool watched, finished;
	uint64_t timer;
	int64_t deadline;
	uint8_t tx[ST_VMWIRE_HEADER + ST_VMHELLO_SIZE];
	size_t tx_n, tx_used;
	uint8_t header[ST_VMWIRE_HEADER], payload[ST_VMHELLO_SIZE];
	size_t header_used, payload_used;
};

static void detach(st_vmready_pending *p)
{
	if (p->watched) { st_loop_del_fd(p->loop, p->fd); p->watched = false; }
	if (p->timer) { st_loop_cancel_timer(p->loop, p->timer); p->timer = 0; }
}

void st_vmready_stream_free(st_vmready_stream *stream)
{
	if (!stream) return;
	st_vmwire_free(&stream->decoder);
	st_vmtls_free(stream->tls);
	free(stream->owner_private);
	free(stream);
}

static void finish(st_vmready_pending *p, enum st_vmready_result result)
{
	detach(p);
	p->finished = true;
	st_vmready_stream *stream = p->stream;
	p->stream = NULL;
	if (result != ST_VMREADY_READY) {
		st_vmhello_abort(&p->hello);
		st_vmready_stream_free(stream); stream = NULL;
	} else if (st_vmhello_agreement(&p->hello, &stream->agreement) < 0) {
		st_vmready_stream_free(stream); stream = NULL; result = ST_VMREADY_REJECTED;
	}
	if (stream) {
		stream_owner *o = stream->owner_private;
		o->ready = true; o->agreement = stream->agreement;
	}
	/* Completion may free p, reuse the descriptor or register application I/O. */
	p->done(p->loop, result, stream, p->ud);
}

static int prepare(st_vmready_pending *p)
{
	st_vmwire_header h;
	int next = st_vmhello_next(&p->hello, &h, p->tx + ST_VMWIRE_HEADER);
	if (next < 0) return -1;
	p->tx_used = 0; p->tx_n = next ? sizeof p->tx : 0;
	return next ? st_vmwire_encode(p->tx, &h) : 0;
}

static void ready(st_loop *loop, int fd, uint32_t events, void *ud);

static void watch(st_vmready_pending *p, uint32_t events)
{
	if (st_loop_add_fd(p->loop, p->fd, events, ready, p) < 0) { finish(p, ST_VMREADY_REJECTED); return; }
	p->watched = true;
}

static void step(st_vmready_pending *p)
{
	/* Low-level TLS failures close fd: invalidate its registration first. */
	if (p->watched) { st_loop_del_fd(p->loop, p->fd); p->watched = false; }
	/* The state machine admits at most three fixed-size messages. Drain TLS's
	 * buffered plaintext, not just kernel readiness, until AGAIN or completion. */
	for (;;) {
		if (st_mono_ns() >= p->deadline) { finish(p, ST_VMREADY_EXPIRED); return; }
		if (p->tx_used < p->tx_n) {
			ssize_t n = st_vmtls_write(p->stream->tls, p->tx + p->tx_used, p->tx_n - p->tx_used);
			if (n == ST_VMTLS_AGAIN) { watch(p, st_vmtls_want(p->stream->tls)); return; }
			if (n <= 0) { finish(p, ST_VMREADY_REJECTED); return; }
			p->tx_used += (size_t)n;
			if (p->tx_used != p->tx_n) continue;
			if (st_vmhello_sent(&p->hello) < 0) { finish(p, ST_VMREADY_REJECTED); return; }
			if (st_vmhello_ready(&p->hello)) { finish(p, ST_VMREADY_READY); return; }
		}
		bool header = p->header_used < sizeof p->header;
		uint8_t *dst = header ? p->header + p->header_used : p->payload + p->payload_used;
		size_t remaining = header ? sizeof p->header - p->header_used : sizeof p->payload - p->payload_used;
		ssize_t n = st_vmtls_read(p->stream->tls, dst, remaining);
		if (n == ST_VMTLS_AGAIN) { watch(p, st_vmtls_want(p->stream->tls)); return; }
		if (n <= 0) { finish(p, ST_VMREADY_REJECTED); return; }
		if (header) {
			p->header_used += (size_t)n;
			if (p->header_used == sizeof p->header) {
				st_vmwire_header h; size_t used;
				/* Reject wrong-kind/oversized hello before decoder allocation. */
				if (st_vmwire_decode(&h, p->header, sizeof p->header) < 0 || h.kind != ST_VMWIRE_HELLO ||
				    h.length != ST_VMHELLO_SIZE ||
				    st_vmwire_feed(&p->stream->decoder, p->header, sizeof p->header, &used) != 0 || used != sizeof p->header) {
					finish(p, ST_VMREADY_REJECTED); return;
				}
			}
		} else {
			p->payload_used += (size_t)n;
			if (p->payload_used == sizeof p->payload) {
				st_vmwire_decoder *d = &p->stream->decoder; size_t used;
				if (st_vmwire_feed(d, p->payload, sizeof p->payload, &used) != 1 || used != sizeof p->payload ||
				    st_vmhello_receive(&p->hello, &d->header, d->payload, d->header.length) < 0) {
					finish(p, ST_VMREADY_REJECTED); return;
				}
				if (st_vmhello_ready(&p->hello)) { finish(p, ST_VMREADY_READY); return; }
				p->header_used = p->payload_used = 0;
				if (prepare(p) < 0) { finish(p, ST_VMREADY_REJECTED); return; }
			}
		}
	}
}

static void ready(st_loop *loop, int fd, uint32_t events, void *ud)
{
	(void)loop; (void)fd; (void)events;
	step(ud);
}

static void expired(st_loop *loop, void *ud)
{
	(void)loop;
	st_vmready_pending *p = ud;
	p->timer = 0;
	step(p);
}

st_vmready_pending *st_vmready_start(st_loop *loop, st_vmtls *tls, bool server,
				   const st_vmhello_binding *binding,
				   const st_vmhello_contract *contract, st_vmready_done done, void *ud)
{
	int fd = tls ? st_vmtls_authenticated_fd(tls) : -1;
	if (!loop || !done || !binding || !contract || fd < 0 || st_vmtls_protocol(tls) != 1 || st_vmtls_role(tls) != (int)server) {
		st_vmtls_free(tls); st_seterr("vmwire: invalid authenticated hello configuration"); return NULL;
	}
	st_vmready_pending *p = st_xcalloc(1, sizeof *p);
	p->loop = loop; p->fd = fd; p->done = done; p->ud = ud;
	p->stream = st_xcalloc(1, sizeof *p->stream); p->stream->tls = tls;
	stream_owner *owner = st_xcalloc(1, sizeof *owner);
	owner->stream = p->stream; owner->tls = tls; owner->binding = *binding; owner->server = server;
	p->stream->owner_private = owner;
	p->stream->next_sequence = server ? 2 : 3;
	uint8_t nonce[32];
	if (st_random_bytes(nonce, sizeof nonce) < 0 ||
	    (server ? st_vmhello_server(&p->hello, binding, contract, nonce) :
		      st_vmhello_client(&p->hello, binding, contract, nonce)) < 0 || prepare(p) < 0) {
		st_vmready_pending_free(p); return NULL;
	}
	p->deadline = st_mono_ns() + 5000000000LL;
	if (st_loop_add_fd(loop, fd, p->tx_n ? ST_EV_WRITE : ST_EV_READ, ready, p) < 0) {
		st_vmready_pending_free(p); return NULL;
	}
	p->watched = true;
	p->timer = st_loop_timer(loop, p->deadline - st_mono_ns(), expired, p);
	return p;
}

void st_vmready_cancel(st_vmready_pending *p)
{
	if (!p || p->finished) return;
	detach(p); p->finished = true;
	st_vmhello_abort(&p->hello);
	st_vmready_stream_free(p->stream); p->stream = NULL;
}

void st_vmready_pending_free(st_vmready_pending *p)
{
	st_vmready_cancel(p); free(p);
}
