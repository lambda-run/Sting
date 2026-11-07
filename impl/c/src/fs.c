#include "sting/fs.h"
#include "fs_platform.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#if defined(__APPLE__)
#include <pthread.h>
#include <sys/utsname.h>
#else
#include <linux/openat2.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

bool st_fs_beneath_darwin_release(const char *release)
{
	if (!release) return false;
	uint32_t parts[3] = {0};
	size_t part = 0, digits = 0;
	for (const unsigned char *p = (const unsigned char *)release;; p++) {
		if (!*p || *p == '.') {
			if (!digits || (part == 2 && *p) || (part != 2 && !*p)) return false;
			if (!*p) break;
			part++; digits = 0;
			continue;
		}
		if (*p < '0' || *p > '9' || parts[part] > (INT32_MAX-(uint32_t)(*p-'0'))/10) return false;
		parts[part] = parts[part]*10 + (uint32_t)(*p-'0'); digits++;
	}
	return parts[0] > 24 || (parts[0] == 24 && parts[1] >= 5);
}

static bool canonical(st_str path)
{
	if (!path.p) return false;
	size_t start = 0;
	for (size_t i = 0; i <= path.n; i++) {
		if (i < path.n && !path.p[i]) return false;
		if (i == path.n || path.p[i] == '/') {
			size_t n = i-start;
			if (!n || (n == 1 && path.p[start] == '.') || (n == 2 && path.p[start] == '.' && path.p[start+1] == '.')) return false;
			start = i+1;
		}
	}
	return true;
}

#if defined(__APPLE__)
static pthread_once_t once = PTHREAD_ONCE_INIT;
static bool supported;
static void check_kernel(void)
{
	struct utsname u;
	supported = uname(&u) == 0 && st_fs_beneath_darwin_release(u.release);
}
#endif

int st_fs_open_beneath(int dirfd, st_str relative, int flags, uint32_t mode)
{
	if (relative.n > 4095) { errno = ENAMETOOLONG; return -1; }
	const int allowed = O_ACCMODE | O_APPEND | O_CREAT | O_TRUNC | O_EXCL | O_DIRECTORY |
		O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC | O_SYNC | O_DSYNC;
	if (dirfd < 0 || !canonical(relative) || (flags & ~allowed) || (flags & O_ACCMODE) == O_ACCMODE ||
	    (mode & ~UINT32_C(0777)) || (!(flags & O_CREAT) && mode) || ((flags & O_EXCL) && !(flags & O_CREAT)) ||
	    ((flags & (O_TRUNC | O_APPEND)) && (flags & O_ACCMODE) == O_RDONLY)) {
		errno = EINVAL; return -1;
	}
	char path[4096];
	memcpy(path, relative.p, relative.n); path[relative.n] = 0;
	int fd;
#if defined(__APPLE__)
	pthread_once(&once, check_kernel);
	if (!supported) { errno = ENOTSUP; return -1; }
	/* Public Darwin ABI, not Linux open flags; older SDKs may omit the name. */
#define ST_DARWIN_RESOLVE_BENEATH 0x00001000
#ifdef O_RESOLVE_BENEATH
	_Static_assert(O_RESOLVE_BENEATH == ST_DARWIN_RESOLVE_BENEATH, "Darwin beneath ABI changed");
#endif
	/* Darwin rejects NOFOLLOW|NOFOLLOW_ANY; ANY includes the final component. */
	do fd = openat(dirfd, path, (flags & ~O_NOFOLLOW) | O_CLOEXEC | O_NOFOLLOW_ANY | ST_DARWIN_RESOLVE_BENEATH, (mode_t)mode);
	while (fd < 0 && errno == EINTR);
#else
	struct open_how how = {.flags = (uint64_t)(flags | O_CLOEXEC | O_NOFOLLOW), .mode = mode,
		.resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS | RESOLVE_NO_MAGICLINKS};
	do fd = (int)syscall(SYS_openat2, dirfd, path, &how, sizeof how);
	while (fd < 0 && errno == EINTR);
#endif
	return fd;
}
