#include "sting/vmhello2.h"
#include "sting/vmwire2.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)
typedef struct { char name[64]; bool accepted; size_t n; uint8_t p[ST_VMHELLO2_SIZE+1]; } vector;
static vector items[100]; static size_t item_count;
static int nibble(char c) { return c >= '0' && c <= '9' ? c-'0' : c >= 'a' && c <= 'f' ? c-'a'+10 : -1; }
static size_t unhex(uint8_t *out, const char *text)
{
	if (!strcmp(text, "-")) return 0;
	size_t n = strlen(text); if (n%2 || n > 2*(ST_VMHELLO2_SIZE+1)) exit(2);
	for (size_t i = 0; i < n; i += 2) {
		int a = nibble(text[i]), b = nibble(text[i+1]); if (a < 0 || b < 0) exit(2); out[i/2] = (uint8_t)(a*16+b);
	}
	return n/2;
}
static vector *find(const char *name)
{
	for (size_t i = 0; i < item_count; i++) if (!strcmp(items[i].name, name)) return &items[i];
	return NULL;
}
static size_t number(const char *text)
{
	char *end; unsigned long n = strtoul(text, &end, 10); if (!*text || *end || n > ST_VMHELLO2_SIZE+1) exit(2); return (size_t)n;
}
static void load(void)
{
	FILE *f = fopen("../../spec/vectors/vm-hello2.tsv", "r"); if (!f) { perror("vm-hello2.tsv"); exit(2); }
	char *line = NULL; size_t cap = 0;
	while (getline(&line, &cap, f) >= 0) {
		if (*line == '#') continue;
		line[strcspn(line, "\r\n")] = 0; if (!*line) continue;
		char *cursor = line, *name = strsep(&cursor, "\t"), *result = strsep(&cursor, "\t"), *source = strsep(&cursor, "\t"), *edit = strsep(&cursor, "\t");
		if (!edit || cursor || strlen(name) >= sizeof items[0].name || item_count == 100 || (strcmp(result, "accept") && strcmp(result, "reject"))) exit(2);
		vector v = {.accepted = !strcmp(result, "accept")}; strcpy(v.name, name);
		if (*source == '@') { vector *base = find(source+1); if (!base) exit(2); v.n = base->n; memcpy(v.p, base->p, v.n); }
		else v.n = unhex(v.p, source);
		if (strcmp(edit, "-")) while (edit) {
			char *one = strsep(&edit, ";"), *value = strchr(one, '='); if (!value) exit(2); *value++ = 0;
			if (!strcmp(one, "size")) {
				size_t n = number(value); if (n > v.n) memset(v.p+v.n, 0, n-v.n); v.n = n;
			} else {
				size_t offset = number(one); uint8_t p[ST_VMHELLO2_SIZE+1]; size_t n = unhex(p, value);
				if (offset > v.n || n > v.n-offset) exit(2);
				memcpy(v.p+offset, p, n);
			}
		}
		items[item_count++] = v;
	}
	CHECK(!ferror(f) && item_count == 49); fclose(f); free(line);
}
static bool roundtrip(const uint8_t *p, size_t n)
{
	st_vmhello2_message m, saved; memset(&m, 0xa5, sizeof m); memcpy(&saved, &m, sizeof m);
	if (st_vmhello2_decode(&m, p, n) < 0) { CHECK(!memcmp(&m, &saved, sizeof m)); return false; }
	uint8_t out[ST_VMHELLO2_SIZE];
	CHECK(st_vmhello2_encode(out, &m) == 0 && n == sizeof out && !memcmp(out, p, n));
	st_vmhello_message old;
	CHECK(st_vmhello_decode(&old, p, n) < 0 && st_vmhello_decode(&old, p, ST_VMHELLO_SIZE) < 0);
	return true;
}
static st_vmhello_binding binding(void)
{
	st_vmhello_binding b; memset(b.session, 0x11, 16); memset(b.incarnation, 0x22, 16); return b;
}
static st_vmhello2_contract required(void)
{
	return (st_vmhello2_contract){{ST_VM_REQUIRED, 1<<20, 128}, {131072, 65536, 3}};
}
static st_vmhello2_contract available(void)
{
	return (st_vmhello2_contract){{ST_VM_REQUIRED, 2<<20, 256}, {ST_VMWINDOWS_MAX_BYTES, ST_VMWINDOW_MAX, ST_VMWINDOWS_MAX_CHANNELS}};
}
static void pair(st_vmhello2 *c, st_vmhello2 *s)
{
	st_vmhello_binding b = binding(); st_vmhello2_contract r = required(), a = available(); uint8_t cn[32], sn[32];
	memset(cn, 0x33, sizeof cn); memset(sn, 0x44, sizeof sn);
	CHECK(st_vmhello2_client(c, &b, &r, cn) == 0 && st_vmhello2_server(s, &b, &a, sn) == 0);
	memset(&b, 0xa5, sizeof b); memset(&r, 0xa5, sizeof r); memset(&a, 0xa5, sizeof a); memset(cn, 0xa5, sizeof cn); memset(sn, 0xa5, sizeof sn);
}
static void offer(st_vmhello2 *c, st_vmhello2 *s)
{
	st_vmwire_header h; uint8_t p[ST_VMHELLO2_SIZE];
	CHECK(st_vmhello2_next(c, &h, p) == 1 && h.sequence == 1 && h.length == sizeof p);
	CHECK(st_vmhello2_sent(c) == 0 && st_vmhello2_receive(s, &h, p, sizeof p) == 0);
	memset(p, 0xa5, sizeof p);
}
static void changed(st_vmhello2_windows *w, unsigned field)
{
	switch (field) {
	case 0: w->aggregate_bytes++; break; case 1: w->aggregate_bytes--; break;
	case 2: w->channel_bytes++; break; case 3: w->channel_bytes--; break;
	case 4: w->channels++; break; case 5: w->channels--; break;
	}
}
static void unchanged_next(st_vmhello2 *model, int expected)
{
	st_vmwire_header h, saved; uint8_t p[ST_VMHELLO2_SIZE], before[sizeof p];
	memset(&h, 0xa5, sizeof h); memcpy(&saved, &h, sizeof h); memset(p, 0xa5, sizeof p); memcpy(before, p, sizeof p);
	CHECK(st_vmhello2_next(model, &h, p) == expected && !memcmp(&h, &saved, sizeof h) && !memcmp(p, before, sizeof p));
}
static void states(void)
{
	st_vmhello2 c, s; pair(&c, &s); st_vmwire_header h, saved_h; uint8_t p[ST_VMHELLO2_SIZE], saved_p[ST_VMHELLO2_SIZE];
	st_vmhello2_contract grant, saved_grant; memset(&grant, 0xa5, sizeof grant); memcpy(&saved_grant, &grant, sizeof grant);
	CHECK(st_vmhello2_agreement(&c, &grant) < 0 && !memcmp(&grant, &saved_grant, sizeof grant));
	unchanged_next(&s, 0);
	offer(&c, &s);
	unchanged_next(&c, 0);
	CHECK(st_vmhello2_next(&s, &h, p) == 1 && !st_vmhello2_ready(&c) && !st_vmhello2_ready(&s));
	CHECK(st_vmhello2_sent(&s) == 0 && st_vmhello2_receive(&c, &h, p, sizeof p) == 0); memset(p, 0xa5, sizeof p);
	unchanged_next(&s, 0);
	CHECK(st_vmhello2_next(&c, &h, p) == 1 && h.sequence == 2 && !st_vmhello2_ready(&c) && !st_vmhello2_ready(&s));
	CHECK(st_vmhello2_sent(&c) == 0 && st_vmhello2_ready(&c) && !st_vmhello2_ready(&s));
	CHECK(st_vmhello2_receive(&s, &h, p, sizeof p) == 0 && st_vmhello2_ready(&s));
	CHECK(st_vmhello2_agreement(&c, &grant) == 0 && grant.sandbox.memory == (1<<20) && grant.windows.aggregate_bytes == 131072 && grant.windows.channel_bytes == 65536 && grant.windows.channels == 3);
	CHECK(st_vmhello2_agreement(&s, &grant) == 0 && grant.windows.channels == 3);
	CHECK(st_vmhello2_receive(&s, &h, p, sizeof p) < 0 && !st_vmhello2_ready(&s) && st_vmhello2_sent(&s) < 0);
	for (unsigned confirmation = 0; confirmation < 2; confirmation++) for (unsigned field = 0; field < 6; field++) {
		pair(&c, &s); offer(&c, &s); CHECK(st_vmhello2_next(&s, &h, p) == 1 && st_vmhello2_sent(&s) == 0);
		st_vmhello2 *receiver = &c;
		if (confirmation) { CHECK(st_vmhello2_receive(&c, &h, p, sizeof p) == 0 && st_vmhello2_next(&c, &h, p) == 1); receiver = &s; }
		st_vmhello2_message m; CHECK(st_vmhello2_decode(&m, p, sizeof p) == 0); changed(&m.windows, field);
		CHECK(st_vmhello2_encode(p, &m) == 0 && st_vmhello2_receive(receiver, &h, p, sizeof p) < 0 && !st_vmhello2_ready(receiver) && st_vmhello2_sent(receiver) < 0);
	}
	for (unsigned field = 0; field < 7; field++) {
		st_vmhello_binding b = binding(); st_vmhello2_contract r = required(), a = available(); uint8_t nonce[32]; memset(nonce, 0x33, sizeof nonce);
		if (field == 0) a.sandbox.memory = r.sandbox.memory-1;
		if (field == 1) a.sandbox.pids = r.sandbox.pids-1;
		if (field == 2) r.sandbox.capabilities |= ST_VM_HOST_NO_SWAP;
		if (field == 3) a.windows = (st_vmhello2_windows){65536, 65536, 4};
		if (field == 4) a.windows = (st_vmhello2_windows){131072, 32768, 4};
		if (field == 5) a.windows = (st_vmhello2_windows){131072, 65536, 2};
		CHECK(st_vmhello2_client(&c, &b, &r, nonce) == 0); if (field == 6) b.session[0] ^= 1;
		memset(nonce, 0x44, sizeof nonce); CHECK(st_vmhello2_server(&s, &b, &a, nonce) == 0);
		CHECK(st_vmhello2_next(&c, &h, p) == 1 && st_vmhello2_sent(&c) == 0 && st_vmhello2_receive(&s, &h, p, sizeof p) < 0 && st_vmhello2_sent(&s) < 0);
	}
	for (unsigned stage = 0; stage < 3; stage++) {
		pair(&c, &s); st_vmhello2 *active = &c;
		if (stage) { offer(&c, &s); active = &s; }
		if (stage == 2) { CHECK(st_vmhello2_next(&s, &h, p) == 1 && st_vmhello2_sent(&s) == 0 && st_vmhello2_receive(&c, &h, p, sizeof p) == 0); active = &c; }
		CHECK(st_vmhello2_next(active, &h, p) == 1);
		memset(&h, 0xa5, sizeof h); memcpy(&saved_h, &h, sizeof h); memset(p, 0xa5, sizeof p); memcpy(saved_p, p, sizeof p);
		CHECK(st_vmhello2_next(active, &h, p) < 0 && !memcmp(&h, &saved_h, sizeof h) && !memcmp(p, saved_p, sizeof p));
		CHECK(st_vmhello2_sent(active) < 0 && !st_vmhello2_ready(active));
	}
	memset(&c, 0, sizeof c); CHECK(!st_vmhello2_ready(&c) && st_vmhello2_sent(&c) < 0 && !st_vmhello2_ready(NULL));
	CHECK(st_vmhello2_next(NULL, &h, p) < 0 && st_vmhello2_sent(NULL) < 0 && st_vmhello2_receive(NULL, &h, p, sizeof p) < 0);
	pair(&c, &s); CHECK(st_vmhello2_next(&c, &h, p) == 1); st_vmhello2_abort(&c);
	CHECK(st_vmhello2_sent(&c) < 0 && !st_vmhello2_ready(&c));
	for (unsigned field = 0; field < 8; field++) {
		st_vmhello_binding b = binding(); st_vmhello2_contract r = required(); uint8_t nonce[32]; memset(nonce, 0x33, sizeof nonce);
		if (field == 3) r.windows.channel_bytes = 0;
		if (field == 4) r.windows.aggregate_bytes = UINT64_MAX;
		if (field == 5) r.windows.channels = 0;
		if (field == 6) memset(&b, 0, sizeof b);
		if (field == 7) r.sandbox.capabilities = 0;
		CHECK(st_vmhello2_client(&c, field == 0 ? NULL : &b, field == 2 ? NULL : &r, field == 1 ? NULL : nonce) < 0);
		CHECK(st_vmhello2_server(&s, field == 0 ? NULL : &b, field == 2 ? NULL : &r, field == 1 ? NULL : nonce) < 0);
		CHECK(!st_vmhello2_ready(&c) && !st_vmhello2_ready(&s)); unchanged_next(&c, -1); unchanged_next(&s, -1);
	}
	/* Snapshot constructor inputs before resetting output, even when a caller
	 * stages binding/nonce bytes inside the new model's own storage. */
	memset(&c, 0, sizeof c); memset(&s, 0, sizeof s);
	c.base.message.binding = binding(); s.base.message.binding = binding();
	memset(c.base.message.client, 0x33, 32); memset(s.base.message.server, 0x44, 32);
	st_vmhello2_contract r = required(), a = available();
	CHECK(st_vmhello2_client(&c, &c.base.message.binding, &r, c.base.message.client) == 0);
	CHECK(st_vmhello2_server(&s, &s.base.message.binding, &a, s.base.message.server) == 0);
	offer(&c, &s);
	CHECK(st_vmhello2_next(&s, &h, p) == 1 && st_vmhello2_sent(&s) == 0 && st_vmhello2_receive(&c, &h, p, sizeof p) == 0);
	CHECK(st_vmhello2_next(&c, &h, p) == 1 && st_vmhello2_sent(&c) == 0 && st_vmhello2_receive(&s, &h, p, sizeof p) == 0);
	CHECK(st_vmhello2_ready(&c) && st_vmhello2_ready(&s));
}
static int transcript(bool server)
{
	st_vmhello2 c, s; pair(&c, &s); st_vmhello2 *local = server ? &s : &c; st_vmwire_decoder d = {0}; int result = 1;
	while (!st_vmhello2_ready(local)) {
		st_vmwire_header h; uint8_t p[ST_VMHELLO2_SIZE], raw[ST_VMWIRE_HEADER];
		int next = st_vmhello2_next(local, &h, p); if (next < 0) goto done;
		if (next) {
			if (st_vmwire2_encode(raw, &h) < 0 || fwrite(raw, 1, sizeof raw, stdout) != sizeof raw ||
			    fwrite(p, 1, sizeof p, stdout) != sizeof p || fflush(stdout) || st_vmhello2_sent(local) < 0) goto done;
			if (st_vmhello2_ready(local)) break;
		}
		if (fread(raw, 1, sizeof raw, stdin) != sizeof raw || st_vmwire2_decode(&h, raw, sizeof raw) < 0 || h.kind != ST_VMWIRE_HELLO || h.length != sizeof p) goto done;
		size_t used;
		if (st_vmwire2_feed(&d, raw, sizeof raw, &used) != 0 || used != sizeof raw || fread(p, 1, sizeof p, stdin) != sizeof p ||
		    st_vmwire2_feed(&d, p, sizeof p, &used) != 1 || used != sizeof p || st_vmhello2_receive(local, &d.header, d.payload, d.header.length) < 0) goto done;
	}
	st_vmhello2_contract grant; result = st_vmhello2_agreement(local, &grant) < 0 || grant.windows.channels != 3 || grant.windows.aggregate_bytes != 131072 || failures;
done:
	st_vmwire_free(&d); return result;
}
int main(int argc, char **argv)
{
	if (argc == 2 && (!strcmp(argv[1], "--client") || !strcmp(argv[1], "--server"))) return transcript(!strcmp(argv[1], "--server"));
	if (argc == 2 && !strcmp(argv[1], "--peer")) {
		char *line = NULL; size_t cap = 0;
		while (getline(&line, &cap, stdin) >= 0) {
			line[strcspn(line, "\r\n")] = 0; uint8_t p[ST_VMHELLO2_SIZE+1]; size_t n = unhex(p, line);
			if (!roundtrip(p, n)) puts("reject");
			else { fputs("accept\t", stdout); for (size_t i = 0; i < n; i++) printf("%02x", p[i]); putchar('\n'); }
		}
		free(line); return failures || ferror(stdin);
	}
	if (argc != 1) return 2;
	load();
	for (size_t v = 0; v < item_count; v++) {
		vector *one = &items[v]; CHECK(roundtrip(one->p, one->n) == one->accepted);
		if (one->accepted) {
			st_vmhello2_message m; CHECK(st_vmhello2_decode(&m, one->p, one->n) == 0); m.windows.channel_bytes = 0;
			uint8_t out[ST_VMHELLO2_SIZE], before[sizeof out]; memset(out, 0xa5, sizeof out); memcpy(before, out, sizeof out);
			CHECK(st_vmhello2_encode(out, &m) < 0 && !memcmp(out, before, sizeof out));
		}
		for (size_t cut = 0; cut < one->n; cut++) (void)roundtrip(one->p, cut);
		for (size_t i = 0; i < one->n; i++) for (unsigned bit = 0; bit < 8; bit++) {
			one->p[i] ^= (uint8_t)(1u << bit); (void)roundtrip(one->p, one->n); one->p[i] ^= (uint8_t)(1u << bit);
		}
	}
	states();
	if (!failures) puts("test_vmhello2: ok (49 shared vectors, mutation/truncation, exact budgets, write/phase/abort and ownership)");
	return failures ? 1 : 0;
}
