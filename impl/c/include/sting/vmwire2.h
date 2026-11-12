#ifndef STING_VMWIRE2_H
#define STING_VMWIRE2_H

#include "sting/vmwire.h"

/* Explicit framing v2 only. v1 APIs MUST continue rejecting these kinds and
 * version-2 headers. No v2 TLS/hello, endpoint, dispatcher or exec enabled. */
#define ST_VMWIRE2_CREDIT 8
#define ST_VMWIRE2_DRAINED 9
/* Channel-0 control frame whose single payload byte is a guest signal
 * number for the exec's process group: dispatch is serialized, so an
 * in-flight exec is reachable only on its own session. */
#define ST_VMWIRE2_SIGNAL 10
#define ST_VMWIRE2_MAX_CREDIT 1048576
int st_vmwire2_encode(uint8_t out[ST_VMWIRE_HEADER], const st_vmwire_header *);
int st_vmwire2_decode(st_vmwire_header *, const uint8_t *, size_t);
/* Zero-init decoder. First feed latches the explicitly selected version, even
 * with zero input. Switching v1/v2 entry points fails terminally before reading
 * or allocating. Same borrowed payload, sequence, EOF/free contract as v1. */
int st_vmwire2_feed(st_vmwire_decoder *, const uint8_t *, size_t, size_t *consumed);
int st_vmwire2_credit_encode(uint8_t out[8], uint64_t bytes);
int st_vmwire2_credit_decode(uint64_t *out, const uint8_t *, size_t);
/* Pure exact association/range check, not accumulated credit/lease authority.
 * Outputs/encoding buffers stay unchanged on errors. Expected fields/limit must
 * be trusted local state, never adopted from peer traffic. */
int st_vmwire2_credit_frame(uint64_t *out, const st_vmwire_header *, const uint8_t *, size_t,
	uint64_t request, uint32_t channel, uint64_t limit);
#endif
