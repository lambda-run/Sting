/* vmreply2.c - bounded v2 completion-reply send (Go ReplyServer2). */

#include "sting/vmreply2.h"
#include "sting/vmwire2.h"
#include "sting/base.h"
#include "vmchannels2_private.h"
#include "vmdata2_private.h"
#include "sting/vmagreement2.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static int bad(void) { st_seterr("vmwire: invalid v2 reply send"); return -1; }

struct st_vmreply2 {
	st_vmdata2 *data;
	st_vmchannels2 *session;
	st_vmwindows_key key;
	uint8_t operation;
	int64_t expires;
	bool sent, completed;
};
struct st_vmreply2_pending {
	st_loop *loop;
	st_vmreply2 *owner;
	st_vmreply2_done done;
	void *ud;
	int fd;
	bool watched, finished;
	uint64_t timer;
	int64_t deadline;
	uint8_t tx[ST_VMWIRE_HEADER + ST_VMREPLY_SIZE];
	size_t used;
	uint64_t sequence;
	bool receiving;
	uint8_t raw[ST_VMWIRE_HEADER];
	size_t raw_used, payload_used;
	uint8_t payload[ST_VMREPLY_SIZE];
	st_vmreply reply;
	void (*receive_done)(st_loop *, enum st_vmreply2_result, st_vmreply2 *,
		const st_vmreply *, void *);
};

static bool live(const st_vmreply2 *r)
{
	return r && (r->data || (r->session && !r->session->closed));
}
st_vmreply2 *st_vmreply2_new(st_vmdata2 *d, const st_vmagreement2 *a, int64_t expires)
{
	const st_vmwindows_key *ak = st_vmagreement2_key(a), *dk = st_vmdata2_key(d);
	if (!d || !a || !ak || !dk || memcmp(ak, dk, sizeof *dk) ||
	    st_vmagreement2_operation(a) != ST_VMREQUEST_EXEC ||
	    !st_vmdata2_channels_settled(d) || (expires && st_mono_ns() >= expires)) {
		fprintf(stderr, "DBGreply2 d=%d a=%d ak=%d dk=%d keyeq=%d op=%d settled=%d\n",
			d != NULL, a != NULL, ak != NULL, dk != NULL,
			ak && dk ? memcmp(ak, dk, sizeof *dk) : -99,
			a ? st_vmagreement2_operation(a) : -1,
			d ? st_vmdata2_channels_settled(d) : -1);
		bad(); return NULL;
	}
	st_vmreply2 *r = st_xcalloc(1, sizeof *r);
	r->data = d; r->key = *dk; r->operation = ST_VMREQUEST_EXEC; r->expires = expires;
	return r;
}
st_vmreply2 *st_vmreply2_new_session(st_vmchannels2 *s, const st_vmagreement2 *a, int64_t expires)
{
	const st_vmwindows_key *ak = st_vmagreement2_key(a);
	uint8_t op = st_vmagreement2_operation(a);
	if (!s || s->closed || !a || !ak || !op || op == ST_VMREQUEST_EXEC ||
	    op > ST_VMREQUEST_DIFF || (expires && st_mono_ns() >= expires)) {
		bad(); return NULL;
	}
	st_vmreply2 *r = st_xcalloc(1, sizeof *r);
	r->session = s; r->key = *ak; r->operation = op; r->expires = expires;
	return r;
}
void st_vmreply2_close(st_vmreply2 *r)
{
	if (!r) return;
	if (r->data) st_vmdata2_close(r->data);
	if (r->session) st_vmchannels2_close(r->session);
}
void st_vmreply2_free(st_vmreply2 *r)
{
	if (!r) return;
	if (r->data) st_vmdata2_free(r->data);
	if (r->session) st_vmchannels2_free(r->session);
	free(r);
}
st_vmchannels2 *st_vmreply2_take_session(st_vmreply2 *r)
{
	if (!r || !(r->sent || r->completed) || r->data || !r->session || r->session->closed) { bad(); return NULL; }
	st_vmchannels2 *s = r->session;
	r->session = NULL;
	s->claimed = false;
	return s;
}
static void detach(st_vmreply2_pending *p)
{
	if (p->watched) { st_loop_del_fd(p->loop, p->fd); p->watched = false; }
	if (p->timer) { st_loop_cancel_timer(p->loop, p->timer); p->timer = 0; }
}
static void finish(st_vmreply2_pending *p, enum st_vmreply2_result result)
{
	detach(p);
	if (st_mono_ns() >= p->deadline) result = ST_VMREPLY2_EXPIRED;
	st_vmreply2 *r = p->owner;
	if (result == ST_VMREPLY2_SENT) {
		if (r->data) *st_vmdata2_sequence(r->data) = p->sequence + 1;
		else r->session->stream->next_sequence = p->sequence + 1;
		r->sent = true;
	} else {
		st_vmreply2_close(r);
	}
	p->owner = NULL; p->finished = true;
	if (p->receiving) p->receive_done(p->loop, result, r, NULL, p->ud);
	else p->done(p->loop, result, r, p->ud);
}
static void ready(st_loop *, int, uint32_t, void *);
static void expired(st_loop *, void *);
static void receive_step(st_vmreply2_pending *p);
static void watch(st_vmreply2_pending *p)
{
	if (st_loop_add_fd(p->loop, p->fd, st_vmtls_want(p->owner->data ?
		st_vmdata2_stream(p->owner->data)->tls : p->owner->session->stream->tls), ready, p) < 0) {
		finish(p, ST_VMREPLY2_REJECTED); return;
	}
	p->watched = true;
	if (!p->timer) p->timer = st_loop_timer(p->loop, p->deadline - st_mono_ns(), expired, p);
}
static void step(st_vmreply2_pending *p)
{
	if (p->receiving) { receive_step(p); return; }
	if (p->watched) { st_loop_del_fd(p->loop, p->fd); p->watched = false; }
	st_vmtls *tls = p->owner->data ? st_vmdata2_stream(p->owner->data)->tls : p->owner->session->stream->tls;
	for (;;) {
		if (st_mono_ns() >= p->deadline) { finish(p, ST_VMREPLY2_EXPIRED); return; }
		ssize_t n = st_vmtls_write(tls, p->tx + p->used, sizeof p->tx - p->used);
		if (n == ST_VMTLS_AGAIN) { watch(p); return; }
		if (n <= 0 || (size_t)n > sizeof p->tx - p->used) { finish(p, ST_VMREPLY2_REJECTED); return; }
		p->used += (size_t)n;
		if (p->used == sizeof p->tx) { finish(p, ST_VMREPLY2_SENT); return; }
	}
}
static void ready(st_loop *l, int fd, uint32_t ev, void *ud) { (void)l; (void)fd; (void)ev; step(ud); }
static void expired(st_loop *l, void *ud) { (void)l; st_vmreply2_pending *p = ud; p->timer = 0; step(p); }

st_vmreply2_pending *st_vmreply2_send(st_loop *loop, st_vmreply2 *r, const st_vmreply *reply,
	int64_t deadline, st_vmreply2_done done, void *ud)
{
	st_vmtls *tls = r && r->data ? st_vmdata2_stream(r->data)->tls :
		r && r->session ? r->session->stream->tls : NULL;
	int fd = tls ? st_vmtls_authenticated_fd(tls) : -1;
	uint64_t *seq = r ? (r->data ? st_vmdata2_sequence(r->data) : &r->session->stream->next_sequence) : NULL;
	if (!loop || !live(r) || r->sent || !done || fd < 0 || deadline < 0 ||
	    reply->phase != ST_VMREPLY_COMPLETED ||
	    memcmp(&reply->binding, &r->key.binding, sizeof r->key.binding) ||
	    memcmp(reply->target, r->key.target, 16) || reply->operation != r->operation) {
		bad(); return NULL;
	}
	st_vmreply2_pending *p = st_xcalloc(1, sizeof *p);
	p->loop = loop; p->owner = r; p->done = done; p->ud = ud; p->fd = fd;
	p->deadline = st_mono_ns() + 5000000000LL;
	if (r->expires && r->expires < p->deadline) p->deadline = r->expires;
	if (deadline && deadline < p->deadline) p->deadline = deadline;
	p->sequence = *seq;
	uint8_t payload[ST_VMREPLY_SIZE];
	if (st_vmreply_encode(payload, reply) < 0 ||
	    st_vmreply_header(&(st_vmwire_header){.kind = ST_VMWIRE_REPLY, .length = ST_VMREPLY_SIZE,
		.request = r->key.request, .sequence = p->sequence}) < 0) {
		free(p); bad(); return NULL;
	}
	st_vmwire_header h = {.kind = ST_VMWIRE_REPLY, .length = ST_VMREPLY_SIZE,
		.request = r->key.request, .sequence = p->sequence};
	if (st_vmwire2_encode(p->tx, &h) < 0) { free(p); bad(); return NULL; }
	memcpy(p->tx + ST_VMWIRE_HEADER, payload, sizeof payload);
	if (st_loop_add_fd(loop, fd, ST_EV_WRITE, ready, p) < 0) { free(p); bad(); return NULL; }
	p->watched = true; p->timer = st_loop_timer(loop, 0, expired, p);
	return p;
}
static void receive_step(st_vmreply2_pending *p)
{
	if (p->watched) { st_loop_del_fd(p->loop, p->fd); p->watched = false; }
	st_vmtls *tls = p->owner->data ? st_vmdata2_stream(p->owner->data)->tls : p->owner->session->stream->tls;
	for (;;) {
		if (st_mono_ns() >= p->deadline) { finish(p, ST_VMREPLY2_EXPIRED); return; }
		bool header = p->raw_used < ST_VMWIRE_HEADER;
		uint8_t *dst = header ? p->raw + p->raw_used : p->payload + p->payload_used;
		size_t need = header ? ST_VMWIRE_HEADER - p->raw_used : ST_VMREPLY_SIZE - p->payload_used;
		ssize_t n = st_vmtls_read(tls, dst, need);
		if (n == ST_VMTLS_AGAIN) {
			if (st_loop_add_fd(p->loop, p->fd, st_vmtls_want(tls), ready, p) < 0) { finish(p, ST_VMREPLY2_REJECTED); return; }
			p->watched = true;
			if (!p->timer) p->timer = st_loop_timer(p->loop, p->deadline - st_mono_ns(), expired, p);
			return;
		}
		if (n <= 0 || (size_t)n > need) { finish(p, ST_VMREPLY2_REJECTED); return; }
		if (header) {
			p->raw_used += (size_t)n;
			if (p->raw_used < ST_VMWIRE_HEADER) continue;
			st_vmwire_header h;
			if (st_vmwire2_decode(&h, p->raw, sizeof p->raw) < 0 ||
			    h.kind != ST_VMWIRE_REPLY || h.length != ST_VMREPLY_SIZE ||
			    h.request != p->owner->key.request) { finish(p, ST_VMREPLY2_REJECTED); return; }
		} else {
			p->payload_used += (size_t)n;
			if (p->payload_used < ST_VMREPLY_SIZE) continue;
			st_vmreply_expectation expect = {.binding = p->owner->key.binding,
				.request = p->owner->key.request, .operation = p->owner->operation,
				.max_files = ST_VMREPLY_MAX_FILES, .max_bytes = INT64_MAX};
			memcpy(expect.target, p->owner->key.target, 16);
			st_vmwire_header rh;
			int fr = st_vmwire2_decode(&rh, p->raw, sizeof p->raw) < 0 ? -1 :
				st_vmreply_frame(&p->reply, &rh, p->payload, sizeof p->payload, &expect);
			if (fr < 0 || p->reply.phase != ST_VMREPLY_COMPLETED) { finish(p, ST_VMREPLY2_REJECTED); return; }
			p->owner->completed = true;
			st_vmreply2 *r = p->owner;
			detach(p);
			if (st_mono_ns() >= p->deadline) { st_vmreply2_close(r); p->finished = true;
				p->receive_done(p->loop, ST_VMREPLY2_EXPIRED, r, NULL, p->ud); return; }
			p->finished = true;
			p->receive_done(p->loop, ST_VMREPLY2_RECEIVED, r, &p->reply, p->ud);
			return;
		}
	}
}
st_vmreply2_pending *st_vmreply2_receive(st_loop *loop, st_vmreply2 *r,
	int64_t deadline, void (*done)(st_loop *, enum st_vmreply2_result, st_vmreply2 *,
	const st_vmreply *, void *), void *ud)
{
	st_vmtls *tls = r && r->data ? st_vmdata2_stream(r->data)->tls :
		r && r->session ? r->session->stream->tls : NULL;
	int fd = tls ? st_vmtls_authenticated_fd(tls) : -1;
	if (!loop || !live(r) || r->completed || !done || fd < 0 || deadline < 0) {
		bad(); return NULL;
	}
	st_vmreply2_pending *p = st_xcalloc(1, sizeof *p);
	p->loop = loop; p->owner = r; p->receive_done = done; p->ud = ud; p->fd = fd;
	p->receiving = true;
	p->deadline = st_mono_ns() + 5000000000LL;
	if (r->expires && r->expires < p->deadline) p->deadline = r->expires;
	if (deadline && deadline < p->deadline) p->deadline = deadline;
	if (st_loop_add_fd(loop, fd, ST_EV_READ, ready, p) < 0) { free(p); bad(); return NULL; }
	p->watched = true; p->timer = st_loop_timer(loop, 0, expired, p);
	return p;
}
void st_vmreply2_cancel(st_vmreply2_pending *p)
{
	if (!p || p->finished) return;
	detach(p); p->finished = true;
	st_vmreply2_close(p->owner); p->owner = NULL;
}
void st_vmreply2_pending_free(st_vmreply2_pending *p)
{
	if (!p) return;
	st_vmreply2_cancel(p); free(p);
}
