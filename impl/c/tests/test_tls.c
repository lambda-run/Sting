/* Offline digest tests and concurrent native TLS initialization. */
#include "sting/http.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s (%s)\n", __FILE__, __LINE__, #c, st_errmsg()); failures++; } } while (0)

static void hex(const uint8_t *p, size_t n, char *out)
{
	static const char digits[] = "0123456789abcdef";
	for (size_t i = 0; i < n; i++) {
		out[2 * i] = digits[p[i] >> 4];
		out[2 * i + 1] = digits[p[i] & 15];
	}
	out[2 * n] = 0;
}

typedef struct { bool hash_first; int failed; } worker_input;

static void *worker(void *ud)
{
	worker_input *input = ud;
	int *failed = &input->failed;
	if (input->hash_first) {
		uint8_t out[32];
		if (st_sha256("abc", 3, out) < 0) { *failed = 1; return NULL; }
	}
	for (int i = 0; i < 100; i++) {
		uint8_t out[32];
		char encoded[65];
		if (st_tls_init() < 0 || st_sha256("abc", 3, out) < 0) { *failed = 1; return NULL; }
		hex(out, sizeof out, encoded);
		if (strcmp(encoded, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")) {
			*failed = 1;
			return NULL;
		}
	}
	return NULL;
}

static void invalid_trust(void)
{
	pid_t pid = fork();
	CHECK(pid >= 0);
	if (pid == 0) {
		setenv("SSL_CERT_FILE", "/nonexistent-sting-ca-file.pem", 1);
		unsetenv("SSL_CERT_DIR");
		uint8_t out[32];
		bool ok = st_tls_init() < 0 && strstr(st_errmsg(), "CA file") && st_sha256("abc", 3, out) == 0;
		/* Initialization failure must remain failure, not recover to defaults. */
		unsetenv("SSL_CERT_FILE");
		ok = ok && st_tls_init() < 0;
		_exit(ok ? 0 : 1);
	}
	int status = 0;
	CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "--missing-library")) {
		uint8_t out[32];
		CHECK(st_sha256("abc", 3, out) == -1 && strstr(st_errmsg(), "cannot load OpenSSL 3"));
		CHECK(st_tls_init() == -1 && strstr(st_errmsg(), "cannot load OpenSSL 3"));
		return failures ? 1 : 0;
	}
	unsetenv("SSL_CERT_DIR");
	unsetenv("SSL_CERT_FILE");
	invalid_trust();
	pthread_t threads[8];
	worker_input results[8] = {0};
	size_t started = 0;
	for (; started < ST_ARRAY_LEN(threads); started++) {
		results[started].hash_first = started % 2 == 0;
		if (pthread_create(&threads[started], NULL, worker, &results[started])) {
			CHECK(false);
			break;
		}
	}
	for (size_t i = 0; i < started; i++) {
		CHECK(pthread_join(threads[i], NULL) == 0);
		CHECK(results[i].failed == 0);
	}
	const char *expected[] = {
		"a9993e364706816aba3e25717850c26c9cd0d89d",
		"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
		"ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f"
	};
	for (st_digest_alg alg = ST_SHA1; alg <= ST_SHA512; alg++) {
		uint8_t out[64];
		char encoded[129];
		CHECK(st_digest(alg, "abc", 3, out) == 0);
		hex(out, st_digest_size(alg), encoded);
		CHECK(!strcmp(encoded, expected[alg]));
		st_digest_ctx *ctx = st_digest_new(alg);
		CHECK(ctx != NULL);
		if (!ctx) continue;
		for (int round = 0; round < 2; round++) {
			st_digest_update(ctx, "a", 1);
			st_digest_update(ctx, "bc", 2);
			CHECK(st_digest_final(ctx, out) == 0);
			hex(out, st_digest_size(alg), encoded);
			CHECK(!strcmp(encoded, expected[alg]));
			CHECK(st_digest_reset(ctx) == 0);
		}
		st_digest_free(ctx);
	}
	if (!failures) puts("test_tls: ok (native crypto, trust failure, 8 concurrent initializers)");
	return failures ? 1 : 0;
}
