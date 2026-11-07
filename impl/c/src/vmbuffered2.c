/* vmbuffered2.c - owned bounded input/output buffers over one serialized
 * v2 data owner (Go ChannelBuffered2; spec/vm-data2.md). */

#include "sting/vmbuffered2.h"
#include "sting/base.h"
#include "vmdata2_private.h"
#include "vmwindows_private.h"
#include <stdlib.h>
#include <string.h>

struct chunk { uint8_t *data; size_t n, off; struct chunk *next; };
struct lane_q { uint64_t limit, total; struct chunk *head, *tail; };

static int q_push(struct lane_q *q, const uint8_t *data, size_t n)
{
	if (!n || q->total + n > q->limit) return -1;
	struct chunk *c = st_xmalloc(sizeof *c);
	c->data = st_xmalloc(n);
	memcpy(c->data, data, n);
	c->n = n; c->off = 0; c->next = NULL;
	if (q->tail) q->tail->next = c; else q->head = c;
	q->tail = c; q->total += n;
	return 0;
}
static size_t q_pop(struct lane_q *q, uint8_t *out, size_t max)
{
	size_t got = 0;
	while (got < max && q->head) {
		struct chunk *c = q->head;
		size_t left = c->n - c->off, take = max - got < left ? max - got : left;
		if (out) memcpy(out + got, c->data + c->off, take);
		got += take; c->off += take; q->total -= take;
		if (c->off == c->n) {
			q->head = c->next; if (!q->head) q->tail = NULL;
			free(c->data); free(c);
		}
	}
	return got;
}
static void q_free(struct lane_q *q)
{
	while (q->head) { struct chunk *c = q->head; q->head = c->next; free(c->data); free(c); }
	q->tail = NULL; q->total = 0;
}
static struct lane_q *lane_find(struct lane_q *q, const uint32_t *ids, size_t count, uint32_t id)
{
	for (size_t i = 0; i < count; i++) if (ids[i] == id) return q + i;
	return NULL;
}

struct st_vmbuffered2 {
	st_vmdata2 *data;
	uint32_t out_ids[ST_VMWINDOWS_MAX_CHANNELS], in_ids[ST_VMWINDOWS_MAX_CHANNELS];
	struct lane_q out[ST_VMWINDOWS_MAX_CHANNELS], in[ST_VMWINDOWS_MAX_CHANNELS];
	size_t out_count, in_count, next;
	bool closed;
};

struct st_vmbuffered2_pending {
	st_vmdata2_pending *inner;
	st_vmbuffered2 *owner;
	st_vmbuffered2_done done;
	void *ud;
	bool finished, progress;
};

static enum st_vmbuffered2_result map_result(enum st_vmdata2_result r)
{
	switch (r) {
	case ST_VMDATA2_SENT: return ST_VMBUFFERED2_DONE;
	case ST_VMDATA2_RECEIVED: return ST_VMBUFFERED2_RECEIVED;
	case ST_VMDATA2_EXPIRED: return ST_VMBUFFERED2_EXPIRED;
	default: return ST_VMBUFFERED2_REJECTED;
	}
}
static void done_wrap(st_loop *loop, enum st_vmdata2_result result, st_vmdata2 *d,
	const st_vmdata2_event *event, void *ud)
{
	st_vmbuffered2_pending *p = ud;
	st_vmbuffered2 *b = p->owner;
	p->finished = true; p->inner = NULL;
	if (result == ST_VMDATA2_RECEIVED && event && event->kind == ST_VMWIRE_DATA) {
		struct lane_q *q = lane_find(b->in, b->in_ids, b->in_count, event->channel);
		if (!q || q_push(q, event->data, event->size) < 0) {
			st_vmbuffered2_close(b);
			p->done(loop, ST_VMBUFFERED2_REJECTED, b, event, p->ud);
			return;
		}
	}
	p->done(loop, map_result(result), result ? b : NULL, event, p->ud);
}
void st_vmbuffered2_cancel(st_vmbuffered2_pending *p)
{
	if (!p || p->finished) return;
	st_vmdata2_cancel(p->inner);
	p->finished = true;
}
void st_vmbuffered2_pending_free(st_vmbuffered2_pending *p)
{
	if (!p) return;
	st_vmbuffered2_cancel(p);
	st_vmdata2_pending_free(p->inner);
	free(p);
}
bool st_vmbuffered2_pending_progress(const st_vmbuffered2_pending *p) { return p && p->progress; }

st_vmbuffered2 *st_vmbuffered2_new(st_vmdata2 *d, const st_vmagreement2 *a)
{
	const st_vmwindows_key *dk = st_vmdata2_key(d), *ak = st_vmagreement2_key(a);
	st_vmwindows *w = st_vmdata2_windows(d);
	if (!d || !a || !dk || !ak || !w ||
	    memcmp(dk, ak, sizeof *dk) || !st_vmagreement2_operation(a)) {
		st_seterr("vmwire: invalid buffered data owner");
		return NULL;
	}
	uint32_t ids[ST_VMWINDOWS_MAX_CHANNELS];
	size_t count = st_vmwindows_channels(w, ids);
	if (!count) { st_seterr("vmwire: invalid buffered data owner"); return NULL; }
	st_vmbuffered2 *b = st_xcalloc(1, sizeof *b);
	b->data = d;
	for (size_t i = 0; i < count; i++) {
		uint8_t dir; uint32_t limit;
		if (!st_vmwindows_lane(w, ids[i], &dir, &limit)) {
			free(b); st_seterr("vmwire: invalid buffered data owner"); return NULL;
		}
		struct lane_q *q;
		if (dir == ST_VMWINDOWS_SEND) {
			b->out_ids[b->out_count] = ids[i];
			q = &b->out[b->out_count++];
		} else if (dir == ST_VMWINDOWS_RECEIVE) {
			b->in_ids[b->in_count] = ids[i];
			q = &b->in[b->in_count++];
		} else { free(b); st_seterr("vmwire: invalid buffered data owner"); return NULL; }
		q->limit = limit;
	}
	return b;
}
void st_vmbuffered2_close(st_vmbuffered2 *b) { if (b) { b->closed = true; st_vmdata2_close(b->data); } }
void st_vmbuffered2_free(st_vmbuffered2 *b)
{
	if (!b) return;
	for (size_t i = 0; i < b->out_count; i++) q_free(&b->out[i]);
	for (size_t i = 0; i < b->in_count; i++) q_free(&b->in[i]);
	st_vmdata2_free(b->data); free(b);
}

int st_vmbuffered2_enqueue(st_vmbuffered2 *b, uint32_t channel, const uint8_t *data, size_t n)
{
	struct lane_q *q;
	if (!b || b->closed || !data || !(q = lane_find(b->out, b->out_ids, b->out_count, channel)) ||
	    q_push(q, data, n) < 0) {
		st_seterr("vmwire: invalid buffered enqueue");
		return -1;
	}
	return 0;
}
uint64_t st_vmbuffered2_queued(const st_vmbuffered2 *b, uint32_t channel)
{
	struct lane_q *q = b ? lane_find((struct lane_q *)b->out, b->out_ids, b->out_count, channel) : NULL;
	return q ? q->total : 0;
}
uint64_t st_vmbuffered2_buffered(const st_vmbuffered2 *b, uint32_t channel)
{
	struct lane_q *q = b ? lane_find((struct lane_q *)b->in, b->in_ids, b->in_count, channel) : NULL;
	return q ? q->total : 0;
}
size_t st_vmbuffered2_read(st_vmbuffered2 *b, uint32_t channel, uint8_t *out, size_t max)
{
	struct lane_q *q;
	if (!b || b->closed || !(q = lane_find(b->in, b->in_ids, b->in_count, channel))) return 0;
	return q_pop(q, out, max);
}
bool st_vmbuffered2_idle(const st_vmbuffered2 *b)
{
	if (!b || b->closed) return true;
	for (size_t i = 0; i < b->out_count; i++) if (b->out[i].total) return false;
	for (size_t i = 0; i < b->in_count; i++) if (b->in[i].total) return false;
	return true;
}

/* One fair send step: next send lane in round-robin order with queued bytes
 * and committed peer credit writes one <=ST_VMWIRE_MAX_DATA frame. With no
 * writable lane it completes a no-frame step; it never blocks for credit. */
st_vmbuffered2_pending *st_vmbuffered2_pump(st_loop *loop, st_vmbuffered2 *b, int64_t deadline,
	st_vmbuffered2_done done, void *ud)
{
	if (!loop || !b || b->closed || !done) { st_seterr("vmwire: invalid buffered pump"); return NULL; }
	for (size_t i = 0; i < b->out_count; i++) {
		size_t at = (b->next + i) % b->out_count;
		struct lane_q *q = &b->out[at];
		struct chunk *head = q->head;
		if (!head) continue;
		uint32_t credit;
		if (!st_vmwindows_send_credit(st_vmdata2_windows(b->data), b->out_ids[at], &credit) ||
		    !credit)
			continue;
		size_t n = credit < ST_VMWIRE_MAX_DATA ? credit : ST_VMWIRE_MAX_DATA;
		if (head->n - head->off < n) n = head->n - head->off;
		uint8_t *frame = st_xmalloc(n);
		n = q_pop(q, frame, n);
		b->next = (at + 1) % b->out_count;
		st_vmbuffered2_pending *p = st_xcalloc(1, sizeof *p);
		p->owner = b; p->done = done; p->ud = ud; p->progress = true;
		p->inner = st_vmdata2_send_data(loop, b->data, b->out_ids[at], frame, n,
			deadline, done_wrap, p);
		free(frame); /* send_data copies the payload into its own tx buffer */
		if (!p->inner) { free(p); st_seterr("vmwire: invalid buffered pump"); return NULL; }
		return p;
	}
	st_vmbuffered2_pending *p = st_xcalloc(1, sizeof *p);
	p->owner = b; p->done = done; p->ud = ud; p->finished = true;
	done(loop, ST_VMBUFFERED2_DONE, b, NULL, ud);
	return p;
}
st_vmbuffered2_pending *st_vmbuffered2_receive(st_loop *loop, st_vmbuffered2 *b, int64_t deadline,
	st_vmbuffered2_done done, void *ud)
{
	if (!loop || !b || b->closed || !done) { st_seterr("vmwire: invalid buffered receive"); return NULL; }
	st_vmbuffered2_pending *p = st_xcalloc(1, sizeof *p);
	p->owner = b; p->done = done; p->ud = ud;
	p->inner = st_vmdata2_receive(loop, b->data, deadline, done_wrap, p);
	if (!p->inner) { free(p); st_seterr("vmwire: invalid buffered receive"); return NULL; }
	return p;
}
st_vmbuffered2_pending *st_vmbuffered2_grant(st_loop *loop, st_vmbuffered2 *b, uint32_t channel,
	uint32_t bytes, int64_t deadline, st_vmbuffered2_done done, void *ud)
{
	if (!loop || !b || b->closed || !done) { st_seterr("vmwire: invalid buffered grant"); return NULL; }
	st_vmbuffered2_pending *p = st_xcalloc(1, sizeof *p);
	p->owner = b; p->done = done; p->ud = ud;
	p->inner = st_vmdata2_grant_credit(loop, b->data, channel, bytes, deadline, done_wrap, p);
	if (!p->inner) { free(p); st_seterr("vmwire: invalid buffered grant"); return NULL; }
	return p;
}
st_vmbuffered2_pending *st_vmbuffered2_end(st_loop *loop, st_vmbuffered2 *b, uint32_t channel,
	int64_t deadline, st_vmbuffered2_done done, void *ud)
{
	if (!loop || !b || b->closed || !done) { st_seterr("vmwire: invalid buffered end"); return NULL; }
	st_vmbuffered2_pending *p = st_xcalloc(1, sizeof *p);
	p->owner = b; p->done = done; p->ud = ud;
	p->inner = st_vmdata2_send_end(loop, b->data, channel, deadline, done_wrap, p);
	if (!p->inner) { free(p); st_seterr("vmwire: invalid buffered end"); return NULL; }
	return p;
}
st_vmbuffered2_pending *st_vmbuffered2_drained(st_loop *loop, st_vmbuffered2 *b, uint32_t channel,
	int64_t deadline, st_vmbuffered2_done done, void *ud)
{
	if (!loop || !b || b->closed || !done) { st_seterr("vmwire: invalid buffered drained"); return NULL; }
	st_vmbuffered2_pending *p = st_xcalloc(1, sizeof *p);
	p->owner = b; p->done = done; p->ud = ud;
	p->inner = st_vmdata2_send_drained(loop, b->data, channel, deadline, done_wrap, p);
	if (!p->inner) { free(p); st_seterr("vmwire: invalid buffered drained"); return NULL; }
	return p;
}
