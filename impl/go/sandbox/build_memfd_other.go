//go:build linux && !amd64 && !arm64

package sandbox

// No memfd_create number known for this architecture: Build.Run fails.
const sysBuildMemfdCreate = 0
