#include "sting/vmwire2.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)
static int nibble(char c) { return c >= '0' && c <= '9' ? c-'0' : c >= 'a' && c <= 'f' ? c-'a'+10 : -1; }
static size_t unhex(uint8_t *out, const char *text)
{
	if (!strcmp(text, "-")) return 0;
	size_t n = strlen(text); if (n%2 || n > 2*(ST_VMWIRE_HEADER+1)) exit(2);
	for (size_t i = 0; i < n; i += 2) {
		int a = nibble(text[i]), b = nibble(text[i+1]); if (a < 0 || b < 0) exit(2);
		out[i/2] = (uint8_t)(a*16+b);
	}
	return n/2;
}
static bool roundtrip(bool credit, const uint8_t *p, size_t n)
{
	uint8_t encoded[ST_VMWIRE_HEADER]; memset(encoded, 0xa5, sizeof encoded);
	uint8_t saved[sizeof encoded]; memcpy(saved, encoded, sizeof saved);
	if (credit) {
		uint64_t value = UINT64_MAX;
		if (st_vmwire2_credit_decode(&value, p, n) < 0) { CHECK(value == UINT64_MAX); return false; }
		CHECK(st_vmwire2_credit_encode(encoded, value) == 0 && n == 8 && !memcmp(encoded, p, n));
	} else {
		st_vmwire_header h, before; memset(&h, 0xa5, sizeof h); memcpy(&before, &h, sizeof h);
		if (st_vmwire2_decode(&h, p, n) < 0) { CHECK(!memcmp(&h, &before, sizeof h)); return false; }
		CHECK(st_vmwire2_encode(encoded, &h) == 0 && n == ST_VMWIRE_HEADER && !memcmp(encoded, p, n));
		CHECK(st_vmwire_decode(&before, p, n) < 0);
		if (h.kind == ST_VMWIRE2_CREDIT || h.kind == ST_VMWIRE2_DRAINED) {
			memcpy(encoded, saved, sizeof encoded);
			CHECK(st_vmwire_encode(encoded, &h) < 0 && !memcmp(encoded, saved, sizeof encoded));
		}
	}
	return true;
}
static void vectors(const char *path, bool credit, size_t expected)
{
	FILE *f = fopen(path, "r"); if (!f) { perror(path); exit(2); }
	char *line = NULL; size_t cap = 0, count = 0;
	while (getline(&line, &cap, f) >= 0) {
		if (*line == '#') continue;
		line[strcspn(line, "\r\n")] = 0; if (!*line) continue;
		char *cursor = line, *name = strsep(&cursor, "\t"), *result = strsep(&cursor, "\t"), *hex = strsep(&cursor, "\t");
		(void)name; if (!hex || cursor || (strcmp(result, "accept") && strcmp(result, "reject"))) exit(2);
		uint8_t raw[ST_VMWIRE_HEADER+1]; size_t n = unhex(raw, hex);
		CHECK(roundtrip(credit, raw, n) == !strcmp(result, "accept"));
		for (size_t cut = 0; cut < n; cut++) (void)roundtrip(credit, raw, cut);
		for (size_t i = 0; i < n; i++) for (unsigned bit = 0; bit < 8; bit++) {
			raw[i] ^= (uint8_t)(1u << bit); (void)roundtrip(credit, raw, n); raw[i] ^= (uint8_t)(1u << bit);
		}
		count++;
	}
	CHECK(!ferror(f) && count == expected); fclose(f); free(line);
}
static void streams(void)
{
	uint8_t all[72]; st_vmwire_header h = {ST_VMWIRE2_CREDIT, 8, 1, 1, 1};
	CHECK(st_vmwire2_encode(all, &h) == 0 && st_vmwire2_credit_encode(all+32, 1) == 0);
	h.kind = ST_VMWIRE2_DRAINED; h.length = 0; h.sequence = 2;
	CHECK(st_vmwire2_encode(all+40, &h) == 0);
	for (size_t chunk = 1; chunk <= sizeof all; chunk++) {
		st_vmwire_decoder d = {0}; size_t offset = 0, frames = 0;
		while (offset < sizeof all) {
			size_t n = sizeof all-offset, used; if (n > chunk) n = chunk;
			int rc = st_vmwire2_feed(&d, all+offset, n, &used);
			CHECK(rc >= 0 && used && used <= n); if (rc < 0 || !used) break;
			offset += used;
			if (rc == 1) { frames++; CHECK(d.header.kind == (frames == 1 ? ST_VMWIRE2_CREDIT : ST_VMWIRE2_DRAINED)); }
		}
		CHECK(frames == 2 && d.version == 2 && st_vmwire_eof(&d) == 0);
		size_t used = 55; CHECK(st_vmwire2_feed(&d, all, sizeof all, &used) < 0 && used == 0); st_vmwire_free(&d);
	}
	for (size_t cut = 0; cut <= sizeof all; cut++) {
		st_vmwire_decoder d = {0}; size_t offset = 0;
		while (offset < cut) {
			size_t used; int rc = st_vmwire2_feed(&d, all+offset, cut-offset, &used);
			CHECK(rc >= 0 && used); if (rc < 0 || !used) break; offset += used;
		}
		bool clean = cut == 0 || cut == 40 || cut == sizeof all;
		CHECK((st_vmwire_eof(&d) == 0) == clean); st_vmwire_free(&d);
	}
	for (unsigned first = 1; first <= 2; first++) for (size_t prefix = 0; prefix <= 40; prefix++) {
		st_vmwire_decoder d = {0}; size_t used;
		uint8_t wire[40]; memcpy(wire, all, sizeof wire); wire[4] = (uint8_t)first;
		if (first == 1) { wire[5] = ST_VMWIRE_DATA; }
		int rc = first == 1 ? st_vmwire_feed(&d, wire, prefix, &used) : st_vmwire2_feed(&d, wire, prefix, &used);
		CHECK(rc >= 0 && used == prefix);
		size_t capacity = d.capacity;
		rc = first == 1 ? st_vmwire2_feed(&d, all, sizeof all, &used) : st_vmwire_feed(&d, wire, sizeof wire, &used);
		CHECK(rc < 0 && used == 0 && d.failed && d.capacity == capacity);
		CHECK(st_vmwire2_feed(&d, all, sizeof all, &used) < 0 && used == 0); st_vmwire_free(&d);
	}
	for (unsigned version = 1; version <= 2; version++) {
		st_vmwire_decoder d = {0}; size_t used;
		uint8_t wrong[sizeof all]; memcpy(wrong, all, sizeof wrong); wrong[4] = version == 1 ? 2 : 1;
		int rc = version == 1 ? st_vmwire_feed(&d, wrong, sizeof wrong, &used) : st_vmwire2_feed(&d, wrong, sizeof wrong, &used);
		CHECK(rc < 0 && d.failed && used == ST_VMWIRE_HEADER && !d.payload && !d.capacity); st_vmwire_free(&d);
	}
	for (uint64_t seq = 0; seq <= 3; seq++) if (seq != 2) {
		st_vmwire_decoder d = {0}; size_t used;
		CHECK(st_vmwire2_feed(&d, all, 40, &used) == 1);
		uint8_t bad[32]; memcpy(bad, all+40, sizeof bad); bad[31] = (uint8_t)seq;
		CHECK(st_vmwire2_feed(&d, bad, sizeof bad, &used) < 0 && d.failed); st_vmwire_free(&d);
	}
	st_vmwire_decoder final = {0}; final.sequence.last = UINT64_MAX-1;
	uint8_t last[40]; memcpy(last, all, sizeof last); memset(last+24, 0xff, 8); size_t used;
	CHECK(st_vmwire2_feed(&final, last, sizeof last, &used) == 1 && final.sequence.last == UINT64_MAX);
	CHECK(st_vmwire2_feed(&final, all, sizeof all, &used) < 0 && final.failed); st_vmwire_free(&final);
}
static void association(void)
{
	st_vmwire_header h = {ST_VMWIRE2_CREDIT, 8, 1, 1, 1}; uint8_t b[8], poisoned[8];
	CHECK(st_vmwire2_credit_encode(b, 4096) == 0); uint64_t out = 0;
	CHECK(st_vmwire2_credit_frame(&out, &h, b, sizeof b, 1, 1, 4096) == 0 && out == 4096);
	const uint64_t limits[] = {0, 4095, ST_VMWIRE2_MAX_CREDIT+1, UINT64_MAX};
	for (size_t i = 0; i < sizeof limits/sizeof *limits; i++) {
		out = UINT64_MAX; CHECK(st_vmwire2_credit_frame(&out, &h, b, sizeof b, 1, 1, limits[i]) < 0 && out == UINT64_MAX);
	}
	for (unsigned i = 0; i < 4; i++) {
		out = UINT64_MAX;
		CHECK(st_vmwire2_credit_frame(&out, &h, b, sizeof b, i < 2 ? 1 : (i-2)*2, i < 2 ? i*2 : 1, 4096) < 0 && out == UINT64_MAX);
	}
	const uint64_t values[] = {0, ST_VMWIRE2_MAX_CREDIT+1, UINT64_MAX};
	for (size_t i = 0; i < sizeof values/sizeof *values; i++) {
		memset(b, 0xa5, sizeof b); memcpy(poisoned, b, sizeof b);
		CHECK(st_vmwire2_credit_encode(b, values[i]) < 0 && !memcmp(b, poisoned, sizeof b));
	}
}
int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "--peer")) {
		char *line = NULL; size_t cap = 0;
		while (getline(&line, &cap, stdin) >= 0) {
			line[strcspn(line, "\r\n")] = 0; char *cursor = line, *kind = strsep(&cursor, "\t");
			if (!cursor || (strcmp(kind, "h") && strcmp(kind, "c"))) return 2;
			uint8_t raw[ST_VMWIRE_HEADER+1]; size_t n = unhex(raw, cursor);
			if (!roundtrip(!strcmp(kind, "c"), raw, n)) puts("reject");
			else { fputs("accept\t", stdout); for (size_t i = 0; i < n; i++) printf("%02x", raw[i]); putchar('\n'); }
		}
		free(line); return failures || ferror(stdin);
	}
	if (argc != 1) return 2;
	vectors("../../spec/vectors/vm-wire2.tsv", false, 31); vectors("../../spec/vectors/vm-credit2.tsv", true, 14);
	streams(); association();
	if (!failures) puts("test_vmwire2: ok (shared headers/credits, mutation, ownership, explicit versions, fragmentation, EOF and association)");
	return failures ? 1 : 0;
}
