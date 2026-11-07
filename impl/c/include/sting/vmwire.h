/* Bounded framing only: this is not authenticated/authorized broker RPC. */
#ifndef STING_VMWIRE_H
#define STING_VMWIRE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ST_VMWIRE_HEADER 32
#define ST_VMWIRE_MAX_PAYLOAD 1048576
#define ST_VMWIRE_MAX_DATA 65536

enum st_vmwire_kind {
	ST_VMWIRE_HELLO = 1, ST_VMWIRE_REQUEST, ST_VMWIRE_REPLY, ST_VMWIRE_DATA,
	ST_VMWIRE_END, ST_VMWIRE_CANCEL, ST_VMWIRE_ERROR
};

typedef struct {
	uint8_t kind;
	uint32_t length, channel;
	uint64_t request, sequence;
} st_vmwire_header;

int st_vmwire_encode(uint8_t out[ST_VMWIRE_HEADER], const st_vmwire_header *h);
int st_vmwire_decode(st_vmwire_header *out, const uint8_t *p, size_t n);

typedef struct {
	uint64_t last;
	bool failed;
} st_vmwire_sequence;
int st_vmwire_accept(st_vmwire_sequence *s, uint64_t n);

/* Zero-initialize. Feed consumes at most one frame, returning 1 when ready,
 * 0 when more bytes are needed, -1 on terminal error (st_errmsg). Payload
 * borrows decoder storage until the next feed/free; no internal queues.
 * Feed/EOF errors are terminal; free and create a new connection to recover. */
typedef struct {
	st_vmwire_header header;
	st_vmwire_sequence sequence;
	uint8_t raw[ST_VMWIRE_HEADER];
	uint8_t *payload;
	size_t header_used, payload_used, capacity;
	bool ready, failed;
	uint8_t version; /* private first-feed latch; zero-initialize, never modify */
} st_vmwire_decoder;

int st_vmwire_feed(st_vmwire_decoder *d, const uint8_t *p, size_t n, size_t *consumed);
int st_vmwire_eof(st_vmwire_decoder *d);
void st_vmwire_free(st_vmwire_decoder *d);

#endif
