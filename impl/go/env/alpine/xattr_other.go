//go:build !linux

package alpine

import "golang.org/x/sys/unix"

// overlayOpaque reports whether path is an overlayfs opaque directory
// (the user.overlay.opaque="y" xattr a build's upper marks). Darwin has
// real xattrs, so the check is the same system call as on Linux.
func overlayOpaque(path string) bool {
	buf := make([]byte, 8)
	n, err := unix.Getxattr(path, "user.overlay.opaque", buf)
	return err == nil && n == 1 && buf[0] == 'y'
}
