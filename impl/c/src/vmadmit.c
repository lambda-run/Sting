#include "sting/vmadmit.h"
#include "sting/base.h"
#include "vmadmit_private.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct admitted_plan { st_vmwindows_key key; st_vmwindows *windows; bool claimed; };
struct st_vmadmit {
	st_vmhello_binding binding;
	st_vmhello2_windows budget;
	st_vmadmit_usage usage;
	struct admitted_plan plans[ST_VMWINDOWS_MAX_CHANNELS];
	uint32_t ids[ST_VMWINDOWS_MAX_CHANNELS];
};
static int error(void) { st_seterr("vmwire: invalid or exhausted channel admission"); return -1; }
static bool same_binding(const st_vmhello_binding *a, const st_vmhello_binding *b) { return !memcmp(a, b, sizeof *a); }
static bool nonzero(const uint8_t *p, size_t n)
{
	for (size_t i = 0; i < n; i++) if (p[i]) return true;
	return false;
}
st_vmadmit *st_vmadmit_new(const st_vmhello_binding *binding, const st_vmhello2_windows *budget)
{
	if (!binding || !st_vmhello_binding_valid(binding) || !st_vmhello2_windows_valid(budget)) { error(); return NULL; }
	st_vmadmit *a = st_xcalloc(1, sizeof *a); a->binding = *binding; a->budget = *budget; return a;
}
void st_vmadmit_free(st_vmadmit *a)
{
	if (!a) return;
	for (size_t i = 0; i < a->usage.requests; i++) st_vmwindows_free(a->plans[i].windows);
	free(a);
}
int st_vmadmit_reserve(st_vmadmit *a, const st_vmwindows_key *key, const st_vmwindows_channel *channels, size_t count)
{
	if (!a || a->usage.failed || !key || !channels || !same_binding(&a->binding, &key->binding) || !nonzero(key->target, sizeof key->target) ||
	    !key->request || key->request <= a->usage.last_request || !count || count > (size_t)(a->budget.channels-a->usage.channels)) return error();
	uint64_t bytes = 0;
	for (size_t i = 0; i < count; i++) {
		const st_vmwindows_channel *c = &channels[i];
		if (!c->id || !c->capacity || c->capacity > a->budget.channel_bytes ||
		    (c->direction != ST_VMWINDOWS_RECEIVE && c->direction != ST_VMWINDOWS_SEND) ||
		    c->capacity > a->budget.aggregate_bytes-a->usage.capacity_bytes-bytes) return error();
		for (size_t j = 0; j < a->usage.channels; j++) if (a->ids[j] == c->id) return error();
		for (size_t j = 0; j < i; j++) if (channels[j].id == c->id) return error();
		bytes += c->capacity;
	}
	st_vmwindows *windows = st_vmwindows_new(key, bytes, channels, count);
	if (!windows) return error();
	a->plans[a->usage.requests++] = (struct admitted_plan){*key, windows, false};
	for (size_t i = 0; i < count; i++) a->ids[a->usage.channels++] = channels[i].id;
	a->usage.capacity_bytes += bytes; a->usage.last_request = key->request;
	return 0;
}
int st_vmadmit_claim(st_vmadmit *a, const st_vmwindows_key *key, st_vmwindows **out)
{
	if (out) {
	}
	if (!out || !a || a->usage.failed || !key || !same_binding(&a->binding, &key->binding) ||
	    !nonzero(key->target, sizeof key->target) || !key->request) return error();
	for (size_t i = 0; i < a->usage.requests; i++) {
		const st_vmwindows_key *k = &a->plans[i].key;
		if (k->request != key->request || memcmp(k->target, key->target, sizeof k->target)) continue;
		if (a->plans[i].claimed) return error();
		a->plans[i].claimed = true;
		*out = a->plans[i].windows;
		return 0;
	}
	return error();
}
static st_vmwindows *plan(const st_vmadmit *a, const st_vmwindows_key *key)
{
	if (!a || a->usage.failed || !key || !same_binding(&a->binding, &key->binding)) return NULL;
	for (size_t i = 0; i < a->usage.requests; i++) {
		const st_vmwindows_key *k = &a->plans[i].key;
		if (k->request == key->request && !memcmp(k->target, key->target, sizeof k->target)) return a->plans[i].windows;
	}
	return NULL;
}
void st_vmadmit_abort(st_vmadmit *a)
{
	if (!a) return;
	a->usage.failed = true;
	for (size_t i = 0; i < a->usage.requests; i++) st_vmwindows_abort(a->plans[i].windows);
}
int st_vmadmit_step(st_vmadmit *a, const st_vmwindows_key *key, uint32_t channel, uint8_t action, uint32_t n)
{
	st_vmwindows *w = plan(a, key);
	if (!w || st_vmwindows_step(w, key, channel, action, n) < 0) {
		st_vmadmit_abort(a); return error();
	}
	return 0;
}
int st_vmadmit_get_usage(const st_vmadmit *a, st_vmadmit_usage *out)
{
	if (!a || !out) return error();
	*out = a->usage; return 0;
}
bool st_vmadmit_locally_ended(const st_vmadmit *a, const st_vmwindows_key *key) { return st_vmwindows_locally_ended(plan(a, key)); }
bool st_vmadmit_channels_settled(const st_vmadmit *a, const st_vmwindows_key *key) { return st_vmwindows_channels_settled(plan(a, key)); }
