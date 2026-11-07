#include "sting/vmready2.h"
#include "sting/vmwire2.h"
#include "sting/base.h"
#include "platform.h"
#include "vmready2_private.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
	st_vmready2_stream *stream;
	st_vmtls *tls;
	st_vmhello_binding binding;
	st_vmhello2_contract agreement;
	bool server, ready, claimed;
} stream_owner;

static bool same_contract(const st_vmhello2_contract *a, const st_vmhello2_contract *b)
{
	return a->sandbox.capabilities == b->sandbox.capabilities && a->sandbox.memory == b->sandbox.memory &&
		a->sandbox.pids == b->sandbox.pids && a->windows.aggregate_bytes == b->windows.aggregate_bytes &&
		a->windows.channel_bytes == b->windows.channel_bytes && a->windows.channels == b->windows.channels;
}

int st_vmready2_inspect(st_vmready2_stream *s, bool server, st_vmhello_binding *binding, st_vmhello2_contract *contract)
{
	stream_owner *o = s ? s->owner_private : NULL;
	if (!binding || !contract || !o || o->stream != s || o->server != server || !o->ready || o->claimed || o->tls != s->tls ||
	    !same_contract(&o->agreement, &s->agreement) || s->next_sequence != (server ? 2u : 3u) || s->decoder.failed ||
	    !s->decoder.ready || s->decoder.version != 2 || s->decoder.sequence.last != (server ? 2u : 1u) ||
	    st_vmtls_protocol(s->tls) != 2 || st_vmtls_role(s->tls) != (int)server) {
		st_seterr("vmwire: invalid v2 ready stream transfer"); return -1;
	}
	*binding = o->binding; *contract = o->agreement;
	return 0;
}
int st_vmready2_claim(st_vmready2_stream *s, bool server, st_vmhello_binding *binding, st_vmhello2_contract *contract)
{
	if (st_vmready2_inspect(s, server, binding, contract) < 0) return -1;
	stream_owner *o = s->owner_private; o->claimed = true; return 0;
}

struct st_vmready2_pending {
	st_loop *loop;
	st_vmready2_stream *stream;
	st_vmhello2 hello;
	st_vmready2_done done;
	void *ud;
	int fd;
	bool watched, finished;
	uint64_t timer;
	int64_t deadline;
	uint8_t tx[ST_VMWIRE_HEADER + ST_VMHELLO2_SIZE];
	size_t tx_n, tx_used;
	uint8_t header[ST_VMWIRE_HEADER], payload[ST_VMHELLO2_SIZE];
	size_t header_used, payload_used;
};

static void detach(st_vmready2_pending *p)
{
	if (p->watched) { st_loop_del_fd(p->loop, p->fd); p->watched = false; }
	if (p->timer) { st_loop_cancel_timer(p->loop, p->timer); p->timer = 0; }
}

void st_vmready2_stream_free(st_vmready2_stream *s)
{
	if (!s) return;
	st_vmwire_free(&s->decoder); st_vmtls_free(s->tls); free(s->owner_private); free(s);
}

static void finish(st_vmready2_pending *p, enum st_vmready2_result result)
{
	/* A final nonblocking I/O return may cross expiry; never publish late ready. */
	if (result == ST_VMREADY2_READY && st_mono_ns() >= p->deadline) result = ST_VMREADY2_EXPIRED;
	detach(p); p->finished = true;
	st_vmready2_stream *s = p->stream; p->stream = NULL;
	if (result != ST_VMREADY2_READY) {
		st_vmhello2_abort(&p->hello); st_vmready2_stream_free(s); s = NULL;
	} else if (st_vmhello2_agreement(&p->hello, &s->agreement) < 0) {
		st_vmready2_stream_free(s); s = NULL; result = ST_VMREADY2_REJECTED;
	}
	if (s) { stream_owner *o = s->owner_private; o->ready = true; o->agreement = s->agreement; }
	/* Callback may free p, recycle the fd and install application I/O. */
	p->done(p->loop, result, s, p->ud);
}

static int prepare(st_vmready2_pending *p)
{
	st_vmwire_header h;
	int next = st_vmhello2_next(&p->hello, &h, p->tx + ST_VMWIRE_HEADER);
	if (next < 0) return -1;
	p->tx_used = 0; p->tx_n = next ? sizeof p->tx : 0;
	return next ? st_vmwire2_encode(p->tx, &h) : 0;
}

static void ready(st_loop *, int, uint32_t, void *);
static void watch(st_vmready2_pending *p, uint32_t events)
{
	if (st_loop_add_fd(p->loop, p->fd, events, ready, p) < 0) { finish(p, ST_VMREADY2_REJECTED); return; }
	p->watched = true;
}

static void step(st_vmready2_pending *p)
{
	/* Low-level TLS may close the fd on failure: detach before touching it. */
	if (p->watched) { st_loop_del_fd(p->loop, p->fd); p->watched = false; }
	/* Bounded three-message transcript; drain TLS plaintext, not only kernel I/O. */
	for (;;) {
		if (st_mono_ns() >= p->deadline) { finish(p, ST_VMREADY2_EXPIRED); return; }
		if (p->tx_used < p->tx_n) {
			size_t remaining = p->tx_n - p->tx_used;
			ssize_t n = st_vmtls_write(p->stream->tls, p->tx + p->tx_used, remaining);
			if (n == ST_VMTLS_AGAIN) { watch(p, st_vmtls_want(p->stream->tls)); return; }
			if (n <= 0 || (size_t)n > remaining) { finish(p, ST_VMREADY2_REJECTED); return; }
			p->tx_used += (size_t)n;
			if (p->tx_used != p->tx_n) continue;
			if (st_vmhello2_sent(&p->hello) < 0) { finish(p, ST_VMREADY2_REJECTED); return; }
			if (st_vmhello2_ready(&p->hello)) { finish(p, ST_VMREADY2_READY); return; }
		}
		bool header = p->header_used < sizeof p->header;
		uint8_t *dst = header ? p->header + p->header_used : p->payload + p->payload_used;
		size_t remaining = header ? sizeof p->header - p->header_used : sizeof p->payload - p->payload_used;
		ssize_t n = st_vmtls_read(p->stream->tls, dst, remaining);
		if (n == ST_VMTLS_AGAIN) { watch(p, st_vmtls_want(p->stream->tls)); return; }
		if (n <= 0 || (size_t)n > remaining) { finish(p, ST_VMREADY2_REJECTED); return; }
		if (header) {
			p->header_used += (size_t)n;
			if (p->header_used == sizeof p->header) {
				st_vmwire_header h; size_t used;
				if (st_vmwire2_decode(&h, p->header, sizeof p->header) < 0 || h.kind != ST_VMWIRE_HELLO || h.length != ST_VMHELLO2_SIZE ||
				    st_vmwire2_feed(&p->stream->decoder, p->header, sizeof p->header, &used) != 0 || used != sizeof p->header) {
					finish(p, ST_VMREADY2_REJECTED); return;
				}
			}
		} else {
			p->payload_used += (size_t)n;
			if (p->payload_used == sizeof p->payload) {
				st_vmwire_decoder *d = &p->stream->decoder; size_t used;
				if (st_vmwire2_feed(d, p->payload, sizeof p->payload, &used) != 1 || used != sizeof p->payload ||
				    st_vmhello2_receive(&p->hello, &d->header, d->payload, d->header.length) < 0) {
					finish(p, ST_VMREADY2_REJECTED); return;
				}
				if (st_vmhello2_ready(&p->hello)) { finish(p, ST_VMREADY2_READY); return; }
				p->header_used = p->payload_used = 0;
				if (prepare(p) < 0) { finish(p, ST_VMREADY2_REJECTED); return; }
			}
		}
	}
}

static void ready(st_loop *loop, int fd, uint32_t events, void *ud)
{
	(void)loop; (void)fd; (void)events; step(ud);
}
static void expired(st_loop *loop, void *ud)
{
	(void)loop; st_vmready2_pending *p = ud; p->timer = 0; step(p);
}

st_vmready2_pending *st_vmready2_start(st_loop *loop, st_vmtls *tls, bool server,
	const st_vmhello_binding *binding, const st_vmhello2_contract *contract, st_vmready2_done done, void *ud)
{
	int fd = tls ? st_vmtls_authenticated_fd(tls) : -1;
	if (!loop || !done || !binding || !contract || fd < 0 || st_vmtls_protocol(tls) != 2 || st_vmtls_role(tls) != (int)server) {
		st_vmtls_free(tls); st_seterr("vmwire: invalid authenticated v2 hello configuration"); return NULL;
	}
	st_vmready2_pending *p = st_xcalloc(1, sizeof *p);
	p->loop = loop; p->fd = fd; p->done = done; p->ud = ud;
	p->stream = st_xcalloc(1, sizeof *p->stream); p->stream->tls = tls;
	stream_owner *o = st_xcalloc(1, sizeof *o);
	o->stream = p->stream; o->tls = tls; o->binding = *binding; o->server = server;
	p->stream->owner_private = o; p->stream->next_sequence = server ? 2 : 3;
	uint8_t nonce[32];
	if (st_random_bytes(nonce, sizeof nonce) < 0 ||
	    (server ? st_vmhello2_server(&p->hello, binding, contract, nonce) : st_vmhello2_client(&p->hello, binding, contract, nonce)) < 0 || prepare(p) < 0) {
		st_vmready2_pending_free(p); return NULL;
	}
	p->deadline = st_mono_ns() + 5000000000LL;
	if (st_loop_add_fd(loop, fd, p->tx_n ? ST_EV_WRITE : ST_EV_READ, ready, p) < 0) {
		st_vmready2_pending_free(p); return NULL;
	}
	p->watched = true;
	p->timer = st_loop_timer(loop, p->deadline - st_mono_ns(), expired, p);
	return p;
}

void st_vmready2_cancel(st_vmready2_pending *p)
{
	if (!p || p->finished) return;
	detach(p); p->finished = true; st_vmhello2_abort(&p->hello);
	st_vmready2_stream_free(p->stream); p->stream = NULL;
}
void st_vmready2_pending_free(st_vmready2_pending *p) { st_vmready2_cancel(p); free(p); }
