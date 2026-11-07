#ifndef STING_VMTLS_H
#define STING_VMTLS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define ST_VMTLS_ALPN "sting-vmwire/1"
#define ST_VMTLS2_ALPN "sting-vmwire/2"
#define ST_VMTLS_MAX_PEM 65536
#define ST_VMTLS_AGAIN (-2)

/* Trusted bootstrap inputs, not peer-supplied trust or project configuration.
 * Never log the key or put it in tool argv/environment/project files. */
typedef struct {
	const void *certificate, *private_key, *peer_certificate;
	size_t certificate_n, private_key_n, peer_certificate_n;
	const char *peer_name;
} st_vmtls_identity;

typedef struct st_vmtls st_vmtls;

/* Takes ownership of fd, including on failure. Makes it nonblocking/CLOEXEC.
 * Distinct from the HTTP client's global/system-root TLS configuration.
 * Serialize all calls for one object on its owning loop/thread. */
st_vmtls *st_vmtls_new(int fd, bool server, const st_vmtls_identity *identity);
/* Explicit v2 ALPN only; same ownership/security rules, no fallback or v2 hello,
 * channel dispatch/exec enabled. Existing st_vmtls_new stays v1-only. */
st_vmtls *st_vmtls2_new(int fd, bool server, const st_vmtls_identity *identity);
/* 0 authenticated, AGAIN needs readiness, -1 terminal failure (fd closed).
 * Caller must schedule the monotonic deadline while pending, call handshake on
 * expiry and cancel that timer on success. A dormant, unscheduled object cannot
 * enforce its own timeout. vmtls_loop.h supplies an owning loop adapter. */
int st_vmtls_handshake(st_vmtls *t);
int64_t st_vmtls_deadline(const st_vmtls *t);
uint32_t st_vmtls_want(const st_vmtls *t); /* ST_EV_READ / ST_EV_WRITE */
/* Borrowed owned descriptor, only while authenticated and not failed. */
int st_vmtls_authenticated_fd(const st_vmtls *t);
/* Immutable local protocol pin (1/2) only after authentication; otherwise zero.
 * This is ALPN evidence, not application readiness or resource authority. */
unsigned st_vmtls_protocol(const st_vmtls *t);
/* Immutable local TLS role: 0 client, 1 server, -1 unauthenticated/failed/NULL.
 * Readiness must bind its role to this pin, not reassign it after authentication. */
int st_vmtls_role(const st_vmtls *t);
/* Application I/O before successful authentication fails closed. After AGAIN,
 * retry the same write bytes/buffer/length until it completes or fails. */
ssize_t st_vmtls_read(st_vmtls *t, void *p, size_t n);
ssize_t st_vmtls_write(st_vmtls *t, const void *p, size_t n);
/* Remove loop registrations/waits before free; closes the owned descriptor. */
void st_vmtls_free(st_vmtls *t);

#endif
