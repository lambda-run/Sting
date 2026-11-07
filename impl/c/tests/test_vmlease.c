#include "sting/vmlease.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)
static st_vmhello_binding binding(uint8_t seed)
{
	st_vmhello_binding b; memset(b.session, seed, 16); memset(b.incarnation, seed + 1, 16); return b;
}
static st_vmrequest_policy policy(st_vmhello_binding b)
{
	st_vmrequest_policy p = {.binding = b, .allowed = ST_VMREQUEST_ALL,
		.contract = {ST_VM_REQUIRED, 1u << 28, 64}};
	memset(p.target, 0x33, 16); memset(p.project, 0x44, 32);
	memset(p.environment, 0x55, 32); memset(p.baseline, 0x66, 32);
	return p;
}
static void issue_grant_outstanding(void)
{
	st_vmlease_registry2 *r = st_vmlease_registry2_new(); CHECK(r);
	st_vmhello_binding b = binding(1);
	st_vmrequest_policy p0 = policy(b);
	st_vmlease2 *l = st_vmlease2_issue(r, &p0, 0);
	CHECK(l != NULL);
	st_vmreceive_grant g;
	CHECK(st_vmlease2_grant(r, &b, &g) == 0);
	CHECK(!memcmp(&g.policy, &p0, sizeof p0));
	/* Foreign binding cannot produce a grant. */
	st_vmhello_binding foreign = binding(9);
	CHECK(st_vmlease2_grant(r, &foreign, &g) < 0);
	/* Outstanding ops: admit, duplicate/zero refuse, settle, snapshot. */
	CHECK(st_vmlease2_admitted(l, 1, ST_VMREQUEST_EXEC) == 0);
	CHECK(st_vmlease2_admitted(l, 1, ST_VMREQUEST_EXEC) < 0);
	CHECK(st_vmlease2_admitted(l, 0, ST_VMREQUEST_EXEC) < 0);
	st_vmlease2_op out[4];
	CHECK(st_vmlease2_outstanding(l, out, 4) == 1 && out[0].request == 1);
	CHECK(st_vmlease2_settled(l, 1) == 0);
	CHECK(st_vmlease2_outstanding(l, out, 4) == 0);
	/* Duplicate issue while live refuses. */
	st_vmrequest_policy p = policy(b);
	CHECK(st_vmlease2_issue(r, &p, 0) == NULL);
	st_vmlease_registry2_free(r);
}
static void revoke_disconnect_reconcile(void)
{
	st_vmlease_registry2 *r = st_vmlease_registry2_new(); CHECK(r);
	st_vmhello_binding b = binding(1);
	st_vmrequest_policy p = policy(b);
	st_vmlease2 *l = st_vmlease2_issue(r, &p, 60000000000LL); CHECK(l);
	CHECK(st_vmlease2_admitted(l, 1, ST_VMREQUEST_CREATE) == 0);
	CHECK(st_vmlease2_admitted(l, 2, ST_VMREQUEST_DESTROY) == 0);
	st_vmlease2_op claims[4];
	CHECK(st_vmlease2_disconnect(l, claims, 4) == 2 && st_vmlease2_reason(l) == 3);
	st_vmreceive_grant g;
	CHECK(st_vmlease2_grant(r, &b, &g) < 0);
	CHECK(st_vmlease2_admitted(l, 3, ST_VMREQUEST_EXEC) < 0);
	/* New incarnation reconciles claims explicitly. */
	st_vmhello_binding b2 = binding(1); memset(b2.incarnation, 42, 16);
	st_vmrequest_policy p2 = policy(b2);
	st_vmlease2 *fresh = st_vmlease2_issue(r, &p2, 0); CHECK(fresh);
	CHECK(st_vmlease2_reconcile(r, &b, &b2, claims, 1) == 1);
	st_vmlease2_op out[4];
	CHECK(st_vmlease2_outstanding(fresh, out, 4) == 1 && out[0].request == claims[0].request);
	/* Bogus claim refuses; remaining claim stays on the dead lease. */
	st_vmlease2_op bogus = {99, ST_VMREQUEST_EXEC};
	CHECK(st_vmlease2_reconcile(r, &b, &b2, &bogus, 1) < 0);
	/* Revoke kills the live lease. */
	st_vmlease2_revoke(fresh);
	CHECK(st_vmlease2_grant(r, &b2, &g) < 0 && st_vmlease2_reason(fresh) == 1);
	/* Expiry terminates lazily. */
	st_vmhello_binding b3 = binding(7);
	st_vmrequest_policy p3 = policy(b3);
	st_vmlease2 *l3 = st_vmlease2_issue(r, &p3, 1); CHECK(l3);
	for (volatile int i = 0; i < 1000000; i++);
	CHECK(st_vmlease2_grant(r, &b3, &g) < 0 && st_vmlease2_reason(l3) == 2);
	st_vmlease_registry2_free(r);
}
int main(void)
{
	issue_grant_outstanding();
	revoke_disconnect_reconcile();
	if (failures) { fprintf(stderr, "test_vmlease: %u failures\n", failures); return 1; }
	printf("test_vmlease: ok\n");
	return 0;
}
