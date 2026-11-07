#include "sting/vmtls_loop.h"
#include "sting/base.h"

#include <stdlib.h>
#include <unistd.h>

struct st_vmtls_pending {
	st_loop *loop;
	st_vmtls *tls;
	int fd;
	bool watched, finished;
	uint64_t timer;
	st_vmtls_done done;
	void *ud;
};

static void detach(st_vmtls_pending *p)
{
	if (p->watched) {
		st_loop_del_fd(p->loop, p->fd);
		p->watched = false;
	}
	if (p->timer) {
		st_loop_cancel_timer(p->loop, p->timer);
		p->timer = 0;
	}
}

static void finish(st_vmtls_pending *p, enum st_vmtls_result result)
{
	detach(p);
	p->finished = true;
	st_vmtls *tls = p->tls;
	p->tls = NULL;
	if (result != ST_VMTLS_AUTHENTICATED) { st_vmtls_free(tls); tls = NULL; }
	/* The callback may free p or register another owner on the same fd. */
	p->done(p->loop, result, tls, p->ud);
}

static void ready(st_loop *loop, int fd, uint32_t events, void *ud);

static void step(st_vmtls_pending *p)
{
	/* The low-level TLS helper closes fd on rejection. Remove the watch first,
	 * including its generation token, so stale events cannot reach a new owner. */
	if (p->watched) {
		st_loop_del_fd(p->loop, p->fd);
		p->watched = false;
	}
	int result = st_vmtls_handshake(p->tls);
	if (result == 0) { finish(p, ST_VMTLS_AUTHENTICATED); return; }
	if (result != ST_VMTLS_AGAIN) {
		finish(p, st_mono_ns() >= st_vmtls_deadline(p->tls) ? ST_VMTLS_EXPIRED : ST_VMTLS_REJECTED);
		return;
	}
	if (st_loop_add_fd(p->loop, p->fd, st_vmtls_want(p->tls), ready, p) < 0) {
		finish(p, ST_VMTLS_REJECTED);
		return;
	}
	p->watched = true;
}

static void ready(st_loop *loop, int fd, uint32_t events, void *ud)
{
	(void)loop; (void)fd; (void)events;
	step(ud);
}

static void expired(st_loop *loop, void *ud)
{
	(void)loop;
	st_vmtls_pending *p = ud;
	p->timer = 0;
	step(p);
}

static st_vmtls_pending *start(st_loop *loop, int fd, bool server,
	const st_vmtls_identity *identity, st_vmtls_done done, void *ud, bool version2)
{
	if (!loop || !done) {
		close(fd);
		st_seterr("vmwire: TLS loop and completion callback are required");
		return NULL;
	}
	st_vmtls *tls = version2 ? st_vmtls2_new(fd, server, identity) : st_vmtls_new(fd, server, identity);
	if (!tls) return NULL;
	st_vmtls_pending *p = st_xcalloc(1, sizeof *p);
	p->loop = loop; p->tls = tls; p->fd = fd; p->done = done; p->ud = ud;
	/* Start via readiness rather than a deferred task: cancellation can remove
	 * every callback immediately, with no queued pointer into a freed object. */
	if (st_loop_add_fd(loop, fd, ST_EV_READ | ST_EV_WRITE, ready, p) < 0) {
		st_vmtls_pending_free(p);
		return NULL;
	}
	p->watched = true;
	p->timer = st_loop_timer(loop, st_vmtls_deadline(tls) - st_mono_ns(), expired, p);
	return p;
}

st_vmtls_pending *st_vmtls_start(st_loop *loop, int fd, bool server,
	const st_vmtls_identity *identity, st_vmtls_done done, void *ud) { return start(loop, fd, server, identity, done, ud, false); }
st_vmtls_pending *st_vmtls2_start(st_loop *loop, int fd, bool server,
	const st_vmtls_identity *identity, st_vmtls_done done, void *ud) { return start(loop, fd, server, identity, done, ud, true); }

void st_vmtls_cancel(st_vmtls_pending *p)
{
	if (!p || p->finished) return;
	detach(p);
	p->finished = true;
	st_vmtls_free(p->tls);
	p->tls = NULL;
}

void st_vmtls_pending_free(st_vmtls_pending *p)
{
	st_vmtls_cancel(p);
	free(p);
}
