#include "sting/vmwire.h"
#include "sting/vmwire2.h"
#include "sting/base.h"

#include <stdlib.h>
#include <string.h>

static bool valid(const st_vmwire_header *h)
{
	if (!h->sequence || h->length > ST_VMWIRE_MAX_PAYLOAD)
		return false;
	switch (h->kind) {
	case ST_VMWIRE_HELLO:
		return !h->request && !h->channel && h->length && h->length <= ST_VMWIRE_MAX_DATA;
	case ST_VMWIRE_REQUEST: case ST_VMWIRE_REPLY: case ST_VMWIRE_ERROR:
		return h->request && !h->channel && h->length;
	case ST_VMWIRE_DATA:
		return h->request && h->channel && h->length && h->length <= ST_VMWIRE_MAX_DATA;
	case ST_VMWIRE_END:
		return h->request && h->channel && !h->length;
	case ST_VMWIRE_CANCEL:
		return h->request && !h->channel && !h->length;
	default: return false;
	}
}

static int bad_header(void)
{
	st_seterr("vmwire: invalid header");
	return -1;
}

static bool valid2(const st_vmwire_header *h)
{
	if (h->kind == ST_VMWIRE2_CREDIT || h->kind == ST_VMWIRE2_DRAINED)
		return h->sequence && h->request && h->channel &&
			((h->kind == ST_VMWIRE2_CREDIT && h->length == 8) || (h->kind == ST_VMWIRE2_DRAINED && !h->length));
	if (h->kind == ST_VMWIRE2_SIGNAL)
		return h->sequence && h->request && !h->channel && h->length == 1;
	return valid(h);
}

static uint64_t get(const uint8_t *p, size_t n)
{
	uint64_t v = 0;
	for (size_t i = 0; i < n; i++)
		v = (v << 8) | p[i];
	return v;
}

static void put(uint8_t *p, uint64_t v, size_t n)
{
	for (size_t i = n; i > 0; i--) {
		p[i - 1] = (uint8_t)v;
		v >>= 8;
	}
}

static int encode(uint8_t out[ST_VMWIRE_HEADER], const st_vmwire_header *h, uint8_t version)
{
	if (!(version == 1 ? valid(h) : valid2(h)))
		return bad_header();
	uint8_t b[ST_VMWIRE_HEADER] = {0};
	memcpy(b, "STVM", 4);
	b[4] = version;
	b[5] = h->kind;
	put(b + 8, h->length, 4);
	put(b + 12, h->channel, 4);
	put(b + 16, h->request, 8);
	put(b + 24, h->sequence, 8);
	memcpy(out, b, sizeof b);
	return 0;
}

static int decode(st_vmwire_header *out, const uint8_t *p, size_t n, uint8_t version)
{
	if (n != ST_VMWIRE_HEADER || memcmp(p, "STVM", 4) || p[4] != version || p[6] || p[7])
		return bad_header();
	st_vmwire_header h = {p[5], (uint32_t)get(p + 8, 4), (uint32_t)get(p + 12, 4),
		get(p + 16, 8), get(p + 24, 8)};
	if (!(version == 1 ? valid(&h) : valid2(&h)))
		return bad_header();
	*out = h;
	return 0;
}

int st_vmwire_encode(uint8_t out[ST_VMWIRE_HEADER], const st_vmwire_header *h) { return encode(out, h, 1); }
int st_vmwire_decode(st_vmwire_header *out, const uint8_t *p, size_t n) { return decode(out, p, n, 1); }
int st_vmwire2_encode(uint8_t out[ST_VMWIRE_HEADER], const st_vmwire_header *h) { return encode(out, h, 2); }
int st_vmwire2_decode(st_vmwire_header *out, const uint8_t *p, size_t n) { return decode(out, p, n, 2); }

int st_vmwire2_credit_encode(uint8_t out[8], uint64_t n)
{
	if (!n || n > ST_VMWIRE2_MAX_CREDIT) return bad_header();
	uint8_t b[8]; put(b, n, sizeof b); memcpy(out, b, sizeof b); return 0;
}
int st_vmwire2_credit_decode(uint64_t *out, const uint8_t *p, size_t n)
{
	if (n != 8) return bad_header();
	uint64_t bytes = get(p, n);
	if (!bytes || bytes > ST_VMWIRE2_MAX_CREDIT) return bad_header();
	*out = bytes; return 0;
}
int st_vmwire2_credit_frame(uint64_t *out, const st_vmwire_header *h, const uint8_t *p, size_t n,
	uint64_t request, uint32_t channel, uint64_t limit)
{
	if (!valid2(h) || h->kind != ST_VMWIRE2_CREDIT || !request || !channel || h->request != request || h->channel != channel ||
	    !limit || limit > ST_VMWIRE2_MAX_CREDIT) return bad_header();
	uint64_t bytes;
	if (st_vmwire2_credit_decode(&bytes, p, n) < 0 || bytes > limit) return bad_header();
	*out = bytes; return 0;
}

int st_vmwire_accept(st_vmwire_sequence *s, uint64_t n)
{
	if (s->failed || s->last == UINT64_MAX || !n || n != s->last + 1) {
		s->failed = true;
		st_seterr("vmwire: invalid sequence");
		return -1;
	}
	s->last = n;
	return 0;
}

static int feed(st_vmwire_decoder *d, const uint8_t *p, size_t n, size_t *consumed, uint8_t version)
{
	*consumed = 0;
	if (d->failed) {
		st_seterr("vmwire: decoder is closed or failed");
		return -1;
	}
	if (d->version && d->version != version) {
		d->failed = true; return bad_header();
	}
	d->version = version;
	if (d->ready) {
		d->ready = false;
		d->header_used = d->payload_used = 0;
	}
	if (d->header_used < ST_VMWIRE_HEADER) {
		size_t take = ST_VMWIRE_HEADER - d->header_used;
		if (take > n) take = n;
		if (take) memcpy(d->raw + d->header_used, p, take);
		d->header_used += take;
		*consumed += take;
		if (d->header_used < ST_VMWIRE_HEADER) return 0;
		if (decode(&d->header, d->raw, sizeof d->raw, version) < 0 ||
		    st_vmwire_accept(&d->sequence, d->header.sequence) < 0) {
			d->failed = true;
			return -1;
		}
		if (d->header.length > d->capacity) {
			d->payload = st_xrealloc(d->payload, d->header.length);
			d->capacity = d->header.length;
		}
	}
	size_t take = d->header.length - d->payload_used;
	if (take > n - *consumed) take = n - *consumed;
	if (take) memcpy(d->payload + d->payload_used, p + *consumed, take);
	d->payload_used += take;
	*consumed += take;
	d->ready = d->payload_used == d->header.length;
	return d->ready ? 1 : 0;
}

int st_vmwire_feed(st_vmwire_decoder *d, const uint8_t *p, size_t n, size_t *consumed) { return feed(d, p, n, consumed, 1); }
int st_vmwire2_feed(st_vmwire_decoder *d, const uint8_t *p, size_t n, size_t *consumed) { return feed(d, p, n, consumed, 2); }

int st_vmwire_eof(st_vmwire_decoder *d)
{
	bool clean = !d->failed && (d->ready || d->header_used == 0);
	d->failed = true;
	if (!clean) {
		st_seterr("vmwire: truncated or failed stream");
		return -1;
	}
	return 0;
}

void st_vmwire_free(st_vmwire_decoder *d)
{
	free(d->payload);
	memset(d, 0, sizeof *d);
	d->failed = true;
}
