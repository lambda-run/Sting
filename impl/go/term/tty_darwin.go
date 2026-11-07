package term

import "syscall"

const (
	getTermiosRequest = syscall.TIOCGETA
	setTermiosRequest = syscall.TIOCSETA
)
