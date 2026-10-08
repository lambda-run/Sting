/* tls.c - TLS client over OpenSSL 3, loaded with dlopen on first use.
 *
 * Only headers are used at build time (for types and constants); every
 * OpenSSL function is resolved with dlsym, so `bin/sting` has no link-time
 * libssl/libcrypto dependency and a process that never speaks TLS never
 * maps them. Macros such as SSL_set_tlsext_host_name expand to SSL_ctrl
 * calls and are therefore written out against the resolved SSL_ctrl.
 */
#include "sting/http.h"

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#define FN(name) static __typeof__(name) *p_##name
FN(OPENSSL_init_ssl);
FN(TLS_client_method);
FN(SSL_CTX_new);
FN(SSL_CTX_ctrl);
FN(SSL_CTX_set_options);
FN(SSL_CTX_set_verify);
FN(SSL_CTX_load_verify_dir);
FN(SSL_new);
FN(SSL_free);
FN(SSL_set_fd);
FN(SSL_ctrl);
FN(SSL_set1_host);
FN(SSL_connect);
FN(SSL_read);
FN(SSL_write);
FN(SSL_get_error);
FN(SSL_get_verify_result);
FN(ERR_get_error);
FN(ERR_error_string_n);
FN(ERR_clear_error);
FN(X509_verify_cert_error_string);
FN(EVP_Digest);
FN(EVP_sha256);
FN(EVP_MD_CTX_new);
FN(EVP_MD_CTX_free);
FN(EVP_DigestInit_ex);
FN(EVP_DigestUpdate);
FN(EVP_DigestFinal_ex);
#undef FN

static SSL_CTX *ctx;
static char init_err[256];

struct st_tls {
	SSL *ssl;
	uint32_t want;
};

/* SSL_write on a socket BIO uses write(2), which raises SIGPIPE on a reset
 * connection. A no-op handler (not SIG_IGN) turns that into EPIPE here and,
 * unlike SIG_IGN or a blocked mask, is reset to the default by execve, so
 * child processes keep normal SIGPIPE behavior. */
static void sigpipe_noop(int sig)
{
	(void)sig;
}

static void catch_sigpipe(void)
{
	struct sigaction old;
	if (sigaction(SIGPIPE, NULL, &old) == 0 && old.sa_handler == SIG_DFL && !(old.sa_flags & SA_SIGINFO)) {
		struct sigaction sa = {.sa_handler = sigpipe_noop, .sa_flags = SA_RESTART};
		sigemptyset(&sa.sa_mask);
		sigaction(SIGPIPE, &sa, NULL);
	}
}

/* libcrypto alone, for digests: no libssl, no CA directory, so hashing
 * works wherever libcrypto.so.3 does. Once per process, thread-safe. */
static pthread_once_t crypto_once = PTHREAD_ONCE_INIT;
static char crypto_err[256];

static void load_crypto(void)
{
	void *crypto = dlopen("libcrypto.so.3", RTLD_NOW | RTLD_LOCAL);
	if (!crypto) {
		snprintf(crypto_err, sizeof crypto_err, "cannot load OpenSSL 3 (libcrypto.so.3): %s", dlerror());
		return;
	}
#define SYM(name)                                                                                  \
	do {                                                                                       \
		*(void **)&p_##name = dlsym(crypto, #name);                                        \
		if (!p_##name) {                                                                   \
			snprintf(crypto_err, sizeof crypto_err, "OpenSSL lacks %s", #name);        \
			return;                                                                    \
		}                                                                                  \
	} while (0)
	SYM(EVP_Digest);
	SYM(EVP_sha256);
	SYM(EVP_MD_CTX_new);
	SYM(EVP_MD_CTX_free);
	SYM(EVP_DigestInit_ex);
	SYM(EVP_DigestUpdate);
	SYM(EVP_DigestFinal_ex);
#undef SYM
}

static int crypto_init(void)
{
	pthread_once(&crypto_once, load_crypto);
	if (crypto_err[0]) {
		st_seterr("sha256: %s", crypto_err);
		return -1;
	}
	return 0;
}

static int load(void)
{
	/* OpenSSL 3.0.2 sonames on this host: /usr/lib/x86_64-linux-gnu/libssl.so.3, libcrypto.so.3. */
	void *crypto = dlopen("libcrypto.so.3", RTLD_NOW | RTLD_LOCAL);
	void *ssl = crypto ? dlopen("libssl.so.3", RTLD_NOW | RTLD_LOCAL) : NULL;
	if (!ssl) {
		snprintf(init_err, sizeof init_err, "tls: cannot load OpenSSL 3 (libssl.so.3): %s", dlerror());
		return -1;
	}
#define SYM(lib, name)                                                                             \
	do {                                                                                       \
		*(void **)&p_##name = dlsym(lib, #name);                                           \
		if (!p_##name) {                                                                   \
			snprintf(init_err, sizeof init_err, "tls: OpenSSL lacks %s", #name);       \
			return -1;                                                                 \
		}                                                                                  \
	} while (0)
	SYM(ssl, OPENSSL_init_ssl);
	SYM(ssl, TLS_client_method);
	SYM(ssl, SSL_CTX_new);
	SYM(ssl, SSL_CTX_ctrl);
	SYM(ssl, SSL_CTX_set_options);
	SYM(ssl, SSL_CTX_set_verify);
	SYM(ssl, SSL_CTX_load_verify_dir);
	SYM(ssl, SSL_new);
	SYM(ssl, SSL_free);
	SYM(ssl, SSL_set_fd);
	SYM(ssl, SSL_ctrl);
	SYM(ssl, SSL_set1_host);
	SYM(ssl, SSL_connect);
	SYM(ssl, SSL_read);
	SYM(ssl, SSL_write);
	SYM(ssl, SSL_get_error);
	SYM(ssl, SSL_get_verify_result);
	SYM(crypto, ERR_get_error);
	SYM(crypto, ERR_error_string_n);
	SYM(crypto, ERR_clear_error);
	SYM(crypto, X509_verify_cert_error_string);
	if (crypto_init() < 0) {
		snprintf(init_err, sizeof init_err, "tls: %s", st_errmsg());
		return -1;
	}
#undef SYM
	/* No config file, no error strings preloaded: smallest init. */
	if (!p_OPENSSL_init_ssl(OPENSSL_INIT_NO_LOAD_CONFIG, NULL)) {
		snprintf(init_err, sizeof init_err, "tls: OPENSSL_init_ssl failed");
		return -1;
	}
	ctx = p_SSL_CTX_new(p_TLS_client_method());
	if (!ctx) {
		snprintf(init_err, sizeof init_err, "tls: SSL_CTX_new failed");
		return -1;
	}
	p_SSL_CTX_ctrl(ctx, SSL_CTRL_SET_MIN_PROTO_VERSION, TLS1_2_VERSION, NULL);
	/* Bodies are framed by HTTP (content-length/chunked), so a peer that
	 * closes without close_notify is an EOF, not an error. */
	p_SSL_CTX_set_options(ctx, SSL_OP_IGNORE_UNEXPECTED_EOF | SSL_OP_NO_COMPRESSION);
	p_SSL_CTX_ctrl(ctx, SSL_CTRL_MODE,
		       SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER |
			       SSL_MODE_RELEASE_BUFFERS,
		       NULL);
	p_SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
	/* Hashed directory lookup: certificates are read per issuer hash when a
	 * chain needs them, never the whole bundle. */
	const char *dir = getenv("SSL_CERT_DIR");
	if (!dir || !*dir)
		dir = "/etc/ssl/certs";
	if (!p_SSL_CTX_load_verify_dir(ctx, dir)) {
		snprintf(init_err, sizeof init_err, "tls: cannot use CA directory %s", dir);
		return -1;
	}
	catch_sigpipe();
	return 0;
}

int st_tls_init(void)
{
	static int state; /* 0 untried, 1 ok, -1 failed */
	if (!state)
		state = load() == 0 ? 1 : -1;
	if (state < 0) {
		st_seterr("%s", init_err);
		return -1;
	}
	return 0;
}

static void set_ssl_err(const char *what, st_tls *t)
{
	unsigned long e = p_ERR_get_error();
	char buf[256] = "";
	if (e)
		p_ERR_error_string_n(e, buf, sizeof buf);
	long vr = t ? p_SSL_get_verify_result(t->ssl) : X509_V_OK;
	if (vr != X509_V_OK)
		st_seterr("tls: %s: certificate verify failed: %s", what, p_X509_verify_cert_error_string(vr));
	else if (e)
		st_seterr("tls: %s: %s", what, buf);
	else if (errno)
		st_seterr("tls: %s: %s", what, strerror(errno));
	else
		st_seterr("tls: %s: connection closed", what);
	p_ERR_clear_error();
}

st_tls *st_tls_client(int fd, const char *host)
{
	if (st_tls_init() < 0)
		return NULL;
	SSL *ssl = p_SSL_new(ctx);
	if (!ssl) {
		set_ssl_err("SSL_new", NULL);
		return NULL;
	}
	st_tls *t = st_xcalloc(1, sizeof *t);
	t->ssl = ssl;
	/* SNI (SSL_set_tlsext_host_name, tls1.h) and RFC 6125 host check. */
	if (!p_SSL_set_fd(ssl, fd) ||
	    !p_SSL_ctrl(ssl, SSL_CTRL_SET_TLSEXT_HOSTNAME, TLSEXT_NAMETYPE_host_name, (void *)host) ||
	    !p_SSL_set1_host(ssl, host)) {
		set_ssl_err("setup", NULL);
		st_tls_free(t);
		return NULL;
	}
	return t;
}

/* Map an SSL_* result: >0 passes through, else 0 EOF / ST_IO_AGAIN / -1. */
static int result(st_tls *t, int r, const char *what, bool eof_ok)
{
	if (r > 0)
		return r;
	int e = p_SSL_get_error(t->ssl, r);
	switch (e) {
	case SSL_ERROR_WANT_READ: t->want = ST_EV_READ; return ST_IO_AGAIN;
	case SSL_ERROR_WANT_WRITE: t->want = ST_EV_WRITE; return ST_IO_AGAIN;
	case SSL_ERROR_ZERO_RETURN:
		if (eof_ok)
			return 0;
		break;
	case SSL_ERROR_SYSCALL:
		if (eof_ok && !p_ERR_get_error() && errno == 0)
			return 0;
		break;
	default: break;
	}
	set_ssl_err(what, t);
	return -1;
}

int st_tls_handshake(st_tls *t)
{
	errno = 0;
	int r = result(t, p_SSL_connect(t->ssl), "handshake", false);
	return r > 0 ? 0 : r;
}

ssize_t st_tls_read(st_tls *t, void *p, size_t n)
{
	errno = 0;
	return result(t, p_SSL_read(t->ssl, p, n > INT32_MAX ? INT32_MAX : (int)n), "read", true);
}

ssize_t st_tls_write(st_tls *t, const void *p, size_t n)
{
	errno = 0;
	return result(t, p_SSL_write(t->ssl, p, n > INT32_MAX ? INT32_MAX : (int)n), "write", false);
}

uint32_t st_tls_want(const st_tls *t)
{
	return t->want;
}

void st_tls_free(st_tls *t)
{
	if (!t)
		return;
	p_SSL_free(t->ssl);
	free(t);
}

int st_sha256(const void *p, size_t n, uint8_t out[32])
{
	if (crypto_init() < 0)
		return -1;
	unsigned int len = 0;
	if (!p_EVP_Digest(p, n, out, &len, p_EVP_sha256(), NULL) || len != 32) {
		st_seterr("sha256: EVP_Digest failed");
		return -1;
	}
	return 0;
}

struct st_sha256_ctx {
	EVP_MD_CTX *md;
};

st_sha256_ctx *st_sha256_new(void)
{
	if (crypto_init() < 0)
		return NULL;
	EVP_MD_CTX *md = p_EVP_MD_CTX_new();
	if (!md || !p_EVP_DigestInit_ex(md, p_EVP_sha256(), NULL)) {
		p_EVP_MD_CTX_free(md);
		st_seterr("sha256: EVP_DigestInit_ex failed");
		return NULL;
	}
	st_sha256_ctx *h = st_xmalloc(sizeof *h);
	h->md = md;
	return h;
}

/* EVP_DigestUpdate on an initialised SHA-256 context cannot fail. */
void st_sha256_update(st_sha256_ctx *h, const void *p, size_t n)
{
	p_EVP_DigestUpdate(h->md, p, n);
}

int st_sha256_final(st_sha256_ctx *h, uint8_t out[32])
{
	unsigned int len = 0;
	if (!p_EVP_DigestFinal_ex(h->md, out, &len) || len != 32) {
		st_seterr("sha256: EVP_DigestFinal_ex failed");
		return -1;
	}
	return 0;
}

void st_sha256_free(st_sha256_ctx *h)
{
	if (!h)
		return;
	p_EVP_MD_CTX_free(h->md);
	free(h);
}
