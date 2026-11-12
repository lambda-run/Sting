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

// hasXattr reports whether path carries the xattr.
func hasXattr(path, name string) bool {
	_, err := unix.Getxattr(path, name, nil)
	return err == nil
}

// whiteoutXattr reports the pulled-upper whiteout placeholder the guest
// build leaves in place of a 0/0 device it cannot recreate on Darwin.
func whiteoutXattr(path string) bool {
	return hasXattr(path, whiteoutXattrName)
}

// devnodeXattr reports the pulled-upper device-node placeholder the
// guest build leaves in place of a node it cannot recreate on Darwin.
func devnodeXattr(path string) bool {
	return hasXattr(path, devnodeXattrName)
}
