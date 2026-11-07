/* Fault the actual sampler's syscall boundaries, not a copied algorithm. */
#include "sting/memory.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__APPLE__)
#include <libproc.h>
#include <sys/resource.h>
#endif

static int mode;
#if defined(__APPLE__)
static int fixture_pidinfo(int pid, int flavor, uint64_t arg, void *buffer, int size)
{
	if (mode == 1) { errno = EACCES; return 0; }
	if (mode == 2) return size - 1;
	int n = proc_pidinfo(pid, flavor, arg, buffer, size);
	if (n == size && mode == 4) ((struct proc_taskinfo *)buffer)->pti_resident_size = UINT64_MAX;
	if (n == size && mode == 5) ((struct proc_taskinfo *)buffer)->pti_resident_size = 0;
	return n;
}
static int fixture_usage(int who, struct rusage *usage)
{
	if (mode == 3) { errno = EPERM; return -1; }
	int rc = getrusage(who, usage);
	if (!rc && mode == 6) usage->ru_maxrss = -1;
	return rc;
}
#define proc_pidinfo(...) fixture_pidinfo(__VA_ARGS__)
#define getrusage(...) fixture_usage(__VA_ARGS__)
#else
static FILE *fixture_open(const char *path, const char *flags)
{
	if (mode == 1) { errno = EACCES; return NULL; }
	if (mode == 2) return tmpfile();
	return fopen(path, flags);
}
static int fixture_error(FILE *f)
{
	if (mode == 3) { errno = EIO; return 1; }
	return ferror(f);
}
static int fixture_close(FILE *f)
{
	int rc = fclose(f);
	if (mode == 4) { errno = EIO; return EOF; }
	return rc;
}
#define fopen(...) fixture_open(__VA_ARGS__)
#define ferror(...) fixture_error(__VA_ARGS__)
#define fclose(...) fixture_close(__VA_ARGS__)
#endif
#include "../src/memory.c"

int main(void)
{
#if defined(__APPLE__)
	const int errors[] = {EACCES, EIO, EPERM, EIO, EIO, EIO};
#else
	const int errors[] = {EACCES, EIO, EIO, EIO};
#endif
	for (size_t i = 0; i < sizeof errors / sizeof errors[0]; i++) {
		mode = (int)i + 1;
		int64_t rss = 123, peak = 456;
		errno = 0;
		if (st_memory_sample(&rss, &peak) != -1 || errno != errors[i] || rss != 123 || peak != 456) {
			fprintf(stderr, "memory fault %d: errno=%d rss=%lld peak=%lld\n", mode, errno, (long long)rss, (long long)peak);
			return 1;
		}
	}
	puts("memory_faults: ok (actual syscall/read/size/unit failures preserve outputs)");
	return 0;
}
