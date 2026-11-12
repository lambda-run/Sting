#include "sting/vmdata2.h"
#include "sting/base.h"
#include "sting/vmwire2.h"
#include "vmadmit_private.h"
#include "vmchannels2_private.h"
#include "vmwindows_private.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DATA2_TIMEOUT_NS 5000000000LL

static int error(void) { st_seterr("vmwire: invalid v2 channel data owner"); return -1; }

struct st_vmdata2 {
	st_vmchannels2 *session;
	st_vmwindows *windows;
	st_vmwindows_key key;
	uint64_t sequence;
	bool busy, failed;
};

struct st_vmdata2_pending {
	st_loop *loop;
	st_vmdata2 *owner;
	st_vmdata2_done done;
	void *ud;
	int fd;
	bool watched, finished, header_done, sending, poll;
	uint64_t timer;
	int64_t deadline;
	uint32_t channel, limit;
	uint8_t kind, commit;
	uint8_t raw[ST_VMWIRE_HEADER];
	size_t raw_used;
	uint8_t *tx;
	size_t tx_size, tx_used;
	uint64_t credit;
};

static bool live(const st_vmdata2 *d)
{
	return d && !d->failed && d->session && !d->session->closed && d->windows;
}

st_vmdata2 *st_vmdata2_new(st_vmchannels2 *s, const st_vmwindows_key *key)
{
	st_vmwindows *windows = NULL;
	if (!s || s->closed || s->claimed || !key || !s->stream || s->stream->decoder.failed ||
	    s->stream->decoder.version != 2 || !s->stream->next_sequence ||
	    s->stream->decoder.sequence.last == UINT64_MAX ||
	    st_vmadmit_claim(s->admission, key, &windows) < 0) {
		error();
		return NULL;
	}
	st_vmdata2 *d = st_xcalloc(1, sizeof *d);
	d->session = s;
	d->windows = windows;
	d->key = *key;
	d->sequence = s->stream->next_sequence;
	s->claimed = true;
	return d;
}

static void fence(st_vmdata2 *d)
{
	if (!d || d->failed) return;
	d->failed = true;
	if (d->session) st_vmchannels2_close(d->session);
}

void st_vmdata2_close(st_vmdata2 *d) { fence(d); }
void st_vmdata2_free(st_vmdata2 *d)
{
	if (!d) return;
	fence(d);
	if (d->session) st_vmchannels2_free(d->session);
	free(d);
}

bool st_vmdata2_locally_ended(const st_vmdata2 *d)
{
	return live(d) && st_vmwindows_locally_ended(d->windows);
}
bool st_vmdata2_channels_settled(const st_vmdata2 *d)
{
	return live(d) && st_vmwindows_channels_settled(d->windows);
}
bool st_vmdata2_recv_room(const st_vmdata2 *d, uint32_t channel, uint32_t *out)
{
	return live(d) && st_vmwindows_recv_room(d->windows, channel, out);
}

static void detach(st_vmdata2_pending *p)
{
	if (p->watched) { st_loop_del_fd(p->loop, p->fd); p->watched = false; }
	if (p->timer) { st_loop_cancel_timer(p->loop, p->timer); p->timer = 0; }
}

static void finish(st_vmdata2_pending *p, enum st_vmdata2_result result,
	const st_vmdata2_event *event)
{
	detach(p);
	st_vmdata2 *d = p->owner;
	if (d && st_mono_ns() >= p->deadline) {
		/* A poll that consumed no bytes idles non-fencing so the caller can
		 * interleave other fds; mid-frame expiry still fences. */
		result = (p->poll && p->raw_used == 0) ?
		    ST_VMDATA2_IDLE : ST_VMDATA2_EXPIRED;
	}
	p->finished = true;
	p->owner = NULL;
	if (d) d->busy = false;
	if (result == ST_VMDATA2_RECEIVED || result == ST_VMDATA2_SENT) {
		p->done(p->loop, result, d, event, p->ud);
	} else if (result == ST_VMDATA2_IDLE) {
		p->done(p->loop, result, d, NULL, p->ud);
	} else {
		st_vmdata2_free(d);
		p->done(p->loop, result, NULL, NULL, p->ud);
	}
}

static void receive_ready(st_loop *, int, uint32_t, void *);
static void receive_expired(st_loop *, void *);
static void send_ready(st_loop *, int, uint32_t, void *);
static void send_expired(st_loop *, void *);

static void watch(st_vmdata2_pending *p, uint32_t events)
{
	st_fd_cb cb = p->sending ? send_ready : receive_ready;
	st_timer_cb expired = p->sending ? send_expired : receive_expired;
	if (st_loop_add_fd(p->loop, p->fd, events, cb, p) < 0) { finish(p, ST_VMDATA2_REJECTED, NULL); return; }
	p->watched = true;
	if (!p->timer) p->timer = st_loop_timer(p->loop, p->deadline-st_mono_ns(), expired, p);
}

static st_vmdata2_pending *begin(st_loop *loop, st_vmdata2 *d, int64_t deadline,
	st_vmdata2_done done, void *ud, bool sending)
{
	int fd = live(d) ? st_vmtls_authenticated_fd(d->session->stream->tls) : -1;
	if (!loop || !done || fd < 0 || deadline < 0 || d->busy || !d->sequence ||
	    d->session->stream->decoder.sequence.last == UINT64_MAX) { error(); return NULL; }
	if (sending && d->sequence == UINT64_MAX) { fence(d); error(); return NULL; }
	/* deadline == 0: DATA2_TIMEOUT fence; deadline > 0: the caller's exact
	 * cap (persistent execs bound far past DATA2_TIMEOUT). */
	int64_t limit = deadline > 0 ? deadline : st_mono_ns()+DATA2_TIMEOUT_NS;
	if (limit <= st_mono_ns()) { error(); return NULL; }
	st_vmdata2_pending *p = st_xcalloc(1, sizeof *p);
	p->loop = loop; p->owner = d; p->done = done; p->ud = ud; p->fd = fd;
	p->deadline = limit; p->sending = sending;
	return p;
}

static bool lane(const st_vmdata2 *d, uint32_t channel, uint8_t want,
	uint8_t *direction, uint32_t *limit)
{
	if (!st_vmwindows_lane(d->windows, channel, direction, limit) || *direction != want)
		return false;
	return true;
}

/* Header policy runs before any payload read/allocation and charges the whole
 * frame against locally granted credit. */
static bool receive_header(st_vmdata2_pending *p, const st_vmwire_header *h)
{
	st_vmdata2 *d = p->owner;
	if (h->request != d->key.request) return false;
	p->channel = h->channel;
	p->kind = h->kind;
	/* Channel-0 control frames belong to the control lane, not a data
	 * lane: a terminal Reply is stashed for the reply exchange, a Signal
	 * is delivered as an event — any other shape is a protocol fault. */
	if (!h->channel)
		return (h->kind == ST_VMWIRE_REPLY && h->length == ST_VMREPLY_SIZE) ||
			(h->kind == ST_VMWIRE2_SIGNAL && h->length == 1);
	uint8_t direction;
	if (!st_vmwindows_lane(d->windows, h->channel, &direction, &p->limit)) return false;
	switch (h->kind) {
	case ST_VMWIRE_DATA: {
		bool dir = direction == ST_VMWINDOWS_RECEIVE && h->length && h->length <= ST_VMWIRE_MAX_DATA;
		bool ok = dir && st_vmwindows_step(d->windows, &d->key, h->channel, ST_VMWINDOWS_ACCEPT_DATA, h->length) == 0;
		return ok;
	}
	case ST_VMWIRE_END:
		return direction == ST_VMWINDOWS_RECEIVE && !h->length &&
			st_vmwindows_step(d->windows, &d->key, h->channel, ST_VMWINDOWS_RECEIVE_END, 0) == 0;
	case ST_VMWIRE2_CREDIT:
		return direction == ST_VMWINDOWS_SEND && h->length == 8 && p->limit;
	case ST_VMWIRE2_DRAINED:
		return direction == ST_VMWINDOWS_SEND && !h->length &&
			st_vmwindows_step(d->windows, &d->key, h->channel, ST_VMWINDOWS_ACCEPT_DRAINED, 0) == 0;
	default:
		return false;
	}
}

static void complete(st_vmdata2_pending *p)
{
	st_vmdata2 *d = p->owner;
	st_vmwire_decoder *dec = &d->session->stream->decoder;
	st_vmdata2_event event = {.kind = dec->header.kind, .channel = dec->header.channel};
	enum st_vmdata2_result result = ST_VMDATA2_RECEIVED;
	if (dec->header.kind == ST_VMWIRE_REPLY) {
		/* Terminal outcome consumed by a lane drain: park the whole frame
		 * on the session for the reply exchange, then wake the pump with a
		 * Reply-kind event so it stops waiting on lanes that will never
		 * settle. The owner stays live; the reply reader owns the close. */
		if (d->session->stashed || dec->header.channel ||
		    dec->header.length != ST_VMREPLY_SIZE) {
			finish(p, ST_VMDATA2_REJECTED, NULL);
			return;
		}
		d->session->stash_header = dec->header;
		memcpy(d->session->stash_payload, dec->payload, ST_VMREPLY_SIZE);
		d->session->stashed = true;
		finish(p, ST_VMDATA2_RECEIVED, &event);
		return;
	}
	if (dec->header.kind == ST_VMWIRE2_SIGNAL) {
		event.signal = dec->payload[0];
	} else if (dec->header.kind == ST_VMWIRE_DATA) {
		event.data = dec->payload; event.size = dec->header.length;
		if (st_vmwindows_step(d->windows, &d->key, event.channel, ST_VMWINDOWS_RELEASE_DATA,
		    (uint32_t)event.size) < 0) result = ST_VMDATA2_REJECTED;
	} else if (dec->header.kind == ST_VMWIRE2_CREDIT) {
		if (st_vmwire2_credit_frame(&event.credit, &dec->header, dec->payload, dec->header.length,
		    d->key.request, event.channel, ST_VMWIRE2_MAX_CREDIT) < 0 ||
		    st_vmwindows_step(d->windows, &d->key, event.channel, ST_VMWINDOWS_GRANT_CREDIT,
		    (uint32_t)event.credit) < 0) result = ST_VMDATA2_REJECTED;
	}
	if (result == ST_VMDATA2_RECEIVED && st_mono_ns() >= p->deadline) result = ST_VMDATA2_EXPIRED;
	finish(p, result, result == ST_VMDATA2_RECEIVED ? &event : NULL);
}

static void receive_step(st_vmdata2_pending *p)
{
	/* TLS errors may close/reuse the fd; detach before entering OpenSSL. */
	if (p->watched) { st_loop_del_fd(p->loop, p->fd); p->watched = false; }
	st_vmdata2 *d = p->owner;
	st_vmtls *tls = d->session->stream->tls;
	st_vmwire_decoder *dec = &d->session->stream->decoder;
	for (;;) {
		if (st_mono_ns() >= p->deadline) { finish(p, ST_VMDATA2_EXPIRED, NULL); return; }
		if (!p->header_done) {
			size_t need = ST_VMWIRE_HEADER-p->raw_used;
			ssize_t n = st_vmtls_read(tls, p->raw+p->raw_used, need);
			if (n == ST_VMTLS_AGAIN) { watch(p, st_vmtls_want(tls)); return; }
			if (n <= 0 || (size_t)n > need) { finish(p, ST_VMDATA2_REJECTED, NULL); return; }
			p->raw_used += (size_t)n;
			/* A poll's bound covers only the idle wait for the first
			 * plaintext byte; once a frame is in flight it converts to the
			 * normal data fence — a mid-frame expiry would tear down a
			 * healthy session under load. */
			if (p->poll)
				p->deadline = st_mono_ns() + DATA2_TIMEOUT_NS;
			if (p->raw_used < ST_VMWIRE_HEADER) continue;
			st_vmwire_header h;
			int dh = st_vmwire2_decode(&h, p->raw, sizeof p->raw);
			int rh = dh < 0 ? -1 : (receive_header(p, &h) ? 0 : -2);
			if (dh < 0 || rh < 0) {
				finish(p, ST_VMDATA2_REJECTED, NULL); return;
			}
			size_t used;
			if (st_vmwire2_feed(dec, p->raw, sizeof p->raw, &used) < 0 ||
			    used != sizeof p->raw || dec->header.length != h.length) {
				finish(p, ST_VMDATA2_REJECTED, NULL); return;
			}
			p->header_done = true;
		}
		size_t remaining = dec->header.length-dec->payload_used;
		if (!remaining) { complete(p); return; }
		uint8_t chunk[4096];
		size_t capacity = remaining < sizeof chunk ? remaining : sizeof chunk;
		ssize_t n = st_vmtls_read(tls, chunk, capacity);
		if (n == ST_VMTLS_AGAIN) { watch(p, st_vmtls_want(tls)); return; }
		if (n <= 0 || (size_t)n > capacity) { finish(p, ST_VMDATA2_REJECTED, NULL); return; }
		size_t used;
		int rc = st_vmwire2_feed(dec, chunk, (size_t)n, &used);
		if (rc < 0 || used != (size_t)n) { finish(p, ST_VMDATA2_REJECTED, NULL); return; }
		if (rc == 1) { complete(p); return; }
	}
}

static void receive_ready(st_loop *loop, int fd, uint32_t events, void *ud)
{
	(void)loop; (void)fd; (void)events; receive_step(ud);
}
static void receive_expired(st_loop *loop, void *ud)
{
	(void)loop; st_vmdata2_pending *p = ud; p->timer = 0; receive_step(p);
}

st_vmdata2_pending *st_vmdata2_receive(st_loop *loop, st_vmdata2 *d, int64_t deadline,
	st_vmdata2_done done, void *ud)
{
	st_vmdata2_pending *p = begin(loop, d, deadline, done, ud, false);
	if (!p) return NULL;
	d->busy = true;
	if (st_loop_add_fd(loop, p->fd, ST_EV_READ, receive_ready, p) < 0) {
		d->busy = false; fence(d); free(p); return NULL;
	}
	p->watched = true;
	/* SSL_read may already hold the next frame's plaintext even when the
	 * kernel fd is not readable. Start asynchronously on the loop, then arm
	 * the absolute deadline only if TLS actually needs readiness. */
	p->timer = st_loop_timer(loop, 0, receive_expired, p);
	return p;
}

/* Poll variant of receive: a deadline hit with no bytes consumed returns the
 * non-fencing ST_VMDATA2_IDLE so a full-duplex driver can interleave sends and
 * local fds. Mid-frame expiry still fences identically to a strict receive. */
st_vmdata2_pending *st_vmdata2_poll(st_loop *loop, st_vmdata2 *d, int64_t deadline,
	st_vmdata2_done done, void *ud)
{
	st_vmdata2_pending *p = st_vmdata2_receive(loop, d, deadline, done, ud);
	if (p) p->poll = true;
	return p;
}

static int prepare_send(st_vmdata2_pending *p, uint8_t kind, uint32_t channel,
	const uint8_t *data, size_t size, uint8_t commit, uint64_t credit)
{
	st_vmdata2 *d = p->owner;
	st_vmwire_header h = {.kind = kind, .length = (uint32_t)size, .channel = channel,
		.request = d->key.request, .sequence = d->sequence};
	p->tx_size = ST_VMWIRE_HEADER+size;
	p->tx = st_xmalloc(p->tx_size);
	if (st_vmwire2_encode(p->tx, &h) < 0) return -1;
	if (size) memcpy(p->tx+ST_VMWIRE_HEADER, data, size);
	p->kind = kind; p->channel = channel; p->commit = commit; p->credit = credit;
	return 0;
}

static st_vmdata2_pending *arm_send(st_vmdata2_pending *p)
{
	st_vmdata2 *d = p->owner;
	d->busy = true;
	if (st_loop_add_fd(p->loop, p->fd, ST_EV_WRITE, send_ready, p) < 0) {
		d->busy = false; fence(d); free(p->tx); free(p); return NULL;
	}
	p->watched = true;
	p->timer = st_loop_timer(p->loop, p->deadline-st_mono_ns(), send_expired, p);
	return p;
}

static void send_step(st_vmdata2_pending *p)
{
	if (p->watched) { st_loop_del_fd(p->loop, p->fd); p->watched = false; }
	st_vmdata2 *d = p->owner;
	st_vmtls *tls = d->session->stream->tls;
	for (;;) {
		if (st_mono_ns() >= p->deadline) { finish(p, ST_VMDATA2_EXPIRED, NULL); return; }
		if (p->tx_used < p->tx_size) {
			ssize_t n = st_vmtls_write(tls, p->tx+p->tx_used, p->tx_size-p->tx_used);
			if (n == ST_VMTLS_AGAIN) { watch(p, st_vmtls_want(tls)); return; }
			if (n <= 0 || (size_t)n > p->tx_size-p->tx_used) { finish(p, ST_VMDATA2_REJECTED, NULL); return; }
			p->tx_used += (size_t)n;
			if (p->tx_used < p->tx_size) continue;
		}
		d->sequence++;
		d->session->stream->next_sequence++;
		/* Channel-0 control frames (Signal) have no lane — the sequence
		 * commit above is all the accounting they get. */
		if (p->channel && st_vmwindows_step(d->windows, &d->key, p->channel, p->commit, 0) < 0) {
			finish(p, ST_VMDATA2_REJECTED, NULL); return;
		}
		st_vmdata2_event event = {.kind = p->kind, .channel = p->channel, .credit = p->credit};
		finish(p, ST_VMDATA2_SENT, &event); return;
	}
}

static void send_ready(st_loop *loop, int fd, uint32_t events, void *ud)
{
	(void)loop; (void)fd; (void)events; send_step(ud);
}
static void send_expired(st_loop *loop, void *ud)
{
	(void)loop; st_vmdata2_pending *p = ud; p->timer = 0; send_step(p);
}

st_vmdata2_pending *st_vmdata2_send_data(st_loop *loop, st_vmdata2 *d, uint32_t channel,
	const uint8_t *data, size_t size, int64_t deadline, st_vmdata2_done done, void *ud)
{
	st_vmdata2_pending *p = begin(loop, d, deadline, done, ud, true);
	if (!p) return NULL;
	uint8_t direction; uint32_t limit;
	if (!data || !size || size > ST_VMWIRE_MAX_DATA ||
	    !lane(d, channel, ST_VMWINDOWS_SEND, &direction, &limit) ||
	    st_vmwindows_step(d->windows, &d->key, channel, ST_VMWINDOWS_PREPARE_DATA, (uint32_t)size) < 0 ||
	    prepare_send(p, ST_VMWIRE_DATA, channel, data, size, ST_VMWINDOWS_COMMIT_WRITE, 0) < 0) {
		fence(d); free(p->tx); free(p); return NULL;
	}
	return arm_send(p);
}

st_vmdata2_pending *st_vmdata2_grant_credit(st_loop *loop, st_vmdata2 *d, uint32_t channel,
	uint32_t bytes, int64_t deadline, st_vmdata2_done done, void *ud)
{
	st_vmdata2_pending *p = begin(loop, d, deadline, done, ud, true);
	if (!p) return NULL;
	uint8_t direction, payload[8]; uint32_t limit;
	if (!bytes || bytes > ST_VMWINDOW_MAX ||
	    !lane(d, channel, ST_VMWINDOWS_RECEIVE, &direction, &limit) ||
	    st_vmwire2_credit_encode(payload, bytes) < 0 ||
	    st_vmwindows_step(d->windows, &d->key, channel, ST_VMWINDOWS_PREPARE_CREDIT, bytes) < 0 ||
	    prepare_send(p, ST_VMWIRE2_CREDIT, channel, payload, sizeof payload,
		ST_VMWINDOWS_COMMIT_CREDIT, bytes) < 0) {
		fence(d); free(p->tx); free(p); return NULL;
	}
	return arm_send(p);
}

st_vmdata2_pending *st_vmdata2_send_end(st_loop *loop, st_vmdata2 *d, uint32_t channel,
	int64_t deadline, st_vmdata2_done done, void *ud)
{
	st_vmdata2_pending *p = begin(loop, d, deadline, done, ud, true);
	if (!p) return NULL;
	uint8_t direction; uint32_t limit;
	if (!lane(d, channel, ST_VMWINDOWS_SEND, &direction, &limit) ||
	    st_vmwindows_step(d->windows, &d->key, channel, ST_VMWINDOWS_PREPARE_END, 0) < 0 ||
	    prepare_send(p, ST_VMWIRE_END, channel, NULL, 0, ST_VMWINDOWS_COMMIT_WRITE, 0) < 0) {
		fence(d); free(p->tx); free(p); return NULL;
	}
	return arm_send(p);
}

st_vmdata2_pending *st_vmdata2_send_drained(st_loop *loop, st_vmdata2 *d, uint32_t channel,
	int64_t deadline, st_vmdata2_done done, void *ud)
{
	st_vmdata2_pending *p = begin(loop, d, deadline, done, ud, true);
	if (!p) return NULL;
	uint8_t direction; uint32_t limit;
	if (!lane(d, channel, ST_VMWINDOWS_RECEIVE, &direction, &limit) ||
	    st_vmwindows_step(d->windows, &d->key, channel, ST_VMWINDOWS_PREPARE_DRAINED, 0) < 0 ||
	    prepare_send(p, ST_VMWIRE2_DRAINED, channel, NULL, 0, ST_VMWINDOWS_COMMIT_DRAINED, 0) < 0) {
		fence(d); free(p->tx); free(p); return NULL;
	}
	return arm_send(p);
}

/* One channel-0 Signal frame carrying a guest signal number: the only
 * reach into an in-flight exec, since dispatch serializes the broker's
 * ops. No lane or window step — the sequence commit alone accounts it. */
st_vmdata2_pending *st_vmdata2_signal(st_loop *loop, st_vmdata2 *d, uint8_t sig,
	int64_t deadline, st_vmdata2_done done, void *ud)
{
	st_vmdata2_pending *p = begin(loop, d, deadline, done, ud, true);
	if (!p) return NULL;
	if (!sig || prepare_send(p, ST_VMWIRE2_SIGNAL, 0, &sig, 1, 0, 0) < 0) {
		fence(d); free(p->tx); free(p); return NULL;
	}
	return arm_send(p);
}

void st_vmdata2_cancel(st_vmdata2_pending *p)
{
	if (!p || p->finished) return;
	detach(p);
	p->finished = true;
	st_vmdata2 *d = p->owner;
	p->owner = NULL;
	if (d) { d->busy = false; st_vmdata2_free(d); }
}
void st_vmdata2_pending_free(st_vmdata2_pending *p)
{
	if (!p) return;
	st_vmdata2_cancel(p);
	free(p->tx);
	free(p);
}

st_vmwindows *st_vmdata2_windows(const st_vmdata2 *d) { return d ? d->windows : NULL; }
const st_vmwindows_key *st_vmdata2_key(const st_vmdata2 *d) { return d ? &d->key : NULL; }
st_vmready2_stream *st_vmdata2_stream(const st_vmdata2 *d) { return d ? d->session->stream : NULL; }
st_vmchannels2 *st_vmdata2_session(const st_vmdata2 *d) { return d ? d->session : NULL; }
uint64_t *st_vmdata2_sequence(st_vmdata2 *d) { return d ? &d->sequence : NULL; }
