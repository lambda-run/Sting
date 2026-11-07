#ifndef STING_VMHELLO2_H
#define STING_VMHELLO2_H

#include "sting/vmhello.h"
#include "sting/vmwindows.h"

#define ST_VMHELLO2_SIZE 160
typedef struct {
	uint64_t aggregate_bytes;
	uint32_t channel_bytes;
	uint16_t channels;
} st_vmhello2_windows;
typedef struct {
	st_vmhello_contract sandbox;
	st_vmhello2_windows windows;
} st_vmhello2_contract;
typedef struct {
	st_vmhello_message base;
	st_vmhello2_windows windows;
} st_vmhello2_message;

/* Syntax/consistency only, never attestation, allocation or session admission. */
bool st_vmhello2_contract_valid(const st_vmhello2_contract *);
bool st_vmhello2_windows_valid(const st_vmhello2_windows *);
/* Separate schema 2/160-byte codec. No borrowed views. Outputs unchanged on
 * errors, including reserved bytes, inconsistent/default budgets and v1 input. */
int st_vmhello2_encode(uint8_t out[ST_VMHELLO2_SIZE], const st_vmhello2_message *);
int st_vmhello2_decode(st_vmhello2_message *, const uint8_t *, size_t);

typedef struct {
	st_vmhello base;
	st_vmhello2_windows windows, budget;
	bool initialized, server;
} st_vmhello2;
/* Local serialized transcript model ONLY after explicit v2 TLS/framing. Do not
 * modify/copy/reset a live model or attach it to another connection. Constructors
 * snapshot trusted inputs before resetting output (including aliased binding/
 * nonce storage) and set a terminal state on invalid configuration.
 * Caller must supply fresh OS-random nonces. No owning readiness/I/O/exec enabled. */
int st_vmhello2_client(st_vmhello2 *, const st_vmhello_binding *, const st_vmhello2_contract *, const uint8_t nonce[32]);
int st_vmhello2_server(st_vmhello2 *, const st_vmhello_binding *, const st_vmhello2_contract *, const uint8_t nonce[32]);
/* 1 staged, 0 waiting/ready, -1 terminal failure. Header/payload unchanged for
 * waiting/errors. Sent only after full v2 header+payload write; abort ambiguity.
 * Caller retains continuous v2 decoder, deadlines, cancellation and transport. */
int st_vmhello2_next(st_vmhello2 *, st_vmwire_header *, uint8_t payload[ST_VMHELLO2_SIZE]);
int st_vmhello2_sent(st_vmhello2 *);
int st_vmhello2_receive(st_vmhello2 *, const st_vmwire_header *, const uint8_t *, size_t);
bool st_vmhello2_ready(const st_vmhello2 *);
void st_vmhello2_abort(st_vmhello2 *);
int st_vmhello2_agreement(const st_vmhello2 *, st_vmhello2_contract *);
#endif
