package shell

import "syscall"

const (
	rcPath            = "/proc/self/fd/5"
	inheritedFDPath   = "/proc/self/fd"
	getTermiosRequest = syscall.TCGETS
	setTermiosRequest = syscall.TCSETS
)
