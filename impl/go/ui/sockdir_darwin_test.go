//go:build darwin

package ui

import (
	"os"
	"testing"
)

// sockDir is a short XDG_RUNTIME_DIR for the session socket: unix
// sockaddr_un sun_path is 104 bytes and macOS test tempdirs are deeper
// than that; a long dir makes the session listen fail outright.
func sockDir(t *testing.T) string {
	t.Helper()
	d, err := os.MkdirTemp("/tmp", "st-")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { os.RemoveAll(d) })
	return d
}
