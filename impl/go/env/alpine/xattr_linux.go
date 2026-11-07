//go:build linux

package alpine

import "syscall"

// overlayOpaque reports whether path is an overlayfs opaque directory
// (the user.overlay.opaque="y" xattr a build's upper marks).
func overlayOpaque(path string) bool {
	buf := make([]byte, 8)
	n, err := syscall.Getxattr(path, "user.overlay.opaque", buf)
	return err == nil && n == 1 && buf[0] == 'y'
}
