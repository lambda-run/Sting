/* TLS 1.3 mutual authentication with exact peer pins; no system-root fallback.
 * Only standard OpenSSL primitives are used. No broker operations live here. */
#include "sting/vmtls.h"
#include "sting/base.h"
#include "sting/loop.h"
#include "openssl_platform.h"

#include <openssl/rand.h>
#include <dlfcn.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <openssl/ssl.h>
#include <openssl/pem.h>
#include <openssl/x509v3.h>
#include <openssl/err.h>
#include <openssl/crypto.h>

#define FN(name) static __typeof__(name) *p_##name
FN(OPENSSL_init_ssl); FN(TLS_method); FN(SSL_CTX_new); FN(SSL_CTX_free);
FN(SSL_CTX_ctrl); FN(SSL_CTX_set_options); FN(SSL_CTX_set_verify);
FN(SSL_CTX_set_num_tickets); FN(SSL_CTX_use_certificate); FN(SSL_CTX_use_PrivateKey);
FN(SSL_CTX_check_private_key); FN(SSL_CTX_get_cert_store); FN(SSL_CTX_set_alpn_select_cb);
FN(SSL_CTX_get0_param); FN(X509_VERIFY_PARAM_set_flags);
FN(SSL_new); FN(SSL_free); FN(SSL_set_fd); FN(SSL_set1_host); FN(SSL_ctrl);
FN(SSL_set_accept_state); FN(SSL_set_connect_state); FN(SSL_set_alpn_protos);
FN(SSL_do_handshake); FN(SSL_get_error); FN(SSL_get_verify_result); FN(SSL_version);
FN(SSL_get1_peer_certificate); FN(SSL_session_reused); FN(SSL_get0_alpn_selected);
FN(SSL_read); FN(SSL_write); FN(RAND_poll);
FN(BIO_new_mem_buf); FN(BIO_free); FN(PEM_read_bio_X509); FN(PEM_read_bio_PrivateKey);
FN(X509_free); FN(EVP_PKEY_free); FN(X509_STORE_add_cert); FN(X509_digest);
FN(X509_check_host); FN(EVP_sha256); FN(CRYPTO_memcmp); FN(ERR_clear_error);
FN(ERR_get_error); FN(ERR_error_string_n);
#undef FN

static pthread_once_t once = PTHREAD_ONCE_INIT;
static bool loaded;

static void load_symbols(void)
{
	void *crypto = dlopen(ST_OPENSSL_CRYPTO, RTLD_NOW | RTLD_LOCAL);
	void *ssl = crypto ? dlopen(ST_OPENSSL_SSL, RTLD_NOW | RTLD_LOCAL) : NULL;
	if (!ssl) return;
#define SYM(lib, name) do { *(void **)&p_##name = dlsym(lib, #name); if (!p_##name) return; } while (0)
	SYM(ssl, OPENSSL_init_ssl); SYM(ssl, TLS_method); SYM(ssl, SSL_CTX_new); SYM(ssl, SSL_CTX_free);
	SYM(ssl, SSL_CTX_ctrl); SYM(ssl, SSL_CTX_set_options); SYM(ssl, SSL_CTX_set_verify);
	SYM(ssl, SSL_CTX_set_num_tickets); SYM(ssl, SSL_CTX_use_certificate); SYM(ssl, SSL_CTX_use_PrivateKey);
	SYM(ssl, SSL_CTX_check_private_key); SYM(ssl, SSL_CTX_get_cert_store); SYM(ssl, SSL_CTX_set_alpn_select_cb);
	SYM(ssl, SSL_CTX_get0_param); SYM(crypto, X509_VERIFY_PARAM_set_flags);
	SYM(ssl, SSL_new); SYM(ssl, SSL_free); SYM(ssl, SSL_set_fd); SYM(ssl, SSL_set1_host); SYM(ssl, SSL_ctrl);
	SYM(ssl, SSL_set_accept_state); SYM(ssl, SSL_set_connect_state); SYM(ssl, SSL_set_alpn_protos);
	SYM(ssl, SSL_do_handshake); SYM(ssl, SSL_get_error); SYM(ssl, SSL_get_verify_result); SYM(ssl, SSL_version);
	SYM(ssl, SSL_get1_peer_certificate); SYM(ssl, SSL_session_reused); SYM(ssl, SSL_get0_alpn_selected);
	SYM(ssl, SSL_read); SYM(ssl, SSL_write); SYM(crypto, RAND_poll);
	SYM(crypto, BIO_new_mem_buf); SYM(crypto, BIO_free); SYM(crypto, PEM_read_bio_X509);
	SYM(crypto, PEM_read_bio_PrivateKey); SYM(crypto, X509_free); SYM(crypto, EVP_PKEY_free);
	SYM(crypto, X509_STORE_add_cert); SYM(crypto, X509_digest); SYM(crypto, X509_check_host);
	SYM(crypto, EVP_sha256); SYM(crypto, CRYPTO_memcmp); SYM(crypto, ERR_clear_error);
	SYM(crypto, ERR_get_error); SYM(crypto, ERR_error_string_n);
#undef SYM
	loaded = p_OPENSSL_init_ssl(OPENSSL_INIT_NO_LOAD_CONFIG, NULL) == 1;
}

struct st_vmtls {
	SSL_CTX *ctx;
	SSL *ssl;
	int fd;
	int64_t deadline;
	uint32_t want;
	uint8_t pin[32];
	char name[254];
	bool ready, failed, server;
	const char *alpn; /* immutable static local protocol pin */
	unsigned protocol;
};

static int fail(st_vmtls *t, const char *message)
{
	t->failed = true;
	if (t->fd >= 0) { close(t->fd); t->fd = -1; }
	if (loaded) p_ERR_clear_error();
	st_seterr("%s", message);
	return -1;
}

static bool valid_name(const char *p)
{
	if (!p) return false;
	size_t n = strnlen(p, 254), label = 0;
	if (!n || n > 253 || p[0] == '-' || p[n-1] == '-') return false;
	struct in_addr ip;
	if (inet_pton(AF_INET, p, &ip) == 1) return false;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)p[i];
		if (c == '.') {
			if (!label || label > 63 || p[i-1] == '-' || i+1 == n || p[i+1] == '-') return false;
			label = 0;
			continue;
		}
		if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
		label++;
	}
	return label && label <= 63;
}

static bool whitespace(unsigned char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static bool single_pem(const void *data, size_t n, const char *label)
{
	if (!data || !n || n > ST_VMTLS_MAX_PEM) return false;
	const unsigned char *p = data;
	while (n && whitespace(*p)) { p++; n--; }
	while (n && whitespace(p[n-1])) n--;
	char begin[64], end[64];
	int a = snprintf(begin, sizeof begin, "-----BEGIN %s-----", label);
	int b = snprintf(end, sizeof end, "-----END %s-----", label);
	if (a < 0 || b < 0 || (size_t)(a+b) >= n || memcmp(p, begin, (size_t)a) ||
	    memcmp(p+n-(size_t)b, end, (size_t)b)) return false;
	/* No PEM headers, nested blocks, garbage after the single object, or
	 * encrypted private-key prompting. DER decoding is OpenSSL's job. */
	for (size_t i = (size_t)a; i < n-(size_t)b; i++)
		if (!(whitespace(p[i]) || (p[i] >= 'A' && p[i] <= 'Z') || (p[i] >= 'a' && p[i] <= 'z') ||
		      (p[i] >= '0' && p[i] <= '9') || p[i] == '+' || p[i] == '/' || p[i] == '=')) return false;
	return true;
}

static int no_password(char *p, int n, int writing, void *ud)
{
	(void)p; (void)n; (void)writing; (void)ud;
	return 0;
}

static int select_alpn(SSL *ssl, const unsigned char **out, unsigned char *out_n,
		       const unsigned char *in, unsigned int n, void *ud)
{
	(void)ssl;
	const st_vmtls *t = ud;
	if (!t) return SSL_TLSEXT_ERR_ALERT_FATAL;
	size_t expected_n = strlen(t->alpn);
	while (n) {
		unsigned int k = *in++; n--;
		if (!k || k > n) break;
		if (k == expected_n && !memcmp(in, t->alpn, k)) {
			*out = in; *out_n = (unsigned char)k;
			return SSL_TLSEXT_ERR_OK;
		}
		in += k; n -= k;
	}
	return SSL_TLSEXT_ERR_ALERT_FATAL;
}

static st_vmtls *new_tls(int fd, bool server, const st_vmtls_identity *id, unsigned protocol)
{
	st_vmtls *t = st_xcalloc(1, sizeof *t);
	t->fd = fd;
	t->protocol = protocol;
	t->server = server;
	t->alpn = protocol == 2 ? ST_VMTLS2_ALPN : ST_VMTLS_ALPN;
	const char *error = "vmwire: invalid TLS identity or peer configuration";
	X509 *cert = NULL, *peer = NULL;
	EVP_PKEY *key = NULL;
	BIO *bio = NULL;
	pthread_once(&once, load_symbols);
	if (!loaded) { fprintf(stderr, "DBGvmtls !loaded pid=%d\n", getpid()); error = "vmwire: TLS runtime unavailable"; goto bad; }
	if (!id || !valid_name(id->peer_name) ||
	    !single_pem(id->certificate, id->certificate_n, "CERTIFICATE") ||
	    !single_pem(id->peer_certificate, id->peer_certificate_n, "CERTIFICATE") ||
	    !(single_pem(id->private_key, id->private_key_n, "PRIVATE KEY") ||
	      single_pem(id->private_key, id->private_key_n, "RSA PRIVATE KEY") ||
	      single_pem(id->private_key, id->private_key_n, "EC PRIVATE KEY"))) {
		fprintf(stderr, "DBGvmtls single_pem/name fail pid=%d\n", getpid());
		goto bad;
	}
	p_ERR_clear_error();
	bio = p_BIO_new_mem_buf(id->certificate, (int)id->certificate_n);
	if (!bio) goto bad;
	cert = p_PEM_read_bio_X509(bio, NULL, no_password, NULL);
	p_BIO_free(bio); bio = NULL;
	bio = p_BIO_new_mem_buf(id->private_key, (int)id->private_key_n);
	if (!bio) goto bad;
	key = p_PEM_read_bio_PrivateKey(bio, NULL, no_password, NULL);
	p_BIO_free(bio); bio = NULL;
	bio = p_BIO_new_mem_buf(id->peer_certificate, (int)id->peer_certificate_n);
	if (!bio) goto bad;
	peer = p_PEM_read_bio_X509(bio, NULL, no_password, NULL);
	p_BIO_free(bio); bio = NULL;
	unsigned int digest_n = 0;
	if (!cert || !key || !peer || p_X509_check_host(peer, id->peer_name, 0,
	    X509_CHECK_FLAG_NEVER_CHECK_SUBJECT | X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS, NULL) != 1 ||
	    !p_X509_digest(peer, p_EVP_sha256(), t->pin, &digest_n) || digest_n != sizeof t->pin) {
		fprintf(stderr, "DBGvmtls cert/key/peer fail cert=%p key=%p peer=%p pid=%d\n",
			(void *)cert, (void *)key, (void *)peer, getpid());
		goto bad;
	}
	strcpy(t->name, id->peer_name);
	/* Post-fork children inherit the parent's RNG state; re-seed so a forked
	 * helper's handshake generates fresh key material. */
	if (p_RAND_poll)
		p_RAND_poll();
	t->ctx = p_SSL_CTX_new(p_TLS_method());
	if (!t->ctx || !p_SSL_CTX_ctrl(t->ctx, SSL_CTRL_SET_MIN_PROTO_VERSION, TLS1_3_VERSION, NULL) ||
	    !p_SSL_CTX_ctrl(t->ctx, SSL_CTRL_SET_MAX_PROTO_VERSION, TLS1_3_VERSION, NULL) ||
	    !p_SSL_CTX_set_num_tickets(t->ctx, 0) || !p_SSL_CTX_use_certificate(t->ctx, cert) ||
	    !p_SSL_CTX_use_PrivateKey(t->ctx, key) || !p_SSL_CTX_check_private_key(t->ctx) ||
	    !p_X509_STORE_add_cert(p_SSL_CTX_get_cert_store(t->ctx), peer) ||
	    !p_X509_VERIFY_PARAM_set_flags(p_SSL_CTX_get0_param(t->ctx), X509_V_FLAG_PARTIAL_CHAIN)) {
		fprintf(stderr, "DBGvmtls SSL_CTX fail ctx=%p pid=%d\n", (void *)t->ctx, getpid());
		goto bad;
	}
	p_SSL_CTX_set_options(t->ctx, SSL_OP_NO_TICKET | SSL_OP_NO_RENEGOTIATION | SSL_OP_NO_COMPRESSION);
	p_SSL_CTX_ctrl(t->ctx, SSL_CTRL_SET_SESS_CACHE_MODE, SSL_SESS_CACHE_OFF, NULL);
	p_SSL_CTX_set_verify(t->ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, NULL);
	if (server) p_SSL_CTX_set_alpn_select_cb(t->ctx, select_alpn, t);
	t->ssl = p_SSL_new(t->ctx);
	int flags = fcntl(fd, F_GETFL), fdflags = fcntl(fd, F_GETFD);
	if (!t->ssl || flags < 0 || fdflags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
		fprintf(stderr, "DBGvmtls ssl/fcntl fail ssl=%p pid=%d\n", (void *)t->ssl, getpid());
		goto bad;
	}
	if (
	    fcntl(fd, F_SETFD, fdflags | FD_CLOEXEC) < 0 || !p_SSL_set_fd(t->ssl, fd) ||
	    !p_SSL_set1_host(t->ssl, t->name)) goto bad;
#if defined(__APPLE__)
	int one = 1;
	if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one) < 0) goto bad;
#endif
	if (server) p_SSL_set_accept_state(t->ssl);
	else {
		unsigned char alpn[256]; size_t alpn_n = strlen(t->alpn);
		alpn[0] = (unsigned char)alpn_n;
		memcpy(alpn+1, t->alpn, alpn_n);
		if (p_SSL_set_alpn_protos(t->ssl, alpn, (unsigned int)alpn_n+1) != 0 ||
		    !p_SSL_ctrl(t->ssl, SSL_CTRL_SET_TLSEXT_HOSTNAME, TLSEXT_NAMETYPE_host_name, t->name)) goto bad;
		p_SSL_set_connect_state(t->ssl);
	}
	t->deadline = st_mono_ns() + 5000000000LL;
	p_X509_free(cert); p_X509_free(peer); p_EVP_PKEY_free(key);
	return t;
bad:
	if (loaded) {
		p_BIO_free(bio); p_X509_free(cert); p_X509_free(peer); p_EVP_PKEY_free(key);
	}
	fail(t, error);
	st_vmtls_free(t);
	return NULL;
}

st_vmtls *st_vmtls_new(int fd, bool server, const st_vmtls_identity *id) { return new_tls(fd, server, id, 1); }
st_vmtls *st_vmtls2_new(int fd, bool server, const st_vmtls_identity *id) { return new_tls(fd, server, id, 2); }

static int again_or_fail(st_vmtls *t, int n)
{
	int e = p_SSL_get_error(t->ssl, n);
	if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
		t->want = e == SSL_ERROR_WANT_READ ? ST_EV_READ : ST_EV_WRITE;
		return ST_VMTLS_AGAIN;
	}
	char es[256] = "?";
	p_ERR_error_string_n(p_ERR_get_error(), es, sizeof es);
	fprintf(stderr, "DBGtls handshake n=%d err=%d verify=%ld ssl=%s pid=%d\n",
		n, e, p_SSL_get_verify_result(t->ssl), es, getpid());
	return fail(t, "vmwire: TLS peer authentication or transport failed");
}

/* OpenSSL's socket BIO can write alerts even from read/handshake. Darwin
 * uses SO_NOSIGPIPE; Linux blocks SIGPIPE only on this thread for the call,
 * consumes only a newly generated pending signal, then restores its mask.
 * Never replace a process-wide signal handler or leak masking across exec. */
static int perform(st_vmtls *t, int operation, void *p, int n)
{
#if !defined(__APPLE__)
	sigset_t set, old, pending;
	sigemptyset(&set); sigaddset(&set, SIGPIPE);
	if (pthread_sigmask(SIG_BLOCK, &set, &old) != 0) return -1;
	if (sigpending(&pending) < 0) {
		pthread_sigmask(SIG_SETMASK, &old, NULL);
		return -1;
	}
	bool existed = sigismember(&pending, SIGPIPE) == 1;
#endif
	p_ERR_clear_error(); errno = 0;
	int result = operation == 0 ? p_SSL_do_handshake(t->ssl) :
		operation == 1 ? p_SSL_read(t->ssl, p, n) : p_SSL_write(t->ssl, p, n);
#if !defined(__APPLE__)
	int saved = errno;
	if (!existed && sigismember(&old, SIGPIPE) != 1) {
		struct timespec zero = {0};
		while (sigtimedwait(&set, NULL, &zero) < 0 && errno == EINTR) {}
	}
	pthread_sigmask(SIG_SETMASK, &old, NULL);
	errno = saved;
#endif
	return result;
}

int st_vmtls_handshake(st_vmtls *t)
{
	if (t->failed) return fail(t, "vmwire: TLS connection failed");
	if (t->ready) return 0;
	if (st_mono_ns() >= t->deadline) return fail(t, "vmwire: TLS handshake deadline exceeded");
	int n = perform(t, 0, NULL, 0);
	if (st_mono_ns() >= t->deadline) return fail(t, "vmwire: TLS handshake deadline exceeded");
	if (n != 1) return again_or_fail(t, n);
	X509 *peer = p_SSL_get1_peer_certificate(t->ssl);
	uint8_t actual[32]; unsigned int size = 0, alpn_n = 0;
	const unsigned char *alpn = NULL;
	p_SSL_get0_alpn_selected(t->ssl, &alpn, &alpn_n);
	bool ok = peer && p_SSL_version(t->ssl) == TLS1_3_VERSION && !p_SSL_session_reused(t->ssl) &&
		p_SSL_get_verify_result(t->ssl) == X509_V_OK && alpn_n == strlen(t->alpn) &&
		!memcmp(alpn, t->alpn, alpn_n) && p_X509_check_host(peer, t->name, 0,
		X509_CHECK_FLAG_NEVER_CHECK_SUBJECT | X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS, NULL) == 1 &&
		p_X509_digest(peer, p_EVP_sha256(), actual, &size) && size == sizeof actual &&
		p_CRYPTO_memcmp(t->pin, actual, sizeof actual) == 0;
	p_X509_free(peer);
	if (!ok)
		fprintf(stderr, "DBGtls peer=%p v1_3=%d reused=%d verify=%ld alpn=%u host=%d pin=%d pid=%d\n",
			(void *)peer, peer && p_SSL_version(t->ssl) == TLS1_3_VERSION,
			peer && !p_SSL_session_reused(t->ssl),
			peer ? p_SSL_get_verify_result(t->ssl) : -1L, alpn_n,
			peer ? p_X509_check_host(peer, t->name, 0,
				X509_CHECK_FLAG_NEVER_CHECK_SUBJECT | X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS, NULL) : -1,
			peer ? p_CRYPTO_memcmp(t->pin, actual, sizeof actual) : -1, getpid());
	if (!ok) return fail(t, "vmwire: TLS peer authentication failed");
	t->ready = true;
	return 0;
}

int64_t st_vmtls_deadline(const st_vmtls *t) { return t->deadline; }
uint32_t st_vmtls_want(const st_vmtls *t) { return t->want; }
unsigned st_vmtls_protocol(const st_vmtls *t) { return t ? t->protocol : 0; }
int st_vmtls_role(const st_vmtls *t) { return t ? t->server : -1; }

int st_vmtls_authenticated_fd(const st_vmtls *t)
{
	return t && t->ready && !t->failed ? t->fd : -1;
}

ssize_t st_vmtls_read(st_vmtls *t, void *p, size_t n)
{
	if (!t->ready || t->failed) return fail(t, "vmwire: TLS is not authenticated");
	if (!n) return 0;
	int r = perform(t, 1, p, n > INT_MAX ? INT_MAX : (int)n);
	if (r > 0) return r;
	if (p_SSL_get_error(t->ssl, r) == SSL_ERROR_ZERO_RETURN) return 0;
	return again_or_fail(t, r);
}

ssize_t st_vmtls_write(st_vmtls *t, const void *p, size_t n)
{
	if (!t->ready || t->failed) return fail(t, "vmwire: TLS is not authenticated");
	if (!n) return 0;
	int r = perform(t, 2, (void *)p, n > INT_MAX ? INT_MAX : (int)n);
	return r > 0 ? r : again_or_fail(t, r);
}

void st_vmtls_free(st_vmtls *t)
{
	if (!t) return;
	if (loaded) { p_SSL_free(t->ssl); p_SSL_CTX_free(t->ctx); }
	if (t->fd >= 0) close(t->fd);
	free(t);
}
