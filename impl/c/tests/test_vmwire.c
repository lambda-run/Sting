#include "sting/vmwire.h"
#include "sting/base.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static int digit(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	return -1;
}

static void vectors(void)
{
	FILE *f = fopen("../../spec/vectors/vm-wire.tsv", "r");
	CHECK(f != NULL);
	if (!f) return;
	char line[512];
	int count = 0;
	while (fgets(line, sizeof line, f)) {
		if (line[0] == '#' || line[0] == '\n') continue;
		char *result = strchr(line, '\t');
		CHECK(result != NULL);
		if (!result) break;
		*result++ = 0;
		char *hex = strchr(result, '\t');
		CHECK(hex != NULL);
		if (!hex) break;
		*hex++ = 0;
		size_t len = strcspn(hex, "\r\n");
		CHECK(len % 2 == 0 && len / 2 <= 128);
		if (len % 2 || len / 2 > 128) break;
		uint8_t raw[128];
		for (size_t i = 0; i < len / 2; i++) {
			int hi = digit(hex[2 * i]), lo = digit(hex[2 * i + 1]);
			CHECK(hi >= 0 && lo >= 0);
			if (hi < 0 || lo < 0) { fclose(f); return; }
			raw[i] = (uint8_t)((hi << 4) | lo);
		}
		st_vmwire_header h = {0};
		int rc = st_vmwire_decode(&h, raw, len / 2);
		bool accept = !strcmp(result, "accept");
		CHECK(accept || !strcmp(result, "reject"));
		if ((rc == 0) != accept) {
			fprintf(stderr, "vector %s: unexpected result %d\n", line, rc);
			failures++;
		}
		if (rc == 0) {
			uint8_t encoded[ST_VMWIRE_HEADER];
			CHECK(st_vmwire_encode(encoded, &h) == 0);
			CHECK(!memcmp(raw, encoded, sizeof encoded));
		} else if (len / 2 == ST_VMWIRE_HEADER) {
			st_vmwire_decoder d = {0};
			size_t used;
			CHECK(st_vmwire_feed(&d, raw, len / 2, &used) == -1);
			CHECK(d.payload == NULL && d.capacity == 0);
			CHECK(st_vmwire_feed(&d, raw, len / 2, &used) == -1 && used == 0);
			st_vmwire_free(&d);
		}
		count++;
	}
	CHECK(!ferror(f));
	fclose(f);
	CHECK(count == 31);
}

static void fragmentation(void)
{
	uint8_t frames[2 * (ST_VMWIRE_HEADER + 3)];
	for (uint64_t i = 0; i < 2; i++) {
		st_vmwire_header h = {ST_VMWIRE_DATA, 3, 1, 1, i + 1};
		CHECK(st_vmwire_encode(frames + i * 35, &h) == 0);
		memcpy(frames + i * 35 + ST_VMWIRE_HEADER, "a\0b", 3);
	}
	for (size_t chunk = 1; chunk <= sizeof frames; chunk++) {
		st_vmwire_decoder d = {0};
		size_t pos = 0, count = 0;
		while (pos < sizeof frames) {
			size_t available = sizeof frames - pos, used = 0;
			if (available > chunk) available = chunk;
			int rc = st_vmwire_feed(&d, frames + pos, available, &used);
			CHECK(rc >= 0 && used > 0 && used <= available);
			if (rc < 0 || used == 0) break;
			pos += used;
			if (rc == 1) {
				count++;
				CHECK(d.header.sequence == count && d.header.length == 3);
				CHECK(!memcmp(d.payload, "a\0b", 3));
				CHECK(d.capacity <= ST_VMWIRE_MAX_PAYLOAD);
			}
		}
		CHECK(count == 2 && st_vmwire_eof(&d) == 0);
		size_t used;
		CHECK(st_vmwire_feed(&d, frames, sizeof frames, &used) == -1 && used == 0);
		st_vmwire_free(&d);
	}
	for (size_t n = 1; n < 35; n++) {
		st_vmwire_decoder d = {0};
		size_t used;
		CHECK(st_vmwire_feed(&d, frames, n, &used) == 0 && used == n);
		CHECK(st_vmwire_eof(&d) == -1);
		CHECK(st_vmwire_feed(&d, frames, sizeof frames, &used) == -1 && used == 0);
		st_vmwire_free(&d);
	}
	st_vmwire_decoder d = {0};
	size_t used;
	CHECK(st_vmwire_feed(&d, frames, 35, &used) == 1);
	CHECK(st_vmwire_feed(&d, frames, 35, &used) == -1); /* replay */
	st_vmwire_free(&d);

	st_vmwire_header h = {ST_VMWIRE_CANCEL, 0, 0, 1, 1};
	uint8_t cancel[ST_VMWIRE_HEADER];
	CHECK(st_vmwire_encode(cancel, &h) == 0);
	st_vmwire_decoder empty = {0};
	CHECK(st_vmwire_feed(&empty, cancel, sizeof cancel, &used) == 1);
	CHECK(empty.payload == NULL && empty.capacity == 0);
	CHECK(st_vmwire_eof(&empty) == 0);
	st_vmwire_free(&empty);
}

static void sequences(void)
{
	uint64_t cases[][2] = {{0, 0}, {2, 0}, {1, 1}, {1, 3}};
	for (size_t i = 0; i < ST_ARRAY_LEN(cases); i++) {
		st_vmwire_sequence s = {0};
		if (i >= 2) CHECK(st_vmwire_accept(&s, cases[i][0]) == 0);
		CHECK(st_vmwire_accept(&s, cases[i][i >= 2 ? 1 : 0]) == -1);
		CHECK(st_vmwire_accept(&s, s.last + 1) == -1);
	}
	st_vmwire_sequence s = {.last = UINT64_MAX - 1};
	CHECK(st_vmwire_accept(&s, UINT64_MAX) == 0);
	CHECK(st_vmwire_accept(&s, 0) == -1);
	CHECK(st_vmwire_accept(&s, 1) == -1);
}

static void bounds_and_mutations(void)
{
	st_vmwire_header h = {ST_VMWIRE_REQUEST, ST_VMWIRE_MAX_PAYLOAD, 0, 1, 1};
	size_t size = ST_VMWIRE_HEADER + ST_VMWIRE_MAX_PAYLOAD;
	uint8_t *frame = st_xmalloc(size);
	CHECK(st_vmwire_encode(frame, &h) == 0);
	memset(frame + ST_VMWIRE_HEADER, 0x5a, ST_VMWIRE_MAX_PAYLOAD);
	st_vmwire_decoder d = {0};
	size_t used;
	CHECK(st_vmwire_feed(&d, frame, size, &used) == 1 && used == size);
	CHECK(d.capacity == ST_VMWIRE_MAX_PAYLOAD);
	CHECK(!memcmp(d.payload, frame + ST_VMWIRE_HEADER, ST_VMWIRE_MAX_PAYLOAD));
	st_vmwire_free(&d);

	/* All single-bit mutations of a maximum frame header: rejected headers
	 * cannot allocate; accepted headers are canonical; sequence validation
	 * precedes allocation even when the stateless header is otherwise valid. */
	for (size_t byte = 0; byte < ST_VMWIRE_HEADER; byte++) {
		for (unsigned bit = 0; bit < 8; bit++) {
			uint8_t raw[ST_VMWIRE_HEADER], encoded[ST_VMWIRE_HEADER];
			memcpy(raw, frame, sizeof raw);
			raw[byte] ^= (uint8_t)(1u << bit);
			st_vmwire_header parsed;
			bool valid = st_vmwire_decode(&parsed, raw, sizeof raw) == 0;
			if (valid) {
				CHECK(st_vmwire_encode(encoded, &parsed) == 0);
				CHECK(!memcmp(encoded, raw, sizeof raw));
			}
			st_vmwire_decoder changed = {0};
			int rc = st_vmwire_feed(&changed, raw, sizeof raw, &used);
			CHECK(changed.capacity <= ST_VMWIRE_MAX_PAYLOAD);
			if (!valid || parsed.sequence != 1)
				CHECK(rc == -1 && changed.capacity == 0);
			st_vmwire_free(&changed);
		}
	}
	free(frame);
}

int main(void)
{
	vectors();
	fragmentation();
	sequences();
	bounds_and_mutations();
	if (failures) fprintf(stderr, "test_vmwire: %d failures\n", failures);
	else puts("test_vmwire: ok (31 shared headers, fragmentation, truncation, replay)");
	return failures ? 1 : 0;
}
