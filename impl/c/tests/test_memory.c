#include "sting/memory.h"

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <libproc.h>
#include <sys/resource.h>
/* Independently assert the SDK layout used by the pure-Go Darwin reader. */
_Static_assert(sizeof(struct proc_taskinfo) == 96, "Darwin taskinfo size");
_Static_assert(offsetof(struct proc_taskinfo, pti_resident_size) == 8, "Darwin resident-size offset");
_Static_assert(PROC_PIDTASKINFO == 4, "Darwin taskinfo flavor");
#endif

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s (errno=%d)\n", __FILE__, __LINE__, #c, errno); failures++; } } while (0)

int main(void)
{
	int64_t rss = 123, peak = 456;
	CHECK(st_memory_sample(NULL, &peak) < 0 && errno == EINVAL && peak == 456);
	CHECK(st_memory_sample(&rss, NULL) < 0 && errno == EINVAL && rss == 123);
	CHECK(st_memory_sample(&rss, &rss) < 0 && errno == EINVAL && rss == 123);
	CHECK(st_memory_sample(&rss, &peak) == 0 && rss > 0 && peak > 0);
	const size_t bytes = 64u << 20;
	volatile unsigned char *p = malloc(bytes);
	if (!p) return 2;
	for (size_t i = 0; i < bytes; i += 4096) p[i] = (unsigned char)i;
	int64_t grown, high;
	CHECK(st_memory_sample(&grown, &high) == 0);
	CHECK(grown >= rss + (32 << 10)); /* touch real pages; not virtual address space */
	CHECK(high >= peak);
#if defined(__APPLE__)
	struct proc_taskinfo info;
	struct rusage usage;
	CHECK(proc_pidinfo(getpid(), PROC_PIDTASKINFO, 0, &info, sizeof info) == sizeof info);
	CHECK(getrusage(RUSAGE_SELF, &usage) == 0);
	/* Allow small concurrent runtime/library activity, not a factor-1024 unit
	 * error. The fixture retains the touched memory throughout comparison. */
	CHECK(llabs(grown - (int64_t)(info.pti_resident_size / 1024)) < 4096);
	CHECK(llabs(high - usage.ru_maxrss / 1024) < 4096);
#endif
	free((void *)p);
	CHECK(st_memory_sample(&grown, &high) == 0 && high >= peak);
	if (!failures) puts("test_memory: ok (kernel self RSS/peak, touched pages, units, output ownership)");
	return failures ? 1 : 0;
}
