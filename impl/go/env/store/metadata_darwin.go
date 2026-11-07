package store

import (
	"errors"
	"math"
	"strconv"
	"syscall"

	"golang.org/x/sys/unix"
)

const atCwd = unix.AT_FDCWD

// No Darwin filesystem is currently accepted as the Linux tmpfs RAM tier.
// In particular, an ordinary APFS temporary directory is not RAM-only.
func isTmpfs(path string) bool { return false }

func MemTotal() (int64, error) {
	n, err := unix.SysctlUint64("hw.memsize")
	if err != nil {
		return 0, err
	}
	if n == 0 || n > math.MaxInt64 {
		return 0, errors.New("invalid Darwin physical-memory size")
	}
	return int64(n), nil
}

func procStart(pid int) (string, bool) {
	info, err := unix.SysctlKinfoProc("kern.proc.pid", pid)
	if err != nil || info == nil || info.Proc.P_pid != int32(pid) || info.Proc.P_starttime.Sec <= 0 {
		return "", false
	}
	start := info.Proc.P_starttime
	return strconv.FormatInt(start.Sec, 10) + "." + strconv.FormatInt(int64(start.Usec), 10), true
}

func statMtime(st *syscall.Stat_t) int64 { return st.Mtimespec.Nano() }
