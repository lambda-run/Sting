//go:build linux

package store

const (
	sysRenameat2 = 316
	sysSyncfs    = 306
	sysFstatat   = 262 // Linux amd64 newfstatat.
)
