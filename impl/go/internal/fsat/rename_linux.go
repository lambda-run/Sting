package fsat

import "golang.org/x/sys/unix"

// RenameNoReplace atomically publishes from only if to does not exist.
func RenameNoReplace(fromfd int, from string, tofd int, to string) error {
	return unix.Renameat2(fromfd, from, tofd, to, unix.RENAME_NOREPLACE)
}
