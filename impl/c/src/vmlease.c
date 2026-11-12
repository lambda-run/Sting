/* vmlease.c - broker-side target/content lease ownership (Go LeaseRegistry2). */

#include "sting/vmlease.h"
#include "sting/base.h"
#include <stdlib.h>
#include <string.h>

struct st_vmlease2 {
	st_vmlease_registry2 *registry;
	st_vmhello_binding binding;
	st_vmrequest_policy policy;
	int64_t expires; /* monotonic ns; 0 = no lease TTL */
	bool terminated;
	uint8_t reason;
	st_vmlease2_op *ops;
	size_t op_count, op_cap;
	struct st_vmlease2 *next;
};

struct st_vmlease_registry2 {
	st_vmlease2 *live, *dead;
};

static bool binding_valid(const st_vmhello_binding *b)
{
	if (!b) return false;
	return st_vmhello_binding_valid(b);
}
static bool target_nonzero(const uint8_t target[16])
{
	for (size_t i = 0; i < 16; i++) if (target[i]) return true;
	return false;
}
static bool policy_valid(const st_vmrequest_policy *p)
{
	return p && binding_valid(&p->binding) && target_nonzero(p->target) &&
	       st_vmhello_contract_valid(&p->contract) && !(p->allowed & ~ST_VMREQUEST_ALL);
}
static bool same_binding(const st_vmhello_binding *a, const st_vmhello_binding *b)
{
	return !memcmp(a, b, sizeof *a);
}
static st_vmlease2 **find(st_vmlease2 **head, const st_vmhello_binding *binding)
{
	for (; *head; head = &(*head)->next)
		if (same_binding(&(*head)->binding, binding)) return head;
	return NULL;
}
static bool live(st_vmlease2 *l)
{
	if (!l || l->terminated) return false;
	if (l->expires && st_mono_ns() >= l->expires) {
		l->terminated = true; l->reason = 2;
		/* move to dead list */
		st_vmlease2 **at = find(&l->registry->live, &l->binding);
		if (at) { *at = l->next; l->next = l->registry->dead; l->registry->dead = l; }
		return false;
	}
	return true;
}
static void free_list(st_vmlease2 *l)
{
	while (l) { st_vmlease2 *n = l->next; free(l->ops); free(l); l = n; }
}

st_vmlease_registry2 *st_vmlease_registry2_new(void)
{
	return st_xcalloc(1, sizeof(st_vmlease_registry2));
}
void st_vmlease_registry2_free(st_vmlease_registry2 *r)
{
	if (!r) return;
	free_list(r->live); free_list(r->dead); free(r);
}

st_vmlease2 *st_vmlease2_issue(st_vmlease_registry2 *r, const st_vmrequest_policy *policy,
	int64_t ttl_ns)
{
	if (!r || !policy_valid(policy) || ttl_ns < 0) {
		st_seterr("vmwire: invalid lease issue"); return NULL;
	}
	st_vmlease2 **at = find(&r->live, &policy->binding);
	if (at && live(*at)) { st_seterr("vmwire: binding already leased"); return NULL; }
	/* a terminated entry may sit in dead; the binding key may not re-issue a
	 * different identity while claims remain — replace only dead entries. */
	if (at) { *at = (*at)->next; }
	st_vmlease2 **dat = find(&r->dead, &policy->binding);
	if (dat) { st_vmlease2 *d = *dat; *dat = d->next; free(d->ops); free(d); }
	st_vmlease2 *l = st_xcalloc(1, sizeof *l);
	l->registry = r; l->binding = policy->binding; l->policy = *policy;
	if (ttl_ns) l->expires = st_mono_ns() + ttl_ns;
	l->next = r->live; r->live = l;
	return l;
}
int st_vmlease2_grant(st_vmlease_registry2 *r, const st_vmhello_binding *binding,
	st_vmreceive_grant *out)
{
	if (!r || !binding_valid(binding) || !out) {
		st_seterr("vmwire: invalid lease grant"); return -1;
	}
	st_vmlease2 **at = find(&r->live, binding);
	if (!at || !live(*at)) { st_seterr("vmwire: no live lease for binding"); return -1; }
	out->policy = (*at)->policy; out->expires = (*at)->expires;
	return 0;
}
static int op_index(const st_vmlease2 *l, uint64_t request)
{
	for (size_t i = 0; i < l->op_count; i++) if (l->ops[i].request == request) return (int)i;
	return -1;
}
int st_vmlease2_admitted(st_vmlease2 *l, uint64_t request, uint8_t operation)
{
	if (!live(l) || !request || !operation || operation > ST_VMREQUEST_MANAGE ||
	    op_index(l, request) >= 0) {
		st_seterr("vmwire: invalid lease admission"); return -1;
	}
	if (l->op_count == l->op_cap) {
		size_t cap = l->op_cap ? l->op_cap * 2 : 4;
		st_vmlease2_op *v = realloc(l->ops, cap * sizeof *v);
		if (!v) { st_seterr("vmwire: lease admission allocation"); return -1; }
		l->ops = v; l->op_cap = cap;
	}
	l->ops[l->op_count++] = (st_vmlease2_op){request, operation};
	return 0;
}
int st_vmlease2_settled(st_vmlease2 *l, uint64_t request)
{
	int i;
	if (!l || (i = op_index(l, request)) < 0) {
		st_seterr("vmwire: unknown lease operation"); return -1;
	}
	l->ops[i] = l->ops[--l->op_count];
	return 0;
}
size_t st_vmlease2_outstanding(const st_vmlease2 *l, st_vmlease2_op *out, size_t max)
{
	if (!l) return 0;
	if (out && max) {
		size_t n = l->op_count < max ? l->op_count : max;
		memcpy(out, l->ops, n * sizeof *out);
	}
	return l->op_count;
}
static void terminate(st_vmlease2 *l, uint8_t reason)
{
	if (!l || l->terminated) return;
	l->terminated = true; l->reason = reason;
	st_vmlease2 **at = find(&l->registry->live, &l->binding);
	if (at) { *at = l->next; l->next = l->registry->dead; l->registry->dead = l; }
}
void st_vmlease2_revoke(st_vmlease2 *l) { terminate(l, 1); }
size_t st_vmlease2_disconnect(st_vmlease2 *l, st_vmlease2_op *out, size_t max)
{
	if (!l) return 0;
	terminate(l, 3);
	return st_vmlease2_outstanding(l, out, max);
}
int st_vmlease2_reconcile(st_vmlease_registry2 *r, const st_vmhello_binding *old_binding,
	const st_vmhello_binding *new_binding, const st_vmlease2_op *claims, size_t n)
{
	if (!r || !old_binding || !new_binding || !claims ||
	    same_binding(old_binding, new_binding)) {
		st_seterr("vmwire: invalid lease reconciliation"); return -1;
	}
	st_vmlease2 **oat = find(&r->dead, old_binding);
	st_vmlease2 **nat = find(&r->live, new_binding);
	if (!oat || !nat || !live(*nat)) {
		st_seterr("vmwire: invalid lease reconciliation"); return -1;
	}
	st_vmlease2 *old = *oat, *fresh = *nat;
	for (size_t i = 0; i < n; i++) {
		int at = op_index(old, claims[i].request);
		if (at < 0 || old->ops[at].operation != claims[i].operation) {
			st_seterr("vmwire: lease claim not outstanding"); return -1;
		}
	}
	for (size_t i = 0; i < n; i++) {
		old->ops[op_index(old, claims[i].request)] = old->ops[--old->op_count];
		if (st_vmlease2_admitted(fresh, claims[i].request, claims[i].operation) < 0)
			return -1;
	}
	return (int)n;
}
uint8_t st_vmlease2_reason(const st_vmlease2 *l) { return l ? l->reason : 0; }
