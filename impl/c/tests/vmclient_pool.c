/* Warm-pool mechanics for the vmclient frontend: deployment-key coverage,
 * take-miss dialing, dead/expired reaping and put's close-or-pool gate.
 * A live pooled conn needs a real broker, so reuse semantics run under the
 * Go unit tests and the live Darwin smoke — this exercises everything a
 * single process can prove without one. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>
#include "../src/vmclient.c"

static int fails;
#define CHECK(cond, msg) do { \
	if (!(cond)) { fprintf(stderr, "FAIL %s:%d %s\n", __func__, __LINE__, msg); fails++; } \
} while (0)

static st_vmclient_config base_cfg(void)
{
	st_vmclient_config c;
	memset(&c, 0, sizeof c);
	c.sock = "/nonexistent/sting-vmclient-test.sock";
	static st_vmtls_identity id;
	static const uint8_t crt[] = "client-crt", key[] = "client-key", ca[] = "broker-crt";
	id.certificate = crt;          id.certificate_n = sizeof crt;
	id.private_key = key;          id.private_key_n = sizeof key;
	id.peer_certificate = ca;      id.peer_certificate_n = sizeof ca;
	id.peer_name = "broker.sting.invalid";
	c.identity = &id;
	c.binding.session[0] = 1;
	c.binding.incarnation[0] = 2;
	c.target[0] = 9;
	c.target[8] = 1; /* per-sandbox instance half — excluded from the key */
	c.project[0] = 3;
	c.environment[0] = 4;
	c.baseline[0] = 5;
	c.memory = 1u << 30;
	c.pids = 64;
	c.channel_budget = 3;
	c.allowed = ST_VMREQUEST_ALL;
	return c;
}

static int key_nonzero(const uint8_t k[32])
{
	for (int i = 0; i < 32; i++)
		if (k[i]) return 1;
	return 0;
}

static void test_key_deployment(void)
{
	st_vmclient_config c = base_cfg();
	uint8_t k1[32], k2[32];
	vmclient_key(&c, k1);
	CHECK(key_nonzero(k1), "empty key");
	vmclient_key(&c, k2);
	CHECK(!memcmp(k1, k2, 32), "key is not deterministic");
	/* The per-sandbox target instance must not enter the deployment key. */
	c.target[8] = 7;
	vmclient_key(&c, k2);
	CHECK(!memcmp(k1, k2, 32), "target instance leaked into pool key");
	/* The namespace high half, and every other deployment field, must. */
	c = base_cfg(); c.target[0] = 8;             vmclient_key(&c, k2); CHECK(memcmp(k1, k2, 32), "target namespace missing");
	c = base_cfg(); c.sock = "/tmp/other.sock";  vmclient_key(&c, k2); CHECK(memcmp(k1, k2, 32), "sock missing");
	c = base_cfg(); c.binding.session[3] = 9;    vmclient_key(&c, k2); CHECK(memcmp(k1, k2, 32), "binding missing");
	c = base_cfg(); c.binding.incarnation[4] = 9;vmclient_key(&c, k2); CHECK(memcmp(k1, k2, 32), "incarnation missing");
	c = base_cfg(); c.project[0] = 9;            vmclient_key(&c, k2); CHECK(memcmp(k1, k2, 32), "project missing");
	c = base_cfg(); c.environment[0] = 9;        vmclient_key(&c, k2); CHECK(memcmp(k1, k2, 32), "environment missing");
	c = base_cfg(); c.baseline[31] = 9;          vmclient_key(&c, k2); CHECK(memcmp(k1, k2, 32), "baseline missing");
	c = base_cfg(); c.memory++;                  vmclient_key(&c, k2); CHECK(memcmp(k1, k2, 32), "memory missing");
	c = base_cfg(); c.pids++;                    vmclient_key(&c, k2); CHECK(memcmp(k1, k2, 32), "pids missing");
	c = base_cfg(); c.channel_budget++;          vmclient_key(&c, k2); CHECK(memcmp(k1, k2, 32), "channel_budget missing");
	c = base_cfg(); c.allowed = 1;               vmclient_key(&c, k2); CHECK(memcmp(k1, k2, 32), "allowed missing");
	c = base_cfg();
	st_vmtls_identity alt = *c.identity;
	static const uint8_t other[] = "redeployed";
	alt.peer_certificate = other; alt.peer_certificate_n = sizeof other;
	c.identity = &alt;                           vmclient_key(&c, k2); CHECK(memcmp(k1, k2, 32), "peer cert missing");
}

static void test_take_miss_dials(void)
{
	st_vmclient_config c = base_cfg();
	CHECK(st_vmclient_take(&c) == NULL, "miss should dial; bogus sock fails");
	CHECK(vmclient_pool.n == 0, "pool should stay empty after a miss");
}

static void test_put_dead_closes(void)
{
	st_vmclient *c = calloc(1, sizeof *c); /* no session: not reusable */
	CHECK(c && !st_vmclient_healthy(c), "sessionless conn must be unhealthy");
	st_vmclient_put(c);                    /* closes and frees it */
	CHECK(vmclient_pool.n == 0, "dead conn must not pool");
	st_vmclient_put(NULL);                 /* no-op */
	CHECK(vmclient_pool.n == 0, "NULL put changed the pool");
}

static void test_take_reaps_dead_entry(void)
{
	st_vmclient_config c = base_cfg();
	uint8_t k[32];
	vmclient_key(&c, k);
	st_vmclient *dead = calloc(1, sizeof *dead);
	memcpy(vmclient_pool.idle[0].key, k, 32);
	vmclient_pool.idle[0].conn = dead;
	vmclient_pool.idle[0].deadline = INT64_MAX;
	vmclient_pool.n = 1;
	CHECK(st_vmclient_take(&c) == NULL, "dead entry should reap, then dial fails");
	CHECK(vmclient_pool.n == 0, "dead entry was not reaped");
}

static void test_take_reaps_expired_entry(void)
{
	st_vmclient *dead = calloc(1, sizeof *dead);
	vmclient_pool.idle[0].conn = dead;
	vmclient_pool.idle[0].deadline = 1; /* long past */
	vmclient_pool.n = 1;
	st_vmclient_config c = base_cfg();
	CHECK(st_vmclient_take(&c) == NULL, "expired entry should reap, then dial fails");
	CHECK(vmclient_pool.n == 0, "expired entry was not reaped");
}

int main(void)
{
	test_key_deployment();
	test_take_miss_dials();
	test_put_dead_closes();
	test_take_reaps_dead_entry();
	test_take_reaps_expired_entry();
	if (fails) {
		fprintf(stderr, "%d check(s) failed\n", fails);
		return 1;
	}
	puts("ok");
	return 0;
}
