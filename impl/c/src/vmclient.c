/* vmclient.c - synchronous host client to a guest sandbox broker. Mirrors
 * Go internal/vmclient: each op drives the async v2 stack through the
 * per-connection loop until its callback resolves the operation. A Conn
 * owns one serialized session: non-channel admits (create/diff/destroy)
 * reuse it; an exec consumes it for the channel data phase. */
#define _DARWIN_C_SOURCE
#include <stdlib.h>
#include <string.h>
#include <errno.h>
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
#include "sting/loop.h"
#include "sting/base.h"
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
	st_vmtls *tls = st_vmtls2_new(fd, false, cfg->identity);
	if (!tls) {
		close(fd);
		return NULL;
	}
	st_loop *loop = st_loop_new();
	if (!loop) {
		st_vmtls_free(tls);
		return NULL;
	}
	/* Hello: run the readiness exchange to a READY stream. */
	st_vmhello2_contract contract;
	memset(&contract, 0, sizeof contract);
	ready_job rj = {0};
	st_vmready2_pending *rp =
		st_vmready2_start(loop, tls, false, &cfg->binding, &contract,
				  ready_done, &rj);
	if (!rp || drive(loop) < 0 || rj.calls != 1 ||
	    rj.result != ST_VMREADY2_READY || !rj.stream) {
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
	c->tls = tls;
	c->sess = sess;
	c->ac = ac;
	c->binding = cfg->binding;
	memcpy(c->target, cfg->target, 16);
	c->policy.binding = cfg->binding;
	memcpy(c->policy.target, cfg->target, 16);
	c->policy.allowed = cfg->allowed ? cfg->allowed : ST_VMREQUEST_ALL;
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
		st_vmadmission_client2_pending_free(p);
		return -1;
	}
	st_vmadmission_client2_pending_free(p);
	if (j.result == ST_VMADMISSION2_ACCEPTED && exec_out) {
		/* Exec admitted: relinquish the session for the data phase and
		 * bind the channel-data owner to the admitted agreement key. */
		const st_vmagreement2 *ag = st_vmadmission_client2_agreement(j.client);
		st_vmchannels2 *sess = st_vmadmission_client2_take_session(j.client);
		const st_vmwindows_key *key = ag ? st_vmagreement2_key(ag) : NULL;
		st_vmdata2 *d = sess && key ? st_vmdata2_new(sess, key) : NULL;
		st_vmadmission_client2_free(j.client);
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
	uint8_t copy[4096];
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
			if (event->size > sizeof j->copy)
				j->result = ST_VMDATA2_REJECTED;
			else {
				memcpy(j->copy, event->data, event->size);
				j->event.data = j->copy;
			}
		}
	}
	st_loop_stop(loop);
}

static int d2_op(st_vmclient *c, st_vmdata2_pending *p, d2_job *j)
{
	j->calls = 0;
	j->owner = NULL;
	memset(&j->event, 0, sizeof j->event);
	if (!p)
		return -1;
	if (drive(c->loop) < 0 || j->calls != 1)
		return -1;
	st_vmdata2_pending_free(p);
	if (j->result != ST_VMDATA2_RECEIVED && j->result != ST_VMDATA2_SENT)
		return -1;
	return 0;
}

int st_vmexec_grant(st_vmexec *ex, uint32_t ch, uint32_t bytes)
{
	d2_job j = {0};
	return d2_op(ex->c, st_vmdata2_grant_credit(ex->c->loop, ex->d, ch, bytes, 0, d2_done, &j), &j);
}
int st_vmexec_send_data(st_vmexec *ex, uint32_t ch, const uint8_t *b, size_t n)
{
	d2_job j = {0};
	return d2_op(ex->c, st_vmdata2_send_data(ex->c->loop, ex->d, ch, b, n, 0, d2_done, &j), &j);
}
int st_vmexec_send_end(st_vmexec *ex, uint32_t ch)
{
	d2_job j = {0};
	return d2_op(ex->c, st_vmdata2_send_end(ex->c->loop, ex->d, ch, 0, d2_done, &j), &j);
}
int st_vmexec_send_drained(st_vmexec *ex, uint32_t ch)
{
	d2_job j = {0};
	return d2_op(ex->c, st_vmdata2_send_drained(ex->c->loop, ex->d, ch, 0, d2_done, &j), &j);
}
int st_vmexec_recv(st_vmexec *ex, st_vmdata2_event *event)
{
	d2_job j = {0};
	if (d2_op(ex->c, st_vmdata2_receive(ex->c->loop, ex->d, 0, d2_done, &j), &j) < 0)
		return -1;
	if (event) {
		*event = j.event;
		if (event->size)
			event->data = j.copy;
	}
	return 0;
}

bool st_vmexec_settled(const st_vmexec *ex)
{
	return st_vmdata2_channels_settled(ex->d);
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
	st_vmreply2 *r = st_vmreply2_new(ex->d, ex->agreement, 0);
	if (!r)
		return -1;
	reply_job j = {0};
	st_vmreply2_pending *p =
		st_vmreply2_receive(ex->c->loop, r, 0, reply_done, &j);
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
	bool ended[4] = {0};
	int drained[4] = {0};
	while (!ended[2] || !ended[3]) {
		st_vmdata2_event ev;
		if (st_vmexec_recv(ex, &ev) < 0) {
			st_vmexec_close(ex);
			return -1;
		}
		if (ev.kind == ST_VMWIRE_DATA && ev.size && out)
			st_buf_put(out, ev.data, ev.size);
		if (ev.kind == ST_VMWIRE_END)
			ended[ev.channel] = true;
	}
	for (uint32_t ch = 2; ch <= 3; ch++) {
		if (st_vmexec_send_drained(ex, ch) < 0) {
			st_vmexec_close(ex);
			return -1;
		}
		drained[ch] = 1;
	}
	(void)drained;
	st_vmreply reply;
	if (st_vmexec_reply(ex, &reply) < 0) {
		st_vmexec_close(ex);
		return -1;
	}
	st_vmexec_close(ex);
	return reply.outcome;
}
