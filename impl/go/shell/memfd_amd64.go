//go:build linux

package shell

// memfd_create(2) on linux/amd64: 319
// (reference/go-plan/repos/go.googlesource.com__sys/unix/zsysnum_linux_amd64.go:328).
const sysMemfdCreate = 319
