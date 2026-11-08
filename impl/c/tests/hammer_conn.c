/* hammer_conn: reproduce the conn-death test_agent hits under load.
 * create → hammer st_vmclient_exec/recv/reply/close → destroy. Loads
 * deployment.json + TLS identity like backend_darwin.c. */
#include "sting/vmclient.h"
#include "sting/vmdata2.h"
#include "sting/vmreply.h"
#include "sting/vmtls.h"
#include "sting/vmwindows.h"
#include "sting/vmhello.h"
#include "sting/base.h"
#include "sting/json.h"
#include "sting/loop.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pwd.h>

static const char dep_file[] = "/.local/share/sting/vmvz/deployment.json";
static const char tls_root[] = "/.local/share/sting/vmvz/tls";

static char *load_file(const char *path, size_t *n)
{
	FILE *f = fopen(path, "rb");
	if (!f) return NULL;
	fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
	char *p = malloc((size_t)sz + 1);
	if (!p || fread(p, 1, (size_t)sz, f) != (size_t)sz) { fclose(f); free(p); return NULL; }
	p[sz] = 0; fclose(f); if (n) *n = (size_t)sz; return p;
}

static int unhex(const char *s, uint8_t *out, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		unsigned v;
		if (sscanf(s + 2*i, "%2x", &v) != 1) return -1;
		out[i] = (uint8_t)v;
	}
	return 0;
}

static void load_deployment(st_vmclient_config *cfg)
{
	const char *home = getenv("HOME");
	if (!home) home = getpwuid(getuid())->pw_dir;
	if (!home) return;
	char path[1100];
	snprintf(path, sizeof path, "%s%s", home, dep_file);
	size_t n; char *data = load_file(path, &n);
	if (!data) return;
	st_arena *a = st_arena_new(4096);
	st_json *j = st_json_parse(a, data, n);
	free(data);
	if (!j) { st_arena_free(a); return; }
	st_json *b = st_json_get(j, "binding");
	const char *sess = b ? st_json_get_str(b, "session") : NULL;
	const char *inc = b ? st_json_get_str(b, "incarnation") : NULL;
	const char *tgt = st_json_get_str(j, "target");
	const char *proj = st_json_get_str(j, "project");
	const char *env = st_json_get_str(j, "environment");
	const char *base = st_json_get_str(j, "baseline");
	if (sess && inc && tgt && proj && env && base)
		(void)(unhex(sess, cfg->binding.session, 16) +
		       unhex(inc, cfg->binding.incarnation, 16) +
		       unhex(tgt, cfg->target, 16) +
		       unhex(proj, cfg->project, 32) +
		       unhex(env, cfg->environment, 32) +
		       unhex(base, cfg->baseline, 32));
	st_arena_free(a);
}

static int load_identity(st_vmtls_identity *id)
{
	const char *home = getenv("HOME");
	if (!home) home = getpwuid(getuid())->pw_dir;
	if (!home) return -1;
	char path[1100]; size_t n;
	snprintf(path, sizeof path, "%s%s/client.crt", home, tls_root);
	id->certificate = load_file(path, &n); id->certificate_n = n;
	snprintf(path, sizeof path, "%s%s/client.key", home, tls_root);
	id->private_key = load_file(path, &n); id->private_key_n = n;
	snprintf(path, sizeof path, "%s%s/broker.crt", home, tls_root);
	id->peer_certificate = load_file(path, &n); id->peer_certificate_n = n;
	id->peer_name = "broker.sting.invalid";
	return (id->certificate && id->private_key && id->peer_certificate) ? 0 : -1;
}

static int admit(st_vmclient_config *cfg, uint8_t op)
{
	st_vmclient *c = st_vmclient_connect(cfg);
	if (!c) { fprintf(stderr, "%s connect: %s\n", op==1?"create":"destroy", st_errmsg()); return -1; }
	st_vmrequest req;
	memset(&req, 0, sizeof req);
	req.operation = op;
	req.binding = cfg->binding;
	memcpy(req.target, cfg->target, 16);
	if (op == ST_VMREQUEST_CREATE) {
		memcpy(req.body.create.project, cfg->project, 32);
		memcpy(req.body.create.environment, cfg->environment, 32);
		req.body.create.contract.capabilities = ST_VM_REQUIRED;
		req.body.create.flags = ST_VMCREATE_SHARE_NETNS;
		req.body.create.contract.memory = 1ULL << 30;
		req.body.create.contract.pids = 64;
	} else if (op == ST_VMREQUEST_DIFF) {
		memcpy(req.body.baseline, cfg->baseline, 32);
	}
	st_vmreply reply;
	int rc = st_vmclient_admit(c, &req, &reply);
	if (rc == 0 && reply.outcome != ST_VMREPLY_SUCCESS) {
		fprintf(stderr, "%s outcome=%u\n", op==1?"create":"destroy", reply.outcome);
		rc = -1;
	}
	st_vmclient_close(c);
	return rc;
}

int main(int argc, char **argv)
{
	static st_vmtls_identity id;
	if (load_identity(&id) < 0) { fprintf(stderr, "identity load failed\n"); return 1; }
	st_vmclient_config cfg;
	memset(&cfg, 0, sizeof cfg);
	cfg.sock = "/tmp/sting-vz.sock";
	cfg.identity = &id;
	cfg.allowed = 15u;
	load_deployment(&cfg);
	if (argc > 1) cfg.target[15] = (uint8_t)atoi(argv[1]);

	if (admit(&cfg, ST_VMREQUEST_CREATE) < 0) { fprintf(stderr, "create failed: %s\n", st_errmsg()); return 1; }
	fprintf(stderr, "create ok\n");

	static const st_vmwindows_channel lanes[3] = {
		{1, 65536, ST_VMWINDOWS_SEND},
		{2, ST_VMWINDOW_MAX, ST_VMWINDOWS_RECEIVE},
		{3, ST_VMWINDOW_MAX, ST_VMWINDOWS_RECEIVE},
	};
	int ok = 0, fail = 0;
	for (int i = 0; i < 200; i++) {
		st_vmclient *c = st_vmclient_connect(&cfg);
		if (!c) { fprintf(stderr, "[%d] connect: %s\n", i, st_errmsg()); fail++; continue; }
		st_vmrequest req;
		memset(&req, 0, sizeof req);
		req.operation = ST_VMREQUEST_EXEC;
		req.binding = cfg.binding;
		memcpy(req.target, cfg.target, 16);
		req.body.exec.input = 1; req.body.exec.output = 2; req.body.exec.error = 3;
		req.body.exec.argc = 3;
		static const char sh[] = "/bin/sh", cf[] = "-c", cmd[] = "head -c 100000 /dev/zero | wc -c";
		req.body.exec.argv[0] = (st_vmrequest_bytes){(const uint8_t *)sh, sizeof sh - 1};
		req.body.exec.argv[1] = (st_vmrequest_bytes){(const uint8_t *)cf, sizeof cf - 1};
		req.body.exec.argv[2] = (st_vmrequest_bytes){(const uint8_t *)cmd, sizeof cmd - 1};
		req.body.exec.cwd = (st_vmrequest_bytes){(const uint8_t *)"", 0};
		st_vmexec *ex = st_vmclient_exec(c, &req, lanes, 3);
		if (!ex) { fprintf(stderr, "[%d] exec: %s\n", i, st_errmsg()); st_vmclient_close(c); fail++; continue; }
		if (st_vmexec_grant(ex, 2, ST_VMWINDOW_MAX) < 0)
			fprintf(stderr, "[%d] grant2: %s\n", i, st_errmsg());
		if (st_vmexec_grant(ex, 3, ST_VMWINDOW_MAX) < 0)
			fprintf(stderr, "[%d] grant3: %s\n", i, st_errmsg());
		bool drained[4] = {0};
		uint64_t send_credit = 0;
		const char *payload = "cat /dev/zero | head -c 200000; echo hi";
		size_t plen = strlen(payload), poff = 0;
		bool fed_end = false;
		while (!st_vmexec_settled(ex)) {
			st_vmdata2_event ev;
			if (st_vmexec_recv_deadline(ex, &ev, st_mono_ns() + 3600LL*1000000000) < 0) {
				fprintf(stderr, "[%d] recv: %s\n", i, st_errmsg());
				break;
			}
			if (ev.kind == ST_VMWIRE2_CREDIT && ev.channel == 1) {
				send_credit += ev.credit;
				while (poff < plen && send_credit) {
					size_t n = plen - poff < send_credit ? plen - poff : (size_t)send_credit;
					if (st_vmexec_send_data(ex, 1, (const uint8_t*)payload + poff, n) < 0) break;
					poff += n; send_credit -= n;
				}
				if (poff == plen && !fed_end) { st_vmexec_send_end(ex, 1); fed_end = true; }
				continue;
			}
			if (ev.kind == ST_VMWIRE_DATA && ev.size && (ev.channel == 2 || ev.channel == 3)) {
				uint32_t room;
				if (st_vmexec_recv_room(ex, ev.channel, &room) && room)
					st_vmexec_grant(ex, ev.channel, room);
				continue;
			}
			if (ev.kind == ST_VMWIRE_END && ev.channel < 4 && !drained[ev.channel]) {
				drained[ev.channel] = true;
				st_vmexec_send_drained(ex, ev.channel);
			}
		}
		if (!fed_end) st_vmexec_send_end(ex, 1);
		st_vmreply reply;
		if (st_vmexec_reply(ex, &reply) < 0)
			fprintf(stderr, "[%d] reply: %s\n", i, st_errmsg());
		else if (reply.outcome != ST_VMREPLY_SUCCESS)
			fail++;
		else
			ok++;
		st_vmexec_close(ex);
		st_vmclient_close(c);
	}
	printf("hammer: ok=%d fail=%d\n", ok, fail);
	admit(&cfg, ST_VMREQUEST_DESTROY);
	return 0;
}
