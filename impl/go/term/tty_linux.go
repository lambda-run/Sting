package term

import "syscall"

const (
	getTermiosRequest = syscall.TCGETS
	setTermiosRequest = syscall.TCSETS
)
