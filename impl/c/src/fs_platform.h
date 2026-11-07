#ifndef STING_FS_PLATFORM_H
#define STING_FS_PLATFORM_H

#include <stdbool.h>

/* Internal shared-vector seam for the fail-closed Darwin minimum-kernel gate. */
bool st_fs_beneath_darwin_release(const char *release);

#endif
