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
#include <sys/socket.h>
#include <sys/un.h>
#include "sting/vmclient.h"
#include "sting/vmadmission2.h"
#include "sting/vmdata2.h"
#include "sting/vmreply2.h"
#include "sting/vmready2.h"
#include "sting/vmhello2.h"
#include "sting/vmtls_loop.h"
#include "vmdata2_private.h"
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
};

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
	if (!c->ac) {
		st_seterr("vmclient: no session (exec consumed it)");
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

/* A forwarded terminal signal (the user's ^C): the broker delivers the
 * guest-numbered byte to the exec's process group and the real reaped
 * status rides the completion reply — no fabricated local status. */
int st_vmexec_signal(st_vmexec *ex, uint8_t sig)
{
	d2_job j = {0};
	return d2_op(ex, st_vmdata2_signal(ex->c->loop, ex->d, sig, ex->deadline, d2_done, &j), &j);
}
int st_vmexec_recv_deadline(st_vmexec *ex, st_vmdata2_event *event, int64_t deadline)
{
	d2_job j = {0};
	j.copy = ex->copy;
	if (deadline)
		ex->deadline = deadline;
	if (d2_op(ex, st_vmdata2_receive(ex->c->loop, ex->d, deadline, d2_done, &j), &j) < 0)
		return -1;
	if (event) {
		*event = j.event;
		if (event->size)
			event->data = j.copy;
	}
	return 0;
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
 * admission client holding the session; take it, run st_vmreply2 for the
 * completed reply, then relinquish the session for any serialized next op. */
int st_vmclient_admit(st_vmclient *c, const st_vmrequest *op, st_vmreply *out)
{
	if (admit(c, op, NULL, 0, NULL) < 0)
		return -1;
	if (!c->ac) {
		st_seterr("vmclient: admit left no session for the reply");
		return -1;
	}
	/* st_vmreply2 wants the admitted agreement for association; take_session
	 * frees the client shell but leaves its records — including the
	 * agreement — owned by the caller. Pass it to the reply owner and free
	 * it ourselves after. */
	const st_vmagreement2 *ag = st_vmadmission_client2_agreement(c->ac);
	st_vmchannels2 *sess = st_vmadmission_client2_take_session(c->ac);
	c->ac = NULL;
	c->sess = NULL;
	/* The session owns the shared TLS stream; freeing it later (directly or
	 * via the reply owner) releases the TLS, so the client must not. */
	c->tls = NULL;
	if (!sess || !ag) {
		if (sess)
			st_vmchannels2_free(sess);
		return -1;
	}
	st_vmreply2 *r = st_vmreply2_new_session(sess, ag, 0);
	if (!r) {
		st_vmchannels2_free(sess);
		st_vmagreement2_free((st_vmagreement2 *)ag);
		return -1;
	}
	reply_job j = {0};
	st_vmreply2_pending *p = st_vmreply2_receive(c->loop, r, 0, reply_done, &j);
	if (!p || drive(c->loop) < 0 || j.calls != 1) {
		st_vmreply2_pending_free(p);
		st_vmreply2_free(r);
		st_vmagreement2_free((st_vmagreement2 *)ag);
		return -1;
	}
	st_vmreply2_pending_free(p);
	st_vmreply2_free(r);
	st_vmagreement2_free((st_vmagreement2 *)ag);
	if (j.result != ST_VMREPLY2_RECEIVED)
		return -1;
	if (out)
		*out = j.reply;
	return 0;
}

void st_vmexec_close(st_vmexec *ex)
{
	if (!ex)
		return;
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
	/* Grant stdout + stderr credit; send stdin End. */
	if (st_vmexec_grant(ex, 2, 65536) < 0 || st_vmexec_grant(ex, 3, 65536) < 0 ||
	    st_vmexec_send_end(ex, 1) < 0) {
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
			    st_vmexec_grant(ex, ev.channel, room) < 0) {
				st_vmexec_close(ex);
				return -1;
			}
		}
		if (ev.kind == ST_VMWIRE_END && ev.channel < 4 && !drained[ev.channel]) {
			drained[ev.channel] = true;
			if (st_vmexec_send_drained(ex, ev.channel) < 0) {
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
