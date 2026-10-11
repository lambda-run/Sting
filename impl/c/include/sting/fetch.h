/* fetch.h - blocking HTTP/1.1 GET client for the env pipeline (spec/env.md
 * section 7: "C: 8 keep-alive HTTP/1.1 connections per host").
 * Implemented in src/fetch.c.
 *
 * Callable from any number of threads at once. One process-wide pool keeps
 * at most ST_FETCH_CONNS connections per scheme://host:port (idle ones are
 * reused for 90 s); a caller blocks while all of them are busy. TLS goes
 * through the dlopen'ed OpenSSL of src/tls.c. Proxies come from the
 * environment like Go's http.ProxyFromEnvironment (HTTP_PROXY,
 * HTTPS_PROXY, NO_PROXY and their lowercase forms; http:// proxies).
 *
 * Error texts (st_errmsg after -1) are the system error as Go's
 * env/alpine sysError words it: the strerror text with a lowercase first
 * letter ("connection refused", "connection timed out"), "no such host",
 * "unexpected EOF", the TLS error, or the redirect error of the request.
 */
#ifndef STING_FETCH_H
#define STING_FETCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sting/base.h"
#include "sting/http.h"

#define ST_FETCH_CONNS 8

/* The final response (after redirects). Headers are valid only during
 * on_head. */
typedef struct {
	int status;
	const char *url; /* the URL that answered */
	const st_http_header *headers;
	size_t n_headers;
} st_fetch_head;

/* Case-insensitive header lookup; NULL when absent. */
const char *st_fetch_header(const st_fetch_head *h, const char *name, size_t *n);

typedef struct {
	const char *url;
	const char *headers; /* extra "Name: value\r\n" lines, may be NULL */
	/* Redirects (301, 302, 303, 307, 308 with Location) followed before
	 * the next one fails with redirect_error. Go's default client: 9 and
	 * "stopped after 10 redirects"; Sting's Nix source: 10 and "too many
	 * redirects". */
	int max_redirects;
	const char *redirect_error;
	void *ud;
	/* 0: deliver the body; 1: skip it; -1: abort (the callback set
	 * st_err). NULL delivers every body. */
	int (*on_head)(void *ud, const st_fetch_head *h);
	/* 0: continue; -1: abort (the callback set st_err). */
	int (*on_body)(void *ud, const void *p, size_t n);
} st_fetch_req;

#define ST_FETCH_ABORTED (-2)

/* GET: 0 when the whole response was received, -1 with st_err on a
 * transport failure, ST_FETCH_ABORTED when a callback aborted (st_err as
 * the callback left it). */
int st_fetch(const st_fetch_req *r);

/* GET of a small document: the body of a 200 response in *body (appended)
 * and 0; any other status is -1 with st_err "HTTP <status>" and *status
 * set (also on success; 0 on a transport failure). accept may be NULL. */
int st_fetch_doc(const char *url, const char *accept, int max_redirects, const char *redirect_error, st_buf *body,
		 int *status);

/* Closes the idle connections (tests). */
void st_fetch_reset(void);

#endif
