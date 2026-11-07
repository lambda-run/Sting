//go:build linux

package store

const (
	sysRenameat2 = 276
	sysSyncfs    = 267
	sysFstatat   = 79 // Linux arm64 calls this syscall fstatat, not newfstatat.
)
