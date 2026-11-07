#include "sting/vmhello.h"
#include "sting/base.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static size_t unhex(const char *p, uint8_t *out)
{
	size_t n = strlen(p);
	if (n%2 || n/2 > 129) exit(2);
	for (size_t i = 0; i < n/2; i++) {
		unsigned int v;
		if (sscanf(p+2*i, "%2x", &v) != 1) exit(2);
		out[i] = (uint8_t)v;
	}
	return n/2;
}

static void vectors(void)
{
	struct vector { char name[64]; uint8_t p[129]; size_t n; } previous[32];
	size_t count = 0;
	FILE *f = fopen("../../spec/vectors/vm-hello.tsv", "r");
	CHECK(f != NULL);
	if (!f) return;
	char line[512];
	while (fgets(line, sizeof line, f)) {
		if (line[0] == '#') continue;
		char *name = strtok(line, "\t"), *result = strtok(NULL, "\t"), *source = strtok(NULL, "\t"), *edit = strtok(NULL, "\t\r\n");
		if (!name || !result || !source || !edit || count >= 32 || strlen(name) >= 64) exit(2);
		struct vector *v = &previous[count];
		memset(v, 0, sizeof *v);
		strcpy(v->name, name);
		if (*source == '@') {
			bool found = false;
			for (size_t i = 0; i < count; i++) if (!strcmp(previous[i].name, source+1)) {
				v->n = previous[i].n; memcpy(v->p, previous[i].p, v->n); found = true; break;
			}
			if (!found) exit(2);
		} else v->n = unhex(source, v->p);
		if (strcmp(edit, "-")) {
			char *equals = strchr(edit, '=');
			if (!equals) exit(2);
			*equals++ = 0;
			if (!strcmp(edit, "size")) {
				unsigned long n = strtoul(equals, NULL, 10);
				if (n > sizeof v->p) exit(2);
				v->n = (size_t)n;
			} else {
				unsigned long offset = strtoul(edit, NULL, 10);
				uint8_t data[129]; size_t n = unhex(equals, data);
				if (offset > v->n || n > v->n-offset) exit(2);
				memcpy(v->p+offset, data, n);
			}
		}
		st_vmhello_message m;
		int rc = st_vmhello_decode(&m, v->p, v->n);
		bool accept = !strcmp(result, "accept");
		CHECK(accept || !strcmp(result, "reject"));
		if ((rc == 0) != accept) { fprintf(stderr, "hello vector %s failed\n", name); failures++; }
		if (rc == 0) {
			uint8_t out[ST_VMHELLO_SIZE];
			CHECK(st_vmhello_encode(out, &m) == 0 && !memcmp(out, v->p, sizeof out));
		}
		count++;
	}
	CHECK(!ferror(f) && count == 26);
	fclose(f);
}

static void pair(st_vmhello *c, st_vmhello *s)
{
	st_vmhello_binding b;
	memset(b.session, 0x11, 16); memset(b.incarnation, 0x22, 16);
	uint8_t cn[32], sn[32]; memset(cn, 0x33, 32); memset(sn, 0x44, 32);
	st_vmhello_contract required = {ST_VM_REQUIRED, 1<<20, 128}, budget = {ST_VM_REQUIRED, 2<<20, 256};
	CHECK(st_vmhello_client(c, &b, &required, cn) == 0);
	CHECK(st_vmhello_server(s, &b, &budget, sn) == 0);
}

static void exchange_offer(st_vmhello *c, st_vmhello *s)
{
	st_vmwire_header header;
	uint8_t p[ST_VMHELLO_SIZE];
	CHECK(st_vmhello_next(c, &header, p) == 1);
	CHECK(st_vmhello_sent(c) == 0);
	CHECK(st_vmhello_receive(s, &header, p, sizeof p) == 0);
}

static void readiness(void)
{
	st_vmhello c, s; pair(&c, &s);
	st_vmhello_contract a, b;
	CHECK(st_vmhello_agreement(&c, &a) == -1);
	exchange_offer(&c, &s);
	st_vmwire_header header;
	uint8_t p[ST_VMHELLO_SIZE];
	CHECK(st_vmhello_next(&s, &header, p) == 1);
	CHECK(!st_vmhello_ready(&c) && !st_vmhello_ready(&s));
	CHECK(st_vmhello_sent(&s) == 0 && st_vmhello_receive(&c, &header, p, sizeof p) == 0);
	CHECK(st_vmhello_next(&c, &header, p) == 1 && header.sequence == 2);
	CHECK(!st_vmhello_ready(&c) && !st_vmhello_ready(&s));
	CHECK(st_vmhello_sent(&c) == 0 && st_vmhello_ready(&c) && !st_vmhello_ready(&s));
	CHECK(st_vmhello_receive(&s, &header, p, sizeof p) == 0 && st_vmhello_ready(&s));
	CHECK(st_vmhello_agreement(&c, &a) == 0 && st_vmhello_agreement(&s, &b) == 0);
	CHECK(a.capabilities == b.capabilities && a.memory == (1<<20) && a.memory == b.memory && a.pids == 128 && a.pids == b.pids);
	CHECK(st_vmhello_receive(&s, &header, p, sizeof p) == -1 && !st_vmhello_ready(&s));
	CHECK(st_vmhello_next(&s, &header, p) == -1);
	st_vmhello_abort(&c);
	CHECK(!st_vmhello_ready(&c) && st_vmhello_sent(&c) == -1);
}

static void mutations(void)
{
	static const size_t offsets[] = {0, 1, 2, 8, 24, 40, 72, 104, 112, 120, 127};
	for (int phase = 1; phase <= 3; phase++) for (size_t i = 0; i < ST_ARRAY_LEN(offsets); i++) {
		st_vmhello c, s; pair(&c, &s);
		st_vmhello *receiver = &s;
		st_vmwire_header header;
		uint8_t p[ST_VMHELLO_SIZE];
		if (phase == 1) {
			CHECK(st_vmhello_next(&c, &header, p) == 1 && st_vmhello_sent(&c) == 0);
		} else {
			exchange_offer(&c, &s);
			CHECK(st_vmhello_next(&s, &header, p) == 1 && st_vmhello_sent(&s) == 0);
			if (phase == 2) receiver = &c;
			else {
				CHECK(st_vmhello_receive(&c, &header, p, sizeof p) == 0);
				CHECK(st_vmhello_next(&c, &header, p) == 1 && st_vmhello_sent(&c) == 0);
			}
		}
		if (phase == 1 && offsets[i] == 40) memset(p+40, 0, 32);
		else if (phase == 2 && offsets[i] == 72) memset(p+72, 0, 32);
		else p[offsets[i]] ^= 1;
		CHECK(st_vmhello_receive(receiver, &header, p, sizeof p) == -1 && !st_vmhello_ready(receiver));
		CHECK(st_vmhello_sent(receiver) == -1);
	}
}

static void limits_and_ordering(void)
{
	for (int mode = 0; mode < 4; mode++) {
		st_vmhello c, s; pair(&c, &s);
		if (mode == 0) s.budget.capabilities &= ~ST_VM_NO_GUEST_NIC;
		if (mode == 1) s.budget.memory = 1;
		if (mode == 2) s.budget.pids = 1;
		if (mode == 3) c.message.contract.capabilities |= ST_VM_HOST_NO_SWAP;
		st_vmwire_header header; uint8_t p[ST_VMHELLO_SIZE];
		CHECK(st_vmhello_next(&c, &header, p) == 1);
		CHECK(st_vmhello_receive(&s, &header, p, sizeof p) == -1);
	}
	st_vmhello c, s; pair(&c, &s);
	st_vmwire_header header; uint8_t p[ST_VMHELLO_SIZE];
	CHECK(st_vmhello_next(&c, &header, p) == 1);
	CHECK(st_vmhello_next(&c, &header, p) == -1); /* not yet written/committed */
	pair(&c, &s);
	CHECK(st_vmhello_next(&c, &header, p) == 1);
	header.kind = ST_VMWIRE_REQUEST;
	CHECK(st_vmhello_receive(&s, &header, p, sizeof p) == -1);
	pair(&c, &s);
	CHECK(st_vmhello_next(&c, &header, p) == 1 && st_vmhello_sent(&c) == 0);
	CHECK(st_vmhello_receive(&s, &header, p, sizeof p) == 0);
	CHECK(st_vmhello_receive(&s, &header, p, sizeof p) == -1);
}

static void constructors(void)
{
	st_vmhello c, s; pair(&c, &s);
	st_vmhello_binding binding = c.message.binding;
	st_vmhello_contract good = c.message.contract;
	uint8_t nonce[32]; memcpy(nonce, c.message.client, 32);
	st_vmhello_contract bad[] = {
		{ST_VM_REQUIRED, 0, 128}, {ST_VM_REQUIRED, UINT64_C(1)<<63, 128},
		{ST_VM_REQUIRED, 1<<20, 0}, {ST_VM_REQUIRED, 1<<20, 4097},
		{ST_VM_REQUIRED & ~ST_VM_NO_GUEST_NIC, 1<<20, 128}, {ST_VM_KNOWN | UINT64_C(1)<<63, 1<<20, 128}
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(bad); i++) {
		CHECK(st_vmhello_client(&c, &binding, &bad[i], nonce) == -1 && !st_vmhello_ready(&c));
		CHECK(st_vmhello_server(&s, &binding, &bad[i], nonce) == -1 && !st_vmhello_ready(&s));
	}
	st_vmhello_binding zero = {0}; uint8_t none[32] = {0};
	CHECK(st_vmhello_client(&c, &zero, &good, nonce) == -1);
	CHECK(st_vmhello_server(&s, &zero, &good, nonce) == -1);
	CHECK(st_vmhello_client(&c, &binding, &good, none) == -1);
	CHECK(st_vmhello_server(&s, &binding, &good, none) == -1);
	for (int mode = 0; mode < 5; mode++) {
		pair(&c, &s);
		st_vmwire_header header; uint8_t p[ST_VMHELLO_SIZE];
		CHECK(st_vmhello_next(&c, &header, p) == 1);
		size_t size = sizeof p;
		if (mode == 0) header.sequence = 2;
		if (mode == 1) header.request = 1;
		if (mode == 2) header.channel = 1;
		if (mode == 3) header.length--;
		if (mode == 4) size--;
		CHECK(st_vmhello_receive(&s, &header, p, size) == -1 && !st_vmhello_ready(&s));
	}
}

static int feed_frame(st_vmwire_decoder *d, const st_vmwire_header *header, const uint8_t *p)
{
	uint8_t raw[ST_VMWIRE_HEADER]; size_t used;
	if (st_vmwire_encode(raw, header) < 0) return -1;
	int rc = st_vmwire_feed(d, raw, sizeof raw, &used);
	if (rc < 0) return -1;
	CHECK(used == sizeof raw && rc == 0);
	rc = st_vmwire_feed(d, p, header->length, &used);
	CHECK(used == header->length && rc == 1);
	return rc;
}

static void application_sequence(void)
{
	st_vmhello c, s; pair(&c, &s);
	st_vmwire_decoder cd = {0}, sd = {0};
	st_vmhello *senders[] = {&c, &s, &c}, *receivers[] = {&s, &c, &s};
	st_vmwire_decoder *decoders[] = {&sd, &cd, &sd};
	st_vmwire_header header; uint8_t p[ST_VMHELLO_SIZE];
	for (size_t i = 0; i < 3; i++) {
		CHECK(st_vmhello_next(senders[i], &header, p) == 1);
		CHECK(feed_frame(decoders[i], &header, p) == 1);
		CHECK(st_vmhello_sent(senders[i]) == 0);
		CHECK(st_vmhello_receive(receivers[i], &decoders[i]->header, decoders[i]->payload, decoders[i]->header.length) == 0);
	}
	CHECK(st_vmhello_ready(&c) && st_vmhello_ready(&s));
	header = (st_vmwire_header){ST_VMWIRE_REQUEST, 1, 0, 1, 3};
	CHECK(feed_frame(&sd, &header, (const uint8_t *)"x") == 1 && sd.header.sequence == 3);
	CHECK(feed_frame(&sd, &header, (const uint8_t *)"x") == -1); /* replay after readiness */
	header = (st_vmwire_header){ST_VMWIRE_REPLY, 1, 0, 1, 2};
	CHECK(feed_frame(&cd, &header, (const uint8_t *)"x") == 1 && cd.header.sequence == 2);
	CHECK(feed_frame(&cd, &header, (const uint8_t *)"x") == -1);
	st_vmwire_free(&cd); st_vmwire_free(&sd);
}

static void abort_phases(void)
{
	for (int stage = 0; stage < 7; stage++) {
		st_vmhello c, s; pair(&c, &s);
		st_vmwire_header header; uint8_t p[ST_VMHELLO_SIZE];
		if (stage > 0) CHECK(st_vmhello_next(&c, &header, p) == 1);
		if (stage > 1) CHECK(st_vmhello_sent(&c) == 0 && st_vmhello_receive(&s, &header, p, sizeof p) == 0);
		if (stage > 2) CHECK(st_vmhello_next(&s, &header, p) == 1);
		if (stage > 3) CHECK(st_vmhello_sent(&s) == 0 && st_vmhello_receive(&c, &header, p, sizeof p) == 0);
		if (stage > 4) CHECK(st_vmhello_next(&c, &header, p) == 1);
		if (stage > 5) CHECK(st_vmhello_sent(&c) == 0 && st_vmhello_receive(&s, &header, p, sizeof p) == 0);
		st_vmhello *peers[] = {&c, &s};
		for (size_t i = 0; i < ST_ARRAY_LEN(peers); i++) {
			st_vmhello *h = peers[i]; st_vmhello_contract agreement;
			st_vmhello_abort(h); st_vmhello_abort(h);
			CHECK(!st_vmhello_ready(h) && st_vmhello_sent(h) == -1);
			CHECK(st_vmhello_agreement(h, &agreement) == -1);
			CHECK(st_vmhello_next(h, &header, p) == -1);
		}
	}
}

int main(void)
{
	vectors(); readiness(); mutations(); limits_and_ordering(); constructors(); application_sequence(); abort_phases();
	if (!failures) puts("test_vmhello: ok (26 shared vectors, readiness, mutation, contract and ordering failures)");
	return failures ? 1 : 0;
}
