#include "sting/vmwindows.h"
#include "vmwindows_private.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t number(const char *p, uint64_t max)
{
	char *end; errno = 0; unsigned long long n = strtoull(p, &end, 10);
	if (!*p || *end || errno || n > max) exit(2);
	return n;
}
static st_vmwindows_key key(void)
{
	st_vmwindows_key k = {0};
	memset(k.binding.session, 0x11, 16); memset(k.binding.incarnation, 0x22, 16); memset(k.target, 0x33, 16); k.request = 1; return k;
}
static uint8_t action_kind(char c)
{
	switch (c) {
	case 'p': return ST_VMWINDOWS_PREPARE_CREDIT;
	case 'c': return ST_VMWINDOWS_COMMIT_CREDIT;
	case 'a': return ST_VMWINDOWS_ACCEPT_DATA;
	case 'r': return ST_VMWINDOWS_RELEASE_DATA;
	case 'e': return ST_VMWINDOWS_RECEIVE_END;
	case 'g': return ST_VMWINDOWS_GRANT_CREDIT;
	case 'd': return ST_VMWINDOWS_PREPARE_DATA;
	case 'f': return ST_VMWINDOWS_PREPARE_END;
	case 'w': return ST_VMWINDOWS_COMMIT_WRITE;
	case 'h': return ST_VMWINDOWS_PREPARE_DRAINED;
	case 'j': return ST_VMWINDOWS_COMMIT_DRAINED;
	case 'k': return ST_VMWINDOWS_ACCEPT_DRAINED;
	default: return 0;
	}
}
static char *trace(char **f)
{
	st_vmwindows_key input = key(); input.request = number(f[2], UINT64_MAX);
	if (!strcmp(f[1], "session")) memset(input.binding.session, 0, 16);
	else if (!strcmp(f[1], "incarnation")) memset(input.binding.incarnation, 0, 16);
	else if (!strcmp(f[1], "target")) memset(input.target, 0, 16);
	else if (strcmp(f[1], "ok") && strcmp(f[1], "nil")) exit(2);
	st_vmwindows_key original = input;
	st_vmwindows_channel channels[65] = {0}; size_t count = 0;
	if (*f[4] == '@') {
		char *text = f[4]+1, *capacity_text = strchr(text, '/'); uint32_t capacity = 1;
		if (capacity_text) { *capacity_text++ = 0; capacity = (uint32_t)number(capacity_text, UINT32_MAX); }
		count = (size_t)number(text, 65);
		for (size_t i = 0; i < count; i++) channels[i] = (st_vmwindows_channel){(uint32_t)i+1, capacity, (uint8_t)(i%2+1)};
	} else if (strcmp(f[4], "-")) {
		char *cursor = f[4], *one;
		while ((one = strsep(&cursor, ","))) {
			char *a = strsep(&one, "/"), *b = strsep(&one, "/"), *c = strsep(&one, "/");
			if (!c || one || count == 65) exit(2);
			channels[count++] = (st_vmwindows_channel){(uint32_t)number(a, UINT32_MAX), (uint32_t)number(c, UINT32_MAX), (uint8_t)number(b, UINT8_MAX)};
		}
	}
	st_vmwindows *w = st_vmwindows_new(!strcmp(f[1], "nil") ? NULL : &input, number(f[3], UINT64_MAX), channels, count);
	size_t size = strlen(f[5])+2, used = 0; char *out = calloc(size, 1);
	if (!out) exit(2);
	out[used++] = w ? '1' : '0';
	char *cursor = f[5], *one;
	while ((one = strsep(&cursor, ","))) {
		bool ok;
		if (!strcmp(one, "s")) ok = st_vmwindows_locally_ended(w);
		else if (!strcmp(one, "v")) ok = st_vmwindows_channels_settled(w);
		else if (!strcmp(one, "x")) { st_vmwindows_abort(w); ok = true; }
		else if (!strcmp(one, "o")) { memset(channels, 0xa5, sizeof channels); memset(&input, 0xa5, sizeof input); ok = true; }
		else {
			char *a = strsep(&one, ":"), *b = strsep(&one, ":"), *c = strsep(&one, ":"), *d = strsep(&one, ":");
			if (!c || one || strlen(b) != 1 || (d && strlen(d) != 1)) exit(2);
			st_vmwindows_key k = original;
			if (d) switch (*d) {
			case 'b': k.binding.session[0] ^= 1; break;
			case 'i': k.binding.incarnation[0] ^= 1; break;
			case 't': k.target[0] ^= 1; break;
			case 'q': k.request ^= 1; break;
			case 'n': break;
			default: exit(2);
			}
			ok = st_vmwindows_step(w, d && *d == 'n' ? NULL : &k, (uint32_t)number(a, UINT32_MAX), action_kind(*b), (uint32_t)number(c, UINT32_MAX)) == 0;
		}
		if (used+1 >= size) exit(2);
		out[used++] = ok ? '1' : '0';
	}
	st_vmwindows_free(w); return out;
}
static int all_lanes(void)
{
	for (size_t count = 1; count <= ST_VMWINDOWS_MAX_CHANNELS; count++) {
		st_vmwindows_key k = key(); st_vmwindows_channel c[ST_VMWINDOWS_MAX_CHANNELS];
		for (size_t i = 0; i < count; i++) c[i] = (st_vmwindows_channel){(uint32_t)i+1, 65536, (uint8_t)(i%2+1)};
		st_vmwindows *w = st_vmwindows_new(&k, count*65536, c, count);
		if (!w) return 1;
		for (size_t i = 0; i < count; i++) {
			const char *actions = i%2 ? "gdwfw" : "pcaer";
			for (size_t j = 0; j < 5; j++) {
				uint8_t action = action_kind(actions[j]);
				uint32_t n = strchr("pgdar", actions[j]) ? 65536 : 0;
				if (st_vmwindows_locally_ended(w) || st_vmwindows_step(w, &k, (uint32_t)i+1, action, n) < 0) { st_vmwindows_free(w); return 1; }
			}
		}
		bool ok = st_vmwindows_locally_ended(w) && !st_vmwindows_channels_settled(w);
		for (size_t i = 0; i < count; i++) {
			const char *actions = i%2 ? "k" : "hj";
			for (size_t j = 0; actions[j]; j++) {
				ok &= !st_vmwindows_channels_settled(w) && st_vmwindows_step(w, &k, (uint32_t)i+1, action_kind(actions[j]), 0) == 0;
			}
		}
		ok &= st_vmwindows_channels_settled(w);
		st_vmwindows_abort(w); st_vmwindows_abort(w);
		ok &= !st_vmwindows_locally_ended(w) && !st_vmwindows_channels_settled(w) && st_vmwindows_step(w, &k, 1, ST_VMWINDOWS_RECEIVE_END, 0) < 0;
		st_vmwindows_free(w); if (!ok) return 1;
	}
	return 0;
}
static int lane_snapshot(void)
{
	st_vmwindows_key k = key();
	st_vmwindows_channel c[] = {{1, 3, ST_VMWINDOWS_RECEIVE}, {2, 5, ST_VMWINDOWS_SEND}, {3, 7, ST_VMWINDOWS_RECEIVE}};
	st_vmwindows *w = st_vmwindows_new(&k, 15, c, 3);
	if (!w) return 1;
	int failed = 0;
	for (size_t i = 0; i < 3; i++) {
		uint8_t dir = 0; uint32_t limit = 0;
		if (!st_vmwindows_lane(w, c[i].id, &dir, &limit) || dir != c[i].direction || limit != c[i].capacity) failed = 1;
	}
	uint8_t dir = 0x5a; uint32_t limit = 0x5a5a5a5a;
	if (st_vmwindows_lane(w, 4, &dir, &limit) || dir != 0x5a || limit != 0x5a5a5a5a) failed = 1;
	if (st_vmwindows_lane(w, 0, &dir, &limit) || st_vmwindows_lane(w, 1, NULL, &limit) ||
	    st_vmwindows_lane(w, 1, &dir, NULL) || st_vmwindows_lane(NULL, 1, &dir, &limit)) failed = 1;
	st_vmwindows_abort(w);
	if (st_vmwindows_lane(w, 1, &dir, &limit)) failed = 1;
	st_vmwindows_free(w);
	return failed;
}
int main(int argc, char **argv)
{
	bool peer = argc == 2 && !strcmp(argv[1], "--peer");
	if (argc != 1 && !peer) return 2;
	FILE *input = peer ? stdin : fopen("../../spec/vectors/vm-windows.tsv", "r");
	if (!input) { perror("vm-windows.tsv"); return 2; }
	char *line = NULL; size_t cap = 0, count = 0; int failed = 0;
	while (getline(&line, &cap, input) >= 0) {
		if (*line == '#') continue;
		line[strcspn(line, "\r\n")] = 0;
		if (!*line) continue;
		char *cursor = line, *f[7];
		for (size_t i = 0; i < 7; i++) { f[i] = strsep(&cursor, "\t"); if (!f[i]) return 2; }
		if (cursor) return 2;
		char *out = trace(f);
		if (peer) puts(out);
		else if (strcmp(out, f[6])) { fprintf(stderr, "%s: got %s want %s\n", f[0], out, f[6]); failed = 1; }
		free(out); count++;
	}
	if (ferror(input)) failed = 1;
	free(line); if (!peer) fclose(input);
	if (!peer && (count < 58 || all_lanes() || lane_snapshot())) failed = 1;
	if (!peer && !failed) puts("test_vmwindows: ok (aggregate plan, exact association, direction, ownership, immutable lane snapshots and all-lane settlement)");
	return failed;
}
