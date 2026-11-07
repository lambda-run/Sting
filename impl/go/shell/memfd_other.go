//go:build linux && !amd64 && !arm64

package shell

// No memfd_create number known for this architecture: the rcfile goes
// through a 0600 temp file instead (spec/shell.md, "Process setup").
const sysMemfdCreate = 0
