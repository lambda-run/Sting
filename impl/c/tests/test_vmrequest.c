#include "sting/vmrequest.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)
static int nibble(char c)
{
	if (c >= '0' && c <= '9') return c-'0';
	if (c >= 'a' && c <= 'f') return c-'a'+10;
	return -1;
}
static bool unhex(st_buf *out, const char *s)
{
	size_t n = strlen(s);
	if (n % 2 || n > 2*(ST_VMREQUEST_PREFIX+ST_VMREQUEST_EXEC_MAX+1)) return false;
	for (size_t i = 0; i < n; i += 2) {
		int a = nibble(s[i]), b = nibble(s[i+1]);
		if (a < 0 || b < 0) return false;
		st_buf_putc(out, (char)((a << 4) | b));
	}
	return true;
}
static int peer(void)
{
	char *line = NULL; size_t cap = 0;
	while (getline(&line, &cap, stdin) >= 0) {
		line[strcspn(line, "\r\n")] = 0;
		st_buf p = {0}, encoded = {0}; st_vmrequest r;
		bool ok = unhex(&p, line) && st_vmrequest_decode(&r, (uint8_t *)p.p, p.n) == 0;
		if (ok && st_vmrequest_encode(&encoded, &r) < 0) return 2;
		if (!ok) puts("reject");
		else {
			fputs("accept\t", stdout);
			for (size_t i = 0; i < encoded.n; i++) printf("%02x", (unsigned char)encoded.p[i]);
			putchar('\n');
		}
		st_buf_free(&p); st_buf_free(&encoded);
	}
	free(line);
	return ferror(stdin) ? 2 : 0;
}

typedef struct { char *name; bool accepted; st_buf p; } vector;
static vector vectors[128]; static size_t vector_count;
static vector *find(const char *s)
{
	for (size_t i = 0; i < vector_count; i++) if (!strcmp(s, vectors[i].name)) return &vectors[i];
	return NULL;
}
static void load(void)
{
	FILE *f = fopen("../../spec/vectors/vm-request.tsv", "r");
	if (!f) { perror("vm-request.tsv"); exit(2); }
	char *line = NULL; size_t cap = 0;
	while (getline(&line, &cap, f) >= 0) {
		if (line[0] == '#') continue;
		line[strcspn(line, "\r\n")] = 0;
		char *cursor = line, *name = strsep(&cursor, "\t"), *result = strsep(&cursor, "\t"), *source = strsep(&cursor, "\t"), *edit = strsep(&cursor, "\t");
		if (!edit || cursor || vector_count == ST_ARRAY_LEN(vectors) || (strcmp(result, "ok") && strcmp(result, "bad"))) exit(2);
		vector v = {.name = st_xstrndup(name, strlen(name)), .accepted = !strcmp(result, "ok")};
		if (*source == '@') {
			vector *base = find(source+1); if (!base) exit(2);
			st_buf_put(&v.p, base->p.p, base->p.n);
		} else if (!unhex(&v.p, source)) exit(2);
		if (strcmp(edit, "-")) while (edit) {
			char *one = strsep(&edit, ";"), *value = strchr(one, '=');
			if (!value) exit(2);
			*value++ = 0;
			char *end; unsigned long offset = strtoul(!strcmp(one, "size") ? value : one, &end, 10);
			if (*end || offset > ST_VMREQUEST_PREFIX + ST_VMREQUEST_EXEC_MAX + 1) exit(2);
			if (!strcmp(one, "size")) {
				if (offset > v.p.n) { st_buf_grow(&v.p, offset-v.p.n); memset(v.p.p+v.p.n, 0, offset-v.p.n); }
				v.p.n = offset; v.p.p[v.p.n] = 0;
			} else {
				st_buf replacement = {0};
				if (!unhex(&replacement, value) || offset > v.p.n || replacement.n > v.p.n-offset) exit(2);
				memcpy(v.p.p+offset, replacement.p, replacement.n); st_buf_free(&replacement);
			}
		}
		vectors[vector_count++] = v;
	}
	CHECK(!ferror(f)); fclose(f); free(line);
	CHECK(vector_count >= 60);
}
static void unchanged_error(const uint8_t *p, size_t n)
{
	st_vmrequest out, before; memset(&out, 0xa5, sizeof out); memcpy(&before, &out, sizeof out);
	CHECK(st_vmrequest_decode(&out, p, n) < 0 && !memcmp(&out, &before, sizeof out));
	CHECK(!strcmp(st_errmsg(), "vmwire: invalid or unsupported broker request"));
}
static void invalid_object(st_vmrequest *r)
{
	st_buf out = {0}; st_buf_puts(&out, "sentinel"); char *p = out.p;
	CHECK(st_vmrequest_encode(&out, r) < 0 && out.p == p && out.n == 8 && !memcmp(out.p, "sentinel", 8));
	st_buf_free(&out);
}
static void policy(st_vmrequest *r)
{
	/* These fixed vector fixtures are synthetic locally known grants. A real
	 * dispatcher must never construct policy from a received request. */
	st_vmrequest_policy p = {.binding = r->binding, .allowed = (uint8_t)(1u << (r->operation-1)), .contract = {ST_VM_REQUIRED, 1u << 28, 64}};
	if (r->operation == ST_VMREQUEST_CREATE) {
		p.contract = r->body.create.contract;
		memcpy(p.project, r->body.create.project, 32); memcpy(p.environment, r->body.create.environment, 32);
	}
	if (r->operation == ST_VMREQUEST_DIFF) memcpy(p.baseline, r->body.baseline, 32);
	memcpy(p.target, r->target, 16);
	CHECK(st_vmrequest_check(r, &p) == 0);
	st_vmrequest_policy bad[8]; for (size_t i = 0; i < ST_ARRAY_LEN(bad); i++) bad[i] = p;
	bad[0].binding.session[0] ^= 1; bad[1].binding.incarnation[0] ^= 1; bad[2].target[0] ^= 1;
	bad[3].allowed = 0; bad[4].allowed = (uint8_t)(1u << (r->operation % 8)); bad[5].contract.pids = 0;
	bad[6].allowed ^= ST_VMREQUEST_ALL; memset(&bad[7], 0, sizeof bad[7]);
	for (size_t i = 0; i < ST_ARRAY_LEN(bad); i++) CHECK(st_vmrequest_check(r, &bad[i]) < 0);
	if (r->operation == ST_VMREQUEST_CREATE) {
		p.project[0] ^= 1; CHECK(st_vmrequest_check(r, &p) < 0); p.project[0] ^= 1;
		p.environment[0] ^= 1; CHECK(st_vmrequest_check(r, &p) < 0); p.environment[0] ^= 1;
		p.contract.memory++; CHECK(st_vmrequest_check(r, &p) < 0);
	}
	if (r->operation == ST_VMREQUEST_DIFF) { p.baseline[0] ^= 1; CHECK(st_vmrequest_check(r, &p) < 0); }
}
static void cases(void)
{
	for (size_t i = 0; i < vector_count; i++) {
		vector *v = &vectors[i]; st_vmrequest r;
		if (!v->accepted) { unchanged_error((uint8_t *)v->p.p, v->p.n); continue; }
		if (st_vmrequest_decode(&r, (uint8_t *)v->p.p, v->p.n) < 0) { CHECK(false); continue; }
		for (size_t k = 0; k < 16; k++) CHECK(r.binding.session[k] == 0x11 && r.binding.incarnation[k] == 0x22 && r.target[k] == 0x33);
		if (!strcmp(v->name, "exec")) {
			st_vmrequest_exec *e = &r.body.exec;
			CHECK(r.operation == ST_VMREQUEST_EXEC && e->input == 1 && e->output == 2 && e->error == 3 && e->pty == 0);
			CHECK(e->rows == 0 && e->cols == 0 && e->argc == 3 && e->envc == 2 && e->cwd.size == 3 && !memcmp(e->cwd.data, "src", 3));
			CHECK(e->argv[0].size == 9 && !memcmp(e->argv[0].data, "/bin/echo", 9) && e->argv[1].size == 2 && !memcmp(e->argv[1].data, "hi", 2) && e->argv[2].size == 0);
			CHECK(e->env[0].name.size == 1 && e->env[0].name.data[0] == 'A' && e->env[0].value.size == 3 && !memcmp(e->env[0].value.data, "one", 3));
			CHECK(e->env[1].name.size == 1 && e->env[1].name.data[0] == 'Z' && e->env[1].value.size == 0);
		}
		if (!strcmp(v->name, "pty")) CHECK(r.body.exec.input == 1 && r.body.exec.output == 2 && r.body.exec.error == 0 && r.body.exec.pty == 1 && r.body.exec.rows == 24 && r.body.exec.cols == 80);
		if (!strcmp(v->name, "create")) CHECK(r.body.create.contract.capabilities == ST_VM_REQUIRED && r.body.create.contract.memory == (1u << 28) && r.body.create.contract.pids == 64 && r.body.create.project[0] == 0x44 && r.body.create.environment[0] == 0x55);
		st_buf p = {0}; CHECK(st_vmrequest_encode(&p, &r) == 0 && p.n == v->p.n && !memcmp(p.p, v->p.p, p.n));
		policy(&r);
		for (size_t n = 0; n < v->p.n; n++) unchanged_error((uint8_t *)v->p.p, n);
		st_vmwire_header h = {ST_VMWIRE_REQUEST, (uint32_t)p.n, 0, 1, 3};
		CHECK(st_vmrequest_frame(&r, &h, (uint8_t *)p.p, p.n) == 0);
		st_vmwire_header bad[5]; for (size_t k = 0; k < ST_ARRAY_LEN(bad); k++) bad[k] = h;
		bad[0].kind = ST_VMWIRE_REPLY; bad[1].request = 0; bad[2].channel = 1; bad[3].length++; bad[4].sequence = 0;
		for (size_t k = 0; k < ST_ARRAY_LEN(bad); k++) {
			st_vmrequest before; memset(&r, 0xa5, sizeof r); memcpy(&before, &r, sizeof r);
			CHECK(st_vmrequest_frame(&r, &bad[k], (uint8_t *)p.p, p.n) < 0 && !memcmp(&r, &before, sizeof r));
		}
		for (size_t k = 0; k < p.n; k++) for (unsigned bit = 0; bit < 8; bit++) {
			p.p[k] ^= (char)(1u << bit);
			if (st_vmrequest_decode(&r, (uint8_t *)p.p, p.n) == 0) {
				st_buf roundtrip = {0}; CHECK(st_vmrequest_encode(&roundtrip, &r) == 0 && roundtrip.n == p.n && !memcmp(roundtrip.p, p.p, p.n)); st_buf_free(&roundtrip);
			}
			p.p[k] ^= (char)(1u << bit);
		}
		st_buf_free(&p);
	}
}
static void bounds(void)
{
	vector *v = find("exec"); st_vmrequest r, base;
	if (!v || st_vmrequest_decode(&base, (uint8_t *)v->p.p, v->p.n) < 0) { CHECK(false); return; }
	r = base; r.body.exec.argc = 0; invalid_object(&r);
	r = base; r.body.exec.argc = ST_VMREQUEST_ITEMS+1; invalid_object(&r);
	r = base; r.body.exec.envc = ST_VMREQUEST_ITEMS+1; invalid_object(&r);
	r = base; r.body.exec.argv[0].size = 0; invalid_object(&r);
	r = base; r.body.exec.argv[0].data = NULL; invalid_object(&r);
	r = base; r.body.exec.argv[0].size = SIZE_MAX; invalid_object(&r);
	r = base; r.operation = 0; invalid_object(&r);
	r = base; r.operation = 255; invalid_object(&r);
	uint8_t *text = st_xmalloc(ST_VMREQUEST_STRING+1); memset(text, 'x', ST_VMREQUEST_STRING+1);
	r = base; r.body.exec.cwd = (st_vmrequest_bytes){text, 256}; invalid_object(&r);
	r = base; r.body.exec.argv[0] = (st_vmrequest_bytes){text, ST_VMREQUEST_STRING+1}; invalid_object(&r);
	r = base; r.body.exec.cwd = (st_vmrequest_bytes){0}; r.body.exec.envc = 0; r.body.exec.argc = 5;
	r.body.exec.argv[0] = (st_vmrequest_bytes){text, 1};
	for (size_t i = 1; i <= 3; i++) r.body.exec.argv[i] = (st_vmrequest_bytes){text, ST_VMREQUEST_STRING};
	r.body.exec.argv[4] = (st_vmrequest_bytes){text, 32719};
	st_buf p = {0}; CHECK(st_vmrequest_encode(&p, &r) == 0 && p.n == ST_VMREQUEST_PREFIX + ST_VMREQUEST_EXEC_MAX);
	st_vmrequest decoded; CHECK(st_vmrequest_decode(&decoded, (uint8_t *)p.p, p.n) == 0 && decoded.body.exec.argv[4].size == 32719);
	CHECK(decoded.body.exec.argv[4].data >= (uint8_t *)p.p && decoded.body.exec.argv[4].data+32719 == (uint8_t *)p.p+p.n);
	r.body.exec.argv[4].size++; invalid_object(&r); st_buf_free(&p);
	r = base; r.body.exec.argc = ST_VMREQUEST_ITEMS; r.body.exec.envc = ST_VMREQUEST_ITEMS;
	char names[ST_VMREQUEST_ITEMS][5];
	for (size_t i = 0; i < ST_VMREQUEST_ITEMS; i++) {
		r.body.exec.argv[i] = (st_vmrequest_bytes){text, 1};
		snprintf(names[i], sizeof names[i], "V%03u", (unsigned)i);
		r.body.exec.env[i] = (st_vmrequest_env){{(uint8_t *)names[i], 4}, {0}};
	}
	CHECK(st_vmrequest_encode(&p, &r) == 0 && st_vmrequest_decode(&decoded, (uint8_t *)p.p, p.n) == 0);
	st_buf_free(&p);
	uint8_t path[4097]; size_t used = 0;
	memset(path, 'a', 64); used = 64;
	for (size_t i = 0; i < 63; i++) { path[used++] = '/'; memset(path+used, 'a', 63); used += 63; }
	CHECK(used == 4096);
	r = base; r.body.exec.cwd = (st_vmrequest_bytes){path, used}; r.body.exec.envc = 1;
	r.body.exec.env[0] = (st_vmrequest_env){{text, 255}, {0}};
	CHECK(st_vmrequest_encode(&p, &r) == 0 && st_vmrequest_decode(&decoded, (uint8_t *)p.p, p.n) == 0);
	st_buf_free(&p); r.body.exec.env[0].name.size++; invalid_object(&r);
	r.body.exec.envc = 0; path[used] = 'a'; r.body.exec.cwd.size++; invalid_object(&r);
	free(text);
	unchanged_error(NULL, 0); unchanged_error((const uint8_t *)"x", SIZE_MAX);
	uint32_t lengths[] = {1, ST_VMREQUEST_PREFIX-1, ST_VMREQUEST_PREFIX+ST_VMREQUEST_EXEC_MAX+1, ST_VMWIRE_MAX_PAYLOAD};
	for (size_t i = 0; i < ST_ARRAY_LEN(lengths); i++) {
		st_vmwire_header h = {ST_VMWIRE_REQUEST, lengths[i], 0, 1, 3};
		uint8_t raw[ST_VMWIRE_HEADER]; CHECK(st_vmwire_encode(raw, &h) == 0);
		CHECK(st_vmrequest_header(&h) < 0);
		CHECK(st_vmrequest_frame(&decoded, &h, (const uint8_t *)"x", lengths[i]) < 0);
	}
}
int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "--check")) return peer();
	if (argc != 1) return 2;
	load(); cases(); bounds();
	for (size_t i = 0; i < vector_count; i++) { free(vectors[i].name); st_buf_free(&vectors[i].p); }
	if (!failures) printf("test_vmrequest: ok (%zu shared vectors, truncation, bit mutations, bounds, policy and output ownership)\n", vector_count);
	return failures ? 1 : 0;
}
