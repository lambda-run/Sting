//go:build linux && arm64

package sandbox

import "syscall"

// memfd_create(2) on linux/arm64 (syscall/zsysnum_linux_arm64.go:272).
const sysBuildMemfdCreate = syscall.SYS_MEMFD_CREATE
