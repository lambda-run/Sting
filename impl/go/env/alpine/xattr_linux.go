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

// hasXattr reports whether path carries the xattr.
func hasXattr(path, name string) bool {
	_, err := syscall.Getxattr(path, name, nil)
	return err == nil
}

// whiteoutXattr reports the pulled-upper whiteout placeholder; on Linux
// builds a real 0/0 device already answers isWhiteout, so the marker is
// only a fallback (an upper handed around through tar).
func whiteoutXattr(path string) bool {
	return hasXattr(path, whiteoutXattrName)
}

// devnodeXattr reports the pulled-upper device-node placeholder.
func devnodeXattr(path string) bool {
	return hasXattr(path, devnodeXattrName)
}
