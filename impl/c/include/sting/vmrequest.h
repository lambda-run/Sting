#ifndef STING_VMREQUEST_H
#define STING_VMREQUEST_H

#include "sting/vmhello.h"
#include "sting/base.h"

#define ST_VMREQUEST_PREFIX 64u
#define ST_VMREQUEST_EXEC_MAX (128u << 10)
#define ST_VMREQUEST_ITEMS 256u
#define ST_VMREQUEST_STRING 32768u
#define ST_VMREQUEST_CREATE 1u
#define ST_VMREQUEST_EXEC 2u
#define ST_VMREQUEST_DESTROY 3u
#define ST_VMREQUEST_DIFF 4u
/* Commit snapshots the workspace into a named guest env; Load seeds it back. */
#define ST_VMREQUEST_COMMIT 5u
#define ST_VMREQUEST_LOAD 6u
/* List returns the broker's named env snapshots; the result JSON rides a
 * /var/sting sidecar like the diff entries do. Manage applies one env
 * maintenance action (ST_VMMANAGE_*) to those snapshots. */
#define ST_VMREQUEST_LIST 7u
#define ST_VMREQUEST_MANAGE 8u
#define ST_VMREQUEST_ALL 255u
#define ST_VMMANAGE_STAT 1u
#define ST_VMMANAGE_DIFF 2u
#define ST_VMMANAGE_GC 3u
#define ST_VMMANAGE_ROLLBACK 4u

typedef struct { const uint8_t *data; size_t size; } st_vmrequest_bytes;
typedef struct { st_vmrequest_bytes name, value; } st_vmrequest_env;
typedef struct {
	uint32_t input, output, error;
	uint8_t pty;
	uint16_t rows, cols;
	size_t argc, envc;
	st_vmrequest_bytes cwd, argv[ST_VMREQUEST_ITEMS];
	st_vmrequest_env env[ST_VMREQUEST_ITEMS]; /* strictly byte-sorted names */
} st_vmrequest_exec;
typedef struct {
	uint8_t project[32], environment[32];
	st_vmhello_contract contract;
	uint32_t flags; /* ST_VMCREATE_* */
} st_vmrequest_create;
/* Share the broker's network namespace: the guest loopback forwarder is
 * reachable (the sandbox still has no NIC). Clear keeps the default private
 * netns with loopback down — full network isolation. */
#define ST_VMCREATE_SHARE_NETNS 1
/* Run this sandbox's exec'd children in the broker's context instead of
 * the confined namespace sandbox — provisioning only (Go's ExecUnconfined).
 */
#define ST_VMCREATE_UNCONFINED 2
/* ManageEnv body: the ST_VMMANAGE_* action plus its env ref operands
 * (name2 only for ST_VMMANAGE_DIFF). */
typedef struct {
	uint8_t action;
	st_vmrequest_bytes name, name2;
} st_vmrequest_manage;
typedef struct {
	st_vmhello_binding binding;
	uint8_t target[16], operation;
	union {
		st_vmrequest_create create;
		st_vmrequest_exec exec;
		uint8_t baseline[32];
		st_vmrequest_bytes name; /* commit/load env ref name */
		st_vmrequest_manage manage;
	} body;
} st_vmrequest;
typedef struct {
	st_vmhello_binding binding;
	uint8_t target[16], allowed; /* bit (operation-1); zero denies all */
	uint8_t project[32], environment[32], baseline[32]; /* locally owned grants */
	st_vmhello_contract contract;
} st_vmrequest_policy;

/* Pure complete-payload codec; no endpoint, authorization discovery, resource
 * allocation or dispatch. Decode allocates nothing; slices borrow immutable
 * payload bytes until released by their owner. In particular, views into a
 * framing decoder expire on its next feed/free; copy into bounded operation-
 * owned storage before queueing work. Neither input nor out may alias.
 * Output is untouched on error; encode appends only a fully validated payload.
 * Strings are Linux bytes, never host paths/fds or an inherited environment. */
int st_vmrequest_decode(st_vmrequest *out, const uint8_t *p, size_t n);
int st_vmrequest_frame(st_vmrequest *out, const st_vmwire_header *header, const uint8_t *p, size_t n);
/* Before request payload allocation/read, once a continuous framing header is
 * available. Not valid for reply/data phases and not evidence of readiness. */
int st_vmrequest_header(const st_vmwire_header *header);
int st_vmrequest_encode(st_buf *out, const st_vmrequest *request);
/* Policy must come from trusted ready-session/target ownership, not peer claims.
 * This check does not attest enforcement, discover permissions or track replay.
 * Actual bootstrap/probes/sequence/channel/lease owners are still required. */
int st_vmrequest_check(const st_vmrequest *request, const st_vmrequest_policy *policy);

#endif
