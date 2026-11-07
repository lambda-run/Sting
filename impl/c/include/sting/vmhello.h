#ifndef STING_VMHELLO_H
#define STING_VMHELLO_H

#include "sting/vmwire.h"

#define ST_VMHELLO_SIZE 128
#define ST_VM_NO_HOST_MOUNTS (UINT64_C(1) << 0)
#define ST_VM_NO_GUEST_NIC (UINT64_C(1) << 1)
#define ST_VM_PRIVATE_ROOT (UINT64_C(1) << 2)
#define ST_VM_PRIVATE_HOME_TMP (UINT64_C(1) << 3)
#define ST_VM_NAMESPACES (UINT64_C(1) << 4)
#define ST_VM_MEMORY_LIMIT (UINT64_C(1) << 5)
#define ST_VM_PIDS_LIMIT (UINT64_C(1) << 6)
#define ST_VM_GUEST_NO_SWAP (UINT64_C(1) << 7)
#define ST_VM_TMPFS_WORKSPACE (UINT64_C(1) << 8)
#define ST_VM_TREE_TERMINATION (UINT64_C(1) << 9)
#define ST_VM_EXPLICIT_APPLY (UINT64_C(1) << 10)
#define ST_VM_HOST_NO_SWAP (UINT64_C(1) << 11)
#define ST_VM_REQUIRED (ST_VM_HOST_NO_SWAP - 1)
#define ST_VM_KNOWN (ST_VM_HOST_NO_SWAP | ST_VM_REQUIRED)

typedef struct { uint8_t session[16], incarnation[16]; } st_vmhello_binding;
/* Negotiated metadata is not attestation. Available capabilities/limits must
 * come from trusted bootstrap and authoritative VM/kernel enforcement probes. */
typedef struct { uint64_t capabilities, memory; uint32_t pids; } st_vmhello_contract;
/* Syntax/range checks only, never authoritative enforcement probes. */
bool st_vmhello_binding_valid(const st_vmhello_binding *binding);
bool st_vmhello_contract_valid(const st_vmhello_contract *contract);
typedef struct {
	uint8_t phase;
	st_vmhello_binding binding;
	uint8_t client[32], server[32];
	st_vmhello_contract contract;
} st_vmhello_message;

int st_vmhello_encode(uint8_t out[ST_VMHELLO_SIZE], const st_vmhello_message *m);
int st_vmhello_decode(st_vmhello_message *out, const uint8_t *p, size_t n);

/* Serialized, connection-local state. Do not alter members or reset on the
 * same stream. Use only after mutual pinned TLS; this does not authorize RPC.
 * Nonces must be fresh OS-random values. Binding is expected trusted state,
 * never adopted from an unverified peer. */
typedef struct {
	int state;
	st_vmhello_message message;
	st_vmhello_contract budget;
} st_vmhello;
int st_vmhello_client(st_vmhello *h, const st_vmhello_binding *binding,
		      const st_vmhello_contract *required, const uint8_t nonce[32]);
int st_vmhello_server(st_vmhello *h, const st_vmhello_binding *binding,
		      const st_vmhello_contract *available, const uint8_t nonce[32]);
/* Next: 1 produced, 0 waiting/ready, -1 terminal failure. Call sent only after
 * all frame bytes have been written; a failed write closes the connection. */
int st_vmhello_next(st_vmhello *h, st_vmwire_header *header, uint8_t payload[ST_VMHELLO_SIZE]);
int st_vmhello_sent(st_vmhello *h);
int st_vmhello_receive(st_vmhello *h, const st_vmwire_header *header, const uint8_t *p, size_t n);
bool st_vmhello_ready(const st_vmhello *h);
void st_vmhello_abort(st_vmhello *h); /* fence EOF/cancel/write failure; close transport too */
int st_vmhello_agreement(const st_vmhello *h, st_vmhello_contract *out);

#endif
