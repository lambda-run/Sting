package shell

import "syscall"

const (
	sysMemfdCreate    = 0
	rcPath            = "/dev/fd/5"
	inheritedFDPath   = "/dev/fd"
	getTermiosRequest = syscall.TIOCGETA
	setTermiosRequest = syscall.TIOCSETA
)
