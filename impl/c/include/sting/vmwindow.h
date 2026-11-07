#ifndef STING_VMWINDOW_H
#define STING_VMWINDOW_H

#include <stdbool.h>
#include <stdint.h>

#define ST_VMWINDOW_MAX 1048576

typedef struct st_vmwindow st_vmwindow;
/* Pure receive-credit accounting for one externally authorized unidirectional
 * channel. No bytes allocated, authority/binding, frame kinds, transport or exec
 * enabled. Serialize access; never reuse a freed pointer. Constructor rejects
 * zero/oversized limits. Every operation error fences subsequent operations. */
st_vmwindow *st_vmwindow_new(uint32_t limit);
void st_vmwindow_free(st_vmwindow *window);
/* One staged grant counts against capacity but authorizes no incoming data until
 * full-write commit. Partial/ambiguous writes require abort, never commit/retry. */
int st_vmwindow_prepare(st_vmwindow *, uint32_t bytes);
int st_vmwindow_commit(st_vmwindow *);
/* Reserve a whole validated data frame BEFORE allocation/read/delivery; retain
 * until actual delivery, or abort on I/O error. Release never grants credit. */
int st_vmwindow_accept(st_vmwindow *, uint32_t bytes);
int st_vmwindow_release(st_vmwindow *, uint32_t bytes);
/* Peer EOF discards unused credit, but buffered bytes and any staged outgoing
 * grant still settle. Commit after crossing EOF discards staged credit. */
int st_vmwindow_end(st_vmwindow *);
void st_vmwindow_abort(st_vmwindow *);
/* Byte-channel settlement only, not process exit/cleanup/cancel acknowledgement. */
bool st_vmwindow_settled(const st_vmwindow *);
/* Stage acknowledgement only after byte settlement (EOF, no buffered bytes or
 * pending credit). Commit only after full acknowledgement write, never partial.
 * Written evidence is local only, not remote receipt/operation/resource cleanup. */
int st_vmwindow_prepare_drained(st_vmwindow *);
int st_vmwindow_commit_drained(st_vmwindow *);
bool st_vmwindow_drained_written(const st_vmwindow *);
uint32_t st_vmwindow_room(const st_vmwindow *);

typedef struct st_vmsendwindow st_vmsendwindow;
/* Same local-only, serialized, externally bound contract as receive windows.
 * Grants start at zero. At most one data frame or EOF may be staged; credit is
 * reserved until full-write commit. Abort ambiguous writes; never refund/retry. */
st_vmsendwindow *st_vmsendwindow_new(uint32_t limit);
void st_vmsendwindow_free(st_vmsendwindow *);
int st_vmsendwindow_grant(st_vmsendwindow *, uint32_t bytes);
int st_vmsendwindow_prepare(st_vmsendwindow *, uint32_t bytes);
int st_vmsendwindow_end(st_vmsendwindow *);
int st_vmsendwindow_commit(st_vmsendwindow *);
void st_vmsendwindow_abort(st_vmsendwindow *);
/* Read-only committed available send credit (0 while another frame stages);
 * grants no authority. */
uint32_t st_vmsendwindow_credit(const st_vmsendwindow *);
/* Local EOF full-write evidence only, not remote drain/acknowledgement. Credit
 * crossing EOF remains bounded/accounted but cannot authorize further writes. */
bool st_vmsendwindow_end_written(const st_vmsendwindow *);
/* One exactly associated peer drained claim only after EOF fully commits.
 * Reject early/duplicate acknowledgement and credit after acknowledgement.
 * Peer claim is not independently established delivery or resource cleanup. */
int st_vmsendwindow_accept_drained(st_vmsendwindow *);
bool st_vmsendwindow_peer_drained(const st_vmsendwindow *);
#endif
