#include "sting/vmadmit.h"
#include "sting/vmwindows.h"
#include "vmadmit_private.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)
static st_vmhello_binding binding(void)
{
	st_vmhello_binding b; memset(b.session, 0x11, 16); memset(b.incarnation, 0x22, 16); return b;
}
static st_vmwindows_key key(uint64_t request, uint8_t target)
{
	st_vmwindows_key k = {.binding = binding(), .request = request}; memset(k.target, target, 16); return k;
}
static bool usage(st_vmadmit *a, uint64_t bytes, uint16_t channels, uint16_t requests, uint64_t last, bool failed)
{
	st_vmadmit_usage u;
	return st_vmadmit_get_usage(a, &u) == 0 && u.capacity_bytes == bytes && u.channels == channels &&
		u.requests == requests && u.last_request == last && u.failed == failed;
}
static void settle(st_vmadmit *a, st_vmwindows_key k, uint32_t id, bool send)
{
	CHECK(st_vmadmit_step(a, &k, id, send ? ST_VMWINDOWS_PREPARE_END : ST_VMWINDOWS_RECEIVE_END, 0) == 0);
	if (send) CHECK(st_vmadmit_step(a, &k, id, ST_VMWINDOWS_COMMIT_WRITE, 0) == 0);
	CHECK(st_vmadmit_locally_ended(a, &k) && !st_vmadmit_channels_settled(a, &k));
	if (send) CHECK(st_vmadmit_step(a, &k, id, ST_VMWINDOWS_ACCEPT_DRAINED, 0) == 0);
	else {
		CHECK(st_vmadmit_step(a, &k, id, ST_VMWINDOWS_PREPARE_DRAINED, 0) == 0);
		CHECK(st_vmadmit_step(a, &k, id, ST_VMWINDOWS_COMMIT_DRAINED, 0) == 0);
	}
	CHECK(st_vmadmit_channels_settled(a, &k));
}
static void claims(void)
{
	st_vmhello_binding b = binding(); st_vmhello2_windows budget = {8, 4, 3};
	st_vmadmit *a = st_vmadmit_new(&b, &budget); CHECK(a != NULL);
	st_vmwindows_key first = key(1, 0x33), second = key(2, 0x44);
	st_vmwindows_channel lanes[] = {{1, 2, ST_VMWINDOWS_RECEIVE}, {2, 3, ST_VMWINDOWS_SEND}};
	CHECK(st_vmadmit_reserve(a, &first, lanes, 1) == 0);
	CHECK(st_vmadmit_reserve(a, &second, lanes+1, 1) == 0);
	st_vmwindows *w = NULL;
	CHECK(st_vmadmit_claim(a, &first, &w) == 0 && w != NULL);
	CHECK(st_vmadmit_claim(a, &first, &w) < 0 && w != NULL);
	CHECK(st_vmadmit_claim(a, &second, &w) == 0 && w != NULL);
	CHECK(st_vmadmit_claim(a, &second, &w) < 0 && w != NULL);
	st_vmwindows_key wrong = first; wrong.request = 3;
	CHECK(st_vmadmit_claim(a, &wrong, &w) < 0 && w != NULL);
	wrong = first; wrong.target[0] ^= 1;
	CHECK(st_vmadmit_claim(a, &wrong, &w) < 0 && w != NULL);
	wrong = first; wrong.binding.incarnation[0] ^= 1;
	CHECK(st_vmadmit_claim(a, &wrong, &w) < 0 && w != NULL);
	wrong = first; memset(wrong.target, 0, sizeof wrong.target);
	CHECK(st_vmadmit_claim(a, &wrong, &w) < 0 && w != NULL);
	wrong = first; wrong.request = 0;
	CHECK(st_vmadmit_claim(a, &wrong, &w) < 0 && w != NULL);
	st_vmwindows *saved = w;
	CHECK(st_vmadmit_claim(a, NULL, &w) < 0 && w == saved);
	CHECK(st_vmadmit_claim(a, &first, NULL) < 0);
	CHECK(usage(a, 5, 2, 2, 2, false));
	CHECK(st_vmadmit_step(a, &first, 1, ST_VMWINDOWS_PREPARE_CREDIT, 2) == 0);
	CHECK(st_vmadmit_step(a, &first, 1, ST_VMWINDOWS_COMMIT_CREDIT, 0) == 0);
	st_vmadmit_abort(a);
	CHECK(st_vmadmit_claim(a, &first, &w) < 0);
	st_vmadmit_free(a);
	CHECK(st_vmadmit_claim(NULL, &first, &w) < 0);
}
static void states(void)
{
	st_vmhello_binding b = binding(); st_vmhello2_windows budget = {8, 4, 3};
	st_vmadmit *a = st_vmadmit_new(&b, &budget); CHECK(a != NULL);
	memset(&b, 0xa5, sizeof b); memset(&budget, 0xa5, sizeof budget);
	st_vmwindows_key first = key(1, 0x33), second = key(2, 0x44), third = key(3, 0x33);
	st_vmwindows_channel lane = {1, 4, ST_VMWINDOWS_RECEIVE};
	CHECK(st_vmadmit_reserve(a, &first, &lane, 1) == 0);
	st_vmwindows_channel rejected = {99, 1, ST_VMWINDOWS_SEND};
	CHECK(st_vmadmit_reserve(a, &first, &rejected, 1) < 0 && usage(a, 4, 1, 1, 1, false));
	rejected.id = 1;
	CHECK(st_vmadmit_reserve(a, &second, &rejected, 1) < 0 && usage(a, 4, 1, 1, 1, false));
	lane.id = 2; lane.direction = ST_VMWINDOWS_SEND;
	CHECK(st_vmadmit_reserve(a, &second, &lane, 1) == 0); memset(&lane, 0xa5, sizeof lane);
	lane = (st_vmwindows_channel){3, 1, ST_VMWINDOWS_RECEIVE};
	CHECK(st_vmadmit_reserve(a, &third, &lane, 1) < 0 && usage(a, 8, 2, 2, 2, false));
	settle(a, first, 1, false); settle(a, second, 2, true);
	CHECK(st_vmadmit_reserve(a, &third, &lane, 1) < 0 && usage(a, 8, 2, 2, 2, false));
	st_vmwindows_key wrong = first; wrong.target[0] ^= 1;
	CHECK(st_vmadmit_step(a, &wrong, 1, ST_VMWINDOWS_RECEIVE_END, 0) < 0 && usage(a, 8, 2, 2, 2, true));
	CHECK(!st_vmadmit_channels_settled(a, &first) && !st_vmadmit_locally_ended(a, &second));
	CHECK(st_vmadmit_reserve(a, &third, &lane, 1) < 0); st_vmadmit_free(a);
	b = binding(); budget = (st_vmhello2_windows){8, 4, 3}; a = st_vmadmit_new(&b, &budget);
	st_vmwindows_channel small[] = {{1, 1, ST_VMWINDOWS_RECEIVE}, {2, 1, ST_VMWINDOWS_RECEIVE}, {3, 1, ST_VMWINDOWS_SEND}};
	CHECK(st_vmadmit_reserve(a, &first, small, 3) == 0);
	lane = (st_vmwindows_channel){4, 1, ST_VMWINDOWS_SEND};
	CHECK(st_vmadmit_reserve(a, &second, &lane, 1) < 0 && usage(a, 3, 3, 1, 1, false)); st_vmadmit_free(a);
	for (unsigned count = 1; count <= ST_VMWINDOWS_MAX_CHANNELS; count++) {
		b = binding(); budget = (st_vmhello2_windows){2*count, 2, (uint16_t)count}; a = st_vmadmit_new(&b, &budget);
		CHECK(a != NULL);
		for (unsigned i = 1; i <= count; i++) {
			st_vmwindows_key k = key(i, i%2 ? 0x33 : 0x44);
			lane = (st_vmwindows_channel){i, 2, i%2 ? ST_VMWINDOWS_RECEIVE : ST_VMWINDOWS_SEND};
			CHECK(st_vmadmit_reserve(a, &k, &lane, 1) == 0 && usage(a, 2*i, (uint16_t)i, (uint16_t)i, i, false));
			settle(a, k, i, !(i%2));
		}
		third = key(count+1, 0x33); lane.id = count+1;
		CHECK(st_vmadmit_reserve(a, &third, &lane, 1) < 0 && usage(a, 2*count, (uint16_t)count, (uint16_t)count, count, false));
		st_vmadmit_free(a);
	}
	b = binding(); budget = (st_vmhello2_windows){8, 4, 3}; a = st_vmadmit_new(&b, &budget);
	st_vmwindows_channel bad[] = {{1, 2, ST_VMWINDOWS_SEND}, {2, 2, 99}};
	first = key(UINT64_MAX, 0x33);
	CHECK(st_vmadmit_reserve(a, &first, bad, 2) < 0 && usage(a, 0, 0, 0, 0, false));
	CHECK(st_vmadmit_reserve(a, &first, bad, 1) == 0 && usage(a, 2, 1, 1, UINT64_MAX, false));
	CHECK(st_vmadmit_reserve(a, &first, bad+1, 1) < 0); st_vmadmit_free(a);
	budget = (st_vmhello2_windows){ST_VMWINDOWS_MAX_BYTES, ST_VMWINDOW_MAX, ST_VMWINDOWS_MAX_CHANNELS};
	a = st_vmadmit_new(&b, &budget);
	for (uint32_t i = 1; i <= 16; i++) {
		st_vmwindows_key k = key(i, 0x33); lane = (st_vmwindows_channel){i, ST_VMWINDOW_MAX, ST_VMWINDOWS_RECEIVE};
		CHECK(st_vmadmit_reserve(a, &k, &lane, 1) == 0);
	}
	third = key(17, 0x33); lane = (st_vmwindows_channel){17, 1, ST_VMWINDOWS_RECEIVE};
	CHECK(st_vmadmit_reserve(a, &third, &lane, 1) < 0 && usage(a, ST_VMWINDOWS_MAX_BYTES, 16, 16, 16, false));
	st_vmadmit_free(a);
	st_vmadmit_usage out, saved; memset(&out, 0xa5, sizeof out); memcpy(&saved, &out, sizeof out);
	CHECK(st_vmadmit_get_usage(NULL, &out) < 0 && !memcmp(&out, &saved, sizeof out));
	CHECK(st_vmadmit_reserve(NULL, &first, bad, 1) < 0 && st_vmadmit_step(NULL, &first, 1, 1, 1) < 0);
	CHECK(!st_vmadmit_locally_ended(NULL, &first) && !st_vmadmit_channels_settled(NULL, &first));
	CHECK(!st_vmadmit_new(NULL, &budget) && !st_vmadmit_new(&b, NULL));
	budget.channels = 0; CHECK(!st_vmadmit_new(&b, &budget)); st_vmadmit_abort(NULL); st_vmadmit_free(NULL);
}

/* Bounded binary TEST input, not a broker protocol. One byte opcode, fixed
 * big-endian metadata and at most 65 nine-byte plan entries; no peer allocation. */
static void exact(void *p, size_t n) { if (fread(p, 1, n, stdin) != n) exit(2); }
static uint64_t number(size_t n)
{
	uint8_t p[8]; exact(p, n); uint64_t v = 0;
	for (size_t i = 0; i < n; i++) v = v*256+p[i];
	return v;
}
static st_vmwindows_key read_key(void)
{
	st_vmwindows_key k; exact(&k.binding, sizeof k.binding); exact(k.target, sizeof k.target); k.request = number(8); return k;
}
static int peer(void)
{
	st_vmadmit *a = NULL; int op; size_t commands = 0;
	while ((op = getchar()) != EOF) {
		if (++commands > 200000) exit(2);
		int ok = 0;
		if (op == 'N') {
			st_vmhello_binding b; exact(&b, sizeof b); st_vmhello2_windows w;
			w.aggregate_bytes = number(8); w.channel_bytes = (uint32_t)number(4); w.channels = (uint16_t)number(2);
			st_vmadmit_free(a); a = st_vmadmit_new(&b, &w); ok = a != NULL;
		} else if (op == 'R') {
			st_vmwindows_key k = read_key(); size_t count = (size_t)number(2); if (count > 65) exit(2);
			st_vmwindows_channel lanes[65];
			for (size_t i = 0; i < count; i++) { lanes[i].id = (uint32_t)number(4); lanes[i].capacity = (uint32_t)number(4); lanes[i].direction = (uint8_t)number(1); }
			ok = st_vmadmit_reserve(a, &k, lanes, count) == 0;
		} else if (op == 'S') {
			st_vmwindows_key k = read_key(); uint32_t id = (uint32_t)number(4); uint8_t action = (uint8_t)number(1); uint32_t n = (uint32_t)number(4);
			ok = st_vmadmit_step(a, &k, id, action, n) == 0;
		} else if (op == 'L' || op == 'D') {
			st_vmwindows_key k = read_key(); ok = op == 'L' ? st_vmadmit_locally_ended(a, &k) : st_vmadmit_channels_settled(a, &k);
		} else if (op == 'A') { st_vmadmit_abort(a); ok = 1; }
		else if (op == 'U') { st_vmadmit_usage u; ok = st_vmadmit_get_usage(a, &u) == 0; }
		else exit(2);
		st_vmadmit_usage u = {0}; bool exists = st_vmadmit_get_usage(a, &u) == 0;
		printf("%d/%d/%llu/%u/%u/%llu/%d\n", ok, exists, (unsigned long long)u.capacity_bytes, u.channels, u.requests, (unsigned long long)u.last_request, u.failed);
	}
	st_vmadmit_free(a); return ferror(stdin) || fflush(stdout) ? 2 : 0;
}
int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "--peer")) return peer();
	if (argc != 1) return 2;
	states(); claims(); if (!failures) puts("test_vmadmit: ok (shared capacity/count, atomic refusal, lifetime reservations, exact keys, all-plan fencing, one-owner plan claims and 1..64 lanes)");
	return failures ? 1 : 0;
}
