#ifndef STING_MEMORY_H
#define STING_MEMORY_H

#include <stdint.h>

/* Self current/peak RSS in 1024-byte units, not phys_footprint, swap, a limit,
 * or deployment/guest/helper memory. Outputs are untouched on failure. Peak
 * may lag a concurrent current sample; callers retain max observed RSS too. */
int st_memory_sample(int64_t *rss_kib, int64_t *peak_kib);

#if defined(__APPLE__)
#define ST_MEMORY_RSS_SOURCE "proc_pidinfo PROC_PIDTASKINFO resident_size"
#define ST_MEMORY_PEAK_SOURCE "getrusage RUSAGE_SELF ru_maxrss (bytes)"
#define ST_MEMORY_PEAK_PHASE "end of run: max(ru_maxrss, highest resident_size sampled)"
#define ST_MEMORY_PEAK_KEY "rusage_maxrss_kb"
#define ST_MEMORY_RSS_KEY "resident_size_kb"
#define ST_MEMORY_SAMPLE_KEY "max_sampled_resident_size_kb"
#else
#define ST_MEMORY_RSS_SOURCE "/proc/self/status VmRSS"
#define ST_MEMORY_PEAK_SOURCE "/proc/self/status VmHWM"
#define ST_MEMORY_PEAK_PHASE "end of run: max(VmHWM, highest VmRSS sampled)"
#define ST_MEMORY_PEAK_KEY "vmhwm_kb"
#define ST_MEMORY_RSS_KEY "vmrss_kb"
#define ST_MEMORY_SAMPLE_KEY "max_sampled_vmrss_kb"
#endif

#endif
