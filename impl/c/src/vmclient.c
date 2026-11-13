/* vmclient.c - synchronous host client to a guest sandbox broker. Mirrors
 * Go internal/vmclient: each op drives the async v2 stack through the
 * per-connection loop until its callback resolves the operation. A Conn
 * owns one serialized session: non-channel admits (create/diff/destroy)
 * reuse it; an exec consumes it for the channel data phase. */
#define _DARWIN_C_SOURCE
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/un.h>
#include "sting/vmclient.h"
#include "sting/vmadmission2.h"
#include "sting/vmdata2.h"
#include "sting/vmreply2.h"
#include "sting/vmready2.h"
#include "sting/vmhello2.h"
#include "sting/vmtls_loop.h"
#include "sting/http.h"
#include "vmdata2_private.h"
#include "vmwindows_private.h"
#include "sting/loop.h"
#include "sting/base.h"

struct st_vmclient {
	st_loop *loop;
	st_vmtls *tls;
	st_vmchannels2 *sess;
	st_vmadmission_client2 *ac;
	st_vmhello_binding binding;
	st_vmrequest_policy policy;
	uint8_t target[16];
	uint8_t key[32]; /* deployment identity from vmclient_key; set at connect */
};

static void vmclient_key(const st_vmclient_config *cfg, uint8_t out[32]);

typedef struct st_vmexec_txq st_vmexec_txq;

struct st_vmexec {
	st_vmclient *c;
	st_vmdata2 *d;
	const st_vmagreement2 *agreement;
	/* The caller's bound on the exec's lifetime — propagated to the
	 * completion reply wait so it isn't capped by the 5s data fence. */
	int64_t deadline;
	/* Retained receive buffer: st_vmexec_recv copies each Data payload here
	 * so the returned event stays valid until the next recv on this exec. */
	uint8_t copy[ST_VMWIRE_MAX_DATA];
	/* Outbox: frames staged by the sendq API flush opportunistically from
	 * the pump, never inside a blocking op — a wedged send can then no
	 * longer starve inbound drains (the full-duplex deadlock). */
	st_vmexec_txq *tx_head, **tx_tail;
	size_t tx_pending;
};

/* ---- generic loop driver: run until the callback stops it ---- */

static int drive(st_loop *loop)
{
	if (st_loop_run(loop) < 0)
		return -1;
	return 0;
}

/* ---- connect: dial + TLS + v2 hello ---- */

typedef struct {
	enum st_vmtls_result result;
	st_vmtls *tls;
	int calls;
} tls_job;

static void tls_done(st_loop *loop, enum st_vmtls_result result,
		     st_vmtls *tls, void *ud)
{
	tls_job *j = ud;
	j->calls++;
	j->result = result;
	j->tls = tls;
	st_loop_stop(loop);
}

typedef struct {
	st_vmready2_stream *stream;
	enum st_vmready2_result result;
	int calls;
} ready_job;

static void ready_done(st_loop *loop, enum st_vmready2_result result,
		       st_vmready2_stream *stream, void *ud)
{
	ready_job *j = ud;
	j->calls++;
	j->result = result;
	j->stream = stream;
	st_loop_stop(loop);
}

st_vmclient *st_vmclient_connect(const st_vmclient_config *cfg)
{
	if (!cfg || !cfg->sock || !cfg->identity)
		return NULL;
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
		return NULL;
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	struct sockaddr_un un;
	memset(&un, 0, sizeof un);
	un.sun_family = AF_UNIX;
	if (strlen(cfg->sock) >= sizeof un.sun_path) {
		close(fd);
		return NULL;
	}
	strcpy(un.sun_path, cfg->sock);
	if (connect(fd, (struct sockaddr *)&un, sizeof un) < 0) {
		close(fd);
		return NULL;
	}
	st_loop *loop = st_loop_new();
	if (!loop) {
		close(fd);
		return NULL;
	}
	/* Drive the mutual-TLS handshake to an authenticated v2 conn. */
	tls_job tj = {0};
	st_vmtls_pending *tp =
		st_vmtls2_start(loop, fd, false, cfg->identity, tls_done, &tj);
	if (!tp || drive(loop) < 0 || tj.calls != 1 || !tj.tls) {
		st_vmtls_pending_free(tp);
		st_loop_free(loop);
		return NULL;
	}
	st_vmtls_pending_free(tp);
	st_vmtls *tls = tj.tls;
	/* Hello: run the readiness exchange to a READY stream. */
	st_vmhello2_contract contract = {
		.sandbox = { .capabilities = ST_VM_REQUIRED,
			    .memory = 1ULL << 30, .pids = 64 },
		.windows = { .aggregate_bytes = 3ULL * ST_VMWINDOW_MAX,
			    .channel_bytes = ST_VMWINDOW_MAX, .channels = 3 },
	};
	ready_job rj = {0};
	st_vmready2_pending *rp =
		st_vmready2_start(loop, tls, false, &cfg->binding, &contract,
				  ready_done, &rj);
	if (!rp || drive(loop) < 0 || rj.calls != 1 ||
	    rj.result != ST_VMREADY2_READY || !rj.stream) {
		if (rp)
			st_vmready2_pending_free(rp);
		st_loop_free(loop);
		st_vmtls_free(tls);
		return NULL;
	}
	st_vmready2_pending_free(rp);
	st_vmchannels2 *sess = st_vmchannels2_new(rj.stream, &cfg->binding, false);
	if (!sess) {
		st_vmready2_stream_free(rj.stream);
		st_loop_free(loop);
		st_vmtls_free(tls);
		return NULL;
	}
	st_vmadmission_client2 *ac = st_vmadmission_client2_new(sess);
	if (!ac) {
		st_vmchannels2_free(sess);
		st_loop_free(loop);
		st_vmtls_free(tls);
		return NULL;
	}
	st_vmclient *c = calloc(1, sizeof *c);
	if (!c) {
		st_vmadmission_client2_free(ac);
		st_vmchannels2_free(sess);
		st_loop_free(loop);
		st_vmtls_free(tls);
		return NULL;
	}
	c->loop = loop;
	/* The session owns the shared TLS stream (sess->stream->tls == tls): the
	 * admission client frees it on close, so c->tls must stay NULL or
	 * st_vmclient_close would free the same st_vmtls twice. */
	(void)tls;
	/* The admission client owns the session; c->sess is assigned only during
	 * an exec's data phase (after take_session returns it). */
	c->ac = ac;
	(void)sess;
	c->binding = cfg->binding;
	memcpy(c->target, cfg->target, 16);
	c->policy.binding = cfg->binding;
	memcpy(c->policy.target, cfg->target, 16);
	memcpy(c->policy.project, cfg->project, 32);
	memcpy(c->policy.environment, cfg->environment, 32);
	memcpy(c->policy.baseline, cfg->baseline, 32);
	c->policy.allowed = cfg->allowed ? cfg->allowed : ST_VMREQUEST_ALL;
	/* The grant's contract must equal the negotiated sandbox contract the
	 * session admitted — carry it for admission's exact-equality check. */
	c->policy.contract = rj.stream->agreement.sandbox;
	vmclient_key(cfg, c->key);
	return c;
}

const st_vmhello_binding *st_vmclient_binding(const st_vmclient *c)
{
	return &c->binding;
}

void st_vmclient_close(st_vmclient *c)
{
	if (!c)
		return;
	if (c->ac)
		st_vmadmission_client2_free(c->ac);
	if (c->sess)
		st_vmchannels2_free(c->sess);
	if (c->loop)
		st_loop_free(c->loop);
	if (c->tls)
		st_vmtls_free(c->tls);
	free(c);
}

/* ---- admission: send a request, get a decision ---- */

typedef struct {
	enum st_vmadmission2_result result;
	st_vmadmission_client2 *client;
	int calls;
} admit_job;

static void admit_done(st_loop *loop, enum st_vmadmission2_result result,
		       st_vmadmission_client2 *client, void *ud)
{
	admit_job *j = ud;
	j->calls++;
	j->result = result;
	j->client = client;
	st_loop_stop(loop);
}

/* Admit one operation. For a non-exec op lanes may be NULL/0; the session
 * is retained for the next op. For an exec the caller must have provided
 * lanes; on acceptance the session is taken for the data phase and the
 * caller receives *exec_out (else the session stays). */
static int admit(st_vmclient *c, const st_vmrequest *op,
		 const st_vmwindows_channel *lanes, size_t nlanes,
		 st_vmexec **exec_out)
{
	if (!c->ac || !st_vmadmission_client2_live(c->ac)) {
		st_seterr("vmclient: no live session");
		return -1;
	}
	st_vmreceive_grant g = { .policy = c->policy,
		.expires = st_mono_ns() + 10000000000LL };
	admit_job j = {0};
	st_vmadmission_client2_pending *p =
		st_vmadmission_client2_start(c->loop, c->ac, &g, op, lanes, nlanes,
					     0, admit_done, &j);
	c->ac = NULL; /* consumed by the call; returned via j.client */
	if (!p || drive(c->loop) < 0 || j.calls != 1 || !j.client) {
		if (p)
			st_vmadmission_client2_pending_free(p);
		return -1;
	}
	st_vmadmission_client2_pending_free(p);
	if (j.result == ST_VMADMISSION2_ACCEPTED && exec_out) {
		/* Exec admitted: relinquish the session for the data phase and
		 * bind the channel-data owner to the admitted agreement key. */
		const st_vmagreement2 *ag = st_vmadmission_client2_agreement(j.client);
		st_vmchannels2 *sess = st_vmadmission_client2_take_session(j.client);
		/* The session owns the shared TLS stream; the data owner frees it. */
		c->tls = NULL;
		const st_vmwindows_key *key = ag ? st_vmagreement2_key(ag) : NULL;
		st_vmdata2 *d = sess && key ? st_vmdata2_new(sess, key) : NULL;
		/* take_session freed the client shell; its record agreements (including
		 * ag, retained by ex->agreement) transfer to the exec owner. */
		if (!d) {
			if (sess)
				st_vmchannels2_free(sess);
			return -1;
		}
		st_vmexec *ex = calloc(1, sizeof *ex);
		if (!ex) {
			st_vmdata2_free(d);
			return -1;
		}
		ex->d = d;
		ex->agreement = ag;
		ex->c = c;
		/* Bound every channel op by the exec's lifetime, not the 5s data
		 * fence — a wedged send otherwise frees the data phase mid-write. */
		ex->deadline = st_mono_ns() + 3600LL * 1000000000;
		*exec_out = ex;
		return 0;
	}
	/* Non-exec or refused: the client returns for the next op. */
	c->ac = j.client;
	if (j.result == ST_VMADMISSION2_REJECTED || j.result == ST_VMADMISSION2_EXPIRED)
		return -1;
	return j.result == ST_VMADMISSION2_REFUSED ? 1 : 0;
}

/* ---- exec outbox ---- */

struct st_vmexec_txq {
	struct st_vmexec_txq *next;
	uint32_t channel;
	uint8_t prepare;	/* ST_VMWINDOWS_PREPARE_* step, 0 for channel 0 */
	uint32_t prepare_n;
	uint8_t commit;		/* ST_VMWINDOWS_COMMIT_* step, 0 for channel 0 */
	uint8_t seq_done;
	size_t used, size;
	uint8_t buf[];		/* ST_VMWIRE_HEADER + payload */
};

/* Stage one encoded frame behind the outbox: the lane's prepare step runs
 * as the frame becomes the active send (the send window admits only one
 * staged op at a time); the commit step and sequence publish land only
 * after the whole frame reaches the transport (st_vmexec_sendq_flush).
 * The stamped sequence is patched in at first write so queued order always
 * matches wire order — never mix a sendq exec with the synchronous send
 * ops, which would bypass the queue and publish out of order. */
static int txq_stage(st_vmexec *ex, uint8_t kind, uint32_t channel,
	const uint8_t *payload, size_t n, uint8_t prepare, uint32_t pn,
	uint8_t commit)
{
	st_vmdata2 *d = ex->d;
	if (!d || n > ST_VMWIRE_MAX_PAYLOAD)
		return -1;
	st_vmexec_txq *e = st_xmalloc(sizeof *e + ST_VMWIRE_HEADER + n);
	/* Sequence 1 is a nonzero placeholder for header validation; the real
	 * sequence is patched over bytes 24..31 at first write in flush. */
	st_vmwire_header h = {.kind = kind, .length = (uint32_t)n,
		.channel = channel, .request = st_vmdata2_key(d)->request, .sequence = 1};
	if (st_vmwire2_encode(e->buf, &h) < 0 || (n && (memcpy(e->buf + ST_VMWIRE_HEADER,
	    payload, n), 0))) {
		free(e);
		st_vmdata2_free(d);
		ex->d = NULL;
		return -1;
	}
	e->next = NULL;
	e->channel = channel;
	e->prepare = prepare;
	e->prepare_n = pn;
	e->commit = commit;
	e->seq_done = 0;
	e->used = 0;
	e->size = ST_VMWIRE_HEADER + n;
	if (ex->tx_tail)
		*ex->tx_tail = e;
	else
		ex->tx_head = e;
	ex->tx_tail = &e->next;
	ex->tx_pending += e->size;
	return 0;
}

static bool txq_lane(st_vmexec *ex, uint32_t channel, uint8_t want)
{
	uint8_t direction; uint32_t limit;
	return ex->d && st_vmwindows_lane(st_vmdata2_windows(ex->d), channel,
	    &direction, &limit) && direction == want;
}

int st_vmexec_sendq_data(st_vmexec *ex, uint32_t ch, const uint8_t *b, size_t n)
{
	if (!b || !n || n > ST_VMWIRE_MAX_DATA ||
	    !txq_lane(ex, ch, ST_VMWINDOWS_SEND))
		return -1;
	return txq_stage(ex, ST_VMWIRE_DATA, ch, b, n,
		ST_VMWINDOWS_PREPARE_DATA, (uint32_t)n, ST_VMWINDOWS_COMMIT_WRITE);
}

int st_vmexec_sendq_end(st_vmexec *ex, uint32_t ch)
{
	if (!txq_lane(ex, ch, ST_VMWINDOWS_SEND))
		return -1;
	return txq_stage(ex, ST_VMWIRE_END, ch, NULL, 0,
		ST_VMWINDOWS_PREPARE_END, 0, ST_VMWINDOWS_COMMIT_WRITE);
}

int st_vmexec_sendq_drained(st_vmexec *ex, uint32_t ch)
{
	if (!txq_lane(ex, ch, ST_VMWINDOWS_RECEIVE))
		return -1;
	return txq_stage(ex, ST_VMWIRE2_DRAINED, ch, NULL, 0,
		ST_VMWINDOWS_PREPARE_DRAINED, 0, ST_VMWINDOWS_COMMIT_DRAINED);
}

int st_vmexec_sendq_grant(st_vmexec *ex, uint32_t ch, uint32_t bytes)
{
	uint8_t payload[8];
	if (!bytes || bytes > ST_VMWINDOW_MAX ||
	    !txq_lane(ex, ch, ST_VMWINDOWS_RECEIVE) ||
	    st_vmwire2_credit_encode(payload, bytes) < 0)
		return -1;
	return txq_stage(ex, ST_VMWIRE2_CREDIT, ch, payload, sizeof payload,
		ST_VMWINDOWS_PREPARE_CREDIT, bytes, ST_VMWINDOWS_COMMIT_CREDIT);
}

int st_vmexec_sendq_signal(st_vmexec *ex, uint8_t sig)
{
	if (!sig)
		return -1;
	return txq_stage(ex, ST_VMWIRE2_SIGNAL, 0, &sig, 1, 0, 0, 0);
}

/* Write staged frames until the transport stalls: 1 while bytes remain,
 * 0 when the outbox is empty, -1 after the data owner fenced. Never
 * blocks — a full socket leaves the queue for the next pump pass, so
 * inbound drains keep running under full-duplex load. */
int st_vmexec_sendq_flush(st_vmexec *ex)
{
	st_vmdata2 *d = ex->d;
	if (!d)
		return ex->tx_head ? -1 : 0;
	st_vmready2_stream *s = st_vmdata2_stream(d);
	while (ex->tx_head) {
		st_vmexec_txq *e = ex->tx_head;
		if (!e->seq_done) {
			uint32_t pn = e->prepare_n;
			if (e->commit == ST_VMWINDOWS_COMMIT_CREDIT) {
				/* Grantable room is a moving target: accepts
				 * since the stage may have shrunk it, so clamp
				 * to what's free now — a zero grant is
				 * invalid wire, drop it (a later stage
				 * covers the freed bytes). */
				uint32_t room = 0;
				if (!st_vmdata2_recv_room(d, e->channel, &room) ||
				    !room || !(pn = pn < room ? pn : room)) {
					ex->tx_head = e->next;
					ex->tx_pending -= e->size;
					free(e);
					continue;
				}
				st_vmwire2_credit_encode(e->buf + ST_VMWIRE_HEADER, pn);
			}
			/* The lane's prepare step runs as the frame becomes the
			 * active send — the send window admits only one staged
			 * op at a time, so it cannot live at stage time. */
			if (e->prepare && st_vmwindows_step(st_vmdata2_windows(d),
			    st_vmdata2_key(d), e->channel, e->prepare, pn) < 0) {
				st_vmdata2_free(d);
				ex->d = NULL;
				return -1;
			}
			uint64_t seq = *st_vmdata2_sequence(d);
			for (int i = 0; i < 8; i++)
				e->buf[24+i] = (uint8_t)(seq >> (56-8*i));
			e->seq_done = 1;
		}
		ssize_t n = st_vmtls_write(s->tls, e->buf+e->used, e->size-e->used);
		if (n == ST_VMTLS_AGAIN)
			return 1;
		if (n <= 0 || (size_t)n > e->size-e->used) {
			st_vmdata2_free(d);
			ex->d = NULL;
			return -1;
		}
		e->used += (size_t)n;
		if (e->used < e->size)
			return 1;
		(*st_vmdata2_sequence(d))++;
		s->next_sequence++;
		ex->tx_head = e->next;
		ex->tx_pending -= e->size;
		if (e->channel && st_vmwindows_step(st_vmdata2_windows(d),
		    st_vmdata2_key(d), e->channel, e->commit, 0) < 0) {
			free(e);
			st_vmdata2_free(d);
			ex->d = NULL;
			return -1;
		}
		free(e);
	}
	ex->tx_tail = NULL;
	return 0;
}

size_t st_vmexec_sendq_pending(const st_vmexec *ex)
{
	return ex->tx_pending;
}

/* ---- public ops ---- */

st_vmexec *st_vmclient_exec(st_vmclient *c, const st_vmrequest *op,
			    const st_vmwindows_channel *lanes, size_t nlanes)
{
	st_vmexec *ex = NULL;
	if (admit(c, op, lanes, nlanes, &ex) < 0)
		return NULL;
	return ex;
}

/* ---- data2 channel ops (synchronous) ---- */

typedef struct {
	enum st_vmdata2_result result;
	st_vmdata2_event event;
	uint8_t *copy;
	st_vmdata2 *owner;
	int calls;
} d2_job;

static void d2_done(st_loop *loop, enum st_vmdata2_result result,
		    st_vmdata2 *owner, const st_vmdata2_event *event, void *ud)
{
	d2_job *j = ud;
	j->calls++;
	j->result = result;
	j->owner = owner;
	if (event) {
		j->event = *event;
		if (event->data && event->size) {
			if (!j->copy || event->size > ST_VMWIRE_MAX_DATA)
				j->result = ST_VMDATA2_REJECTED;
			else {
				memcpy(j->copy, event->data, event->size);
				j->event.data = j->copy;
			}
		}
	}
	st_loop_stop(loop);
}

static int d2_op(st_vmexec *ex, st_vmdata2_pending *p, d2_job *j)
{
	j->calls = 0;
	j->owner = NULL;
	memset(&j->event, 0, sizeof j->event);
	if (!p)
		return -1;
	if (drive(ex->c->loop) < 0 || j->calls != 1)
		return -1;
	st_vmdata2_pending_free(p);
	if (j->result == ST_VMDATA2_IDLE)
		return 1;
	if (j->result != ST_VMDATA2_RECEIVED && j->result != ST_VMDATA2_SENT) {
		/* finish() frees the data phase on a failed op: ex->d is dangling. */
		if (!j->owner)
			ex->d = NULL;
		return -1;
	}
	return 0;
}

int st_vmexec_grant(st_vmexec *ex, uint32_t ch, uint32_t bytes)
{
	d2_job j = {0};
	return d2_op(ex, st_vmdata2_grant_credit(ex->c->loop, ex->d, ch, bytes, ex->deadline, d2_done, &j), &j);
}
int st_vmexec_send_data(st_vmexec *ex, uint32_t ch, const uint8_t *b, size_t n)
{
	d2_job j = {0};
	return d2_op(ex, st_vmdata2_send_data(ex->c->loop, ex->d, ch, b, n, ex->deadline, d2_done, &j), &j);
}
int st_vmexec_send_end(st_vmexec *ex, uint32_t ch)
{
	d2_job j = {0};
	return d2_op(ex, st_vmdata2_send_end(ex->c->loop, ex->d, ch, ex->deadline, d2_done, &j), &j);
}
int st_vmexec_send_drained(st_vmexec *ex, uint32_t ch)
{
	d2_job j = {0};
	return d2_op(ex, st_vmdata2_send_drained(ex->c->loop, ex->d, ch, ex->deadline, d2_done, &j), &j);
}

int st_vmexec_recv_deadline(st_vmexec *ex, st_vmdata2_event *event, int64_t deadline)
{
	d2_job j = {0};
	j.copy = ex->copy;
	if (deadline)
		ex->deadline = deadline;
	/* Chunked polls, not one blocking op: every pass flushes the outbox,
	 * so a caller parked on a reply can never starve queued sends behind
	 * a full socket. The bound mirrors vmdata2's begin(): zero is the
	 * five-second data fence, positive is the caller's exact cap. */
	int64_t bound = deadline > 0 ? deadline : st_mono_ns() + 5000000000LL;
	for (;;) {
		if (st_vmexec_sendq_flush(ex) < 0)
			return -1;
		int64_t step = st_mono_ns() + 20LL * 1000000;
		if (step > bound)
			step = bound;
		int rc = d2_op(ex, st_vmdata2_poll(ex->c->loop, ex->d, step, d2_done, &j), &j);
		if (rc < 0)
			return -1;
		if (rc == 0) {
			if (event) {
				*event = j.event;
				if (event->size)
					event->data = j.copy;
			}
			return 0;
		}
		if (st_mono_ns() >= bound) {
			/* Expiry fences the owner exactly like a receive op's own
			 * deadline firing. */
			st_vmdata2_free(ex->d);
			ex->d = NULL;
			st_seterr("vmwire: receive deadline exceeded");
			return -1;
		}
	}
}

int st_vmexec_recv(st_vmexec *ex, st_vmdata2_event *event)
{
	return st_vmexec_recv_deadline(ex, event, 0);
}

/* Non-fencing receive for a multiplexed pump: returns 1 on idle (no frame
 * consumed) so the caller can interleave local fds instead of blocking in
 * drive() for a complete frame; 0 on a received frame; -1 on a fenced owner. */
int st_vmexec_poll(st_vmexec *ex, st_vmdata2_event *event)
{
	d2_job j = {0};
	j.copy = ex->copy;
	if (st_vmexec_sendq_flush(ex) < 0)
		return -1;
	if (!ex->deadline)
		ex->deadline = st_mono_ns() + 3600LL * 1000000000;
	int rc = d2_op(ex, st_vmdata2_poll(ex->c->loop, ex->d,
	    st_mono_ns() + 20LL * 1000000, d2_done, &j), &j);
	if (rc < 0)
		return -1;
	if (rc > 0)
		return 1;
	if (event) {
		*event = j.event;
		if (event->size)
			event->data = j.copy;
	}
	return 0;
}

bool st_vmexec_settled(const st_vmexec *ex)
{
	return ex->d && st_vmdata2_channels_settled(ex->d);
}

int st_vmexec_fd(const st_vmexec *ex)
{
	st_vmready2_stream *s = ex->d ? st_vmdata2_stream(ex->d) : NULL;
	return s && s->tls ? st_vmtls_authenticated_fd(s->tls) : -1;
}
bool st_vmexec_recv_room(st_vmexec *ex, uint32_t channel, uint32_t *out)
{
	return ex && st_vmdata2_recv_room(ex->d, channel, out);
}

/* ---- reply receive ---- */

typedef struct {
	enum st_vmreply2_result result;
	st_vmreply reply;
	int calls;
} reply_job;

static void reply_done(st_loop *loop, enum st_vmreply2_result result,
		       st_vmreply2 *owner, const st_vmreply *reply, void *ud)
{
	reply_job *j = ud;
	j->calls++;
	j->result = result;
	if (reply)
		j->reply = *reply;
	(void)owner;
	st_loop_stop(loop);
}

int st_vmexec_reply(st_vmexec *ex, st_vmreply *out)
{
	/* After channel settlement, read the completion reply. */
	if (!ex->d)
		return -1;
	st_vmreply2 *r = st_vmreply2_new(ex->d, ex->agreement, 0);
	if (!r)
		return -1;
	reply_job j = {0};
	st_vmreply2_pending *p =
		st_vmreply2_receive(ex->c->loop, r, ex->deadline, reply_done, &j);
	if (!p || drive(ex->c->loop) < 0 || j.calls != 1) {
		st_vmreply2_pending_free(p);
		st_vmreply2_free(r);
		return -1;
	}
	st_vmreply2_pending_free(p);
	ex->d = NULL; /* consumed */
	if (j.result != ST_VMREPLY2_RECEIVED) {
		st_vmreply2_free(r);
		return -1;
	}
	if (out)
		*out = j.reply;
	st_vmreply2_free(r);
	return 0;
}

/* A non-channel admit plus its operation reply: admit() leaves the
 * admission client holding the session; the reply exchange owns it for the
 * completed reply, then the client re-attaches it so the next serialized
 * op — or the warm pool — reuses the same authenticated session. Only a
 * cleanly completed exchange reaches the re-attach; anything else fences
 * and drops the session like before. */
int st_vmclient_admit(st_vmclient *c, const st_vmrequest *op, st_vmreply *out)
{
	if (admit(c, op, NULL, 0, NULL) < 0)
		return -1;
	if (!c->ac) {
		st_seterr("vmclient: admit left no session for the reply");
		return -1;
	}
	/* st_vmreply2 borrows the last record's agreement for association and
	 * owns the session while the reply is read; detach (not take_session)
	 * keeps the client shell and its ledger — and the agreement — for the
	 * session's return. */
	const st_vmagreement2 *ag = st_vmadmission_client2_agreement(c->ac);
	st_vmchannels2 *sess = st_vmadmission_client2_detach_session(c->ac);
	if (!sess || !ag) {
		if (sess && st_vmadmission_client2_attach_session(c->ac, sess) < 0)
			st_vmchannels2_free(sess);
		return -1;
	}
	st_vmreply2 *r = st_vmreply2_new_session(sess, ag, 0);
	if (!r) {
		if (st_vmadmission_client2_attach_session(c->ac, sess) < 0)
			st_vmchannels2_free(sess);
		return -1;
	}
	reply_job j = {0};
	st_vmreply2_pending *p = st_vmreply2_receive(c->loop, r, 0, reply_done, &j);
	if (!p || drive(c->loop) < 0 || j.calls != 1) {
		st_vmreply2_pending_free(p);
		st_vmreply2_free(r);
		return -1;
	}
	st_vmreply2_pending_free(p);
	if (j.result != ST_VMREPLY2_RECEIVED) {
		/* The reply exchange fences the session on failure; free closes
		 * it, and the client stays session-less. */
		st_vmreply2_free(r);
		return -1;
	}
	sess = st_vmreply2_take_session(r);
	st_vmreply2_free(r);
	if (!sess || st_vmadmission_client2_attach_session(c->ac, sess) < 0) {
		if (sess)
			st_vmchannels2_free(sess);
		st_vmadmission_client2_free(c->ac);
		c->ac = NULL;
		return -1;
	}
	if (out)
		*out = j.reply;
	return 0;
}

void st_vmexec_close(st_vmexec *ex)
{
	if (!ex)
		return;
	while (ex->tx_head) {
		st_vmexec_txq *e = ex->tx_head;
		ex->tx_head = e->next;
		free(e);
	}
	if (ex->d)
		st_vmdata2_free(ex->d);
	free(ex);
}

/* ---- capture: exec + drain stdout ---- */

int st_vmclient_exec_capture(st_vmclient *c, const st_vmrequest *op,
	const st_vmwindows_channel *lanes, size_t nlanes, st_buf *out)
{
	st_vmexec *ex = st_vmclient_exec(c, op, lanes, nlanes);
	if (!ex)
		return -1;
	/* Grant stdout + stderr credit; send stdin End. Staged sends, not sync
	 * ops: a wedged write during the drain loop below must never starve
	 * the inbound lanes the outbox flush keeps moving. */
	if (st_vmexec_sendq_grant(ex, 2, 65536) < 0 || st_vmexec_sendq_grant(ex, 3, 65536) < 0 ||
	    st_vmexec_sendq_end(ex, 1) < 0) {
		st_vmexec_close(ex);
		return -1;
	}
	bool drained[4] = {0};
	/* The exec's bound — long-running captures must outlive the 5s data
	 * fence; also seeds ex->deadline so the completion reply shares it. */
	const int64_t deadline = st_mono_ns() + 3600LL * 1000000000;
	while (!st_vmexec_settled(ex)) {
		st_vmdata2_event ev;
		if (st_vmexec_recv_deadline(ex, &ev, deadline) < 0) {
			st_vmexec_close(ex);
			return -1;
		}
		/* A pre-settlement ReplyFailed arrives off-lane: the reply is
		 * stashed for st_vmexec_reply; stop draining dead lanes. */
		if (ev.kind == ST_VMWIRE_REPLY)
			break;
		if (ev.kind == ST_VMWIRE_DATA && ev.size) {
			if (out)
				st_buf_put(out, ev.data, ev.size);
			/* Releasing buffered bytes frees receive room but never
			 * returns credit: re-grant the freed room so a stream
			 * longer than the initial window keeps flowing. */
			uint32_t room;
			if (st_vmexec_recv_room(ex, ev.channel, &room) && room &&
			    st_vmexec_sendq_grant(ex, ev.channel, room) < 0) {
				st_vmexec_close(ex);
				return -1;
			}
		}
		if (ev.kind == ST_VMWIRE_END && ev.channel < 4 && !drained[ev.channel]) {
			drained[ev.channel] = true;
			if (st_vmexec_sendq_drained(ex, ev.channel) < 0) {
				st_vmexec_close(ex);
				return -1;
			}
		}
	}
	st_vmreply reply;
	if (st_vmexec_reply(ex, &reply) < 0) {
		st_vmexec_close(ex);
		return -1;
	}
	st_vmexec_close(ex);
	return reply.outcome == ST_VMREPLY_SUCCESS && reply.termination == ST_VMREPLY_EXITED
		? reply.exit_code : -1;
}

/* ---- warm session pool ----
 * connect's dial + mutual-TLS + hello + session negotiation is the
 * expensive part of a sandbox op, and a completed non-exec admit leaves
 * the serialized session live. The pool keeps a bounded set of those
 * authenticated conns warm, keyed by the deployment identity they were
 * dialled for, so a redeployed broker never receives a stale session.
 * Checkout is exclusive — one conn serves one serialized op (or one
 * exec's whole data phase) at a time. Mirrors Go vmclient.Pool. */

#define VMCLIENT_POOL_CAP 4
/* Idle bound below the broker's three-second lease handover: a pooled conn
 * still pins its binding's one live lease, and a foreign process's Issue
 * must not wait out the handover for it. */
#define VMCLIENT_POOL_IDLE_NS 1500000000LL
/* A take waits briefly for a checked-out conn's return: under the broker's
 * one-lease-per-binding a concurrent fresh dial would deadlock on the live
 * lease, so same-process checkout serializes through the pool. */
#define VMCLIENT_POOL_WAIT_NS 500000000LL

static struct {
	pthread_mutex_t mu;
	pthread_cond_t wake;
	struct { uint8_t key[32]; st_vmclient *conn; int64_t deadline; }
		idle[VMCLIENT_POOL_CAP];
	int n;
} vmclient_pool = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, {{0}}, 0 };

/* The deployment identity a warm session may serve: the dial socket, the
 * pinned TLS material, the session binding and every deployment-level
 * field a request is charged against. The per-sandbox target instance
 * (target's low half) is deliberately absent — the wire binds the
 * namespace's high half only, and take() rebinds the checkout's own
 * instance policy. Mirrors Go poolKey. */
static void vmclient_key(const st_vmclient_config *cfg, uint8_t out[32])
{
	st_digest_ctx *h = st_digest_new(ST_SHA256);
	if (!h) {
		memset(out, 0, 32);
		return;
	}
	const st_vmtls_identity *id = cfg->identity;
	uint32_t z = 0;
	st_digest_update(h, cfg->sock, strlen(cfg->sock) + 1);
	if (id) {
		st_digest_update(h, id->certificate, id->certificate_n);
		st_digest_update(h, &z, 1);
		st_digest_update(h, id->private_key, id->private_key_n);
		st_digest_update(h, &z, 1);
		st_digest_update(h, id->peer_certificate, id->peer_certificate_n);
		st_digest_update(h, &z, 1);
		st_digest_update(h, id->peer_name, id->peer_name ? strlen(id->peer_name) + 1 : 0);
	}
	st_digest_update(h, &cfg->binding, sizeof cfg->binding);
	st_digest_update(h, cfg->target, 8);
	st_digest_update(h, cfg->project, 32);
	st_digest_update(h, cfg->environment, 32);
	st_digest_update(h, cfg->baseline, 32);
	uint32_t w;
	w = cfg->memory;         st_digest_update(h, &w, 4);
	w = cfg->pids;           st_digest_update(h, &w, 4);
	w = cfg->channel_budget; st_digest_update(h, &w, 4);
	st_digest_update(h, &cfg->allowed, 1);
	st_digest_final(h, out);
	st_digest_free(h);
}

/* Rebind the conn's retained policy at the checkout's config: the pool key
 * guarantees every deployment-level field already matches; what differs is
 * the per-sandbox target instance. The negotiated contract carries over —
 * it is admission-checked against the session's agreement, not a digest. */
static void vmclient_rebind(st_vmclient *c, const st_vmclient_config *cfg)
{
	memcpy(c->target, cfg->target, 16);
	c->policy.binding = cfg->binding;
	memcpy(c->policy.target, cfg->target, 16);
	memcpy(c->policy.project, cfg->project, 32);
	memcpy(c->policy.environment, cfg->environment, 32);
	memcpy(c->policy.baseline, cfg->baseline, 32);
	c->policy.allowed = cfg->allowed ? cfg->allowed : ST_VMREQUEST_ALL;
}

int st_vmclient_healthy(st_vmclient *c)
{
	return c && c->ac && st_vmadmission_client2_live(c->ac);
}

/* Evict entry i — the caller holds the pool mutex; the close runs after
 * unlocking so a conn teardown can never block a waiting take. */
static void pool_reap(int i)
{
	st_vmclient *w = vmclient_pool.idle[i].conn;
	vmclient_pool.idle[i] = vmclient_pool.idle[--vmclient_pool.n];
	pthread_mutex_unlock(&vmclient_pool.mu);
	st_vmclient_close(w);
	pthread_mutex_lock(&vmclient_pool.mu);
}

st_vmclient *st_vmclient_take(const st_vmclient_config *cfg)
{
	if (!cfg)
		return NULL;
	uint8_t key[32];
	vmclient_key(cfg, key);
	int64_t deadline = st_mono_ns() + VMCLIENT_POOL_WAIT_NS;
	pthread_mutex_lock(&vmclient_pool.mu);
	for (;;) {
		st_vmclient *taken = NULL;
		int i = 0;
		while (i < vmclient_pool.n) {
			if (st_mono_ns() >= vmclient_pool.idle[i].deadline ||
			    !st_vmclient_healthy(vmclient_pool.idle[i].conn)) {
				pool_reap(i);
				continue;
			}
			if (!taken && !memcmp(vmclient_pool.idle[i].key, key, 32)) {
				taken = vmclient_pool.idle[i].conn;
				vmclient_pool.idle[i] = vmclient_pool.idle[--vmclient_pool.n];
				continue;
			}
			i++;
		}
		if (taken) {
			pthread_mutex_unlock(&vmclient_pool.mu);
			vmclient_rebind(taken, cfg);
			return taken;
		}
		if (st_mono_ns() >= deadline)
			break;
		struct timespec ts;
		clock_gettime(CLOCK_REALTIME, &ts);
		ts.tv_nsec += 20000000; /* 20ms slices like the Go select loop */
		if (ts.tv_nsec >= 1000000000) {
			ts.tv_sec++;
			ts.tv_nsec -= 1000000000;
		}
		pthread_cond_timedwait(&vmclient_pool.wake, &vmclient_pool.mu, &ts);
	}
	pthread_mutex_unlock(&vmclient_pool.mu);
	return st_vmclient_connect(cfg);
}

void st_vmclient_put(st_vmclient *c)
{
	if (!c)
		return;
	pthread_mutex_lock(&vmclient_pool.mu);
	/* Reap expired/dead entries first so a burst cannot hit the cap on
	 * conns that are already gone. */
	int i = 0;
	while (i < vmclient_pool.n) {
		if (st_mono_ns() >= vmclient_pool.idle[i].deadline ||
		    !st_vmclient_healthy(vmclient_pool.idle[i].conn))
			pool_reap(i);
		else
			i++;
	}
	uint8_t zero[32] = {0};
	if (vmclient_pool.n < VMCLIENT_POOL_CAP && memcmp(c->key, zero, 32) &&
	    st_vmclient_healthy(c)) {
		vmclient_pool.idle[vmclient_pool.n].conn = c;
		memcpy(vmclient_pool.idle[vmclient_pool.n].key, c->key, 32);
		vmclient_pool.idle[vmclient_pool.n].deadline =
			st_mono_ns() + VMCLIENT_POOL_IDLE_NS;
		vmclient_pool.n++;
		pthread_cond_signal(&vmclient_pool.wake);
		pthread_mutex_unlock(&vmclient_pool.mu);
		return;
	}
	pthread_mutex_unlock(&vmclient_pool.mu);
	st_vmclient_close(c);
}
