package fsat

import "golang.org/x/sys/unix"

// RenameNoReplace uses Darwin's atomic exclusion flag, not a racy existence
// check followed by rename. EEXIST leaves both source and target unchanged.
func RenameNoReplace(fromfd int, from string, tofd int, to string) error {
	return unix.RenameatxNp(fromfd, from, tofd, to, unix.RENAME_EXCL)
}
