#ifndef STING_FS_H
#define STING_FS_H

#include "sting/types.h"

/* Strict project-transfer/Apply primitive, not a generic openat2 replacement
 * or a sandbox. Canonical relative path, explicit directory fd (not AT_FDCWD),
 * no symlinks in any component, always CLOEXEC. No ordinary-openat/path-walk
 * fallback. Linux uses openat2; Darwin requires >=24.5 kernel and uses its own
 * O_RESOLVE_BENEATH|O_NOFOLLOW_ANY flags. Older Darwin returns ENOTSUP.
 *
 * Empty/dot/dot-dot components, absolute paths, unknown flags, O_PATH/O_SYMLINK,
 * special mode bits, embedded NUL and mode without O_CREAT are rejected
 * (EINVAL). Paths longer than 4095 bytes return ENAMETOOLONG; native filesystem
 * limits may be smaller. The only
 * supported flags are access mode, APPEND/CREAT/TRUNC/EXCL/DIRECTORY/NONBLOCK/
 * NOFOLLOW/CLOEXEC/SYNC/DSYNC. EXCL requires CREAT; TRUNC/APPEND require write
 * access. The relative string's explicit length excludes any terminating NUL.
 *
 * Hardlinks, mounts, special-file types, content races, Unicode/case collision
 * policy, publication and durability are separate caller responsibilities.
 * Returns owned fd or -1 with errno. The input directory fd remains borrowed. */
int st_fs_open_beneath(int dirfd, st_str relative, int flags, uint32_t mode);

#endif
