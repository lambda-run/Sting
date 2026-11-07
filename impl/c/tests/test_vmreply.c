#include "sting/vmreply.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)
static int nibble(char c)
{
	return c >= '0' && c <= '9' ? c-'0' : c >= 'a' && c <= 'f' ? c-'a'+10 : -1;
}
static bool unhex(st_buf *out, const char *s)
{
	size_t n = strlen(s);
	if (n % 2 || n > 2*(ST_VMREPLY_SIZE+1)) return false;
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
		st_buf p = {0}; st_vmreply r; uint8_t encoded[ST_VMREPLY_SIZE];
		bool ok = unhex(&p, line) && st_vmreply_decode(&r, (uint8_t *)p.p, p.n) == 0;
		if (ok && st_vmreply_encode(encoded, &r) < 0) return 2;
		if (!ok) puts("reject");
		else {
			fputs("accept\t", stdout);
			for (size_t i = 0; i < sizeof encoded; i++) printf("%02x", encoded[i]);
			putchar('\n');
		}
		st_buf_free(&p);
	}
	free(line); return ferror(stdin) ? 2 : 0;
}
typedef struct { char *name; bool accepted; st_buf p; } vector;
static vector vectors[100]; static size_t count;
static vector *find(const char *name)
{
	for (size_t i = 0; i < count; i++) if (!strcmp(name, vectors[i].name)) return &vectors[i];
	return NULL;
}
static void load(void)
{
	FILE *f = fopen("../../spec/vectors/vm-reply.tsv", "r");
	if (!f) { perror("vm-reply.tsv"); exit(2); }
	char *line = NULL; size_t cap = 0;
	while (getline(&line, &cap, f) >= 0) {
		if (line[0] == '#') continue;
		line[strcspn(line, "\r\n")] = 0;
		char *cursor = line, *name = strsep(&cursor, "\t"), *result = strsep(&cursor, "\t"), *source = strsep(&cursor, "\t"), *edit = strsep(&cursor, "\t");
		if (!edit || cursor || count == ST_ARRAY_LEN(vectors) || (strcmp(result, "ok") && strcmp(result, "bad"))) exit(2);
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
			if (*end || offset > ST_VMREPLY_SIZE+1) exit(2);
			if (!strcmp(one, "size")) {
				if (offset > v.p.n) { st_buf_grow(&v.p, offset-v.p.n); memset(v.p.p+v.p.n, 0, offset-v.p.n); }
				v.p.n = offset; v.p.p[v.p.n] = 0;
			} else {
				st_buf replacement = {0};
				if (!unhex(&replacement, value) || offset > v.p.n || replacement.n > v.p.n-offset) exit(2);
				memcpy(v.p.p+offset, replacement.p, replacement.n); st_buf_free(&replacement);
			}
		}
		vectors[count++] = v;
	}
	CHECK(!ferror(f)); fclose(f); free(line); CHECK(count >= 50);
}
static void decode_error(const uint8_t *p, size_t n)
{
	st_vmreply out, before; memset(&out, 0xa5, sizeof out); memcpy(&before, &out, sizeof out);
	CHECK(st_vmreply_decode(&out, p, n) < 0 && !memcmp(&out, &before, sizeof out));
	CHECK(!strcmp(st_errmsg(), "vmwire: invalid or unsupported broker reply"));
}
static void frame_error(const st_vmwire_header *h, const uint8_t *p, size_t n, const st_vmreply_expectation *e)
{
	st_vmreply out, before; memset(&out, 0xa5, sizeof out); memcpy(&before, &out, sizeof out);
	CHECK(st_vmreply_frame(&out, h, p, n, e) < 0 && !memcmp(&out, &before, sizeof out));
}
static void encode_error(const st_vmreply *r)
{
	uint8_t out[ST_VMREPLY_SIZE], before[ST_VMREPLY_SIZE];
	memset(out, 0xa5, sizeof out); memcpy(before, out, sizeof out);
	CHECK(st_vmreply_encode(out, r) < 0 && !memcmp(out, before, sizeof out));
}
static void cases(void)
{
	for (size_t i = 0; i < count; i++) {
		vector *v = &vectors[i]; st_vmreply r;
		if (!v->accepted) { decode_error((uint8_t *)v->p.p, v->p.n); continue; }
		if (st_vmreply_decode(&r, (uint8_t *)v->p.p, v->p.n) < 0) { CHECK(false); continue; }
		uint8_t p[ST_VMREPLY_SIZE]; CHECK(st_vmreply_encode(p, &r) == 0 && !memcmp(p, v->p.p, sizeof p));
		for (size_t k = 0; k < 16; k++) CHECK(r.binding.session[k] == 0x11 && r.binding.incarnation[k] == 0x22 && r.target[k] == 0x33);
		if (!strcmp(v->name, "exit")) CHECK(r.operation == ST_VMREQUEST_EXEC && r.phase == ST_VMREPLY_COMPLETED && r.outcome == ST_VMREPLY_SUCCESS && r.termination == ST_VMREPLY_EXITED && r.exit_code == 17);
		if (!strcmp(v->name, "diff")) CHECK(r.operation == ST_VMREQUEST_DIFF && r.files == 3 && r.bytes == 4096 && r.manifest[0] == 0x44);
		for (size_t n = 0; n < sizeof p; n++) decode_error(p, n);
		st_vmwire_header h = {ST_VMWIRE_REPLY, ST_VMREPLY_SIZE, 0, 17, 2};
		st_vmreply_expectation e = {.binding = r.binding, .operation = r.operation, .request = 17, .max_files = ST_VMREPLY_MAX_FILES, .max_bytes = INT64_MAX};
		memcpy(e.target, r.target, 16);
		st_vmreply decoded; CHECK(st_vmreply_frame(&decoded, &h, p, sizeof p, &e) == 0);
		st_vmreply_expectation bad[9]; for (size_t k = 0; k < ST_ARRAY_LEN(bad); k++) bad[k] = e;
		bad[0].binding.session[0] ^= 1; bad[1].binding.incarnation[0] ^= 1; bad[2].target[0] ^= 1;
		bad[3].operation = (uint8_t)(r.operation%4+1); bad[4].request++; memset(&bad[5], 0, sizeof bad[5]);
		bad[6].max_files++; bad[7].max_bytes++; bad[8].operation = 255;
		for (size_t k = 0; k < ST_ARRAY_LEN(bad); k++) frame_error(&h, p, sizeof p, &bad[k]);
		if (r.files) { st_vmreply_expectation b = e; b.max_files = r.files-1; frame_error(&h, p, sizeof p, &b); }
		if (r.bytes) { st_vmreply_expectation b = e; b.max_bytes = r.bytes-1; frame_error(&h, p, sizeof p, &b); }
		st_vmwire_header headers[5]; for (size_t k = 0; k < ST_ARRAY_LEN(headers); k++) headers[k] = h;
		headers[0].kind = ST_VMWIRE_REQUEST; headers[1].request = 0; headers[2].channel = 1; headers[3].sequence = 0; headers[4].length++;
		for (size_t k = 0; k < ST_ARRAY_LEN(headers); k++) {
			CHECK(st_vmreply_header(&headers[k]) < 0); frame_error(&headers[k], p, sizeof p, &e);
		}
		for (size_t k = 0; k < sizeof p; k++) for (unsigned bit = 0; bit < 8; bit++) {
			p[k] ^= (uint8_t)(1u << bit);
			st_vmreply mutated;
			if (st_vmreply_decode(&mutated, p, sizeof p) == 0) {
				uint8_t roundtrip[ST_VMREPLY_SIZE]; CHECK(st_vmreply_encode(roundtrip, &mutated) == 0 && !memcmp(roundtrip, p, sizeof p));
			} else decode_error(p, sizeof p);
			p[k] ^= (uint8_t)(1u << bit);
		}
		memset(p, 0, sizeof p); CHECK(decoded.operation == r.operation && decoded.files == r.files && decoded.manifest[0] == r.manifest[0]);
	}
	st_vmreply zero = {0}; uint8_t out[ST_VMREPLY_SIZE], before[ST_VMREPLY_SIZE];
	memset(out, 0xa5, sizeof out); memcpy(before, out, sizeof out);
	CHECK(st_vmreply_encode(out, &zero) < 0 && !memcmp(out, before, sizeof out));
	CHECK(st_vmreply_encode(out, NULL) < 0 && !memcmp(out, before, sizeof out));
	vector *v = find("exit"); st_vmreply base;
	if (!v || st_vmreply_decode(&base, (uint8_t *)v->p.p, v->p.n) < 0) { CHECK(false); return; }
	st_vmreply objects[15]; for (size_t k = 0; k < ST_ARRAY_LEN(objects); k++) objects[k] = base;
	memset(objects[0].binding.session, 0, 16); memset(objects[1].binding.incarnation, 0, 16); memset(objects[2].target, 0, 16);
	objects[3].operation = 0; objects[4].operation = 255; objects[5].phase = ST_VMREPLY_ACCEPTED; objects[6].phase = 3;
	objects[7].outcome = 0; objects[8].outcome = ST_VMREPLY_FAILED; objects[9].termination = 0;
	objects[10].termination = ST_VMREPLY_SIGNALED; objects[10].exit_code = 0; objects[10].signal = 65;
	objects[11].signal = 9; objects[12].files = 1; objects[13].bytes = 1; objects[14].manifest[0] = 1;
	for (size_t k = 0; k < ST_ARRAY_LEN(objects); k++) encode_error(&objects[k]);
	decode_error(NULL, 0); decode_error((uint8_t *)"x", SIZE_MAX);
	uint32_t lengths[] = {1, ST_VMREPLY_SIZE-1, ST_VMREPLY_SIZE+1, ST_VMWIRE_MAX_PAYLOAD};
	for (size_t k = 0; k < ST_ARRAY_LEN(lengths); k++) {
		st_vmwire_header h = {ST_VMWIRE_REPLY, lengths[k], 0, 17, 2};
		CHECK(st_vmreply_header(&h) < 0);
	}
}
int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "--check")) return peer();
	if (argc != 1) return 2;
	load(); cases();
	for (size_t i = 0; i < count; i++) { free(vectors[i].name); st_buf_free(&vectors[i].p); }
	if (!failures) printf("test_vmreply: ok (%zu shared vectors, fixed semantics, truncation, bit mutations, association, budgets and ownership)\n", count);
	return failures ? 1 : 0;
}
