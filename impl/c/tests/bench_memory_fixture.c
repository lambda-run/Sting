/* Actual benchmark sampler and JSON emitter; dead stripping excludes other
 * workloads, not stub implementations. Not a complete native application. */
#include <errno.h>
#include <stdbool.h>
#include <string.h>
#include <sys/utsname.h>
#include <unistd.h>

static int fault;
static int fixture_uname(struct utsname *u)
{
	if (fault == 1 || fault == 2) {
		if (fault == 2) memset(u, 0xa5, sizeof *u); /* no accidental NUL */
		errno = EIO;
		return -1;
	}
	return uname(u);
}
static long fixture_sysconf(int name)
{
	if (name == _SC_NPROCESSORS_ONLN && (fault == 3 || fault == 4)) {
		errno = EINVAL;
		return fault == 3 ? -1 : 0;
	}
	return sysconf(name);
}
#define uname(...) fixture_uname(__VA_ARGS__)
#define sysconf(...) fixture_sysconf(__VA_ARGS__)
#include "../src/bench.c"

int main(int argc, char **argv)
{
	if (argc == 2) {
		if (!strcmp(argv[1], "--uname-untouched")) fault = 1;
		else if (!strcmp(argv[1], "--uname-poisoned")) fault = 2;
		else if (!strcmp(argv[1], "--cpus-error")) fault = 3;
		else if (!strcmp(argv[1], "--cpus-zero")) fault = 4;
		else return 2;
	} else if (argc != 1) return 2;
	bench b = {.json = true, .all = true};
	unsigned char before[sizeof b];
	memcpy(before, &b, sizeof b);
	if (base_conditions(&b) < 0) {
		if (memcmp(before, &b, sizeof b)) return 3;
		fprintf(stderr, "sting bench: %s\n", st_errmsg());
		return 1;
	}
	long long rss, peak;
	if (sample(&b, &rss, &peak) < 0) return 1;
	emit(&b, "rss_idle_kb", (double)rss, "kB", NULL);
	emit_memory_peak(&b, rss, peak);
	return 0;
}
