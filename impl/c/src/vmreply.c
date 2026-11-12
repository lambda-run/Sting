#include "sting/vmreply.h"
#include <stdio.h>
#include <string.h>

static int bad(void) { st_seterr("vmwire: invalid or unsupported broker reply"); return -1; }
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
	for (size_t i = n; i; i--) { p[i-1] = (uint8_t)v; v >>= 8; }
}
static bool valid(const st_vmreply *r)
{
	if (!r || !st_vmhello_binding_valid(&r->binding) || !nz(r->target, 16) || r->operation < ST_VMREQUEST_CREATE || r->operation > ST_VMREQUEST_MANAGE) return false;
	bool empty = !r->termination && !r->exit_code && !r->signal && !nz(r->manifest, 32) && !r->files && !r->bytes;
	if (r->phase == ST_VMREPLY_ACCEPTED) return !r->outcome && empty;
	if (r->phase != ST_VMREPLY_COMPLETED || r->outcome < ST_VMREPLY_SUCCESS || r->outcome > ST_VMREPLY_CANCELLED) return false;
	if (r->outcome != ST_VMREPLY_SUCCESS) return empty;
	switch (r->operation) {
	case ST_VMREQUEST_CREATE: case ST_VMREQUEST_DESTROY:
	case ST_VMREQUEST_COMMIT: case ST_VMREQUEST_LOAD:
		return empty;
	case ST_VMREQUEST_EXEC:
		return !nz(r->manifest, 32) && !r->files && !r->bytes &&
			((r->termination == ST_VMREPLY_EXITED && !r->signal) ||
			 (r->termination == ST_VMREPLY_SIGNALED && !r->exit_code && r->signal >= 1 && r->signal <= 64));
	case ST_VMREQUEST_DIFF:
	case ST_VMREQUEST_LIST: case ST_VMREQUEST_MANAGE:
		return !r->termination && !r->exit_code && !r->signal && nz(r->manifest, 32) && r->files <= ST_VMREPLY_MAX_FILES && r->bytes <= INT64_MAX && (r->files || !r->bytes);
	default: return false;
	}
}
int st_vmreply_encode(uint8_t out[ST_VMREPLY_SIZE], const st_vmreply *r)
{
	if (!out || !valid(r)) return bad();
	uint8_t p[ST_VMREPLY_SIZE] = {0};
	p[0] = 1; p[1] = r->operation; p[2] = r->phase; p[3] = r->outcome;
	memcpy(p+8, r->binding.session, 16); memcpy(p+24, r->binding.incarnation, 16); memcpy(p+40, r->target, 16);
	p[64] = r->termination; p[65] = r->exit_code; put(p+66, r->signal, 2);
	memcpy(p+72, r->manifest, 32); put(p+104, r->files, 8); put(p+112, r->bytes, 8);
	memcpy(out, p, sizeof p); return 0;
}
int st_vmreply_decode(st_vmreply *out, const uint8_t *p, size_t n)
{
	if (!out || !p || n != ST_VMREPLY_SIZE || p[0] != 1 || nz(p+4, 4) || nz(p+56, 8) || nz(p+68, 4) || nz(p+120, 8)) return bad();
	st_vmreply r = {.operation = p[1], .phase = p[2], .outcome = p[3], .termination = p[64], .exit_code = p[65],
		.signal = (uint16_t)get(p+66, 2), .files = get(p+104, 8), .bytes = get(p+112, 8)};
	memcpy(r.binding.session, p+8, 16); memcpy(r.binding.incarnation, p+24, 16); memcpy(r.target, p+40, 16); memcpy(r.manifest, p+72, 32);
	if (!valid(&r)) return bad();
	*out = r; return 0;
}
int st_vmreply_header(const st_vmwire_header *h)
{
	uint8_t raw[ST_VMWIRE_HEADER];
	if (!h || h->kind != ST_VMWIRE_REPLY || h->length != ST_VMREPLY_SIZE || st_vmwire_encode(raw, h) < 0) return bad();
	return 0;
}
int st_vmreply_frame(st_vmreply *out, const st_vmwire_header *h, const uint8_t *p, size_t n, const st_vmreply_expectation *e)
{
	if (st_vmreply_header(h) < 0 || !e || !e->request || h->request != e->request || !st_vmhello_binding_valid(&e->binding) || !nz(e->target, 16) ||
	    e->operation < ST_VMREQUEST_CREATE || e->operation > ST_VMREQUEST_MANAGE || e->max_files > ST_VMREPLY_MAX_FILES || e->max_bytes > INT64_MAX || !out) return bad();
	st_vmreply r;
	int dr = st_vmreply_decode(&r, p, n);
	if (dr < 0 || memcmp(&r.binding, &e->binding, sizeof r.binding) || memcmp(r.target, e->target, 16) ||
	    r.operation != e->operation || r.files > e->max_files || r.bytes > e->max_bytes) return bad();
	*out = r; return 0;
}
