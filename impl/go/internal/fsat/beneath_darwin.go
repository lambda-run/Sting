package fsat

import (
	"sync"

	"golang.org/x/sys/unix"
)

var beneathKernel = sync.OnceValue(func() bool {
	release, err := unix.Sysctl("kern.osrelease")
	return err == nil && beneathDarwinRelease(release)
})

// Public Darwin fcntl ABI, verified in the SDK and XNU 11417.121.6. The pinned
// x/sys version predates this exported constant; this is not a Linux flag.
const darwinResolveBeneath = 0x00001000

// The public flags are verified against macOS 15.5 / Darwin 24.5 and its XNU
// source. Older kernels may ignore unknown open flags: fail closed rather than
// infer runtime enforcement from the SDK or pin Linux flag/syscall numbers.
func openBeneath(dirfd int, path string, flags int, mode uint32) (int, error) {
	if !beneathKernel() {
		return -1, unix.ENOTSUP
	}
	for {
		// Darwin rejects NOFOLLOW together with NOFOLLOW_ANY; the latter is
		// stronger and already includes the leaf, including caller NOFOLLOW.
		fd, err := unix.Openat(dirfd, path, flags&^unix.O_NOFOLLOW|unix.O_CLOEXEC|unix.O_NOFOLLOW_ANY|darwinResolveBeneath, mode)
		if err != unix.EINTR {
			return fd, err
		}
	}
}
