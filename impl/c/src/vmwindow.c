#include "sting/vmwindow.h"
#include "sting/vmwire.h"
#include "sting/base.h"

#include <stdlib.h>

struct st_vmwindow {
	uint32_t limit, credit, buffered, pending;
	bool ended, failed;
	bool draining, drained;
};
static bool valid(const st_vmwindow *w)
{
	return w && !w->failed && w->limit && w->limit <= ST_VMWINDOW_MAX;
}
static int reject(st_vmwindow *w)
{
	if (w) w->failed = true;
	st_seterr("vmwire: invalid channel receive window"); return -1;
}
st_vmwindow *st_vmwindow_new(uint32_t limit)
{
	if (!limit || limit > ST_VMWINDOW_MAX) { reject(NULL); return NULL; }
	st_vmwindow *w = st_xcalloc(1, sizeof *w); w->limit = limit; return w;
}
void st_vmwindow_free(st_vmwindow *w) { free(w); }
int st_vmwindow_prepare(st_vmwindow *w, uint32_t n)
{
	if (!valid(w) || w->ended || w->pending || !n || n > w->limit-w->credit-w->buffered) return reject(w);
	w->pending = n; return 0;
}
int st_vmwindow_commit(st_vmwindow *w)
{
	if (!valid(w) || !w->pending) return reject(w);
	if (!w->ended) w->credit += w->pending;
	w->pending = 0; return 0;
}
int st_vmwindow_accept(st_vmwindow *w, uint32_t n)
{
	if (!valid(w) || w->ended || !n || n > ST_VMWIRE_MAX_DATA || n > w->credit) return reject(w);
	w->credit -= n; w->buffered += n; return 0;
}
int st_vmwindow_release(st_vmwindow *w, uint32_t n)
{
	if (!valid(w) || !n || n > w->buffered) return reject(w);
	w->buffered -= n; return 0;
}
int st_vmwindow_end(st_vmwindow *w)
{
	if (!valid(w) || w->ended) return reject(w);
	w->ended = true; w->credit = 0; return 0;
}
void st_vmwindow_abort(st_vmwindow *w) { if (w) w->failed = true; }
bool st_vmwindow_settled(const st_vmwindow *w)
{
	return valid(w) && w->ended && !w->pending && !w->buffered;
}
int st_vmwindow_prepare_drained(st_vmwindow *w)
{
	if (!st_vmwindow_settled(w) || w->draining || w->drained) return reject(w);
	w->draining = true; return 0;
}
int st_vmwindow_commit_drained(st_vmwindow *w)
{
	if (!valid(w) || !w->draining) return reject(w);
	w->draining = false; w->drained = true; return 0;
}
bool st_vmwindow_drained_written(const st_vmwindow *w) { return valid(w) && w->drained; }
uint32_t st_vmwindow_room(const st_vmwindow *w)
{
	return valid(w) ? w->limit - w->credit - w->buffered : 0;
}

struct st_vmsendwindow {
	uint32_t limit, credit, pending;
	bool ending, ended, failed;
	bool drained;
};
static bool send_valid(const st_vmsendwindow *w)
{
	return w && !w->failed && w->limit && w->limit <= ST_VMWINDOW_MAX;
}
static int send_reject(st_vmsendwindow *w)
{
	if (w) w->failed = true;
	st_seterr("vmwire: invalid channel send window"); return -1;
}
st_vmsendwindow *st_vmsendwindow_new(uint32_t limit)
{
	if (!limit || limit > ST_VMWINDOW_MAX) { send_reject(NULL); return NULL; }
	st_vmsendwindow *w = st_xcalloc(1, sizeof *w); w->limit = limit; return w;
}
void st_vmsendwindow_free(st_vmsendwindow *w) { free(w); }
int st_vmsendwindow_grant(st_vmsendwindow *w, uint32_t n)
{
	if (!send_valid(w) || w->drained || !n || n > w->limit-w->credit-w->pending) return send_reject(w);
	w->credit += n; return 0;
}
int st_vmsendwindow_prepare(st_vmsendwindow *w, uint32_t n)
{
	if (!send_valid(w) || w->ended || w->ending || w->pending || !n || n > ST_VMWIRE_MAX_DATA || n > w->credit) return send_reject(w);
	w->credit -= n; w->pending = n; return 0;
}
int st_vmsendwindow_end(st_vmsendwindow *w)
{
	if (!send_valid(w) || w->ended || w->ending || w->pending) return send_reject(w);
	w->ending = true; return 0;
}
int st_vmsendwindow_commit(st_vmsendwindow *w)
{
	if (!send_valid(w) || (!w->pending && !w->ending)) return send_reject(w);
	if (w->ending) { w->ending = false; w->ended = true; }
	w->pending = 0; return 0;
}
void st_vmsendwindow_abort(st_vmsendwindow *w) { if (w) w->failed = true; }
bool st_vmsendwindow_end_written(const st_vmsendwindow *w) { return send_valid(w) && w->ended; }
int st_vmsendwindow_accept_drained(st_vmsendwindow *w)
{
	if (!send_valid(w) || !w->ended || w->drained) return send_reject(w);
	w->drained = true; return 0;
}
bool st_vmsendwindow_peer_drained(const st_vmsendwindow *w) { return send_valid(w) && w->drained; }

uint32_t st_vmsendwindow_credit(const st_vmsendwindow *w)
{
	return send_valid(w) ? w->credit : 0;
}
