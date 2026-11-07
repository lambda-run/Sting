#include "sting/vmwindows.h"
#include "sting/base.h"
#include "vmwindows_private.h"

#include <stdlib.h>
#include <string.h>

struct window_slot { uint32_t id, limit; st_vmwindow *receive; st_vmsendwindow *send; };
struct st_vmwindows {
	st_vmwindows_key key;
	uint64_t bytes;
	size_t count;
	struct window_slot slots[ST_VMWINDOWS_MAX_CHANNELS];
	bool failed;
};
static bool valid(const st_vmwindows *w) { return w && !w->failed && w->count; }
static bool key_valid(const st_vmwindows_key *key)
{
	if (!key || !key->request || !st_vmhello_binding_valid(&key->binding)) return false;
	for (size_t i = 0; i < sizeof key->target; i++) if (key->target[i]) return true;
	return false;
}
void st_vmwindows_abort(st_vmwindows *w)
{
	if (!w) return;
	w->failed = true;
	for (size_t i = 0; i < w->count; i++) {
		st_vmwindow_abort(w->slots[i].receive); st_vmsendwindow_abort(w->slots[i].send);
	}
}
static int reject(st_vmwindows *w)
{
	st_vmwindows_abort(w); st_seterr("vmwire: invalid channel window plan"); return -1;
}
void st_vmwindows_free(st_vmwindows *w)
{
	if (!w) return;
	for (size_t i = 0; i < w->count; i++) {
		st_vmwindow_free(w->slots[i].receive); st_vmsendwindow_free(w->slots[i].send);
	}
	free(w);
}
st_vmwindows *st_vmwindows_new(const st_vmwindows_key *key, uint64_t aggregate,
	const st_vmwindows_channel *channels, size_t count)
{
	if (!key_valid(key) || !aggregate || aggregate > ST_VMWINDOWS_MAX_BYTES || !channels ||
	    !count || count > ST_VMWINDOWS_MAX_CHANNELS) { reject(NULL); return NULL; }
	st_vmwindows *w = st_xcalloc(1, sizeof *w); w->key = *key;
	for (size_t i = 0; i < count; i++) {
		const st_vmwindows_channel *c = &channels[i];
		if (!c->id || !c->capacity || c->capacity > ST_VMWINDOW_MAX ||
		    (c->direction != ST_VMWINDOWS_RECEIVE && c->direction != ST_VMWINDOWS_SEND) || c->capacity > aggregate-w->bytes) goto bad;
		for (size_t j = 0; j < w->count; j++) if (w->slots[j].id == c->id) goto bad;
		struct window_slot *slot = &w->slots[w->count]; slot->id = c->id; slot->limit = c->capacity;
		if (c->direction == ST_VMWINDOWS_RECEIVE) slot->receive = st_vmwindow_new(c->capacity);
		else slot->send = st_vmsendwindow_new(c->capacity);
		w->count++; w->bytes += c->capacity;
	}
	return w;
bad:
	st_vmwindows_free(w); reject(NULL); return NULL;
}
int st_vmwindows_step(st_vmwindows *w, const st_vmwindows_key *key, uint32_t channel,
	uint8_t action, uint32_t n)
{
	if (!valid(w) || !key || memcmp(&w->key.binding, &key->binding, sizeof key->binding) ||
	    memcmp(w->key.target, key->target, sizeof key->target) || w->key.request != key->request || !channel) return reject(w);
	bool bytes = action == ST_VMWINDOWS_PREPARE_CREDIT || action == ST_VMWINDOWS_ACCEPT_DATA || action == ST_VMWINDOWS_RELEASE_DATA ||
		action == ST_VMWINDOWS_GRANT_CREDIT || action == ST_VMWINDOWS_PREPARE_DATA;
	if (bytes != (n != 0)) return reject(w);
	for (size_t i = 0; i < w->count; i++) {
		struct window_slot *slot = &w->slots[i]; if (slot->id != channel) continue;
		int rc;
		switch (action) {
		case ST_VMWINDOWS_PREPARE_CREDIT: rc = st_vmwindow_prepare(slot->receive, n); break;
		case ST_VMWINDOWS_COMMIT_CREDIT: rc = st_vmwindow_commit(slot->receive); break;
		case ST_VMWINDOWS_ACCEPT_DATA: rc = st_vmwindow_accept(slot->receive, n); break;
		case ST_VMWINDOWS_RELEASE_DATA: rc = st_vmwindow_release(slot->receive, n); break;
		case ST_VMWINDOWS_RECEIVE_END: rc = st_vmwindow_end(slot->receive); break;
		case ST_VMWINDOWS_GRANT_CREDIT: rc = st_vmsendwindow_grant(slot->send, n); break;
		case ST_VMWINDOWS_PREPARE_DATA: rc = st_vmsendwindow_prepare(slot->send, n); break;
		case ST_VMWINDOWS_PREPARE_END: rc = st_vmsendwindow_end(slot->send); break;
		case ST_VMWINDOWS_COMMIT_WRITE: rc = st_vmsendwindow_commit(slot->send); break;
		case ST_VMWINDOWS_PREPARE_DRAINED: rc = st_vmwindow_prepare_drained(slot->receive); break;
		case ST_VMWINDOWS_COMMIT_DRAINED: rc = st_vmwindow_commit_drained(slot->receive); break;
		case ST_VMWINDOWS_ACCEPT_DRAINED: rc = st_vmsendwindow_accept_drained(slot->send); break;
		default: rc = -1; break;
		}
		if (rc < 0) return reject(w);
		return 0;
	}
	return reject(w);
}
bool st_vmwindows_lane(const st_vmwindows *w, uint32_t channel,
	uint8_t *direction, uint32_t *limit)
{
	if (!valid(w) || !channel || !direction || !limit) return false;
	for (size_t i = 0; i < w->count; i++) {
		const struct window_slot *slot = &w->slots[i];
		if (slot->id != channel) continue;
		if (slot->receive) { *direction = ST_VMWINDOWS_RECEIVE; *limit = slot->limit; return true; }
		if (slot->send) { *direction = ST_VMWINDOWS_SEND; *limit = slot->limit; return true; }
	}
	return false;
}
bool st_vmwindows_locally_ended(const st_vmwindows *w)
{
	if (!valid(w)) return false;
	for (size_t i = 0; i < w->count; i++) {
		const struct window_slot *slot = &w->slots[i];
		if ((slot->receive && !st_vmwindow_settled(slot->receive)) || (slot->send && !st_vmsendwindow_end_written(slot->send))) return false;
	}
	return true;
}
bool st_vmwindows_channels_settled(const st_vmwindows *w)
{
	if (!valid(w)) return false;
	for (size_t i = 0; i < w->count; i++) {
		const struct window_slot *slot = &w->slots[i];
		if ((slot->receive && !st_vmwindow_drained_written(slot->receive)) || (slot->send && !st_vmsendwindow_peer_drained(slot->send))) return false;
	}
	return true;
}

size_t st_vmwindows_channels(const st_vmwindows *w, uint32_t *out)
{
	if (!valid(w) || !out) return 0;
	for (size_t i = 0; i < w->count; i++) out[i] = w->slots[i].id;
	return w->count;
}
bool st_vmwindows_send_credit(const st_vmwindows *w, uint32_t channel, uint32_t *out)
{
	if (!valid(w) || !out) return false;
	for (size_t i = 0; i < w->count; i++) {
		const struct window_slot *slot = &w->slots[i];
		if (slot->id != channel || !slot->send) continue;
		*out = st_vmsendwindow_credit(slot->send);
		return true;
	}
	return false;
}
bool st_vmwindows_recv_room(const st_vmwindows *w, uint32_t channel, uint32_t *out)
{
	if (!valid(w) || !out) return false;
	for (size_t i = 0; i < w->count; i++) {
		const struct window_slot *slot = &w->slots[i];
		if (slot->id != channel || !slot->receive) continue;
		*out = st_vmwindow_room(slot->receive);
		return true;
	}
	return false;
}
