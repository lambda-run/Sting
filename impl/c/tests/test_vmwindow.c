#include "sting/vmwindow.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t number(const char *p)
{
	char *end; errno = 0;
	unsigned long long n = strtoull(p, &end, 10);
	if (!*p || *end || errno || n > UINT32_MAX) exit(2);
	return (uint32_t)n;
}
static char *trace(const char *limit, char *actions, bool sender)
{
	st_vmwindow *w = sender ? NULL : st_vmwindow_new(number(limit));
	st_vmsendwindow *s = sender ? st_vmsendwindow_new(number(limit)) : NULL;
	size_t size = strlen(actions)+2, used = 0;
	char *out = calloc(size, 1);
	if (!out) exit(2);
	out[used++] = (w || s) ? '1' : '0';
	char *one;
	while ((one = strsep(&actions, ","))) {
		bool ok;
		uint32_t n = one[1] ? number(one+1) : 0;
		if (sender) switch (*one) {
		case 'g': ok = st_vmsendwindow_grant(s, n) == 0; break;
		case 'p': ok = st_vmsendwindow_prepare(s, n) == 0; break;
		case 'c': ok = st_vmsendwindow_commit(s) == 0; break;
		case 'e': ok = st_vmsendwindow_end(s) == 0; break;
		case 'k': ok = st_vmsendwindow_accept_drained(s) == 0; break;
		case 'v': ok = st_vmsendwindow_peer_drained(s); break;
		case 'x': st_vmsendwindow_abort(s); ok = true; break;
		case 's': ok = st_vmsendwindow_end_written(s); break;
		default: exit(2);
		}
		else switch (*one) {
		case 'p': ok = st_vmwindow_prepare(w, n) == 0; break;
		case 'c': ok = st_vmwindow_commit(w) == 0; break;
		case 'a': ok = st_vmwindow_accept(w, n) == 0; break;
		case 'r': ok = st_vmwindow_release(w, n) == 0; break;
		case 'e': ok = st_vmwindow_end(w) == 0; break;
		case 'k': ok = st_vmwindow_prepare_drained(w) == 0; break;
		case 'j': ok = st_vmwindow_commit_drained(w) == 0; break;
		case 'v': ok = st_vmwindow_drained_written(w); break;
		case 'x': st_vmwindow_abort(w); ok = true; break;
		case 's': ok = st_vmwindow_settled(w); break;
		default: exit(2);
		}
		if (used+1 >= size) exit(2);
		out[used++] = ok ? '1' : '0';
	}
	st_vmwindow_free(w); st_vmsendwindow_free(s); return out;
}
static int run(bool peer, bool sender)
{
	FILE *f = peer ? stdin : fopen(sender ? "../../spec/vectors/vm-send-window.tsv" : "../../spec/vectors/vm-window.tsv", "r");
	if (!f) { perror("vm-window.tsv"); return 2; }
	char *line = NULL; size_t cap = 0, count = 0; int failed = 0;
	while (getline(&line, &cap, f) >= 0) {
		if (*line == '#') continue;
		line[strcspn(line, "\r\n")] = 0;
		if (!*line) continue;
		char *cursor = line, *name = peer ? "peer" : strsep(&cursor, "\t");
		char *limit = strsep(&cursor, "\t"), *actions = strsep(&cursor, "\t");
		char *expected = peer ? NULL : strsep(&cursor, "\t");
		if (!limit || !actions || cursor || (!peer && !expected)) return 2;
		char *out = trace(limit, actions, sender);
		if (peer) puts(out);
		else if (strcmp(out, expected)) { fprintf(stderr, "%s: got %s want %s\n", name, out, expected); failed = 1; }
		free(out); count++;
	}
	if (ferror(f)) failed = 1;
	free(line); if (!peer) fclose(f);
	if (!peer && count < (sender ? 47 : 50)) failed = 1;
	if (!peer && !failed) puts(sender ? "test_vmwindow: send traces ok" : "test_vmwindow: receive traces ok");
	return failed;
}
int main(int argc, char **argv)
{
	if (st_vmwindow_prepare_drained(NULL) == 0 || st_vmwindow_commit_drained(NULL) == 0 || st_vmwindow_drained_written(NULL) ||
	    st_vmsendwindow_accept_drained(NULL) == 0 || st_vmsendwindow_peer_drained(NULL)) return 1;
	if (argc == 1) { int a = run(false, false), b = run(false, true); return a || b; }
	if (argc == 2 && !strcmp(argv[1], "--peer")) return run(true, false);
	if (argc == 2 && !strcmp(argv[1], "--send-peer")) return run(true, true);
	return 2;
}
