#ifndef STING_VMREPLY_H
#define STING_VMREPLY_H

#include "sting/vmrequest.h"

#define ST_VMREPLY_SIZE 128u
#define ST_VMREPLY_MAX_FILES 1000000u
#define ST_VMREPLY_ACCEPTED 1u
#define ST_VMREPLY_COMPLETED 2u
#define ST_VMREPLY_SUCCESS 1u
#define ST_VMREPLY_REJECTED 2u
#define ST_VMREPLY_FAILED 3u
#define ST_VMREPLY_CANCELLED 4u
#define ST_VMREPLY_EXITED 1u
#define ST_VMREPLY_SIGNALED 2u

typedef struct {
	st_vmhello_binding binding;
	uint8_t target[16], operation, phase, outcome, termination, exit_code;
	uint16_t signal; /* Linux guest numbers 1..64, never a host signal action */
	uint8_t manifest[32];
	uint64_t files, bytes;
} st_vmreply;
typedef struct {
	st_vmhello_binding binding;
	uint8_t target[16], operation;
	uint64_t request, max_files, max_bytes;
} st_vmreply_expectation;

/* Fixed-size pure codec; output untouched on error, no borrowed views. Replies
 * are claims, not enforcement/cleanup attestation or judge success. Accepted
 * has no outcome/results; completed exec success reports a reaped process even
 * for nonzero exit. No arbitrary peer-controlled diagnostic text is included. */
int st_vmreply_encode(uint8_t out[ST_VMREPLY_SIZE], const st_vmreply *reply);
int st_vmreply_decode(st_vmreply *out, const uint8_t *p, size_t n);
int st_vmreply_header(const st_vmwire_header *header); /* before allocation/read */
/* expected comes from the local outstanding request, never received fields.
 * Pure association/budget check; phase/replay/channel/lease owners still needed. */
int st_vmreply_frame(st_vmreply *out, const st_vmwire_header *header,
	const uint8_t *p, size_t n, const st_vmreply_expectation *expected);
#endif
