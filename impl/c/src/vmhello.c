#include "sting/vmhello.h"
#include "sting/base.h"

#include <string.h>

enum {
	CLIENT_OFFER, SENDING_OFFER, WAITING_ACK, CLIENT_CONFIRM, SENDING_CONFIRM,
	SERVER_OFFER, SERVER_ACK, SENDING_ACK, WAITING_CONFIRM, READY, FAILED
};

static int error(void) { st_seterr("vmwire: invalid or unsupported session hello"); return -1; }
static int reject(st_vmhello *h) { h->state = FAILED; return error(); }

static bool nonzero(const uint8_t *p, size_t n)
{
	for (size_t i = 0; i < n; i++) if (p[i]) return true;
	return false;
}

static bool binding_valid(const st_vmhello_binding *b)
{
	return nonzero(b->session, 16) && nonzero(b->incarnation, 16);
}

static bool contract_valid(const st_vmhello_contract *c)
{
	return !(c->capabilities & ~ST_VM_KNOWN) && (c->capabilities & ST_VM_REQUIRED) == ST_VM_REQUIRED &&
		c->memory && c->memory <= INT64_MAX && c->pids && c->pids <= 4096;
}

static bool same_contract(const st_vmhello_contract *a, const st_vmhello_contract *b)
{
	return a->capabilities == b->capabilities && a->memory == b->memory && a->pids == b->pids;
}

static bool same_binding(const st_vmhello_binding *a, const st_vmhello_binding *b)
{
	return !memcmp(a->session, b->session, 16) && !memcmp(a->incarnation, b->incarnation, 16);
}

static bool valid(const st_vmhello_message *m)
{
	return m->phase >= 1 && m->phase <= 3 && binding_valid(&m->binding) && contract_valid(&m->contract) &&
		nonzero(m->client, 32) && (m->phase == 1 ? !nonzero(m->server, 32) : nonzero(m->server, 32));
}

bool st_vmhello_binding_valid(const st_vmhello_binding *binding)
{
	return binding && binding_valid(binding);
}

bool st_vmhello_contract_valid(const st_vmhello_contract *contract)
{
	return contract && contract_valid(contract);
}

static uint64_t get(const uint8_t *p, size_t n)
{
	uint64_t v = 0;
	for (size_t i = 0; i < n; i++) v = (v << 8) | p[i];
	return v;
}

static void put(uint8_t *p, uint64_t v, size_t n)
{
	for (size_t i = n; i > 0; i--) { p[i-1] = (uint8_t)v; v >>= 8; }
}

int st_vmhello_encode(uint8_t out[ST_VMHELLO_SIZE], const st_vmhello_message *m)
{
	if (!valid(m)) return error();
	uint8_t p[ST_VMHELLO_SIZE] = {1};
	p[1] = m->phase;
	memcpy(p+8, m->binding.session, 16);
	memcpy(p+24, m->binding.incarnation, 16);
	memcpy(p+40, m->client, 32);
	memcpy(p+72, m->server, 32);
	put(p+104, m->contract.capabilities, 8);
	put(p+112, m->contract.memory, 8);
	put(p+120, m->contract.pids, 4);
	memcpy(out, p, sizeof p);
	return 0;
}

int st_vmhello_decode(st_vmhello_message *out, const uint8_t *p, size_t n)
{
	if (n != ST_VMHELLO_SIZE || p[0] != 1 || nonzero(p+2, 6) || nonzero(p+124, 4)) return error();
	st_vmhello_message m = {0};
	m.phase = p[1];
	memcpy(m.binding.session, p+8, 16);
	memcpy(m.binding.incarnation, p+24, 16);
	memcpy(m.client, p+40, 32);
	memcpy(m.server, p+72, 32);
	m.contract = (st_vmhello_contract){get(p+104, 8), get(p+112, 8), (uint32_t)get(p+120, 4)};
	if (!valid(&m)) return error();
	*out = m;
	return 0;
}

int st_vmhello_client(st_vmhello *h, const st_vmhello_binding *binding,
		      const st_vmhello_contract *required, const uint8_t nonce[32])
{
	memset(h, 0, sizeof *h);
	h->message.phase = 1;
	h->message.binding = *binding;
	h->message.contract = *required;
	memcpy(h->message.client, nonce, 32);
	if (!valid(&h->message)) return reject(h);
	h->state = CLIENT_OFFER;
	return 0;
}

int st_vmhello_server(st_vmhello *h, const st_vmhello_binding *binding,
		      const st_vmhello_contract *available, const uint8_t nonce[32])
{
	memset(h, 0, sizeof *h);
	if (!binding_valid(binding) || !contract_valid(available) || !nonzero(nonce, 32)) return reject(h);
	h->message.binding = *binding;
	memcpy(h->message.server, nonce, 32);
	h->budget = *available;
	h->state = SERVER_OFFER;
	return 0;
}

int st_vmhello_next(st_vmhello *h, st_vmwire_header *header, uint8_t payload[ST_VMHELLO_SIZE])
{
	uint64_t seq = 1;
	switch (h->state) {
	case CLIENT_OFFER: h->state = SENDING_OFFER; break;
	case SERVER_ACK: h->state = SENDING_ACK; break;
	case CLIENT_CONFIRM: h->state = SENDING_CONFIRM; seq = 2; break;
	case WAITING_ACK: case WAITING_CONFIRM: case SERVER_OFFER: case READY: return 0;
	default: return reject(h);
	}
	if (st_vmhello_encode(payload, &h->message) < 0) return reject(h);
	*header = (st_vmwire_header){ST_VMWIRE_HELLO, ST_VMHELLO_SIZE, 0, 0, seq};
	return 1;
}

int st_vmhello_sent(st_vmhello *h)
{
	switch (h->state) {
	case SENDING_OFFER: h->state = WAITING_ACK; break;
	case SENDING_ACK: h->state = WAITING_CONFIRM; break;
	case SENDING_CONFIRM: h->state = READY; break;
	default: return reject(h);
	}
	return 0;
}

int st_vmhello_receive(st_vmhello *h, const st_vmwire_header *header, const uint8_t *p, size_t n)
{
	st_vmhello_message m;
	if (header->kind != ST_VMWIRE_HELLO || header->request || header->channel || header->length != ST_VMHELLO_SIZE ||
	    st_vmhello_decode(&m, p, n) < 0 || !same_binding(&m.binding, &h->message.binding)) return reject(h);
	switch (h->state) {
	case SERVER_OFFER:
		if (header->sequence != 1 || m.phase != 1 || (m.contract.capabilities & ~h->budget.capabilities) ||
		    m.contract.memory > h->budget.memory || m.contract.pids > h->budget.pids) return reject(h);
		m.phase = 2;
		memcpy(m.server, h->message.server, 32);
		h->message = m; h->state = SERVER_ACK;
		break;
	case WAITING_ACK:
		if (header->sequence != 1 || m.phase != 2 || !same_contract(&m.contract, &h->message.contract) ||
		    memcmp(m.client, h->message.client, 32)) return reject(h);
		m.phase = 3;
		h->message = m; h->state = CLIENT_CONFIRM;
		break;
	case WAITING_CONFIRM:
		if (header->sequence != 2 || m.phase != 3 || !same_contract(&m.contract, &h->message.contract) ||
		    memcmp(m.client, h->message.client, 32) || memcmp(m.server, h->message.server, 32)) return reject(h);
		h->state = READY;
		break;
	default: return reject(h);
	}
	return 0;
}

bool st_vmhello_ready(const st_vmhello *h) { return h->state == READY; }
void st_vmhello_abort(st_vmhello *h) { h->state = FAILED; }
int st_vmhello_agreement(const st_vmhello *h, st_vmhello_contract *out)
{
	if (!st_vmhello_ready(h)) return error();
	*out = h->message.contract;
	return 0;
}
