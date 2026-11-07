#include "sting/vmrequest2.h"
#include "sting/vmwire2.h"
#include "vmrequest_private.h"
#include <string.h>

static int bad(void) { st_seterr("vmwire: invalid v2 broker request"); return -1; }
static bool nz(const uint8_t *p, size_t n)
{
	for (size_t i = 0; i < n; i++) if (p[i]) return true;
	return false;
}
static uint64_t get(const uint8_t *p, size_t n)
{
	uint64_t v = 0; for (size_t i = 0; i < n; i++) v = (v << 8) | p[i]; return v;
}
static void put(uint8_t *p, uint64_t v, size_t n)
{
	for (size_t i = n; i > 0; i--) { p[i-1] = (uint8_t)v; v >>= 8; }
}
static int plan(const st_vmrequest2 *r, uint8_t bytes[ST_VMPLAN2_MAX], size_t *length)
{
	if (!r || !r->request) return bad();
	if (r->operation.operation != ST_VMREQUEST_EXEC) {
		if (r->plan.count) return bad();
		*length = 0; return 0;
	}
	const st_vmplan2 *p = &r->plan; const st_vmrequest_exec *e = &r->operation.body.exec;
	if (p->count != (e->pty ? 2 : 3) || memcmp(&p->key.binding, &r->operation.binding, sizeof p->key.binding) ||
	    memcmp(p->key.target, r->operation.target, 16) || p->key.request != r->request) return bad();
	*length = ST_VMPLAN2_PREFIX+(size_t)p->count*ST_VMPLAN2_LANE;
	if (st_vmplan2_encode(bytes, *length, p) < 0) return bad();
	for (size_t i = 0; i < p->count; i++) {
		const st_vmwindows_channel *c = &p->lanes[i];
		if (c->id == e->input) { if (c->direction != ST_VMWINDOWS_SEND) return bad(); }
		else if (c->id == e->output) { if (c->direction != ST_VMWINDOWS_RECEIVE) return bad(); }
		else if (!e->pty && c->id == e->error) { if (c->direction != ST_VMWINDOWS_RECEIVE) return bad(); }
		else return bad();
	}
	return 0;
}
int st_vmrequest2_encode(st_buf *out, const st_vmrequest2 *r)
{
	uint8_t proposal[ST_VMPLAN2_MAX]; size_t pn;
	if (!out || plan(r, proposal, &pn) < 0) return bad();
	st_buf base = {0};
	if (st_vmrequest_encode(&base, &r->operation) < 0) return bad();
	uint8_t prefix[ST_VMREQUEST2_PREFIX] = {0};
	memcpy(prefix, base.p, 56); prefix[0] = 2; put(prefix+56, r->request, 8); put(prefix+64, pn, 4);
	/* All syntax validated before appending; shared BODY, no nested v1 prefix. */
	st_buf_put(out, prefix, sizeof prefix); st_buf_put(out, base.p+ST_VMREQUEST_PREFIX, base.n-ST_VMREQUEST_PREFIX);
	if (pn) st_buf_put(out, proposal, pn);
	st_buf_free(&base); return 0;
}
int st_vmrequest2_decode(st_vmrequest2 *out, const uint8_t *b, size_t n)
{
	if (!out || !b || n < ST_VMREQUEST2_PREFIX || n > ST_VMREQUEST2_MAX || b[0] != 2 || nz(b+2, 2) || nz(b+68, 12)) return bad();
	uint64_t body = get(b+4, 4), pn = get(b+64, 4), request = get(b+56, 8);
	if (!request || body > ST_VMREQUEST_EXEC_MAX || pn > ST_VMPLAN2_MAX || body+pn != n-ST_VMREQUEST2_PREFIX) return bad();
	st_vmrequest2 r = {.request = request}; st_vmhello_binding binding;
	memcpy(binding.session, b+8, 16); memcpy(binding.incarnation, b+24, 16);
	if (st_vmrequest_decode_body(&r.operation, &binding, b+40, b[1], b+ST_VMREQUEST2_PREFIX, (size_t)body) < 0) return bad();
	if (pn && st_vmplan2_decode(&r.plan, b+ST_VMREQUEST2_PREFIX+(size_t)body, (size_t)pn) < 0) return bad();
	uint8_t proposal[ST_VMPLAN2_MAX]; size_t length;
	if (plan(&r, proposal, &length) < 0) return bad();
	*out = r; return 0;
}
int st_vmrequest2_check(const st_vmrequest2 *r, const st_vmrequest_policy *policy, uint64_t expected, const st_vmhello2_windows *budget)
{
	uint8_t proposal[ST_VMPLAN2_MAX]; size_t length;
	if (!r || r->request != expected || !st_vmhello2_windows_valid(budget) || st_vmrequest_check(&r->operation, policy) < 0 || plan(r, proposal, &length) < 0) return bad();
	if (r->operation.operation == ST_VMREQUEST_EXEC) {
		st_vmwindows_channel lanes[ST_VMWINDOWS_MAX_CHANNELS];
		st_vmwindows_key key = {.binding = policy->binding, .request = expected}; memcpy(key.target, policy->target, 16);
		if (st_vmplan2_local(lanes, &r->plan, &key, budget, false) < 0) return bad();
	}
	return 0;
}
int st_vmrequest2_header(const st_vmwire_header *h)
{
	uint8_t raw[ST_VMWIRE_HEADER];
	if (!h || h->kind != ST_VMWIRE_REQUEST || h->length < ST_VMREQUEST2_PREFIX || h->length > ST_VMREQUEST2_MAX || st_vmwire2_encode(raw, h) < 0) return bad();
	return 0;
}
int st_vmrequest2_frame(st_vmrequest2 *out, const st_vmwire_header *h, const uint8_t *p, size_t n)
{
	if (!out || st_vmrequest2_header(h) < 0 || h->length != n) return bad();
	st_vmrequest2 r;
	if (st_vmrequest2_decode(&r, p, n) < 0 || r.request != h->request) return bad();
	*out = r; return 0;
}
