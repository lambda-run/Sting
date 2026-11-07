#include "sting/memory.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <libproc.h>
#include <sys/resource.h>
#endif

int st_memory_sample(int64_t *rss_kib, int64_t *peak_kib)
{
	if (!rss_kib || !peak_kib || rss_kib == peak_kib) {
		errno = EINVAL;
		return -1;
	}
	int64_t rss = 0, peak = 0;
#if defined(__APPLE__)
	struct proc_taskinfo info;
	int n = proc_pidinfo(getpid(), PROC_PIDTASKINFO, 0, &info, sizeof info);
	if (n <= 0) return -1;
	if (n != sizeof info) { errno = EIO; return -1; }
	struct rusage usage;
	if (getrusage(RUSAGE_SELF, &usage) < 0) return -1;
	/* Darwin reports ru_maxrss in bytes; Linux reports it in KiB. Do not
	 * confuse either with the separate task phys_footprint measurement. */
	if (info.pti_resident_size > INT64_MAX || info.pti_resident_size < 1024 || usage.ru_maxrss < 1024) {
		errno = EIO;
		return -1;
	}
	rss = (int64_t)(info.pti_resident_size / 1024);
	peak = usage.ru_maxrss / 1024;
#else
	FILE *f = fopen("/proc/self/status", "r");
	if (!f) return -1;
	char line[256];
	while (fgets(line, sizeof line, f)) {
		if (!strncmp(line, "VmRSS:", 6)) rss = atoll(line + 6);
		else if (!strncmp(line, "VmHWM:", 6)) peak = atoll(line + 6);
	}
	int failed = ferror(f) ? (errno ? errno : EIO) : 0;
	if (fclose(f) != 0 && !failed) failed = errno;
	if (failed) { errno = failed; return -1; }
	if (rss <= 0 || peak <= 0) { errno = EIO; return -1; }
#endif
	*rss_kib = rss;
	*peak_kib = peak;
	return 0;
}
