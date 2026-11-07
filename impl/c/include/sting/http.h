/* http.h - non-blocking HTTP/1.1 client and TLS on the event loop.
 * Implemented in src/http.c (client), src/tls.c (OpenSSL via dlopen),
 * src/sse.c (Server-Sent Events framing).
 *
 * One st_http = one request on its own connection (Connection: close).
 * Everything runs on the loop thread except getaddrinfo, which runs on a
 * short-lived helper thread and comes back through st_loop_post.
 */
#ifndef STING_HTTP_H
#define STING_HTTP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "sting/base.h"
#include "sting/loop.h"

/* ---- TLS (src/tls.c) ----
 * OpenSSL 3 (.so on Linux, configured .dylib paths on Darwin) is loaded on
 * first use; the binary has no
 * link-time OpenSSL dependency. TLS 1.2+, SNI, hostname and chain
 * verification. Explicit SSL_CERT_DIR/SSL_CERT_FILE replace defaults (both
 * are loaded if set); otherwise Linux uses /etc/ssl/certs on demand and
 * Darwin uses OpenSSL's compiled default paths, not the macOS Keychain. */
typedef struct st_tls st_tls;

#define ST_IO_AGAIN (-2) /* would block: wait for st_tls_want() */

int st_tls_init(void);                          /* idempotent; -1 with st_err */
st_tls *st_tls_client(int fd, const char *host); /* NULL with st_err */
int st_tls_handshake(st_tls *t);                /* 0 done, ST_IO_AGAIN, -1 */
ssize_t st_tls_read(st_tls *t, void *p, size_t n);        /* >0, 0 = EOF, ST_IO_AGAIN, -1 */
ssize_t st_tls_write(st_tls *t, const void *p, size_t n); /* >0, ST_IO_AGAIN, -1 */
uint32_t st_tls_want(const st_tls *t);          /* ST_EV_READ or ST_EV_WRITE after ST_IO_AGAIN */
void st_tls_free(st_tls *t);                    /* does not close fd */
/* SHA-256 through the dlopen'ed libcrypto alone (no libssl, no CA
 * directory); -1 / NULL with st_err. Incremental form for streams. */
int st_sha256(const void *p, size_t n, uint8_t out[32]);
typedef struct st_sha256_ctx st_sha256_ctx;
st_sha256_ctx *st_sha256_new(void);
void st_sha256_update(st_sha256_ctx *h, const void *p, size_t n);
int st_sha256_final(st_sha256_ctx *h, uint8_t out[32]); /* then free it */
void st_sha256_free(st_sha256_ctx *h);
/* SHA-1, SHA-256 and SHA-512 the same way (-1 / NULL with st_err); out
 * holds st_digest_size(alg) bytes. st_digest_reset restarts a context. */
typedef enum { ST_SHA1, ST_SHA256, ST_SHA512 } st_digest_alg;
size_t st_digest_size(st_digest_alg alg);
int st_digest(st_digest_alg alg, const void *p, size_t n, uint8_t *out);
typedef struct st_digest_ctx st_digest_ctx;
st_digest_ctx *st_digest_new(st_digest_alg alg);
void st_digest_update(st_digest_ctx *h, const void *p, size_t n);
int st_digest_final(st_digest_ctx *h, uint8_t *out);
int st_digest_reset(st_digest_ctx *h);
void st_digest_free(st_digest_ctx *h);
/* RSA PKCS#1 v1.5 signature over a digest of alg, with a PEM
 * SubjectPublicKeyInfo key: 1 verifies, 0 does not, -1 with st_err. */
int st_rsa_verify(const char *pem, size_t pem_n, st_digest_alg alg, const uint8_t *digest, const uint8_t *sig,
		  size_t sig_n);
/* Ed25519 (RFC 8032) signature sig over msg[0..n) with a raw 32-byte
 * public key: 1 verifies, 0 does not (also for a key that is not a curve
 * point), -1 with st_err when libcrypto is unusable. */
int st_ed25519_verify(const uint8_t pub[32], const void *msg, size_t n, const uint8_t sig[64]);

/* ---- URLs ---- */
typedef struct {
	bool tls;
	char host[256];
	char port[8];
	const char *path; /* points into the parsed string; "/" when empty */
} st_url;
int st_url_parse(const char *url, st_url *out); /* http:// and https:// only */

/* ---- client ---- */
typedef struct st_http st_http;

typedef struct {
	const char *name, *value;
	size_t name_n, value_n;
} st_http_header;

typedef struct {
	int status;
	const st_http_header *headers; /* valid only during on_head */
	size_t n_headers;
} st_http_response;

/* Case-insensitive lookup; NULL when absent. */
const char *st_http_header_get(const st_http_response *r, const char *name, size_t *n);

/* How far a failed request got (for retry decisions, spec section 6). */
typedef enum {
	ST_HTTP_STAGE_CONNECT, /* nothing was sent */
	ST_HTTP_STAGE_SENT,    /* request (partly) sent, no response head */
	ST_HTTP_STAGE_BODY,    /* response head received */
} st_http_stage;

typedef struct {
	void *ud;
	/* Response head (final status, 1xx skipped). */
	void (*on_head)(void *ud, const st_http_response *r);
	/* Decoded body bytes (chunked framing removed). */
	void (*on_body)(void *ud, const char *p, size_t n);
	/* Exactly once unless cancelled: err NULL on a complete response. */
	void (*on_done)(void *ud, const char *err, st_http_stage stage);
} st_http_handler;

typedef struct {
	const char *method;     /* "GET", "POST" */
	const char *url;
	const char *headers;    /* extra "Name: value\r\n" lines, may be NULL */
	const char *body;       /* may be NULL */
	size_t body_n;
	/* Timeouts (ns); each failure ends the request with on_done(err). */
	int64_t idle_timeout_ns;    /* no byte for this long (after connecting); 0 = 300 s, <0 = none */
	int64_t connect_timeout_ns; /* resolve + connect + TLS; 0 = 30 s */
	int64_t head_timeout_ns;    /* response head, from the start; 0 = none */
	int64_t total_timeout_ns;   /* whole request, from the start; 0 = none */
} st_http_request;

/* err prefix of head/total/idle timeouts (connect failures have another). */
#define ST_HTTP_TIMEOUT "http: timeout: "

/* Copies everything in req. NULL with st_err for a bad URL. */
st_http *st_http_start(st_loop *l, const st_http_request *req, const st_http_handler *h);
/* Abort; no callback runs afterwards. Safe from inside callbacks. */
void st_http_cancel(st_http *h);
/* Stop / resume reading the response (backpressure). */
void st_http_pause(st_http *h, bool paused);

/* ---- Server-Sent Events (src/sse.c) ----
 * Feed raw body bytes; complete events are delivered with their event type
 * ("message" when absent) and data (multi-line data joined with "\n").
 * Comment lines and id/retry fields are ignored. Lines end in LF, CRLF or
 * CR. An event larger than max_event bytes is an error. */
typedef struct {
	void *ud;
	/* Return non-zero to stop parsing (st_sse_feed returns that value). */
	int (*on_event)(void *ud, const char *event, const char *data, size_t data_n);
	st_buf line, data;
	char event[64];
	size_t max_event;
	bool saw_cr, has_data;
} st_sse;

void st_sse_init(st_sse *s, size_t max_event, int (*on_event)(void *, const char *, const char *, size_t),
		 void *ud);
/* 0, the callback's non-zero return, or -1 with st_err (event too large). */
int st_sse_feed(st_sse *s, const char *p, size_t n);
void st_sse_free(st_sse *s);

#endif
