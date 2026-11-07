package fsat

import "golang.org/x/sys/unix"

// OpenBeneath opens a canonical relative path beneath an explicit directory
// descriptor, without following symlinks in any component. It always uses
// CLOEXEC. It never falls back to ordinary openat or a userspace path walk.
// The caller must keep dirfd live for the whole call. Paths above 4095 bytes
// fail with ENAMETOOLONG; the native filesystem can impose a smaller limit.
//
// This strict project-transfer/Apply primitive rejects empty/absolute paths,
// empty/dot/dot-dot components, NUL, unknown flags and special permission bits.
// mode must be zero unless creating. O_PATH/O_SYMLINK and other platform-only
// metadata shortcuts are deliberately excluded. It is not a sandbox: hardlink
// aliases, mount points, special-file types, content stability, case/Unicode
// collisions and publication/durability require separate caller policies.
func OpenBeneath(dirfd int, path string, flags int, mode uint32) (int, error) {
	if len(path) > 4095 {
		return -1, unix.ENAMETOOLONG
	}
	if dirfd < 0 || !beneathPath(path) || !beneathFlags(flags, mode) {
		return -1, unix.EINVAL
	}
	return openBeneath(dirfd, path, flags, mode)
}

func beneathPath(path string) bool {
	start := 0
	for i := 0; i <= len(path); i++ {
		if i < len(path) && path[i] == 0 {
			return false
		}
		if i == len(path) || path[i] == '/' {
			component := path[start:i]
			if component == "" || component == "." || component == ".." {
				return false
			}
			start = i + 1
		}
	}
	return true
}

func beneathFlags(flags int, mode uint32) bool {
	const allowed = unix.O_ACCMODE | unix.O_APPEND | unix.O_CREAT | unix.O_TRUNC | unix.O_EXCL |
		unix.O_DIRECTORY | unix.O_NONBLOCK | unix.O_NOFOLLOW | unix.O_CLOEXEC | unix.O_SYNC | unix.O_DSYNC
	return flags & ^allowed == 0 && flags&unix.O_ACCMODE != unix.O_ACCMODE && mode & ^uint32(0777) == 0 &&
		(flags&unix.O_CREAT != 0 || mode == 0) && (flags&unix.O_EXCL == 0 || flags&unix.O_CREAT != 0) &&
		(flags&(unix.O_TRUNC|unix.O_APPEND) == 0 || flags&unix.O_ACCMODE != unix.O_RDONLY)
}
