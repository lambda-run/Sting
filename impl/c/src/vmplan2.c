#include "sting/vmplan2.h"
#include "sting/base.h"
#include <string.h>

static int error(void) { st_seterr("vmwire: invalid v2 channel proposal"); return -1; }
static bool nonzero(const uint8_t *p, size_t n)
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
static bool valid(const st_vmplan2 *p)
{
	if (!p || !p->count || p->count > ST_VMWINDOWS_MAX_CHANNELS || !p->key.request ||
	    !nonzero(p->key.binding.session, 16) || !nonzero(p->key.binding.incarnation, 16) || !nonzero(p->key.target, 16)) return false;
	uint64_t total = 0; uint32_t previous = 0;
	for (size_t i = 0; i < p->count; i++) {
		const st_vmwindows_channel *c = &p->lanes[i];
		if (c->id <= previous || !c->capacity || c->capacity > ST_VMWINDOW_MAX ||
		    (c->direction != ST_VMWINDOWS_RECEIVE && c->direction != ST_VMWINDOWS_SEND)) return false;
		previous = c->id; total += c->capacity;
	}
	return total <= ST_VMWINDOWS_MAX_BYTES;
}
int st_vmplan2_encode(uint8_t *out, size_t n, const st_vmplan2 *p)
{
	if (!out || !valid(p) || n != ST_VMPLAN2_PREFIX + (size_t)p->count*ST_VMPLAN2_LANE) return error();
	uint8_t b[ST_VMPLAN2_MAX] = {0}; b[0] = 2; put(b+6, p->count, 2);
	memcpy(b+8, p->key.binding.session, 16); memcpy(b+24, p->key.binding.incarnation, 16); memcpy(b+40, p->key.target, 16);
	put(b+56, p->key.request, 8);
	for (size_t i = 0; i < p->count; i++) {
		size_t o = ST_VMPLAN2_PREFIX+i*ST_VMPLAN2_LANE;
		put(b+o, p->lanes[i].id, 4); put(b+o+4, p->lanes[i].capacity, 4); b[o+8] = p->lanes[i].direction;
	}
	memcpy(out, b, n); return 0;
}
int st_vmplan2_decode(st_vmplan2 *out, const uint8_t *b, size_t n)
{
	if (!out || !b || n < ST_VMPLAN2_PREFIX || n > ST_VMPLAN2_MAX || b[0] != 2 || nonzero(b+1, 5)) return error();
	uint16_t count = (uint16_t)get(b+6, 2);
	if (!count || count > ST_VMWINDOWS_MAX_CHANNELS || n != ST_VMPLAN2_PREFIX+(size_t)count*ST_VMPLAN2_LANE) return error();
	st_vmplan2 p = {.count = count};
	memcpy(p.key.binding.session, b+8, 16); memcpy(p.key.binding.incarnation, b+24, 16); memcpy(p.key.target, b+40, 16); p.key.request = get(b+56, 8);
	for (size_t i = 0; i < count; i++) {
		size_t o = ST_VMPLAN2_PREFIX+i*ST_VMPLAN2_LANE;
		if (nonzero(b+o+9, 3)) return error();
		p.lanes[i] = (st_vmwindows_channel){(uint32_t)get(b+o, 4), (uint32_t)get(b+o+4, 4), b[o+8]};
	}
	if (!valid(&p)) return error();
	*out = p; return 0;
}
int st_vmplan2_local(st_vmwindows_channel out[ST_VMWINDOWS_MAX_CHANNELS], const st_vmplan2 *p,
	const st_vmwindows_key *expected, const st_vmhello2_windows *budget, bool server)
{
	if (!out || !expected || !valid(p) || !st_vmhello2_windows_valid(budget) || p->count > budget->channels ||
	    memcmp(&p->key.binding, &expected->binding, sizeof expected->binding) || memcmp(p->key.target, expected->target, 16) || p->key.request != expected->request) return error();
	uint64_t total = 0;
	for (size_t i = 0; i < p->count; i++) {
		total += p->lanes[i].capacity;
		if (p->lanes[i].capacity > budget->channel_bytes || total > budget->aggregate_bytes) return error();
	}
	st_vmwindows_channel lanes[ST_VMWINDOWS_MAX_CHANNELS]; size_t count = p->count;
	memcpy(lanes, p->lanes, count*sizeof *lanes);
	if (server) for (size_t i = 0; i < count; i++) lanes[i].direction = lanes[i].direction == ST_VMWINDOWS_RECEIVE ? ST_VMWINDOWS_SEND : ST_VMWINDOWS_RECEIVE;
	memcpy(out, lanes, count*sizeof *lanes); return 0;
}
