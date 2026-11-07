//go:build darwin

package ui

import (
	"unsafe"

	"golang.org/x/sys/unix"
)

// Darwin equivalents of the Linux /proc/<pid>/status fields the tests log:
// "VmRSS" is PROC_PIDTASKINFO resident_size (proc_taskinfo is 96 bytes with
// resident_size at byte 8); "VmHWM" is rusage_info_v4's
// ri_lifetime_max_phys_footprint (offset 248 in the 304-byte ABI), both in
// bytes from the kernel and returned in 1024-byte units like the tests log.

type darwinTaskInfo struct {
	Virtual, Resident uint64
	Times             [4]uint64
	Counters          [12]int32
}

type darwinRusageInfoV4 struct {
	UUID        [16]byte
	UserTime    uint64
	SystemTime  uint64
	PkgIdleWkup uint64
	IntWkups    uint64
	Pageins     uint64
	WiredSize   uint64
	Resident    uint64
	Footprint   uint64
	ProcStart   uint64
	ProcExit    uint64
	ChildUser   uint64
	ChildSystem uint64
	ChildPkg    uint64
	ChildInt    uint64
	ChildPagein uint64
	ChildAbs    uint64
	DiskRead    uint64
	DiskWrite   uint64
	QoSDefault  uint64
	QoSMaint    uint64
	QoSBack     uint64
	QoSUtility  uint64
	QoSLegacy   uint64
	QoSInit     uint64
	QoSInteract uint64
	Billed      uint64
	Serviced    uint64
	LogicalWr   uint64
	LifetimeMax uint64
	Instrs      uint64
	Cycles      uint64
	BilledEn    uint64
	ServicedEn  uint64
	IntervalMax uint64
	Runnable    uint64
}

func rssKB(pid int, field string) int {
	switch field {
	case "VmRSS":
		var info darwinTaskInfo
		n, _, errno := unix.Syscall6(unix.SYS_PROC_INFO, 2, uintptr(pid), 4, 0,
			uintptr(unsafe.Pointer(&info)), unsafe.Sizeof(info))
		if errno != 0 || n != unsafe.Sizeof(info) {
			return -1
		}
		return int(info.Resident / 1024)
	case "VmHWM":
		var info darwinRusageInfoV4
		n, _, errno := unix.Syscall6(unix.SYS_PROC_INFO, 4, uintptr(pid), 4, 0,
			uintptr(unsafe.Pointer(&info)), unsafe.Sizeof(info))
		if errno != 0 || n != unsafe.Sizeof(info) {
			return -1
		}
		return int(info.LifetimeMax / 1024)
	}
	return -1
}
