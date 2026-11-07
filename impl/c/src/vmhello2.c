#include "sting/vmhello2.h"
#include "sting/base.h"

#include <string.h>

static int error(void) { st_seterr("vmwire: invalid or unsupported session hello"); return -1; }
static int reject(st_vmhello2 *h) { st_vmhello2_abort(h); return error(); }
static bool nonzero(const uint8_t *p, size_t n)
{
	for (size_t i = 0; i < n; i++) if (p[i]) return true;
	return false;
}
bool st_vmhello2_windows_valid(const st_vmhello2_windows *w)
{
	return w && w->channels && w->channels <= ST_VMWINDOWS_MAX_CHANNELS && w->channel_bytes && w->channel_bytes <= ST_VMWINDOW_MAX &&
		w->aggregate_bytes >= w->channel_bytes && w->aggregate_bytes >= w->channels && w->aggregate_bytes <= ST_VMWINDOWS_MAX_BYTES &&
		w->aggregate_bytes <= (uint64_t)w->channel_bytes*w->channels;
}
static bool same_windows(const st_vmhello2_windows *a, const st_vmhello2_windows *b)
{
	return a->aggregate_bytes == b->aggregate_bytes && a->channel_bytes == b->channel_bytes && a->channels == b->channels;
}
bool st_vmhello2_contract_valid(const st_vmhello2_contract *c)
{
	return c && st_vmhello_contract_valid(&c->sandbox) && st_vmhello2_windows_valid(&c->windows);
}
static uint64_t get(const uint8_t *p, size_t n)
{
	uint64_t v = 0; for (size_t i = 0; i < n; i++) v = (v << 8) | p[i]; return v;
}
static void put(uint8_t *p, uint64_t v, size_t n)
{
	for (size_t i = n; i > 0; i--) { p[i-1] = (uint8_t)v; v >>= 8; }
}
int st_vmhello2_encode(uint8_t out[ST_VMHELLO2_SIZE], const st_vmhello2_message *m)
{
	if (!out || !m || !st_vmhello2_windows_valid(&m->windows)) return error();
	uint8_t p[ST_VMHELLO2_SIZE] = {0};
	if (st_vmhello_encode(p, &m->base) < 0) return error();
	p[0] = 2;
	put(p+128, m->windows.aggregate_bytes, 8); put(p+136, m->windows.channel_bytes, 4); put(p+140, m->windows.channels, 2);
	memcpy(out, p, sizeof p); return 0;
}
int st_vmhello2_decode(st_vmhello2_message *out, const uint8_t *p, size_t n)
{
	if (!out || n != ST_VMHELLO2_SIZE || !p || p[0] != 2 || nonzero(p+142, 18)) return error();
	/* Validate the unchanged base only after the explicit v2 schema/size gate. */
	uint8_t raw[ST_VMHELLO_SIZE]; memcpy(raw, p, sizeof raw); raw[0] = 1;
	st_vmhello2_message m = {0};
	if (st_vmhello_decode(&m.base, raw, sizeof raw) < 0) return error();
	m.windows = (st_vmhello2_windows){get(p+128, 8), (uint32_t)get(p+136, 4), (uint16_t)get(p+140, 2)};
	if (!st_vmhello2_windows_valid(&m.windows)) return error();
	*out = m; return 0;
}
int st_vmhello2_client(st_vmhello2 *h, const st_vmhello_binding *binding, const st_vmhello2_contract *required, const uint8_t nonce[32])
{
	if (!h) return error();
	if (!binding || !nonce || !st_vmhello2_contract_valid(required)) { memset(h, 0, sizeof *h); return reject(h); }
	st_vmhello_binding b = *binding; st_vmhello2_contract profile = *required; uint8_t fresh[32]; memcpy(fresh, nonce, sizeof fresh);
	memset(h, 0, sizeof *h);
	if (st_vmhello_client(&h->base, &b, &profile.sandbox, fresh) < 0) return reject(h);
	h->windows = profile.windows; h->initialized = true; return 0;
}
int st_vmhello2_server(st_vmhello2 *h, const st_vmhello_binding *binding, const st_vmhello2_contract *available, const uint8_t nonce[32])
{
	if (!h) return error();
	if (!binding || !nonce || !st_vmhello2_contract_valid(available)) { memset(h, 0, sizeof *h); return reject(h); }
	st_vmhello_binding b = *binding; st_vmhello2_contract profile = *available; uint8_t fresh[32]; memcpy(fresh, nonce, sizeof fresh);
	memset(h, 0, sizeof *h);
	if (st_vmhello_server(&h->base, &b, &profile.sandbox, fresh) < 0) return reject(h);
	h->budget = profile.windows; h->initialized = true; h->server = true; return 0;
}
int st_vmhello2_next(st_vmhello2 *h, st_vmwire_header *header, uint8_t payload[ST_VMHELLO2_SIZE])
{
	if (!h || !h->initialized || !header || !payload) return reject(h);
	st_vmwire_header inner; uint8_t raw[ST_VMHELLO_SIZE], p[ST_VMHELLO2_SIZE];
	int next = st_vmhello_next(&h->base, &inner, raw);
	if (next < 0) return reject(h);
	if (!next) return 0;
	st_vmhello2_message m = {.base = h->base.message, .windows = h->windows};
	if (st_vmhello2_encode(p, &m) < 0) return reject(h);
	inner.length = ST_VMHELLO2_SIZE;
	memcpy(payload, p, sizeof p); *header = inner; return 1;
}
int st_vmhello2_sent(st_vmhello2 *h)
{
	if (!h || !h->initialized || st_vmhello_sent(&h->base) < 0) return reject(h);
	return 0;
}
int st_vmhello2_receive(st_vmhello2 *h, const st_vmwire_header *header, const uint8_t *p, size_t n)
{
	st_vmhello2_message m;
	if (!h || !h->initialized || !header || header->kind != ST_VMWIRE_HELLO || header->request || header->channel ||
	    header->length != ST_VMHELLO2_SIZE || st_vmhello2_decode(&m, p, n) < 0) return reject(h);
	if (m.base.phase == 1) {
		if (!h->server || m.windows.channel_bytes > h->budget.channel_bytes || m.windows.aggregate_bytes > h->budget.aggregate_bytes ||
		    m.windows.channels > h->budget.channels) return reject(h);
	} else if (!same_windows(&m.windows, &h->windows)) return reject(h);
	uint8_t raw[ST_VMHELLO_SIZE]; st_vmwire_header inner = *header; inner.length = ST_VMHELLO_SIZE;
	if (st_vmhello_encode(raw, &m.base) < 0 || st_vmhello_receive(&h->base, &inner, raw, sizeof raw) < 0) return reject(h);
	if (m.base.phase == 1) h->windows = m.windows;
	return 0;
}
bool st_vmhello2_ready(const st_vmhello2 *h) { return h && h->initialized && st_vmhello_ready(&h->base); }
void st_vmhello2_abort(st_vmhello2 *h) { if (h) st_vmhello_abort(&h->base); }
int st_vmhello2_agreement(const st_vmhello2 *h, st_vmhello2_contract *out)
{
	if (!out || !st_vmhello2_ready(h)) return error();
	*out = (st_vmhello2_contract){h->base.message.contract, h->windows}; return 0;
}
