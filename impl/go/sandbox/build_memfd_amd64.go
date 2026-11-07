//go:build linux && amd64

package sandbox

// memfd_create(2) on linux/amd64: 319
// (reference/go-plan/repos/go.googlesource.com__sys/unix/zsysnum_linux_amd64.go:328).
const sysBuildMemfdCreate = 319
