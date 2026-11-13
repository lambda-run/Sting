/* vmclient.h - the host frontend's synchronous client to a guest sandbox
 * broker over the private transport. Mirrors the Go internal/vmclient:
 * one authenticated v2 session owns a serialized admission exchange —
 * create/diff/destroy are direct admits, and each channel exec consumes
 * its session for the data phase, so a Conn admits at most one exec.
 * The async wire stack is driven internally through a per-conn st_loop. */
#ifndef STING_VMCLIENT_H
#define STING_VMCLIENT_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "sting/vmwire2.h"
#include "sting/vmrequest.h"
#include "sting/vmreply.h"
#include "sting/vmlease.h"
#include "sting/vmreceive.h"
#include "sting/vmtls.h"
#include "sting/vmwindows.h"
#include "sting/vmdata2.h"

#include "sting/base.h"

typedef struct st_vmclient st_vmclient;

/* Configuration for one broker connection: the unix socket to dial, the
 * TLS identity (client cert/key + peer pin), the trusted binding and the
 * policy contract. Mirrors vmclient.Config. */
typedef struct {
	const char *sock;              /* unix socket path */
	const st_vmtls_identity *identity;
	st_vmhello_binding binding;
	uint8_t target[16];
	uint8_t project[32], environment[32], baseline[32]; /* create/diff digests */
	uint32_t memory;
	uint32_t pids;
	uint32_t channel_budget;
	uint8_t allowed;               /* vmwire op bitmask */
} st_vmclient_config;

/* One exec's channel-data owner after an accepted admit with lanes. */
typedef struct st_vmexec st_vmexec;

/* Connect: dial sock, run the mutual-TLS + v2 hello exchange and mint the
 * serialized admission client. NULL on failure (st_err set). */
st_vmclient *st_vmclient_connect(const st_vmclient_config *cfg);
void st_vmclient_close(st_vmclient *);

/* Warm-session pool: take() checks out one serialized session for cfg's
 * deployment — a pooled authenticated conn when one is live and idle, else
 * a fresh connect. The deployment identity (socket, pinned TLS material,
 * binding, policy digests — everything but the per-sandbox target
 * instance) gates reuse, so a redeployed broker never receives a stale
 * session, and each checkout is exclusively owned until put(). put()
 * returns the conn to the bounded pool while its session is still live and
 * idle; a spent (exec'd) or fenced conn is closed instead. healthy()
 * reports that reusable state. Mirrors Go vmclient.Pool. */
st_vmclient *st_vmclient_take(const st_vmclient_config *cfg);
void st_vmclient_put(st_vmclient *);
int st_vmclient_healthy(st_vmclient *);

const st_vmhello_binding *st_vmclient_binding(const st_vmclient *);

/* Admit a non-channel op (create/diff/destroy) and receive its reply.
 * Returns the reply outcome; -1 fences the connection. */
int st_vmclient_admit(st_vmclient *, const st_vmrequest *, st_vmreply *out);

/* Admit an exec op: runs the admission with the given lanes, relinquishes
 * the session for the data phase and returns the exec owner. NULL on
 * failure. The exec's reply is read by st_vmexec_reply. */
st_vmexec *st_vmclient_exec(st_vmclient *, const st_vmrequest *,
	const st_vmwindows_channel *lanes, size_t nlanes);

/* Channel ops on the exec owner; each returns 0 or -1 fencing the owner. */
int st_vmexec_grant(st_vmexec *, uint32_t channel, uint32_t bytes);
bool st_vmexec_recv_room(st_vmexec *, uint32_t channel, uint32_t *);
int st_vmexec_send_data(st_vmexec *, uint32_t channel, const uint8_t *, size_t);
int st_vmexec_send_end(st_vmexec *, uint32_t channel);
int st_vmexec_send_drained(st_vmexec *, uint32_t channel);
/* Receive one channel frame into event; 0 ok, -1 fences the owner.
 * deadline == 0: the wire's receive fence; > 0: the caller's exact cap
 * (persistent execs bound far past the fence — e.g. the lease TTL). */
int st_vmexec_recv(st_vmexec *, st_vmdata2_event *event);
int st_vmexec_recv_deadline(st_vmexec *, st_vmdata2_event *event, int64_t deadline);
/* Non-fencing poll: 1 idle, 0 frame received, -1 fenced. */
int st_vmexec_poll(st_vmexec *, st_vmdata2_event *event);
bool st_vmexec_settled(const st_vmexec *);
/* Read the completion reply after settlement; outcome into reply. */
int st_vmexec_reply(st_vmexec *, st_vmreply *out);
/* The exec's transport fd, for polling alongside a local channel; -1 when
 * the data phase is gone. Readiness is advisory: TLS holds buffered state. */
int st_vmexec_fd(const st_vmexec *);
/* Outbox sends: stage a frame then let st_vmexec_poll/recv_deadline (or an
 * explicit st_vmexec_sendq_flush) write it opportunistically — never mix
 * with the synchronous send ops on one exec, which would jump the queue and
 * publish out of order. Staging runs the lane's prepare step like the sync
 * constructors; -1 fences the data owner. */
int st_vmexec_sendq_data(st_vmexec *, uint32_t channel, const uint8_t *, size_t);
int st_vmexec_sendq_end(st_vmexec *, uint32_t channel);
int st_vmexec_sendq_drained(st_vmexec *, uint32_t channel);
int st_vmexec_sendq_grant(st_vmexec *, uint32_t channel, uint32_t bytes);
int st_vmexec_sendq_signal(st_vmexec *, uint8_t signal);
/* Flush staged frames until the transport stalls: 1 pending, 0 empty, -1
 * fenced. Never blocks — safe to call every pump pass. */
int st_vmexec_sendq_flush(st_vmexec *);
/* Unsent outbox bytes, for local backpressure on feed loops. */
size_t st_vmexec_sendq_pending(const st_vmexec *);
void st_vmexec_close(st_vmexec *);

/* Capture-style convenience: exec a command, stream its stdout to out
 * (a st_buf), and return its reply outcome. */
#include "sting/base.h"
int st_vmclient_exec_capture(st_vmclient *, const st_vmrequest *,
	const st_vmwindows_channel *lanes, size_t nlanes, st_buf *out);

#endif
